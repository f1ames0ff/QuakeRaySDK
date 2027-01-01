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

#include <qray/qray.h>
#include "LightBudget.h"

#ifdef _WIN32
    #include <windows.h>
#else
    #include <X11/Xlib.h>
    #undef None
    #undef Success
    #undef Always
    #undef Bool
    #undef Status
#endif

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "VulkanValidationConfig.h"

namespace
{

constexpr uint32_t kWidth = 640;
constexpr uint32_t kHeight = 360;
constexpr uint32_t kBlueNoiseSize = 128;
constexpr uint32_t kBlueNoiseLayers = 128;

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

struct RoiStats
{
    double meanR = 0.0;
    double meanG = 0.0;
    double meanB = 0.0;
    double meanLum = 0.0;
    double maxLum = 0.0;
    double maxImpulseRatio = 1.0;
    uint32_t nonFiniteCount = 0u;
    uint64_t pixelCount = 0u;
};

struct Rgba16fImage
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    std::vector<float> rgba;
};

struct QuadSpec
{
    QrMaterial mat0 = QR_NO_MATERIAL;
    QrMaterial mat1 = QR_NO_MATERIAL;
    uint64_t uniqueID = 0ull;
    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    uint32_t flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    float pts[4][3] = {};
    float normal[3] = {};
    float color[3] = {};
    float roughness = 0.7f;
    float metallic = 0.0f;
    float emission = 0.0f;
    float glassThickness = 0.0f;
    QrGeometryType geomType = QR_GEOMETRY_TYPE_STATIC;
};

void PrintMessage(const char *message, void *userData)
{
    if (message == nullptr)
    {
        return;
    }
    if (userData != nullptr && qray::test::IsValidationErrorMessage(message))
    {
        auto *errorCount = static_cast<std::atomic<uint32_t> *>(userData);
        errorCount->fetch_add(1u, std::memory_order_relaxed);
    }
    std::fprintf(stderr, "%s\n", message);
}

bool CheckQr(QrResult result, const char *what)
{
    if (result != QR_SUCCESS)
    {
        std::fprintf(stderr, "FAIL %s: %s\n", what, qrGetResultDescription(result));
        return false;
    }
    return true;
}

bool Require(bool condition, const char *what)
{
    if (!condition)
    {
        std::fprintf(stderr, "ASSERTION FAILED: %s\n", what);
        return false;
    }
    return true;
}

void AppendBe32(std::vector<uint8_t> &out, uint32_t value)
{
    out.push_back(uint8_t((value >> 24u) & 0xFFu));
    out.push_back(uint8_t((value >> 16u) & 0xFFu));
    out.push_back(uint8_t((value >> 8u) & 0xFFu));
    out.push_back(uint8_t(value & 0xFFu));
}

uint32_t UpdateCrc32(const uint8_t *data, size_t size)
{
    uint32_t state = 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++)
    {
        state ^= data[i];
        for (int bit = 0; bit < 8; bit++)
        {
            state = (state & 1u) != 0u ? ((state >> 1u) ^ 0xEDB88320u) : (state >> 1u);
        }
    }
    return state ^ 0xFFFFFFFFu;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t size)
{
    constexpr uint32_t kModAdler = 65521u;
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < size; i++)
    {
        s1 = (s1 + data[i]) % kModAdler;
        s2 = (s2 + s1) % kModAdler;
    }
    return (s2 << 16u) | s1;
}

void WritePngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t size)
{
    AppendBe32(out, uint32_t(size));
    const size_t typeOffset = out.size();
    out.insert(out.end(), type, type + 4);
    if (size > 0 && data != nullptr)
    {
        out.insert(out.end(), data, data + size);
    }
    AppendBe32(out, UpdateCrc32(out.data() + typeOffset, 4u + size));
}

std::vector<uint8_t> EncodeRgbaPngMemory(uint32_t width, uint32_t height, uint32_t rowPitch,
                                         const uint8_t *rgba)
{
    const size_t rawStride = 1u + size_t(width) * 4u;
    std::vector<uint8_t> raw(size_t(height) * rawStride, 0u);
    for (uint32_t y = 0; y < height; y++)
    {
        uint8_t *dst = raw.data() + size_t(y) * rawStride;
        dst[0] = 0u;
        std::copy_n(rgba + size_t(y) * rowPitch, size_t(width) * 4u, dst + 1u);
    }

    std::vector<uint8_t> z = { 0x78u, 0x01u };
    size_t offset = 0;
    while (offset < raw.size())
    {
        const size_t blockLen = std::min<size_t>(65535u, raw.size() - offset);
        const bool isFinal = (offset + blockLen) >= raw.size();
        const uint16_t len16 = uint16_t(blockLen);
        const uint16_t nlen16 = uint16_t(~len16);
        z.push_back(isFinal ? 0x01u : 0x00u);
        z.push_back(uint8_t(len16 & 0xFFu));
        z.push_back(uint8_t(len16 >> 8u));
        z.push_back(uint8_t(nlen16 & 0xFFu));
        z.push_back(uint8_t(nlen16 >> 8u));
        z.insert(z.end(), raw.data() + offset, raw.data() + offset + blockLen);
        offset += blockLen;
    }
    AppendBe32(z, ComputeAdler32(raw.data(), raw.size()));

    std::vector<uint8_t> png = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> ihdr;
    AppendBe32(ihdr, width);
    AppendBe32(ihdr, height);
    ihdr.push_back(8u);
    ihdr.push_back(6u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    WritePngChunk(png, "IHDR", ihdr.data(), ihdr.size());
    WritePngChunk(png, "IDAT", z.data(), z.size());
    WritePngChunk(png, "IEND", nullptr, 0u);
    return png;
}

uint32_t HashU32(uint32_t x)
{
    x = (x ^ 61u) ^ (x >> 16u);
    x += (x << 3u);
    x ^= (x >> 4u);
    x *= 0x27d4eb2du;
    x ^= (x >> 15u);
    return x;
}

std::vector<uint8_t> SynthesizeBlueNoisePng()
{
    const uint32_t height = kBlueNoiseSize * kBlueNoiseLayers;
    std::vector<uint8_t> pixels(size_t(kBlueNoiseSize) * height * 4u, 0u);
    for (uint32_t layer = 0; layer < kBlueNoiseLayers; layer++)
    {
        for (uint32_t y = 0; y < kBlueNoiseSize; y++)
        {
            for (uint32_t x = 0; x < kBlueNoiseSize; x++)
            {
                const uint32_t base = ((layer * kBlueNoiseSize + y) * kBlueNoiseSize + x) * 4u;
                const uint32_t h0 = HashU32(base ^ 0x13579BDFu);
                const uint32_t h1 = HashU32(base ^ 0x2468ACE0u);
                const size_t idx = (size_t(layer * kBlueNoiseSize + y) * kBlueNoiseSize + x) * 4u;
                pixels[idx + 0u] = uint8_t(h0 & 0xFFu);
                pixels[idx + 1u] = uint8_t((h0 >> 16u) & 0xFFu);
                pixels[idx + 2u] = uint8_t(h1 & 0xFFu);
                pixels[idx + 3u] = uint8_t((h1 >> 16u) & 0xFFu);
            }
        }
    }
    return EncodeRgbaPngMemory(kBlueNoiseSize, height, kBlueNoiseSize * 4u, pixels.data());
}

void OpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *data = nullptr;
    *size = 0u;
    *fileHandle = nullptr;
    if (path == nullptr)
    {
        return;
    }

    std::error_code ec;
    const std::filesystem::path fsPath(path);
    if (std::filesystem::is_regular_file(fsPath, ec))
    {
        std::ifstream file(fsPath, std::ios::binary | std::ios::ate);
        if (file)
        {
            const std::streamsize length = file.tellg();
            if (length > 0)
            {
                auto *blob = new FileBlob();
                blob->bytes.resize(size_t(length));
                file.seekg(0);
                file.read(reinterpret_cast<char *>(blob->bytes.data()), length);
                if (file)
                {
                    *data = blob->bytes.data();
                    *size = uint32_t(blob->bytes.size());
                    *fileHandle = blob;
                    return;
                }
                delete blob;
            }
        }
    }

    if (std::strstr(path, "BlueNoise") != nullptr)
    {
        auto *blob = new FileBlob();
        blob->bytes = SynthesizeBlueNoisePng();
        *data = blob->bytes.data();
        *size = uint32_t(blob->bytes.size());
        *fileHandle = blob;
    }
}

void CloseFile(void *fileHandle, void *)
{
    delete static_cast<FileBlob *>(fileHandle);
}

struct TestWindow
{
#ifdef _WIN32
    HWND handle = nullptr;
#else
    Display *display = nullptr;
    ::Window handle = 0;
#endif

    TestWindow() = default;
    TestWindow(const TestWindow &) = delete;
    TestWindow &operator=(const TestWindow &) = delete;

    ~TestWindow()
    {
        Destroy();
    }

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayIdTech8GpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay idTech8 GPU Smoke",
                                 WS_OVERLAPPEDWINDOW, 0, 0, int(kWidth), int(kHeight),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        if (handle == nullptr)
        {
            return false;
        }
        ShowWindow(handle, SW_SHOWNOACTIVATE);
        SetWindowPos(handle, nullptr, -32000, -32000, int(kWidth), int(kHeight),
                     SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
#else
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            std::fprintf(stderr, "open X11 display failed\n");
            return false;
        }
        XSetWindowAttributes attributes = {};
        attributes.override_redirect = True;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, kWidth, kHeight,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                               &attributes);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay idTech8 GPU Smoke");
        XMapWindow(display, handle);
        XSync(display, False);
        return true;
#endif
    }

    void Destroy()
    {
#ifdef _WIN32
        if (handle != nullptr)
        {
            DestroyWindow(handle);
            handle = nullptr;
        }
#else
        if (display != nullptr)
        {
            if (handle != 0)
            {
                XDestroyWindow(display, handle);
                handle = 0;
            }
            XCloseDisplay(display);
            display = nullptr;
        }
#endif
    }
};

double ComputeMaxImpulseRatio(const Rgba16fImage &img, uint32_t ex0, uint32_t ey0,
                              uint32_t ex1, uint32_t ey1)
{
    if (ex1 - ex0 < 3u || ey1 - ey0 < 3u)
    {
        return 0.0;
    }
    auto pixelLum = [&](uint32_t px, uint32_t py) -> double {
        const size_t idx = (size_t(py) * img.width + px) * 4u;
        return 0.2126 * img.rgba[idx + 0u] + 0.7152 * img.rgba[idx + 1u] + 0.0722 * img.rgba[idx + 2u];
    };
    double maxRatio = 0.0;
    for (uint32_t y = ey0 + 1u; y + 1u < ey1; y++)
    {
        for (uint32_t x = ex0 + 1u; x + 1u < ex1; x++)
        {
            const double c = pixelLum(x, y);
            double nbSum = 0.0;
            for (int dy = -1; dy <= 1; dy++)
            {
                for (int dx = -1; dx <= 1; dx++)
                {
                    if (dx != 0 || dy != 0)
                    {
                        nbSum += pixelLum(uint32_t(int(x) + dx), uint32_t(int(y) + dy));
                    }
                }
            }
            const double nbMean = nbSum / 8.0;
            maxRatio = std::max(maxRatio, c / std::max(nbMean, 0.05));
        }
    }
    return maxRatio;
}

RoiStats AnalyzeRoi(const Rgba16fImage &img, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    RoiStats out;
    const uint32_t ex0 = std::min(x0, img.width);
    const uint32_t ey0 = std::min(y0, img.height);
    const uint32_t ex1 = std::min(x1, img.width);
    const uint32_t ey1 = std::min(y1, img.height);
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    for (uint32_t y = ey0; y < ey1; y++)
    {
        for (uint32_t x = ex0; x < ex1; x++)
        {
            const size_t idx = (size_t(y) * img.width + x) * 4u;
            const float r = img.rgba[idx + 0u];
            const float g = img.rgba[idx + 1u];
            const float b = img.rgba[idx + 2u];
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b) || !std::isfinite(img.rgba[idx + 3u]))
            {
                out.nonFiniteCount++;
                continue;
            }
            sumR += r;
            sumG += g;
            sumB += b;
            const double pxLum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            out.maxLum = std::max(out.maxLum, pxLum);
            out.pixelCount++;
        }
    }
    if (out.pixelCount > 0u)
    {
        out.meanR = sumR / double(out.pixelCount);
        out.meanG = sumG / double(out.pixelCount);
        out.meanB = sumB / double(out.pixelCount);
        out.meanLum = 0.2126 * out.meanR + 0.7152 * out.meanG + 0.0722 * out.meanB;
    }
    out.maxImpulseRatio = ComputeMaxImpulseRatio(img, ex0, ey0, ex1, ey1);
    return out;
}

double ComputeRoiLaplacianRms(const Rgba16fImage &img, uint32_t x0, uint32_t y0,
                                uint32_t x1, uint32_t y1)
{
    const uint32_t ex0 = std::min(x0, img.width);
    const uint32_t ey0 = std::min(y0, img.height);
    const uint32_t ex1 = std::min(x1, img.width);
    const uint32_t ey1 = std::min(y1, img.height);
    if (ex1 - ex0 < 3u || ey1 - ey0 < 3u)
    {
        return 0.0;
    }
    auto lumAt = [&](uint32_t px, uint32_t py, double &outLum) -> bool {
        const size_t idx = (size_t(py) * img.width + px) * 4u;
        const double r = img.rgba[idx + 0u];
        const double g = img.rgba[idx + 1u];
        const double b = img.rgba[idx + 2u];
        if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b))
        {
            return false;
        }
        outLum = 0.2126 * r + 0.7152 * g + 0.0722 * b;
        return true;
    };
    double sqSum = 0.0;
    uint32_t count = 0u;
    for (uint32_t y = ey0 + 1u; y + 1u < ey1; y++)
    {
        for (uint32_t x = ex0 + 1u; x + 1u < ex1; x++)
        {
            double c = 0.0, l = 0.0, r = 0.0, u = 0.0, d = 0.0;
            if (!lumAt(x, y, c) || !lumAt(x - 1u, y, l) || !lumAt(x + 1u, y, r) ||
                !lumAt(x, y - 1u, u) || !lumAt(x, y + 1u, d))
            {
                continue;
            }
            const double lap = c - 0.25 * (l + r + u + d);
            sqSum += lap * lap;
            count++;
        }
    }
    return count > 0u ? std::sqrt(sqSum / double(count)) : 0.0;
}

void LookAtRhZUp(const float eye[3], const float target[3], float outView[16])
{
    const float fx = target[0] - eye[0];
    const float fy = target[1] - eye[1];
    const float fz = target[2] - eye[2];
    const float flen = std::sqrt(fx * fx + fy * fy + fz * fz);
    const float fwd[3] = { fx / flen, fy / flen, fz / flen };

    float sx = fwd[1];
    float sy = -fwd[0];
    const float slen = std::sqrt(sx * sx + sy * sy);
    sx /= slen;
    sy /= slen;

    const float ux = -sy * fwd[2];
    const float uy = sx * fwd[2];
    const float uz = sx * fwd[1] - sy * fwd[0];

    outView[0] = sx;
    outView[1] = ux;
    outView[2] = -fwd[0];
    outView[3] = 0.0f;
    outView[4] = sy;
    outView[5] = uy;
    outView[6] = -fwd[1];
    outView[7] = 0.0f;
    outView[8] = 0.0f;
    outView[9] = uz;
    outView[10] = -fwd[2];
    outView[11] = 0.0f;
    outView[12] = -(sx * eye[0] + sy * eye[1]);
    outView[13] = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    outView[14] = fwd[0] * eye[0] + fwd[1] * eye[1] + fwd[2] * eye[2];
    outView[15] = 1.0f;
}

void MakeIdentityTransform(QrTransform &t)
{
    t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
}

bool UploadQuad(QrInstance instance, const QuadSpec &spec)
{
    const float uvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = spec.pts[i][0];
        verts[i].position[1] = spec.pts[i][1];
        verts[i].position[2] = spec.pts[i][2];
        verts[i].normal[0] = spec.normal[0];
        verts[i].normal[1] = spec.normal[1];
        verts[i].normal[2] = spec.normal[2];
        verts[i].texCoord[0] = uvs[i][0];
        verts[i].texCoord[1] = uvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };

    QrGeometryUploadInfo geom = {};
    geom.uniqueID = spec.uniqueID;
    geom.flags = spec.flags;
    geom.geomType = spec.geomType;
    geom.passThroughType = spec.passThrough;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { spec.color[0], spec.color[1], spec.color[2], 1.0f };
    if (spec.passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT)
    {
        geom.layerColors[1] = { 0.90f, 0.94f, 0.98f, 0.0f };
        geom.layerColors[2] = { 1.5f, spec.glassThickness, 0.0f, 0.0f };
    }
    else
    {
        geom.layerColors[2] = { 0.0f, spec.glassThickness, 0.0f, 0.0f };
    }
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = spec.mat0;
    geom.geomMaterial.layerMaterials[1] = spec.mat1;
    geom.defaultRoughness = spec.roughness;
    geom.defaultMetallicity = spec.metallic;
    geom.defaultEmission = spec.emission;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload smoke quad");
}

struct SmokeHarness
{
    bool Init(const std::string &shaderFolder)
    {
        m_shaderDir = shaderFolder;
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
        if (!m_window.Create())
        {
            return false;
        }
        return CreateRendererInstance() && CreateMaterials() && UploadScene();
    }

    void Shutdown()
    {
        if (m_instance != nullptr)
        {
            if (m_whiteMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_whiteMat);
                m_whiteMat = QR_NO_MATERIAL;
            }
            if (m_paintMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_paintMat);
                m_paintMat = QR_NO_MATERIAL;
            }
            if (m_pomMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_pomMat);
                m_pomMat = QR_NO_MATERIAL;
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        m_window.Destroy();
    }

    QrDrawFrameIlluminationParams MakeBaseIllum() const
    {
        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_TRUE;
        illum.directDiffuseSensitivityToChange = 0.5f;
        illum.indirectDiffuseSensitivityToChange = 0.5f;
        illum.specularSensitivityToChange = 0.5f;
        illum.q2DepthGradMode = 1u;
        illum.reflRefrEarlyOut = QR_TRUE;
        illum.restirCandidates = 8u;
        illum.radianceCacheCellSize = 0.25f;
        illum.radianceCacheLodDistance = 25.6f;
        illum.radianceCacheAge = 30.0f;
        illum.lightVolumeWeight = 0.25f;
        illum.lightVolumeRays = 16u;
        illum.transparencyFroxelQuality = 1u;
        illum.transparencyFroxelBlend = 1.0f;
        return illum;
    }

    void ComputeMovingEye(uint32_t frameOffset, const float eye[3], float outEye[3]) const
    {
        const float dyLinear = (m_eyeStepYLinear != 0.0f)
            ? m_eyeStepYLinear * float(m_frameCounter - m_linearMotionAnchorFrame)
            : 0.0f;
        const bool autoJitter = !m_suppressAutoEyeJitter && m_eyeStepZ == 0.0f && m_eyeStepYLinear == 0.0f;
        outEye[0] = eye[0] + (autoJitter ? 0.01f * float(frameOffset % 4u) : 0.0f);
        outEye[1] = eye[1] + m_eyeStepY * float(frameOffset % 2u) + dyLinear;
        outEye[2] = eye[2] + m_eyeStepZ * float(frameOffset);
    }

    template <typename UploadLightsFn>
    bool RunFramesAndCapture(uint32_t frameCount, const float eye[3],
                             const QrDrawFrameIlluminationParams *pIllum,
                             uint32_t renderWidth, uint32_t renderHeight,
                             bool uploadParticle, UploadLightsFn &&uploadLights,
                             Rgba16fImage &outImage)
    {
        for (uint32_t i = 0; i < frameCount + 6u; i++)
        {
            QrStartFrameInfo start = {};
            start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
            start.maxFrameLatency = 1;
            start.hasFocus = 1;
            if (!CheckQr(qrStartFrame(m_instance, &start), "start frame") ||
                !CheckQr(qrAcquireFrame(m_instance), "acquire frame"))
            {
                return false;
            }

            if (uploadParticle && !UploadLeftParticle())
            {
                return false;
            }

            if (!uploadLights(m_frameCounter))
            {
                return false;
            }

            const bool captureNow = (i + 1u >= frameCount);
            if (!TrySetupReadback(captureNow, outImage))
            {
                return false;
            }

            float movingEye[3] = {};
            ComputeMovingEye(i, eye, movingEye);
            if (!SubmitFrame(movingEye, pIllum, renderWidth, renderHeight))
            {
                return false;
            }

            m_frameCounter++;

            if (m_readbackActive)
            {
                QrBool32 done = QR_FALSE;
                if (!CheckQr(qrGetFrameReadbackStatus(m_instance, m_readbackId, &done),
                             "readback status"))
                {
                    return false;
                }
                if (done != QR_FALSE)
                {
                    m_readbackActive = false;
                    ConvertRgba8BytesToFloats(outImage);
                    return CheckWholeFrameHealth(outImage);
                }
            }
        }
        std::fprintf(stderr, "FAIL: frame readback timed out\n");
        return false;
    }

    uint32_t ValidationErrors() const { return m_validationErrors.load(std::memory_order_relaxed); }
    QrInstance Instance() const { return m_instance; }
    uint32_t FrameCounter() const { return m_frameCounter; }
    void SetEyeStepY(float stepY) { m_eyeStepY = stepY; }
    void SetEyeStepZ(float stepZ) { m_eyeStepZ = stepZ; }
    void StartLinearEyeMotionY(float stepY)
    {
        m_eyeStepYLinear = stepY;
        m_linearMotionAnchorFrame = m_frameCounter;
    }
    void StopLinearEyeMotionY()
    {
        m_eyeStepYLinear = 0.0f;
        m_linearMotionAnchorFrame = 0u;
    }
    uint32_t LinearMotionAnchorFrame() const { return m_linearMotionAnchorFrame; }
    void SetSuppressAutoEyeJitter(bool suppress) { m_suppressAutoEyeJitter = suppress; }
    void SetForceAntiFirefly(bool enable) { m_forceAntiFirefly = enable ? QR_TRUE : QR_FALSE; }
    void SetAdaptedLuminance(float lum) { m_adaptedLuminance = lum; }
    void SetEmissionParams(float mapBoost, float maxScreenColor, float blendStrength)
    {
        m_emissionMapBoost = mapBoost;
        m_emissionMaxScreenColor = maxScreenColor;
        m_emissionBlendStrength = blendStrength;
    }
    void SetDebugDrawFlags(uint32_t flags) { m_debugDrawFlags = flags; }
    void SetTonemapMode(QrTonemapMode mode) { m_tonemapMode = mode; }
    void SetSkyType(QrSkyType type) { m_skyType = type; }
    void SetSkyAppearance(const float color[3], float colorMult, float lightMult)
    {
        std::copy_n(color, 3, m_skyColorDefault);
        m_skyColorMultiplier = colorMult;
        m_skyLightMultiplier = lightMult;
    }
    void ResetSkyAppearance()
    {
        m_skyType = QR_SKY_TYPE_COLOR;
        std::fill_n(m_skyColorDefault, 3, 0.0f);
        m_skyColorMultiplier = 0.0f;
        m_skyLightMultiplier = 0.0f;
    }

    template <typename UploadLightsFn>
    bool CollectRayStatsAtSize(const float eye[3], const QrDrawFrameIlluminationParams *pIllum,
                               uint32_t renderWidth, uint32_t renderHeight,
                               bool uploadParticle, UploadLightsFn &&uploadLights,
                               QrFrameStats &outStats)
    {
        m_debugDrawFlags = QR_DEBUG_DRAW_STATS_BIT;
        for (uint32_t i = 0; i < 6u; i++)
        {
            QrStartFrameInfo start = {};
            start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
            start.maxFrameLatency = 1;
            start.hasFocus = 1;
            if (!CheckQr(qrStartFrame(m_instance, &start), "start ray-stats frame") ||
                !CheckQr(qrAcquireFrame(m_instance), "acquire ray-stats frame") ||
                (uploadParticle && !UploadLeftParticle()) ||
                !uploadLights(m_frameCounter) ||
                !SubmitFrame(eye, pIllum, renderWidth, renderHeight))
            {
                m_debugDrawFlags = 0u;
                return false;
            }
            m_frameCounter++;
        }
        m_debugDrawFlags = 0u;
        outStats = {};
        return CheckQr(qrGetFrameStatsEx(m_instance, &outStats), "get frame ray stats");
    }

    template <typename UploadLightsFn>
    bool CollectRayStats(const float eye[3], const QrDrawFrameIlluminationParams *pIllum,
                         bool uploadParticle, UploadLightsFn &&uploadLights,
                         QrFrameStats &outStats)
    {
        return CollectRayStatsAtSize(eye, pIllum, kWidth, kHeight, uploadParticle, uploadLights, outStats);
    }

    QrMaterial WhiteMat() const { return m_whiteMat; }
    QrMaterial PomMat() const { return m_pomMat; }
    bool RestoreScene() { return UploadScene(); }
    void SetInitialLazyFbBytes(uint64_t bytes) { m_initialLazyFbBytes = bytes; }
    uint64_t InitialLazyFbBytes() const { return m_initialLazyFbBytes; }

private:
    bool CreateRendererInstance()
    {
        if (!Require(m_validationConfig.IsActive(),
                     "VK_LAYER_KHRONOS_validation must be available and enabled"))
        {
            return false;
        }
        std::printf("Vulkan validation: active (VK_LAYER_KHRONOS_validation)\n");

        m_blueNoisePath = "BlueNoise_LDR_RGBA_128.png";
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay idTech8 GPU Smoke";
        info.pAppGUID = "9e2c11ab-7b3c-4f22-910e-idtech8smoke";
        info.pConfigPath = m_validationConfig.ConfigPath();
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pfnPrint = PrintMessage;
        info.pUserPrintData = &m_validationErrors;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = 1;
        info.allowGeometryWithSkyFlag = 1;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = 1;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 256;
        info.textureSamplerForceMinificationFilterLinear = 1;
        info.textureSamplerForceNormalMapFilterLinear = 1;
        info.originalAlbedoAlphaTextureIsSRGB = 1;
        info.overridenAlbedoAlphaTextureIsSRGB = 1;

        if (!CheckQr(qrCreateInstance(&info, &m_instance), "create renderer instance"))
        {
            return false;
        }

        QrSpatialConvention conv = {};
        conv.size = sizeof(QrSpatialConvention);
        conv.version = QR_SPATIAL_CONVENTION_VERSION;
        conv.sceneXAxis = QR_AXIS_POSITIVE_X;
        conv.sceneYAxis = QR_AXIS_POSITIVE_Y;
        conv.sceneZAxis = QR_AXIS_POSITIVE_Z;
        conv.hostIsRightHanded = QR_TRUE;
        return CheckQr(qrSetSpatialConvention(m_instance, &conv), "set spatial convention");
    }

    bool CreateMaterials()
    {
        const uint8_t white[16] = {
            255, 255, 255, 255, 255, 255, 255, 255,
            255, 255, 255, 255, 255, 255, 255, 255,
        };
        const uint8_t paintWhite[16] = {
            235, 235, 235, 200, 235, 235, 235, 200,
            235, 235, 235, 200, 235, 235, 235, 200,
        };

        QrMaterialCreateInfo whiteInfo = {};
        whiteInfo.size = { 2, 2 };
        whiteInfo.textures.pDataAlbedoAlpha = white;
        whiteInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        whiteInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        whiteInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

        QrMaterialCreateInfo paintInfo = whiteInfo;
        paintInfo.textures.pDataAlbedoAlpha = paintWhite;

        std::vector<uint8_t> pomAlbedo(size_t(32u) * 32u * 4u, 225u);
        std::vector<uint8_t> pomNormal(size_t(32u) * 32u * 4u, 0u);
        for (uint32_t y = 0; y < 32u; y++)
        {
            const uint8_t hByte = ((y / 4u) % 2u == 0u) ? 255u : 15u;
            for (uint32_t x = 0; x < 32u; x++)
            {
                const size_t idx = (size_t(y) * 32u + x) * 4u;
                pomAlbedo[idx + 3u] = 255u;
                pomNormal[idx + 0u] = 128u;
                pomNormal[idx + 1u] = 128u;
                pomNormal[idx + 2u] = 255u;
                pomNormal[idx + 3u] = hByte;
            }
        }
        QrMaterialCreateInfo pomInfo = whiteInfo;
        pomInfo.size = { 32, 32 };
        pomInfo.textures.pDataAlbedoAlpha = pomAlbedo.data();
        pomInfo.textures.pDataNormal = pomNormal.data();

        return CheckQr(qrCreateMaterial(m_instance, &whiteInfo, &m_whiteMat), "create white material") &&
               CheckQr(qrCreateMaterial(m_instance, &paintInfo, &m_paintMat), "create paint material") &&
               CheckQr(qrCreateMaterial(m_instance, &pomInfo, &m_pomMat), "create POM material");
    }

    bool UploadScene()
    {
        if (!CheckQr(qrBeginStaticGeometries(m_instance), "begin static geometries"))
        {
            return false;
        }

        const std::array<QuadSpec, 12> quads = { {
            { m_whiteMat, QR_NO_MATERIAL, 1ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -3.2f, -0.5f, 0.0f }, { 3.2f, -0.5f, 0.0f }, { 3.2f, 7.5f, 0.0f }, { -3.2f, 7.5f, 0.0f } },
              { 0.0f, 0.0f, 1.0f }, { 0.65f, 0.65f, 0.65f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 2ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -3.2f, 7.5f, 3.4f }, { 3.2f, 7.5f, 3.4f }, { 3.2f, -0.5f, 3.4f }, { -3.2f, -0.5f, 3.4f } },
              { 0.0f, 0.0f, -1.0f }, { 0.72f, 0.72f, 0.72f }, 0.90f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 3ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -3.2f, -0.5f, 0.0f }, { -3.2f, 7.5f, 0.0f }, { -3.2f, 7.5f, 3.4f }, { -3.2f, -0.5f, 3.4f } },
              { 1.0f, 0.0f, 0.0f }, { 0.70f, 0.30f, 0.28f }, 0.80f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 4ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { 3.2f, 7.5f, 0.0f }, { 3.2f, -0.5f, 0.0f }, { 3.2f, -0.5f, 3.4f }, { 3.2f, 7.5f, 3.4f } },
              { -1.0f, 0.0f, 0.0f }, { 0.28f, 0.38f, 0.70f }, 0.80f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 5ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -3.2f, 7.5f, 0.0f }, { 3.2f, 7.5f, 0.0f }, { 3.2f, 7.5f, 3.4f }, { -3.2f, 7.5f, 3.4f } },
              { 0.0f, -1.0f, 0.0f }, { 0.60f, 0.60f, 0.62f }, 0.80f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 6ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { 3.2f, -0.5f, 0.0f }, { -3.2f, -0.5f, 0.0f }, { -3.2f, -0.5f, 3.4f }, { 3.2f, -0.5f, 3.4f } },
              { 0.0f, 1.0f, 0.0f }, { 0.55f, 0.55f, 0.55f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, m_paintMat, 7ull, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { 0.5f, 2.8f, 1.3f }, { 2.1f, 2.8f, 1.3f }, { 2.1f, 2.8f, 2.3f }, { 0.5f, 2.8f, 2.3f } },
              { 0.0f, -1.0f, 0.0f }, { 0.90f, 0.92f, 0.95f }, 0.08f, 0.0f, 0.0f, 0.02f },
            // Isolated moving-brush minecart bay (Scenario 18d) outside static rooms [-3.2..3.2] and [18..30].
            { m_whiteMat, QR_NO_MATERIAL, 18410ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -26.2f, -1.0f, 0.0f }, { -19.8f, -1.0f, 0.0f }, { -19.8f, 22.0f, 0.0f }, { -26.2f, 22.0f, 0.0f } },
              { 0.0f, 0.0f, 1.0f }, { 0.30f, 0.25f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 18411ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -26.2f, 22.0f, 3.4f }, { -19.8f, 22.0f, 3.4f }, { -19.8f, -1.0f, 3.4f }, { -26.2f, -1.0f, 3.4f } },
              { 0.0f, 0.0f, -1.0f }, { 0.30f, 0.25f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 18412ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -26.2f, -1.0f, 0.0f }, { -26.2f, 22.0f, 0.0f }, { -26.2f, 22.0f, 3.4f }, { -26.2f, -1.0f, 3.4f } },
              { 1.0f, 0.0f, 0.0f }, { 0.35f, 0.20f, 0.18f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 18413ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -19.8f, 22.0f, 0.0f }, { -19.8f, -1.0f, 0.0f }, { -19.8f, -1.0f, 3.4f }, { -19.8f, 22.0f, 3.4f } },
              { -1.0f, 0.0f, 0.0f }, { 0.35f, 0.20f, 0.18f }, 0.85f, 0.0f, 0.0f, 0.0f },
            { m_whiteMat, QR_NO_MATERIAL, 18414ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -26.2f, 22.0f, 0.0f }, { -19.8f, 22.0f, 0.0f }, { -19.8f, 22.0f, 3.4f }, { -26.2f, 22.0f, 3.4f } },
              { 0.0f, -1.0f, 0.0f }, { 0.30f, 0.25f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f },
        } };

        for (const QuadSpec &spec : quads)
        {
            if (!UploadQuad(m_instance, spec))
            {
                return false;
            }
        }

        const std::array<QuadSpec, 4> cartQuads = { {
            { m_whiteMat, QR_NO_MATERIAL, 18401ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -23.85f, 1.8f, 1.05f }, { -23.85f, 4.5f, 1.05f }, { -23.85f, 4.5f, 1.55f }, { -23.85f, 1.8f, 1.55f } },
              { 1.0f, 0.0f, 0.0f }, { 0.65f, 0.65f, 0.65f }, 0.55f, 0.0f, 0.0f, 0.0f,
              QR_GEOMETRY_TYPE_STATIC_MOVABLE },
            { m_whiteMat, QR_NO_MATERIAL, 18402ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -23.85f, 1.0f, 0.55f }, { -22.15f, 1.0f, 0.55f }, { -22.15f, 4.7f, 0.55f }, { -23.85f, 4.7f, 0.55f } },
              { 0.0f, 0.0f, 1.0f }, { 0.60f, 0.60f, 0.60f }, 0.65f, 0.0f, 0.0f, 0.0f,
              QR_GEOMETRY_TYPE_STATIC_MOVABLE },
            { m_whiteMat, QR_NO_MATERIAL, 18403ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
              { { -23.65f, 4.5f, 0.55f }, { -22.35f, 4.5f, 0.55f }, { -22.35f, 4.5f, 2.25f }, { -23.65f, 4.5f, 2.25f } },
              { 0.0f, -1.0f, 0.0f }, { 0.65f, 0.65f, 0.65f }, 0.55f, 0.0f, 0.0f, 0.0f,
              QR_GEOMETRY_TYPE_STATIC_MOVABLE },
            { m_whiteMat, QR_NO_MATERIAL, 18404ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
              QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT,
              { { -23.22f, 4.48f, 1.18f }, { -22.78f, 4.48f, 1.18f }, { -22.78f, 4.48f, 1.62f }, { -23.22f, 4.48f, 1.62f } },
              { 0.0f, -1.0f, 0.0f }, { 0.80f, 1.00f, 0.15f }, 0.50f, 0.0f, 24.0f, 0.0f,
              QR_GEOMETRY_TYPE_STATIC_MOVABLE },
        } };
        for (const QuadSpec &spec : cartQuads)
        {
            if (!UploadQuad(m_instance, spec))
            {
                return false;
            }
        }
        return CheckQr(qrSubmitStaticGeometries(m_instance), "submit static geometries");
    }

    bool UploadLeftParticle()
    {
        QrParticlePoint particle = {};
        particle.position[0] = -1.1f;
        particle.position[1] = 2.8f;
        particle.position[2] = 1.85f;
        particle.packedColor = 0xE0E0E0E0u;
        particle.size = 0.9f;
        particle.cluster = 1u;

        QrParticleUploadInfo info = {};
        info.pPoints = &particle;
        info.count = 1u;
        info.material = m_whiteMat;
        info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                             QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                             QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                             QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
        info.smokeLook = { { 0.0f, 1.0f, 4.0f, 0.0f } };
        info.viewRight = { { 1.0f, 0.0f, 0.0f } };
        info.viewUp = { { 0.0f, 0.0f, 1.0f } };
        return CheckQr(qrUploadParticles(m_instance, &info), "upload smoke particle");
    }

    bool TrySetupReadback(bool captureNow, Rgba16fImage &outImage)
    {
        if (!captureNow || m_readbackActive)
        {
            return true;
        }
        uint32_t rowPitch = 0u;
        uint64_t bufferSize = 0u;
        if (!CheckQr(qrGetFrameReadbackRequirements(m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
                                                    QR_TRUE, &outImage.width, &outImage.height,
                                                    &rowPitch, &bufferSize),
                     "get readback requirements"))
        {
            return false;
        }
        m_readbackRowPitch = rowPitch;
        m_readbackRaw.assign(size_t(bufferSize), 0u);
        outImage.rgba.assign(size_t(outImage.width) * outImage.height * 4u, 0.0f);

        QrFrameReadbackInfo rb = {};
        rb.width = outImage.width;
        rb.height = outImage.height;
        rb.rowPitch = rowPitch;
        rb.bufferSize = bufferSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackRaw.data();
        rb.frameId = QR_FRAME_ID_LATEST;

        const QrResult res = qrRequestFrameReadback(m_instance, &rb, &m_readbackId);
        if (res == QR_SUCCESS)
        {
            m_readbackActive = true;
            return true;
        }
        return res == QR_READBACK_BUSY ? true : CheckQr(res, "request frame readback");
    }

    void ConvertRgba8BytesToFloats(Rgba16fImage &outImage) const
    {
        for (uint32_t y = 0; y < outImage.height; y++)
        {
            const uint8_t *row = m_readbackRaw.data() + size_t(y) * m_readbackRowPitch;
            for (uint32_t x = 0; x < outImage.width; x++)
            {
                const size_t srcIdx = size_t(x) * 4u;
                const size_t dstIdx = (size_t(y) * outImage.width + x) * 4u;
                for (int c = 0; c < 4; c++)
                {
                    outImage.rgba[dstIdx + size_t(c)] = float(row[srcIdx + size_t(c)]) / 255.0f;
                }
            }
        }
    }

    bool CheckWholeFrameHealth(const Rgba16fImage &img) const
    {
        const RoiStats whole = AnalyzeRoi(img, 0u, 0u, img.width, img.height);
        return Require(m_validationErrors == 0u, "zero Vulkan/NVRHI validation errors") &&
               Require(whole.nonFiniteCount == 0u, "zero NaN/Inf pixels in frame readback");
    }

    bool SubmitFrame(const float eye[3], const QrDrawFrameIlluminationParams *pIllum,
                     uint32_t renderWidth, uint32_t renderHeight)
    {
        const float target[3] = { eye[0], eye[1] + 5.8f, eye[2] };

        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { renderWidth, renderHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = m_skyType;
        sky.skyColorDefault = { { m_skyColorDefault[0], m_skyColorDefault[1], m_skyColorDefault[2] } };
        sky.skyColorMultiplier = m_skyColorMultiplier;
        sky.skyLightMultiplier = m_skyLightMultiplier;

        QrDrawFrameTexturesParams tex = {};
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.emissionMapBoost = m_emissionMapBoost;
        tex.emissionMaxScreenColor = m_emissionMaxScreenColor;
        tex.emissionBlendStrength = m_emissionBlendStrength;
        tex.minRoughness = 0.05f;
        std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

        QrDrawFrameReflectRefractParams rr = {};
        rr.maxReflectRefractDepth = 2u;
        rr.indexOfRefractionGlass = 1.5f;
        rr.indexOfRefractionWater = 1.33f;
        rr.glassParticles = QR_TRUE;

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = (m_tonemapMode == QR_TONEMAP_MODE_AGX) ? 20.0f : 8.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = (m_tonemapMode == QR_TONEMAP_MODE_AGX) ? 0.8f : 1.0f;
        tm.minAdaptedLuminance = m_adaptedLuminance;
        tm.maxAdaptedLuminance = m_adaptedLuminance;
        tm.tonemapType = static_cast<uint32_t>(m_tonemapMode);

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        QrDrawFrameDebugParams dbg = { m_debugDrawFlags };
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.pDebugParams = m_debugDrawFlags != 0u ? &dbg : nullptr;
        draw.currentTime = double(m_frameCounter) / 60.0;
        draw.disableEyeAdaptation = 1;
        draw.forceAntiFirefly = m_forceAntiFirefly;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pReflectRefractParams = &rr;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = pIllum;
        return CheckQr(qrDrawFrame(m_instance, &draw), "draw idTech8 smoke frame");
    }

    qray::test::ScopedVulkanValidationConfig m_validationConfig{ "idtech8_lighting" };
    std::string m_shaderDir;
    std::string m_blueNoisePath;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_whiteMat = QR_NO_MATERIAL;
    QrMaterial m_paintMat = QR_NO_MATERIAL;
    QrMaterial m_pomMat = QR_NO_MATERIAL;
    std::atomic<uint32_t> m_validationErrors{ 0u };
    uint32_t m_frameCounter = 0u;
    uint32_t m_readbackRowPitch = 0u;
    uint64_t m_readbackId = 0ull;
    bool m_readbackActive = false;
    uint32_t m_debugDrawFlags = 0u;
    QrTonemapMode m_tonemapMode = QR_TONEMAP_MODE_OFF;
    float m_eyeStepY = 0.0f;
    float m_eyeStepYLinear = 0.0f;
    float m_eyeStepZ = 0.0f;
    uint32_t m_linearMotionAnchorFrame = 0u;
    bool m_suppressAutoEyeJitter = false;
    QrBool32 m_forceAntiFirefly = QR_FALSE;
    float m_adaptedLuminance = 0.25f;
    float m_emissionMapBoost = 0.0f;
    float m_emissionMaxScreenColor = 0.0f;
    float m_emissionBlendStrength = 0.0f;
    QrSkyType m_skyType = QR_SKY_TYPE_COLOR;
    float m_skyColorDefault[3] = { 0.0f, 0.0f, 0.0f };
    float m_skyColorMultiplier = 0.0f;
    float m_skyLightMultiplier = 0.0f;
    uint64_t m_initialLazyFbBytes = 0ull;
    std::vector<uint8_t> m_readbackRaw;
};

bool UploadSpherical(QrInstance instance, uint64_t uniqueID, const float pos[3],
                     const float color[3], float radius)
{
    QrSphericalLightUploadInfo light = {};
    light.uniqueID = uniqueID;
    light.color = { { color[0], color[1], color[2] } };
    light.position = { { pos[0], pos[1], pos[2] } };
    light.radius = radius;
    return CheckQr(qrUploadSphericalLight(instance, &light), "upload spherical light");
}

bool UploadUpSpot(QrInstance instance, uint64_t uniqueID, const float pos[3], const float color[3])
{
    QrSpotLightUploadInfo spot = {};
    spot.uniqueID = uniqueID;
    spot.color = { { color[0], color[1], color[2] } };
    spot.position = { { pos[0], pos[1], pos[2] } };
    spot.direction = { { 0.0f, 0.0f, 1.0f } };
    spot.radius = 0.20f;
    spot.angleInner = 0.45f;
    spot.angleOuter = 0.90f;
    return CheckQr(qrUploadSpotLight(instance, &spot), "upload spot light");
}

bool RunScenario1DefaultOn(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadMixedLights = [&](uint32_t) -> bool {
        const float sphPos[3] = { -1.2f, 3.6f, 2.4f };
        const float sphCol[3] = { 12.0f, 10.0f, 8.0f };
        const float spotPos[3] = { 1.1f, 3.8f, 2.3f };
        const float spotCol[3] = { 14.0f, 14.0f, 12.0f };
        QrPolygonalLightUploadInfo poly = {};
        poly.uniqueID = 103ull;
        poly.color = { { 6.0f, 5.0f, 4.0f } };
        poly.positions[0] = { { -0.4f, 5.0f, 2.9f } };
        poly.positions[1] = { { 0.4f, 5.0f, 2.9f } };
        poly.positions[2] = { { 0.0f, 5.4f, 2.9f } };
        return UploadSpherical(h.Instance(), 101ull, sphPos, sphCol, 0.2f) &&
               UploadUpSpot(h.Instance(), 102ull, spotPos, spotCol) &&
               CheckQr(qrUploadPolygonalLight(h.Instance(), &poly), "upload poly light");
    };

    Rgba16fImage imgNull;
    if (!h.RunFramesAndCapture(6u, eye, nullptr, kWidth, kHeight, true, uploadMixedLights, imgNull))
    {
        return false;
    }
    QrIdTech8GpuTimings initialTimings = {};
    if (!CheckQr(qrGetIdTech8GpuTimings(h.Instance(), &initialTimings), "get initial W3.6 GPU timings"))
    {
        return false;
    }
    h.SetInitialLazyFbBytes(initialTimings.framebufferAllocatedBytes);
    const RoiStats sNull = AnalyzeRoi(imgNull, 60u, 40u, 580u, 320u);

    QrDrawFrameIlluminationParams zeroIllum = {};
    Rgba16fImage imgZero;
    if (!h.RunFramesAndCapture(4u, eye, &zeroIllum, kWidth, kHeight, true, uploadMixedLights, imgZero))
    {
        return false;
    }
    const RoiStats sZero = AnalyzeRoi(imgZero, 60u, 40u, 580u, 320u);
    std::printf("Scenario 1 (Default-ON): nullLum=%.4f zeroLum=%.4f\n", sNull.meanLum, sZero.meanLum);
    return Require(sNull.meanLum > 1e-3 && sZero.meanLum > 1e-3, "Scenario 1 non-trivial illumination");
}

bool RunScenario2DenseLightGrid(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_FALSE;

    Rgba16fImage imgDark;
    auto noLights = [](uint32_t) -> bool { return true; };
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, noLights, imgDark))
    {
        return false;
    }
    const RoiStats darkStats = AnalyzeRoi(imgDark, 120u, 180u, 520u, 320u);

    auto uploadDenseLights = [&](uint32_t) -> bool {
        for (uint32_t i = 0; i < 180u; i++)
        {
            const uint32_t colIdx = i % 6u;
            const uint32_t rowIdx = (i / 6u) % 6u;
            const uint32_t layerIdx = i / 36u;
            const float px = -2.2f + float(colIdx) * 0.85f;
            const float py = 2.6f + float(rowIdx) * 0.65f;
            const float pz = 0.6f + float(layerIdx) * 0.45f;
            const float pos[3] = { px, py, pz };
            const float col[3] = { 0.35f, 0.30f, 0.25f };
            if (!UploadSpherical(h.Instance(), 2000ull + i, pos, col, 0.14f))
            {
                return false;
            }
        }
        return true;
    };

    Rgba16fImage imgLit;
    if (!h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadDenseLights, imgLit))
    {
        return false;
    }

    QrLightGridStats gridStats = {};
    if (!CheckQr(qrGetLightGridStats(h.Instance(), &gridStats), "get light grid stats"))
    {
        return false;
    }

    const float cs = gridStats.cellSize[0] > 0.0f ? gridStats.cellSize[0] : 2.0f;
    const uint32_t cx = uint32_t(std::clamp(int(std::floor((0.0f - gridStats.origin[0].data[0]) / cs)), 0, 15));
    const uint32_t cy = uint32_t(std::clamp(int(std::floor((3.5f - gridStats.origin[0].data[1]) / cs)), 0, 15));
    const uint32_t cz = uint32_t(std::clamp(int(std::floor((1.5f - gridStats.origin[0].data[2]) / cs)), 0, 15));
    const uint32_t queryCell = (cz * 16u + cy) * 16u + cx;

    std::array<uint64_t, 128> listIds = {};
    uint32_t listCount = 0u;
    if (!CheckQr(qrGetLightGridList(h.Instance(), queryCell, listIds.data(), 128u, &listCount),
                 "get light grid cell list"))
    {
        return false;
    }

    const RoiStats litStats = AnalyzeRoi(imgLit, 120u, 180u, 520u, 320u);
    std::printf("Scenario 2 (Dense Grid): sources=%u cellsWithTail=%u tailEntries=%u candMax=%u listCount=%u litLum=%.4f darkLum=%.4f\n",
                gridStats.sources, gridStats.cellsWithTail, gridStats.tailEntries,
                gridStats.candidateMax, listCount, litStats.meanLum, darkStats.meanLum);

    return Require(gridStats.enabled != 0u && gridStats.sources >= 180u, "Scenario 2 grid enabled & sources >= 180") &&
           Require(listCount == 128u, "Scenario 2 occupied cell capped at 128 IDs") &&
           Require(gridStats.cellsWithTail > 0u && gridStats.tailEntries > 0u, "Scenario 2 tail reservoir populated") &&
           Require(gridStats.candidateMax >= 180u, "Scenario 2 candidateMax >= 180") &&
           Require(litStats.meanLum > darkStats.meanLum + 0.01, "Scenario 2 dense lights brighten scene");
}

bool RunScenario3RestirChurn(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.restirCandidates = 16u;

    auto uploadChurnLights = [&](uint32_t frame) -> bool {
        for (uint32_t i = 0; i < 12u; i++)
        {
            const float pos[3] = { -2.0f + float(i) * 0.35f, 4.5f, 2.5f };
            const float col[3] = { 2.5f, 2.0f, 1.5f };
            if (!UploadSpherical(h.Instance(), 5000ull + uint64_t(frame) * 32ull + i, pos, col, 0.16f))
            {
                return false;
            }
        }
        for (uint32_t i = 0; i < 8u; i++)
        {
            const float pos[3] = { -1.8f + float(i) * 0.5f, 3.8f, 1.6f };
            const float col[3] = { 3.5f, 3.2f, 2.8f };
            if (!UploadSpherical(h.Instance(), 1000ull + i, pos, col, 0.18f))
            {
                return false;
            }
        }
        return true;
    };

    Rgba16fImage img;
    if (!h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadChurnLights, img))
    {
        return false;
    }
    const RoiStats s = AnalyzeRoi(img, 120u, 180u, 520u, 320u);
    std::printf("Scenario 3 (Direct ReSTIR prevToCur churn): meanLum=%.4f\n", s.meanLum);
    return Require(s.meanLum > 1e-3 && s.meanLum < 200.0, "Scenario 3 bounded finite ReSTIR luminance");
}

bool RunScenario4VolumesAndCache(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    const float jumpEye[3] = { 0.0f, 20.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.lightVolumeWeight = 0.8f;
    illum.lightVolumeRays = 32u;
    illum.lightVolumeLocalCount = 2u;
    illum.lightVolumeLocal[0] = { { { -1.2f, 4.0f, 1.6f } }, 6.0f };
    illum.lightVolumeLocal[1] = { { { 1.2f, 4.0f, 1.6f } }, 6.0f };

    auto uploadUpLights = [&](uint32_t) -> bool {
        const float p0[3] = { -1.0f, 3.8f, 2.4f };
        const float p1[3] = { 1.0f, 3.8f, 2.4f };
        const float col[3] = { 40.0f, 36.0f, 30.0f };
        return UploadUpSpot(h.Instance(), 7001ull, p0, col) &&
               UploadUpSpot(h.Instance(), 7002ull, p1, col);
    };

    illum.radianceCacheSplitEnabled = 0u;
    Rgba16fImage imgMono;
    if (!h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgMono))
    {
        return false;
    }

    illum.radianceCacheSplitEnabled = 1u;
    Rgba16fImage imgSplit;
    if (!h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgSplit))
    {
        return false;
    }

    Rgba16fImage imgJump;
    if (!h.RunFramesAndCapture(2u, jumpEye, &illum, kWidth, kHeight, false, uploadUpLights, imgJump) ||
        !h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgJump))
    {
        return false;
    }

    const RoiStats sMono = AnalyzeRoi(imgMono, 160u, 240u, 480u, 330u);
    const RoiStats sSplit = AnalyzeRoi(imgSplit, 160u, 240u, 480u, 330u);
    const RoiStats sJump = AnalyzeRoi(imgJump, 160u, 240u, 480u, 330u);
    std::printf("Scenario 4 (Volumes + Cache): mono=%.4f split=%.4f postSnap=%.4f\n",
                sMono.meanLum, sSplit.meanLum, sJump.meanLum);
    return Require(sMono.meanLum > 1e-3 && sSplit.meanLum > 1e-3 && sJump.meanLum > 1e-3,
                   "Scenario 4 monolithic, split, and snap clear all illuminate");
}

bool RunScenario5RestirGiAndResize(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 1u;

    auto uploadUpLights = [&](uint32_t) -> bool {
        const float p0[3] = { 0.0f, 3.8f, 2.4f };
        const float col[3] = { 55.0f, 50.0f, 44.0f };
        return UploadUpSpot(h.Instance(), 8001ull, p0, col);
    };

    Rgba16fImage imgFull;
    Rgba16fImage imgHalf;
    Rgba16fImage imgOff;
    Rgba16fImage imgResized;
    Rgba16fImage imgRestored;

    if (!h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgFull))
    {
        return false;
    }

    illum.giBounceRays = 0.5f;
    if (!h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgHalf))
    {
        return false;
    }

    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 0u;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgOff))
    {
        return false;
    }

    illum.restirGiEnabled = 1u;
    if (!h.RunFramesAndCapture(4u, eye, &illum, 480u, 270u, false, uploadUpLights, imgResized) ||
        !h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadUpLights, imgRestored))
    {
        return false;
    }

    const RoiStats sFull = AnalyzeRoi(imgFull, 160u, 240u, 480u, 330u);
    const RoiStats sHalf = AnalyzeRoi(imgHalf, 160u, 240u, 480u, 330u);
    const RoiStats sOff = AnalyzeRoi(imgOff, 160u, 240u, 480u, 330u);
    const RoiStats sRes = AnalyzeRoi(imgRestored, 160u, 240u, 480u, 330u);
    std::printf("Scenario 5 (ReSTIR GI): full=%.4f half=%.4f offStandIn=%.4f postResize=%.4f\n",
                sFull.meanLum, sHalf.meanLum, sOff.meanLum, sRes.meanLum);
    return Require(sFull.meanLum > 1e-3 && sHalf.meanLum > 1e-3, "Scenario 5 full & half-res GI active") &&
           Require(sOff.meanLum > 1e-3, "Scenario 5 indirect pass stays active with restirGiEnabled=0 stand-in") &&
           Require(sRes.meanLum > 1e-3, "Scenario 5 resize recovery valid");
}

bool RunScenario6FroxelFallbackPreservation(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 1u;
    illum.lightVolumeEnabled = 0u;
    illum.radianceCacheEnabled = 0u;
    illum.radianceCacheSplitEnabled = 0u;
    illum.transparencyFroxelQuality = 1u;
    illum.transparencyFroxelBlend = 1.0f;

    auto uploadIndirectOnlyLight = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 4.0f, 2.4f };
        const float spotCol[3] = { 60.0f, 52.0f, 44.0f };
        return UploadUpSpot(h.Instance(), 9101ull, spotPos, spotCol);
    };

    illum.transparencyFroxelEnabled = 0u;
    Rgba16fImage imgOff;
    if (!h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, true, uploadIndirectOnlyLight, imgOff))
    {
        return false;
    }

    illum.transparencyFroxelEnabled = 1u;
    Rgba16fImage imgOnNoVol;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadIndirectOnlyLight, imgOnNoVol))
    {
        return false;
    }

    const RoiStats offPart = AnalyzeRoi(imgOff, 160u, 88u, 216u, 140u);
    const RoiStats onPart = AnalyzeRoi(imgOnNoVol, 160u, 88u, 216u, 140u);
    const RoiStats offGlass = AnalyzeRoi(imgOff, 415u, 90u, 535u, 155u);
    const RoiStats onGlass = AnalyzeRoi(imgOnNoVol, 415u, 90u, 535u, 155u);
    std::printf("Scenario 6 (lightVolume=0 + froxel=1 fallback): part %.4f->%.4f glass %.4f->%.4f\n",
                offPart.meanLum, onPart.meanLum, offGlass.meanLum, onGlass.meanLum);

    const bool partPreserved = onPart.meanLum > 1e-3 && onPart.meanLum >= offPart.meanLum * 0.65;
    const bool glassPreserved = onGlass.meanLum > 1e-4 && onGlass.meanLum >= offGlass.meanLum * 0.65;
    return Require(partPreserved, "Scenario 6 particle fallback ambient preserved when lightVolume=0") &&
           Require(glassPreserved, "Scenario 6 glass-paint fallback ambient preserved when lightVolume=0");
}

bool RunScenario6MovingFroxelFreshness(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    constexpr float kCellCrossStepY = 0.55f;
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelBlend = 1.0f;

    auto uploadFroxelLights = [&](uint32_t) -> bool {
        const float pPart[3] = { -1.1f, 2.8f, 2.4f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.4f };
        const float colPart[3] = { 8.0f, 3.0f, 2.0f };
        const float colGlass[3] = { 2.0f, 4.0f, 9.0f };
        return UploadSpherical(h.Instance(), 9001ull, pPart, colPart, 0.2f) &&
               UploadSpherical(h.Instance(), 9002ull, pGlass, colGlass, 0.2f);
    };

    // Baseline at moving camera with froxels off, plus warmup at tier 0 before switching tiers.
    h.SetEyeStepY(kCellCrossStepY);
    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelQuality = 0u;
    Rgba16fImage imgBaseMoved;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgBaseMoved))
    {
        h.SetEyeStepY(0.0f);
        return false;
    }

    // Immediately switch from tier 0 to tier 1 (triggering froxel reallocation + clear) while
    // crossing a 0.5 m froxel cell boundary on frame 1 so GlassPaint must see freshly filled froxels.
    illum.transparencyFroxelEnabled = 2u;
    illum.transparencyFroxelQuality = 1u;
    Rgba16fImage imgGreenFirst;
    if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgGreenFirst))
    {
        h.SetEyeStepY(0.0f);
        return false;
    }

    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelQuality = 2u;
    Rgba16fImage imgLitMoved;
    if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgLitMoved))
    {
        h.SetEyeStepY(0.0f);
        return false;
    }
    h.SetEyeStepY(0.0f);

    const RoiStats baseGlass = AnalyzeRoi(imgBaseMoved, 415u, 90u, 535u, 155u);
    const RoiStats greenGlass = AnalyzeRoi(imgGreenFirst, 415u, 90u, 535u, 155u);
    const RoiStats litPart = AnalyzeRoi(imgLitMoved, 160u, 88u, 216u, 140u);
    const RoiStats litGlass = AnalyzeRoi(imgLitMoved, 415u, 90u, 535u, 155u);
    std::printf("Scenario 6 (Moving froxel freshness): glassG %.4f->%.4f litPart=%.4f litGlass=%.4f\n",
                baseGlass.meanG, greenGlass.meanG, litPart.meanLum, litGlass.meanLum);

    return Require(greenGlass.meanG - baseGlass.meanG > 0.05,
                   "Scenario 6 moving-camera glass-paint sees fresh froxels on tier-switch frame") &&
           Require(litPart.meanLum > 1e-4 && litGlass.meanLum > 1e-4,
                   "Scenario 6 moving-camera froxels stay lit across cell crossings");
}

bool RunScenario6WallAndGlassFroxels(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 0u;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelQuality = 1u;
    illum.transparencyFroxelBlend = 1.0f;

    auto uploadDark = [&](uint32_t) -> bool { return true; };
    auto uploadOutsideWallLight = [&](uint32_t) -> bool {
        // Strictly outside left opaque wall at x = -3.2; must not bleed onto left particle.
        const float pOut[3] = { -4.4f, 2.8f, 1.85f };
        const float colOut[3] = { 0.0f, 120.0f, 120.0f };
        return UploadSpherical(h.Instance(), 9051ull, pOut, colOut, 0.25f);
    };
    auto uploadBehindGlassLight = [&](uint32_t) -> bool {
        // Behind painted glass quad (y = 2.8, x in [0.5, 2.1], z in [1.3, 2.3]); must pass glass.
        const float pGlass[3] = { 1.3f, 4.0f, 1.80f };
        const float colGlass[3] = { 36.0f, 24.0f, 8.0f };
        return UploadSpherical(h.Instance(), 9052ull, pGlass, colGlass, 0.25f);
    };

    Rgba16fImage imgDark, imgWall, imgBehindGlass;
    if (!h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, true, uploadDark, imgDark) ||
        !h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, true, uploadOutsideWallLight, imgWall) ||
        !h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, true, uploadBehindGlassLight, imgBehindGlass))
    {
        return false;
    }

    const RoiStats darkPart = AnalyzeRoi(imgDark, 160u, 88u, 216u, 140u);
    const RoiStats wallPart = AnalyzeRoi(imgWall, 160u, 88u, 216u, 140u);
    const RoiStats darkGlass = AnalyzeRoi(imgDark, 415u, 90u, 535u, 155u);
    const RoiStats litGlass = AnalyzeRoi(imgBehindGlass, 415u, 90u, 535u, 155u);
    std::printf("Scenario 6 (Wall/Glass froxels): partWall=%.4f (dark=%.4f) glassBehind=%.4f (dark=%.4f)\n",
                wallPart.meanLum, darkPart.meanLum, litGlass.meanLum, darkGlass.meanLum);

    return Require(std::fabs(wallPart.meanLum - darkPart.meanLum) < 0.02,
                   "Scenario 6 Chebyshev+shadow rejects bright lamp behind opaque wall") &&
           Require(litGlass.meanLum > darkGlass.meanLum + 0.01,
                   "Scenario 6 lamp behind glass illuminates painted glass via froxels");
}

bool RunScenario6Froxels(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelBlend = 1.0f;

    auto uploadFroxelLights = [&](uint32_t) -> bool {
        const float pPart[3] = { -1.1f, 2.8f, 2.4f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.4f };
        const float colPart[3] = { 0.03f, 0.012f, 0.01f };
        const float colGlass[3] = { 0.20f, 0.40f, 0.90f };
        return UploadSpherical(h.Instance(), 9001ull, pPart, colPart, 0.2f) &&
               UploadSpherical(h.Instance(), 9002ull, pGlass, colGlass, 0.2f);
    };

    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelQuality = 1u;
    Rgba16fImage imgOff;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgOff))
    {
        return false;
    }
    const RoiStats basePart = AnalyzeRoi(imgOff, 160u, 88u, 216u, 140u);
    const RoiStats baseGlass = AnalyzeRoi(imgOff, 415u, 90u, 535u, 155u);

    illum.transparencyFroxelEnabled = 2u;
    illum.transparencyFroxelQuality = 1u;
    Rgba16fImage imgGreen;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgGreen))
    {
        return false;
    }
    const RoiStats greenPart = AnalyzeRoi(imgGreen, 160u, 88u, 216u, 140u);
    const RoiStats greenGlass = AnalyzeRoi(imgGreen, 415u, 90u, 535u, 155u);
    std::printf("Scenario 6 (Froxels dev green): partG %.4f->%.4f glassG %.4f->%.4f\n",
                basePart.meanG, greenPart.meanG, baseGlass.meanG, greenGlass.meanG);

    if (!Require(greenPart.meanG - basePart.meanG > 0.05, "Scenario 6 particle froxel green signal") ||
        !Require(greenGlass.meanG - baseGlass.meanG > 0.05, "Scenario 6 glass-paint froxel green signal"))
    {
        return false;
    }

    illum.transparencyFroxelEnabled = 1u;
    for (uint32_t tier = 0u; tier < 3u; tier++)
    {
        illum.transparencyFroxelQuality = tier;
        Rgba16fImage imgTier;
        if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadFroxelLights, imgTier))
        {
            return false;
        }
        const RoiStats sPart = AnalyzeRoi(imgTier, 160u, 88u, 216u, 140u);
        const RoiStats sGlass = AnalyzeRoi(imgTier, 415u, 90u, 535u, 155u);
        std::printf("Scenario 6 (Froxels tier %u): partLum=%.4f glassLum=%.4f\n",
                    tier, sPart.meanLum, sGlass.meanLum);
        if (!Require(sPart.meanLum > 1e-4 && sGlass.meanLum > 1e-4, "Scenario 6 froxel tier lit"))
        {
            return false;
        }
    }

    return RunScenario6FroxelFallbackPreservation(h) &&
           RunScenario6MovingFroxelFreshness(h) &&
           RunScenario6WallAndGlassFroxels(h);
}

bool UploadLitParticleSprite(QrInstance instance, QrMaterial mat, const float pos[3],
                             float size, float directStrength, float lightGain)
{
    QrParticlePoint pt = {};
    pt.position[0] = pos[0];
    pt.position[1] = pos[1];
    pt.position[2] = pos[2];
    pt.packedColor = 0xE8E8E8E8u;
    pt.size = size;
    pt.cluster = 1u;

    QrParticleUploadInfo info = {};
    info.pPoints = &pt;
    info.count = 1u;
    info.material = mat;
    info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                         QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                         QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                         QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
    info.smokeLook = { { 0.0f, directStrength, lightGain, 0.0f } };
    info.viewRight = { { 1.0f, 0.0f, 0.0f } };
    info.viewUp = { { 0.0f, 0.0f, 1.0f } };
    return CheckQr(qrUploadParticles(instance, &info), "upload lit particle sprite");
}

bool UploadSmokePuff(QrInstance instance, QrMaterial mat, const float center[3],
                     float radius, float alpha, float density)
{
    static constexpr float kCorners[4][2] = {
        { -1.0f, -1.0f }, { 1.0f, -1.0f }, { 1.0f, 1.0f }, { -1.0f, 1.0f }
    };
    static constexpr uint32_t kIndices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = center[0];
        verts[i].position[1] = center[1];
        verts[i].position[2] = center[2];
        verts[i].normal[0] = 0.05f;
        verts[i].normal[1] = radius;
        verts[i].normal[2] = 1.0f;
        verts[i].texCoord[0] = kCorners[i][0];
        verts[i].texCoord[1] = kCorners[i][1];
        verts[i].texCoordLayer1[0] = alpha;
        verts[i].texCoordLayer1[1] = density;
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }

    QrRasterizedGeometryUploadInfo info = {};
    info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    info.vertexCount = 4u;
    info.pVertices = verts;
    info.indexCount = 6u;
    info.pIndices = kIndices;
    MakeIdentityTransform(info.transform);
    info.color = { { 1.0f, 1.0f, 1.0f, 1.0f } };
    info.texCoordScale[0] = 1.0f;
    info.texCoordScale[1] = 1.0f;
    info.material = mat;
    info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                         QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                         QR_RASTERIZED_GEOMETRY_STATE_SMOKE;
    info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    info.smokeNoise = { { 1.2f, 2.4f, 4.8f, 0.0f } };
    info.smokeLook = { { 0.05f, 0.0f, 1.1f, 1.8f } };
    return CheckQr(qrUploadRasterizedGeometry(instance, &info, nullptr, nullptr), "upload smoke puff");
}

bool UploadWaterQuadWithParams(QrInstance instance, QrMaterial mat, uint64_t uniqueID)
{
    static constexpr float kPts[4][3] = {
        { -1.8f, 1.8f, 0.65f }, {  1.8f, 1.8f, 0.65f },
        {  1.8f, 5.2f, 0.65f }, { -1.8f, 5.2f, 0.65f },
    };
    static constexpr float kUvs[4][2] = {
        { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
    };
    static constexpr uint32_t kIndices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = kPts[i][0];
        verts[i].position[1] = kPts[i][1];
        verts[i].position[2] = kPts[i][2];
        verts[i].normal[2] = 1.0f;
        verts[i].texCoord[0] = kUvs[i][0];
        verts[i].texCoord[1] = kUvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }

    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4u;
    geom.pVertices = verts;
    geom.indexCount = 6u;
    geom.pIndices = kIndices;
    geom.layerColors[0] = { 0.85f, 0.90f, 0.92f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.defaultRoughness = 0.08f;
    geom.waterParams.mode = QR_WATER_MODE_VOLUME;
    geom.waterParams.useCustomColor = QR_TRUE;
    geom.waterParams.color = { { 0.72f, 0.85f, 0.92f } };
    geom.waterParams.transparency = 0.85f;
    geom.waterParams.ior = 1.333f;
    geom.waterParams.reflection = 0.5f;
    geom.waterParams.waveStrength = 0.1f;
    geom.waterParams.textureBlend = 0.85f;
    geom.waterParams.foamIntensity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload water quad with params");
}

bool UploadLitParticleQuad(QrInstance instance, QrMaterial mat, const float center[3],
                           float halfSize, float directStrength, float lightGain)
{
    static constexpr float kUvs[4][2] = {
        { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f }
    };
    static constexpr uint32_t kIndices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    const float offsets[4][2] = {
        { -halfSize, -halfSize }, { halfSize, -halfSize },
        {  halfSize,  halfSize }, { -halfSize,  halfSize },
    };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = center[0] + offsets[i][0];
        verts[i].position[1] = center[1];
        verts[i].position[2] = center[2] + offsets[i][1];
        verts[i].normal[1] = -1.0f;
        verts[i].texCoord[0] = kUvs[i][0];
        verts[i].texCoord[1] = kUvs[i][1];
        verts[i].packedColor = 0xE8E8E8E8u;
        verts[i].cluster = 1u;
    }

    QrRasterizedGeometryUploadInfo info = {};
    info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    info.vertexCount = 4u;
    info.pVertices = verts;
    info.indexCount = 6u;
    info.pIndices = kIndices;
    MakeIdentityTransform(info.transform);
    info.color = { { 1.0f, 1.0f, 1.0f, 1.0f } };
    info.texCoordScale[0] = 1.0f;
    info.texCoordScale[1] = 1.0f;
    info.material = mat;
    info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                         QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                         QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                         QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
    info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    info.smokeLook = { { 0.0f, directStrength, lightGain, 0.0f } };
    return CheckQr(qrUploadRasterizedGeometry(instance, &info, nullptr, nullptr),
                   "upload lit particle quad");
}

bool CheckParticleFrontBackPhase(SmokeHarness &h, QrDrawFrameIlluminationParams illum,
                                 const float eye[3], const float leftPtPos[3],
                                 RoiStats &outFront, RoiStats &outBack)
{
    auto uploadFrontLight = [&](uint32_t) -> bool {
        const float pFront[3] = { -1.25f, 1.6f, 1.85f };
        const float col[3] = { 3.0f, 3.0f, 3.0f };
        return UploadLitParticleSprite(h.Instance(), h.WhiteMat(), leftPtPos, 0.50f, 1.0f, 0.35f) &&
               UploadSpherical(h.Instance(), 9063ull, pFront, col, 0.2f);
    };
    auto uploadBackLight = [&](uint32_t) -> bool {
        const float pBack[3] = { -1.25f, 4.0f, 1.85f };
        const float col[3] = { 3.0f, 3.0f, 3.0f };
        return UploadLitParticleSprite(h.Instance(), h.WhiteMat(), leftPtPos, 0.50f, 1.0f, 0.35f) &&
               UploadSpherical(h.Instance(), 9064ull, pBack, col, 0.2f);
    };
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelBlend = 1.0f;
    Rgba16fImage imgFront, imgBack;
    if (!h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadFrontLight, imgFront) ||
        !h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadBackLight, imgBack))
    {
        return false;
    }
    outFront = AnalyzeRoi(imgFront, 155u, 110u, 195u, 150u);
    outBack = AnalyzeRoi(imgBack, 155u, 110u, 195u, 150u);
    return true;
}

struct ParticleProxyCaptures
{
    Rgba16fImage imgOff;
    Rgba16fImage imgHalf;
    Rgba16fImage imgEdge98;
    Rgba16fImage imgFull;
    Rgba16fImage imgGreen;
    RoiStats pFront;
    RoiStats pBack;
};

bool VerifyParticleAndProxySingleCountStats(const ParticleProxyCaptures &c)
{
    const RoiStats pOff = AnalyzeRoi(c.imgOff, 155u, 110u, 195u, 150u);
    const RoiStats pHalf = AnalyzeRoi(c.imgHalf, 155u, 110u, 195u, 150u);
    const RoiStats p98 = AnalyzeRoi(c.imgEdge98, 155u, 110u, 195u, 150u);
    const RoiStats pFull = AnalyzeRoi(c.imgFull, 155u, 110u, 195u, 150u);
    const RoiStats pGreen = AnalyzeRoi(c.imgGreen, 155u, 110u, 195u, 150u);
    const RoiStats qOff = AnalyzeRoi(c.imgOff, 245u, 95u, 295u, 140u);
    const RoiStats qHalf = AnalyzeRoi(c.imgHalf, 245u, 95u, 295u, 140u);
    const RoiStats q98 = AnalyzeRoi(c.imgEdge98, 245u, 95u, 295u, 140u);
    const RoiStats qFull = AnalyzeRoi(c.imgFull, 245u, 95u, 295u, 140u);
    const RoiStats gOff = AnalyzeRoi(c.imgOff, 420u, 95u, 490u, 150u);
    const RoiStats g98 = AnalyzeRoi(c.imgEdge98, 420u, 95u, 490u, 150u);
    const RoiStats gFull = AnalyzeRoi(c.imgFull, 420u, 95u, 490u, 150u);

    const double partGlassRatio = pFull.meanLum / std::max(gFull.meanLum, 1e-4);
    std::printf("Scenario 6b (ParticlePoints): off=%.4f b0.5=%.4f b0.98=%.4f b1.0=%.4f greenG=%.4f front=%.4f back=%.4f\n",
                pOff.meanLum, pHalf.meanLum, p98.meanLum, pFull.meanLum, pGreen.meanG,
                c.pFront.meanLum, c.pBack.meanLum);
    std::printf("Scenario 6b (ParticleQuad+Proxy): quad off=%.4f b0.5=%.4f b0.98=%.4f b1.0=%.4f | "
                "proxy+glass off=%.4f b0.98=%.4f b1.0=%.4f ratio=%.3f\n",
                qOff.meanLum, qHalf.meanLum, q98.meanLum, qFull.meanLum,
                gOff.meanLum, g98.meanLum, gFull.meanLum, partGlassRatio);

    const double pHi = std::max(pOff.meanLum, pFull.meanLum);
    const double pLo = std::min(pOff.meanLum, pFull.meanLum);
    const double qHi = std::max(qOff.meanLum, qFull.meanLum);
    const double qLo = std::min(qOff.meanLum, qFull.meanLum);
    const bool noCliff = std::fabs(pFull.meanLum - p98.meanLum) < 0.038 &&
                         std::fabs(qFull.meanLum - q98.meanLum) < 0.03 &&
                         std::fabs(gFull.meanLum - g98.meanLum) < 0.03;
    const bool convex = pHalf.meanLum >= pLo - 0.03 && pHalf.meanLum <= pHi + 0.03 &&
                        qHalf.meanLum >= qLo - 0.03 && qHalf.meanLum <= qHi + 0.03;
    return Require(noCliff, "Scenario 6b particle/quad/proxy have no 0.999 cliff / double-count jump") &&
           Require(convex, "Scenario 6b particle/quad blend=0.5 stays convex between off and full froxel") &&
           Require(partGlassRatio >= 0.30 && partGlassRatio <= 1.40,
                   "Scenario 6b particle/glass froxel ratio matches single-count expectation") &&
           Require(c.pFront.meanLum > c.pBack.meanLum + 0.01 && c.pBack.meanLum > 0.01,
                   "Scenario 6b front-lit particle brighter than back-lit (no -toViewer inversion) and back-lit positive") &&
           Require(pGreen.meanG - pOff.meanG > 0.05,
                   "Scenario 6b particle froxel green coverage signal");
}

bool CheckParticleAndProxySingleCount(SmokeHarness &h, QrDrawFrameIlluminationParams illum)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    // Point-sprite corner at (-1.50, 2.8, 1.45) with size 0.50 spans x in [-1.50,-0.75], z in [1.45,2.20]
    // (same vertical band as the glass pane z in [1.3, 2.3]); its interior covers ROI [155..195, 110..150].
    const float leftPtPos[3] = { -1.50f, 2.8f, 1.45f };
    // Classic RsParticle quad centered at (-0.45, 2.8, 1.85) covers ROI [245..295, 95..140].
    const float midQuadPos[3] = { -0.45f, 2.8f, 1.85f };
    // Point-sprite behind glass pane (y = 2.8, x in [0.5, 2.1], z in [1.3, 2.3]) covers ROI [420..490, 95..150].
    const float behindGlassPos[3] = { 0.70f, 3.4f, 1.35f };
    auto uploadSpritesAndLights = [&](uint32_t) -> bool {
        const float pPart[3] = { -1.1f, 2.8f, 2.75f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.75f };
        const float colSym[3] = { 2.5f, 2.5f, 2.5f };
        return UploadLitParticleSprite(h.Instance(), h.WhiteMat(), leftPtPos, 0.50f, 1.0f, 0.35f) &&
               UploadLitParticleQuad(h.Instance(), h.WhiteMat(), midQuadPos, 0.35f, 1.0f, 0.35f) &&
               UploadLitParticleSprite(h.Instance(), h.WhiteMat(), behindGlassPos, 0.85f, 1.0f, 0.35f) &&
               UploadSpherical(h.Instance(), 9061ull, pPart, colSym, 0.2f) &&
               UploadSpherical(h.Instance(), 9062ull, pGlass, colSym, 0.2f);
    };

    h.SetSuppressAutoEyeJitter(true);
    ParticleProxyCaptures cap;
    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelBlend = 1.0f;
    bool ok = h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadSpritesAndLights, cap.imgOff);
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelBlend = 0.5f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadSpritesAndLights, cap.imgHalf);
    illum.transparencyFroxelBlend = 0.98f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadSpritesAndLights, cap.imgEdge98);
    illum.transparencyFroxelBlend = 1.0f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadSpritesAndLights, cap.imgFull);
    illum.transparencyFroxelEnabled = 2u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadSpritesAndLights, cap.imgGreen);
    h.SetSuppressAutoEyeJitter(false);
    ok = ok && CheckParticleFrontBackPhase(h, illum, eye, leftPtPos, cap.pFront, cap.pBack);
    return ok && VerifyParticleAndProxySingleCountStats(cap);
}

bool CheckVolumetricSmokeFroxelIndirect(SmokeHarness &h, QrDrawFrameIlluminationParams illum,
                                        const float eye[3], const float smokeCenter[3])
{
    if (!CheckQr(qrSetSmokeRenderMode(h.Instance(), QR_SMOKE_RENDER_MODE_VOLUMETRIC),
                 "restore volumetric smoke mode"))
    {
        return false;
    }
    auto uploadVolSmokeIndirect = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 4.0f, 2.4f };
        const float spotCol[3] = { 60.0f, 52.0f, 44.0f };
        return UploadSmokePuff(h.Instance(), h.WhiteMat(), smokeCenter, 0.85f, 0.95f, 1.5f) &&
               UploadUpSpot(h.Instance(), 9073ull, spotPos, spotCol);
    };
    h.SetSuppressAutoEyeJitter(true);
    Rgba16fImage vOff, vOn, vGreen;
    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelBlend = 1.0f;
    bool ok = h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadVolSmokeIndirect, vOff);
    illum.transparencyFroxelEnabled = 1u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadVolSmokeIndirect, vOn);
    illum.transparencyFroxelEnabled = 2u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadVolSmokeIndirect, vGreen);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats rvOff = AnalyzeRoi(vOff, 160u, 88u, 216u, 140u);
    const RoiStats rvOn = AnalyzeRoi(vOn, 160u, 88u, 216u, 140u);
    const RoiStats rvGreen = AnalyzeRoi(vGreen, 160u, 88u, 216u, 140u);
    std::printf("Scenario 6b (VolSmoke CmSmokeLight): off=%.4f on=%.4f greenG=%.4f\n",
                rvOff.meanLum, rvOn.meanLum, rvGreen.meanG);
    return Require(rvOn.meanLum > rvOff.meanLum + 0.005,
                   "Scenario 6b primary volumetric smoke reacts to indirect froxel GI") &&
           Require(rvGreen.meanG - rvOff.meanG > 0.02,
                   "Scenario 6b primary volumetric smoke green coverage signal");
}

bool CheckRasterAndVolumetricSmokeFroxels(SmokeHarness &h, QrDrawFrameIlluminationParams illum)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    const float smokeCenter[3] = { -1.1f, 2.8f, 1.85f };
    auto uploadLegacySmokeAndLight = [&](uint32_t) -> bool {
        const float pLamp[3] = { -1.1f, 2.8f, 2.4f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.4f };
        const float col[3] = { 10.0f, 10.0f, 10.0f };
        return UploadSmokePuff(h.Instance(), h.WhiteMat(), smokeCenter, 0.75f, 0.95f, 1.0f) &&
               UploadSpherical(h.Instance(), 9071ull, pLamp, col, 0.2f) &&
               UploadSpherical(h.Instance(), 9072ull, pGlass, col, 0.2f);
    };

    if (!CheckQr(qrSetSmokeRenderMode(h.Instance(), QR_SMOKE_RENDER_MODE_LEGACY), "set legacy smoke mode"))
    {
        return false;
    }

    h.SetSuppressAutoEyeJitter(true);
    Rgba16fImage sOff, sHalf, s98, sFull, sGreen;
    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelBlend = 1.0f;
    bool ok = h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadLegacySmokeAndLight, sOff);
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelBlend = 0.5f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadLegacySmokeAndLight, sHalf);
    illum.transparencyFroxelBlend = 0.98f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadLegacySmokeAndLight, s98);
    illum.transparencyFroxelBlend = 1.0f;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadLegacySmokeAndLight, sFull);
    illum.transparencyFroxelEnabled = 2u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadLegacySmokeAndLight, sGreen);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats rOff = AnalyzeRoi(sOff, 160u, 88u, 216u, 140u);
    const RoiStats rHalf = AnalyzeRoi(sHalf, 160u, 88u, 216u, 140u);
    const RoiStats r98 = AnalyzeRoi(s98, 160u, 88u, 216u, 140u);
    const RoiStats rFull = AnalyzeRoi(sFull, 160u, 88u, 216u, 140u);
    const RoiStats rGreen = AnalyzeRoi(sGreen, 160u, 88u, 216u, 140u);
    const RoiStats gFull = AnalyzeRoi(sFull, 415u, 90u, 535u, 155u);
    std::printf("Scenario 6b (RsSmoke single-count): off=%.4f b0.5=%.4f b0.98=%.4f b1.0=%.4f glass=%.4f greenG=%.4f\n",
                rOff.meanLum, rHalf.meanLum, r98.meanLum, rFull.meanLum, gFull.meanLum, rGreen.meanG);

    const double rHi = std::max(rOff.meanLum, rFull.meanLum);
    const double rLo = std::min(rOff.meanLum, rFull.meanLum);
    const bool rasterOk =
        Require(std::fabs(rFull.meanLum - r98.meanLum) < 0.03,
                "Scenario 6b RsSmoke has no 0.999 cliff / double-count jump") &&
        Require(rHalf.meanLum >= rLo - 0.03 && rHalf.meanLum <= rHi + 0.03,
                "Scenario 6b RsSmoke blend=0.5 stays convex between off and full froxel") &&
        Require(rFull.meanLum > 0.01 && rFull.meanLum <= gFull.meanLum * 1.15,
                "Scenario 6b RsSmoke brightness bounded by single-count glass expectation") &&
        Require(rGreen.meanG - rOff.meanG > 0.05,
                "Scenario 6b RsSmoke green coverage signal");
    return CheckVolumetricSmokeFroxelIndirect(h, illum, eye, smokeCenter) && rasterOk;
}

bool CheckWaterMaterialFroxelsAndGreyMotion(SmokeHarness &h, QrDrawFrameIlluminationParams illum)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadWaterAndLight = [&](uint32_t) -> bool {
        const float lampPos[3] = { 0.0f, 3.4f, 2.4f };
        const float lampCol[3] = { 12.0f, 11.0f, 10.0f };
        return UploadWaterQuadWithParams(h.Instance(), h.WhiteMat(), 0x4000000000009080ull) &&
               UploadSpherical(h.Instance(), 9081ull, lampPos, lampCol, 0.25f);
    };

    h.SetSuppressAutoEyeJitter(true);
    Rgba16fImage wOff, wOn, wGreen, wFallback, wGreyMove;
    illum.transparencyFroxelEnabled = 0u;
    illum.transparencyFroxelBlend = 1.0f;
    bool ok = h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadWaterAndLight, wOff);
    illum.transparencyFroxelEnabled = 1u;
    ok = ok && h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadWaterAndLight, wOn);
    illum.transparencyFroxelEnabled = 2u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadWaterAndLight, wGreen);
    illum.transparencyFroxelEnabled = 1u;
    illum.lightVolumeEnabled = 0u;
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadWaterAndLight, wFallback);
    illum.lightVolumeEnabled = 1u;

    // Untextured grey-lighting check in camera motion (verifies no drift/artifacts).
    h.SetEyeStepY(0.30f);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
    ok = ok && h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, true, uploadWaterAndLight, wGreyMove);
    h.SetDebugDrawFlags(0u);
    h.SetEyeStepY(0.0f);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats rOff = AnalyzeRoi(wOff, 200u, 220u, 440u, 290u);
    const RoiStats rOn = AnalyzeRoi(wOn, 200u, 220u, 440u, 290u);
    const RoiStats rGreen = AnalyzeRoi(wGreen, 200u, 220u, 440u, 290u);
    const RoiStats rFb = AnalyzeRoi(wFallback, 200u, 220u, 440u, 290u);
    const RoiStats rGrey = AnalyzeRoi(wGreyMove, 120u, 80u, 520u, 280u);
    std::printf("Scenario 6b (WaterMaterial froxels): off=%.4f on=%.4f greenG=%.4f (offG=%.4f) "
                "fallback=%.4f greyMotion=%.4f\n",
                rOff.meanLum, rOn.meanLum, rGreen.meanG, rOff.meanG, rFb.meanLum, rGrey.meanLum);

    return Require(rGreen.meanG - rOff.meanG > 0.05,
                   "Scenario 6b WaterMaterial consumes transparency froxels (green coverage)") &&
           Require(rOn.meanLum > 0.01 && rOn.meanLum >= rOff.meanLum * 0.45 &&
                       rOn.meanLum <= rOff.meanLum * 2.0,
                   "Scenario 6b WaterMaterial froxel brightness stays consistent without drift") &&
           Require(rFb.meanLum >= rOff.meanLum * 0.70,
                   "Scenario 6b WaterMaterial preserves fallback when LightVolume/froxels invalid") &&
           Require(rGrey.nonFiniteCount == 0u && rGrey.meanLum > 1e-3,
                   "Scenario 6b untextured grey-lighting in motion stays finite and lit");
}

bool RunScenario6bFroxelSingleCountAndConsumerParity(SmokeHarness &h)
{
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.restirGiEnabled = 0u;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelQuality = 1u;
    illum.transparencyFroxelBlend = 1.0f;

    const bool okPart = CheckParticleAndProxySingleCount(h, illum);
    const bool okSmoke = CheckRasterAndVolumetricSmokeFroxels(h, illum);
    const bool okWater = CheckWaterMaterialFroxelsAndGreyMotion(h, illum);
    return okPart && okSmoke && okWater;
}

bool RunScenario7FinalGatherHalfRes(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadUpBounce = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 4.0f, 2.4f };
        const float spotCol[3] = { 60.0f, 52.0f, 44.0f };
        return UploadUpSpot(h.Instance(), 9201ull, spotPos, spotCol);
    };

    QrDrawFrameIlluminationParams illumW1 = h.MakeBaseIllum();
    illumW1.lightGridEnabled = 1u;
    illumW1.restirEnabled = QR_TRUE;
    illumW1.lightVolumeEnabled = 1u;
    illumW1.radianceCacheEnabled = 1u;
    illumW1.radianceCacheSplitEnabled = 1u;
    illumW1.restirGiEnabled = 1u;
    illumW1.finalGatherEnabled = 0u;

    Rgba16fImage imgW1;
    QrFrameStats statsW1 = {};
    if (!h.RunFramesAndCapture(6u, eye, &illumW1, kWidth, kHeight, false, uploadUpBounce, imgW1) ||
        !h.CollectRayStats(eye, &illumW1, false, uploadUpBounce, statsW1))
    {
        return false;
    }

    QrDrawFrameIlluminationParams illumW2 = illumW1;
    illumW2.restirGiEnabled = 0u;
    illumW2.finalGatherEnabled = 1u;
    illumW2.finalGatherQuality = 0u;

    Rgba16fImage imgW2;
    QrFrameStats statsW2 = {};
    if (!h.RunFramesAndCapture(8u, eye, &illumW2, kWidth, kHeight, false, uploadUpBounce, imgW2) ||
        !h.CollectRayStats(eye, &illumW2, false, uploadUpBounce, statsW2))
    {
        return false;
    }

    const RoiStats roiW1 = AnalyzeRoi(imgW1, 120u, 180u, 520u, 320u);
    const RoiStats roiW2 = AnalyzeRoi(imgW2, 120u, 180u, 520u, 320u);
    const double ratio = roiW2.meanLum / std::max(roiW1.meanLum, 1e-6);
    std::printf("Scenario 7 (FG 1/2-res): w1Lum=%.4f w2Lum=%.4f ratio=%.2f shadowIndir=%u->%u\n",
                roiW1.meanLum, roiW2.meanLum, ratio,
                statsW1.raysPerCategory[4], statsW2.raysPerCategory[4]);

    return Require(roiW2.meanLum > 0.01, "Scenario 7 Final Gather 1/2-res produces indirect bounce") &&
           Require(ratio >= 0.25 && ratio <= 4.0, "Scenario 7 FG bounce agrees with Wave 1 scale") &&
           Require(statsW2.raysPerCategory[4] * 2u < statsW1.raysPerCategory[4],
                   "Scenario 7 Final Gather eliminates per-pixel indirect shadow rays");
}

bool RunScenario8FinalGatherQuarterResSwitch(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadUpBounce = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 4.0f, 2.4f };
        const float spotCol[3] = { 60.0f, 52.0f, 44.0f };
        return UploadUpSpot(h.Instance(), 9301ull, spotPos, spotCol);
    };

    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;

    Rgba16fImage imgHalfStart;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadUpBounce, imgHalfStart))
    {
        return false;
    }

    illum.finalGatherQuality = 1u;
    Rgba16fImage imgQuarter;
    if (!h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadUpBounce, imgQuarter))
    {
        return false;
    }

    illum.finalGatherQuality = 0u;
    Rgba16fImage imgHalfBack;
    if (!h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadUpBounce, imgHalfBack))
    {
        return false;
    }

    const RoiStats q1Stats = AnalyzeRoi(imgQuarter, 120u, 180u, 520u, 320u);
    const RoiStats q0Stats = AnalyzeRoi(imgHalfBack, 120u, 180u, 520u, 320u);
    const double ratio = q1Stats.meanLum / std::max(q0Stats.meanLum, 1e-6);
    std::printf("Scenario 8 (FG 1/4-res switch): q0Lum=%.4f q1Lum=%.4f ratio=%.2f\n",
                q0Stats.meanLum, q1Stats.meanLum, ratio);

    return Require(q1Stats.meanLum > 0.01 && q0Stats.meanLum > 0.01,
                   "Scenario 8 quarter-res and half-res switch stay cleanly lit") &&
           Require(ratio >= 0.45 && ratio <= 2.2, "Scenario 8 quarter-res brightness matches half-res");
}

double ComputeSsdoCheckerboardParityRel(const Rgba16fImage &img, double meanLum)
{
    double evenLumSum = 0.0;
    double oddLumSum = 0.0;
    uint64_t evenCount = 0u;
    uint64_t oddCount = 0u;
    for (uint32_t y = 205u; y < 250u; y++)
    {
        for (uint32_t x = 80u; x < 560u; x++)
        {
            const size_t idx = (size_t(y) * img.width + x) * 4u;
            const double pxLum = 0.2126 * img.rgba[idx + 0u] +
                                 0.7152 * img.rgba[idx + 1u] +
                                 0.0722 * img.rgba[idx + 2u];
            if ((x & 1u) == 0u)
            {
                evenLumSum += pxLum;
                evenCount++;
            }
            else
            {
                oddLumSum += pxLum;
                oddCount++;
            }
        }
    }
    const double evenMean = evenCount > 0u ? (evenLumSum / double(evenCount)) : 0.0;
    const double oddMean = oddCount > 0u ? (oddLumSum / double(oddCount)) : 0.0;
    return std::abs(evenMean - oddMean) / std::max(meanLum, 1e-4);
}

bool RunScenario9SsdoMicroOcclusion(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 5.2f, 0.35f };
    auto uploadSceneLights = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 4.0f, 2.4f };
        const float spotCol[3] = { 60.0f, 52.0f, 44.0f };
        return UploadUpSpot(h.Instance(), 9402ull, spotPos, spotCol);
    };

    for (uint32_t fgMode = 0u; fgMode <= 1u; fgMode++)
    {
        QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
        illum.lightGridEnabled = 1u;
        illum.restirEnabled = QR_TRUE;
        illum.lightVolumeEnabled = 1u;
        illum.radianceCacheEnabled = 1u;
        illum.radianceCacheSplitEnabled = 1u;
        illum.restirGiEnabled = fgMode == 0u ? 1u : 0u;
        illum.finalGatherEnabled = fgMode;
        illum.ssdoEnabled = 0u;

        // Converge all 6 LightVolume cascades + GI before measuring SSDO A/B.
        Rgba16fImage imgWarmup;
        if (!h.RunFramesAndCapture(36u, eye, &illum, kWidth, kHeight, false, uploadSceneLights, imgWarmup))
        {
            return false;
        }

        Rgba16fImage imgOff;
        if (!h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, uploadSceneLights, imgOff))
        {
            return false;
        }

        illum.ssdoEnabled = 1u;
        illum.ssdoStrength = 1.6f;
        illum.ssdoRadius = 0.65f;
        Rgba16fImage imgOn;
        if (!h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, uploadSceneLights, imgOn))
        {
            return false;
        }

        const RoiStats cornerOff = AnalyzeRoi(imgOff, 80u, 205u, 560u, 250u);
        const RoiStats cornerOn = AnalyzeRoi(imgOn, 80u, 205u, 560u, 250u);
        const double parityRel = ComputeSsdoCheckerboardParityRel(imgOn, cornerOn.meanLum);

        std::printf("Scenario 9 (SSDO fg=%u): cornerOff=%.4f cornerOn=%.4f parityRel=%.4f\n",
                    fgMode, cornerOff.meanLum, cornerOn.meanLum, parityRel);

        if (!Require(cornerOn.meanLum > 0.01 && cornerOn.meanLum <= cornerOff.meanLum * 1.05,
                     "Scenario 9 SSDO stays finite/non-black without energy blowup") ||
            !Require(cornerOn.meanLum >= cornerOff.meanLum * 0.25 && cornerOn.meanLum < cornerOff.meanLum,
                     "Scenario 9 SSDO applies measurable corner micro-occlusion") ||
            !Require(parityRel < 0.03,
                     "Scenario 9 half-width checkerboard SSDO shows no even/odd column striping"))
        {
            return false;
        }
    }
    return true;
}

bool RunScenario10Wave2FullAsyncCompute(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadFullLights = [&](uint32_t) -> bool {
        const float pPart[3] = { -1.1f, 2.8f, 2.4f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.4f };
        const float colPart[3] = { 10.0f, 6.0f, 4.0f };
        const float colGlass[3] = { 4.0f, 6.0f, 12.0f };
        return UploadSpherical(h.Instance(), 9501ull, pPart, colPart, 0.2f) &&
               UploadSpherical(h.Instance(), 9502ull, pGlass, colGlass, 0.2f);
    };

    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelQuality = 1u;
    illum.transparencyFroxelBlend = 1.0f;
    illum.restirGiEnabled = 0u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;
    illum.asyncComputeEnabled = 1u;

    h.SetEyeStepY(0.15f);
    Rgba16fImage img;
    const bool ok = h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, true, uploadFullLights, img);
    h.SetEyeStepY(0.0f);
    if (!ok)
    {
        return false;
    }

    const RoiStats whole = AnalyzeRoi(img, 60u, 40u, 580u, 320u);
    const RoiStats sPart = AnalyzeRoi(img, 160u, 88u, 216u, 140u);
    const RoiStats sGlass = AnalyzeRoi(img, 415u, 90u, 535u, 155u);
    std::printf("Scenario 10 (Wave2 + AsyncCompute): whole=%.4f part=%.4f glass=%.4f vuidErrs=%u\n",
                whole.meanLum, sPart.meanLum, sGlass.meanLum, h.ValidationErrors());

    return Require(whole.meanLum > 0.01 && sPart.meanLum > 1e-4 && sGlass.meanLum > 1e-4,
                   "Scenario 10 full Wave 2 + Async Compute renders lit world, particles, and glass") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 10 zero validation errors under Async Compute");
}

bool UploadDirectionalSpot(QrInstance instance, uint64_t uniqueID, const float pos[3],
                           const float rawDir[3], const float color[3])
{
    const float len = std::sqrt(rawDir[0] * rawDir[0] + rawDir[1] * rawDir[1] + rawDir[2] * rawDir[2]);
    const float invLen = len > 1e-6f ? (1.0f / len) : 1.0f;
    QrSpotLightUploadInfo spot = {};
    spot.uniqueID = uniqueID;
    spot.color = { { color[0], color[1], color[2] } };
    spot.position = { { pos[0], pos[1], pos[2] } };
    spot.direction = { { rawDir[0] * invLen, rawDir[1] * invLen, rawDir[2] * invLen } };
    spot.radius = 0.20f;
    spot.angleInner = 0.25f;
    spot.angleOuter = 0.55f;
    return CheckQr(qrUploadSpotLight(instance, &spot), "upload directional spot light");
}

bool RunScenario11W31RgbShAndWrcWarmup(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadSideWallSpots = [&](uint32_t) -> bool {
        const float leftPos[3] = { -1.8f, 3.8f, 2.2f };
        const float leftDir[3] = { -1.0f, 0.0f, 0.25f };
        const float rightPos[3] = { 1.8f, 3.8f, 2.2f };
        const float rightDir[3] = { 1.0f, 0.0f, 0.25f };
        const float whiteCol[3] = { 48.0f, 48.0f, 48.0f };
        return UploadDirectionalSpot(h.Instance(), 9601ull, leftPos, leftDir, whiteCol) &&
               UploadDirectionalSpot(h.Instance(), 9602ull, rightPos, rightDir, whiteCol);
    };

    // Keep LightVolume disabled so only Final Gather's W3.1 WRC camera-warmup
    // queue can populate and serve cache entries across frames.
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 0u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;

    Rgba16fImage imgDirect;
    QrDrawFrameIlluminationParams illumDirect = illum;
    illumDirect.finalGatherEnabled = 0u;
    illumDirect.radianceCacheEnabled = 0u;
    if (!h.RunFramesAndCapture(4u, eye, &illumDirect, kWidth, kHeight, false, uploadSideWallSpots, imgDirect))
    {
        return false;
    }

    Rgba16fImage img;
    QrFrameStats stats = {};
    if (!h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadSideWallSpots, img) ||
        !h.CollectRayStats(eye, &illum, false, uploadSideWallSpots, stats))
    {
        return false;
    }

    const RoiStats directL = AnalyzeRoi(imgDirect, 60u, 225u, 190u, 320u);
    const RoiStats directR = AnalyzeRoi(imgDirect, 450u, 225u, 580u, 320u);
    const RoiStats leftFloor = AnalyzeRoi(img, 60u, 225u, 190u, 320u);
    const RoiStats rightFloor = AnalyzeRoi(img, 450u, 225u, 580u, 320u);
    const uint32_t cacheHits = stats.raysPerCategory[6];
    const uint32_t cacheMisses = stats.raysPerCategory[7];
    const uint32_t totalCacheLookups = cacheHits + cacheMisses;
    const double missRate = totalCacheLookups > 0u ? (double(cacheMisses) / double(totalCacheLookups)) : 1.0;

    std::printf("Scenario 11 (W3.1 RGB-SH + WRC Warmup): directL=%.3f->(%.3f,%.3f,%.3f) "
                "directR=%.3f->(%.3f,%.3f,%.3f) wrcHit=%u wrcMiss=%u missRate=%.2f%%\n",
                directL.meanLum, leftFloor.meanR, leftFloor.meanG, leftFloor.meanB,
                directR.meanLum, rightFloor.meanR, rightFloor.meanG, rightFloor.meanB,
                cacheHits, cacheMisses, missRate * 100.0);

    return Require(leftFloor.meanLum > directL.meanLum * 1.4 &&
                   rightFloor.meanLum > directR.meanLum * 1.4,
                   "Scenario 11 RGB-SH Final Gather illuminates indirect floor bounce") &&
           Require(leftFloor.meanR > leftFloor.meanB * 1.15,
                   "Scenario 11 left floor receives red directional RGB-SH bounce") &&
           Require(rightFloor.meanB > rightFloor.meanR * 1.15,
                   "Scenario 11 right floor receives blue directional RGB-SH bounce") &&
           Require(cacheHits > 0u && missRate < 0.05,
                   "Scenario 11 WRC camera warmup achieves <5% miss rate without LightVolume") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 11 zero Vulkan/NVRHI validation errors");
}

bool UploadDynamicMetalPanel(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                             float xMin, float xMax, float roughness)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { xMin, 1.8f, 0.02f },
        { xMax, 1.8f, 0.02f },
        { xMax, 5.2f, 0.02f },
        { xMin, 5.2f, 0.02f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[2] = 1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.95f, 0.95f, 0.95f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = roughness;
    geom.defaultMetallicity = 1.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload dynamic metal panel");
}

bool UploadDynamicOccluder(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                           float xMin, float xMax, float yPos)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { xMin, yPos, 0.2f },
        { xMax, yPos, 0.2f },
        { xMax, yPos, 2.8f },
        { xMin, yPos, 2.8f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.30f, 0.30f, 0.30f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.85f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload dynamic occluder");
}

bool CheckFlashAndSilhouetteReset(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum)
{
    const float eye[3] = { 0.0f, 0.2f, 1.5f };
    const float fillPos[3] = { 0.0f, 3.0f, 3.0f };
    const float fillCol[3] = { 0.6f, 0.6f, 0.6f };
    const float flashPos[3] = { 0.0f, 5.2f, 1.5f };
    const float flashCol[3] = { 45.0f, 28.0f, 10.0f };

    auto uploadWithFlash = [&](uint32_t) -> bool {
        return UploadDynamicOccluder(h.Instance(), h.WhiteMat(), 0x4000000000009710ull, -0.45f, 0.45f, 6.0f) &&
               UploadSpherical(h.Instance(), 9711ull, fillPos, fillCol, 0.20f) &&
               UploadSpherical(h.Instance(), 9712ull, flashPos, flashCol, 0.30f);
    };

    auto uploadAfterFlash = [&](uint32_t) -> bool {
        return UploadDynamicOccluder(h.Instance(), h.WhiteMat(), 0x4000000000009710ull, -0.55f, 0.55f, -2.0f) &&
               UploadSpherical(h.Instance(), 9711ull, fillPos, fillCol, 0.20f);
    };

    Rgba16fImage baseImg;
    if (!h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, uploadAfterFlash, baseImg))
    {
        return false;
    }

    Rgba16fImage flashImg;
    if (!h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadWithFlash, flashImg))
    {
        return false;
    }

    Rgba16fImage postImg;
    if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadAfterFlash, postImg))
    {
        return false;
    }

    const RoiStats baseCenter = AnalyzeRoi(baseImg, 295u, 155u, 345u, 205u);
    const RoiStats baseSurround = AnalyzeRoi(baseImg, 215u, 155u, 255u, 205u);
    const RoiStats flashSurround = AnalyzeRoi(flashImg, 215u, 155u, 255u, 205u);
    const RoiStats postCenter = AnalyzeRoi(postImg, 295u, 155u, 345u, 205u);
    const RoiStats postSurround = AnalyzeRoi(postImg, 215u, 155u, 255u, 205u);
    std::printf("Scenario 12b (Flash & Occluder Recovery): baseC=%.4f baseS=%.4f flashWall=%.4f postC=%.4f postS=%.4f vuidErrs=%u\n",
                baseCenter.meanLum, baseSurround.meanLum, flashSurround.meanLum,
                postCenter.meanLum, postSurround.meanLum, h.ValidationErrors());

    const double flashDelta = flashSurround.meanLum - baseSurround.meanLum;
    const double postRatio = postCenter.meanLum / std::max(postSurround.meanLum, 1e-4);

    return Require(flashDelta > 0.25,
                   "Scenario 12b flash visibly illuminated the wall above baseline") &&
           Require(std::fabs(postSurround.meanLum - baseSurround.meanLum) < 0.18 * flashDelta,
                   "Scenario 12b explosion flash cleared promptly back to baseline") &&
           Require(postRatio >= 0.85 && postRatio <= 1.30 &&
                   std::fabs(postCenter.meanLum - postSurround.meanLum) < 0.025,
                   "Scenario 12b moved occluder leaves no silhouette scar") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 12b zero Vulkan/NVRHI validation errors");
}

bool VerifyScenario12GlossyPanel(SmokeHarness &h,
                                   const float eye[3],
                                   const QrDrawFrameIlluminationParams &illum,
                                   RoiStats &outGlossyRoi)
{
    auto uploadGlossyScene = [&](uint32_t) -> bool {
        const float spotPos[3] = { -0.4f, 4.5f, 2.3f };
        const float spotDir[3] = { 0.0f, 1.0f, 0.1f };
        const float wallCol[3] = { 120.0f, 110.0f, 40.0f };
        return UploadDynamicMetalPanel(h.Instance(), h.WhiteMat(), 0x4000000000009701ull, -2.6f, -0.4f, 0.15f) &&
               UploadDynamicMetalPanel(h.Instance(), h.WhiteMat(), 0x4000000000009702ull, 0.4f, 2.6f, 0.65f) &&
               UploadDirectionalSpot(h.Instance(), 9703ull, spotPos, spotDir, wallCol);
    };
    Rgba16fImage imgGlossy;
    if (!h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadGlossyScene, imgGlossy))
    {
        return false;
    }
    outGlossyRoi = AnalyzeRoi(imgGlossy, 140u, 255u, 270u, 320u);
    return true;
}

bool CheckScenario12PanelResults(const RoiStats &firstOnMirror,
                                 const RoiStats &firstOnRough,
                                 const RoiStats &mirrorRoi,
                                 const RoiStats &roughMetalRoi,
                                 const RoiStats &glossyRoi)
{
    const bool firstOnValid = firstOnMirror.nonFiniteCount == 0u &&
                              firstOnRough.nonFiniteCount == 0u &&
                              firstOnMirror.meanLum >= 0.0 &&
                              firstOnRough.meanLum >= 0.0;
    return Require(firstOnValid,
                   "Scenario 12 immediate transition frame after fg 0->1 stays finite and valid") &&
           Require(mirrorRoi.meanLum > 0.02,
                   "Scenario 12 smooth metallic panel reflects wall via Hi-Z SSR / RT") &&
           Require(roughMetalRoi.meanLum > 0.005,
                   "Scenario 12 rough metal resolves via LightVolume octahedral refit") &&
           Require(glossyRoi.meanLum > 0.01 && glossyRoi.maxImpulseRatio < 1.6,
                   "Scenario 12 glossy metallic panel has smooth reflections without firefly salt");
}

bool RunScenario12W32IndirectSpecular(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadMetalScene = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 5.5f, 2.2f };
        const float spotDir[3] = { 0.0f, 1.0f, 0.1f };
        const float wallCol[3] = { 60.0f, 55.0f, 45.0f };
        return UploadDynamicMetalPanel(h.Instance(), h.WhiteMat(), 0x4000000000009701ull, -2.6f, -0.4f, 0.04f) &&
               UploadDynamicMetalPanel(h.Instance(), h.WhiteMat(), 0x4000000000009702ull, 0.4f, 2.6f, 0.65f) &&
               UploadDirectionalSpot(h.Instance(), 9703ull, spotPos, spotDir, wallCol);
    };

    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;

    Rgba16fImage imgReset;
    QrDrawFrameIlluminationParams illumReset = illum;
    illumReset.finalGatherEnabled = 0u;
    if (!h.RunFramesAndCapture(4u, eye, &illumReset, kWidth, kHeight, false, uploadMetalScene, imgReset))
    {
        return false;
    }

    Rgba16fImage imgFirstOn;
    Rgba16fImage img;
    if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadMetalScene, imgFirstOn) ||
        !h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadMetalScene, img))
    {
        return false;
    }
    const RoiStats firstOnMirror = AnalyzeRoi(imgFirstOn, 140u, 255u, 270u, 320u);
    const RoiStats firstOnRough = AnalyzeRoi(imgFirstOn, 370u, 255u, 500u, 320u);
    const RoiStats mirrorRoi = AnalyzeRoi(img, 140u, 255u, 270u, 320u);
    const RoiStats roughMetalRoi = AnalyzeRoi(img, 370u, 255u, 500u, 320u);

    RoiStats glossyRoi;
    if (!VerifyScenario12GlossyPanel(h, eye, illum, glossyRoi))
    {
        return false;
    }

    std::printf("Scenario 12 (W3.2 Indirect Specular): firstOn=(%.4f/%.4f) mirror=%.4f roughMetal=%.4f glossy=(mean=%.4f max=%.4f salt=%.2f) vuidErrs=%u\n",
                firstOnMirror.meanLum, firstOnRough.meanLum,
                mirrorRoi.meanLum, roughMetalRoi.meanLum,
                glossyRoi.meanLum, glossyRoi.maxLum, glossyRoi.maxImpulseRatio, h.ValidationErrors());

    return CheckScenario12PanelResults(firstOnMirror, firstOnRough, mirrorRoi, roughMetalRoi, glossyRoi) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 12 zero Vulkan/NVRHI validation errors") &&
           CheckFlashAndSilhouetteReset(h, illum);
}

bool UploadFirstPersonBevelStrip(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                                 float zOffset, float roughness)
{
    // Two slightly angled dark brushed semi-metal facets mimicking a curved weapon barrel bevel.
    QrVertex verts[6] = {};
    const float coords[6][3] = {
        { -0.22f, 0.72f, 0.51f + zOffset },
        {  0.00f, 0.72f, 0.54f + zOffset },
        {  0.22f, 0.72f, 0.51f + zOffset },
        { -0.22f, 1.35f, 0.47f + zOffset },
        {  0.00f, 1.35f, 0.50f + zOffset },
        {  0.22f, 1.35f, 0.47f + zOffset },
    };
    const float normals[6][3] = {
        { -0.22f, 0.06f, 0.973f },
        {  0.00f, 0.06f, 0.998f },
        {  0.22f, 0.06f, 0.973f },
        { -0.22f, 0.06f, 0.973f },
        {  0.00f, 0.06f, 0.998f },
        {  0.22f, 0.06f, 0.973f },
    };
    const float uvs[6][2] = {
        { 0.0f, 0.0f }, { 0.5f, 0.0f }, { 1.0f, 0.0f },
        { 0.0f, 1.0f }, { 0.5f, 1.0f }, { 1.0f, 1.0f },
    };
    for (int i = 0; i < 6; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        std::copy_n(normals[i], 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[12] = { 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = 0u;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    geom.vertexCount = 6;
    geom.pVertices = verts;
    geom.indexCount = 12;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.06f, 0.06f, 0.06f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = roughness;
    geom.defaultMetallicity = 0.50f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload first-person bevel strip");
}

bool UploadLampTargetStrip(QrInstance instance, QrMaterial mat, uint64_t uniqueID)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { -0.22f, 5.4f, 1.9f },
        {  0.22f, 5.4f, 1.9f },
        {  0.22f, 5.4f, 2.9f },
        { -0.22f, 5.4f, 2.9f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 1.0f, 0.85f, 0.35f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.80f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload lamp target strip");
}

bool RunScenario12cViewmodelGrazingSpecularNoSalt(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 0.70f };
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;

    const float roughnessCases[2] = { 0.01f, 0.16f };
    const float zStep = 0.06f;
    h.SetEyeStepZ(zStep);

    bool ok = true;
    for (float rough : roughnessCases)
    {
        const uint32_t baseFrame = h.FrameCounter();
        auto uploadBevelScene = [&](uint32_t frameIdx) -> bool {
            const float zOff = zStep * float(frameIdx - baseFrame);
            const float spotPos[3] = { 0.0f, 3.8f, 2.4f };
            const float spotDir[3] = { 0.0f, 1.0f, 0.0f };
            const float lampCol[3] = { 140.0f, 110.0f, 35.0f };
            return UploadFirstPersonBevelStrip(h.Instance(), h.WhiteMat(), 0x4000000000009750ull, zOff, rough) &&
                   UploadLampTargetStrip(h.Instance(), h.WhiteMat(), 0x4000000000009751ull) &&
                   UploadDirectionalSpot(h.Instance(), 9752ull, spotPos, spotDir, lampCol);
        };

        Rgba16fImage img;
        if (!h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, uploadBevelScene, img))
        {
            ok = false;
            break;
        }

        const RoiStats bevelRoi = AnalyzeRoi(img, 285u, 240u, 355u, 265u);
        std::printf("Scenario 12c (FirstPerson Jump Specular r=%.2f): mean=%.4f max=%.4f salt=%.2f vuidErrs=%u\n",
                    rough, bevelRoi.meanLum, bevelRoi.maxLum, bevelRoi.maxImpulseRatio, h.ValidationErrors());

        if (!Require(bevelRoi.nonFiniteCount == 0u && bevelRoi.pixelCount > 0u,
                     "Scenario 12c bevel strip ROI rendered cleanly with finite pixels") ||
            !Require(bevelRoi.maxImpulseRatio < 1.30,
                     "Scenario 12c jumping first-person bevel has zero 3x3 pepper holes or specular salt") ||
            !Require(h.ValidationErrors() == 0u,
                     "Scenario 12c zero Vulkan/NVRHI validation errors"))
        {
            ok = false;
            break;
        }
    }

    h.SetEyeStepZ(0.0f);
    return ok;
}

bool UploadDynamicQuad(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                       QrGeometryPassThroughType passThrough, QrGeometryPrimaryVisibilityType visType,
                       const float pts[4][3], const float normal[3], const float color[3],
                       float roughness, float metallicity = 0.0f)
{
    QrVertex verts[4] = {};
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(pts[i], 3, verts[i].position);
        std::copy_n(normal, 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = passThrough;
    geom.visibilityType = visType;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { color[0], color[1], color[2], 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = roughness;
    geom.defaultMetallicity = metallicity;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload dynamic scenario 12d quad");
}

struct TemporalDiffStats
{
    double meanAbsLumDiff = 0.0;
    double maxAbsLumDiff = 0.0;
    uint32_t nonFiniteCount = 0u;
    uint64_t pixelCount = 0u;
};

TemporalDiffStats AnalyzeTemporalDiffRoi(const Rgba16fImage &a, const Rgba16fImage &b,
                                         uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    TemporalDiffStats out;
    const uint32_t ex0 = std::min({ x0, a.width, b.width });
    const uint32_t ey0 = std::min({ y0, a.height, b.height });
    const uint32_t ex1 = std::min({ x1, a.width, b.width });
    const uint32_t ey1 = std::min({ y1, a.height, b.height });
    double sumDiff = 0.0;
    for (uint32_t y = ey0; y < ey1; y++)
    {
        for (uint32_t x = ex0; x < ex1; x++)
        {
            const size_t ia = (size_t(y) * a.width + x) * 4u;
            const size_t ib = (size_t(y) * b.width + x) * 4u;
            const float la = 0.2126f * a.rgba[ia + 0u] + 0.7152f * a.rgba[ia + 1u] + 0.0722f * a.rgba[ia + 2u];
            const float lb = 0.2126f * b.rgba[ib + 0u] + 0.7152f * b.rgba[ib + 1u] + 0.0722f * b.rgba[ib + 2u];
            if (!std::isfinite(la) || !std::isfinite(lb))
            {
                out.nonFiniteCount++;
                continue;
            }
            const double d = std::fabs(double(la) - double(lb));
            sumDiff += d;
            out.maxAbsLumDiff = std::max(out.maxAbsLumDiff, d);
            out.pixelCount++;
        }
    }
    if (out.pixelCount > 0u)
    {
        out.meanAbsLumDiff = sumDiff / double(out.pixelCount);
    }
    return out;
}

bool VerifyDistantCreviceStats(SmokeHarness &h,
                               const RoiStats &crevStats,
                               const TemporalDiffStats &crevDiff)
{
    // Gamut-to-white compression (PR #57) preserves blue-sky luminance up to 1.000
    // (vs 0.836 hue-limit clamp), raising the 1-px moving-column silhouette step accordingly.
    return Require(crevStats.nonFiniteCount == 0u && crevDiff.nonFiniteCount == 0u &&
                       crevStats.meanLum > 0.005,
                   "Scenario 12d distant dynamic crevice ROI rendered finite lit geometry") &&
           Require(crevStats.maxImpulseRatio < 2.20 &&
                       crevDiff.meanAbsLumDiff < 0.035 &&
                       crevDiff.maxAbsLumDiff < 0.28,
                   "Scenario 12d distant dynamic crevice has stable GI without salt or flicker");
}

bool CheckDistantCreviceStability(SmokeHarness &h,
                                  const QrDrawFrameIlluminationParams &illum,
                                  const float skyQuad[4][3],
                                  const float skyNorm[3],
                                  const float skyColor[3],
                                  RoiStats &outCrevStats,
                                  TemporalDiffStats &outCrevDiff)
{
    const float creviceEye[3] = { 0.0f, -0.30f, 1.35f };
    const uint32_t baseFrame = h.FrameCounter();
    auto uploadCreviceScene = [&](uint32_t frameIdx) -> bool {
        const float dx = 0.004f * float(frameIdx - baseFrame);
        const float leftCol[4][3] = {
            { -0.22f + dx, 6.70f, 0.45f }, { -0.05f + dx, 6.70f, 0.45f },
            { -0.05f + dx, 6.70f, 2.15f }, { -0.22f + dx, 6.70f, 2.15f },
        };
        const float rightCol[4][3] = {
            { 0.05f + dx, 6.70f, 0.45f }, { 0.22f + dx, 6.70f, 0.45f },
            { 0.22f + dx, 6.70f, 2.15f }, { 0.05f + dx, 6.70f, 2.15f },
        };
        const float backCol[4][3] = {
            { -0.30f + dx, 6.95f, 0.40f }, { 0.30f + dx, 6.95f, 0.40f },
            {  0.30f + dx, 6.95f, 2.20f }, { -0.30f + dx, 6.95f, 2.20f },
        };
        const float frontNorm[3] = { 0.0f, -1.0f, 0.0f };
        const float bodyColor[3] = { 0.26f, 0.21f, 0.18f };
        const float fillPos[3] = { 0.0f, 5.4f, 2.4f };
        const float fillCol[3] = { 1.8f, 1.4f, 1.0f };
        return UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009780ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_SKY,
                                 skyQuad, skyNorm, skyColor, 0.9f) &&
               UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009781ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                 leftCol, frontNorm, bodyColor, 0.85f) &&
               UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009782ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                 rightCol, frontNorm, bodyColor, 0.85f) &&
               UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009783ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                 backCol, frontNorm, bodyColor, 0.85f) &&
               UploadSpherical(h.Instance(), 9784ull, fillPos, fillCol, 0.20f);
    };

    Rgba16fImage crevA, crevB;
    if (!h.RunFramesAndCapture(12u, creviceEye, &illum, kWidth, kHeight, false, uploadCreviceScene, crevA) ||
        !h.RunFramesAndCapture(1u, creviceEye, &illum, kWidth, kHeight, false, uploadCreviceScene, crevB))
    {
        return false;
    }

    outCrevStats = AnalyzeRoi(crevB, 300u, 140u, 345u, 225u);
    outCrevDiff = AnalyzeTemporalDiffRoi(crevA, crevB, 300u, 140u, 345u, 225u);
    return true;
}

bool VerifyDistantWaterStats(const RoiStats &waterStats,
                             const TemporalDiffStats &waterDiff,
                             const RoiStats &waterIndStats,
                             const TemporalDiffStats &waterIndDiff)
{
    const bool finiteLit =
        waterStats.nonFiniteCount == 0u && waterDiff.nonFiniteCount == 0u &&
        waterIndStats.nonFiniteCount == 0u && waterIndDiff.nonFiniteCount == 0u &&
        waterStats.meanLum > 0.005 && waterIndStats.meanLum > 0.005;
    const bool stableWater =
        waterStats.maxImpulseRatio < 1.50 && waterDiff.meanAbsLumDiff < 0.035 &&
        waterIndStats.maxImpulseRatio < 1.30 && waterIndDiff.meanAbsLumDiff < 0.015 &&
        waterIndDiff.maxAbsLumDiff < 0.14;
    return Require(finiteLit, "Scenario 12d distant shadowed water ROI rendered finite lit geometry") &&
           Require(stableWater, "Scenario 12d water over shadow has stable GI without checkerboard sky flicker");
}

bool CaptureDistantWaterRoi(SmokeHarness &h,
                            const QrDrawFrameIlluminationParams &illum,
                            const float skyQuad[4][3],
                            const float skyNorm[3],
                            const float skyColor[3],
                            RoiStats &outWaterStats,
                            TemporalDiffStats &outWaterDiff)
{
    const float waterEye[3] = { 0.0f, -0.30f, 0.90f };
    auto uploadWaterScene = [&](uint32_t) -> bool {
        const float blocker[4][3] = {
            { -1.8f, 3.0f, 2.40f }, { -1.8f, 6.2f, 2.40f },
            {  1.8f, 6.2f, 2.40f }, {  1.8f, 3.0f, 2.40f },
        };
        const float water[4][3] = {
            { -2.4f, 2.2f, 0.45f }, {  2.4f, 2.2f, 0.45f },
            {  2.4f, 6.4f, 0.45f }, { -2.4f, 6.4f, 0.45f },
        };
        const float upNorm[3] = { 0.0f, 0.0f, 1.0f };
        const float blockerColor[3] = { 0.15f, 0.15f, 0.15f };
        const float waterColor[3] = { 0.22f, 0.36f, 0.26f };
        const float sunLightPos[3] = { 0.0f, 4.6f, 2.95f };
        const float sunLightCol[3] = { 12.0f, 11.0f, 9.5f };
        return UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009790ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_SKY,
                                 skyQuad, skyNorm, skyColor, 0.9f) &&
               UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009791ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                 blocker, skyNorm, blockerColor, 0.9f) &&
               UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009792ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                 water, upNorm, waterColor, 0.05f) &&
               UploadSpherical(h.Instance(), 9793ull, sunLightPos, sunLightCol, 0.25f);
    };

    Rgba16fImage waterA, waterB;
    if (!h.RunFramesAndCapture(14u, waterEye, &illum, kWidth, kHeight, false, uploadWaterScene, waterA) ||
        !h.RunFramesAndCapture(1u, waterEye, &illum, kWidth, kHeight, false, uploadWaterScene, waterB))
    {
        return false;
    }
    outWaterStats = AnalyzeRoi(waterB, 210u, 200u, 430u, 225u);
    outWaterDiff = AnalyzeTemporalDiffRoi(waterA, waterB, 210u, 200u, 430u, 225u);
    return true;
}

bool RunScenario12dDistantCreviceAndWaterGiStability(SmokeHarness &h)
{
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;

    const float brightSky[3] = { 0.45f, 0.70f, 1.0f };
    h.SetSkyAppearance(brightSky, 18.0f, 1.0f);
    h.SetSuppressAutoEyeJitter(true);

    const float skyQuad[4][3] = {
        { -2.6f, 1.0f, 3.25f }, { -2.6f, 7.2f, 3.25f },
        {  2.6f, 7.2f, 3.25f }, {  2.6f, 1.0f, 3.25f },
    };
    const float skyNorm[3] = { 0.0f, 0.0f, -1.0f };
    const float skyColor[3] = { 1.0f, 1.0f, 1.0f };

    RoiStats crevStats;
    TemporalDiffStats crevDiff;
    bool ok = CheckDistantCreviceStability(h, illum, skyQuad, skyNorm, skyColor, crevStats, crevDiff);

    RoiStats waterStats;
    TemporalDiffStats waterDiff;
    ok = ok && CaptureDistantWaterRoi(h, illum, skyQuad, skyNorm, skyColor, waterStats, waterDiff);

    RoiStats waterIndStats;
    TemporalDiffStats waterIndDiff;
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
    ok = ok && CaptureDistantWaterRoi(h, illum, skyQuad, skyNorm, skyColor, waterIndStats, waterIndDiff);
    h.SetDebugDrawFlags(0u);
    h.SetSuppressAutoEyeJitter(false);
    h.ResetSkyAppearance();
    if (!ok)
    {
        return false;
    }

    std::printf("Scenario 12d (Distant Crevice & Water GI Stability): crevice=(lum=%.4f salt=%.2f dtMean=%.4f dtMax=%.4f) "
                "water=(lum=%.4f salt=%.2f dtMean=%.4f dtMax=%.4f) waterInd=(lum=%.4f salt=%.2f dtMean=%.4f dtMax=%.4f) vuidErrs=%u\n",
                crevStats.meanLum, crevStats.maxImpulseRatio, crevDiff.meanAbsLumDiff, crevDiff.maxAbsLumDiff,
                waterStats.meanLum, waterStats.maxImpulseRatio, waterDiff.meanAbsLumDiff, waterDiff.maxAbsLumDiff,
                waterIndStats.meanLum, waterIndStats.maxImpulseRatio, waterIndDiff.meanAbsLumDiff, waterIndDiff.maxAbsLumDiff,
                h.ValidationErrors());

    return VerifyDistantCreviceStats(h, crevStats, crevDiff) &&
           VerifyDistantWaterStats(waterStats, waterDiff, waterIndStats, waterIndDiff) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 12d zero Vulkan/NVRHI validation errors");
}

bool UploadDynamicPomPanel(QrInstance instance, QrMaterial pomMat, uint64_t uniqueID)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { -2.2f, 2.6f, 0.6f },
        { -0.3f, 2.6f, 0.6f },
        { -0.3f, 2.6f, 2.1f },
        { -2.2f, 2.6f, 2.1f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 4.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
    geom.layerColors[2] = { 1.0f, 1.0f, 0.14f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = pomMat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.geomMaterial.layerMaterials[2] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.75f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload dynamic POM panel");
}

bool UploadFacetedDynamicSoldier(QrInstance instance, QrMaterial mat, uint64_t uniqueID, float xCenter)
{
    QrVertex verts[6] = {};
    const float coords[6][3] = {
        { xCenter - 0.16f, 3.92f, 0.05f },
        { xCenter,         3.74f, 0.05f },
        { xCenter + 0.16f, 3.92f, 0.05f },
        { xCenter - 0.16f, 3.92f, 1.85f },
        { xCenter,         3.74f, 1.85f },
        { xCenter + 0.16f, 3.92f, 1.85f },
    };
    const float normals[6][3] = {
        { -0.75f, -0.66f, 0.0f },
        { -0.75f, -0.66f, 0.0f },
        {  0.75f, -0.66f, 0.0f },
        { -0.75f, -0.66f, 0.0f },
        {  0.75f, -0.66f, 0.0f },
        {  0.75f, -0.66f, 0.0f },
    };
    const float uvs[6][2] = {
        { 0.0f, 0.0f }, { 0.5f, 0.0f }, { 1.0f, 0.0f },
        { 0.0f, 1.0f }, { 0.5f, 1.0f }, { 1.0f, 1.0f },
    };
    for (int i = 0; i < 6; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        std::copy_n(normals[i], 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[12] = { 0, 1, 4, 0, 4, 3, 1, 2, 5, 1, 5, 4 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 6;
    geom.pVertices = verts;
    geom.indexCount = 12;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.72f, 0.68f, 0.65f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.35f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload faceted dynamic soldier");
}

bool RunScenario13W33PomSsdoAndContactShadows(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadPomScene = [&](uint32_t) -> bool {
        const float spotPos[3] = { -1.25f, 2.32f, 2.25f };
        const float spotDir[3] = { 0.0f, 0.30f, -0.95f };
        const float spotCol[3] = { 3.6f, 3.4f, 3.1f };
        const float glassFillPos[3] = { 1.3f, 2.0f, 1.9f };
        const float glassFillCol[3] = { 3.0f, 3.0f, 3.0f };
        return UploadDynamicPomPanel(h.Instance(), h.PomMat(), 0x4000000000009801ull) &&
               UploadDirectionalSpot(h.Instance(), 9802ull, spotPos, spotDir, spotCol) &&
               UploadSpherical(h.Instance(), 9803ull, glassFillPos, glassFillCol, 0.2f);
    };

    for (uint32_t fgMode = 0u; fgMode <= 1u; fgMode++)
    {
        QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
        illum.lightGridEnabled = 1u;
        illum.restirEnabled = QR_TRUE;
        illum.lightVolumeEnabled = 1u;
        illum.radianceCacheEnabled = 1u;
        illum.radianceCacheSplitEnabled = 1u;
        illum.finalGatherEnabled = fgMode;
        illum.finalGatherQuality = 0u;
        illum.ssdoEnabled = 0u;

        Rgba16fImage warmup;
        if (!h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, uploadPomScene, warmup))
        {
            return false;
        }

        Rgba16fImage imgOff;
        if (!h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadPomScene, imgOff))
        {
            return false;
        }

        illum.ssdoEnabled = 1u;
        illum.ssdoStrength = 1.6f;
        illum.ssdoRadius = 0.45f;
        Rgba16fImage imgOn;
        if (!h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadPomScene, imgOn))
        {
            return false;
        }

        const RoiStats pomOff = AnalyzeRoi(imgOff, 130u, 125u, 255u, 225u);
        const RoiStats pomOn = AnalyzeRoi(imgOn, 130u, 125u, 255u, 225u);
        const RoiStats glassOff = AnalyzeRoi(imgOff, 415u, 95u, 530u, 150u);
        const RoiStats glassOn = AnalyzeRoi(imgOn, 415u, 95u, 530u, 150u);
        std::printf("Scenario 13 (W3.3 POM SSDO+Contact fg=%u): pom=%.4f->%.4f glass=%.4f->%.4f vuidErrs=%u\n",
                    fgMode, pomOff.meanLum, pomOn.meanLum, glassOff.meanLum, glassOn.meanLum,
                    h.ValidationErrors());

        if (!Require(pomOn.meanLum > pomOff.meanLum * 0.35 && pomOn.meanLum < pomOff.meanLum * 0.96,
                     "Scenario 13 Relief POM crevices receive SSDO and per-light contact shadows") ||
            !Require(glassOff.meanLum > 0.01 && glassOn.meanLum >= glassOff.meanLum * 0.90,
                     "Scenario 13 glass split surfaces stay immune to SSDO/contact occlusion") ||
            !Require(h.ValidationErrors() == 0u,
                     "Scenario 13 zero Vulkan/NVRHI validation errors"))
        {
            return false;
        }
    }
    return true;
}

void PopulateStreamingLocalVolumes(QrDrawFrameIlluminationParams &illum)
{
    illum.lightVolumeLocalCount = 48u;
    illum.lightVolumeLocal[0].origin = { { 0.0f, 3.8f, 1.4f } };
    illum.lightVolumeLocal[0].bounds = 4.2f;
    illum.lightVolumeLocal[0].halfExtents = { { 3.2f, 4.2f, 1.9f } };
    for (uint32_t i = 1u; i < 48u; i++)
    {
        illum.lightVolumeLocal[i].origin = { { float(i) * 8.0f, 3.8f, 1.4f } };
        illum.lightVolumeLocal[i].bounds = 3.5f;
        illum.lightVolumeLocal[i].halfExtents = { { 3.5f, 2.5f, 1.8f } };
    }
}

bool RunScenario14W35LocalVolumeStreamingTeleportAndObb(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    const float farEye[3] = { 360.0f, 0.2f, 1.3f };
    const float brightSky[3] = { 1.0f, 1.0f, 1.0f };
    h.SetSkyAppearance(brightSky, 8.0f, 8.0f);

    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.giBounceRays = 1.0f;
    illum.lightVolumeEnabled = 1u;
    illum.lightVolumeWeight = 1.0f;
    illum.lightVolumeRays = 32u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    PopulateStreamingLocalVolumes(illum);

    auto uploadLightsAndReachOverride = [&](uint32_t) -> bool {
        const float spotPos[3] = { 0.0f, 3.8f, 2.35f };
        const float tiltedDir[3] = { 0.35f, 0.25f, 0.903f };
        const float spotCol[3] = { 42.0f, 36.0f, 28.0f };
        const uint64_t overrideId = 9901ull;
        const float overrideReach = 12.0f;
        return UploadDirectionalSpot(h.Instance(), overrideId, spotPos, tiltedDir, spotCol) &&
               CheckQr(qrSetLightGridReachOverrides(h.Instance(), &overrideId, &overrideReach, 1u),
                       "set light-grid reach override");
    };

    Rgba16fImage imgEvicted;
    Rgba16fImage imgTeleport1;
    Rgba16fImage imgConverged;
    const bool ran =
        h.RunFramesAndCapture(4u, farEye, &illum, kWidth, kHeight, false, uploadLightsAndReachOverride, imgEvicted) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadLightsAndReachOverride, imgTeleport1) &&
        h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadLightsAndReachOverride, imgConverged);

    uint64_t dummyId = 0ull;
    float dummyReach = 0.0f;
    (void)qrSetLightGridReachOverrides(h.Instance(), &dummyId, &dummyReach, 0u);
    h.ResetSkyAppearance();
    if (!ran)
    {
        return false;
    }

    const RoiStats sTel1 = AnalyzeRoi(imgTeleport1, 160u, 240u, 480u, 330u);
    const RoiStats sConv = AnalyzeRoi(imgConverged, 160u, 240u, 480u, 330u);
    std::printf("Scenario 14 (W3.5 48->32 Local GI + Teleport + OBB): tel1Lum=%.4f (max=%.4f) convLum=%.4f vuidErrs=%u\n",
                sTel1.meanLum, sTel1.maxLum, sConv.meanLum, h.ValidationErrors());

    return Require(sTel1.meanLum < 0.55 && sTel1.maxLum < 0.95,
                   "Scenario 14 cold local volume teleport into bright-sky map does not flash white") &&
           Require(sConv.meanLum > 1e-3,
                   "Scenario 14 streamed non-uniform local volume + OBB spotlight converges cleanly") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 14 zero Vulkan/NVRHI validation errors");
}

QrDrawFrameIlluminationParams MakeW36FullStackIllum(const SmokeHarness &h, uint32_t asyncEnabled)
{
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.lightVolumeWeight = 0.5f;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.transparencyFroxelEnabled = 1u;
    illum.transparencyFroxelQuality = 1u;
    illum.transparencyFroxelBlend = 1.0f;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;
    illum.asyncComputeEnabled = asyncEnabled;
    return illum;
}

float FindGpuPassMs(const QrFrameStats &frameStats, const char *targetName)
{
    for (uint32_t p = 0u; p < QR_GPU_PASS_COUNT; p++)
    {
        const char *name = qrGetGpuPassName(p);
        if (name != nullptr && std::strcmp(name, targetName) == 0)
        {
            return frameStats.gpuPassMs[p];
        }
    }
    return -1.0f;
}

bool AreSlide32CoreTimersPositive(const QrIdTech8GpuTimings &t)
{
    return t.frameTotalMs > 0.0f && t.directRestirMs > 0.0f && t.streamlinedComposeMs > 0.0f &&
           t.finalGatherMs > 0.0f && t.giDenoiseMs > 0.0f && t.giUpscaleMs > 0.0f;
}

bool AreSlide32AsyncTimersPositive(const QrIdTech8GpuTimings &t)
{
    return t.ssdoTraceMs > 0.0f && t.ssdoDenoiseMs > 0.0f && t.froxelsMs > 0.0f &&
           (t.lightVolumeTraceMs + t.lightVolumeIntegrateMs) > 0.0f;
}

bool CheckSlide32GpuTimingsAndLazyVram(QrInstance instance, uint64_t initialLazyBytes)
{
    QrIdTech8GpuTimings t = {};
    QrFrameStats frameStats = {};
    if (!Require(qrGetIdTech8GpuTimings(nullptr, &t) != QR_SUCCESS &&
                     qrGetIdTech8GpuTimings(instance, nullptr) == QR_WRONG_ARGUMENT,
                 "Scenario 15 qrGetIdTech8GpuTimings rejects null arguments") ||
        !CheckQr(qrGetIdTech8GpuTimings(instance, &t), "get W3.6 Slide 32 GPU timings") ||
        !CheckQr(qrGetFrameStatsEx(instance, &frameStats), "get W3.6 frame pass stats"))
    {
        return false;
    }

    const float gradientPassMs = FindGpuPassMs(frameStats, "gradient");
    const double lazyMb = double(initialLazyBytes) / (1024.0 * 1024.0);
    const double grownMb = double(t.framebufferAllocatedBytes) / (1024.0 * 1024.0);
    std::printf("Scenario 15 (W3.6 Slide 32 Timings & Lazy VRAM): valid=%u async=%u frame=%.2fms "
                "lv=(%.2f+%.2f+%.2f)ms fg=(%.2f+%.2f+%.2f)ms ssdo=(%.2f+%.2f)ms frox=%.2fms "
                "direct=%.2fms compose=%.2fms grad=%.3fms fbMem=%.1f->%.1f MiB\n",
                t.valid, t.asyncComputeActive, t.frameTotalMs,
                t.lightVolumeTraceMs, t.lightVolumeShadeMs, t.lightVolumeIntegrateMs,
                t.finalGatherMs, t.giDenoiseMs, t.giUpscaleMs,
                t.ssdoTraceMs, t.ssdoDenoiseMs, t.froxelsMs,
                t.directRestirMs, t.streamlinedComposeMs,
                gradientPassMs, lazyMb, grownMb);

    const float allTimings[17] = {
        t.frameTotalMs,     t.lightGridMs,          t.lightVolumeTraceMs, t.lightVolumeShadeMs,
        t.lightVolumeIntegrateMs, t.wrcWarmupMs,    t.finalGatherMs,      t.giDenoiseMs,
        t.giUpscaleMs,      t.indSpecHiZMs,         t.indSpecTraceMs,     t.indSpecUpscaleMs,
        t.ssdoTraceMs,      t.ssdoDenoiseMs,        t.froxelsMs,          t.directRestirMs,
        t.streamlinedComposeMs,
    };
    bool allTimingsFiniteNonNeg = true;
    for (float v : allTimings)
    {
        if (!std::isfinite(v) || v < 0.0f)
        {
            allTimingsFiniteNonNeg = false;
            break;
        }
    }

    return Require(t.valid == QR_TRUE && t.asyncComputeActive == QR_TRUE,
                   "Scenario 15 Slide 32 timings valid with multi-window Async Compute active") &&
           Require(allTimingsFiniteNonNeg,
                   "Scenario 15 all 17 Slide 32 GPU timing counters are finite and non-negative") &&
           Require(AreSlide32CoreTimersPositive(t) && AreSlide32AsyncTimersPositive(t),
                   "Scenario 15 Slide 32 sub-pass GPU timers report positive durations") &&
           Require(gradientPassMs == 0.0f,
                   "Scenario 15 legacy gradient reproject pass is bypassed in streamlined compose") &&
           Require(initialLazyBytes > 0ull &&
                       t.framebufferAllocatedBytes > initialLazyBytes + (10ull * 1024ull * 1024ull),
                   "Scenario 15 lazy 1x1 legacy GI stubs save VRAM until legacy GI is requested");
}

bool UploadRasterSkyQuad(QrInstance instance, QrMaterial mat)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { -16.0f, 16.0f, 8.0f },
        {  16.0f, 16.0f, 8.0f },
        {  16.0f, 16.0f, -8.0f },
        { -16.0f, 16.0f, -8.0f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };

    QrRasterizedGeometryUploadInfo skyQuad = {};
    skyQuad.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY;
    skyQuad.vertexCount = 4u;
    skyQuad.pVertices = verts;
    skyQuad.indexCount = 6u;
    skyQuad.pIndices = indices;
    MakeIdentityTransform(skyQuad.transform);
    skyQuad.color = { 0.4f, 0.6f, 0.9f, 1.0f };
    skyQuad.texCoordScale[0] = 1.0f;
    skyQuad.texCoordScale[1] = 1.0f;
    skyQuad.material = mat;
    skyQuad.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
    return CheckQr(qrUploadRasterizedGeometry(instance, &skyQuad, nullptr, nullptr),
                   "upload raster sky quad");
}

bool VerifyW36RasterAndProceduralSkyAsync(SmokeHarness &h,
                                          const float eye[3],
                                          const QrDrawFrameIlluminationParams &illumAsync)
{
    auto uploadNoExtraLights = [](uint32_t) -> bool { return true; };
    auto uploadWithRasterSky = [&](uint32_t) -> bool {
        return UploadRasterSkyQuad(h.Instance(), h.WhiteMat());
    };

    Rgba16fImage imgRasterDraws;
    Rgba16fImage imgRasterEmpty;
    Rgba16fImage imgProcedural;

    h.SetSkyType(QR_SKY_TYPE_RASTERIZED_GEOMETRY);
    const bool ranRaster =
        h.RunFramesAndCapture(4u, eye, &illumAsync, kWidth, kHeight, false, uploadWithRasterSky, imgRasterDraws) &&
        h.RunFramesAndCapture(4u, eye, &illumAsync, kWidth, kHeight, false, uploadNoExtraLights, imgRasterEmpty);

    h.SetSkyType(QR_SKY_TYPE_PROCEDURAL);
    const bool ranProcedural =
        h.RunFramesAndCapture(4u, eye, &illumAsync, kWidth, kHeight, false, uploadNoExtraLights, imgProcedural);

    h.ResetSkyAppearance();
    return ranRaster && ranProcedural &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 15 rasterized & procedural sky stay state-tracked across Async #1a/#1b");
}

bool RequireRoiFlashCleared(const char *msg,
                            const RoiStats &base,
                            const RoiStats &flash,
                            const RoiStats &post3,
                            const RoiStats &post6)
{
    const double delta = flash.meanLum - base.meanLum;
    const bool cleared = delta > 0.08 &&
                         std::fabs(post3.meanLum - base.meanLum) < 0.12 * delta + 0.008 &&
                         std::fabs(post6.meanLum - base.meanLum) < 0.05 * delta + 0.005;
    return Require(cleared, msg);
}

bool UploadMuzzleFlashScene(QrInstance instance,
                            QrMaterial whiteMat,
                            float soldierX,
                            float weaponZ,
                            float flashScale)
{
    const float dimFillPos[3] = { 2.4f, 6.5f, 2.8f };
    const float dimFillCol[3] = { 0.14f, 0.14f, 0.16f };
    const float flashPos[3] = { -0.10f, 1.35f, 0.72f };
    const float flashCol[3] = {
        42.0f * flashScale, 26.0f * flashScale, 10.0f * flashScale,
    };
    const bool baseOk =
        UploadFacetedDynamicSoldier(instance, whiteMat, 0x4000000000009790ull, soldierX) &&
        UploadFirstPersonBevelStrip(instance, whiteMat, 0x4000000000009791ull, weaponZ, 0.25f) &&
        UploadSpherical(instance, 9792ull, dimFillPos, dimFillCol, 0.20f);
    if (!baseOk)
    {
        return false;
    }
    return (flashScale <= 0.0f) || UploadSpherical(instance, 9793ull, flashPos, flashCol, 0.18f);
}

bool CheckMuzzleFlashRecoveryCase(SmokeHarness &h, float fixedAlbedo, bool rampDecay)
{
    const float eye[3] = { 0.0f, 0.2f, 0.78f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = fixedAlbedo;

    float curSoldierX = -0.82f;
    float curWeaponZ = 0.0f;
    float curFlashScale = 0.0f;
    auto uploadDynamicScene = [&](uint32_t) -> bool {
        return UploadMuzzleFlashScene(h.Instance(), h.WhiteMat(), curSoldierX, curWeaponZ, curFlashScale);
    };

    Rgba16fImage baseImg, flashImg, post3Img, post6Img;
    h.SetSuppressAutoEyeJitter(true);
    bool ok = h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadDynamicScene, baseImg);
    curFlashScale = 1.0f;
    curWeaponZ = 0.015f;
    ok = ok && h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadDynamicScene, flashImg);

    for (uint32_t i = 0; rampDecay && ok && i < 4u; i++)
    {
        static constexpr float kRampScales[4] = { 0.72f, 0.45f, 0.20f, 0.06f };
        Rgba16fImage rampImg;
        curFlashScale = kRampScales[i];
        curWeaponZ = 0.012f - 0.003f * float(i);
        ok = h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadDynamicScene, rampImg);
    }

    auto stepExtinction = [&](uint32_t startFrame, Rgba16fImage &outImg) -> bool {
        for (uint32_t s = 0u; s < 3u; s++)
        {
            curFlashScale = 0.0f;
            curSoldierX = -0.82f + 0.04f * float(startFrame + s);
            curWeaponZ = 0.004f * float((startFrame + s) % 3u);
            if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadDynamicScene, outImg))
            {
                return false;
            }
        }
        return true;
    };
    ok = ok && stepExtinction(1u, post3Img) && stepExtinction(4u, post6Img);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats sBase = AnalyzeRoi(baseImg, 240u, 130u, 260u, 195u);
    const RoiStats sFlash = AnalyzeRoi(flashImg, 240u, 130u, 260u, 195u);
    const RoiStats sPost3 = AnalyzeRoi(post3Img, 250u, 130u, 270u, 195u);
    const RoiStats sPost6 = AnalyzeRoi(post6Img, 260u, 130u, 280u, 195u);

    const RoiStats wBase = AnalyzeRoi(baseImg, 290u, 275u, 350u, 310u);
    const RoiStats wFlash = AnalyzeRoi(flashImg, 290u, 275u, 350u, 310u);
    const RoiStats wPost3 = AnalyzeRoi(post3Img, 290u, 275u, 350u, 310u);
    const RoiStats wPost6 = AnalyzeRoi(post6Img, 290u, 275u, 350u, 310u);

    const RoiStats fBase = AnalyzeRoi(baseImg, 416u, 278u, 434u, 302u);
    const RoiStats fFlash = AnalyzeRoi(flashImg, 416u, 278u, 434u, 302u);
    const RoiStats fPost3 = AnalyzeRoi(post3Img, 416u, 278u, 434u, 302u);
    const RoiStats fPost6 = AnalyzeRoi(post6Img, 416u, 278u, 434u, 302u);

    std::printf("Scenario 12e (MuzzleFlashRecovery alb=%.1f ramp=%u): "
                "soldier %.4f->%.4f->p3=%.4f->p6=%.4f | "
                "weapon %.4f->%.4f->p3=%.4f->p6=%.4f | "
                "floor %.4f->%.4f->p3=%.4f->p6=%.4f vuidErrs=%u\n",
                fixedAlbedo, rampDecay ? 1u : 0u,
                sBase.meanLum, sFlash.meanLum, sPost3.meanLum, sPost6.meanLum,
                wBase.meanLum, wFlash.meanLum, wPost3.meanLum, wPost6.meanLum,
                fBase.meanLum, fFlash.meanLum, fPost3.meanLum, fPost6.meanLum,
                h.ValidationErrors());

    return RequireRoiFlashCleared("Scenario 12e moving faceted dynamic soldier clears muzzle-flash glow within 3-6 frames",
                                  sBase, sFlash, sPost3, sPost6) &&
           RequireRoiFlashCleared("Scenario 12e recoiling first-person weapon clears muzzle-flash glow within 3-6 frames",
                                  wBase, wFlash, wPost3, wPost6) &&
           RequireRoiFlashCleared("Scenario 12e floor adjacent to weapon silhouette clears glow without trail",
                                  fBase, fFlash, fPost3, fPost6) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 12e zero Vulkan/NVRHI validation errors");
}

bool RunScenario12eDynamicMuzzleFlashRecovery(SmokeHarness &h)
{
    // Flush LightVolume cascades from Scenario 12d's bright sky cleanly before dark-room baselines.
    const float farResetEye[3] = { 360.0f, 0.2f, 0.78f };
    const QrDrawFrameIlluminationParams illumReset = MakeW36FullStackIllum(h, 1u);
    auto uploadEmpty = [](uint32_t) -> bool { return true; };
    Rgba16fImage resetImg;
    if (!h.RunFramesAndCapture(2u, farResetEye, &illumReset, kWidth, kHeight, false, uploadEmpty, resetImg))
    {
        return false;
    }

    return CheckMuzzleFlashRecoveryCase(h, 0.0f, false) &&
           CheckMuzzleFlashRecoveryCase(h, 0.0f, true) &&
           CheckMuzzleFlashRecoveryCase(h, 0.5f, true);
}

template <typename UploadFn>
bool VerifyScenario15AsyncStatsAndParity(SmokeHarness &h,
                                        const float eye[3],
                                        const QrDrawFrameIlluminationParams &illumAsync,
                                        UploadFn &&uploadW36Scene,
                                        const RoiStats &sSync,
                                        const RoiStats &sAsync,
                                        const RoiStats &sConv,
                                        const TemporalDiffStats &convDiff)
{
    const double relDiff = std::fabs(sAsync.meanLum - sSync.meanLum) / std::max(sSync.meanLum, 1e-4);
    std::printf("Scenario 15 (W3.6 Sky-Split Async #1a/#1b/#2 Parity & Noise): syncLum=%.4f asyncLum=%.4f relDiff=%.2f%% "
                "convDtMean=%.4f convDtMax=%.4f convSalt=%.2f vuidErrs=%u\n",
                sSync.meanLum, sAsync.meanLum, relDiff * 100.0,
                convDiff.meanAbsLumDiff, convDiff.maxAbsLumDiff, sConv.maxImpulseRatio, h.ValidationErrors());

    QrFrameStats asyncStats = {};
    uint32_t publicRays = 0u;
    uint32_t publicFps = 0u;
    const bool gotAsyncStats =
        h.CollectRayStats(eye, &illumAsync, true, uploadW36Scene, asyncStats) &&
        CheckQr(qrGetFrameStats(h.Instance(), &publicRays, &publicFps), "get public ray stats");
    std::printf("Scenario 15 (W3.6 Async RayStats): totalRays=%u publicRays=%u\n",
                asyncStats.raysTotal, publicRays);

    const bool lumMatches = sSync.meanLum > 0.05 && sAsync.meanLum > 0.05 && relDiff < 0.05;
    const bool composeClean = convDiff.nonFiniteCount == 0u && convDiff.meanAbsLumDiff < 0.005 &&
                              convDiff.maxAbsLumDiff < 0.035 && sConv.maxImpulseRatio < 1.15;
    return Require(lumMatches, "Scenario 15 sky-split multi-window Async Compute matches synchronous luminance (<5%)") &&
           Require(composeClean, "Scenario 15 converged 4-pass streamlined compose stays temporally & spatially noise-free") &&
           Require(gotAsyncStats && asyncStats.raysTotal > 0u && publicRays == asyncStats.raysTotal,
                   "Scenario 15 async compute frames populate dedicated RayStats cleanly");
}

bool RunScenario15W36AsyncSkySplitTimingsAndLazyVram(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    const float brightSky[3] = { 0.45f, 0.70f, 1.0f };
    h.SetSkyAppearance(brightSky, 10.0f, 4.0f);

    const float skyQuad[4][3] = {
        { -2.6f, 1.0f, 3.25f }, { -2.6f, 7.2f, 3.25f },
        {  2.6f, 7.2f, 3.25f }, {  2.6f, 1.0f, 3.25f },
    };
    const float skyNorm[3] = { 0.0f, 0.0f, -1.0f };
    const float skyColor[3] = { 1.0f, 1.0f, 1.0f };

    auto uploadW36Scene = [&](uint32_t) -> bool {
        const float pPart[3] = { -1.1f, 2.8f, 2.4f };
        const float pGlass[3] = { 1.3f, 2.8f, 2.4f };
        const float colPart[3] = { 8.0f, 5.0f, 3.0f };
        const float colGlass[3] = { 3.0f, 5.0f, 10.0f };
        return UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000009950ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_SKY,
                                 skyQuad, skyNorm, skyColor, 0.9f) &&
               UploadSpherical(h.Instance(), 9951ull, pPart, colPart, 0.2f) &&
               UploadSpherical(h.Instance(), 9952ull, pGlass, colGlass, 0.2f);
    };

    const QrDrawFrameIlluminationParams illumSync = MakeW36FullStackIllum(h, 0u);
    const QrDrawFrameIlluminationParams illumAsync = MakeW36FullStackIllum(h, 1u);

    Rgba16fImage imgSync, imgAsync, imgAsyncConvPrev, imgAsyncConvCur;
    h.SetSuppressAutoEyeJitter(true);
    const bool ran =
        h.RunFramesAndCapture(10u, eye, &illumSync, kWidth, kHeight, true, uploadW36Scene, imgSync) &&
        h.RunFramesAndCapture(10u, eye, &illumAsync, kWidth, kHeight, true, uploadW36Scene, imgAsync) &&
        h.RunFramesAndCapture(12u, eye, &illumAsync, kWidth, kHeight, true, uploadW36Scene, imgAsyncConvPrev) &&
        h.RunFramesAndCapture(1u, eye, &illumAsync, kWidth, kHeight, true, uploadW36Scene, imgAsyncConvCur);
    h.SetSuppressAutoEyeJitter(false);
    h.ResetSkyAppearance();
    if (!ran)
    {
        return false;
    }

    const RoiStats sSync = AnalyzeRoi(imgSync, 80u, 160u, 560u, 320u);
    const RoiStats sAsync = AnalyzeRoi(imgAsync, 80u, 160u, 560u, 320u);
    const RoiStats sConv = AnalyzeRoi(imgAsyncConvCur, 80u, 160u, 560u, 320u);
    const TemporalDiffStats convDiff = AnalyzeTemporalDiffRoi(imgAsyncConvPrev, imgAsyncConvCur, 80u, 160u, 560u, 320u);

    return VerifyScenario15AsyncStatsAndParity(h, eye, illumAsync, uploadW36Scene, sSync, sAsync, sConv, convDiff) &&
           CheckSlide32GpuTimingsAndLazyVram(h.Instance(), h.InitialLazyFbBytes()) &&
           VerifyW36RasterAndProceduralSkyAsync(h, eye, illumAsync) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 15 zero Vulkan/NVRHI validation errors");
}

bool UploadDirectionalSun(QrInstance instance, uint64_t uniqueID, const float dir[3],
                          const float color[3], float angularDiameterDegrees)
{
    QrDirectionalLightUploadInfo sun = {};
    sun.uniqueID = uniqueID;
    sun.direction = { { dir[0], dir[1], dir[2] } };
    sun.color = { { color[0], color[1], color[2] } };
    sun.angularDiameterDegrees = angularDiameterDegrees;
    return CheckQr(qrUploadDirectionalLight(instance, &sun), "upload directional sun");
}

bool UploadOccludedBrightWallScene(QrInstance instance, QrMaterial whiteMat, bool includeOccludedLamps)
{
    // Seal completely past room bounds (x=[-3.2,3.2], z=[0,3.4]) so occluded lamps behind y=4.9
    // cannot leak GI bounce light around edges into the front chamber.
    const float blocker[4][3] = {
        { -3.35f, 4.9f, -0.1f }, {  3.35f, 4.9f, -0.1f },
        {  3.35f, 4.9f,  3.5f }, { -3.35f, 4.9f,  3.5f },
    };
    const float blockerNorm[3] = { 0.0f, -1.0f, 0.0f };
    const float blockerCol[3] = { 0.45f, 0.45f, 0.48f };
    if (!UploadDynamicQuad(instance, whiteMat, 0x4000000000009A10ull,
                           QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                           blocker, blockerNorm, blockerCol, 0.85f))
    {
        return false;
    }

    const float visPos[3] = { 0.0f, 2.7f, 2.2f };
    const float visCol[3] = { 3.5f, 3.5f, 3.5f };
    if (!UploadSpherical(instance, 9960ull, visPos, visCol, 0.20f))
    {
        return false;
    }

    if (!includeOccludedLamps)
    {
        return true;
    }

    const float occCol[3] = { 120.0f, 60.0f, 30.0f };
    for (uint32_t i = 0; i < 4u; i++)
    {
        const float occPos[3] = { -1.8f + 1.2f * float(i), 6.2f, 1.8f };
        if (!UploadSpherical(instance, 9961ull + i, occPos, occCol, 0.25f))
        {
            return false;
        }
    }
    return true;
}

bool CheckScenario16aCase(SmokeHarness &h, float fixedAlbedo, bool moving)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illumTruth = MakeW36FullStackIllum(h, 1u);
    illumTruth.restirEnabled = QR_FALSE;
    illumTruth.fixedAlbedo = fixedAlbedo;

    QrDrawFrameIlluminationParams illumRestir = illumTruth;
    illumRestir.restirEnabled = QR_TRUE;
    illumRestir.restirCandidates = 8u;

    auto uploadTruth = [&](uint32_t) -> bool {
        return UploadOccludedBrightWallScene(h.Instance(), h.WhiteMat(), false);
    };
    auto uploadOccluded = [&](uint32_t) -> bool {
        return UploadOccludedBrightWallScene(h.Instance(), h.WhiteMat(), true);
    };

    Rgba16fImage imgTruth, imgRestirPrev, imgRestirCur;
    h.SetSuppressAutoEyeJitter(true);
    h.SetEyeStepY(moving ? 0.14f : 0.0f);
    const bool ok =
        h.RunFramesAndCapture(10u, eye, &illumTruth, kWidth, kHeight, false, uploadTruth, imgTruth) &&
        h.RunFramesAndCapture(16u, eye, &illumRestir, kWidth, kHeight, false, uploadOccluded, imgRestirPrev) &&
        h.RunFramesAndCapture(1u, eye, &illumRestir, kWidth, kHeight, false, uploadOccluded, imgRestirCur);
    h.SetEyeStepY(0.0f);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats sTruth = AnalyzeRoi(imgTruth, 140u, 220u, 500u, 330u);
    const RoiStats sRes = AnalyzeRoi(imgRestirCur, 140u, 220u, 500u, 330u);
    const TemporalDiffStats diff = AnalyzeTemporalDiffRoi(imgRestirPrev, imgRestirCur, 140u, 220u, 500u, 330u);
    const double relErr = std::fabs(sRes.meanLum - sTruth.meanLum) / std::max(sTruth.meanLum, 1e-4);

    std::printf("Scenario 16a (PreReuseVis alb=%.1f mov=%u): truth=%.4f restir=%.4f relErr=%.1f%% salt=%.2f dtMean=%.4f\n",
                fixedAlbedo, moving ? 1u : 0u, sTruth.meanLum, sRes.meanLum,
                relErr * 100.0, sRes.maxImpulseRatio, diff.meanAbsLumDiff);

    return Require(sTruth.meanLum > 0.05 && sRes.meanLum > 0.05 && relErr < 0.15,
                   "Scenario 16a pre-reuse visibility keeps ReSTIR unbiased next to bright occluded lights") &&
           Require(sRes.maxImpulseRatio < 1.40 && diff.nonFiniteCount == 0u &&
                       (moving || diff.meanAbsLumDiff < 0.015),
                   "Scenario 16a pre-reuse visibility + current-frame spatial reuse stays noise-free");
}

bool CheckScenario16aFreshDisocclusion(SmokeHarness &h)
{
    const float farEye[3] = { 360.0f, 0.2f, 1.3f };
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.restirEnabled = QR_TRUE;
    illum.restirCandidates = 8u;
    illum.fixedAlbedo = 0.5f;

    auto uploadMultiLightRoom = [&](uint32_t) -> bool {
        const float col[3] = { 2.4f, 2.2f, 2.0f };
        for (uint32_t i = 0; i < 8u; i++)
        {
            const float x = -2.2f + 1.46f * float(i % 4u);
            const float y = (i < 4u) ? 2.2f : 5.4f;
            const float pos[3] = { x, y, 2.5f };
            if (!UploadSpherical(h.Instance(), 9965ull + i, pos, col, 0.18f))
            {
                return false;
            }
        }
        return true;
    };

    Rgba16fImage imgFar, imgFresh, imgConv;
    h.SetSuppressAutoEyeJitter(true);
    const bool ok =
        h.RunFramesAndCapture(2u, farEye, &illum, kWidth, kHeight, false, uploadMultiLightRoom, imgFar) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadMultiLightRoom, imgFresh) &&
        h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadMultiLightRoom, imgConv);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats sFresh = AnalyzeRoi(imgFresh, 140u, 220u, 500u, 330u);
    const RoiStats sConv = AnalyzeRoi(imgConv, 140u, 220u, 500u, 330u);
    const double relErr = std::fabs(sFresh.meanLum - sConv.meanLum) / std::max(sConv.meanLum, 1e-4);
    std::printf("Scenario 16a (FreshDisocclusion CurFrameSpatial): fresh=%.4f (salt=%.2f) conv=%.4f relErr=%.1f%%\n",
                sFresh.meanLum, sFresh.maxImpulseRatio, sConv.meanLum, relErr * 100.0);

    return Require(sFresh.meanLum > 0.10 && sFresh.nonFiniteCount == 0u &&
                       sFresh.maxImpulseRatio < 1.35 && relErr < 0.25,
                   "Scenario 16a current-frame spatial reuse stabilizes fresh disocclusion on frame 1");
}

bool UploadOutdoorSunCourtyard(QrInstance instance, QrMaterial whiteMat, bool includeLocalLights)
{
    const float floorPts[4][3] = {
        { 18.0f, -0.5f, 0.0f }, { 30.0f, -0.5f, 0.0f },
        { 30.0f,  9.0f, 0.0f }, { 18.0f,  9.0f, 0.0f },
    };
    const float floorNorm[3] = { 0.0f, 0.0f, 1.0f };
    const float floorCol[3] = { 0.65f, 0.65f, 0.65f };

    const float backPts[4][3] = {
        { 18.0f, 8.2f, 0.0f }, { 30.0f, 8.2f, 0.0f },
        { 30.0f, 8.2f, 4.5f }, { 18.0f, 8.2f, 4.5f },
    };
    const float backNorm[3] = { 0.0f, -1.0f, 0.0f };
    const float backCol[3] = { 0.58f, 0.58f, 0.60f };

    // Left shadow awning shadows x < 24.0 while leaving x > 24.0 directly sunlit.
    const float awningPts[4][3] = {
        { 18.0f, 6.5f, 2.6f }, { 24.0f, 6.5f, 2.6f },
        { 24.0f, -1.0f, 2.6f }, { 18.0f, -1.0f, 2.6f },
    };
    const float awningNorm[3] = { 0.0f, 0.0f, -1.0f };
    const float awningCol[3] = { 0.45f, 0.45f, 0.48f };

    if (!UploadDynamicQuad(instance, whiteMat, 0x4000000000009A20ull,
                           QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                           floorPts, floorNorm, floorCol, 0.85f) ||
        !UploadDynamicQuad(instance, whiteMat, 0x4000000000009A21ull,
                           QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                           backPts, backNorm, backCol, 0.85f) ||
        !UploadDynamicQuad(instance, whiteMat, 0x4000000000009A22ull,
                           QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                           awningPts, awningNorm, awningCol, 0.85f))
    {
        return false;
    }

    const float sunDir[3] = { 0.0f, 0.55f, -0.835165f };
    const float sunCol[3] = { 4.2f, 3.8f, 3.3f };
    if (!UploadDirectionalSun(instance, 9970ull, sunDir, sunCol, 1.0f))
    {
        return false;
    }

    if (!includeLocalLights)
    {
        return true;
    }

    const float torchPos[3] = { 21.8f, 3.6f, 1.5f };
    const float torchCol[3] = { 2.8f, 1.8f, 1.0f };
    const float lampPos[3] = { 26.5f, 4.2f, 1.9f };
    const float lampCol[3] = { 1.4f, 1.4f, 1.8f };
    return UploadSpherical(instance, 9971ull, torchPos, torchCol, 0.18f) &&
           UploadSpherical(instance, 9972ull, lampPos, lampCol, 0.18f);
}

bool CheckScenario16bSunCase(SmokeHarness &h, float fixedAlbedo, bool moving)
{
    const float eye[3] = { 24.0f, 0.2f, 1.4f };
    QrDrawFrameIlluminationParams illumNee = MakeW36FullStackIllum(h, 1u);
    illumNee.restirEnabled = QR_FALSE;
    illumNee.fixedAlbedo = fixedAlbedo;

    QrDrawFrameIlluminationParams illumRestir = illumNee;
    illumRestir.restirEnabled = QR_TRUE;
    illumRestir.restirCandidates = 8u;

    auto uploadCourtyard = [&](uint32_t) -> bool {
        return UploadOutdoorSunCourtyard(h.Instance(), h.WhiteMat(), true);
    };

    Rgba16fImage imgNee, imgResPrev, imgResCur;
    h.SetSuppressAutoEyeJitter(true);
    h.SetEyeStepY(moving ? 0.12f : 0.0f);
    const bool ok =
        h.RunFramesAndCapture(10u, eye, &illumNee, kWidth, kHeight, false, uploadCourtyard, imgNee) &&
        h.RunFramesAndCapture(14u, eye, &illumRestir, kWidth, kHeight, false, uploadCourtyard, imgResPrev) &&
        h.RunFramesAndCapture(1u, eye, &illumRestir, kWidth, kHeight, false, uploadCourtyard, imgResCur);
    h.SetEyeStepY(0.0f);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats neeSun = AnalyzeRoi(imgNee, 360u, 225u, 520u, 325u);
    const RoiStats resSun = AnalyzeRoi(imgResCur, 360u, 225u, 520u, 325u);
    const RoiStats neeShd = AnalyzeRoi(imgNee, 120u, 225u, 270u, 325u);
    const RoiStats resShd = AnalyzeRoi(imgResCur, 120u, 225u, 270u, 325u);
    const TemporalDiffStats shdDiff = AnalyzeTemporalDiffRoi(imgResPrev, imgResCur, 120u, 225u, 270u, 325u);

    const double sunRelErr = std::fabs(resSun.meanLum - neeSun.meanLum) / std::max(neeSun.meanLum, 1e-4);
    const double shdRelErr = std::fabs(resShd.meanLum - neeShd.meanLum) / std::max(neeShd.meanLum, 1e-4);

    std::printf("Scenario 16b (SunReSTIR alb=%.1f mov=%u): sunlit %.4f vs %.4f (%.1f%%) | "
                "shadowTorch %.4f vs %.4f (%.1f%%, dt=%.4f)\n",
                fixedAlbedo, moving ? 1u : 0u, resSun.meanLum, neeSun.meanLum, sunRelErr * 100.0,
                resShd.meanLum, neeShd.meanLum, shdRelErr * 100.0, shdDiff.meanAbsLumDiff);

    return Require(resSun.meanLum > 0.10 && sunRelErr < 0.12,
                   "Scenario 16b sunlit floor matches NEE reference with sun folded into ReSTIR") &&
           Require(resShd.meanLum > 0.03 && shdRelErr < 0.18 && (moving || shdDiff.meanAbsLumDiff < 0.015),
                   "Scenario 16b torch in sun shadow stays bright and flicker-free under ReSTIR") &&
           Require(resSun.meanLum > resShd.meanLum * 1.35,
                   "Scenario 16b sun shadow contrast is preserved");
}

bool UploadOutdoorSunPomPanel(QrInstance instance, QrMaterial pomMat)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { 23.0f, 2.6f, 0.6f }, { 25.0f, 2.6f, 0.6f },
        { 25.0f, 2.6f, 2.1f }, { 23.0f, 2.6f, 2.1f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 4.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = 0x4000000000009A30ull;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
    geom.layerColors[2] = { 1.0f, 1.0f, 0.14f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = pomMat;
    geom.defaultRoughness = 0.75f;
    MakeIdentityTransform(geom.transform);

    const float sunDir[3] = { 0.0f, 0.55f, -0.835165f };
    const float sunCol[3] = { 4.2f, 3.8f, 3.3f };
    return CheckQr(qrUploadGeometry(instance, &geom), "upload outdoor POM panel") &&
           UploadDirectionalSun(instance, 9975ull, sunDir, sunCol, 1.0f);
}

bool CheckScenario16bSunContactAndBudget(SmokeHarness &h)
{
    const float eye[3] = { 24.0f, 0.2f, 1.4f };
    QrDrawFrameIlluminationParams illumNee = MakeW36FullStackIllum(h, 1u);
    illumNee.restirEnabled = QR_FALSE;
    QrDrawFrameIlluminationParams illumRestir = illumNee;
    illumRestir.restirEnabled = QR_TRUE;

    auto uploadCourtyard = [&](uint32_t) -> bool {
        return UploadOutdoorSunCourtyard(h.Instance(), h.WhiteMat(), true);
    };
    auto uploadSunPom = [&](uint32_t) -> bool {
        return UploadOutdoorSunPomPanel(h.Instance(), h.PomMat());
    };

    QrFrameStats statsNee = {};
    QrFrameStats statsRestir = {};
    if (!h.CollectRayStats(eye, &illumNee, false, uploadCourtyard, statsNee) ||
        !h.CollectRayStats(eye, &illumRestir, false, uploadCourtyard, statsRestir))
    {
        return false;
    }

    const uint32_t neeShadowDirect = statsNee.raysPerCategory[3];
    const uint32_t restirShadowDirect = statsRestir.raysPerCategory[3];
    std::printf("Scenario 16b (Sun Ray Budget 640x360): shadowDirect nee=%u -> restir=%u (%.1f%%) | total %u -> %u\n",
                neeShadowDirect, restirShadowDirect,
                100.0 * double(restirShadowDirect) / std::max(double(neeShadowDirect), 1.0),
                statsNee.raysTotal, statsRestir.raysTotal);

    QrDrawFrameIlluminationParams illumPomOff = illumRestir;
    illumPomOff.ssdoEnabled = 0u;
    illumPomOff.ssdoStrength = 0.0f;
    QrDrawFrameIlluminationParams illumPomOn = illumRestir;
    illumPomOn.ssdoEnabled = 1u;
    illumPomOn.ssdoStrength = 1.0f;
    illumPomOn.ssdoRadius = 0.45f;

    Rgba16fImage pomOff, pomOn;
    h.SetSuppressAutoEyeJitter(true);
    const bool pomOk =
        h.RunFramesAndCapture(10u, eye, &illumPomOff, kWidth, kHeight, false, uploadSunPom, pomOff) &&
        h.RunFramesAndCapture(10u, eye, &illumPomOn, kWidth, kHeight, false, uploadSunPom, pomOn);
    h.SetSuppressAutoEyeJitter(false);
    if (!pomOk)
    {
        return false;
    }

    const RoiStats sOff = AnalyzeRoi(pomOff, 240u, 110u, 400u, 235u);
    const RoiStats sOn = AnalyzeRoi(pomOn, 240u, 110u, 400u, 235u);
    std::printf("Scenario 16b (Sun-Only POM Contact ReSTIR): off=%.4f -> on=%.4f\n", sOff.meanLum, sOn.meanLum);

    return Require(neeShadowDirect > 0u && restirShadowDirect < uint32_t(double(neeShadowDirect) * 0.85),
                   "Scenario 16b folding sun into ReSTIR cuts direct shadow rays vs unconditional sun") &&
           Require(sOff.meanLum > 0.15 && sOn.meanLum < sOff.meanLum - 0.015,
                   "Scenario 16b sun-only Relief POM keeps contact shadow darkening under ReSTIR");
}

bool UploadDenseIndoor32Lights(QrInstance instance)
{
    const float col[3] = { 1.8f, 1.6f, 1.4f };
    for (uint32_t i = 0; i < 32u; i++)
    {
        const uint32_t colIdx = i % 8u;
        const uint32_t rowIdx = i / 8u;
        const float x = -2.6f + 0.74f * float(colIdx);
        const float y = 1.0f + 1.8f * float(rowIdx);
        const float pos[3] = { x, y, 2.7f };
        if (!UploadSpherical(instance, 9980ull + i, pos, col, 0.14f))
        {
            return false;
        }
    }
    return true;
}

bool UploadDenseIndoor96DtalLights(QrInstance instance, QrMaterial whiteMat)
{
    for (uint32_t i = 0u; i < 96u; i++)
    {
        const uint32_t colIdx = i % 12u;
        const uint32_t rowIdx = i / 12u;
        QrTexturedAreaLightUploadInfo lamp = {};
        lamp.uniqueID = 99900ull + i;
        lamp.color = { { 1.5f, 1.35f, 1.2f } };
        lamp.A = { { 0.36f, 0.0f, 0.0f } };
        lamp.B = { { 0.0f, 0.42f, 0.0f } };
        lamp.C = { { -2.8f + 0.50f * float(colIdx), 0.8f + 0.72f * float(rowIdx), 2.75f } };
        lamp.normal = { { 0.0f, 0.0f, -1.0f } };
        lamp.area = 0.36f * 0.42f;
        lamp.numVerts = 4;
        lamp.uvVerts[0] = { { 0.0f, 0.0f } };
        lamp.uvVerts[1] = { { 1.0f, 0.0f } };
        lamp.uvVerts[2] = { { 1.0f, 1.0f } };
        lamp.uvVerts[3] = { { 0.0f, 1.0f } };
        lamp.material = whiteMat;
        lamp.meanEmiss = 1.0f;
        if (!CheckQr(qrUploadTexturedAreaLight(instance, &lamp), "upload indoor 96 DTAL light"))
        {
            return false;
        }
    }
    return true;
}

template <typename UploadFn>
bool MeasureDirectPassAtSize(SmokeHarness &h, const float eye[3],
                             const QrDrawFrameIlluminationParams &illum,
                             uint32_t w, uint32_t hRes,
                             UploadFn &&uploadFn,
                             QrIdTech8GpuTimings &outTimings)
{
    Rgba16fImage dummyImg;
    return h.RunFramesAndCapture(8u, eye, &illum, w, hRes, false, uploadFn, dummyImg) &&
           CheckQr(qrGetIdTech8GpuTimings(h.Instance(), &outTimings), "get high-res ReSTIR timings");
}

bool CheckScenario16cHighResDirectTiming(SmokeHarness &h)
{
    static constexpr uint32_t kHighW = 1920u;
    static constexpr uint32_t kHighH = 1080u;
    const float eye[3] = { 24.0f, 0.2f, 1.4f };
    const float indoorEye[3] = { 0.0f, 0.2f, 1.3f };
    const QrDrawFrameIlluminationParams illumSync = MakeW36FullStackIllum(h, 0u);
    const QrDrawFrameIlluminationParams illumAsync = MakeW36FullStackIllum(h, 1u);
    QrDrawFrameIlluminationParams illumNeeSync = illumSync;
    illumNeeSync.restirEnabled = QR_FALSE;

    auto uploadCourtyard = [&](uint32_t) -> bool {
        return UploadOutdoorSunCourtyard(h.Instance(), h.WhiteMat(), true);
    };
    auto uploadDenseIndoor = [&](uint32_t) -> bool {
        return UploadDenseIndoor32Lights(h.Instance());
    };

    // Measure GPU pass timings WITHOUT QR_DEBUG_DRAW_STATS_BIT (avoids global atomic contention
    // in rayStatsAdd skewing GPU pass durations), then collect exact ray counts separately.
    QrIdTech8GpuTimings neeSyncTimings = {};
    QrIdTech8GpuTimings syncTimings = {};
    QrIdTech8GpuTimings asyncTimings = {};
    QrIdTech8GpuTimings indoorSyncTimings = {};
    const bool timed =
        MeasureDirectPassAtSize(h, eye, illumNeeSync, kHighW, kHighH, uploadCourtyard, neeSyncTimings) &&
        MeasureDirectPassAtSize(h, eye, illumSync, kHighW, kHighH, uploadCourtyard, syncTimings) &&
        MeasureDirectPassAtSize(h, eye, illumAsync, kHighW, kHighH, uploadCourtyard, asyncTimings) &&
        MeasureDirectPassAtSize(h, indoorEye, illumSync, kHighW, kHighH, uploadDenseIndoor, indoorSyncTimings);
    if (!timed)
    {
        return false;
    }

    QrFrameStats highNeeStats = {};
    QrFrameStats highStats = {};
    QrFrameStats indoorStats = {};
    Rgba16fImage restoreImg;
    const bool counted =
        h.CollectRayStatsAtSize(eye, &illumNeeSync, kHighW, kHighH, false, uploadCourtyard, highNeeStats) &&
        h.CollectRayStatsAtSize(eye, &illumAsync, kHighW, kHighH, false, uploadCourtyard, highStats) &&
        h.CollectRayStatsAtSize(indoorEye, &illumSync, kHighW, kHighH, false, uploadDenseIndoor, indoorStats) &&
        h.RunFramesAndCapture(2u, eye, &illumAsync, kWidth, kHeight, false, uploadCourtyard, restoreImg);
    if (!counted)
    {
        return false;
    }

    std::printf("Scenario 16c (HighRes %ux%u Sun+Local): "
                "NEE direct=%.2fms (shadowDirect=%u) | "
                "ReSTIR sync direct=%.2fms frame=%.2fms | "
                "ReSTIR async direct=%.2fms frame=%.2fms (shadowDirect=%u, %.1f%%)\n",
                kHighW, kHighH,
                neeSyncTimings.directRestirMs, highNeeStats.raysPerCategory[3],
                syncTimings.directRestirMs, syncTimings.frameTotalMs,
                asyncTimings.directRestirMs, asyncTimings.frameTotalMs,
                highStats.raysPerCategory[3],
                100.0 * double(highStats.raysPerCategory[3]) / std::max(double(highNeeStats.raysPerCategory[3]), 1.0));
    std::printf("Scenario 16c (HighRes %ux%u 32-Light Indoor): "
                "ReSTIR sync direct=%.2fms frame=%.2fms shadowDirect=%u\n",
                kHighW, kHighH,
                indoorSyncTimings.directRestirMs, indoorSyncTimings.frameTotalMs,
                indoorStats.raysPerCategory[3]);

    const bool timingsValid = syncTimings.valid == QR_TRUE && asyncTimings.valid == QR_TRUE &&
                              std::isfinite(syncTimings.directRestirMs) && syncTimings.directRestirMs > 0.0f;
    const bool raysReduced = highStats.raysPerCategory[3] > 0u &&
                             highStats.raysPerCategory[3] < uint32_t(double(highNeeStats.raysPerCategory[3]) * 0.85);
    return Require(timingsValid && raysReduced,
                   "Scenario 16c high-res 1920x1080 Direct ReSTIR reports valid timing and reduced direct shadow rays");
}

struct IndoorScalingSpec
{
    const char *tag;
    float       maxM8Ms;
    float       ratioScale;
    float       maxDeltaMs;
    const char *message;
};

template <typename UploadFn>
bool VerifyIndoorCandidateScalingCase(SmokeHarness &h,
                                      const float eye[3],
                                      const QrDrawFrameIlluminationParams &illumBase,
                                      UploadFn &&uploadFn,
                                      const IndoorScalingSpec &spec)
{
    QrDrawFrameIlluminationParams illum8 = illumBase;
    illum8.restirCandidates = 8u;
    QrDrawFrameIlluminationParams illum64 = illumBase;
    illum64.restirCandidates = 64u;

    QrIdTech8GpuTimings t8 = {};
    QrIdTech8GpuTimings t64 = {};
    if (!MeasureDirectPassAtSize(h, eye, illum8, 1920u, 1080u, uploadFn, t8) ||
        !MeasureDirectPassAtSize(h, eye, illum64, 1920u, 1080u, uploadFn, t64))
    {
        return false;
    }

    const float ratio = t64.directRestirMs / std::max(t8.directRestirMs, 0.1f);
    std::printf("Scenario 16c (HighRes 1920x1080 %s): "
                "M=8 direct=%.2fms -> M=64 direct=%.2fms (ratio=%.2fx)\n",
                spec.tag, t8.directRestirMs, t64.directRestirMs, ratio);

    const bool finiteValid = t8.valid == QR_TRUE && t64.valid == QR_TRUE &&
                             std::isfinite(t8.directRestirMs) && std::isfinite(t64.directRestirMs);
    const float limit64 = std::max(t8.directRestirMs * spec.ratioScale, t8.directRestirMs + spec.maxDeltaMs);
    return Require(finiteValid && t8.directRestirMs < spec.maxM8Ms && t64.directRestirMs <= limit64,
                   spec.message);
}

bool CheckScenario16cIndoorCandidateScaling(SmokeHarness &h)
{
    const float indoorEye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illumBase = MakeW36FullStackIllum(h, 0u);
    illumBase.restirCandidates = 8u;

    auto uploadDenseIndoor = [&](uint32_t) -> bool {
        return UploadDenseIndoor32Lights(h.Instance());
    };
    auto uploadDenseDtal96 = [&](uint32_t) -> bool {
        return UploadDenseIndoor96DtalLights(h.Instance(), h.WhiteMat());
    };

    const IndoorScalingSpec spec32 = {
        "32-Light Indoor Scaling",
        4.8f,
        1.35f,
        1.0f,
        "Scenario 16c 1920x1080 M=8->M=64 Direct ReSTIR scales sub-linearly without O(M) regression",
    };
    const IndoorScalingSpec spec96 = {
        "96-DTAL Indoor Scaling",
        5.0f,
        1.40f,
        1.25f,
        "Scenario 16c 1920x1080 96-DTAL M=8->M=64 Direct ReSTIR scales sub-linearly via O(1)+O(log2 M)",
    };

    Rgba16fImage restoreImg;
    return VerifyIndoorCandidateScalingCase(h, indoorEye, illumBase, uploadDenseIndoor, spec32) &&
           VerifyIndoorCandidateScalingCase(h, indoorEye, illumBase, uploadDenseDtal96, spec96) &&
           h.RunFramesAndCapture(2u, indoorEye, &illumBase, kWidth, kHeight, false, uploadDenseIndoor, restoreImg);
}

bool CheckScenario16dSparseRoomCase(SmokeHarness &h, const QrDrawFrameIlluminationParams &illumBase)
{
    const float indoorEye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadSparseLights = [&](uint32_t) -> bool {
        const float pos0[3] = { -1.2f, 3.2f, 2.5f };
        const float pos1[3] = {  1.2f, 4.8f, 2.5f };
        const float col0[3] = { 3.2f, 2.8f, 2.4f };
        const float col1[3] = { 2.4f, 2.8f, 3.4f };
        return UploadSpherical(h.Instance(), 9980ull, pos0, col0, 0.22f) &&
               UploadSpherical(h.Instance(), 9981ull, pos1, col1, 0.22f);
    };

    QrDrawFrameIlluminationParams illumNee = illumBase;
    illumNee.restirEnabled = QR_FALSE;
    illumNee.restirAdaptive = 0u;
    illumNee.neeLightSamples = 2u;

    QrDrawFrameIlluminationParams illumForced = illumBase;
    illumForced.restirEnabled = QR_TRUE;
    illumForced.restirAdaptive = 0u;
    illumForced.neeLightSamples = 2u;

    QrDrawFrameIlluminationParams illumAdapt = illumBase;
    illumAdapt.restirEnabled = QR_TRUE;
    illumAdapt.restirAdaptive = 1u;
    illumAdapt.neeLightSamples = 2u;

    QrFrameStats stNee{}, stForced{}, stAdapt{};
    Rgba16fImage imgNee, imgAdapt;
    h.SetSuppressAutoEyeJitter(true);
    const bool ok =
        h.CollectRayStats(indoorEye, &illumNee, false, uploadSparseLights, stNee) &&
        h.CollectRayStats(indoorEye, &illumForced, false, uploadSparseLights, stForced) &&
        h.CollectRayStats(indoorEye, &illumAdapt, false, uploadSparseLights, stAdapt) &&
        h.RunFramesAndCapture(10u, indoorEye, &illumNee, kWidth, kHeight, false, uploadSparseLights, imgNee) &&
        h.RunFramesAndCapture(10u, indoorEye, &illumAdapt, kWidth, kHeight, false, uploadSparseLights, imgAdapt);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats sNee = AnalyzeRoi(imgNee, 140u, 220u, 500u, 330u);
    const RoiStats sAdapt = AnalyzeRoi(imgAdapt, 140u, 220u, 500u, 330u);
    const double relErr = std::fabs(sAdapt.meanLum - sNee.meanLum) / std::max(sNee.meanLum, 1e-4);
    const uint32_t dNee = stNee.raysPerCategory[3];
    const uint32_t dForced = stForced.raysPerCategory[3];
    const uint32_t dAdapt = stAdapt.raysPerCategory[3];
    std::printf("Scenario 16d (Sparse 2-Light): shadowDirect nee=%u forcedRestir=%u adapt=%u | "
                "lum nee=%.4f adapt=%.4f relErr=%.1f%%\n",
                dNee, dForced, dAdapt, sNee.meanLum, sAdapt.meanLum, relErr * 100.0);

    return Require(dNee > 0u && dForced > 0u && dAdapt > uint32_t(double(dForced) * 1.40),
                   "Scenario 16d Adaptive ReSTIR switches sparse <=4-light cells to multi-sample NEE") &&
           Require(sAdapt.nonFiniteCount == 0u && sNee.meanLum > 0.05 && relErr < 0.04,
                   "Scenario 16d Adaptive ReSTIR sparse-room luminance matches NEE cleanly");
}

bool CheckScenario16dDenseRoomCase(SmokeHarness &h, const QrDrawFrameIlluminationParams &illumBase)
{
    const float indoorEye[3] = { 0.0f, 0.2f, 1.3f };
    auto uploadDenseLights12 = [&](uint32_t) -> bool {
        const float col[3] = { 1.4f, 1.3f, 1.2f };
        for (uint32_t i = 0u; i < 12u; i++)
        {
            const uint32_t colIdx = i & 3u;
            const uint32_t rowIdx = i >> 2u;
            const float x = -2.1f + 1.4f * float(colIdx);
            const float y = 2.4f + 1.4f * float(rowIdx);
            const float pos[3] = { x, y, 2.5f };
            if (!UploadSpherical(h.Instance(), 9985ull + i, pos, col, 0.18f))
            {
                return false;
            }
        }
        return true;
    };

    QrDrawFrameIlluminationParams illumNee = illumBase;
    illumNee.restirEnabled = QR_FALSE;
    illumNee.restirAdaptive = 0u;
    illumNee.neeLightSamples = 2u;

    QrDrawFrameIlluminationParams illumForced = illumBase;
    illumForced.restirEnabled = QR_TRUE;
    illumForced.restirAdaptive = 0u;
    illumForced.neeLightSamples = 2u;

    QrDrawFrameIlluminationParams illumAdapt = illumBase;
    illumAdapt.restirEnabled = QR_TRUE;
    illumAdapt.restirAdaptive = 1u;
    illumAdapt.neeLightSamples = 2u;

    QrFrameStats stNee{}, stForced{}, stAdapt{};
    Rgba16fImage imgNee, imgAdapt;
    h.SetSuppressAutoEyeJitter(true);
    const bool ok =
        h.CollectRayStats(indoorEye, &illumNee, false, uploadDenseLights12, stNee) &&
        h.CollectRayStats(indoorEye, &illumForced, false, uploadDenseLights12, stForced) &&
        h.CollectRayStats(indoorEye, &illumAdapt, false, uploadDenseLights12, stAdapt) &&
        h.RunFramesAndCapture(10u, indoorEye, &illumNee, kWidth, kHeight, false, uploadDenseLights12, imgNee) &&
        h.RunFramesAndCapture(12u, indoorEye, &illumAdapt, kWidth, kHeight, false, uploadDenseLights12, imgAdapt);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats sNee = AnalyzeRoi(imgNee, 140u, 220u, 500u, 330u);
    const RoiStats sAdapt = AnalyzeRoi(imgAdapt, 140u, 220u, 500u, 330u);
    const double relErr = std::fabs(sAdapt.meanLum - sNee.meanLum) / std::max(sNee.meanLum, 1e-4);
    const uint32_t dNee = stNee.raysPerCategory[3];
    const uint32_t dForced = stForced.raysPerCategory[3];
    const uint32_t dAdapt = stAdapt.raysPerCategory[3];
    std::printf("Scenario 16d (Dense 12-Light): shadowDirect nee=%u forcedRestir=%u adapt=%u (%.1f%%) | "
                "lum nee=%.4f adapt=%.4f relErr=%.1f%%\n",
                dNee, dForced, dAdapt, 100.0 * double(dAdapt) / std::max(double(dNee), 1.0),
                sNee.meanLum, sAdapt.meanLum, relErr * 100.0);

    return Require(dNee > 0u && dForced > 0u && dAdapt < uint32_t(double(dNee) * 0.92),
                   "Scenario 16d Adaptive ReSTIR cuts direct shadow rays vs 2-sample NEE in dense >4-light rooms") &&
           Require(std::fabs(double(dAdapt) - double(dForced)) <= double(dForced) * 0.03,
                   "Scenario 16d Adaptive ReSTIR matches forced Direct ReSTIR ray path in dense >4-light cells") &&
           Require(sAdapt.nonFiniteCount == 0u && sNee.meanLum > 0.05 && relErr < 0.06,
                   "Scenario 16d Adaptive ReSTIR dense-room luminance stays unbiased vs NEE");
}

bool CheckScenario16dAdaptiveRestirSparseVsDense(SmokeHarness &h)
{
    const QrDrawFrameIlluminationParams illumBase = MakeW36FullStackIllum(h, 1u);
    return CheckScenario16dSparseRoomCase(h, illumBase) &&
           CheckScenario16dDenseRoomCase(h, illumBase);
}

bool RunScenario16DirectRestirVisSpatialSun(SmokeHarness &h)
{
    return CheckScenario16aCase(h, 0.0f, false) &&
           CheckScenario16aCase(h, 0.5f, false) &&
           CheckScenario16aCase(h, 0.5f, true) &&
           CheckScenario16aFreshDisocclusion(h) &&
           CheckScenario16bSunCase(h, 0.0f, false) &&
           CheckScenario16bSunCase(h, 0.5f, false) &&
           CheckScenario16bSunCase(h, 0.5f, true) &&
           CheckScenario16bSunContactAndBudget(h) &&
           CheckScenario16cHighResDirectTiming(h) &&
           CheckScenario16cIndoorCandidateScaling(h) &&
           CheckScenario16dAdaptiveRestirSparseVsDense(h) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 16 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario17DenseLights(QrInstance instance, float shiftFirstX)
{
    for (uint32_t i = 0; i < 180u; i++)
    {
        const uint32_t colIdx = i % 6u;
        const uint32_t rowIdx = (i / 6u) % 6u;
        const uint32_t layerIdx = i / 36u;
        const float px = -2.2f + float(colIdx) * 0.85f + (i == 0u ? shiftFirstX : 0.0f);
        const float py = 2.6f + float(rowIdx) * 0.65f;
        const float pz = 0.6f + float(layerIdx) * 0.45f;
        const float pos[3] = { px, py, pz };
        const float col[3] = { 0.35f, 0.30f, 0.25f };
        if (!UploadSpherical(instance, 16000ull + i, pos, col, 0.14f))
        {
            return false;
        }
    }
    return true;
}

bool CheckScenario17StaticLightGridNoRebuild(SmokeHarness &h, const float eye[3])
{
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 0u);
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_FALSE;

    auto uploadStatic = [&](uint32_t) -> bool { return UploadScenario17DenseLights(h.Instance(), 0.0f); };
    auto uploadMoved = [&](uint32_t) -> bool { return UploadScenario17DenseLights(h.Instance(), 1.0f); };

    Rgba16fImage imgWarm, imgStaticTex, imgStaticGrey, imgMoveGrey, imgMoved;
    h.SetSuppressAutoEyeJitter(true);
    if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadStatic, imgWarm))
    {
        h.SetSuppressAutoEyeJitter(false);
        return false;
    }

    qray::LightMemoryDiagnostics dStart = {};
    qray::LightMemoryDiagnostics dEnd = {};
    qray::LightMemoryDiagnostics dMoved = {};
    const bool gotStart = qray::GetLightMemoryDiagnostics(h.Instance(), dStart);

    // Identical static frames (advancing frameId) must skip CmBuildLightGrid while keeping
    // per-frame tail-pool decorrelation active in Q2LightGrid.hlsli.
    QrDrawFrameIlluminationParams illumGrey = illum;
    illumGrey.fixedAlbedo = 0.5f;
    const bool ranStatic =
        h.RunFramesAndCapture(4u, eye, &illum, kWidth, kHeight, false, uploadStatic, imgStaticTex) &&
        h.RunFramesAndCapture(2u, eye, &illumGrey, kWidth, kHeight, false, uploadStatic, imgStaticGrey);
    const bool gotEnd = qray::GetLightMemoryDiagnostics(h.Instance(), dEnd);

    h.SetEyeStepY(0.15f);
    const bool ranMotion =
        h.RunFramesAndCapture(3u, eye, &illumGrey, kWidth, kHeight, false, uploadStatic, imgMoveGrey);
    h.SetEyeStepY(0.0f);

    const bool ranMoved =
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadMoved, imgMoved);
    const bool gotMoved = qray::GetLightMemoryDiagnostics(h.Instance(), dMoved);
    h.SetSuppressAutoEyeJitter(false);

    if (!ranStatic || !ranMotion || !ranMoved || !gotStart || !gotEnd || !gotMoved)
    {
        return false;
    }

    const RoiStats sTex = AnalyzeRoi(imgStaticTex, 120u, 180u, 520u, 320u);
    const RoiStats sGrey = AnalyzeRoi(imgStaticGrey, 120u, 180u, 520u, 320u);
    const RoiStats sMove = AnalyzeRoi(imgMoveGrey, 120u, 180u, 520u, 320u);
    std::printf("Scenario 17 (Static LightGrid): dispatches static=%llu->%llu moved=%llu "
                "texLum=%.4f greyStatic=%.4f greyMove=%.4f\n",
                static_cast<unsigned long long>(dStart.gridBuildDispatchCount),
                static_cast<unsigned long long>(dEnd.gridBuildDispatchCount),
                static_cast<unsigned long long>(dMoved.gridBuildDispatchCount),
                sTex.meanLum, sGrey.meanLum, sMove.meanLum);

    return Require(dEnd.gridBuildDispatchCount == dStart.gridBuildDispatchCount,
                   "Scenario 17 static light-grid frames execute zero additional CmBuildLightGrid dispatches") &&
           Require(dMoved.gridBuildDispatchCount > dEnd.gridBuildDispatchCount,
                   "Scenario 17 moving a light triggers a fresh CmBuildLightGrid dispatch") &&
           Require(sTex.meanLum > 0.05 && sGrey.meanLum > 0.05 && sMove.meanLum > 0.05,
                   "Scenario 17 dense tail-pool grid illuminates textured and grey-lighting static/motion views");
}

bool RunScenario17LightMemStaticGridAndFallback(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };

    qray::LightMemoryDiagnostics diagBefore = {};
    if (!Require(qray::GetLightMemoryDiagnostics(h.Instance(), diagBefore),
                 "Scenario 17 read light memory diagnostics"))
    {
        return false;
    }

    constexpr uint64_t kExpectedProbeBytes = 56576ull * 64ull;
    std::printf("Scenario 17 (VRAM Audit): probes=%.2f MiB gridIds=%.2f MiB\n",
                double(diagBefore.lightVolumeProbesDeviceBytes) / (1024.0 * 1024.0),
                double(diagBefore.lightGridIdsDeviceBytes) / (1024.0 * 1024.0));

    const bool vramOk =
        Require(diagBefore.lightVolumeProbesDeviceBytes == kExpectedProbeBytes,
                "Scenario 17 lightVolumeProbes sized to 56,576 active probes (3.45 MiB)");

    return vramOk &&
           CheckScenario17StaticLightGridNoRebuild(h, eye) &&
           Require(h.ValidationErrors() == 0u, "Scenario 17 zero Vulkan/NVRHI validation errors");
}

bool UploadEmissiveDynamicQuad(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                               const float pts[4][3], const float normal[3],
                               const float color[3], float emission)
{
    QrVertex verts[4] = {};
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(pts[i], 3, verts[i].position);
        std::copy_n(normal, 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { color[0], color[1], color[2], 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.85f;
    geom.defaultMetallicity = 0.0f;
    geom.defaultEmission = emission;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload scenario 18 emissive dynamic quad");
}

QrDtalMemberUpload MakeScenario18DtalMember(const float p0[3], const float p1[3], const float p3[3],
                                           const float normal[3], float prob, float marginalProb,
                                           uint32_t aliasIndex)
{
    QrDtalMemberUpload m = {};
    const float ax = p1[0] - p0[0];
    const float ay = p1[1] - p0[1];
    const float az = p1[2] - p0[2];
    const float bx = p3[0] - p0[0];
    const float by = p3[1] - p0[1];
    const float bz = p3[2] - p0[2];
    const float cx = ay * bz - az * by;
    const float cy = az * bx - ax * bz;
    const float cz = ax * by - ay * bx;
    m.A = { { ax, ay, az } };
    m.B = { { bx, by, bz } };
    m.C = { { p0[0], p0[1], p0[2] } };
    m.area = std::sqrt(cx * cx + cy * cy + cz * cz);
    m.numVerts = 4.0f;
    m.prob = prob;
    m.marginalProb = marginalProb;
    m.normal = { { normal[0], normal[1], normal[2] } };
    m.uv[0] = { { 0.0f, 0.0f } };
    m.uv[1] = { { 1.0f, 0.0f } };
    m.uv[2] = { { 1.0f, 1.0f } };
    m.uv[3] = { { 0.0f, 1.0f } };
    m.aliasIndex = aliasIndex;
    return m;
}

bool UploadScenario18BeveledDtalGroup(QrInstance instance)
{
    const float m0p0[3] = { 1.0f, 4.9f, 1.2f };
    const float m0p1[3] = { 1.5f, 4.9f, 1.2f };
    const float m0p3[3] = { 1.0f, 4.9f, 1.7f };
    const float m0n[3] = { 0.0f, -1.0f, 0.0f };

    const float m1p0[3] = { 1.5f, 4.9f, 1.2f };
    const float m1p1[3] = { 1.5f, 4.4f, 1.2f };
    const float m1p3[3] = { 1.5f, 4.9f, 1.7f };
    const float m1n[3] = { -1.0f, 0.0f, 0.0f };

    const std::array<QrDtalMemberUpload, 2> members = {
        MakeScenario18DtalMember(m0p0, m0p1, m0p3, m0n, 0.5f, 0.5f, 0u),
        MakeScenario18DtalMember(m1p0, m1p1, m1p3, m1n, 0.5f, 1.0f, 1u),
    };

    QrDtalGroupUploadInfo g = {};
    g.uniqueID = 18001ull;
    g.color = { { 10.0f, 8.0f, 6.0f } };
    g.center = { { 1.25f, 4.65f, 1.45f } };
    g.normal = { { 0.0f, -1.0f, 0.0f } };
    g.boundsMin = { { 1.0f, 4.4f, 1.2f } };
    g.boundsMax = { { 1.5f, 4.9f, 1.7f } };
    g.material = QR_NO_MATERIAL;
    g.area = members[0].area + members[1].area;
    g.meanEmiss = 1.0f;
    g.reach = 8.0f;
    const float lum = 0.2126f * 10.0f + 0.7152f * 8.0f + 0.0722f * 6.0f;
    g.estimatedPower = g.area * lum;
    g.boundsRadius = 0.5f * std::sqrt(0.5f * 0.5f * 3.0f);
    g.memberBase = 0u;
    g.memberCount = 2u;

    QrDtalGroupUploadBatch batch = {};
    batch.groupCount = 1u;
    batch.pGroups = &g;
    batch.memberCount = uint32_t(members.size());
    batch.pMembers = members.data();
    return CheckQr(qrUploadDtalGroups(instance, &batch), "upload scenario 18 beveled DTAL group");
}

bool UploadScenario18Scene(QrInstance instance, QrMaterial whiteMat)
{
    const float sphCol[3] = { 0.14f, 0.13f, 0.12f };
    for (uint32_t i = 0; i < 180u; i++)
    {
        const uint32_t ix = i % 9u;
        const uint32_t iy = (i / 9u) % 5u;
        const uint32_t iz = i / 45u;
        const float pos[3] = {
            -0.36f + 0.09f * float(ix),
            3.2f + 0.15f * float(iy),
            1.2f + 0.18f * float(iz),
        };
        if (!UploadSpherical(instance, 18100ull + i, pos, sphCol, 0.12f))
        {
            return false;
        }
    }

    const float emissQuad[4][3] = {
        { -2.95f, 3.4f, 0.9f },
        { -2.95f, 4.3f, 0.9f },
        { -2.95f, 4.3f, 1.8f },
        { -2.95f, 3.4f, 1.8f },
    };
    const float emissNorm[3] = { 1.0f, 0.0f, 0.0f };
    const float emissCol[3] = { 1.0f, 0.12f, 0.06f };
    return UploadScenario18BeveledDtalGroup(instance) &&
           UploadEmissiveDynamicQuad(instance, whiteMat, 0x4000000000018001ull,
                                     emissQuad, emissNorm, emissCol, 14.0f);
}

bool UploadRoughDielectricPanel(QrInstance instance, QrMaterial mat, uint64_t uniqueID,
                                const float pts[4][3], const float normal[3], float roughness)
{
    QrVertex verts[4] = {};
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(pts[i], 3, verts[i].position);
        std::copy_n(normal, 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.65f, 0.65f, 0.65f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.defaultRoughness = roughness;
    geom.defaultMetallicity = 0.0f;
    geom.defaultEmission = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload scenario 18 semi-rough dielectric panel");
}

bool UploadScenario18bPureEmissiveGeometry(QrInstance instance, QrMaterial whiteMat)
{
    const float backPts[4][3] = {
        { -2.96f, 3.4f, 0.9f },
        { -2.96f, 4.3f, 0.9f },
        { -2.96f, 4.3f, 1.8f },
        { -2.96f, 3.4f, 1.8f },
    };
    const float slit0[4][3] = {
        { -2.95f, 3.68f, 1.0f },
        { -2.95f, 3.76f, 1.0f },
        { -2.95f, 3.76f, 1.7f },
        { -2.95f, 3.68f, 1.7f },
    };
    const float slit1[4][3] = {
        { -2.95f, 3.84f, 1.0f },
        { -2.95f, 3.92f, 1.0f },
        { -2.95f, 3.92f, 1.7f },
        { -2.95f, 3.84f, 1.7f },
    };
    const float emissNorm[3] = { 1.0f, 0.0f, 0.0f };
    const float backCol[3] = { 0.08f, 0.08f, 0.08f };
    const float emissCol[3] = { 1.0f, 0.10f, 0.05f };
    const float panelPts[4][3] = {
        { -2.4f, 6.8f, 0.4f },
        { 0.2f, 6.8f, 0.4f },
        { 0.2f, 6.8f, 2.9f },
        { -2.4f, 6.8f, 2.9f },
    };
    const float panelNorm[3] = { 0.0f, -1.0f, 0.0f };
    return UploadEmissiveDynamicQuad(instance, whiteMat, 0x4000000000018004ull,
                                     backPts, emissNorm, backCol, 0.0f) &&
           UploadEmissiveDynamicQuad(instance, whiteMat, 0x4000000000018002ull,
                                     slit0, emissNorm, emissCol, 34.0f) &&
           UploadEmissiveDynamicQuad(instance, whiteMat, 0x4000000000018005ull,
                                     slit1, emissNorm, emissCol, 34.0f) &&
           UploadRoughDielectricPanel(instance, whiteMat, 0x4000000000018003ull,
                                      panelPts, panelNorm, 0.40f);
}

bool VerifyScenario18bPureEmissiveMetrics(const RoiStats &gStats,
                                           const TemporalDiffStats &gDiff01,
                                           const TemporalDiffStats &gDiff12,
                                           const RoiStats &iStats,
                                           const TemporalDiffStats &iDiff)
{
    std::printf(
        "Scenario 18b (PureNonNEE+RoughSpec): greyLum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f) | "
        "indLum=%.4f d=(%.4f/%.4f)\n",
        gStats.meanLum, gStats.maxImpulseRatio,
        gDiff01.meanAbsLumDiff, gDiff01.maxAbsLumDiff,
        gDiff12.meanAbsLumDiff, gDiff12.maxAbsLumDiff,
        iStats.meanLum, iDiff.meanAbsLumDiff, iDiff.maxAbsLumDiff);

    return Require(gStats.nonFiniteCount == 0u && gStats.meanLum > 0.008 && gStats.maxImpulseRatio < 1.85,
                   "Scenario 18b pure non-NEE grey composite retains bounce without fireflies") &&
           Require(gDiff01.meanAbsLumDiff < 0.012 && gDiff12.meanAbsLumDiff < 0.012 &&
                       gDiff01.maxAbsLumDiff < 0.08 && gDiff12.maxAbsLumDiff < 0.08,
                   "Scenario 18b grey composite stationary semi-rough spec + GI free of blotches") &&
           Require(iStats.nonFiniteCount == 0u && iStats.meanLum > 0.006 &&
                       iDiff.meanAbsLumDiff < 0.010 && iDiff.maxAbsLumDiff < 0.06,
                   "Scenario 18b indirect non-NEE emissive bounce free of hollow-ring pops");
}

bool CheckScenario18PureEmissiveBounceAndRoughSpec(SmokeHarness &h, const float eye[3])
{
    QrDrawFrameIlluminationParams illumGrey = MakeW36FullStackIllum(h, 1u);
    illumGrey.fixedAlbedo = 1.0f;

    auto uploadEmissiveOnly = [&](uint32_t) -> bool {
        return UploadScenario18bPureEmissiveGeometry(h.Instance(), h.WhiteMat());
    };

    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(true);
    Rgba16fImage g0, g1, g2, i0, i1;
    const bool greyOk =
        h.RunFramesAndCapture(18u, eye, &illumGrey, kWidth, kHeight, false, uploadEmissiveOnly, g0) &&
        h.RunFramesAndCapture(1u, eye, &illumGrey, kWidth, kHeight, false, uploadEmissiveOnly, g1) &&
        h.RunFramesAndCapture(1u, eye, &illumGrey, kWidth, kHeight, false, uploadEmissiveOnly, g2);

    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
    const bool indOk =
        greyOk &&
        h.RunFramesAndCapture(8u, eye, &illumGrey, kWidth, kHeight, false, uploadEmissiveOnly, i0) &&
        h.RunFramesAndCapture(1u, eye, &illumGrey, kWidth, kHeight, false, uploadEmissiveOnly, i1);
    h.SetDebugDrawFlags(0u);
    h.SetForceAntiFirefly(false);
    h.SetSuppressAutoEyeJitter(false);
    if (!indOk)
    {
        return false;
    }

    const RoiStats gStats = AnalyzeRoi(g2, 160u, 150u, 325u, 310u);
    const TemporalDiffStats gDiff01 = AnalyzeTemporalDiffRoi(g0, g1, 160u, 150u, 325u, 310u);
    const TemporalDiffStats gDiff12 = AnalyzeTemporalDiffRoi(g1, g2, 160u, 150u, 325u, 310u);
    const RoiStats iStats = AnalyzeRoi(i1, 160u, 150u, 325u, 310u);
    const TemporalDiffStats iDiff = AnalyzeTemporalDiffRoi(i0, i1, 160u, 150u, 325u, 310u);
    return VerifyScenario18bPureEmissiveMetrics(gStats, gDiff01, gDiff12, iStats, iDiff);
}

bool CheckScenario18DarkRoomStyledLightStability(SmokeHarness &h, const float eye[3])
{
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = 1.0f;

    auto uploadDarkStyledScene = [&](uint32_t frameIdx) -> bool {
        const float slitPts[4][3] = {
            { -2.95f, 3.70f, 1.0f }, { -2.95f, 3.82f, 1.0f },
            { -2.95f, 3.82f, 1.7f }, { -2.95f, 3.70f, 1.7f },
        };
        const float slitNorm[3] = { 1.0f, 0.0f, 0.0f };
        const float slitCol[3] = { 1.0f, 0.10f, 0.05f };
        const float styledPos[3] = { 2.6f, 3.8f, 2.2f };
        const float s = (frameIdx % 6u < 3u) ? 0.16f : 0.03f;
        const float styledCol[3] = { s, s * 0.9f, s * 0.4f };
        return UploadEmissiveDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000018010ull,
                                         slitPts, slitNorm, slitCol, 2.5f) &&
               UploadSpherical(h.Instance(), 18250ull, styledPos, styledCol, 0.15f);
    };

    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(true);
    h.SetAdaptedLuminance(0.02f);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
    Rgba16fImage d0, d1, d2;
    const bool ok =
        h.RunFramesAndCapture(20u, eye, &illum, kWidth, kHeight, false, uploadDarkStyledScene, d0) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadDarkStyledScene, d1) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadDarkStyledScene, d2);
    h.SetDebugDrawFlags(0u);
    h.SetAdaptedLuminance(0.25f);
    h.SetForceAntiFirefly(false);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats s2 = AnalyzeRoi(d2, 160u, 150u, 325u, 310u);
    const TemporalDiffStats diff01 = AnalyzeTemporalDiffRoi(d0, d1, 160u, 150u, 325u, 310u);
    const TemporalDiffStats diff12 = AnalyzeTemporalDiffRoi(d1, d2, 160u, 150u, 325u, 310u);
    std::printf(
        "Scenario 18c (DarkRoom+StyledLight): indLum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f)\n",
        s2.meanLum, s2.maxImpulseRatio,
        diff01.meanAbsLumDiff, diff01.maxAbsLumDiff,
        diff12.meanAbsLumDiff, diff12.maxAbsLumDiff);

    return Require(s2.nonFiniteCount == 0u && s2.meanLum > 0.004 && s2.maxImpulseRatio < 1.85,
                   "Scenario 18c dark-room indirect bounce with styled light avoids impulse domes") &&
           Require(diff01.meanAbsLumDiff < 0.018 && diff12.meanAbsLumDiff < 0.018 &&
                       diff01.maxAbsLumDiff < 0.10 && diff12.maxAbsLumDiff < 0.10,
                   "Scenario 18c dark-room non-NEE indirect bounce stays temporally smooth");
}

bool VerifyScenario18CompositeMetrics(const QrLightGridStats &gridStats,
                                     const RoiStats &compStats,
                                     const TemporalDiffStats &diffAB,
                                     const TemporalDiffStats &diffBC)
{
    return Require(gridStats.cellsWithTail > 0u && gridStats.tailEntries >= 32u,
                   "Scenario 18 single grid cell tail pool populated") &&
           Require(compStats.nonFiniteCount == 0u && compStats.meanLum > 0.02 &&
                       compStats.maxImpulseRatio < 2.20,
                   "Scenario 18 composite floor finite and free of impulse spikes") &&
           Require(diffAB.meanAbsLumDiff < 0.025 && diffBC.meanAbsLumDiff < 0.025 &&
                       diffAB.maxAbsLumDiff < 0.22 && diffBC.maxAbsLumDiff < 0.22,
                   "Scenario 18 composite floor temporally stable across frames");
}

bool VerifyScenario18IndirectMetrics(const RoiStats &indStats, const TemporalDiffStats &indDiff)
{
    return Require(indStats.nonFiniteCount == 0u && indStats.meanLum > 0.005 &&
                       indStats.maxImpulseRatio < 1.80 &&
                       indDiff.meanAbsLumDiff < 0.018 && indDiff.maxAbsLumDiff < 0.16,
                   "Scenario 18 indirect emissive bounce smooth without bubble pops");
}

bool UploadScenario18AutoReachDtalGroup(QrInstance instance, float wallY, float dist, float span)
{
    const float halfSpan = 0.5f * span;
    const float lightY = wallY - dist;
    const float cx = -0.8f;
    const float cz = 1.5f;
    const float p0[3] = { cx + halfSpan, lightY, cz - halfSpan };
    const float p1[3] = { cx - halfSpan, lightY, cz - halfSpan };
    const float p3[3] = { cx + halfSpan, lightY, cz + halfSpan };
    const float normal[3] = { 0.0f, 1.0f, 0.0f };
    const QrDtalMemberUpload member = MakeScenario18DtalMember(p0, p1, p3, normal, 1.0f, 1.0f, 0u);

    QrDtalGroupUploadInfo g = {};
    g.uniqueID = 18099ull;
    g.color = { { 12.0f, 11.0f, 9.5f } };
    g.center = { { cx, lightY, cz } };
    g.normal = { { 0.0f, 1.0f, 0.0f } };
    g.boundsMin = { { cx - halfSpan, lightY - 0.01f, cz - halfSpan } };
    g.boundsMax = { { cx + halfSpan, lightY + 0.01f, cz + halfSpan } };
    g.material = QR_NO_MATERIAL;
    g.area = member.area;
    g.meanEmiss = 1.0f;
    g.reach = 0.0f; // Exercise auto-reach estimation & LightManager DTAL sync.
    const float lum = 0.2126f * 12.0f + 0.7152f * 11.0f + 0.0722f * 9.5f;
    g.estimatedPower = g.area * lum;
    g.boundsRadius = halfSpan * std::sqrt(2.0f);
    g.memberBase = 0u;
    g.memberCount = 1u;

    QrDtalGroupUploadBatch batch = {};
    batch.groupCount = 1u;
    batch.pGroups = &g;
    batch.memberCount = 1u;
    batch.pMembers = &member;
    return CheckQr(qrUploadDtalGroups(instance, &batch), "upload scenario 18f auto-reach DTAL group");
}

struct Scenario18fCaseSpec
{
    float    dist;
    float    roughness;
    float    fixedAlbedo;
    uint32_t debugFlags;
};

struct Scenario18fCaptures
{
    Rgba16fImage tex;
    Rgba16fImage grey;
    Rgba16fImage specR44;
    Rgba16fImage specR46;
    Rgba16fImage specNear;
    Rgba16fImage specFar;
};

bool CaptureScenario18fCase(SmokeHarness &h, const Scenario18fCaseSpec &spec, Rgba16fImage &outImg)
{
    static constexpr float kWallY = 6.8f;
    static constexpr float kSpan = 0.7f; // boundsRadius=0.495m, groupSpan=0.99m, 3*span=2.97m.
    static constexpr float kEye[3] = { -0.8f, 3.0f, 1.5f };
    static constexpr float kPanelPts[4][3] = {
        { -2.4f, kWallY, 0.3f },
        {  0.8f, kWallY, 0.3f },
        {  0.8f, kWallY, 2.9f },
        { -2.4f, kWallY, 2.9f },
    };
    static constexpr float kPanelNorm[3] = { 0.0f, -1.0f, 0.0f };

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = spec.fixedAlbedo;
    h.SetDebugDrawFlags(spec.debugFlags);
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario18AutoReachDtalGroup(h.Instance(), kWallY, spec.dist, kSpan) &&
               UploadRoughDielectricPanel(h.Instance(), h.WhiteMat(), 0x4000000000018099ull,
                                          kPanelPts, kPanelNorm, spec.roughness);
    };
    const bool ok = h.RunFramesAndCapture(10u, kEye, &illum, kWidth, kHeight, false, upload, outImg);
    h.SetDebugDrawFlags(0u);
    return ok;
}

bool VerifyScenario18fSpecularStats(const std::array<RoiStats, 4> &specStats,
                                    double rRatio,
                                    double dRatio)
{
    bool allSpecOk = true;
    for (const RoiStats &s : specStats)
    {
        if (s.nonFiniteCount != 0u || s.meanLum <= 1e-3)
        {
            allSpecOk = false;
        }
    }
    return Require(allSpecOk,
                   "Scenario 18f LTC and rep-point LOD paths produce finite non-black specular") &&
           Require(rRatio >= 0.85 && rRatio <= 1.20,
                   "Scenario 18f LTC->rep-point roughness seam stays continuous") &&
           Require(dRatio >= 0.80 && dRatio <= 1.30,
                   "Scenario 18f LTC->rep-point distance seam stays continuous");
}

bool VerifyScenario18fCaptures(const Scenario18fCaptures &imgs)
{
    const RoiStats sTex = AnalyzeRoi(imgs.tex, 280u, 150u, 360u, 210u);
    const RoiStats sGrey = AnalyzeRoi(imgs.grey, 280u, 150u, 360u, 210u);
    const RoiStats sR44 = AnalyzeRoi(imgs.specR44, 295u, 160u, 345u, 200u);
    const RoiStats sR46 = AnalyzeRoi(imgs.specR46, 295u, 160u, 345u, 200u);
    const RoiStats sNear = AnalyzeRoi(imgs.specNear, 295u, 160u, 345u, 200u);
    const RoiStats sFar = AnalyzeRoi(imgs.specFar, 295u, 160u, 345u, 200u);
    const double rRatio = sR46.meanLum / std::max(sR44.meanLum, 1e-6);
    const double dRatio = sFar.meanLum / std::max(sNear.meanLum, 1e-6);

    std::printf(
        "Scenario 18f (AutoReach reach=0 + LTC-LOD): tex=%.4f grey=%.4f | "
        "spec r0.44=%.4f r0.46=%.4f (ratio=%.2fx) | spec d2.8=%.4f d3.1=%.4f (ratio=%.2fx)\n",
        sTex.meanLum, sGrey.meanLum, sR44.meanLum, sR46.meanLum, rRatio,
        sNear.meanLum, sFar.meanLum, dRatio);

    const std::array<RoiStats, 4> specStats = { sR44, sR46, sNear, sFar };
    return Require(sTex.nonFiniteCount == 0u && sTex.meanLum > 0.02,
                   "Scenario 18f auto-reach DTAL group lights textured view cleanly") &&
           Require(sGrey.nonFiniteCount == 0u && sGrey.meanLum > 0.02,
                   "Scenario 18f auto-reach DTAL group lights grey view cleanly") &&
           VerifyScenario18fSpecularStats(specStats, rRatio, dRatio);
}

bool CheckScenario18AutoReachAndLtcLod(SmokeHarness &h)
{
    h.SetSuppressAutoEyeJitter(true);
    Scenario18fCaptures imgs;
    const bool ok =
        CaptureScenario18fCase(h, { 2.4f, 0.44f, 0.0f, 0u }, imgs.tex) &&
        CaptureScenario18fCase(h, { 2.4f, 0.44f, 1.0f, 0u }, imgs.grey) &&
        CaptureScenario18fCase(h, { 2.4f, 0.44f, 0.0f, QR_DEBUG_DRAW_ONLY_SPECULAR_BIT }, imgs.specR44) &&
        CaptureScenario18fCase(h, { 2.4f, 0.46f, 0.0f, QR_DEBUG_DRAW_ONLY_SPECULAR_BIT }, imgs.specR46) &&
        CaptureScenario18fCase(h, { 2.8f, 0.25f, 0.0f, QR_DEBUG_DRAW_ONLY_SPECULAR_BIT }, imgs.specNear) &&
        CaptureScenario18fCase(h, { 3.1f, 0.25f, 0.0f, QR_DEBUG_DRAW_ONLY_SPECULAR_BIT }, imgs.specFar);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }
    return VerifyScenario18fCaptures(imgs);
}

bool RunScenario18TailPoolDtalSpreadAndEmissiveStability(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    const QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    auto uploadScene = [&](uint32_t) -> bool {
        return UploadScenario18Scene(h.Instance(), h.WhiteMat());
    };

    h.SetSuppressAutoEyeJitter(true);
    Rgba16fImage imgA, imgB, imgC;
    const bool compOk =
        h.RunFramesAndCapture(14u, eye, &illum, kWidth, kHeight, false, uploadScene, imgA) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadScene, imgB) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadScene, imgC);

    QrLightGridStats gridStats = {};
    const bool gridOk = compOk &&
                        CheckQr(qrGetLightGridStats(h.Instance(), &gridStats), "scenario 18 grid stats");

    Rgba16fImage indA, indB;
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
    const bool indOk =
        gridOk &&
        h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, uploadScene, indA) &&
        h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadScene, indB);
    h.SetDebugDrawFlags(0u);
    h.SetSuppressAutoEyeJitter(false);
    if (!indOk)
    {
        return false;
    }

    const RoiStats compStats = AnalyzeRoi(imgC, 180u, 185u, 480u, 330u);
    const TemporalDiffStats diffAB = AnalyzeTemporalDiffRoi(imgA, imgB, 180u, 185u, 480u, 330u);
    const TemporalDiffStats diffBC = AnalyzeTemporalDiffRoi(imgB, imgC, 180u, 185u, 480u, 330u);
    const RoiStats indStats = AnalyzeRoi(indB, 180u, 185u, 480u, 330u);
    const TemporalDiffStats indDiff = AnalyzeTemporalDiffRoi(indA, indB, 180u, 185u, 480u, 330u);

    std::printf(
        "Scenario 18 (TailPool+DTAL+Emissive): cellsWithTail=%u tailEntries=%u "
        "compLum=%.4f imp=%.2f dAB=(%.4f/%.4f) dBC=(%.4f/%.4f) "
        "indLum=%.4f indImp=%.2f indD=(%.4f/%.4f)\n",
        gridStats.cellsWithTail, gridStats.tailEntries,
        compStats.meanLum, compStats.maxImpulseRatio,
        diffAB.meanAbsLumDiff, diffAB.maxAbsLumDiff,
        diffBC.meanAbsLumDiff, diffBC.maxAbsLumDiff,
        indStats.meanLum, indStats.maxImpulseRatio,
        indDiff.meanAbsLumDiff, indDiff.maxAbsLumDiff);

    return VerifyScenario18CompositeMetrics(gridStats, compStats, diffAB, diffBC) &&
           VerifyScenario18IndirectMetrics(indStats, indDiff) &&
           CheckScenario18PureEmissiveBounceAndRoughSpec(h, eye) &&
           CheckScenario18DarkRoomStyledLightStability(h, eye) &&
           CheckScenario18AutoReachAndLtcLod(h) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 18 zero Vulkan/NVRHI validation errors");
}

bool UpdateMovingCartTransforms(QrInstance instance, uint32_t frameIdx, uint32_t anchorFrame, float stepY)
{
    static constexpr uint64_t kCartIds[4] = { 18401ull, 18402ull, 18403ull, 18404ull };
    const float dy = stepY * float(frameIdx - anchorFrame);
    for (uint64_t id : kCartIds)
    {
        QrUpdateTransformInfo upd = {};
        upd.movableStaticUniqueID = id;
        MakeIdentityTransform(upd.transform);
        upd.transform.matrix[1][3] = dy;
        if (!CheckQr(qrUpdateGeometryTransform(instance, &upd), "update scenario 18d cart transform"))
        {
            return false;
        }
    }
    return true;
}

struct Scenario18dRoiLimits
{
    double      minLum;
    double      maxMeanDiff;
    const char *lumMsg;
    const char *diffMsg;
};

bool VerifyScenario18dCartRoi(const RoiStats &stats,
                              const TemporalDiffStats &d01,
                              const TemporalDiffStats &d12,
                              const Scenario18dRoiLimits &limits)
{
    return Require(stats.nonFiniteCount == 0u && stats.meanLum > limits.minLum && stats.maxImpulseRatio < 1.85,
                   limits.lumMsg) &&
           Require(d01.meanAbsLumDiff < limits.maxMeanDiff && d12.meanAbsLumDiff < limits.maxMeanDiff &&
                       d01.maxAbsLumDiff < 0.09 && d12.maxAbsLumDiff < 0.09,
                   limits.diffMsg);
}

bool CheckScenario18dCartPass(SmokeHarness &h, uint32_t debugFlags, const char *tag)
{
    const float cartEye[3] = { -23.0f, 1.0f, 1.4f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = 0.65f;

    h.StartLinearEyeMotionY(0.08f);

    auto uploadCartMotion = [&](uint32_t frameIdx) -> bool {
        const float sconceBackPos[3] = { -22.2f, 0.2f, 2.7f };
        const float sconceFwdPos[3] = { -22.2f, 14.0f, 2.7f };
        const float sconceCol[3] = { 4.5f, 1.8f, 1.4f };
        return UpdateMovingCartTransforms(h.Instance(), frameIdx, h.LinearMotionAnchorFrame(), 0.08f) &&
               UploadSpherical(h.Instance(), 18451ull, sconceBackPos, sconceCol, 0.25f) &&
               UploadSpherical(h.Instance(), 18452ull, sconceFwdPos, sconceCol, 0.25f);
    };

    h.SetDebugDrawFlags(debugFlags);
    Rgba16fImage img0, img1, img2;
    const bool ok =
        h.RunFramesAndCapture(24u, cartEye, &illum, kWidth, kHeight, false, uploadCartMotion, img0) &&
        h.RunFramesAndCapture(1u, cartEye, &illum, kWidth, kHeight, false, uploadCartMotion, img1) &&
        h.RunFramesAndCapture(1u, cartEye, &illum, kWidth, kHeight, false, uploadCartMotion, img2);
    h.SetDebugDrawFlags(0u);
    if (!ok)
    {
        return false;
    }

    const RoiStats rail = AnalyzeRoi(img2, 120u, 170u, 235u, 210u);
    const RoiStats pillar = AnalyzeRoi(img2, 266u, 145u, 294u, 210u);
    const TemporalDiffStats railD01 = AnalyzeTemporalDiffRoi(img0, img1, 120u, 170u, 235u, 210u);
    const TemporalDiffStats railD12 = AnalyzeTemporalDiffRoi(img1, img2, 120u, 170u, 235u, 210u);
    const TemporalDiffStats pillarD01 = AnalyzeTemporalDiffRoi(img0, img1, 266u, 145u, 294u, 210u);
    const TemporalDiffStats pillarD12 = AnalyzeTemporalDiffRoi(img1, img2, 266u, 145u, 294u, 210u);

    std::printf("Scenario 18d (%s): railLum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f) | "
                "pillarLum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f)\n",
                tag, rail.meanLum, rail.maxImpulseRatio,
                railD01.meanAbsLumDiff, railD01.maxAbsLumDiff,
                railD12.meanAbsLumDiff, railD12.maxAbsLumDiff,
                pillar.meanLum, pillar.maxImpulseRatio,
                pillarD01.meanAbsLumDiff, pillarD01.maxAbsLumDiff,
                pillarD12.meanAbsLumDiff, pillarD12.maxAbsLumDiff);

    static constexpr Scenario18dRoiLimits kRailLimits = {
        0.015,
        0.016,
        "Scenario 18d moving cart railing retains bounce without raindrop blotches",
        "Scenario 18d moving cart railing stays temporally smooth",
    };
    static constexpr Scenario18dRoiLimits kPillarLimits = {
        0.012,
        0.018,
        "Scenario 18d front-facing moving pillar keeps smooth luminance without mottling",
        "Scenario 18d front-facing moving pillar preserves temporal history along velocity",
    };
    return VerifyScenario18dCartRoi(rail, railD01, railD12, kRailLimits) &&
           VerifyScenario18dCartRoi(pillar, pillarD01, pillarD12, kPillarLimits);
}

bool RunScenario18dMovingMovableBrushCartStability(SmokeHarness &h)
{
    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(false);
    h.SetAdaptedLuminance(0.10f);
    h.SetEmissionParams(1.0f, 1.5f, 1.0f);

    const bool ok =
        CheckScenario18dCartPass(h, 0u, "cart_comp_af0") &&
        CheckScenario18dCartPass(h, QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT, "cart_indir_af0");

    h.StopLinearEyeMotionY();
    h.SetEmissionParams(0.0f, 0.0f, 0.0f);
    h.SetAdaptedLuminance(0.25f);
    h.SetForceAntiFirefly(false);
    h.SetSuppressAutoEyeJitter(false);
    return ok && Require(h.ValidationErrors() == 0u,
                         "Scenario 18d zero Vulkan/NVRHI validation errors");
}

bool UploadScenario18eRoom(QrInstance instance,
                           QrMaterial whiteMat,
                           bool pulseOn,
                           const float pulsePos[3],
                           const float pulseColor[3])
{
    const float lampPos[3] = { 0.2f, 4.2f, 3.0f };
    const float lampCol[3] = { 12.0f, 12.0f, 12.0f };
    const QuadSpec redLavaWall = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000018501ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT,
        { { -2.95f, 2.5f, 0.4f }, { -2.95f, 5.5f, 0.4f }, { -2.95f, 5.5f, 2.4f }, { -2.95f, 2.5f, 2.4f } },
        { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.12f, 0.04f }, 0.85f, 0.0f, 24.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec movableFloor = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000018502ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
        { { -3.1f, 2.0f, 0.02f }, { 3.1f, 2.0f, 0.02f }, { 3.1f, 7.2f, 0.02f }, { -3.1f, 7.2f, 0.02f } },
        { 0.0f, 0.0f, 1.0f }, { 0.65f, 0.65f, 0.65f }, 0.85f, 0.0f, 0.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    if (!UploadQuad(instance, redLavaWall) ||
        !UploadQuad(instance, movableFloor) ||
        !UploadSpherical(instance, 18551ull, lampPos, lampCol, 0.25f))
    {
        return false;
    }
    return !pulseOn || UploadSpherical(instance, 18552ull, pulsePos, pulseColor, 0.18f);
}

bool CheckScenario18eTinyBlinkingIndicator(SmokeHarness &h,
                                           const float eye[3],
                                           const QrDrawFrameIlluminationParams &illum)
{
    const float btnPos[3] = { -2.85f, 4.0f, 0.9f };
    const float tinyCol[3] = { 0.20f, 0.05f, 0.03f };
    auto uploadBlink = [&](uint32_t frameIdx) -> bool {
        return UploadScenario18eRoom(h.Instance(), h.WhiteMat(), (frameIdx % 6u) < 3u, btnPos, tinyCol);
    };

    Rgba16fImage f0, f1, f2;
    if (!h.RunFramesAndCapture(18u, eye, &illum, kWidth, kHeight, false, uploadBlink, f0) ||
        !h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadBlink, f1) ||
        !h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadBlink, f2))
    {
        return false;
    }

    const RoiStats inStats = AnalyzeRoi(f2, 120u, 260u, 240u, 320u);
    const RoiStats outStats = AnalyzeRoi(f2, 480u, 260u, 560u, 320u);
    const TemporalDiffStats inD01 = AnalyzeTemporalDiffRoi(f0, f1, 120u, 260u, 240u, 320u);
    const TemporalDiffStats inD12 = AnalyzeTemporalDiffRoi(f1, f2, 120u, 260u, 240u, 320u);
    const TemporalDiffStats outD01 = AnalyzeTemporalDiffRoi(f0, f1, 480u, 260u, 560u, 320u);
    const TemporalDiffStats outD12 = AnalyzeTemporalDiffRoi(f1, f2, 480u, 260u, 560u, 320u);
    std::printf(
        "Scenario 18e-A (TinyBlink af=0 ind): inLum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f) | "
        "outLum=%.4f d01=(%.4f/%.4f) d12=(%.4f/%.4f)\n",
        inStats.meanLum, inStats.maxImpulseRatio, inD01.meanAbsLumDiff, inD01.maxAbsLumDiff,
        inD12.meanAbsLumDiff, inD12.maxAbsLumDiff,
        outStats.meanLum, outD01.meanAbsLumDiff, outD01.maxAbsLumDiff,
        outD12.meanAbsLumDiff, outD12.maxAbsLumDiff);

    return Require(inStats.nonFiniteCount == 0u && outStats.nonFiniteCount == 0u &&
                       inStats.meanLum > 0.02 && outStats.meanLum > 0.02 &&
                       inStats.maxImpulseRatio < 1.85 && outStats.maxImpulseRatio < 1.85,
                   "Scenario 18e-A indirect GI floor remains smooth around blinking low-power indicator") &&
           Require(inD01.meanAbsLumDiff < 0.015 && inD12.meanAbsLumDiff < 0.015 &&
                       inD01.maxAbsLumDiff < 0.08 && inD12.maxAbsLumDiff < 0.08,
                   "Scenario 18e-A blinking indicator ROI stays temporally stable") &&
           Require(inD01.meanAbsLumDiff <= outD01.meanAbsLumDiff * 1.5 + 0.005 &&
                       inD12.meanAbsLumDiff <= outD12.meanAbsLumDiff * 1.5 + 0.005,
                   "Scenario 18e-A blinking indicator adds no localized dirty-box instability vs outside floor");
}

bool CheckScenario18eActiveBrightDirtyBox(SmokeHarness &h,
                                          const float eye[3],
                                          const QrDrawFrameIlluminationParams &illum)
{
    // Place the toggled 3.86 light outside the opaque x=-3.2 wall so ground-truth GI stays constant
    // while a live mode-2 DirtyLightAabb overlaps the high-contrast left floor ROI.
    const float occludedPos[3] = { -3.60f, 4.0f, 1.5f };
    const float brightCol[3] = { 4.2f, 3.8f, 3.5f };
    auto uploadOccludedPulse = [&](uint32_t frameIdx) -> bool {
        return UploadScenario18eRoom(h.Instance(), h.WhiteMat(), (frameIdx % 6u) < 3u, occludedPos, brightCol);
    };

    Rgba16fImage warmupImg, f0, f1, f2;
    if (!h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadOccludedPulse, warmupImg) ||
        !h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadOccludedPulse, f0) ||
        !h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadOccludedPulse, f1) ||
        !h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadOccludedPulse, f2))
    {
        return false;
    }

    const RoiStats inStats = AnalyzeRoi(f2, 120u, 260u, 240u, 320u);
    const TemporalDiffStats inD01 = AnalyzeTemporalDiffRoi(f0, f1, 120u, 260u, 240u, 320u);
    const TemporalDiffStats inD12 = AnalyzeTemporalDiffRoi(f1, f2, 120u, 260u, 240u, 320u);
    std::printf("Scenario 18e-B (ActiveMode2DirtyBox af=0 ind): lum=%.4f imp=%.2f d01=(%.4f/%.4f) d12=(%.4f/%.4f)\n",
                inStats.meanLum, inStats.maxImpulseRatio,
                inD01.meanAbsLumDiff, inD01.maxAbsLumDiff,
                inD12.meanAbsLumDiff, inD12.maxAbsLumDiff);

    return Require(inStats.nonFiniteCount == 0u && inStats.meanLum > 0.02 && inStats.maxImpulseRatio < 1.85,
                   "Scenario 18e-B active bright DirtyLightAabb preserves clean indirect diffuse") &&
           Require(inD01.meanAbsLumDiff < 0.015 && inD12.meanAbsLumDiff < 0.015 &&
                       inD01.maxAbsLumDiff < 0.24 && inD12.maxAbsLumDiff < 0.24,
                   "Scenario 18e-B active bright DirtyLightAabb avoids self-sustaining watercolor disco");
}

bool RunScenario18eBlinkingIndicatorAndActiveDirtyBoxStability(SmokeHarness &h)
{
    const float eye[3] = { 0.0f, 0.2f, 1.3f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = 1.0f;

    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(false);
    h.SetAdaptedLuminance(0.10f);
    h.SetEmissionParams(1.0f, 1.5f, 1.0f);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);

    const bool ok =
        CheckScenario18eTinyBlinkingIndicator(h, eye, illum) &&
        CheckScenario18eActiveBrightDirtyBox(h, eye, illum);

    h.SetDebugDrawFlags(0u);
    h.SetEmissionParams(0.0f, 0.0f, 0.0f);
    h.SetAdaptedLuminance(0.25f);
    h.SetForceAntiFirefly(false);
    h.SetSuppressAutoEyeJitter(false);
    return ok && Require(h.ValidationErrors() == 0u,
                         "Scenario 18e zero Vulkan/NVRHI validation errors");
}

bool UploadCornerPomPanel(QrInstance instance, QrMaterial pomMat, float parallaxScale)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { -3.19f, 7.49f, 0.01f },
        { -0.20f, 7.49f, 0.01f },
        { -0.20f, 7.49f, 3.20f },
        { -3.19f, 7.49f, 3.20f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 4.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = 0x4000000000020001ull;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
    geom.layerColors[2] = { 1.0f, 1.0f, parallaxScale, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = pomMat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.geomMaterial.layerMaterials[2] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.75f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload interior corner POM panel");
}

bool VerifyScenario20PomCornerSunLeak(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum)
{
    const float eye[3] = { -1.8f, 3.2f, 1.4f };
    const float brightOrangeSky[3] = { 1.0f, 0.55f, 0.20f };
    const float sunDir[3] = { 0.25f, -0.80f, -0.54f };
    const float sunCol[3] = { 14.0f, 7.5f, 2.5f };
    const float fillPos[3] = { 1.2f, 2.5f, 2.2f };
    const float fillCol[3] = { 1.5f, 1.5f, 1.5f };

    h.SetSkyAppearance(brightOrangeSky, 24.0f, 1.0f);
    h.SetSuppressAutoEyeJitter(true);

    auto runWithParallax = [&](float parallaxScale, Rgba16fImage &outImg) {
        auto upload = [&](uint32_t) -> bool {
            return UploadCornerPomPanel(h.Instance(), h.PomMat(), parallaxScale) &&
                   UploadDirectionalSun(h.Instance(), 20002ull, sunDir, sunCol, 0.5f) &&
                   UploadSpherical(h.Instance(), 20003ull, fillPos, fillCol, 0.20f);
        };
        return h.RunFramesAndCapture(10u, eye, &illum, kWidth, kHeight, false, upload, outImg);
    };

    Rgba16fImage baseImg;
    Rgba16fImage pomImg;
    const bool ok = runWithParallax(0.0f, baseImg) && runWithParallax(0.18f, pomImg);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats baseCorner = AnalyzeRoi(baseImg, 140u, 110u, 320u, 300u);
    const RoiStats pomCorner = AnalyzeRoi(pomImg, 140u, 110u, 320u, 300u);
    std::printf("Scenario 20a (POM Corner Sun Leak): base=(mean=%.4f max=%.4f) pom=(mean=%.4f max=%.4f) vuidErrs=%u\n",
                baseCorner.meanLum, baseCorner.maxLum, pomCorner.meanLum, pomCorner.maxLum, h.ValidationErrors());
    return Require(pomCorner.maxLum <= baseCorner.maxLum + 0.12 &&
                       pomCorner.meanLum <= baseCorner.meanLum * 1.35 + 0.025,
                   "Scenario 20a Relief POM corner must not leak exterior sunlight");
}

bool VerifyScenario20MidRoughMetalStability(SmokeHarness &h,
                                             const QrDrawFrameIlluminationParams &illum)
{
    const float eye[3] = { 0.0f, 0.8f, 1.5f };
    const float panelCoords[4][3] = {
        { -1.8f, 4.2f, 0.4f },
        {  1.8f, 4.2f, 0.4f },
        {  1.8f, 4.2f, 2.6f },
        { -1.8f, 4.2f, 2.6f },
    };
    const float panelNorm[3] = { 0.0f, -1.0f, 0.0f };
    const float panelCol[3] = { 0.78f, 0.80f, 0.84f };
    const float lightPos[3] = { 0.0f, 2.4f, 2.3f };
    const float lightCol[3] = { 14.0f, 13.0f, 11.0f };

    h.SetSuppressAutoEyeJitter(true);
    auto uploadScene = [&](uint32_t) -> bool {
        return UploadDynamicQuad(h.Instance(), h.WhiteMat(), 0x4000000000020010ull,
                                 QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                 QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, panelCoords,
                                 panelNorm, panelCol, 0.50f, 0.50f) &&
               UploadSpherical(h.Instance(), 20011ull, lightPos, lightCol, 0.20f);
    };

    Rgba16fImage imgA;
    Rgba16fImage imgB;
    const bool ok = h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadScene, imgA) &&
                    h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, uploadScene, imgB);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats metalRoi = AnalyzeRoi(imgB, 200u, 120u, 440u, 250u);
    const TemporalDiffStats metalDiff = AnalyzeTemporalDiffRoi(imgA, imgB, 200u, 120u, 440u, 250u);
    std::printf("Scenario 20b (Metal 0.5 Rough 0.5 Stability): lum=%.4f salt=%.2f dtMean=%.4f dtMax=%.4f vuidErrs=%u\n",
                metalRoi.meanLum, metalRoi.maxImpulseRatio, metalDiff.meanAbsLumDiff, metalDiff.maxAbsLumDiff,
                h.ValidationErrors());

    return Require(metalRoi.meanLum > 0.03, "Scenario 20b mid-rough metallic panel visibly lit") &&
           Require(metalRoi.maxImpulseRatio < 2.2, "Scenario 20b mid-rough metallic panel free of blotches/salt") &&
           Require(metalDiff.meanAbsLumDiff < 0.03 && metalDiff.maxAbsLumDiff < 0.16,
                   "Scenario 20b mid-rough metallic panel temporally stable") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 20b zero Vulkan/NVRHI validation errors");
}

bool RunScenario20PomCornerNoSunLeakAndMidRoughMetalStability(SmokeHarness &h)
{
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;

    return VerifyScenario20PomCornerSunLeak(h, illum) &&
           VerifyScenario20MidRoughMetalStability(h, illum);
}

bool UploadScenario21aConsoleAndLights(QrInstance instance, QrMaterial whiteMat)
{
    const QuadSpec consoleFace = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000021001ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
        { { -0.4f, 6.20f, 0.02f }, { 2.2f, 6.20f, 0.02f }, { 2.2f, 6.20f, 1.45f }, { -0.4f, 6.20f, 1.45f } },
        { 0.0f, -1.0f, 0.0f }, { 0.05f, 0.05f, 0.05f }, 0.45f, 0.0f, 0.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec tinyLed0 = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000021002ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT,
        { { 0.10f, 6.19f, 1.00f }, { 0.14f, 6.19f, 1.00f }, { 0.14f, 6.19f, 1.04f }, { 0.10f, 6.19f, 1.04f } },
        { 0.0f, -1.0f, 0.0f }, { 0.45f, 0.78f, 1.0f }, 0.85f, 0.0f, 28.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec tinyLed1 = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000021003ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT,
        { { 0.55f, 6.19f, 0.90f }, { 0.59f, 6.19f, 0.90f }, { 0.59f, 6.19f, 0.94f }, { 0.55f, 6.19f, 0.94f } },
        { 0.0f, -1.0f, 0.0f }, { 0.45f, 0.78f, 1.0f }, 0.85f, 0.0f, 28.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec screenEmissive = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000021004ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
        { { 1.05f, 6.19f, 0.92f }, { 1.35f, 6.19f, 0.92f }, { 1.35f, 6.19f, 1.17f }, { 1.05f, 6.19f, 1.17f } },
        { 0.0f, -1.0f, 0.0f }, { 0.60f, 0.85f, 1.0f }, 0.85f, 0.0f, 14.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec sidePanel = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000021005ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT,
        { { 3.19f, 5.75f, 1.35f }, { 3.19f, 5.20f, 1.35f }, { 3.19f, 5.20f, 1.85f }, { 3.19f, 5.75f, 1.85f } },
        { -1.0f, 0.0f, 0.0f }, { 0.55f, 0.68f, 1.0f }, 0.85f, 0.0f, 6.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    if (!UploadQuad(instance, consoleFace) || !UploadQuad(instance, tinyLed0) ||
        !UploadQuad(instance, tinyLed1) || !UploadQuad(instance, screenEmissive) ||
        !UploadQuad(instance, sidePanel))
    {
        return false;
    }

    static constexpr uint32_t kIndices[6] = { 0, 1, 2, 0, 2, 3 };
    const float ovCoords[4][3] = {
        { -0.25f, 6.18f, 0.90f }, { 0.15f, 6.18f, 0.90f },
        { 0.15f, 6.18f, 1.12f }, { -0.25f, 6.18f, 1.12f },
    };
    QrVertex ovVerts[4] = {};
    const float kUvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(ovCoords[i], 3, ovVerts[i].position);
        ovVerts[i].normal[1] = -1.0f;
        std::copy_n(kUvs[i], 2, ovVerts[i].texCoord);
        ovVerts[i].packedColor = 0xFFFFFFFFu;
        ovVerts[i].cluster = 1u;
    }
    QrRasterizedGeometryUploadInfo ov = {};
    ov.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    ov.vertexCount = 4u;
    ov.pVertices = ovVerts;
    ov.indexCount = 6u;
    ov.pIndices = kIndices;
    MakeIdentityTransform(ov.transform);
    ov.color = { { 0.50f, 0.90f, 1.00f, 1.0f } };
    ov.texCoordScale[0] = 1.0f;
    ov.texCoordScale[1] = 1.0f;
    ov.material = whiteMat;
    ov.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                       QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    ov.blendFuncSrc = QR_BLEND_FACTOR_ONE;
    ov.blendFuncDst = QR_BLEND_FACTOR_ONE;
    return CheckQr(qrUploadRasterizedGeometry(instance, &ov, nullptr, nullptr),
                   "upload scenario 21a additive console overlay");
}

bool CheckScenario21aBlotchPhase(SmokeHarness &h,
                                 const QrDrawFrameIlluminationParams &illum,
                                 bool antiFirefly,
                                 uint32_t debugFlags,
                                 const char *label)
{
    const float eye[3] = { 0.0f, 0.4f, 1.85f };
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario21aConsoleAndLights(h.Instance(), h.WhiteMat());
    };

    h.SetForceAntiFirefly(antiFirefly);
    h.SetDebugDrawFlags(debugFlags);

    static constexpr uint32_t kCaptureSteps[6] = { 26u, 4u, 2u, 4u, 4u, 4u };
    std::array<Rgba16fImage, 6> imgs;
    for (size_t i = 0; i < imgs.size(); i++)
    {
        if (!h.RunFramesAndCapture(kCaptureSteps[i], eye, &illum, kWidth, kHeight, false, upload, imgs[i]))
        {
            return false;
        }
    }

    double worstImpulse = 0.0;
    double worstMaxDt = 0.0;
    double worstMeanDt = 0.0;
    for (size_t i = 0; i < imgs.size(); i++)
    {
        const RoiStats darkLeft = AnalyzeRoi(imgs[i], 150u, 265u, 310u, 325u);
        if (darkLeft.nonFiniteCount != 0u)
        {
            return false;
        }
        worstImpulse = std::max(worstImpulse, darkLeft.maxImpulseRatio);
        if (i > 0u)
        {
            const TemporalDiffStats dt = AnalyzeTemporalDiffRoi(imgs[i - 1u], imgs[i], 150u, 265u, 310u, 325u);
            worstMaxDt = std::max(worstMaxDt, dt.maxAbsLumDiff);
            worstMeanDt = std::max(worstMeanDt, dt.meanAbsLumDiff);
        }
    }

    const RoiStats litRight = AnalyzeRoi(imgs.back(), 450u, 265u, 560u, 325u);
    std::printf(
        "Scenario 21a (%s): worstImp=%.2f worstDt=(%.4f/%.4f) litRightLum=%.4f vuidErrs=%u\n",
        label, worstImpulse, worstMeanDt, worstMaxDt, litRight.meanLum, h.ValidationErrors());

    return Require(worstImpulse < 1.95, "Scenario 21a dark floor free of random GI blotches") &&
           Require(worstMeanDt < 0.012 && worstMaxDt < 0.06,
                   "Scenario 21a dark floor stays stable across WRC maxAge=30 refresh") &&
           Require(litRight.meanLum > 0.004,
                   "Scenario 21a legitimate larger emissive panel still illuminates nearby floor");
}

double ComputeWorstFloorTileDrift(const std::array<Rgba16fImage, 12> &imgs)
{
    static constexpr uint32_t kCols = 4u;
    static constexpr uint32_t kRows = 3u;
    static constexpr uint32_t kX0 = 150u;
    static constexpr uint32_t kY0 = 265u;
    static constexpr uint32_t kTileW = 40u;
    static constexpr uint32_t kTileH = 20u;

    std::array<double, kCols * kRows> minLum;
    std::array<double, kCols * kRows> maxLum;
    minLum.fill(1e9);
    maxLum.fill(-1e9);

    for (const Rgba16fImage &img : imgs)
    {
        for (uint32_t r = 0u; r < kRows; r++)
        {
            for (uint32_t c = 0u; c < kCols; c++)
            {
                const size_t t = size_t(r) * kCols + c;
                const RoiStats tile = AnalyzeRoi(img, kX0 + c * kTileW, kY0 + r * kTileH,
                                                 kX0 + (c + 1u) * kTileW, kY0 + (r + 1u) * kTileH);
                minLum[t] = std::min(minLum[t], tile.meanLum);
                maxLum[t] = std::max(maxLum[t], tile.meanLum);
            }
        }
    }

    double worstDrift = 0.0;
    for (size_t t = 0u; t < minLum.size(); t++)
    {
        worstDrift = std::max(worstDrift, maxLum[t] - minLum[t]);
    }
    return worstDrift;
}

bool FlushScenario21LightingCaches(SmokeHarness &h)
{
    const float farResetEye[3] = { 360.0f, 0.2f, 0.78f };
    QrDrawFrameIlluminationParams illumReset = MakeW36FullStackIllum(h, 1u);
    illumReset.radianceCacheCellSize = 0.26f;
    auto uploadEmpty = [](uint32_t) -> bool { return true; };
    Rgba16fImage resetImg;
    return h.RunFramesAndCapture(2u, farResetEye, &illumReset, kWidth, kHeight, false, uploadEmpty, resetImg);
}

bool CheckScenario21aPatchDriftPhase(SmokeHarness &h,
                                     QrDrawFrameIlluminationParams illum,
                                     QrBool32 denoiserEnabled,
                                     const char *label)
{
    if (!FlushScenario21LightingCaches(h))
    {
        return false;
    }

    const float eye[3] = { 0.0f, 0.4f, 1.85f };
    illum.denoiserEnabled = denoiserEnabled;
    h.SetForceAntiFirefly(true);
    h.SetDebugDrawFlags(0u);

    auto upload = [&](uint32_t) -> bool {
        return UploadScenario21aConsoleAndLights(h.Instance(), h.WhiteMat());
    };

    // 24-frame warmup + 11 * 6 = 66 frames (~3 LightVolume 4-cascade cycles + >2 WRC maxAge=30 cycles).
    std::array<Rgba16fImage, 12> imgs;
    for (size_t i = 0u; i < imgs.size(); i++)
    {
        const uint32_t step = (i == 0u) ? 24u : 6u;
        if (!h.RunFramesAndCapture(step, eye, &illum, kWidth, kHeight, false, upload, imgs[i]))
        {
            return false;
        }
    }

    const double worstDrift = ComputeWorstFloorTileDrift(imgs);
    const RoiStats litRight = AnalyzeRoi(imgs.back(), 450u, 265u, 560u, 325u);
    const double maxAllowedDrift = (denoiserEnabled != QR_FALSE) ? 0.0050 : 0.0065;
    std::printf("Scenario 21a-drift (%s): worstTileDrift=%.4f (limit=%.4f) litRightLum=%.4f vuidErrs=%u\n",
                label, worstDrift, maxAllowedDrift, litRight.meanLum, h.ValidationErrors());

    return Require(worstDrift < maxAllowedDrift,
                   "Scenario 21a dark floor sub-tiles free of slow-drifting non-NEE phantom lamp blobs") &&
           Require(litRight.meanLum > 0.004,
                   "Scenario 21a larger non-NEE emissive panel still illuminates nearby floor across 72 frames");
}

bool VerifyScenario21aDarkRoomBlotchStability(SmokeHarness &h)
{
    if (!FlushScenario21LightingCaches(h))
    {
        return false;
    }

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    QrDrawFrameIlluminationParams illumGrey = illum;
    illumGrey.fixedAlbedo = 1.0f;

    h.SetSuppressAutoEyeJitter(true);
    h.SetAdaptedLuminance(0.05f);
    h.SetEmissionParams(1.0f, 4.0f, 1.0f);

    const bool ok =
        CheckScenario21aBlotchPhase(h, illum, false, 0u, "comp_af0") &&
        CheckScenario21aBlotchPhase(h, illumGrey, false, QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT, "grey_af0") &&
        CheckScenario21aBlotchPhase(h, illumGrey, true, QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT, "grey_af1") &&
        CheckScenario21aPatchDriftPhase(h, illum, QR_FALSE, "drift_raw_denoise_off") &&
        CheckScenario21aPatchDriftPhase(h, illum, QR_TRUE, "drift_denoise_on");

    h.SetDebugDrawFlags(0u);
    h.SetEmissionParams(0.0f, 0.0f, 0.0f);
    h.SetAdaptedLuminance(0.25f);
    h.SetForceAntiFirefly(false);
    h.SetSuppressAutoEyeJitter(false);
    return ok && Require(h.ValidationErrors() == 0u, "Scenario 21a zero Vulkan/NVRHI validation errors");
}

QrMaterial CreateSteepCornerPomMaterial(QrInstance instance)
{
    std::vector<uint8_t> albedo(size_t(32u) * 32u * 4u, 220u);
    std::vector<uint8_t> normal(size_t(32u) * 32u * 4u, 0u);
    for (uint32_t y = 0; y < 32u; y++)
    {
        const uint8_t hByte = ((y / 4u) % 2u == 0u) ? 255u : 15u;
        for (uint32_t x = 0; x < 32u; x++)
        {
            const size_t idx = (size_t(y) * 32u + x) * 4u;
            albedo[idx + 3u] = 255u;
            normal[idx + 0u] = 32u;
            normal[idx + 1u] = 128u;
            normal[idx + 2u] = 175u;
            normal[idx + 3u] = hByte;
        }
    }
    QrMaterialCreateInfo info = {};
    info.size = { 32, 32 };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataNormal = normal.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    QrMaterial mat = QR_NO_MATERIAL;
    return CheckQr(qrCreateMaterial(instance, &info, &mat), "create steep corner POM material") ? mat : QR_NO_MATERIAL;
}

bool UploadSteepCornerPanel(QrInstance instance, QrMaterial steepPomMat, uint64_t uniqueID,
                            const float coords[4][3], const float normal[3])
{
    QrVertex verts[4] = {};
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 4.0f, 0.0f }, { 4.0f, 4.0f }, { 0.0f, 4.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        std::copy_n(normal, 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 0.80f, 0.80f, 0.80f, 1.0f };
    geom.layerColors[2] = { 1.0f, 1.0f, 0.18f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = steepPomMat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.geomMaterial.layerMaterials[2] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.65f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "upload pitch-black steep POM corner panel");
}

bool VerifyScenario21bPitchBlackCornerHeightmapMicroLeak(SmokeHarness &h)
{
    const QrMaterial steepPomMat = CreateSteepCornerPomMaterial(h.Instance());
    if (steepPomMat == QR_NO_MATERIAL)
    {
        return false;
    }

    const float eye[3] = { -1.8f, 3.2f, 1.4f };
    const float backCoords[4][3] = {
        { -3.19f, 7.49f, 0.01f }, { -0.20f, 7.49f, 0.01f },
        { -0.20f, 7.49f, 3.20f }, { -3.19f, 7.49f, 3.20f },
    };
    const float backNorm[3] = { 0.0f, -1.0f, 0.0f };
    const float leftCoords[4][3] = {
        { -3.19f, 4.50f, 0.01f }, { -3.19f, 7.49f, 0.01f },
        { -3.19f, 7.49f, 3.20f }, { -3.19f, 4.50f, 3.20f },
    };
    const float leftNorm[3] = { 1.0f, 0.0f, 0.0f };
    const float exteriorSky[3] = { 1.0f, 0.55f, 0.20f };
    const float sunDir[3] = { 0.55f, -0.65f, -0.52f };
    const float sunCol[3] = { 24.0f, 12.0f, 4.0f };

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    auto uploadDarkCorner = [&](uint32_t) -> bool {
        return UploadSteepCornerPanel(h.Instance(), steepPomMat, 0x4000000000021010ull, backCoords, backNorm) &&
               UploadSteepCornerPanel(h.Instance(), steepPomMat, 0x4000000000021011ull, leftCoords, leftNorm) &&
               UploadDirectionalSun(h.Instance(), 21012ull, sunDir, sunCol, 0.5f);
    };

    if (!FlushScenario21LightingCaches(h))
    {
        qrDestroyMaterial(h.Instance(), steepPomMat);
        return false;
    }

    h.SetSkyAppearance(exteriorSky, 24.0f, 1.0f);
    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(false);
    Rgba16fImage compImg;
    Rgba16fImage indImg;
    bool ok = h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, uploadDarkCorner, compImg);
    if (ok)
    {
        h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT);
        ok = h.RunFramesAndCapture(8u, eye, &illum, kWidth, kHeight, false, uploadDarkCorner, indImg);
        h.SetDebugDrawFlags(0u);
    }
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    qrDestroyMaterial(h.Instance(), steepPomMat);
    if (!ok)
    {
        return false;
    }

    const RoiStats compCorner = AnalyzeRoi(compImg, 120u, 90u, 340u, 290u);
    const RoiStats indCorner = AnalyzeRoi(indImg, 120u, 90u, 340u, 290u);
    std::printf(
        "Scenario 21b (PitchBlack Steep-POM Corner): comp=(mean=%.4f max=%.4f) ind=(mean=%.4f max=%.4f) vuidErrs=%u\n",
        compCorner.meanLum, compCorner.maxLum, indCorner.meanLum, indCorner.maxLum, h.ValidationErrors());

    return Require(compCorner.nonFiniteCount == 0u && indCorner.nonFiniteCount == 0u,
                   "Scenario 21b finite corner pixels") &&
           Require(compCorner.meanLum < 0.003 && compCorner.maxLum < 0.015 &&
                       indCorner.meanLum < 0.003 && indCorner.maxLum < 0.015,
                   "Scenario 21b pitch-black steep-normal POM corner has zero exterior sun leak") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 21b zero Vulkan/NVRHI validation errors");
}

bool UploadScenario21cSemiGlossyBay(QrInstance instance, QrMaterial whiteMat, bool useAnalyticAreaLight)
{
    constexpr uint64_t kBase = 0x4000000000021300ull;
    const QrGeometryUploadFlags stripFlags =
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT |
        (useAnalyticAreaLight ? 0u : QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT);
    const float stripEmission = useAnalyticAreaLight ? 4.0f : 12.0f;

    const std::array<QuadSpec, 6> quads = { {
        { whiteMat, QR_NO_MATERIAL, kBase + 0ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.0f, -0.5f, 0.0f }, { 78.0f, -0.5f, 0.0f }, { 78.0f, 8.2f, 0.0f }, { 68.0f, 8.2f, 0.0f } },
          { 0.0f, 0.0f, 1.0f }, { 0.42f, 0.44f, 0.46f }, 0.24f, 0.35f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, kBase + 1ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.0f, 8.2f, 3.2f }, { 78.0f, 8.2f, 3.2f }, { 78.0f, -0.5f, 3.2f }, { 68.0f, -0.5f, 3.2f } },
          { 0.0f, 0.0f, -1.0f }, { 0.22f, 0.23f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, kBase + 2ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.0f, 7.60f, 0.0f }, { 78.0f, 7.60f, 0.0f }, { 78.0f, 7.60f, 3.2f }, { 68.0f, 7.60f, 3.2f } },
          { 0.0f, -1.0f, 0.0f }, { 0.24f, 0.24f, 0.26f }, 0.82f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, kBase + 3ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.0f, -0.5f, 0.0f }, { 68.0f, 8.2f, 0.0f }, { 68.0f, 8.2f, 3.2f }, { 68.0f, -0.5f, 3.2f } },
          { 1.0f, 0.0f, 0.0f }, { 0.22f, 0.23f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, kBase + 4ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 78.0f, 8.2f, 0.0f }, { 78.0f, -0.5f, 0.0f }, { 78.0f, -0.5f, 3.2f }, { 78.0f, 8.2f, 3.2f } },
          { -1.0f, 0.0f, 0.0f }, { 0.22f, 0.23f, 0.25f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, kBase + 5ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          stripFlags,
          { { 71.4f, 7.56f, 1.35f }, { 74.6f, 7.56f, 1.35f }, { 74.6f, 7.56f, 1.75f }, { 71.4f, 7.56f, 1.75f } },
          { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.92f, 0.78f }, 0.65f, 0.0f, stripEmission, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
    } };
    for (const QuadSpec &q : quads)
    {
        if (!UploadQuad(instance, q))
        {
            return false;
        }
    }
    if (!useAnalyticAreaLight)
    {
        return true;
    }

    QrTexturedAreaLightUploadInfo stripLight = {};
    stripLight.uniqueID = 21310ull;
    stripLight.color = { { 10.0f, 9.2f, 7.8f } };
    stripLight.A = { { 3.2f, 0.0f, 0.0f } };
    stripLight.B = { { 0.0f, 0.0f, 0.40f } };
    stripLight.C = { { 71.4f, 7.55f, 1.35f } };
    stripLight.normal = { { 0.0f, -1.0f, 0.0f } };
    stripLight.area = 1.28f;
    stripLight.numVerts = 4;
    stripLight.uvVerts[0] = { { 0.0f, 0.0f } };
    stripLight.uvVerts[1] = { { 1.0f, 0.0f } };
    stripLight.uvVerts[2] = { { 1.0f, 1.0f } };
    stripLight.uvVerts[3] = { { 0.0f, 1.0f } };
    stripLight.material = whiteMat;
    stripLight.meanEmiss = 1.0f;
    return CheckQr(qrUploadTexturedAreaLight(instance, &stripLight),
                   "upload scenario 21c continuous emissive strip area light");
}

bool CheckScenario21cSemiGlossyCase(SmokeHarness &h,
                                    const QrDrawFrameIlluminationParams &illum,
                                    bool useAnalyticAreaLight,
                                    const char *label)
{
    const float eye[3] = { 73.0f, 0.4f, 1.15f };
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario21cSemiGlossyBay(h.Instance(), h.WhiteMat(), useAnalyticAreaLight);
    };

    std::array<Rgba16fImage, 3> imgs;
    for (size_t i = 0u; i < imgs.size(); i++)
    {
        const uint32_t step = (i == 0u) ? 18u : 1u;
        if (!h.RunFramesAndCapture(step, eye, &illum, kWidth, kHeight, false, upload, imgs[i]))
        {
            return false;
        }
    }

    double worstImpulse = 0.0;
    double worstMeanDt = 0.0;
    double worstMaxDt = 0.0;
    for (size_t i = 0u; i < imgs.size(); i++)
    {
        const RoiStats roi = AnalyzeRoi(imgs[i], 230u, 255u, 410u, 330u);
        if (roi.nonFiniteCount != 0u)
        {
            return false;
        }
        worstImpulse = std::max(worstImpulse, roi.maxImpulseRatio);
        if (i > 0u)
        {
            const TemporalDiffStats dt = AnalyzeTemporalDiffRoi(imgs[i - 1u], imgs[i], 230u, 255u, 410u, 330u);
            worstMeanDt = std::max(worstMeanDt, dt.meanAbsLumDiff);
            worstMaxDt = std::max(worstMaxDt, dt.maxAbsLumDiff);
        }
    }

    const RoiStats reflRoi = AnalyzeRoi(imgs.back(), 230u, 255u, 410u, 330u);
    const double minLum = useAnalyticAreaLight ? 0.015 : 0.008;
    std::printf("Scenario 21c (%s): lum=%.4f salt=%.2f dt=(%.4f/%.4f) vuidErrs=%u\n",
                label, reflRoi.meanLum, worstImpulse, worstMeanDt, worstMaxDt, h.ValidationErrors());

    return Require(reflRoi.meanLum > minLum,
                   "Scenario 21c semi-glossy floor visibly reflects continuous emissive strip") &&
           Require(worstImpulse < 1.55,
                   "Scenario 21c semi-glossy emissive reflection free of falling-sand salt noise") &&
           Require(worstMeanDt < 0.010 && worstMaxDt < 0.080,
                   "Scenario 21c semi-glossy emissive reflection temporally smooth without sand sparkle");
}

bool VerifyScenario21cSemiGlossyEmissiveAndDtalNoSand(SmokeHarness &h)
{
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    h.SetSuppressAutoEyeJitter(true);
    h.SetAdaptedLuminance(0.10f);
    h.SetEmissionParams(1.0f, 4.0f, 1.0f);
    h.SetForceAntiFirefly(true);

    const bool ok = CheckScenario21cSemiGlossyCase(h, illum, true, "dtal_area") &&
                    CheckScenario21cSemiGlossyCase(h, illum, false, "ray_only_non_nee");

    h.SetForceAntiFirefly(false);
    h.SetEmissionParams(0.0f, 0.0f, 0.0f);
    h.SetAdaptedLuminance(0.25f);
    h.SetSuppressAutoEyeJitter(false);
    return ok && Require(h.ValidationErrors() == 0u,
                         "Scenario 21c zero Vulkan/NVRHI validation errors");
}

bool RunScenario21DarkRoomBlotchesAndCornerMicroLeak(SmokeHarness &h)
{
    return VerifyScenario21aDarkRoomBlotchStability(h) &&
           VerifyScenario21bPitchBlackCornerHeightmapMicroLeak(h) &&
           VerifyScenario21cSemiGlossyEmissiveAndDtalNoSand(h);
}

bool CreateScenario19MaskedLampMaterial(QrInstance instance, QrMaterial &outMat)
{
    constexpr uint32_t kTexSize = 32u;
    std::vector<uint8_t> albedo(size_t(kTexSize) * kTexSize * 4u, 0u);
    std::vector<uint8_t> rme(size_t(kTexSize) * kTexSize * 4u, 0u);

    for (uint32_t y = 0; y < kTexSize; y++)
    {
        for (uint32_t x = 0; x < kTexSize; x++)
        {
            const bool slitX = (x >= 12u && x <= 19u);
            const bool slitY = (y >= 2u && y <= 13u) || (y >= 18u && y <= 29u);
            const bool active = slitX && slitY;
            const size_t idx = (size_t(y) * kTexSize + x) * 4u;
            albedo[idx + 0u] = active ? 255u : 60u;
            albedo[idx + 1u] = active ? 230u : 55u;
            albedo[idx + 2u] = active ? 170u : 48u;
            albedo[idx + 3u] = 255u;

            rme[idx + 0u] = 200u;
            rme[idx + 1u] = 0u;
            rme[idx + 2u] = active ? 255u : 0u;
            rme[idx + 3u] = 255u;
        }
    }

    QrMaterialCreateInfo matInfo = {};
    matInfo.size = { kTexSize, kTexSize };
    matInfo.textures.pDataAlbedoAlpha = albedo.data();
    matInfo.textures.pDataRoughnessMetallicEmission = rme.data();
    matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
    matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return CheckQr(qrCreateMaterial(instance, &matInfo, &outMat),
                   "create scenario 19 masked lamp material");
}

bool UploadScenario19BayAndWallDtal(QrInstance instance, QrMaterial whiteMat, QrMaterial maskedMat)
{
    constexpr uint64_t kDynBase = 0x4000000000019000ull;
    const std::array<QuadSpec, 10> bayQuads = { {
        { whiteMat, QR_NO_MATERIAL, kDynBase + 0ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 44.0f, -1.0f, 0.0f }, { 56.0f, -1.0f, 0.0f }, { 56.0f, 8.2f, 0.0f }, { 44.0f, 8.2f, 0.0f } },
          { 0.0f, 0.0f, 1.0f }, { 0.55f, 0.53f, 0.50f }, 0.78f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 1ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 44.0f, 8.2f, 3.8f }, { 56.0f, 8.2f, 3.8f }, { 56.0f, -1.0f, 3.8f }, { 44.0f, -1.0f, 3.8f } },
          { 0.0f, 0.0f, -1.0f }, { 0.50f, 0.50f, 0.52f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 2ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 44.0f, 7.50f, 0.0f }, { 49.78f, 7.50f, 0.0f }, { 49.78f, 7.50f, 3.8f }, { 44.0f, 7.50f, 3.8f } },
          { 0.0f, -1.0f, 0.0f }, { 0.58f, 0.52f, 0.48f }, 0.72f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 3ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 50.22f, 7.50f, 0.0f }, { 56.0f, 7.50f, 0.0f }, { 56.0f, 7.50f, 3.8f }, { 50.22f, 7.50f, 3.8f } },
          { 0.0f, -1.0f, 0.0f }, { 0.58f, 0.52f, 0.48f }, 0.72f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 4ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 49.78f, 7.50f, 0.0f }, { 50.22f, 7.50f, 0.0f }, { 50.22f, 7.50f, 0.50f }, { 49.78f, 7.50f, 0.50f } },
          { 0.0f, -1.0f, 0.0f }, { 0.58f, 0.52f, 0.48f }, 0.72f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 5ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 49.78f, 7.50f, 2.60f }, { 50.22f, 7.50f, 2.60f }, { 50.22f, 7.50f, 3.8f }, { 49.78f, 7.50f, 3.8f } },
          { 0.0f, -1.0f, 0.0f }, { 0.58f, 0.52f, 0.48f }, 0.72f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 6ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 49.78f, 7.55f, 0.50f }, { 50.22f, 7.55f, 0.50f }, { 50.22f, 7.55f, 2.60f }, { 49.78f, 7.55f, 2.60f } },
          { 0.0f, -1.0f, 0.0f }, { 0.25f, 0.24f, 0.22f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 7ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 44.0f, -1.0f, 0.0f }, { 44.0f, 8.2f, 0.0f }, { 44.0f, 8.2f, 3.8f }, { 44.0f, -1.0f, 3.8f } },
          { 1.0f, 0.0f, 0.0f }, { 0.45f, 0.45f, 0.45f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 8ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 56.0f, 8.2f, 0.0f }, { 56.0f, -1.0f, 0.0f }, { 56.0f, -1.0f, 3.8f }, { 56.0f, 8.2f, 3.8f } },
          { -1.0f, 0.0f, 0.0f }, { 0.45f, 0.45f, 0.45f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { maskedMat, QR_NO_MATERIAL, kDynBase + 9ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 49.82f, 7.52f, 0.55f }, { 50.18f, 7.52f, 0.55f }, { 50.18f, 7.52f, 2.55f }, { 49.82f, 7.52f, 2.55f } },
          { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.90f, 0.65f }, 0.75f, 0.0f, 2.0f, 0.0f },
    } };
    for (QuadSpec q : bayQuads)
    {
        q.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        if (!UploadQuad(instance, q))
        {
            return false;
        }
    }

    QrTexturedAreaLightUploadInfo wallLamp = {};
    wallLamp.uniqueID = 19001ull;
    wallLamp.color = { { 16.0f, 13.5f, 8.5f } };
    wallLamp.A = { { 0.36f, 0.0f, 0.0f } };
    wallLamp.B = { { 0.0f, 0.0f, 2.0f } };
    wallLamp.C = { { 49.82f, 7.515f, 0.55f } };
    wallLamp.normal = { { 0.0f, -1.0f, 0.0f } };
    wallLamp.area = 0.72f;
    wallLamp.numVerts = 4;
    wallLamp.uvVerts[0] = { { 0.0f, 0.0f } };
    wallLamp.uvVerts[1] = { { 1.0f, 0.0f } };
    wallLamp.uvVerts[2] = { { 1.0f, 1.0f } };
    wallLamp.uvVerts[3] = { { 0.0f, 1.0f } };
    wallLamp.material = maskedMat;
    wallLamp.meanEmiss = 0.21f;

    const float fillPos0[3] = { 47.0f, 2.8f, 2.9f };
    const float fillCol0[3] = { 0.75f, 0.70f, 0.60f };
    const float fillPos1[3] = { 53.0f, 2.8f, 2.8f };
    const float fillCol1[3] = { 0.65f, 0.70f, 0.80f };
    return CheckQr(qrUploadTexturedAreaLight(instance, &wallLamp), "upload scenario 19 masked wall DTAL") &&
           UploadSpherical(instance, 19002ull, fillPos0, fillCol0, 0.16f) &&
           UploadSpherical(instance, 19003ull, fillPos1, fillCol1, 0.16f);
}

bool VerifyScenario19RestirParityCase(SmokeHarness &h, QrMaterial maskedMat, const float eye[3],
                                     float fixedAlbedo, QrBool32 denoiserEnabled, const char *label)
{
    auto uploadBay = [&](uint32_t) -> bool {
        return UploadScenario19BayAndWallDtal(h.Instance(), h.WhiteMat(), maskedMat);
    };

    QrDrawFrameIlluminationParams illumOff = MakeW36FullStackIllum(h, 1u);
    illumOff.fixedAlbedo = fixedAlbedo;
    illumOff.denoiserEnabled = denoiserEnabled;
    illumOff.restirEnabled = QR_FALSE;
    illumOff.restirCandidates = 4u;

    QrDrawFrameIlluminationParams illumOn = illumOff;
    illumOn.restirEnabled = QR_TRUE;

    h.SetSuppressAutoEyeJitter(true);
    Rgba16fImage imgOff, imgOn;
    const bool ok = h.RunFramesAndCapture(12u, eye, &illumOff, kWidth, kHeight, false, uploadBay, imgOff) &&
                    h.RunFramesAndCapture(12u, eye, &illumOn, kWidth, kHeight, false, uploadBay, imgOn);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const RoiStats wallOffL = AnalyzeRoi(imgOff, 240u, 125u, 286u, 230u);
    const RoiStats wallOnL = AnalyzeRoi(imgOn, 240u, 125u, 286u, 230u);
    const RoiStats wallOffR = AnalyzeRoi(imgOff, 354u, 125u, 400u, 230u);
    const RoiStats wallOnR = AnalyzeRoi(imgOn, 354u, 125u, 400u, 230u);
    const RoiStats floorOff = AnalyzeRoi(imgOff, 270u, 300u, 370u, 348u);
    const RoiStats floorOn = AnalyzeRoi(imgOn, 270u, 300u, 370u, 348u);

    const double wallOffLum = 0.5 * (wallOffL.meanLum + wallOffR.meanLum);
    const double wallOnLum = 0.5 * (wallOnL.meanLum + wallOnR.meanLum);
    const double wallRelErr = std::fabs(wallOnLum - wallOffLum) / std::max(wallOffLum, 0.02);
    const double floorRelErr = std::fabs(floorOn.meanLum - floorOff.meanLum) / std::max(floorOff.meanLum, 0.02);
    const double maxWallImp = std::max(wallOnL.maxImpulseRatio, wallOnR.maxImpulseRatio);
    const double maxOffWallImp = std::max(wallOffL.maxImpulseRatio, wallOffR.maxImpulseRatio);

    std::printf(
        "Scenario 19 [%s]: wallLum=%.4f->%.4f (err=%.3f) wallImp=%.2f->%.2f | "
        "floorLum=%.4f->%.4f (err=%.3f) floorImp=%.2f->%.2f\n",
        label, wallOffLum, wallOnLum, wallRelErr, maxOffWallImp, maxWallImp,
        floorOff.meanLum, floorOn.meanLum, floorRelErr,
        floorOff.maxImpulseRatio, floorOn.maxImpulseRatio);

    const double wallImpLimit = (denoiserEnabled != QR_FALSE) ? std::max(maxOffWallImp * 1.35, 1.35) : 1.95;
    return Require(wallOnL.nonFiniteCount == 0u && wallOnR.nonFiniteCount == 0u && floorOn.nonFiniteCount == 0u,
                   "Scenario 19 finite wall and floor output") &&
           Require(floorOff.meanLum > 0.015 && floorOn.meanLum > 0.015,
                   "Scenario 19 floor lit cleanly by masked DTAL") &&
           Require(wallRelErr < 0.14 && floorRelErr < 0.14,
                   "Scenario 19 ReSTIR vs NEE preserves unbiased energy on wall halo and floor (no alpha^2 darkening)") &&
           Require(maxWallImp <= wallImpLimit,
                   "Scenario 19 eliminates circular wall DTAL halo noise around vertical wall lamp");
}

bool UploadScenario19OccludedCornerLights(QrInstance instance, QrMaterial whiteMat, bool includeTraps)
{
    if (includeTraps)
    {
        for (uint32_t i = 0u; i < 3u; i++)
        {
            QrTexturedAreaLightUploadInfo trapLamp = {};
            trapLamp.uniqueID = 19201ull + i;
            trapLamp.color = { { 28.0f, 23.0f, 10.0f } };
            trapLamp.A = { { 0.70f, 0.0f, 0.0f } };
            trapLamp.B = { { 0.0f, 0.60f, 0.0f } };
            trapLamp.C = { { 67.4f, 5.2f + 0.9f * float(i), 2.95f } };
            trapLamp.normal = { { 0.0f, 0.0f, -1.0f } };
            trapLamp.area = 0.42f;
            trapLamp.numVerts = 4;
            trapLamp.uvVerts[0] = { { 0.0f, 0.0f } };
            trapLamp.uvVerts[1] = { { 1.0f, 0.0f } };
            trapLamp.uvVerts[2] = { { 1.0f, 1.0f } };
            trapLamp.uvVerts[3] = { { 0.0f, 1.0f } };
            trapLamp.material = whiteMat;
            trapLamp.meanEmiss = 1.0f;
            if (!CheckQr(qrUploadTexturedAreaLight(instance, &trapLamp), "upload scenario 19 alcove trap DTAL"))
            {
                return false;
            }
        }
    }

    const float visPos0[3] = { 72.2f, 3.0f, 2.6f };
    const float visPos1[3] = { 74.0f, 4.2f, 2.3f };
    const float visCol[3] = { 3.2f, 3.0f, 2.7f };
    if (!UploadSpherical(instance, 19204ull, visPos0, visCol, 0.20f) ||
        !UploadSpherical(instance, 19205ull, visPos1, visCol, 0.20f))
    {
        return false;
    }

    const float dimCol[3] = { 0.06f, 0.06f, 0.06f };
    for (uint32_t i = 0u; i < 36u; i++)
    {
        const uint32_t gridCol = i % 8u;
        const uint32_t gridRow = i / 8u;
        const float dimPos[3] = {
            65.0f + 1.4f * float(gridCol),
            0.2f + 0.8f * float(gridRow),
            3.25f,
        };
        if (!UploadSpherical(instance, 19210ull + i, dimPos, dimCol, 0.10f))
        {
            return false;
        }
    }
    return true;
}

bool UploadScenario19OccludedCornerScene(QrInstance instance, QrMaterial whiteMat, bool includeTraps)
{
    constexpr uint64_t kDynBase = 0x4000000000019200ull;
    const std::array<QuadSpec, 8> roomQuads = { {
        { whiteMat, QR_NO_MATERIAL, kDynBase + 0ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 64.0f, -1.0f, 0.0f }, { 76.0f, -1.0f, 0.0f }, { 76.0f, 8.2f, 0.0f }, { 64.0f, 8.2f, 0.0f } },
          { 0.0f, 0.0f, 1.0f }, { 0.55f, 0.53f, 0.50f }, 0.78f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 1ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 64.0f, 8.2f, 3.6f }, { 76.0f, 8.2f, 3.6f }, { 76.0f, -1.0f, 3.6f }, { 64.0f, -1.0f, 3.6f } },
          { 0.0f, 0.0f, -1.0f }, { 0.50f, 0.50f, 0.52f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 2ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 64.0f, 7.95f, 0.0f }, { 76.0f, 7.95f, 0.0f }, { 76.0f, 7.95f, 3.6f }, { 64.0f, 7.95f, 3.6f } },
          { 0.0f, -1.0f, 0.0f }, { 0.56f, 0.52f, 0.48f }, 0.76f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 3ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 64.0f, -1.0f, 0.0f }, { 64.0f, 8.2f, 0.0f }, { 64.0f, 8.2f, 3.6f }, { 64.0f, -1.0f, 3.6f } },
          { 1.0f, 0.0f, 0.0f }, { 0.48f, 0.48f, 0.48f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 4ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 76.0f, 8.2f, 0.0f }, { 76.0f, -1.0f, 0.0f }, { 76.0f, -1.0f, 3.6f }, { 76.0f, 8.2f, 3.6f } },
          { -1.0f, 0.0f, 0.0f }, { 0.48f, 0.48f, 0.48f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 5ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.7f, 4.4f, 0.0f }, { 69.35f, 4.4f, 0.0f }, { 69.35f, 4.4f, 3.6f }, { 68.7f, 4.4f, 3.6f } },
          { 0.0f, -1.0f, 0.0f }, { 0.52f, 0.50f, 0.46f }, 0.78f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 6ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 69.35f, 4.4f, 0.0f }, { 69.35f, 7.95f, 0.0f }, { 69.35f, 7.95f, 3.6f }, { 69.35f, 4.4f, 3.6f } },
          { 1.0f, 0.0f, 0.0f }, { 0.52f, 0.50f, 0.46f }, 0.78f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, kDynBase + 7ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 68.7f, 7.95f, 0.0f }, { 68.7f, 4.4f, 0.0f }, { 68.7f, 4.4f, 3.6f }, { 68.7f, 7.95f, 3.6f } },
          { -1.0f, 0.0f, 0.0f }, { 0.52f, 0.50f, 0.46f }, 0.78f, 0.0f, 0.0f, 0.0f },
    } };
    for (QuadSpec q : roomQuads)
    {
        q.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        if (!UploadQuad(instance, q))
        {
            return false;
        }
    }
    return UploadScenario19OccludedCornerLights(instance, whiteMat, includeTraps);
}

struct CornerRoiMetric
{
    RoiStats stats;
    double   lapRms = 0.0;
};

void CaptureCornerRoiMetric(SmokeHarness &h,
                            const QrDrawFrameIlluminationParams &illum,
                            bool includeTraps,
                            uint32_t frameCount,
                            CornerRoiMetric &outMetric,
                            bool &ioOk)
{
    if (!ioOk)
    {
        return;
    }
    const float cornerEye[3] = { 70.0f, 1.2f, 1.50f };
    auto uploadCorner = [&](uint32_t) -> bool {
        return UploadScenario19OccludedCornerScene(h.Instance(), h.WhiteMat(), includeTraps);
    };
    Rgba16fImage img;
    if (!h.RunFramesAndCapture(frameCount, cornerEye, &illum, kWidth, kHeight, false, uploadCorner, img))
    {
        ioOk = false;
        return;
    }
    outMetric.stats = AnalyzeRoi(img, 340u, 140u, 450u, 235u);
    outMetric.lapRms = ComputeRoiLaplacianRms(img, 340u, 140u, 450u, 235u);
}

bool VerifyScenario19OccludedCornerScaling(SmokeHarness &h)
{
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = 0.5f;
    illum.giBounceRays = 0.0f;
    illum.denoiserEnabled = QR_FALSE;
    illum.restirEnabled = QR_FALSE;
    illum.restirCandidates = 4u;

    CornerRoiMetric neeRaw, r1Raw, r4Raw, r4NoTrapsRaw, r8Raw, r64Raw, r64NoTrapsRaw, neeDen, r64Den, r64Tex;
    bool ok = true;
    h.SetSuppressAutoEyeJitter(true);
    CaptureCornerRoiMetric(h, illum, true, 12u, neeRaw, ok);

    illum.restirEnabled = QR_TRUE;
    illum.restirCandidates = 1u;
    CaptureCornerRoiMetric(h, illum, true, 12u, r1Raw, ok);

    illum.restirCandidates = 4u;
    CaptureCornerRoiMetric(h, illum, true, 12u, r4Raw, ok);
    CaptureCornerRoiMetric(h, illum, false, 12u, r4NoTrapsRaw, ok);

    illum.restirCandidates = 8u;
    CaptureCornerRoiMetric(h, illum, true, 12u, r8Raw, ok);

    illum.restirCandidates = 64u;
    CaptureCornerRoiMetric(h, illum, true, 12u, r64Raw, ok);
    CaptureCornerRoiMetric(h, illum, false, 12u, r64NoTrapsRaw, ok);

    illum.giBounceRays = 1.0f;
    illum.denoiserEnabled = QR_TRUE;
    illum.restirEnabled = QR_FALSE;
    CaptureCornerRoiMetric(h, illum, true, 12u, neeDen, ok);

    illum.restirEnabled = QR_TRUE;
    illum.restirCandidates = 64u;
    CaptureCornerRoiMetric(h, illum, true, 12u, r64Den, ok);

    illum.fixedAlbedo = 0.0f;
    CaptureCornerRoiMetric(h, illum, true, 12u, r64Tex, ok);
    h.SetSuppressAutoEyeJitter(false);
    if (!ok)
    {
        return false;
    }

    const double baseRawLum = std::max(neeRaw.stats.meanLum, 0.02);
    const double err1Raw = std::fabs(r1Raw.stats.meanLum - neeRaw.stats.meanLum) / baseRawLum;
    const double err4Raw = std::fabs(r4Raw.stats.meanLum - neeRaw.stats.meanLum) / baseRawLum;
    const double err8Raw = std::fabs(r8Raw.stats.meanLum - neeRaw.stats.meanLum) / baseRawLum;
    const double err64Raw = std::fabs(r64Raw.stats.meanLum - neeRaw.stats.meanLum) / baseRawLum;
    const double err64Den = std::fabs(r64Den.stats.meanLum - neeDen.stats.meanLum) / std::max(neeDen.stats.meanLum, 0.02);
    const double maxLumErr = std::max({ err1Raw, err4Raw, err8Raw, err64Raw, err64Den });
    const uint32_t nonFiniteTotal =
        r1Raw.stats.nonFiniteCount + r4Raw.stats.nonFiniteCount + r4NoTrapsRaw.stats.nonFiniteCount +
        r8Raw.stats.nonFiniteCount + r64Raw.stats.nonFiniteCount + r64NoTrapsRaw.stats.nonFiniteCount +
        r64Den.stats.nonFiniteCount + r64Tex.stats.nonFiniteCount;

    std::printf("Scenario 19 [corner_raw_direct]: nee=%.4f (lap=%.4f imp=%.2f) | "
                "M=1 lum=%.4f (lap=%.4f) | "
                "M=4 lum=%.4f (err=%.3f lap=%.4f noTraps=%.4f imp=%.2f) | "
                "M=8 lum=%.4f (lap=%.4f) -> "
                "M=64 lum=%.4f (err=%.3f lap=%.4f noTraps=%.4f imp=%.2f)\n",
                neeRaw.stats.meanLum, neeRaw.lapRms, neeRaw.stats.maxImpulseRatio,
                r1Raw.stats.meanLum, r1Raw.lapRms,
                r4Raw.stats.meanLum, err4Raw, r4Raw.lapRms, r4NoTrapsRaw.lapRms, r4Raw.stats.maxImpulseRatio,
                r8Raw.stats.meanLum, r8Raw.lapRms,
                r64Raw.stats.meanLum, err64Raw, r64Raw.lapRms, r64NoTrapsRaw.lapRms, r64Raw.stats.maxImpulseRatio);
    std::printf("Scenario 19 [corner_den]: grey64=%.4f (nee=%.4f err=%.3f imp=%.2f) | tex64=%.4f imp=%.2f\n",
                r64Den.stats.meanLum, neeDen.stats.meanLum, err64Den, r64Den.stats.maxImpulseRatio,
                r64Tex.stats.meanLum, r64Tex.stats.maxImpulseRatio);

    return Require(nonFiniteTotal == 0u,
                   "Scenario 19 occluded corner outputs remain finite") &&
           Require(neeRaw.stats.meanLum > 0.03 && maxLumErr < 0.12,
                   "Scenario 19 occluded corner preserves unbiased NEE luminance (no corner darkening)") &&
           Require(r4Raw.lapRms <= r4NoTrapsRaw.lapRms * 1.40 &&
                       r64Raw.lapRms <= r64NoTrapsRaw.lapRms * 1.40,
                   "Scenario 19 Point-1 O(1) 1-ray culling suppresses occluded traps near trap-free baseline at M=4 and M=64") &&
           Require(r64Raw.lapRms <= r4Raw.lapRms * 1.05 + 0.0005 &&
                       r64NoTrapsRaw.lapRms <= r4NoTrapsRaw.lapRms * 1.02 + 0.0003,
                   "Scenario 19 Point-2 confidence decoupling keeps M=64 at least as clean as M=4 with and without traps") &&
           Require(r64Raw.lapRms <= r1Raw.lapRms && r8Raw.lapRms <= r1Raw.lapRms * 1.02,
                   "Scenario 19 Point-2 noise decreases monotonically from M=1 to M=8 and M=64") &&
           Require(r64Raw.lapRms < 0.0100 && r64Raw.lapRms < neeRaw.lapRms * 0.10 &&
                       r64Raw.stats.maxImpulseRatio < 1.35,
                   "Scenario 19 Point-2 1-ray M=64 cuts corner noise well below old uncoupled baseline and NEE") &&
           Require(r64Den.stats.maxImpulseRatio < 1.45 && r64Tex.stats.maxImpulseRatio < 1.65,
                   "Scenario 19 denoised M=64 corner remains smooth in grey and textured views");
}

bool RunScenario19WallDtalRestirNoHaloAndMotionStability(SmokeHarness &h)
{
    QrMaterial maskedMat = QR_NO_MATERIAL;
    if (!CreateScenario19MaskedLampMaterial(h.Instance(), maskedMat))
    {
        return false;
    }

    const float eye[3] = { 50.0f, 3.2f, 1.50f };
    bool ok = VerifyScenario19RestirParityCase(h, maskedMat, eye, 0.0f, QR_FALSE, "tex_raw") &&
              VerifyScenario19RestirParityCase(h, maskedMat, eye, 0.5f, QR_TRUE, "grey_denoised") &&
              VerifyScenario19RestirParityCase(h, maskedMat, eye, 0.0f, QR_TRUE, "tex_denoised");

    auto uploadBay = [&](uint32_t) -> bool {
        return UploadScenario19BayAndWallDtal(h.Instance(), h.WhiteMat(), maskedMat);
    };
    QrDrawFrameIlluminationParams illumMove = MakeW36FullStackIllum(h, 1u);
    illumMove.fixedAlbedo = 0.5f;
    illumMove.denoiserEnabled = QR_TRUE;
    illumMove.restirEnabled = QR_TRUE;
    illumMove.restirCandidates = 4u;

    h.SetSuppressAutoEyeJitter(true);
    h.StartLinearEyeMotionY(0.035f);
    Rgba16fImage m0, m1, m2;
    const bool moveOk =
        ok &&
        h.RunFramesAndCapture(6u, eye, &illumMove, kWidth, kHeight, false, uploadBay, m0) &&
        h.RunFramesAndCapture(1u, eye, &illumMove, kWidth, kHeight, false, uploadBay, m1) &&
        h.RunFramesAndCapture(1u, eye, &illumMove, kWidth, kHeight, false, uploadBay, m2);
    h.StopLinearEyeMotionY();
    h.SetSuppressAutoEyeJitter(false);

    qrDestroyMaterial(h.Instance(), maskedMat);
    if (!moveOk)
    {
        return false;
    }

    const RoiStats moveWallL = AnalyzeRoi(m2, 235u, 125u, 280u, 230u);
    const RoiStats moveWallR = AnalyzeRoi(m2, 360u, 125u, 405u, 230u);
    const TemporalDiffStats diffL01 = AnalyzeTemporalDiffRoi(m0, m1, 235u, 125u, 280u, 230u);
    const TemporalDiffStats diffL12 = AnalyzeTemporalDiffRoi(m1, m2, 235u, 125u, 280u, 230u);
    const TemporalDiffStats diffR01 = AnalyzeTemporalDiffRoi(m0, m1, 360u, 125u, 405u, 230u);
    const TemporalDiffStats diffR12 = AnalyzeTemporalDiffRoi(m1, m2, 360u, 125u, 405u, 230u);
    const double maxMeanDiff = std::max({ diffL01.meanAbsLumDiff, diffL12.meanAbsLumDiff,
                                          diffR01.meanAbsLumDiff, diffR12.meanAbsLumDiff });
    const double maxMoveImp = std::max(moveWallL.maxImpulseRatio, moveWallR.maxImpulseRatio);

    std::printf(
        "Scenario 19 [grey_motion]: maxMeanDiff=%.4f imp=%.2f\n",
        maxMeanDiff, maxMoveImp);

    return Require(maxMeanDiff < 0.025 && maxMoveImp < 1.35,
                   "Scenario 19 camera motion stays free of wall-lamp denoiser boiling") &&
           VerifyScenario19OccludedCornerScaling(h) &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 19 zero Vulkan/NVRHI validation errors");
}

bool CreateScenario22BrickMaterial(QrInstance instance, QrMaterial *outMat)
{
    constexpr uint32_t kTexSize = 64u;
    const size_t pxCount = size_t(kTexSize) * kTexSize;
    std::vector<uint8_t> albedo(pxCount * 4u, 255u);
    std::vector<uint8_t> rme(pxCount * 4u, 255u);
    std::vector<uint8_t> normal(pxCount * 4u, 255u);

    for (uint32_t y = 0u; y < kTexSize; y++)
    {
        const uint32_t rowInBrick = y % 16u;
        const bool isMortar = (rowInBrick < 3u);
        const uint8_t hByte = isMortar ? 20u : 245u;
        const uint8_t nyByte = (rowInBrick == 3u) ? 175u : ((rowInBrick == 15u) ? 80u : 128u);
        for (uint32_t x = 0u; x < kTexSize; x++)
        {
            const size_t i = (size_t(y) * kTexSize + x) * 4u;
            // Dark warm brick (sRGB ~(104, 80, 65) -> linear ~(0.14, 0.08, 0.05)).
            albedo[i + 0u] = isMortar ? 78u : 104u;
            albedo[i + 1u] = isMortar ? 62u : 80u;
            albedo[i + 2u] = isMortar ? 52u : 65u;
            albedo[i + 3u] = 255u;

            // Left half glossy (r=0.20), right half matte (r=0.82), non-metallic.
            rme[i + 0u] = (x < kTexSize / 2u) ? 51u : 209u;
            rme[i + 1u] = 0u;
            rme[i + 2u] = 0u;
            rme[i + 3u] = 255u;

            normal[i + 0u] = 128u;
            normal[i + 1u] = nyByte;
            normal[i + 2u] = 255u;
            normal[i + 3u] = hByte;
        }
    }

    QrMaterialCreateInfo info = {};
    info.size = { kTexSize, kTexSize };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    info.textures.pDataNormal = normal.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    return CheckQr(qrCreateMaterial(instance, &info, outMat), "create Scenario 22 PBR brick material");
}

bool UploadScenario22WallAndLights(QrInstance instance, QrMaterial brickMat, QrMaterial whiteMat)
{
    QrVertex verts[4] = {};
    const float coords[4][3] = {
        { -3.15f, 7.49f, 0.05f },
        {  3.15f, 7.49f, 0.05f },
        {  3.15f, 7.49f, 3.35f },
        { -3.15f, 7.49f, 3.35f },
    };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 2.0f }, { 0.0f, 2.0f } };
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(coords[i], 3, verts[i].position);
        verts[i].normal[1] = -1.0f;
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = 0x4000000000022001ull;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    geom.layerColors[2] = { 1.0f, 1.0f, 0.06f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = brickMat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.geomMaterial.layerMaterials[2] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.80f;
    geom.defaultMetallicity = 0.0f;
    MakeIdentityTransform(geom.transform);

    QrTexturedAreaLightUploadInfo panel = {};
    panel.uniqueID = 22010ull;
    panel.color = { { 8.0f, 7.2f, 6.0f } };
    panel.A = { { 5.2f, 0.0f, 0.0f } };
    panel.B = { { 0.0f, 2.2f, 0.0f } };
    panel.C = { { -2.6f, 4.2f, 3.35f } };
    panel.normal = { { 0.0f, 0.0f, -1.0f } };
    panel.area = 5.2f * 2.2f;
    panel.numVerts = 4;
    panel.uvVerts[0] = { { 0.0f, 0.0f } };
    panel.uvVerts[1] = { { 1.0f, 0.0f } };
    panel.uvVerts[2] = { { 1.0f, 1.0f } };
    panel.uvVerts[3] = { { 0.0f, 1.0f } };
    panel.material = whiteMat;
    panel.meanEmiss = 1.0f;

    const float spLeft[3] = { -1.4f, 5.4f, 2.35f };
    const float spRight[3] = { 1.4f, 5.4f, 2.35f };
    const float spCol[3] = { 6.0f, 5.4f, 4.5f };
    return CheckQr(qrUploadGeometry(instance, &geom), "upload Scenario 22 PBR brick wall") &&
           CheckQr(qrUploadTexturedAreaLight(instance, &panel), "upload Scenario 22 DTAL panel") &&
           UploadSpherical(instance, 22011ull, spLeft, spCol, 0.30f) &&
           UploadSpherical(instance, 22012ull, spRight, spCol, 0.30f);
}

QrDrawFrameIlluminationParams MakeScenario22Wave3Illum(const SmokeHarness &h, float fixedAlbedo)
{
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.radianceCacheSplitEnabled = 1u;
    illum.finalGatherEnabled = 1u;
    illum.finalGatherQuality = 0u;
    illum.ssdoEnabled = 1u;
    illum.ssdoStrength = 1.0f;
    illum.ssdoRadius = 0.45f;
    illum.fixedAlbedo = fixedAlbedo;
    return illum;
}

double SrgbToLinear(double c)
{
    const double clamped = std::clamp(c, 0.0, 1.0);
    return (clamped <= 0.04045) ? (clamped / 12.92) : std::pow((clamped + 0.055) / 1.055, 2.4);
}

struct Scenario22Thresholds
{
    double minSpecRatioLin;
    double minRB;
    double maxMatteSpec;
    double maxGreyMatte;
};

bool VerifyScenario22StaticMetrics(const Rgba16fImage &imgTex,
                                   const Rgba16fImage &imgSpec,
                                   const Rgba16fImage &imgGrey,
                                   QrTonemapMode mode,
                                   const char *label)
{
    const RoiStats texGloss = AnalyzeRoi(imgTex, 180u, 75u, 290u, 175u);
    const RoiStats texMatte = AnalyzeRoi(imgTex, 350u, 75u, 460u, 175u);
    const RoiStats specGloss = AnalyzeRoi(imgSpec, 180u, 75u, 290u, 175u);
    const RoiStats specMatte = AnalyzeRoi(imgSpec, 350u, 75u, 460u, 175u);
    const RoiStats greyGloss = AnalyzeRoi(imgGrey, 180u, 75u, 290u, 175u);
    const RoiStats greyMatte = AnalyzeRoi(imgGrey, 350u, 75u, 460u, 175u);

    const double specGlossLin = SrgbToLinear(specGloss.meanLum);
    const double specMatteLin = SrgbToLinear(specMatte.meanLum);
    const double texMatteLin = SrgbToLinear(texMatte.meanLum);
    const double specRatioLin = specGlossLin / std::max(specMatteLin, 1e-6);
    const double matteSpecShare = specMatteLin / std::max(texMatteLin, 1e-6);
    const double matteRB = texMatte.meanR / std::max(texMatte.meanB, 1e-6);
    const Scenario22Thresholds thr = (mode == QR_TONEMAP_MODE_SDR)
        ? Scenario22Thresholds{ 3.0, 1.50, 0.05, 0.72 }
        : Scenario22Thresholds{ 3.5, 1.40, 0.05, 0.78 };

    std::printf(
        "Scenario 22 [%s]: texG=%.3f texM=%.3f specG=%.3f specM=%.3f (specLinRatio=%.2fx matteSpecShare=%.3f) matteRB=%.2f greyG=%.3f greyM=%.3f\n",
        label, texGloss.meanLum, texMatte.meanLum, specGloss.meanLum, specMatte.meanLum,
        specRatioLin, matteSpecShare, matteRB, greyGloss.meanLum, greyMatte.meanLum);

    const std::string msgDamp = std::string("Scenario 22 ") + label + " glossy highlight crisp while matte dielectric fades plastic coat";
    const std::string msgSep = std::string("Scenario 22 ") + label + " gloss map separates glossy vs matte";
    const std::string msgChroma = std::string("Scenario 22 ") + label + " dark brick preserves warm chroma (no white wash)";
    const std::string msgGrey = std::string("Scenario 22 ") + label + " grey mode stays neutral without white wash";
    return Require(specGloss.meanLum > 0.15 && specMatte.meanLum < thr.maxMatteSpec, msgDamp.c_str()) &&
           Require(specRatioLin >= thr.minSpecRatioLin && texGloss.meanLum > texMatte.meanLum, msgSep.c_str()) &&
           Require(matteSpecShare < 0.12 && matteRB > thr.minRB, msgChroma.c_str()) &&
           Require(greyMatte.meanLum < thr.maxGreyMatte && greyGloss.meanLum > greyMatte.meanLum, msgGrey.c_str());
}

bool VerifyScenario22Motion(SmokeHarness &h,
                            const float eye[3],
                            const QrDrawFrameIlluminationParams &illumTex,
                            QrMaterial brickMat,
                            const char *label)
{
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario22WallAndLights(h.Instance(), brickMat, h.WhiteMat());
    };
    h.SetSuppressAutoEyeJitter(true);
    h.StartLinearEyeMotionY(0.03f);
    Rgba16fImage m0, m1, m2;
    const bool mOk =
        h.RunFramesAndCapture(6u, eye, &illumTex, kWidth, kHeight, false, upload, m0) &&
        h.RunFramesAndCapture(1u, eye, &illumTex, kWidth, kHeight, false, upload, m1) &&
        h.RunFramesAndCapture(1u, eye, &illumTex, kWidth, kHeight, false, upload, m2);
    h.StopLinearEyeMotionY();
    h.SetSuppressAutoEyeJitter(false);
    if (!mOk)
    {
        return false;
    }
    const TemporalDiffStats d01 = AnalyzeTemporalDiffRoi(m0, m1, 180u, 75u, 460u, 175u);
    const TemporalDiffStats d12 = AnalyzeTemporalDiffRoi(m1, m2, 180u, 75u, 460u, 175u);
    const RoiStats mvM = AnalyzeRoi(m2, 350u, 75u, 460u, 175u);
    const double maxDiff = std::max(d01.meanAbsLumDiff, d12.meanAbsLumDiff);
    std::printf("Scenario 22 [%s motion]: maxMeanDiff=%.4f imp=%.2f\n",
                label, maxDiff, mvM.maxImpulseRatio);
    const std::string msgMotion = std::string("Scenario 22 ") + label + " motion stability clean";
    return Require(maxDiff < 0.03 && mvM.maxImpulseRatio < 1.50, msgMotion.c_str());
}

bool CheckScenario22Mode(SmokeHarness &h, QrMaterial brickMat, QrTonemapMode mode,
                         const char *label, bool checkMotion)
{
    const float eye[3] = { 0.0f, 3.2f, 1.5f };
    const QrDrawFrameIlluminationParams illumTex = MakeScenario22Wave3Illum(h, 0.0f);
    const QrDrawFrameIlluminationParams illumGrey = MakeScenario22Wave3Illum(h, 0.5f);

    auto upload = [&](uint32_t) -> bool {
        return UploadScenario22WallAndLights(h.Instance(), brickMat, h.WhiteMat());
    };

    h.SetTonemapMode(mode);
    h.SetDebugDrawFlags(0u);
    Rgba16fImage imgTex;
    Rgba16fImage imgSpec;
    Rgba16fImage imgGrey;
    bool ok = h.RunFramesAndCapture(8u, eye, &illumTex, kWidth, kHeight, true, upload, imgTex);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_SPECULAR_BIT);
    ok = ok && h.RunFramesAndCapture(8u, eye, &illumTex, kWidth, kHeight, false, upload, imgSpec);
    h.SetDebugDrawFlags(0u);
    ok = ok && h.RunFramesAndCapture(8u, eye, &illumGrey, kWidth, kHeight, false, upload, imgGrey);
    if (!ok)
    {
        return false;
    }

    bool passed = VerifyScenario22StaticMetrics(imgTex, imgSpec, imgGrey, mode, label);
    if (passed && checkMotion)
    {
        passed = VerifyScenario22Motion(h, eye, illumTex, brickMat, label);
    }
    return passed;
}

bool RunScenario22PbrRoughGlossNoPlasticWashSdrAndAgx(SmokeHarness &h)
{
    QrMaterial brickMat = QR_NO_MATERIAL;
    if (!CreateScenario22BrickMaterial(h.Instance(), &brickMat))
    {
        return false;
    }
    const bool sdrOk = CheckScenario22Mode(h, brickMat, QR_TONEMAP_MODE_SDR, "SDR", true);
    const bool agxOk = CheckScenario22Mode(h, brickMat, QR_TONEMAP_MODE_AGX, "AgX", true);
    const bool ok = sdrOk && agxOk;
    h.SetDebugDrawFlags(0u);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    qrDestroyMaterial(h.Instance(), brickMat);
    return ok && Require(h.ValidationErrors() == 0u,
                         "Scenario 22 zero Vulkan/NVRHI validation errors");
}

QrMaterial CreateTestRmeMaterial(QrInstance instance, uint8_t emissiveByte)
{
    std::vector<uint8_t> albedo(16u * 4u, 200u);
    std::vector<uint8_t> rme(16u * 4u, 0u);
    for (size_t i = 0u; i < 16u; i++)
    {
        albedo[i * 4u + 3u] = 255u;
        rme[i * 4u + 0u] = 210u;
        rme[i * 4u + 1u] = 0u;
        rme[i * 4u + 2u] = emissiveByte;
        rme[i * 4u + 3u] = 255u;
    }
    QrMaterialCreateInfo info = {};
    info.size = { 4, 4 };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    QrMaterial mat = QR_NO_MATERIAL;
    return CheckQr(qrCreateMaterial(instance, &info, &mat), "create test RME material") ? mat : QR_NO_MATERIAL;
}

bool UploadScenario23RayOnlyRoom(QrInstance instance, QrMaterial zeroRmeMat, QrMaterial emisRmeMat)
{
    const uint32_t flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
    const QuadSpec backWall = {
        zeroRmeMat, QR_NO_MATERIAL, 0x4000000000022001ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
        { { -3.15f, 7.45f, 0.0f }, { 3.15f, 7.45f, 0.0f }, { 3.15f, 7.45f, 3.35f }, { -3.15f, 7.45f, 3.35f } },
        { 0.0f, -1.0f, 0.0f }, { 0.7f, 0.7f, 0.7f }, 0.85f, 0.0f, 0.0f, 0.0f, QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec leftWall = {
        zeroRmeMat, QR_NO_MATERIAL, 0x4000000000022002ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
        { { -3.15f, -0.45f, 0.0f }, { -3.15f, 7.45f, 0.0f }, { -3.15f, 7.45f, 3.35f }, { -3.15f, -0.45f, 3.35f } },
        { 1.0f, 0.0f, 0.0f }, { 0.7f, 0.7f, 0.7f }, 0.85f, 0.0f, 0.0f, 0.0f, QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec rightWall = {
        zeroRmeMat, QR_NO_MATERIAL, 0x4000000000022003ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
        { { 3.15f, 7.45f, 0.0f }, { 3.15f, -0.45f, 0.0f }, { 3.15f, -0.45f, 3.35f }, { 3.15f, 7.45f, 3.35f } },
        { -1.0f, 0.0f, 0.0f }, { 0.7f, 0.7f, 0.7f }, 0.85f, 0.0f, 0.0f, 0.0f, QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec floorQuad = {
        zeroRmeMat, QR_NO_MATERIAL, 0x4000000000022004ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
        { { -3.15f, -0.45f, 0.02f }, { 3.15f, -0.45f, 0.02f }, { 3.15f, 7.45f, 0.02f }, { -3.15f, 7.45f, 0.02f } },
        { 0.0f, 0.0f, 1.0f }, { 0.7f, 0.7f, 0.7f }, 0.85f, 0.0f, 0.0f, 0.0f, QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const QuadSpec emisStrip = {
        emisRmeMat, QR_NO_MATERIAL, 0x4000000000022005ull,
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
        { { -0.25f, 7.40f, 1.8f }, { 0.25f, 7.40f, 1.8f }, { 0.25f, 7.40f, 2.2f }, { -0.25f, 7.40f, 2.2f } },
        { 0.0f, -1.0f, 0.0f }, { 1.0f, 0.8f, 0.6f }, 0.85f, 0.0f, 0.0f, 0.0f, QR_GEOMETRY_TYPE_DYNAMIC,
    };
    const float lightPos[3] = { 0.0f, 3.5f, 2.5f };
    const float lightCol[3] = { 6.0f, 5.5f, 5.0f };
    return UploadQuad(instance, backWall) && UploadQuad(instance, leftWall) &&
           UploadQuad(instance, rightWall) && UploadQuad(instance, floorQuad) &&
           UploadQuad(instance, emisStrip) &&
           UploadSpherical(instance, 22001ull, lightPos, lightCol, 0.2f);
}

bool RunScenario23RayOnlyNonEmissiveWrcCache(SmokeHarness &h)
{
    const QrMaterial zeroRmeMat = CreateTestRmeMaterial(h.Instance(), 0u);
    const QrMaterial emisRmeMat = CreateTestRmeMaterial(h.Instance(), 200u);
    if (zeroRmeMat == QR_NO_MATERIAL || emisRmeMat == QR_NO_MATERIAL)
    {
        return false;
    }

    const float eye[3] = { 0.0f, 0.4f, 1.75f };
    const QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario23RayOnlyRoom(h.Instance(), zeroRmeMat, emisRmeMat);
    };

    Rgba16fImage warmupImg;
    QrFrameStats stats = {};
    const bool ok = h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, upload, warmupImg) &&
                    h.CollectRayStats(eye, &illum, false, upload, stats);
    qrDestroyMaterial(h.Instance(), zeroRmeMat);
    qrDestroyMaterial(h.Instance(), emisRmeMat);
    if (!ok)
    {
        return false;
    }

    const uint32_t cacheHit = stats.raysPerCategory[6];
    const uint32_t cacheMiss = stats.raysPerCategory[7];
    const uint32_t cacheActive = stats.raysPerCategory[8];
    const uint32_t totalLookups = cacheHit + cacheMiss;
    const double hitRate = (totalLookups > 0u) ? (double(cacheHit) / double(totalLookups)) : 0.0;
    std::printf("Scenario 23 (non-emissive RAY_ONLY WRC): hit=%u miss=%u active=%u hitRate=%.3f\n",
                cacheHit, cacheMiss, cacheActive, hitRate);

    return Require(cacheHit > cacheMiss && hitRate > 0.60,
                   "Scenario 23 non-emissive RAY_ONLY walls keep WRC hit rate > 60%") &&
           Require(cacheActive > 0u,
                   "Scenario 23 non-emissive RAY_ONLY walls populate WRC cells") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 23 zero Vulkan/NVRHI validation errors");

}

bool UploadScenario30ClusterQuad(QrInstance instance, const QuadSpec &spec, uint32_t cluster)
{
    const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(spec.pts[i], 3, verts[i].position);
        std::copy_n(spec.normal, 3, verts[i].normal);
        verts[i].texCoord[0] = uvs[i][0];
        verts[i].texCoord[1] = uvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = cluster;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = spec.uniqueID;
    geom.flags = spec.flags;
    geom.geomType = spec.geomType;
    geom.passThroughType = spec.passThrough;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { spec.color[0], spec.color[1], spec.color[2], 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = spec.mat0;
    geom.defaultRoughness = spec.roughness;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "Scenario 30 upload cluster quad");
}

bool UploadScenario30Face(QrInstance instance, QrMaterial mat, uint64_t id,
                          uint32_t cluster, const float pts[4][3], const float n[3])
{
    QuadSpec q = {};
    q.mat0 = mat;
    q.uniqueID = id;
    q.passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    q.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(pts[i], 3, q.pts[i]);
    }
    std::copy_n(n, 3, q.normal);
    q.color[0] = 0.65f;
    q.color[1] = 0.65f;
    q.color[2] = 0.65f;
    q.roughness = 0.85f;
    return UploadScenario30ClusterQuad(instance, q, cluster);
}

bool UploadScenario30Box(QrInstance instance, QrMaterial mat, uint64_t idBase,
                         uint32_t cluster, const float lo[3], const float hi[3])
{
    const float nUp[3] = { 0.0f, 0.0f, 1.0f }, nDn[3] = { 0.0f, 0.0f, -1.0f };
    const float nR[3] = { 1.0f, 0.0f, 0.0f }, nL[3] = { -1.0f, 0.0f, 0.0f };
    const float nF[3] = { 0.0f, -1.0f, 0.0f }, nB[3] = { 0.0f, 1.0f, 0.0f };
    const float fS[4][3] = { { lo[0], lo[1], lo[2] }, { hi[0], lo[1], lo[2] },
                             { hi[0], lo[1], hi[2] }, { lo[0], lo[1], hi[2] } };
    const float bS[4][3] = { { hi[0], hi[1], lo[2] }, { lo[0], hi[1], lo[2] },
                             { lo[0], hi[1], hi[2] }, { hi[0], hi[1], hi[2] } };
    const float lS[4][3] = { { lo[0], hi[1], lo[2] }, { lo[0], lo[1], lo[2] },
                             { lo[0], lo[1], hi[2] }, { lo[0], hi[1], hi[2] } };
    const float rS[4][3] = { { hi[0], lo[1], lo[2] }, { hi[0], hi[1], lo[2] },
                             { hi[0], hi[1], hi[2] }, { hi[0], lo[1], hi[2] } };
    const float tS[4][3] = { { lo[0], lo[1], hi[2] }, { hi[0], lo[1], hi[2] },
                             { hi[0], hi[1], hi[2] }, { lo[0], hi[1], hi[2] } };
    const float dS[4][3] = { { lo[0], hi[1], lo[2] }, { hi[0], hi[1], lo[2] },
                             { hi[0], lo[1], lo[2] }, { lo[0], lo[1], lo[2] } };
    return UploadScenario30Face(instance, mat, idBase + 0u, cluster, fS, nF) &&
           UploadScenario30Face(instance, mat, idBase + 1u, cluster, bS, nB) &&
           UploadScenario30Face(instance, mat, idBase + 2u, cluster, lS, nL) &&
           UploadScenario30Face(instance, mat, idBase + 3u, cluster, rS, nR) &&
           UploadScenario30Face(instance, mat, idBase + 4u, cluster, tS, nUp) &&
           UploadScenario30Face(instance, mat, idBase + 5u, cluster, dS, nDn);
}

bool UploadScenario30XSlab(QrInstance instance, QrMaterial mat, uint64_t idBase,
                           uint32_t cluster, float x0, float x1)
{
    const float nUp[3] = { 0.0f, 0.0f, 1.0f }, nDn[3] = { 0.0f, 0.0f, -1.0f };
    const float nF[3] = { 0.0f, -1.0f, 0.0f }, nB[3] = { 0.0f, 1.0f, 0.0f };
    const float fl[4][3] = { { x0, -6.0f, 0.0f }, { x1, -6.0f, 0.0f },
                             { x1, 6.0f, 0.0f }, { x0, 6.0f, 0.0f } };
    const float ce[4][3] = { { x0, 6.0f, 4.0f }, { x1, 6.0f, 4.0f },
                             { x1, -6.0f, 4.0f }, { x0, -6.0f, 4.0f } };
    const float wB[4][3] = { { x0, 6.0f, 0.0f }, { x1, 6.0f, 0.0f },
                             { x1, 6.0f, 4.0f }, { x0, 6.0f, 4.0f } };
    const float wF[4][3] = { { x1, -6.0f, 0.0f }, { x0, -6.0f, 0.0f },
                             { x0, -6.0f, 4.0f }, { x1, -6.0f, 4.0f } };
    return UploadScenario30Face(instance, mat, idBase + 0u, cluster, fl, nUp) &&
           UploadScenario30Face(instance, mat, idBase + 1u, cluster, ce, nDn) &&
           UploadScenario30Face(instance, mat, idBase + 2u, cluster, wB, nF) &&
           UploadScenario30Face(instance, mat, idBase + 3u, cluster, wF, nB);
}

bool UploadScenario30PillarRoom(QrInstance instance, QrMaterial mat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 30 begin static geometries"))
    {
        return false;
    }
    const float nR[3] = { 1.0f, 0.0f, 0.0f }, nL[3] = { -1.0f, 0.0f, 0.0f };
    const float wR[4][3] = { { 6.0f, 6.0f, 0.0f }, { 6.0f, -6.0f, 0.0f },
                             { 6.0f, -6.0f, 4.0f }, { 6.0f, 6.0f, 4.0f } };
    const float wL[4][3] = { { -6.0f, -6.0f, 0.0f }, { -6.0f, 6.0f, 0.0f },
                             { -6.0f, 6.0f, 4.0f }, { -6.0f, -6.0f, 4.0f } };

    // Multi-cluster open room (e1m1 entrance topology): 4 disjoint X-slabs guarantee active
    // VisibilityChunkGraph chunks where pillar cluster 2 blocks rays between clusters 1 and 4.
    const float pillarLo[3] = { 0.6f, 0.2f, 0.0f }, pillarHi[3] = { 1.8f, 1.4f, 4.0f };
    const float platLo[3] = { -5.5f, 0.0f, 0.0f }, platHi[3] = { -2.5f, 3.0f, 0.8f };
    const bool ok = UploadScenario30XSlab(instance, mat, 30100ull, 1u, 1.8f, 6.0f) &&
                    UploadScenario30XSlab(instance, mat, 30110ull, 2u, 0.6f, 1.8f) &&
                    UploadScenario30XSlab(instance, mat, 30120ull, 4u, -2.5f, 0.6f) &&
                    UploadScenario30XSlab(instance, mat, 30130ull, 3u, -6.0f, -2.5f) &&
                    UploadScenario30Face(instance, mat, 30140ull, 1u, wR, nL) &&
                    UploadScenario30Face(instance, mat, 30141ull, 3u, wL, nR) &&
                    UploadScenario30Box(instance, mat, 30200ull, 2u, pillarLo, pillarHi) &&
                    UploadScenario30Box(instance, mat, 30300ull, 3u, platLo, platHi);
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 30 submit static geometries");
}

bool CellListContainsLight(QrInstance instance, const QrLightGridStats &stats,
                           const float pos[3], uint64_t targetUid)
{
    const float cs = (stats.cellSize[0] > 0.0f) ? stats.cellSize[0] : 2.0f;
    const uint32_t cx = uint32_t(std::clamp(int(std::floor((pos[0] - stats.origin[0].data[0]) / cs)), 0, 15));
    const uint32_t cy = uint32_t(std::clamp(int(std::floor((pos[1] - stats.origin[0].data[1]) / cs)), 0, 15));
    const uint32_t cz = uint32_t(std::clamp(int(std::floor((pos[2] - stats.origin[0].data[2]) / cs)), 0, 15));
    const uint32_t cell = (cz * 16u + cy) * 16u + cx;
    std::array<uint64_t, 128> ids = {};
    uint32_t count = 0u;
    if (!CheckQr(qrGetLightGridList(instance, cell, ids.data(), 128u, &count),
                 "Scenario 30 get light grid list"))
    {
        return false;
    }
    for (uint32_t i = 0u; i < count; i++)
    {
        if (ids[i] == targetUid)
        {
            return true;
        }
    }
    return false;
}

bool UploadScenario30Lights(QrInstance instance)
{
    static constexpr float kLampPos[3] = { 3.2f, -0.2f, 1.4f };
    static constexpr float kLampCol[3] = { 24.0f, 20.0f, 16.0f };
    static constexpr float kFillPos[3] = { -4.5f, -3.5f, 2.5f };
    static constexpr float kFillCol[3] = { 0.25f, 0.25f, 0.25f };
    return UploadSpherical(instance, 30001ull, kLampPos, kLampCol, 0.20f) &&
           UploadSpherical(instance, 30002ull, kFillPos, kFillCol, 0.15f);
}

bool VerifyScenario30FloorMonotonic(const Rgba16fImage &img, const char *label)
{
    // Unoccluded foreground floor strip (y ~ -1.2 m, in front of pillar y in [0.2, 1.4]):
    // samples four adjacent 2m LightGrid cells (x = +2.2, +0.8, -0.8, -2.2).
    const RoiStats r2 = AnalyzeRoi(img, 480u, 276u, 524u, 294u);
    const RoiStats r1 = AnalyzeRoi(img, 384u, 276u, 428u, 294u);
    const RoiStats r0 = AnalyzeRoi(img, 270u, 276u, 314u, 294u);
    const RoiStats rL = AnalyzeRoi(img, 172u, 276u, 216u, 294u);

    std::printf("Scenario 30 [%s]: x+2.2=%.4f x+0.8=%.4f x-0.8=%.4f x-2.2=%.4f\n",
                label, r2.meanLum, r1.meanLum, r0.meanLum, rL.meanLum);

    constexpr double kTol = 0.03;
    return Require(r2.meanLum > 0.15 && rL.meanLum > 0.02,
                   "Scenario 30 foreground floor must receive smooth illumination") &&
           Require(r1.meanLum + kTol >= r0.meanLum && r0.meanLum + kTol >= rL.meanLum &&
                       r2.meanLum + kTol >= r1.meanLum,
                   "Scenario 30 floor falloff across 2m cells must be monotonic with zero dark notch");
}

bool Scenario30AllCellsContainLamp(QrInstance instance,
                                  const QrLightGridStats &stats,
                                  uint64_t lampUid)
{
    const float cellXs[4] = { 2.5f, 0.5f, -1.5f, -3.5f };
    bool allCellsHaveLamp = stats.enabled != 0u && stats.sources == 2u;
    for (float cx : cellXs)
    {
        const float q[3] = { cx, -2.2f, 0.5f };
        allCellsHaveLamp = allCellsHaveLamp && CellListContainsLight(instance, stats, q, lampUid);
    }
    return allCellsHaveLamp;
}

bool RunScenario30MultiClusterPillarRoomSmoothLightGrid(SmokeHarness &h)
{
    constexpr uint64_t kUidLamp = 30001ull;
    QrDrawFrameIlluminationParams illum = h.MakeBaseIllum();
    illum.lightGridEnabled = 1u;
    illum.restirEnabled = QR_TRUE;
    illum.finalGatherEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeEnabled = 1u;

    h.ResetSkyAppearance();
    static constexpr float kEye[3] = { -0.4f, -5.6f, 1.45f };
    auto uploadLights = [&](uint32_t) -> bool { return UploadScenario30Lights(h.Instance()); };

    Rgba16fImage texImg;
    Rgba16fImage greyImg;
    Rgba16fImage movedGreyImg;
    QrLightGridStats stats = {};
    h.SetDebugDrawFlags(0u);
    h.StartLinearEyeMotionY(0.03f);
    bool ok = UploadScenario30PillarRoom(h.Instance(), h.WhiteMat()) &&
              h.RunFramesAndCapture(10u, kEye, &illum, kWidth, kHeight, false, uploadLights, texImg) &&
              CheckQr(qrGetLightGridStats(h.Instance(), &stats), "Scenario 30 grid stats");

    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ALBEDO_WHITE_BIT);
    ok = ok &&
         h.RunFramesAndCapture(6u, kEye, &illum, kWidth, kHeight, false, uploadLights, greyImg) &&
         h.RunFramesAndCapture(4u, kEye, &illum, kWidth, kHeight, false, uploadLights, movedGreyImg);
    h.StopLinearEyeMotionY();
    h.SetDebugDrawFlags(0u);

    const bool allCellsHaveLamp = ok && Scenario30AllCellsContainLamp(h.Instance(), stats, kUidLamp);

    ok = ok && h.RestoreScene();
    if (!ok)
    {
        return false;
    }

    std::printf("Scenario 30 (Multi-Cluster Pillar Room): sources=%u allCells=%d\n",
                stats.sources, int(allCellsHaveLamp));
    return Require(stats.enabled != 0u && stats.sources == 2u,
                   "Scenario 30 LightGrid must keep all open-room lights without chunk pruning") &&
           Require(allCellsHaveLamp,
                   "Scenario 30 every 2m foreground floor cell must contain the right lamp") &&
           VerifyScenario30FloorMonotonic(texImg, "textured") &&
           VerifyScenario30FloorMonotonic(greyImg, "grey-static") &&
           VerifyScenario30FloorMonotonic(movedGreyImg, "grey-motion") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 30 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario31Quad(QrInstance instance, const QuadSpec &spec,
                          QrGeometryPrimaryVisibilityType visType, uint32_t cluster)
{
    const float uvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        std::copy_n(spec.pts[i], 3, verts[i].position);
        std::copy_n(spec.normal, 3, verts[i].normal);
        std::copy_n(uvs[i], 2, verts[i].texCoord);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = cluster;
    }
    const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };

    QrGeometryUploadInfo geom = {};
    geom.uniqueID = spec.uniqueID;
    geom.flags = spec.flags;
    geom.geomType = QR_GEOMETRY_TYPE_STATIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = visType;
    geom.vertexCount = 4;
    geom.pVertices = verts;
    geom.indexCount = 6;
    geom.pIndices = indices;
    geom.layerColors[0] = { spec.color[0], spec.color[1], spec.color[2], 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = spec.mat0;
    geom.defaultRoughness = spec.roughness;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "Scenario 31 upload static quad");
}

bool UploadScenario31SunlitWindowRoom(QrInstance instance, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 31 begin static geometries"))
    {
        return false;
    }

    constexpr float kX0 = 116.8f;
    constexpr float kX1 = 123.2f;
    constexpr float kY0 = -0.5f;
    constexpr float kY1 = 5.5f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 3.4f;
    constexpr float kWinY0 = 0.0f;
    constexpr float kWinY1 = 3.0f;
    constexpr float kWinZ0 = 0.6f;
    constexpr float kWinZ1 = 3.1f;
    constexpr uint32_t kRoomCluster = 2u;

    const auto rightQuad = [&](uint64_t id, float ya, float yb, float za, float zb,
                               QrGeometryPrimaryVisibilityType visType, uint32_t cluster) -> bool {
        QuadSpec q = {};
        q.mat0 = whiteMat;
        q.uniqueID = id;
        q.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        q.pts[0][0] = kX1; q.pts[0][1] = yb; q.pts[0][2] = za;
        q.pts[1][0] = kX1; q.pts[1][1] = ya; q.pts[1][2] = za;
        q.pts[2][0] = kX1; q.pts[2][1] = ya; q.pts[2][2] = zb;
        q.pts[3][0] = kX1; q.pts[3][1] = yb; q.pts[3][2] = zb;
        q.normal[0] = -1.0f;
        q.color[0] = (visType == QR_GEOMETRY_VISIBILITY_TYPE_SKY) ? 1.0f : 0.55f;
        q.color[1] = (visType == QR_GEOMETRY_VISIBILITY_TYPE_SKY) ? 1.0f : 0.55f;
        q.color[2] = (visType == QR_GEOMETRY_VISIBILITY_TYPE_SKY) ? 1.0f : 0.55f;
        q.roughness = 0.85f;
        return UploadScenario31Quad(instance, q, visType, cluster);
    };

    const std::array<QuadSpec, 5> shell = { {
        { whiteMat, QR_NO_MATERIAL, 31100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.72f, 0.66f, 0.56f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 31101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 0.68f, 0.68f, 0.70f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 31102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.58f, 0.55f, 0.52f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 31103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 0.62f, 0.62f, 0.64f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 31104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.55f, 0.55f, 0.55f }, 0.85f, 0.0f, 0.0f, 0.0f },
    } };

    bool ok = true;
    for (const QuadSpec &spec : shell)
    {
        ok = ok && UploadScenario31Quad(instance, spec, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kRoomCluster);
    }
    ok = ok &&
         rightQuad(31105ull, kY0, kY1, kZ0, kWinZ0, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kRoomCluster) &&
         rightQuad(31106ull, kY0, kY1, kWinZ1, kZ1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kRoomCluster) &&
         rightQuad(31107ull, kY0, kWinY0, kWinZ0, kWinZ1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kRoomCluster) &&
         rightQuad(31108ull, kWinY1, kY1, kWinZ0, kWinZ1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kRoomCluster) &&
         rightQuad(31109ull, kWinY0, kWinY1, kWinZ0, kWinZ1, QR_GEOMETRY_VISIBILITY_TYPE_SKY, 0u);
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 31 submit static geometries");
}

bool VerifyScenario31GreyAndValidation(SmokeHarness &h,
                                      const RoiStats &greyWall,
                                      const RoiStats &greyCeil)
{
    return Require(greyWall.nonFiniteCount == 0u && greyCeil.nonFiniteCount == 0u,
                   "Scenario 31 grey view outputs remain finite") &&
           Require(greyWall.meanLum > 0.06 && greyWall.meanLum < 0.92 &&
                       greyCeil.meanLum > 0.06 && greyCeil.meanLum < 0.92,
                   "Scenario 31 grey view stays well-lit without blowing out into a white furnace") &&
           Require(greyWall.maxImpulseRatio < 2.2,
                   "Scenario 31 grey shaded wall free of firefly spikes") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 31 zero Vulkan/NVRHI validation errors");
}

bool VerifyScenario31Results(SmokeHarness &h,
                             const Rgba16fImage &sunOffImg,
                             const Rgba16fImage &sunOnPrev,
                             const Rgba16fImage &sunOnCur,
                             const Rgba16fImage &greyImg)
{
    const RoiStats offWall = AnalyzeRoi(sunOffImg, 165u, 95u, 475u, 250u);
    const RoiStats onWall = AnalyzeRoi(sunOnCur, 165u, 95u, 475u, 250u);
    const RoiStats greyWall = AnalyzeRoi(greyImg, 165u, 95u, 475u, 250u);
    const RoiStats onCeil = AnalyzeRoi(sunOnCur, 200u, 15u, 440u, 65u);
    const RoiStats greyCeil = AnalyzeRoi(greyImg, 200u, 15u, 440u, 65u);
    const TemporalDiffStats wallDiff = AnalyzeTemporalDiffRoi(sunOnPrev, sunOnCur, 165u, 95u, 475u, 250u);

    std::printf(
        "Scenario 31 (SunlitWindowRoom GI2 skyVis=0): wall off=%.4f on=%.4f (%.2fx, imp=%.2f, dt=%.4f) "
        "| ceil on=%.4f | grey wall=%.4f (imp=%.2f) ceil=%.4f\n",
        offWall.meanLum, onWall.meanLum, onWall.meanLum / std::max(offWall.meanLum, 1e-4),
        onWall.maxImpulseRatio, wallDiff.meanAbsLumDiff, onCeil.meanLum,
        greyWall.meanLum, greyWall.maxImpulseRatio, greyCeil.meanLum);

    return Require(offWall.nonFiniteCount == 0u && onWall.nonFiniteCount == 0u &&
                       wallDiff.nonFiniteCount == 0u && onCeil.nonFiniteCount == 0u,
                   "Scenario 31 textured sunlit window room outputs remain finite") &&
           Require(onWall.meanLum >= 3.5 * offWall.meanLum && onWall.meanLum > 0.05,
                   "Scenario 31 indirect bounce from sunlit floor patch lights shaded wall with skyVis=0") &&
           Require(onWall.maxImpulseRatio < 2.2,
                   "Scenario 31 textured shaded wall free of firefly spikes") &&
           Require(wallDiff.meanAbsLumDiff < 0.025,
                   "Scenario 31 textured shaded wall temporally stable") &&
           VerifyScenario31GreyAndValidation(h, greyWall, greyCeil);
}

bool RunScenario31SunlitWindowRoomMultiBounceGi(SmokeHarness &h)
{
    const float eye[3] = { 120.0f, 0.2f, 1.65f };
    const float skyCol[3] = { 0.35f, 0.45f, 0.65f };
    // Enters through right-wall sky portal onto floor patch X=[119.69..122.52], Y=[0.0..3.0],
    // strictly below the camera frustum floor edge (Y=3.06) and off all visible walls/ceiling.
    const float sunDir[3] = { -0.75f, 0.0f, -0.6614378f };
    const float sunCol[3] = { 24.0f, 22.0f, 18.0f };
    const uint8_t skyBits = uint8_t(~(1u << 2u));

    QrClusterSkyVisibilityUploadInfo maskSkyVis = {};
    maskSkyVis.numClusters = 8u;
    maskSkyVis.pClusterSkyVisibility = &skyBits;

    QrDrawFrameIlluminationParams illumTex = MakeW36FullStackIllum(h, 1u);
    illumTex.enableSecondBounceForIndirect = QR_TRUE;
    illumTex.finalGatherEnabled = 1u;
    illumTex.finalGatherQuality = 0u;
    illumTex.lightVolumeEnabled = 1u;
    illumTex.radianceCacheEnabled = 1u;
    illumTex.lightVolumeRays = 16u;
    illumTex.sunBounceRange = 50.0f;
    illumTex.sunBounceScale = 1.0f;
    illumTex.fixedAlbedo = 0.0f;

    QrDrawFrameIlluminationParams illumGrey = illumTex;
    illumGrey.fixedAlbedo = 1.0f;

    auto uploadNoSun = [](uint32_t) -> bool { return true; };
    auto uploadSun = [&](uint32_t) -> bool {
        return UploadDirectionalSun(h.Instance(), 31001ull, sunDir, sunCol, 1.0f);
    };

    h.SetSkyAppearance(skyCol, 0.15f, 1.0f);
    h.SetSuppressAutoEyeJitter(true);

    Rgba16fImage sunOffImg;
    Rgba16fImage sunOnPrev;
    Rgba16fImage sunOnCur;
    Rgba16fImage greyImg;

    const bool ok =
        FlushScenario21LightingCaches(h) &&
        UploadScenario31SunlitWindowRoom(h.Instance(), h.WhiteMat()) &&
        CheckQr(qrUploadClusterSkyVisibility(h.Instance(), &maskSkyVis),
                "Scenario 31 upload cluster sky visibility mask (cluster 2 = 0)") &&
        h.RunFramesAndCapture(16u, eye, &illumTex, kWidth, kHeight, false, uploadNoSun, sunOffImg) &&
        h.RunFramesAndCapture(30u, eye, &illumTex, kWidth, kHeight, false, uploadSun, sunOnPrev) &&
        h.RunFramesAndCapture(1u, eye, &illumTex, kWidth, kHeight, false, uploadSun, sunOnCur) &&
        FlushScenario21LightingCaches(h) &&
        h.RunFramesAndCapture(24u, eye, &illumGrey, kWidth, kHeight, false, uploadSun, greyImg);

    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetDebugDrawFlags(0u);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    QrClusterSkyVisibilityUploadInfo restoreSkyVis = {};
    restoreSkyVis.numClusters = 0u;
    restoreSkyVis.pClusterSkyVisibility = nullptr;
    const bool restored =
        CheckQr(qrUploadClusterSkyVisibility(h.Instance(), &restoreSkyVis),
                "Scenario 31 restore cluster sky visibility") &&
        h.RestoreScene();

    if (!ok || !restored)
    {
        return false;
    }
    return VerifyScenario31Results(h, sunOffImg, sunOnPrev, sunOnCur, greyImg);
}

bool CreateScenario18gWallMaterial(QrInstance instance, QrMaterial *outMat)
{
    constexpr uint32_t kSize = 32u;
    std::vector<uint8_t> albedo(size_t(kSize) * kSize * 4u, 255u);
    std::vector<uint8_t> rme(size_t(kSize) * kSize * 4u, 255u);
    for (uint32_t y = 0u; y < kSize; y++)
    {
        for (uint32_t x = 0u; x < kSize; x++)
        {
            const int delta = (((x >> 2u) ^ (y >> 2u)) & 1u) != 0u ? 4 : -4;
            const size_t i = (size_t(y) * kSize + x) * 4u;
            albedo[i + 0u] = uint8_t(190 + delta);
            albedo[i + 1u] = uint8_t(165 + delta);
            albedo[i + 2u] = uint8_t(145 + delta);
            albedo[i + 3u] = 255u;
            rme[i + 0u] = 220u;
            rme[i + 1u] = 0u;
            rme[i + 2u] = 0u;
            rme[i + 3u] = 255u;
        }
    }
    QrMaterialCreateInfo info = {};
    info.size = { kSize, kSize };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    return CheckQr(qrCreateMaterial(instance, &info, outMat), "create Scenario 18g wall material");
}

bool UploadScenario18gCorridor(QrInstance instance, QrMaterial wallMat, QrMaterial darkMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 18g begin static geometries"))
    {
        return false;
    }

    const uint32_t flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    constexpr float kX0 = 208.0f, kX1 = 230.0f;
    constexpr float kY0 = 0.0f, kY1 = 10.0f;
    constexpr float kZ0 = 0.0f, kZ1 = 3.6f;

    const std::array<QuadSpec, 6> shell = { {
        // Lit corridor front wall facing -Y.
        { wallMat, QR_NO_MATERIAL, 18701ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, 0.86f, 0.0f, 0.0f, 0.0f },
        // Dark enclosure walls/floor/ceiling to eliminate sky leak and minimize bounce.
        { darkMat, QR_NO_MATERIAL, 18702ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.06f, 0.06f, 0.06f }, 0.92f, 0.0f, 0.0f, 0.0f },
        { darkMat, QR_NO_MATERIAL, 18703ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 0.06f, 0.06f, 0.06f }, 0.92f, 0.0f, 0.0f, 0.0f },
        { darkMat, QR_NO_MATERIAL, 18704ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.06f, 0.06f, 0.06f }, 0.92f, 0.0f, 0.0f, 0.0f },
        { darkMat, QR_NO_MATERIAL, 18705ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.06f, 0.06f, 0.06f }, 0.92f, 0.0f, 0.0f, 0.0f },
        { darkMat, QR_NO_MATERIAL, 18706ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, flags,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.06f, 0.06f, 0.06f }, 0.92f, 0.0f, 0.0f, 0.0f },
    } };
    bool ok = true;
    for (const QuadSpec &spec : shell)
    {
        ok = ok && UploadQuad(instance, spec);
    }
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 18g submit static geometries");
}

bool UploadScenario18gLight(QrInstance instance, bool isDtal, bool isSdr, float reach)
{
    constexpr float kLightX = 212.0f;
    constexpr float kLightY = 8.5f;
    constexpr float kLightZ = 1.8f;

    if (!isDtal)
    {
        constexpr uint64_t kSphereUid = 18751ull;
        constexpr float kRadius = 0.20f;
        const float pos[3] = { kLightX, kLightY, kLightZ };
        const float colSdr[3] = { 2.5f, 2.3f, 2.0f };
        const float colHdr[3] = { 80.0f, 74.0f, 64.0f };
        const float reachOverride = reach - kRadius;
        return UploadSpherical(instance, kSphereUid, pos, isSdr ? colSdr : colHdr, kRadius) &&
               CheckQr(qrSetLightGridReachOverrides(instance, &kSphereUid, &reachOverride, 1u),
                       "Scenario 18g set sphere reach override");
    }

    constexpr uint64_t kDummyUid = 18751ull;
    const float dummyReach = 1.0f;
    const float nx = 0.85f;
    const float ny = 0.5267827f;
    const float ux = -ny;
    const float uy = nx;
    constexpr float kHalf = 0.25f;
    const float p0[3] = { kLightX - ux * kHalf, kLightY - uy * kHalf, kLightZ - kHalf };
    const float p1[3] = { kLightX + ux * kHalf, kLightY + uy * kHalf, kLightZ - kHalf };
    const float p3[3] = { kLightX - ux * kHalf, kLightY - uy * kHalf, kLightZ + kHalf };
    const float normal[3] = { nx, ny, 0.0f };
    const QrDtalMemberUpload member = MakeScenario18DtalMember(p0, p1, p3, normal, 1.0f, 1.0f, 0u);

    QrDtalGroupUploadInfo g = {};
    g.uniqueID = 18752ull;
    g.color = isSdr ? QrFloat3D{ { 10.0f, 9.2f, 8.0f } } : QrFloat3D{ { 300.0f, 275.0f, 240.0f } };
    g.center = { { kLightX, kLightY, kLightZ } };
    g.normal = { { nx, ny, 0.0f } };
    g.boundsMin = { { kLightX - kHalf, kLightY - kHalf, kLightZ - kHalf } };
    g.boundsMax = { { kLightX + kHalf, kLightY + kHalf, kLightZ + kHalf } };
    g.material = QR_NO_MATERIAL;
    g.area = member.area;
    g.meanEmiss = 1.0f;
    g.reach = reach;
    const float lum = 0.2126f * g.color.data[0] + 0.7152f * g.color.data[1] + 0.0722f * g.color.data[2];
    g.estimatedPower = g.area * lum;
    g.boundsRadius = kHalf * std::sqrt(2.0f);
    g.memberBase = 0u;
    g.memberCount = 1u;

    QrDtalGroupUploadBatch batch = {};
    batch.groupCount = 1u;
    batch.pGroups = &g;
    batch.memberCount = 1u;
    batch.pMembers = &member;
    return CheckQr(qrSetLightGridReachOverrides(instance, &kDummyUid, &dummyReach, 0u),
                   "Scenario 18g clear reach override for DTAL") &&
           CheckQr(qrUploadDtalGroups(instance, &batch), "Scenario 18g upload DTAL group");
}

bool MeasureScenario18gProfile(SmokeHarness &h, bool isDtal, QrTonemapMode mode,
                               bool greyMode, bool directOnly, std::array<RoiStats, 5> &outStats)
{
    constexpr float kReach = 10.0f;
    constexpr float kLightX = 212.0f;
    constexpr float kWallOffsetY = 1.5f;
    constexpr float kEyeX = 218.5f;
    constexpr float kViewDist = 8.5f;
    constexpr float kHalfSpanX = kViewDist * (float(kWidth) / float(kHeight)) * 0.57735027f;
    const float eye[3] = { kEyeX, 1.5f, 1.8f };
    const bool isSdr = (mode == QR_TONEMAP_MODE_SDR);

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.fixedAlbedo = greyMode ? 0.5f : 0.0f;
    h.SetTonemapMode(mode);
    h.SetDebugDrawFlags(directOnly ? QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT : 0u);
    auto upload = [&](uint32_t) -> bool {
        return UploadScenario18gLight(h.Instance(), isDtal, isSdr, kReach);
    };

    Rgba16fImage img;
    const bool ok = FlushScenario21LightingCaches(h) &&
                    h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, upload, img);
    h.SetDebugDrawFlags(0u);
    if (!ok)
    {
        return false;
    }

    constexpr std::array<float, 5> kFracs = { 0.35f, 0.65f, 0.85f, 0.95f, 1.05f };
    for (size_t i = 0u; i < kFracs.size(); i++)
    {
        const float d = kFracs[i] * kReach;
        const float dx = std::sqrt(std::max(d * d - kWallOffsetY * kWallOffsetY, 0.0f));
        const float ndcX = (kLightX + dx - kEyeX) / kHalfSpanX;
        const uint32_t cx = uint32_t(std::clamp(int(std::lround(0.5 * (double(ndcX) + 1.0) * kWidth)), 12, int(kWidth) - 12));
        outStats[i] = AnalyzeRoi(img, cx - 10u, 155u, cx + 10u, 205u);
    }
    return true;
}

bool VerifyScenario18gDirectProfile(const std::string &pfx, const std::array<RoiStats, 5> &s)
{
    return Require(s[0].meanLum > 0.15, (pfx + " 0.35*R wall lit").c_str()) &&
           Require(s[0].meanLum > s[1].meanLum + 0.02 &&
                       s[1].meanLum >= s[2].meanLum - 0.01 &&
                       s[2].meanLum >= s[3].meanLum - 0.01 &&
                       s[3].meanLum >= s[4].meanLum - 0.01,
                   (pfx + " smooth monotonic decay across reach").c_str()) &&
           Require(s[3].meanLum < s[1].meanLum * 0.65 && s[3].meanLum < 0.15 &&
                       s[4].meanLum < 0.06,
                   (pfx + " decays to near-zero before R").c_str()) &&
           Require(std::fabs(s[3].meanLum - s[4].meanLum) < 0.10,
                   (pfx + " no step discontinuity across reach/LightGrid boundary").c_str());
}

bool VerifyScenario18gCompositeProfile(const std::string &pfx, const std::array<RoiStats, 5> &s)
{
    return Require(s[0].meanLum > s[1].meanLum + 0.015 &&
                       s[1].meanLum >= s[2].meanLum - 0.015 &&
                       s[2].meanLum >= s[3].meanLum - 0.015 &&
                       s[3].meanLum >= s[4].meanLum - 0.015,
                   (pfx + " composite monotonic decay across reach").c_str()) &&
           Require(std::fabs(s[3].meanLum - s[4].meanLum) < 0.12,
                   (pfx + " composite no step discontinuity across reach boundary").c_str());
}

bool VerifyScenario18gProfile(const char *label, const std::array<RoiStats, 5> &s, bool directOnly)
{
    std::printf(
        "Scenario 18g [%s]: 0.35R=%.4f 0.65R=%.4f 0.85R=%.4f 0.95R=%.4f 1.05R=%.4f | step=%.4f\n",
        label, s[0].meanLum, s[1].meanLum, s[2].meanLum, s[3].meanLum, s[4].meanLum,
        std::fabs(s[3].meanLum - s[4].meanLum));

    bool finiteOk = true;
    for (const RoiStats &r : s)
    {
        finiteOk = finiteOk && (r.nonFiniteCount == 0u);
    }
    const std::string pfx = std::string("Scenario 18g ") + label;
    if (!Require(finiteOk, (pfx + " all distance ROIs finite").c_str()))
    {
        return false;
    }

    if (directOnly)
    {
        return VerifyScenario18gDirectProfile(pfx, s);
    }
    return VerifyScenario18gCompositeProfile(pfx, s);
}

bool RunScenario18gReachFalloffSdrAndHdr(SmokeHarness &h)
{
    QrMaterial wallMat = QR_NO_MATERIAL;
    if (!CreateScenario18gWallMaterial(h.Instance(), &wallMat))
    {
        return false;
    }

    bool ok = UploadScenario18gCorridor(h.Instance(), wallMat, h.WhiteMat());
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(true);

    struct CaseSpec
    {
        bool isDtal;
        QrTonemapMode mode;
        bool grey;
        bool directOnly;
        const char *label;
    };
    const std::array<CaseSpec, 10> kCases = { {
        { true,  QR_TONEMAP_MODE_SDR, false, true,  "DTAL SDR tex direct" },
        { true,  QR_TONEMAP_MODE_SDR, true,  true,  "DTAL SDR grey direct" },
        { true,  QR_TONEMAP_MODE_AGX, false, true,  "DTAL AgX tex direct" },
        { true,  QR_TONEMAP_MODE_AGX, true,  true,  "DTAL AgX grey direct" },
        { false, QR_TONEMAP_MODE_SDR, false, true,  "SPHERE SDR tex direct" },
        { false, QR_TONEMAP_MODE_SDR, true,  true,  "SPHERE SDR grey direct" },
        { false, QR_TONEMAP_MODE_AGX, false, true,  "SPHERE AgX tex direct" },
        { false, QR_TONEMAP_MODE_AGX, true,  true,  "SPHERE AgX grey direct" },
        { true,  QR_TONEMAP_MODE_SDR, false, false, "DTAL SDR tex comp" },
        { true,  QR_TONEMAP_MODE_AGX, false, false, "DTAL AgX tex comp" },
    } };

    for (const CaseSpec &c : kCases)
    {
        std::array<RoiStats, 5> stats = {};
        if (!ok)
        {
            break;
        }
        ok = MeasureScenario18gProfile(h, c.isDtal, c.mode, c.grey, c.directOnly, stats) &&
             VerifyScenario18gProfile(c.label, stats, c.directOnly);
    }

    const uint64_t dummyUid = 18751ull;
    const float dummyReach = 1.0f;
    (void)qrSetLightGridReachOverrides(h.Instance(), &dummyUid, &dummyReach, 0u);
    h.SetSuppressAutoEyeJitter(false);
    h.SetDebugDrawFlags(0u);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    qrDestroyMaterial(h.Instance(), wallMat);
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 18g zero Vulkan/NVRHI validation errors");
}

bool UploadScenario32DistractorRoom(QrInstance instance, QrMaterial mat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 32 begin static geometries"))
    {
        return false;
    }
    const float nUp[3] = { 0.0f, 0.0f, 1.0f }, nDn[3] = { 0.0f, 0.0f, -1.0f };
    const float nR[3] = { 1.0f, 0.0f, 0.0f }, nL[3] = { -1.0f, 0.0f, 0.0f };
    const float nF[3] = { 0.0f, -1.0f, 0.0f }, nB[3] = { 0.0f, 1.0f, 0.0f };
    const float fl[4][3] = { { -6.0f, -6.0f, 0.0f }, { 6.0f, -6.0f, 0.0f },
                             { 6.0f, 6.0f, 0.0f }, { -6.0f, 6.0f, 0.0f } };
    const float ce[4][3] = { { -6.0f, 6.0f, 4.0f }, { 6.0f, 6.0f, 4.0f },
                             { 6.0f, -6.0f, 4.0f }, { -6.0f, -6.0f, 4.0f } };
    const float wB[4][3] = { { -6.0f, 6.0f, 0.0f }, { 6.0f, 6.0f, 0.0f },
                             { 6.0f, 6.0f, 4.0f }, { -6.0f, 6.0f, 4.0f } };
    const float wF[4][3] = { { 6.0f, -6.0f, 0.0f }, { -6.0f, -6.0f, 0.0f },
                             { -6.0f, -6.0f, 4.0f }, { 6.0f, -6.0f, 4.0f } };
    // Mirror-symmetric room x in [-2.1, +2.1] hides behind-wall distractors on both sides.
    const float wR[4][3] = { { 2.1f, 6.0f, 0.0f }, { 2.1f, -6.0f, 0.0f },
                             { 2.1f, -6.0f, 4.0f }, { 2.1f, 6.0f, 4.0f } };
    const float wL[4][3] = { { -2.1f, -6.0f, 0.0f }, { -2.1f, 6.0f, 0.0f },
                             { -2.1f, 6.0f, 4.0f }, { -2.1f, -6.0f, 4.0f } };
    const bool ok = UploadScenario30Face(instance, mat, 32100ull, 1u, fl, nUp) &&
                    UploadScenario30Face(instance, mat, 32101ull, 1u, ce, nDn) &&
                    UploadScenario30Face(instance, mat, 32102ull, 1u, wB, nF) &&
                    UploadScenario30Face(instance, mat, 32103ull, 1u, wF, nB) &&
                    UploadScenario30Face(instance, mat, 32104ull, 1u, wR, nL) &&
                    UploadScenario30Face(instance, mat, 32105ull, 1u, wL, nR);
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 32 submit static geometries");
}

bool UploadScenario32DenseDistractorLights(QrInstance instance)
{
    static constexpr uint32_t kTotalLights = 12u;
    std::array<uint64_t, kTotalLights> uids = {};
    std::array<float, kTotalLights> reaches = {};
    for (uint32_t i = 0u; i < kTotalLights; i++)
    {
        uids[i] = 32200ull + i;
        reaches[i] = 25.0f;
    }
    if (!CheckQr(qrSetLightGridReachOverrides(instance, uids.data(), reaches.data(), kTotalLights),
                 "Scenario 32 set 25m reach overrides"))
    {
        return false;
    }

    const float visPos[3] = { 0.0f, 0.5f, 2.2f };
    const float visCol[3] = { 0.22f, 0.20f, 0.18f };
    const float occPos0[3] = { -2.35f, -1.0f, 0.8f };
    const float occPos1[3] = { -2.35f, -1.0f, 1.3f };
    const float occCol[3] = { 16.0f, 15.0f, 14.0f };
    bool ok = UploadSpherical(instance, uids[0], visPos, visCol, 0.22f) &&
              UploadSpherical(instance, uids[1], occPos0, occCol, 0.20f) &&
              UploadSpherical(instance, uids[2], occPos1, occCol, 0.20f);

    // Coplanar upward-facing floor button right inside Cell A (zero direct irradiance on z = 0 floor).
    const float p0[3] = { -1.2f, -1.2f, 0.004f };
    const float p1[3] = { -0.8f, -1.2f, 0.004f };
    const float p3[3] = { -1.2f, -0.8f, 0.004f };
    const float nUp[3] = { 0.0f, 0.0f, 1.0f };
    const QrDtalMemberUpload btnMember = MakeScenario18DtalMember(p0, p1, p3, nUp, 1.0f, 1.0f, 0u);
    QrDtalGroupUploadInfo btn = {};
    btn.uniqueID = uids[3];
    btn.color = { { 16.0f, 15.0f, 14.0f } };
    btn.center = { { -1.0f, -1.0f, 0.004f } };
    btn.normal = { { 0.0f, 0.0f, 1.0f } };
    btn.boundsMin = { { -1.2f, -1.2f, 0.0f } };
    btn.boundsMax = { { -0.8f, -0.8f, 0.02f } };
    btn.material = QR_NO_MATERIAL;
    btn.area = btnMember.area;
    btn.meanEmiss = 1.0f;
    btn.reach = 25.0f;
    btn.estimatedPower = btn.area * 15.0f;
    btn.boundsRadius = 0.28f;
    btn.memberBase = 0u;
    btn.memberCount = 1u;
    QrDtalGroupUploadBatch batch = { 1u, &btn, 1u, &btnMember };
    ok = ok && CheckQr(qrUploadDtalGroups(instance, &batch), "Scenario 32 upload coplanar button DTAL");

    // Behind-wall distractors hidden past x = +2.1m so fastCount == 12 in both cells.
    const float fillCol[3] = { 0.75f, 0.70f, 0.65f };
    for (uint32_t i = 4u; i < kTotalLights; i++)
    {
        const float fx = 2.4f + 0.3f * float(i - 4u);
        const float fy = -1.2f + 0.6f * float((i - 4u) & 3u);
        const float fPos[3] = { fx, fy, 2.5f };
        ok = ok && UploadSpherical(instance, uids[i], fPos, fillCol, 0.18f);
    }
    return ok;
}

bool UploadScenario32SparseDistractorLights(QrInstance instance)
{
    static constexpr uint32_t kSparseLights = 3u;
    const uint64_t uids[kSparseLights] = { 32300ull, 32301ull, 32302ull };
    const float reaches[kSparseLights] = { 25.0f, 25.0f, 25.0f };
    if (!CheckQr(qrSetLightGridReachOverrides(instance, uids, reaches, kSparseLights),
                 "Scenario 32 set sparse reach overrides"))
    {
        return false;
    }
    const float visPos[3] = { 0.0f, 0.5f, 2.2f };
    const float visCol[3] = { 0.22f, 0.20f, 0.18f };
    const float occPos0[3] = { -2.35f, -1.0f, 0.8f };
    const float occPos1[3] = { -2.35f, -1.0f, 1.3f };
    const float occCol[3] = { 16.0f, 15.0f, 14.0f };
    return UploadSpherical(instance, uids[0], visPos, visCol, 0.22f) &&
           UploadSpherical(instance, uids[1], occPos0, occCol, 0.20f) &&
           UploadSpherical(instance, uids[2], occPos1, occCol, 0.20f);
}

bool VerifyScenario32Symmetry(const Rgba16fImage &img, const char *label)
{
    const RoiStats cellA = AnalyzeRoi(img, 215u, 272u, 295u, 298u);
    const RoiStats cellB = AnalyzeRoi(img, 345u, 272u, 425u, 298u);
    const double ratio = cellA.meanLum / std::max(cellB.meanLum, 1.0e-4);
    std::printf("Scenario 32 [%s]: cellA=%.4f cellB=%.4f ratio=%.3f\n",
                label, cellA.meanLum, cellB.meanLum, ratio);
    const std::string pfx = std::string("Scenario 32 ") + label;
    return Require(cellA.nonFiniteCount == 0u && cellB.nonFiniteCount == 0u,
                   (pfx + " finite pixels").c_str()) &&
           Require(cellB.meanLum > 0.12 && cellB.meanLum < 0.92,
                   (pfx + " reference cell B in unsaturated mid-range").c_str()) &&
           Require(ratio >= 0.80 && ratio <= 1.25,
                   (pfx + " occluded/coplanar distractors must keep 2m Cell A symmetric with Cell B").c_str());
}

bool RunScenario32LightGridCellBoundaryContinuity(SmokeHarness &h)
{
    static constexpr float kEye[3] = { 0.0f, -5.6f, 1.45f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.restirEnabled = QR_TRUE;
    illum.restirAdaptive = 1u;
    illum.neeLightSamples = 1u;
    QrDrawFrameIlluminationParams illumGrey = illum;
    illumGrey.fixedAlbedo = 0.5f;

    h.ResetSkyAppearance();
    h.SetTonemapMode(QR_TONEMAP_MODE_SDR);
    h.SetDebugDrawFlags(0u);
    bool ok = UploadScenario32DistractorRoom(h.Instance(), h.WhiteMat()) &&
              FlushScenario21LightingCaches(h);

    auto uploadDense = [&](uint32_t) -> bool { return UploadScenario32DenseDistractorLights(h.Instance()); };
    auto uploadSparse = [&](uint32_t) -> bool { return UploadScenario32SparseDistractorLights(h.Instance()); };

    Rgba16fImage texImg, greyDirectImg, greyImg, movedGreyImg, sparseGreyDirectImg;
    h.StartLinearEyeMotionY(0.03f);
    ok = ok && h.RunFramesAndCapture(10u, kEye, &illum, kWidth, kHeight, false, uploadDense, texImg);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT);
    ok = ok && h.RunFramesAndCapture(6u, kEye, &illumGrey, kWidth, kHeight, false, uploadDense, greyDirectImg);
    h.SetDebugDrawFlags(0u);
    ok = ok &&
         h.RunFramesAndCapture(6u, kEye, &illumGrey, kWidth, kHeight, false, uploadDense, greyImg) &&
         h.RunFramesAndCapture(6u, kEye, &illumGrey, kWidth, kHeight, false, uploadDense, movedGreyImg);
    h.StopLinearEyeMotionY();
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT);
    ok = ok &&
         FlushScenario21LightingCaches(h) &&
         h.RunFramesAndCapture(8u, kEye, &illumGrey, kWidth, kHeight, false, uploadSparse, sparseGreyDirectImg);
    h.SetDebugDrawFlags(0u);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);

    const uint64_t dummyUid = 32200ull;
    const float dummyReach = 1.0f;
    (void)qrSetLightGridReachOverrides(h.Instance(), &dummyUid, &dummyReach, 0u);
    const bool restored = h.RestoreScene();
    if (!ok || !restored)
    {
        return false;
    }

    return VerifyScenario32Symmetry(texImg, "dense-textured") &&
           VerifyScenario32Symmetry(greyDirectImg, "dense-grey-direct") &&
           VerifyScenario32Symmetry(greyImg, "dense-grey-static") &&
           VerifyScenario32Symmetry(movedGreyImg, "dense-grey-motion") &&
           VerifyScenario32Symmetry(sparseGreyDirectImg, "sparse-3light-grey-direct") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 32 zero Vulkan/NVRHI validation errors");
}

struct Scenario33Poly
{
    float p0[3];
    float p1[3];
    float p3[3];
    float n[3];
};

const std::array<Scenario33Poly, 8> &Scenario33Polys()
{
    static constexpr std::array<Scenario33Poly, 8> kPolys = { {
        { { -2.0f, 4.0f, 1.0f }, { -2.0f, 4.6f, 1.0f }, { -2.0f, 4.0f, 1.6f }, { 1.0f, 0.0f, 0.0f } },
        { { 2.0f, 4.6f, 1.0f }, { 2.0f, 4.0f, 1.0f }, { 2.0f, 4.6f, 1.6f }, { -1.0f, 0.0f, 0.0f } },
        { { -1.5f, -1.8f, 3.9f }, { -0.9f, -1.8f, 3.9f }, { -1.5f, -1.2f, 3.9f }, { 0.0f, 0.0f, -1.0f } },
        { { 0.9f, 3.8f, 3.9f }, { 1.5f, 3.8f, 3.9f }, { 0.9f, 4.4f, 3.9f }, { 0.0f, 0.0f, -1.0f } },
        { { -2.6f, 1.0f, 1.2f }, { -2.6f, 1.6f, 1.2f }, { -2.6f, 1.0f, 1.8f }, { 1.0f, 0.0f, 0.0f } },
        { { 2.6f, 1.6f, 1.2f }, { 2.6f, 1.0f, 1.2f }, { 2.6f, 1.6f, 1.8f }, { -1.0f, 0.0f, 0.0f } },
        { { -0.3f, 4.2f, 2.2f }, { 0.3f, 4.2f, 2.2f }, { -0.3f, 4.2f, 2.8f }, { 0.0f, 1.0f, 0.0f } },
        { { -0.3f, 5.2f, 2.4f }, { 0.3f, 5.2f, 2.4f }, { -0.3f, 5.2f, 3.0f }, { 0.0f, -1.0f, 0.0f } },
    } };
    return kPolys;
}

void ComputeScenario33GroupBounds(const std::array<Scenario33Poly, 8> &polys,
                                  const std::array<QrDtalMemberUpload, 8> &members,
                                  QrDtalGroupUploadInfo &g)
{
    double cx = 0.0, cy = 0.0, cz = 0.0;
    double nx = 0.0, ny = 0.0, nz = 0.0;
    float bmin[3] = { 1e30f, 1e30f, 1e30f };
    float bmax[3] = { -1e30f, -1e30f, -1e30f };
    g.area = 0.0f;
    for (size_t i = 0u; i < polys.size(); i++)
    {
        const QrDtalMemberUpload &m = members[i];
        g.area += m.area;
        const float px = m.C.data[0] + 0.5f * (m.A.data[0] + m.B.data[0]);
        const float py = m.C.data[1] + 0.5f * (m.A.data[1] + m.B.data[1]);
        const float pz = m.C.data[2] + 0.5f * (m.A.data[2] + m.B.data[2]);
        cx += double(px) * m.area;
        cy += double(py) * m.area;
        cz += double(pz) * m.area;
        nx += double(m.normal.data[0]) * m.area;
        ny += double(m.normal.data[1]) * m.area;
        nz += double(m.normal.data[2]) * m.area;
        for (int corner = 0; corner < 4; corner++)
        {
            const float u = m.uv[corner].data[0];
            const float v = m.uv[corner].data[1];
            for (int a = 0; a < 3; a++)
            {
                const float c = m.C.data[a] + m.A.data[a] * u + m.B.data[a] * v;
                bmin[a] = std::min(bmin[a], c);
                bmax[a] = std::max(bmax[a], c);
            }
        }
    }
    const float gc[3] = { float(cx / g.area), float(cy / g.area), float(cz / g.area) };
    g.center = { { gc[0], gc[1], gc[2] } };
    g.boundsMin = { { bmin[0], bmin[1], bmin[2] } };
    g.boundsMax = { { bmax[0], bmax[1], bmax[2] } };
    const float nLen = std::sqrt(float(nx * nx + ny * ny + nz * nz));
    if (nLen > 1e-6f)
    {
        g.normal = { { float(nx / nLen), float(ny / nLen), float(nz / nLen) } };
    }
    else
    {
        g.normal = { { 0.0f, 0.0f, 1.0f } };
    }
    float maxRadSq = 0.0f;
    for (const QrDtalMemberUpload &m : members)
    {
        for (int corner = 0; corner < 4; corner++)
        {
            const float u = m.uv[corner].data[0];
            const float v = m.uv[corner].data[1];
            float d2 = 0.0f;
            for (int a = 0; a < 3; a++)
            {
                const float d = (m.C.data[a] + m.A.data[a] * u + m.B.data[a] * v) - gc[a];
                d2 += d * d;
            }
            maxRadSq = std::max(maxRadSq, d2);
        }
    }
    g.boundsRadius = std::sqrt(maxRadSq);
}

bool UploadScenario33Lights(QrInstance instance, bool asGroup)
{
    static constexpr uint64_t kSphereUid = 33000ull;
    static constexpr uint64_t kGroupUid = 33100ull;
    static constexpr uint64_t kSingBaseUid = 33200ull;
    static constexpr float kReach = 8.0f;
    const std::array<uint64_t, 9> reachUids = {
        kGroupUid, kSingBaseUid + 0u, kSingBaseUid + 1u, kSingBaseUid + 2u, kSingBaseUid + 3u,
        kSingBaseUid + 4u, kSingBaseUid + 5u, kSingBaseUid + 6u, kSingBaseUid + 7u,
    };
    const std::array<float, 9> reaches = {
        kReach, kReach, kReach, kReach, kReach, kReach, kReach, kReach, kReach,
    };
    if (!CheckQr(qrSetLightGridReachOverrides(instance, reachUids.data(), reaches.data(),
                                              uint32_t(reachUids.size())),
                 "Scenario 33 set reach overrides"))
    {
        return false;
    }

    const float spherePos[3] = { 0.0f, 1.5f, 0.9f };
    const float sphereCol[3] = { 0.55f, 0.50f, 0.45f };
    if (!UploadSpherical(instance, kSphereUid, spherePos, sphereCol, 0.22f))
    {
        return false;
    }

    const auto &polys = Scenario33Polys();
    const QrFloat3D emissCol = { { 12.0f, 10.5f, 9.0f } };
    if (asGroup)
    {
        std::array<QrDtalMemberUpload, 8> members = {};
        for (size_t i = 0u; i < polys.size(); i++)
        {
            members[i] = MakeScenario18DtalMember(
                polys[i].p0, polys[i].p1, polys[i].p3, polys[i].n, 1.0f, 0.125f, uint32_t(i));
        }
        QrDtalGroupUploadInfo g = {};
        g.uniqueID = kGroupUid;
        g.color = emissCol;
        g.material = QR_NO_MATERIAL;
        g.meanEmiss = 1.0f;
        g.reach = kReach;
        g.memberBase = 0u;
        g.memberCount = uint32_t(members.size());
        ComputeScenario33GroupBounds(polys, members, g);
        const float lum = 0.2126f * emissCol.data[0] + 0.7152f * emissCol.data[1] + 0.0722f * emissCol.data[2];
        g.estimatedPower = g.area * lum;
        QrDtalGroupUploadBatch batch = { 1u, &g, uint32_t(members.size()), members.data() };
        return CheckQr(qrUploadDtalGroups(instance, &batch), "Scenario 33 upload disjoint DTAL group");
    }

    std::array<QrTexturedAreaLightUploadInfo, 8> singles = {};
    for (size_t i = 0u; i < polys.size(); i++)
    {
        const QrDtalMemberUpload m = MakeScenario18DtalMember(
            polys[i].p0, polys[i].p1, polys[i].p3, polys[i].n, 1.0f, 1.0f, 0u);
        QrTexturedAreaLightUploadInfo &s = singles[i];
        s.uniqueID = kSingBaseUid + i;
        s.color = emissCol;
        s.A = m.A;
        s.B = m.B;
        s.C = m.C;
        s.normal = m.normal;
        s.area = m.area;
        s.numVerts = 4;
        for (int k = 0; k < 4; k++)
        {
            s.uvVerts[k] = m.uv[k];
        }
        s.material = QR_NO_MATERIAL;
        s.meanEmiss = 1.0f;
        s.isStatic = 1;
    }
    return CheckQr(qrUploadTexturedAreaLights(instance, singles.data(), uint32_t(singles.size())),
                   "Scenario 33 upload singleton area lights");
}

struct RoiRect
{
    uint32_t x0;
    uint32_t y0;
    uint32_t x1;
    uint32_t y1;
};

struct RoiNoiseStats
{
    double mean;
    double relStd;
    double hfLap;
};

RoiNoiseStats ComputeRoiSpatialNoise(const Rgba16fImage &img, const RoiRect &roi)
{
    const uint32_t ex0 = std::max(roi.x0, 1u);
    const uint32_t ey0 = std::max(roi.y0, 1u);
    const uint32_t ex1 = std::min(roi.x1, img.width > 1u ? img.width - 1u : 0u);
    const uint32_t ey1 = std::min(roi.y1, img.height > 1u ? img.height - 1u : 0u);
    auto pxLum = [&](uint32_t x, uint32_t y) -> double {
        const size_t idx = (size_t(y) * img.width + x) * 4u;
        return 0.2126 * img.rgba[idx + 0u] + 0.7152 * img.rgba[idx + 1u] + 0.0722 * img.rgba[idx + 2u];
    };
    double sum = 0.0, sumSq = 0.0, lapSum = 0.0;
    uint64_t count = 0u;
    for (uint32_t y = ey0; y < ey1; y++)
    {
        for (uint32_t x = ex0; x < ex1; x++)
        {
            const double c = pxLum(x, y);
            const double l = pxLum(x - 1u, y), r = pxLum(x + 1u, y);
            const double u = pxLum(x, y - 1u), d = pxLum(x, y + 1u);
            if (!std::isfinite(c) || !std::isfinite(l) || !std::isfinite(r) ||
                !std::isfinite(u) || !std::isfinite(d))
            {
                continue;
            }
            sum += c;
            sumSq += c * c;
            lapSum += std::fabs(4.0 * c - l - r - u - d);
            count++;
        }
    }
    if (count == 0u)
    {
        return {};
    }
    const double mean = sum / double(count);
    const double var = std::max(sumSq / double(count) - mean * mean, 0.0);
    return { mean, std::sqrt(var) / std::max(mean, 1e-4), lapSum / double(count) };
}

bool VerifyScenario33Pair(const Rgba16fImage &grpImg, const Rgba16fImage &singImg, const char *label)
{
    static constexpr RoiRect kRoi = { 260u, 245u, 380u, 290u };
    const RoiStats grpStats = AnalyzeRoi(grpImg, kRoi.x0, kRoi.y0, kRoi.x1, kRoi.y1);
    const RoiStats singStats = AnalyzeRoi(singImg, kRoi.x0, kRoi.y0, kRoi.x1, kRoi.y1);
    const RoiNoiseStats grpNoise = ComputeRoiSpatialNoise(grpImg, kRoi);
    const RoiNoiseStats singNoise = ComputeRoiSpatialNoise(singImg, kRoi);
    const double ratio = grpNoise.mean / std::max(singNoise.mean, 1e-6);
    std::printf("Scenario 33 [%s]: grpMean=%.4f singMean=%.4f (ratio=%.3f) grpRelStd=%.4f singRelStd=%.4f grpLap=%.4f singLap=%.4f\n",
                label, grpNoise.mean, singNoise.mean, ratio, grpNoise.relStd, singNoise.relStd, grpNoise.hfLap, singNoise.hfLap);

    const std::string pfx = std::string("Scenario 33 [") + label + "]";
    return Require(grpStats.nonFiniteCount == 0u && singStats.nonFiniteCount == 0u,
                   (pfx + " finite pixels").c_str()) &&
           Require(singNoise.mean > 0.05 && ratio >= 0.85 && ratio <= 1.15,
                   (pfx + " DTAL_GROUP ROI mean matches singleton ground truth within 15%").c_str()) &&
           Require(grpNoise.relStd <= std::max(singNoise.relStd * 1.30, singNoise.relStd + 0.02),
                   (pfx + " DTAL_GROUP relative stdDev bounded vs singletons").c_str()) &&
           Require(grpNoise.hfLap <= std::max(singNoise.hfLap * 1.30, singNoise.hfLap + 0.005),
                   (pfx + " DTAL_GROUP high-frequency Laplacian bounded vs singletons").c_str());
}

template <typename UploadFn>
bool CaptureScenario33Triplet(SmokeHarness &h, const float eye[3],
                              const QrDrawFrameIlluminationParams &illum,
                              const QrDrawFrameIlluminationParams &illumGrey,
                              UploadFn &&upload,
                              Rgba16fImage &outFull, Rgba16fImage &outGrey, Rgba16fImage &outDirect)
{
    if (!h.RunFramesAndCapture(12u, eye, &illum, kWidth, kHeight, false, upload, outFull) ||
        !h.RunFramesAndCapture(8u, eye, &illumGrey, kWidth, kHeight, false, upload, outGrey))
    {
        return false;
    }
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT);
    const bool directOk = h.RunFramesAndCapture(8u, eye, &illumGrey, kWidth, kHeight, false, upload, outDirect);
    h.SetDebugDrawFlags(0u);
    return directOk;
}

template <typename UploadFn>
bool VerifyScenario33MotionStability(SmokeHarness &h, const float eye[3],
                                     const QrDrawFrameIlluminationParams &illumGrey,
                                     UploadFn &&upload)
{
    std::array<double, 4> motionMeans = {};
    h.StartLinearEyeMotionY(0.05f);
    for (double &motionMean : motionMeans)
    {
        Rgba16fImage mImg;
        if (!h.RunFramesAndCapture(2u, eye, &illumGrey, kWidth, kHeight, false, upload, mImg))
        {
            h.StopLinearEyeMotionY();
            return false;
        }
        const RoiStats ms = AnalyzeRoi(mImg, 260u, 245u, 380u, 290u);
        if (!Require(ms.nonFiniteCount == 0u, "Scenario 33 motion finite pixels"))
        {
            h.StopLinearEyeMotionY();
            return false;
        }
        motionMean = ms.meanLum;
    }
    h.StopLinearEyeMotionY();
    for (size_t step = 1u; step < motionMeans.size(); step++)
    {
        const double jump = std::fabs(motionMeans[step] - motionMeans[step - 1u]) /
                            std::max(motionMeans[step - 1u], 1e-4);
        if (!Require(jump <= 0.25, "Scenario 33 motion luminance jump <= 25%"))
        {
            return false;
        }
    }
    return true;
}

bool RunScenario33DisjointDtalGroupVsLocalSphereNoBlotch(SmokeHarness &h)
{
    static constexpr float kEye[3] = { 0.0f, -4.5f, 1.55f };
    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.restirEnabled = QR_TRUE;
    illum.restirAdaptive = 1u;
    illum.neeLightSamples = 1u;
    QrDrawFrameIlluminationParams illumGrey = illum;
    illumGrey.fixedAlbedo = 0.5f;

    h.ResetSkyAppearance();
    h.SetTonemapMode(QR_TONEMAP_MODE_SDR);
    h.SetDebugDrawFlags(0u);
    auto uploadGroup = [&](uint32_t) -> bool { return UploadScenario33Lights(h.Instance(), true); };
    auto uploadSing = [&](uint32_t) -> bool { return UploadScenario33Lights(h.Instance(), false); };

    Rgba16fImage grpFull, grpGrey, grpDirect, singFull, singGrey, singDirect;
    const bool ok = UploadScenario32DistractorRoom(h.Instance(), h.WhiteMat()) &&
                    FlushScenario21LightingCaches(h) &&
                    CaptureScenario33Triplet(h, kEye, illum, illumGrey, uploadGroup, grpFull, grpGrey, grpDirect) &&
                    VerifyScenario33MotionStability(h, kEye, illumGrey, uploadGroup) &&
                    FlushScenario21LightingCaches(h) &&
                    CaptureScenario33Triplet(h, kEye, illum, illumGrey, uploadSing, singFull, singGrey, singDirect);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);

    const uint64_t dummyUid = 33100ull;
    const float dummyReach = 1.0f;
    (void)qrSetLightGridReachOverrides(h.Instance(), &dummyUid, &dummyReach, 0u);
    if (!h.RestoreScene() || !ok)
    {
        return false;
    }

    return VerifyScenario33Pair(grpFull, singFull, "full") &&
           VerifyScenario33Pair(grpGrey, singGrey, "grey") &&
           VerifyScenario33Pair(grpDirect, singDirect, "grey-direct") &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 33 zero Vulkan/NVRHI validation errors");
}

bool CreateScenario34SparseDiskMaterial(QrInstance instance, QrMaterial &outMat, float &outMeanEmiss)
{
    static constexpr uint32_t kSize = 64u;
    static constexpr float kDiskRadSq = 0.15f / 3.14159265f;
    std::vector<uint8_t> albedo(size_t(kSize) * kSize * 4u, 0u);
    std::vector<uint8_t> rme(size_t(kSize) * kSize * 4u, 0u);
    uint32_t litTexels = 0u;
    for (uint32_t y = 0u; y < kSize; y++)
    {
        const float dy = (float(y) + 0.5f) / float(kSize) - 0.5f;
        for (uint32_t x = 0u; x < kSize; x++)
        {
            const float dx = (float(x) + 0.5f) / float(kSize) - 0.5f;
            const bool active = (dx * dx + dy * dy) <= kDiskRadSq;
            litTexels += active ? 1u : 0u;
            const size_t idx = (size_t(y) * kSize + x) * 4u;
            albedo[idx + 0u] = active ? 255u : 20u;
            albedo[idx + 1u] = active ? 245u : 20u;
            albedo[idx + 2u] = active ? 230u : 22u;
            albedo[idx + 3u] = 255u;
            rme[idx + 0u] = 190u;
            rme[idx + 1u] = 0u;
            rme[idx + 2u] = active ? 255u : 0u;
            rme[idx + 3u] = 255u;
        }
    }
    outMeanEmiss = float(litTexels) / float(kSize * kSize);
    QrMaterialCreateInfo info = {};
    info.size = { kSize, kSize };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    return CheckQr(qrCreateMaterial(instance, &info, &outMat),
                   "Scenario 34 create 15% disk / 85% black frame material");
}

bool UploadScenario34Hall(QrInstance instance, QrMaterial mat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 34 begin static geometries"))
    {
        return false;
    }
    const std::array<QuadSpec, 6> quads = { {
        { mat, QR_NO_MATERIAL, 34000ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { -4.5f, -2.0f, 0.0f }, { 4.5f, -2.0f, 0.0f }, { 4.5f, 10.0f, 0.0f }, { -4.5f, 10.0f, 0.0f } },
          { 0.0f, 0.0f, 1.0f }, { 0.45f, 0.45f, 0.45f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { mat, QR_NO_MATERIAL, 34001ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { -4.5f, 10.0f, 4.2f }, { 4.5f, 10.0f, 4.2f }, { 4.5f, -2.0f, 4.2f }, { -4.5f, -2.0f, 4.2f } },
          { 0.0f, 0.0f, -1.0f }, { 0.45f, 0.45f, 0.45f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { mat, QR_NO_MATERIAL, 34002ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { -4.5f, 10.0f, 0.0f }, { 4.5f, 10.0f, 0.0f }, { 4.5f, 10.0f, 4.2f }, { -4.5f, 10.0f, 4.2f } },
          { 0.0f, -1.0f, 0.0f }, { 0.50f, 0.50f, 0.50f }, 0.25f, 0.25f, 0.0f, 0.0f },
        { mat, QR_NO_MATERIAL, 34003ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 4.5f, -2.0f, 0.0f }, { -4.5f, -2.0f, 0.0f }, { -4.5f, -2.0f, 4.2f }, { 4.5f, -2.0f, 4.2f } },
          { 0.0f, 1.0f, 0.0f }, { 0.40f, 0.40f, 0.40f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { mat, QR_NO_MATERIAL, 34004ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { -4.5f, -2.0f, 0.0f }, { -4.5f, 10.0f, 0.0f }, { -4.5f, 10.0f, 4.2f }, { -4.5f, -2.0f, 4.2f } },
          { 1.0f, 0.0f, 0.0f }, { 0.40f, 0.40f, 0.40f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { mat, QR_NO_MATERIAL, 34005ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 4.5f, 10.0f, 0.0f }, { 4.5f, -2.0f, 0.0f }, { 4.5f, -2.0f, 4.2f }, { 4.5f, 10.0f, 4.2f } },
          { -1.0f, 0.0f, 0.0f }, { 0.40f, 0.40f, 0.40f }, 0.85f, 0.0f, 0.0f, 0.0f },
    } };
    for (const QuadSpec &q : quads)
    {
        if (!UploadQuad(instance, q))
        {
            return false;
        }
    }
    return CheckQr(qrSubmitStaticGeometries(instance), "Scenario 34 submit static geometries");
}

bool UploadScenario34SparseLamp(QrInstance instance, QrMaterial sparseMat, float meanEmiss,
                                float distFromWall, float intensity, bool asDtalGroup)
{
    const float yLamp = 10.0f - distFromWall;
    if (!asDtalGroup)
    {
        QrTexturedAreaLightUploadInfo lamp = {};
        lamp.uniqueID = 34100ull;
        lamp.color = { { intensity, intensity, intensity } };
        lamp.A = { { 1.0f, 0.0f, 0.0f } };
        lamp.B = { { 0.0f, 0.0f, 1.0f } };
        lamp.C = { { -0.5f, yLamp, 1.05f } };
        lamp.normal = { { 0.0f, 1.0f, 0.0f } };
        lamp.area = 1.0f;
        lamp.numVerts = 4;
        lamp.uvVerts[0] = { { 0.0f, 0.0f } };
        lamp.uvVerts[1] = { { 1.0f, 0.0f } };
        lamp.uvVerts[2] = { { 1.0f, 1.0f } };
        lamp.uvVerts[3] = { { 0.0f, 1.0f } };
        lamp.material = sparseMat;
        lamp.meanEmiss = meanEmiss;
        return CheckQr(qrUploadTexturedAreaLight(instance, &lamp), "Scenario 34a upload sparse TEXTURED_AREA");
    }

    std::array<QrDtalMemberUpload, 2> members = {};
    for (uint32_t i = 0u; i < 2u; i++)
    {
        QrDtalMemberUpload &m = members[i];
        m.A = { { 1.0f, 0.0f, 0.0f } };
        m.B = { { 0.0f, 0.0f, 1.0f } };
        m.C = { { -0.5f, yLamp, 1.05f } };
        m.normal = { { 0.0f, 1.0f, 0.0f } };
        m.area = 0.5f;
        m.prob = 1.0f;
        m.marginalProb = 0.5f;
        m.aliasIndex = i;
        m.numVerts = 4u;
        const float u0 = (i == 0u) ? 0.0f : 0.5f;
        const float u1 = (i == 0u) ? 0.5f : 1.0f;
        m.uv[0] = { { u0, 0.0f } };
        m.uv[1] = { { u1, 0.0f } };
        m.uv[2] = { { u1, 1.0f } };
        m.uv[3] = { { u0, 1.0f } };
    }
    QrDtalGroupUploadInfo g = {};
    g.uniqueID = 34101ull;
    g.color = { { intensity, intensity, intensity } };
    g.center = { { 0.0f, yLamp, 1.55f } };
    g.normal = { { 0.0f, 1.0f, 0.0f } };
    g.boundsMin = { { -0.5f, yLamp - 0.02f, 1.05f } };
    g.boundsMax = { { 0.5f, yLamp + 0.02f, 2.05f } };
    g.material = sparseMat;
    g.area = 1.0f;
    g.meanEmiss = meanEmiss;
    g.reach = 25.0f;
    g.estimatedPower = intensity * meanEmiss;
    g.boundsRadius = 0.71f;
    g.memberBase = 0u;
    g.memberCount = 2u;
    QrDtalGroupUploadBatch batch = { 1u, &g, 2u, members.data() };
    return CheckQr(qrUploadDtalGroups(instance, &batch), "Scenario 34a upload sparse DTAL_GROUP");
}

uint32_t CountRoiZeroHoles(const Rgba16fImage &img, uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    uint32_t zeros = 0u;
    for (uint32_t y = y0; y < std::min(y1, img.height); y++)
    {
        for (uint32_t x = x0; x < std::min(x1, img.width); x++)
        {
            const size_t idx = (size_t(y) * img.width + x) * 4u;
            const double lum =
                0.2126 * img.rgba[idx + 0u] + 0.7152 * img.rgba[idx + 1u] + 0.0722 * img.rgba[idx + 2u];
            if (!(lum > 1e-4))
            {
                zeros++;
            }
        }
    }
    return zeros;
}

bool VerifyScenario34aSingleDistance(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                    QrMaterial sparseMat, float meanEmiss, float dist,
                                    double &outPhysIrr, double &outRelStd)
{
    static constexpr float kEye[3] = { 0.0f, 6.2f, 1.55f };
    static constexpr RoiRect kDirRoi = { 296u, 158u, 344u, 202u };
    const float scale = 0.35f + dist * dist;
    Rgba16fImage dirImg, specImg;
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT);
    auto upDir = [&](uint32_t) {
        return UploadScenario34SparseLamp(h.Instance(), sparseMat, meanEmiss, dist, 8.0f * scale, false);
    };
    if (!h.RunFramesAndCapture(2u, kEye, &illum, kWidth, kHeight, false, upDir, dirImg))
    {
        return false;
    }
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_SPECULAR_BIT);
    const float specIntensity = 2.4f + 0.70f * dist * dist;
    auto upSpec = [&](uint32_t) {
        return UploadScenario34SparseLamp(h.Instance(), sparseMat, meanEmiss, dist, specIntensity, false);
    };
    if (!h.RunFramesAndCapture(2u, kEye, &illum, kWidth, kHeight, false, upSpec, specImg))
    {
        return false;
    }
    const RoiNoiseStats dirNoise = ComputeRoiSpatialNoise(dirImg, kDirRoi);
    const RoiStats specRoi = AnalyzeRoi(specImg, 300u, 162u, 340u, 198u);
    const uint32_t specZeros = CountRoiZeroHoles(specImg, 300u, 162u, 340u, 198u);
    outPhysIrr = dirNoise.mean / double(scale);
    outRelStd = dirNoise.relStd;
    std::printf("Scenario 34a [TAL d=%.1fL]: meanDir=%.4f phys=%.5f relStd=%.4f specMean=%.4f specZeros=%u\n",
                dist, dirNoise.mean, outPhysIrr, outRelStd, specRoi.meanLum, specZeros);
    return Require(dirNoise.mean > 0.08 && dirNoise.mean < 0.92,
                   "Scenario 34a unfiltered_direct unsaturated") &&
           Require(specRoi.meanLum > 0.04 && specZeros == 0u,
                   "Scenario 34a TEXTURED_AREA unfiltered_specular has 0 black holes across 0.5L..10L");
}

bool VerifyScenario34aGroupSpecular(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                    QrMaterial sparseMat, float meanEmiss)
{
    static constexpr float kEye[3] = { 0.0f, 6.2f, 1.55f };
    for (float gd : { 1.0f, 3.8f, 6.5f })
    {
        Rgba16fImage grpSpec;
        h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_SPECULAR_BIT);
        const float specIntensity = 2.4f + 0.70f * gd * gd;
        auto upGrp = [&](uint32_t) {
            return UploadScenario34SparseLamp(h.Instance(), sparseMat, meanEmiss, gd, specIntensity, true);
        };
        if (!h.RunFramesAndCapture(2u, kEye, &illum, kWidth, kHeight, false, upGrp, grpSpec))
        {
            return false;
        }
        const uint32_t grpZeros = CountRoiZeroHoles(grpSpec, 300u, 162u, 340u, 198u);
        std::printf("Scenario 34a [DTAL_GROUP d=%.1fL]: specZeros=%u\n", gd, grpZeros);
        if (!Require(grpZeros == 0u, "Scenario 34a DTAL_GROUP unfiltered_specular has 0 black holes"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyScenario34aSparseLampSweep(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                      QrMaterial sparseMat, float meanEmiss)
{
    static constexpr std::array<float, 9> kDists = {
        0.5f, 1.0f, 1.8f, 2.6f, 3.5f, 4.5f, 6.5f, 7.5f, 10.0f,
    };
    const uint64_t reachUids[2] = { 34100ull, 34101ull };
    const float reaches[2] = { 25.0f, 25.0f };
    if (!CheckQr(qrSetLightGridReachOverrides(h.Instance(), reachUids, reaches, 2u),
                 "Scenario 34a set reach overrides"))
    {
        return false;
    }

    std::array<double, kDists.size()> physIrr = {};
    std::array<double, kDists.size()> relStds = {};
    for (size_t i = 0u; i < kDists.size(); i++)
    {
        if (!VerifyScenario34aSingleDistance(h, illum, sparseMat, meanEmiss, kDists[i],
                                             physIrr[i], relStds[i]))
        {
            return false;
        }
        if (i > 0u && !Require(physIrr[i] < physIrr[i - 1u] * 1.03,
                               "Scenario 34a radial irradiance decreases monotonically across 0.5L..10L"))
        {
            return false;
        }
    }
    const double ratio7L = (physIrr[7] * double(kDists[7] * kDists[7])) /
                           std::max(physIrr[6] * double(kDists[6] * kDists[6]), 1e-8);
    return Require(ratio7L >= 0.85 && ratio7L <= 1.15,
                   "Scenario 34a smooth radial energy continuity across 7L boundary") &&
           Require(relStds[4] <= relStds[2] + 0.05 && relStds[4] <= 0.25 && relStds[6] <= 0.08,
                   "Scenario 34a no [3L..7L] black-noise variance shell in unfiltered_direct") &&
           VerifyScenario34aGroupSpecular(h, illum, sparseMat, meanEmiss);
}

bool UploadScenario34bMultiLightCell(QrInstance instance)
{
    static constexpr uint32_t kLights = 13u;
    std::array<uint64_t, kLights> uids = {};
    std::array<float, kLights> reaches = {};
    for (uint32_t i = 0u; i < kLights; i++)
    {
        uids[i] = 34200ull + i;
        reaches[i] = 25.0f;
    }
    if (!CheckQr(qrSetLightGridReachOverrides(instance, uids.data(), reaches.data(), kLights),
                 "Scenario 34b set reach overrides"))
    {
        return false;
    }
    const float domPos[3] = { 0.0f, 9.25f, 1.95f };
    const float domCol[3] = { 0.22f, 0.22f, 0.22f };
    if (!UploadSpherical(instance, uids[0], domPos, domCol, 0.14f))
    {
        return false;
    }
    for (uint32_t i = 1u; i < kLights; i++)
    {
        const bool midTier = (i <= 6u);
        const float ang = float(i - 1u) * (6.2831853f / 12.0f);
        const float pos[3] = {
            1.8f * std::cos(ang),
            7.8f + 0.5f * std::sin(ang),
            1.55f + 0.7f * std::sin(ang * 2.0f),
        };
        const float c = midTier ? 0.048f : 0.010f;
        const float col[3] = { c, c, c };
        if (!UploadSpherical(instance, uids[i], pos, col, 0.15f))
        {
            return false;
        }
    }
    return true;
}

bool VerifyScenario34bMultiLightNoWhiteSpeckles(SmokeHarness &h,
                                                const QrDrawFrameIlluminationParams &illum)
{
    static constexpr float kEye[3] = { 0.0f, 6.2f, 1.55f };
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT);
    auto upload = [&](uint32_t) { return UploadScenario34bMultiLightCell(h.Instance()); };

    std::vector<double> samples;
    double worstMaxRatio = 0.0;
    for (uint32_t f = 0u; f < 3u; f++)
    {
        Rgba16fImage img;
        if (!h.RunFramesAndCapture((f == 0u) ? 4u : 1u, kEye, &illum, kWidth, kHeight, false, upload, img))
        {
            return false;
        }
        samples.clear();
        double maxLum = 0.0;
        for (uint32_t y = 168u; y < 192u; y++)
        {
            for (uint32_t x = 302u; x < 338u; x++)
            {
                const size_t idx = (size_t(y) * img.width + x) * 4u;
                const double lum =
                    0.2126 * img.rgba[idx + 0u] + 0.7152 * img.rgba[idx + 1u] + 0.0722 * img.rgba[idx + 2u];
                samples.push_back(lum);
                maxLum = std::max(maxLum, lum);
            }
        }
        std::nth_element(samples.begin(), samples.begin() + samples.size() / 2u, samples.end());
        const double median = samples[samples.size() / 2u];
        const double ratio = maxLum / std::max(median, 1e-6);
        worstMaxRatio = std::max(worstMaxRatio, ratio);
        std::printf("Scenario 34b [frame %u]: median=%.4f max=%.4f max/median=%.3f\n",
                    f, median, maxLum, ratio);
        if (!Require(median > 0.12 && median < 0.45 && maxLum < 0.98,
                     "Scenario 34b near-lamp wall ROI unsaturated (zero RGBA8 clipping)"))
        {
            return false;
        }
    }
    return Require(worstMaxRatio <= 2.5,
                   "Scenario 34b unfiltered_direct max/median <= 2.5x without blind-suffix white speckles");
}

bool UploadScenario34cCellBoundaryScene(QrInstance instance, QrMaterial whiteMat)
{
    QuadSpec shield = {
        whiteMat, QR_NO_MATERIAL, 0x4000000000034300ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
        { { 2.15f, 10.0f, 0.0f }, { 2.15f, 5.0f, 0.0f }, { 2.15f, 5.0f, 4.2f }, { 2.15f, 10.0f, 4.2f } },
        { -1.0f, 0.0f, 0.0f }, { 0.35f, 0.35f, 0.35f }, 0.85f, 0.0f, 0.0f, 0.0f,
        QR_GEOMETRY_TYPE_DYNAMIC,
    };
    if (!UploadQuad(instance, shield))
    {
        return false;
    }

    static constexpr uint32_t kLights = 8u;
    std::array<uint64_t, kLights> uids = {};
    std::array<float, kLights> reaches = {};
    for (uint32_t i = 0u; i < kLights; i++)
    {
        uids[i] = 34310ull + i;
        reaches[i] = (i < 4u) ? 25.0f : 2.15f;
    }
    if (!CheckQr(qrSetLightGridReachOverrides(instance, uids.data(), reaches.data(), kLights),
                 "Scenario 34c set 4-vs-8 cell reach overrides"))
    {
        return false;
    }

    const float visPos[4][3] = {
        { -1.1f, 7.6f, 1.1f }, { 1.1f, 7.6f, 1.1f },
        { -1.1f, 7.6f, 2.0f }, { 1.1f, 7.6f, 2.0f },
    };
    const float visCol[3] = { 1.00f, 1.00f, 1.00f };
    for (uint32_t i = 0u; i < 4u; i++)
    {
        if (!UploadSpherical(instance, uids[i], visPos[i], visCol, 0.16f))
        {
            return false;
        }
    }
    const float occCol[3] = { 8.0f, 8.0f, 8.0f };
    for (uint32_t i = 0u; i < 4u; i++)
    {
        const float occPos[3] = { 2.35f, 9.0f, 0.8f + 0.5f * float(i) };
        if (!UploadSpherical(instance, uids[4u + i], occPos, occCol, 0.16f))
        {
            return false;
        }
    }
    return true;
}

void MeasureScenario34cBand(const Rgba16fImage &img, uint32_t x0, uint32_t x1,
                            double &outMean, double &outHfNoise)
{
    auto lumAt = [&](uint32_t x, uint32_t y) -> double {
        const size_t idx = (size_t(y) * img.width + x) * 4u;
        return 0.2126 * img.rgba[idx + 0u] + 0.7152 * img.rgba[idx + 1u] + 0.0722 * img.rgba[idx + 2u];
    };
    double meanSum = 0.0, hfSum = 0.0;
    uint32_t cols = 0u;
    for (uint32_t x = x0; x < x1; x++)
    {
        double s1 = 0.0, diffSq = 0.0;
        for (uint32_t y = 120u; y < 240u; y++)
        {
            const double cur = lumAt(x, y);
            const double nxt = lumAt(x, y + 1u);
            s1 += cur;
            diffSq += (nxt - cur) * (nxt - cur);
        }
        meanSum += s1 / 120.0;
        hfSum += std::sqrt(diffSq / 120.0);
        cols++;
    }
    outMean = meanSum / double(std::max(cols, 1u));
    outHfNoise = hfSum / double(std::max(cols, 1u));
}

bool VerifyScenario34cCellBoundaryNoSeam(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum)
{
    static constexpr float kEye[3] = { 0.0f, 6.2f, 1.55f };
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT);
    auto upload = [&](uint32_t) { return UploadScenario34cCellBoundaryScene(h.Instance(), h.WhiteMat()); };
    Rgba16fImage img;
    if (!h.RunFramesAndCapture(4u, kEye, &illum, kWidth, kHeight, false, upload, img))
    {
        return false;
    }

    double meanFarL = 0.0, hfFarL = 0.0;
    double meanNearL = 0.0, hfNearL = 0.0;
    double meanNearR = 0.0, hfNearR = 0.0;
    double meanFarR = 0.0, hfFarR = 0.0;
    MeasureScenario34cBand(img, 232u, 256u, meanFarL, hfFarL);
    MeasureScenario34cBand(img, 312u, 320u, meanNearL, hfNearL);
    MeasureScenario34cBand(img, 320u, 328u, meanNearR, hfNearR);
    MeasureScenario34cBand(img, 384u, 408u, meanFarR, hfFarR);

    const double meanStep = std::fabs(meanNearR - meanNearL) /
                            std::max(0.5 * (meanNearL + meanNearR), 1e-5);
    const double totalHfSpan = std::fabs(hfFarR - hfFarL);
    const double seamHfJump = std::fabs(hfNearR - hfNearL);
    std::printf("Scenario 34c: mean=(farL=%.4f nearL=%.4f nearR=%.4f farR=%.4f step=%.3f) "
                "hfNoise=(farL=%.4f nearL=%.4f nearR=%.4f farR=%.4f seamJump=%.4f span=%.4f)\n",
                meanFarL, meanNearL, meanNearR, meanFarR, meanStep,
                hfFarL, hfNearL, hfNearR, hfFarR, seamHfJump, totalHfSpan);

    return Require(meanNearL > 0.10 && meanNearL < 0.75,
                   "Scenario 34c wall boundary unsaturated") &&
           Require(meanStep < 0.08 && std::fabs(meanFarL - meanFarR) / meanNearL < 0.14,
                   "Scenario 34c unbiased mean continuity across 4-light vs 8-light 2m cell plane") &&
           Require(totalHfSpan <= 0.012 || seamHfJump < 0.45 * totalHfSpan,
                   "Scenario 34c tangent jitter eliminates hard 1-pixel straight seam on 2m LightGrid plane");
}

bool UploadScenario34dCeilingProjectorAndFill(QrInstance instance, QrMaterial sparseMat, float meanEmiss)
{
    const uint64_t uids[2] = { 34400ull, 34401ull };
    const float reaches[2] = { 25.0f, 25.0f };
    if (!CheckQr(qrSetLightGridReachOverrides(instance, uids, reaches, 2u),
                 "Scenario 34d set reach overrides"))
    {
        return false;
    }

    QrTexturedAreaLightUploadInfo proj = {};
    proj.uniqueID = uids[0];
    proj.color = { { 18.0f, 18.0f, 18.0f } };
    proj.A = { { 1.0f, 0.0f, 0.0f } };
    proj.B = { { 0.0f, -1.0f, 0.0f } };
    proj.C = { { -0.5f, 9.95f, 2.95f } };
    proj.normal = { { 0.0f, 0.0f, -1.0f } };
    proj.material = sparseMat;
    proj.numVerts = 4;
    proj.uvVerts[0] = { { 0.0f, 0.0f } };
    proj.uvVerts[1] = { { 1.0f, 0.0f } };
    proj.uvVerts[2] = { { 1.0f, 1.0f } };
    proj.uvVerts[3] = { { 0.0f, 1.0f } };
    proj.area = 1.0f;
    proj.meanEmiss = meanEmiss;
    proj.angleInner = 0.0f;
    proj.angleOuter = 1.0471976f;
    proj.projector = 1.0f;
    if (!CheckQr(qrUploadTexturedAreaLight(instance, &proj), "Scenario 34d upload ceiling projector"))
    {
        return false;
    }

    const float fillPos[3] = { 0.0f, 7.6f, 1.55f };
    const float fillCol[3] = { 1.4f, 1.4f, 1.4f };
    return UploadSpherical(instance, uids[1], fillPos, fillCol, 0.16f);
}

bool VerifyScenario34dProjectorNoCloseCrescentHoles(SmokeHarness &h,
                                                    const QrDrawFrameIlluminationParams &illum,
                                                    QrMaterial sparseMat, float meanEmiss)
{
    static constexpr float kEye[3] = { 0.0f, 6.2f, 1.55f };
    auto upload = [&](uint32_t) {
        return UploadScenario34dCeilingProjectorAndFill(h.Instance(), sparseMat, meanEmiss);
    };

    Rgba16fImage dirImg, specImg;
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT);
    if (!h.RunFramesAndCapture(3u, kEye, &illum, kWidth, kHeight, false, upload, dirImg))
    {
        return false;
    }
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_UNFILTERED_SPECULAR_BIT);
    if (!h.RunFramesAndCapture(3u, kEye, &illum, kWidth, kHeight, false, upload, specImg))
    {
        return false;
    }

    const RoiStats dirStats = AnalyzeRoi(dirImg, 240u, 70u, 400u, 220u);
    const RoiStats specStats = AnalyzeRoi(specImg, 260u, 90u, 380u, 210u);
    const uint32_t dirZeros = CountRoiZeroHoles(dirImg, 240u, 70u, 400u, 220u);
    const uint32_t specZeros = CountRoiZeroHoles(specImg, 260u, 90u, 380u, 210u);
    std::printf("Scenario 34d [Projector <=3L wall]: dirMean=%.4f dirZeros=%u specMean=%.4f specZeros=%u\n",
                dirStats.meanLum, dirZeros, specStats.meanLum, specZeros);

    return Require(dirStats.meanLum > 0.08 && dirZeros == 0u,
                   "Scenario 34d masked ceiling projector causes 0 black crescent holes in unfiltered_direct") &&
           Require(specStats.meanLum > 0.05 && specZeros == 0u,
                   "Scenario 34d masked ceiling projector causes 0 black crescent holes in unfiltered_specular");
}

bool RunScenario34DirectSmoothnessNoStepsOrSpeckles(SmokeHarness &h)
{
    QrMaterial sparseMat = QR_NO_MATERIAL;
    float meanEmiss = 0.0f;
    if (!CreateScenario34SparseDiskMaterial(h.Instance(), sparseMat, meanEmiss))
    {
        return false;
    }

    QrDrawFrameIlluminationParams illumRestir = MakeW36FullStackIllum(h, 1u);
    illumRestir.denoiserEnabled = QR_FALSE;
    illumRestir.restirEnabled = QR_TRUE;
    illumRestir.restirAdaptive = 0u;
    illumRestir.restirCandidates = 8u;
    illumRestir.neeLightSamples = 1u;

    QrDrawFrameIlluminationParams illumAdaptive = illumRestir;
    illumAdaptive.restirAdaptive = 1u;

    h.ResetSkyAppearance();
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    h.SetSuppressAutoEyeJitter(true);
    h.SetForceAntiFirefly(false);

    bool ok = UploadScenario34Hall(h.Instance(), h.WhiteMat()) &&
              FlushScenario21LightingCaches(h) &&
              VerifyScenario34aSparseLampSweep(h, illumRestir, sparseMat, meanEmiss) &&
              FlushScenario21LightingCaches(h) &&
              VerifyScenario34bMultiLightNoWhiteSpeckles(h, illumRestir) &&
              FlushScenario21LightingCaches(h) &&
              VerifyScenario34cCellBoundaryNoSeam(h, illumAdaptive) &&
              FlushScenario21LightingCaches(h) &&
              VerifyScenario34dProjectorNoCloseCrescentHoles(h, illumRestir, sparseMat, meanEmiss);

    h.SetDebugDrawFlags(0u);
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const uint64_t dummyUid = 34100ull;
    const float dummyReach = 1.0f;
    (void)qrSetLightGridReachOverrides(h.Instance(), &dummyUid, &dummyReach, 0u);
    qrDestroyMaterial(h.Instance(), sparseMat);
    const bool restored = h.RestoreScene();
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 34 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario32Room(QrInstance instance, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 32 begin static geometries"))
    {
        return false;
    }

    constexpr float kX0 = 176.0f;
    constexpr float kX1 = 184.0f;
    constexpr float kY0 = 0.0f;
    constexpr float kY1 = 6.0f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 3.4f;
    constexpr uint32_t kCluster = 3u;
    const std::array<QuadSpec, 6> walls = { {
        { whiteMat, QR_NO_MATERIAL, 32100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.50f, 0.46f, 0.42f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 32101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 0.50f, 0.48f, 0.46f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 32102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.55f, 0.48f, 0.42f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 32103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.52f, 0.48f, 0.44f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 32104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 0.56f, 0.52f, 0.46f }, 0.85f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 32105ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.50f, 0.48f, 0.45f }, 0.85f, 0.0f, 0.0f, 0.0f },
    } };
    bool ok = true;
    for (const QuadSpec &q : walls)
    {
        ok = ok && UploadScenario31Quad(instance, q, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kCluster);
    }
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 32 submit static geometries");
}

bool CheckScenario32Mode(SmokeHarness &h, float fixedAlbedo, const char *label)
{
    const float eye[3] = { 180.0f, 0.5f, 1.65f };
    const float lampA[3] = { 178.4f, 3.6f, 2.75f };
    const float colA[3] = { 18.0f, 16.0f, 13.0f };
    const float lampB[3] = { 181.8f, 2.5f, 2.40f };
    const float colB[3] = { 8.0f, 9.0f, 11.0f };
    const float nailCol[3] = { 10.0f, 10.0f, 12.0f };

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.enableSecondBounceForIndirect = QR_TRUE;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeRays = 32u;
    illum.fixedAlbedo = fixedAlbedo;

    uint64_t nailUid = 0ull;
    float nailY = 3.0f;
    auto upload = [&](uint32_t) -> bool {
        const bool baseOk = UploadSpherical(h.Instance(), 32010ull, lampA, colA, 0.30f) &&
                            UploadSpherical(h.Instance(), 32011ull, lampB, colB, 0.25f);
        if (!baseOk || nailUid == 0ull)
        {
            return baseOk;
        }
        const float nailPos[3] = { 180.0f, nailY, 1.65f };
        return UploadSpherical(h.Instance(), nailUid, nailPos, nailCol, 0.15f);
    };

    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetAdaptedLuminance(0.18f);
    Rgba16fImage baseImg, nailImg;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(20u, eye, &illum, kWidth, kHeight, false, upload, baseImg);
    nailUid = 32099ull;
    for (int f = 0; ok && f < 5; f++)
    {
        nailY = 3.0f + 0.6f * float(f);
        ok = h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, nailImg);
    }

    nailUid = 0ull;
    static constexpr uint32_t kPostSteps[5] = { 1u, 1u, 1u, 2u, 4u };
    std::array<Rgba16fImage, 5> postImgs;
    for (size_t i = 0u; ok && i < postImgs.size(); i++)
    {
        ok = h.RunFramesAndCapture(kPostSteps[i], eye, &illum, kWidth, kHeight, false, upload, postImgs[i]);
    }
    if (!ok)
    {
        return false;
    }

    const RoiStats baseRoi = AnalyzeRoi(baseImg, 280u, 140u, 360u, 220u);
    const RoiStats nailRoi = AnalyzeRoi(nailImg, 280u, 140u, 360u, 220u);
    double minPostLum = 1e9;
    for (const Rgba16fImage &img : postImgs)
    {
        const RoiStats st = AnalyzeRoi(img, 280u, 140u, 360u, 220u);
        if (st.nonFiniteCount != 0u)
        {
            return false;
        }
        minPostLum = std::min(minPostLum, st.meanLum);
    }
    const RoiStats finalRoi = AnalyzeRoi(postImgs.back(), 280u, 140u, 360u, 220u);
    const double nailDelta = nailRoi.meanLum - baseRoi.meanLum;
    std::printf(
        "Scenario 32 [%s]: base=%.4f nail=%.4f (d=%.4f) minPost=%.4f (%.2fx) final=%.4f\n",
        label, baseRoi.meanLum, nailRoi.meanLum, nailDelta, minPostLum,
        minPostLum / std::max(baseRoi.meanLum, 1e-4), finalRoi.meanLum);

    const std::string pfx = std::string("Scenario 32 ") + label;
    return Require(baseRoi.meanLum > 0.05 && nailDelta > 0.03,
                   (pfx + " moving nail light visibly brightens lit wall").c_str()) &&
           Require(minPostLum >= 0.85 * baseRoi.meanLum,
                   (pfx + " extinguished nail light leaves no dark spot/halo").c_str()) &&
           Require(std::fabs(finalRoi.meanLum - baseRoi.meanLum) < 0.18 * nailDelta + 0.02,
                   (pfx + " post-extinguish wall recovers cleanly to baseline").c_str());
}

bool UploadScenario32Baffles(QrInstance instance, QrMaterial whiteMat)
{
    const std::array<QuadSpec, 4> baffles = { {
        { whiteMat, QR_NO_MATERIAL, 0x4000000000032201ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 177.6f, 0.0f, 0.0f }, { 177.6f, 4.5f, 0.0f }, { 177.6f, 4.5f, 3.4f }, { 177.6f, 0.0f, 3.4f } },
          { 1.0f, 0.0f, 0.0f }, { 0.50f, 0.48f, 0.44f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, 0x4000000000032202ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 177.6f, 4.5f, 0.0f }, { 177.6f, 0.0f, 0.0f }, { 177.6f, 0.0f, 3.4f }, { 177.6f, 4.5f, 3.4f } },
          { -1.0f, 0.0f, 0.0f }, { 0.50f, 0.48f, 0.44f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, 0x4000000000032203ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 182.4f, 4.5f, 0.0f }, { 182.4f, 0.0f, 0.0f }, { 182.4f, 0.0f, 3.4f }, { 182.4f, 4.5f, 3.4f } },
          { -1.0f, 0.0f, 0.0f }, { 0.50f, 0.48f, 0.44f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
        { whiteMat, QR_NO_MATERIAL, 0x4000000000032204ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 182.4f, 0.0f, 0.0f }, { 182.4f, 4.5f, 0.0f }, { 182.4f, 4.5f, 3.4f }, { 182.4f, 0.0f, 3.4f } },
          { 1.0f, 0.0f, 0.0f }, { 0.50f, 0.48f, 0.44f }, 0.85f, 0.0f, 0.0f, 0.0f,
          QR_GEOMETRY_TYPE_DYNAMIC },
    } };
    bool ok = true;
    for (const QuadSpec &q : baffles)
    {
        ok = ok && UploadQuad(instance, q);
    }
    return ok;
}

bool MeasureScenario32MinPostLum(const std::array<Rgba16fImage, 5> &postImgs, double &outMinPost)
{
    outMinPost = 1e9;
    for (const Rgba16fImage &img : postImgs)
    {
        const RoiStats st = AnalyzeRoi(img, 280u, 140u, 360u, 220u);
        if (st.nonFiniteCount != 0u)
        {
            return false;
        }
        outMinPost = std::min(outMinPost, st.meanLum);
    }
    return true;
}

bool CheckScenario32IndirectWall(SmokeHarness &h)
{
    const float eye[3] = { 180.0f, 0.5f, 1.65f };
    const float lampA[3] = { 176.8f, 1.2f, 2.2f };
    const float colA[3] = { 32.0f, 28.0f, 24.0f };
    const float lampB[3] = { 183.2f, 1.2f, 2.2f };
    const float colB[3] = { 28.0f, 26.0f, 24.0f };
    const float nailCol[3] = { 10.0f, 10.0f, 12.0f };

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.enableSecondBounceForIndirect = QR_TRUE;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeRays = 32u;

    uint64_t nailUid = 0ull;
    float nailY = 3.0f;
    auto upload = [&](uint32_t) -> bool {
        const bool baseOk = UploadScenario32Baffles(h.Instance(), h.WhiteMat()) &&
                            UploadSpherical(h.Instance(), 32020ull, lampA, colA, 0.30f) &&
                            UploadSpherical(h.Instance(), 32021ull, lampB, colB, 0.30f);
        if (!baseOk || nailUid == 0ull)
        {
            return baseOk;
        }
        const float nailPos[3] = { 180.0f, nailY, 1.65f };
        return UploadSpherical(h.Instance(), nailUid, nailPos, nailCol, 0.15f);
    };

    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetAdaptedLuminance(0.18f);
    Rgba16fImage baseImg, nailImg;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(24u, eye, &illum, kWidth, kHeight, false, upload, baseImg);
    nailUid = 32098ull;
    for (int f = 0; ok && f < 5; f++)
    {
        nailY = 3.0f + 0.6f * float(f);
        ok = h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, nailImg);
    }

    nailUid = 0ull;
    static constexpr uint32_t kPostSteps[5] = { 1u, 1u, 1u, 2u, 4u };
    std::array<Rgba16fImage, 5> postImgs;
    for (size_t i = 0u; ok && i < postImgs.size(); i++)
    {
        ok = h.RunFramesAndCapture(kPostSteps[i], eye, &illum, kWidth, kHeight, false, upload, postImgs[i]);
    }
    double minPostLum = 1e9;
    if (!ok || !MeasureScenario32MinPostLum(postImgs, minPostLum))
    {
        return false;
    }

    const RoiStats baseRoi = AnalyzeRoi(baseImg, 280u, 140u, 360u, 220u);
    const RoiStats nailRoi = AnalyzeRoi(nailImg, 280u, 140u, 360u, 220u);
    const RoiStats finalRoi = AnalyzeRoi(postImgs.back(), 280u, 140u, 360u, 220u);
    const double nailDelta = nailRoi.meanLum - baseRoi.meanLum;
    std::printf(
        "Scenario 32 [gi-wall]: base=%.4f nail=%.4f (d=%.4f) minPost=%.4f (%.2fx) final=%.4f\n",
        baseRoi.meanLum, nailRoi.meanLum, nailDelta, minPostLum,
        minPostLum / std::max(baseRoi.meanLum, 1e-4), finalRoi.meanLum);

    return Require(baseRoi.meanLum > 0.05 && nailDelta > 0.03,
                   "Scenario 32 gi-wall moving nail light visibly brightens indirect-lit wall") &&
           Require(minPostLum >= 0.85 * baseRoi.meanLum,
                   "Scenario 32 gi-wall extinguished nail light leaves no dark spot/halo") &&
           Require(std::fabs(finalRoi.meanLum - baseRoi.meanLum) < 0.18 * nailDelta + 0.02,
                   "Scenario 32 gi-wall post-extinguish wall recovers cleanly to baseline");
}

bool UploadScenario32TinyNailMesh(QrInstance instance, QrMaterial whiteMat, float yCenter)
{
    constexpr float kHx = 0.04f;
    constexpr float kHy = 0.15f;
    constexpr float kHz = 0.04f;
    const float cx = 180.0f;
    const float cz = 1.65f;
    QrVertex verts[8] = {};
    for (int i = 0; i < 8; i++)
    {
        verts[i].position[0] = cx + ((i & 1) ? kHx : -kHx);
        verts[i].position[1] = yCenter + ((i & 2) ? kHy : -kHy);
        verts[i].position[2] = cz + ((i & 4) ? kHz : -kHz);
        verts[i].normal[1] = (i & 2) ? 1.0f : -1.0f;
        verts[i].texCoord[0] = float(i & 1);
        verts[i].texCoord[1] = float((i >> 2) & 1);
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 3u;
    }
    static constexpr uint32_t kIndices[36] = {
        0, 2, 3, 0, 3, 1, 4, 5, 7, 4, 7, 6,
        0, 1, 5, 0, 5, 4, 2, 6, 7, 2, 7, 3,
        0, 4, 6, 0, 6, 2, 1, 3, 7, 1, 7, 5,
    };
    QrGeometryUploadInfo geom = {};
    geom.uniqueID = 0x4000000000032300ull;
    geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 8;
    geom.pVertices = verts;
    geom.indexCount = 36;
    geom.pIndices = kIndices;
    geom.layerColors[0] = { 0.45f, 0.42f, 0.40f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = whiteMat;
    geom.geomMaterial.layerMaterials[1] = QR_NO_MATERIAL;
    geom.geomMaterial.layerMaterials[2] = QR_NO_MATERIAL;
    geom.defaultRoughness = 0.6f;
    geom.defaultMetallicity = 0.8f;
    MakeIdentityTransform(geom.transform);
    return CheckQr(qrUploadGeometry(instance, &geom), "Scenario 32 upload tiny nail mesh");
}

bool VerifyScenario32FlyingNailGiResults(const RoiStats &baseRoi, const RoiStats &nailRoi,
                                          const RoiStats &finalRoi, double minFlightLum,
                                          double minPostLum, const char *label)
{
    const double nailDelta = nailRoi.meanLum - baseRoi.meanLum;
    std::printf(
        "Scenario 32 [nail-gi-%s]: base=%.4f minFlight=%.4f nail=%.4f (d=%.4f) minPost=%.4f (%.2fx) final=%.4f\n",
        label, baseRoi.meanLum, minFlightLum, nailRoi.meanLum, nailDelta, minPostLum,
        minPostLum / std::max(baseRoi.meanLum, 1e-4), finalRoi.meanLum);

    const std::string pfx = std::string("Scenario 32 nail-gi-") + label;
    return Require(baseRoi.meanLum > 0.05 && nailDelta > 0.02,
                   (pfx + " flying nail light visibly brightens GI wall").c_str()) &&
           Require(minFlightLum >= 0.90 * baseRoi.meanLum,
                   (pfx + " flying nail keeps multi-bounce GI active in flight").c_str()) &&
           Require(minPostLum >= 0.90 * baseRoi.meanLum,
                   (pfx + " extinguished flying nail leaves no dark spot").c_str()) &&
           Require(std::fabs(finalRoi.meanLum - baseRoi.meanLum) < 0.18 * nailDelta + 0.02,
                   (pfx + " post-extinguish GI wall recovers cleanly to baseline").c_str());
}

bool CheckScenario32FlyingNailGiWall(SmokeHarness &h, float fixedAlbedo, const char *label)
{
    const float eye[3] = { 180.0f, 0.5f, 1.65f };
    const float lampA[3] = { 176.8f, 1.2f, 2.2f };
    const float colA[3] = { 32.0f, 28.0f, 24.0f };
    const float lampB[3] = { 183.2f, 1.2f, 2.2f };
    const float colB[3] = { 28.0f, 26.0f, 24.0f };
    const float nailCol[3] = { 3.2f, 3.5f, 4.2f };

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.enableSecondBounceForIndirect = QR_TRUE;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeRays = 32u;
    illum.fixedAlbedo = fixedAlbedo;

    uint64_t nailUid = 0ull;
    float nailY = 2.6f;
    auto upload = [&](uint32_t) -> bool {
        const bool baseOk = UploadScenario32Baffles(h.Instance(), h.WhiteMat()) &&
                            UploadSpherical(h.Instance(), 32030ull, lampA, colA, 0.30f) &&
                            UploadSpherical(h.Instance(), 32031ull, lampB, colB, 0.30f);
        if (!baseOk || nailUid == 0ull)
        {
            return baseOk;
        }
        const float nailPos[3] = { 180.0f, nailY, 1.65f };
        return UploadScenario32TinyNailMesh(h.Instance(), h.WhiteMat(), nailY) &&
               UploadSpherical(h.Instance(), nailUid, nailPos, nailCol, 0.10f);
    };

    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetAdaptedLuminance(0.18f);
    Rgba16fImage baseImg, flightImg;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(24u, eye, &illum, kWidth, kHeight, false, upload, baseImg);
    nailUid = 32097ull;
    double minFlightLum = 1e9;
    for (int f = 0; ok && f < 5; f++)
    {
        nailY = 2.6f + 0.7f * float(f);
        ok = h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, flightImg);
        if (ok)
        {
            minFlightLum = std::min(minFlightLum, AnalyzeRoi(flightImg, 280u, 140u, 360u, 220u).meanLum);
        }
    }

    nailUid = 0ull;
    static constexpr uint32_t kPostSteps[5] = { 1u, 1u, 1u, 2u, 4u };
    std::array<Rgba16fImage, 5> postImgs;
    for (size_t i = 0u; ok && i < postImgs.size(); i++)
    {
        ok = h.RunFramesAndCapture(kPostSteps[i], eye, &illum, kWidth, kHeight, false, upload, postImgs[i]);
    }
    double minPostLum = 1e9;
    if (!ok || !MeasureScenario32MinPostLum(postImgs, minPostLum))
    {
        return false;
    }

    return VerifyScenario32FlyingNailGiResults(
        AnalyzeRoi(baseImg, 280u, 140u, 360u, 220u),
        AnalyzeRoi(flightImg, 280u, 140u, 360u, 220u),
        AnalyzeRoi(postImgs.back(), 280u, 140u, 360u, 220u),
        minFlightLum, minPostLum, label);
}

bool RunScenario32ExtinguishedDlightNoDarkSpot(SmokeHarness &h)
{
    h.SetSuppressAutoEyeJitter(true);
    const float darkSky[3] = { 0.0f, 0.0f, 0.0f };
    h.SetSkyAppearance(darkSky, 0.0f, 1.0f);
    const bool ok = UploadScenario32Room(h.Instance(), h.WhiteMat()) &&
                    CheckScenario32Mode(h, 0.0f, "tex") &&
                    CheckScenario32Mode(h, 0.5f, "grey") &&
                    CheckScenario32IndirectWall(h) &&
                    CheckScenario32FlyingNailGiWall(h, 0.0f, "tex") &&
                    CheckScenario32FlyingNailGiWall(h, 0.5f, "grey");
    h.SetAdaptedLuminance(0.25f);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 32 zero Vulkan/NVRHI validation errors");
}

bool CreateScenario33FloorMat(QrInstance instance, float roughness, QrMaterial *outMat)
{
    constexpr uint32_t kSize = 32u;
    std::vector<uint8_t> albedo(size_t(kSize) * kSize * 4u, 255u);
    std::vector<uint8_t> rme(size_t(kSize) * kSize * 4u, 255u);
    const uint8_t rByte = static_cast<uint8_t>(std::lround(std::clamp(roughness, 0.0f, 1.0f) * 255.0f));
    for (size_t i = 0u; i < size_t(kSize) * kSize; i++)
    {
        // Dark saturated copper/rust (linear ~ (0.14, 0.04, 0.02)).
        albedo[i * 4u + 0u] = 105u;
        albedo[i * 4u + 1u] = 58u;
        albedo[i * 4u + 2u] = 38u;
        albedo[i * 4u + 3u] = 255u;
        rme[i * 4u + 0u] = rByte;
        rme[i * 4u + 1u] = 0u;
        rme[i * 4u + 2u] = 0u;
        rme[i * 4u + 3u] = 255u;
    }
    QrMaterialCreateInfo info = {};
    info.size = { kSize, kSize };
    info.textures.pDataAlbedoAlpha = albedo.data();
    info.textures.pDataRoughnessMetallicEmission = rme.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    return CheckQr(qrCreateMaterial(instance, &info, outMat), "create Scenario 33 copper material");
}

bool UploadScenario33Room(QrInstance instance, QrMaterial r80Mat, QrMaterial r100Mat,
                          QrMaterial r20Mat, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 33 begin static geometries"))
    {
        return false;
    }
    constexpr float kX0 = 238.2f;
    constexpr float kX1 = 241.8f;
    constexpr float kY0 = 0.0f;
    constexpr float kY1 = 5.8f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 2.8f;
    constexpr uint32_t kCluster = 4u;
    const std::array<QuadSpec, 8> quads = { {
        // Floor strips: left r=0.80, center glossy r=0.20, right r=1.00.
        { r80Mat, QR_NO_MATERIAL, 33100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { 239.5f, kY0, kZ0 }, { 239.5f, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, 0.80f, 0.0f, 0.0f, 0.0f },
        { r20Mat, QR_NO_MATERIAL, 33101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 239.5f, kY0, kZ0 }, { 240.5f, kY0, kZ0 }, { 240.5f, kY1, kZ0 }, { 239.5f, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, 0.20f, 0.0f, 0.0f, 0.0f },
        { r100Mat, QR_NO_MATERIAL, 33102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 240.5f, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { 240.5f, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 1.0f, 1.0f, 1.0f }, 1.00f, 0.0f, 0.0f, 0.0f },
        // Ceiling, dark red grazing left wall, right wall, back wall, front wall.
        { r80Mat, QR_NO_MATERIAL, 33103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 1.0f, 1.0f, 1.0f }, 0.80f, 0.0f, 0.0f, 0.0f },
        { r80Mat, QR_NO_MATERIAL, 33104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 1.0f, 0.72f, 0.58f }, 0.80f, 0.0f, 0.0f, 0.0f },
        { r80Mat, QR_NO_MATERIAL, 33105ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, 0.80f, 0.0f, 0.0f, 0.0f },
        { r80Mat, QR_NO_MATERIAL, 33106ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 1.0f, 1.0f, 1.0f }, 0.80f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 33107ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.14f, 0.05f, 0.02f }, 0.85f, 0.0f, 0.0f, 0.0f },
    } };
    bool ok = true;
    for (const QuadSpec &q : quads)
    {
        ok = ok && UploadScenario31Quad(instance, q, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kCluster);
    }
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 33 submit static geometries");
}

bool UploadScenario33TeleporterLight(QrInstance instance, QrMaterial whiteMat)
{
    QrTexturedAreaLightUploadInfo panel = {};
    panel.uniqueID = 33050ull;
    panel.color = { { 16.0f, 16.0f, 16.0f } };
    panel.A = { { 1.2f, 0.0f, 0.0f } };
    panel.B = { { 0.0f, 0.0f, 1.8f } };
    panel.C = { { 239.4f, 5.75f, 0.35f } };
    panel.normal = { { 0.0f, -1.0f, 0.0f } };
    panel.area = 1.2f * 1.8f;
    panel.numVerts = 4;
    panel.uvVerts[0] = { { 0.0f, 0.0f } };
    panel.uvVerts[1] = { { 1.0f, 0.0f } };
    panel.uvVerts[2] = { { 1.0f, 1.0f } };
    panel.uvVerts[3] = { { 0.0f, 1.0f } };
    panel.material = whiteMat;
    panel.meanEmiss = 1.0f;
    return CheckQr(qrUploadTexturedAreaLight(instance, &panel), "Scenario 33 upload teleporter DTAL");
}

bool VerifyScenario33Mode(SmokeHarness &h, QrTonemapMode mode, const char *label)
{
    const float eye[3] = { 240.0f, 0.4f, 1.05f };
    QrDrawFrameIlluminationParams illumOn = MakeW36FullStackIllum(h, 1u);
    illumOn.enableSecondBounceForIndirect = QR_TRUE;
    illumOn.finalGatherEnabled = 1u;
    illumOn.lightVolumeEnabled = 1u;
    illumOn.radianceCacheEnabled = 1u;
    illumOn.lightVolumeRays = 32u;
    QrDrawFrameIlluminationParams illumOff = illumOn;
    illumOff.finalGatherEnabled = 0u;
    QrDrawFrameIlluminationParams illumGrey = illumOn;
    illumGrey.fixedAlbedo = 0.5f;

    auto upload = [&](uint32_t) -> bool {
        return UploadScenario33TeleporterLight(h.Instance(), h.WhiteMat());
    };

    h.SetTonemapMode(mode);
    h.SetAdaptedLuminance(0.25f);
    h.SetDebugDrawFlags(0u);
    Rgba16fImage imgOn, imgOff, imgSpec, imgGrey;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(12u, eye, &illumOn, kWidth, kHeight, false, upload, imgOn) &&
              h.RunFramesAndCapture(12u, eye, &illumOff, kWidth, kHeight, false, upload, imgOff);
    h.SetDebugDrawFlags(QR_DEBUG_DRAW_ONLY_SPECULAR_BIT);
    ok = ok && h.RunFramesAndCapture(8u, eye, &illumOn, kWidth, kHeight, false, upload, imgSpec);
    h.SetDebugDrawFlags(0u);
    ok = ok && h.RunFramesAndCapture(8u, eye, &illumGrey, kWidth, kHeight, false, upload, imgGrey);
    if (!ok)
    {
        return false;
    }

    const RoiStats f80On = AnalyzeRoi(imgOn, 210u, 255u, 275u, 295u);
    const RoiStats f80Off = AnalyzeRoi(imgOff, 210u, 255u, 275u, 295u);
    const RoiStats f100On = AnalyzeRoi(imgOn, 365u, 255u, 430u, 295u);
    const RoiStats f100Off = AnalyzeRoi(imgOff, 365u, 255u, 430u, 295u);
    const RoiStats wallOn = AnalyzeRoi(imgOn, 85u, 130u, 175u, 220u);
    const RoiStats wallOff = AnalyzeRoi(imgOff, 85u, 130u, 175u, 220u);
    const RoiStats spGloss = AnalyzeRoi(imgSpec, 295u, 255u, 345u, 295u);
    const RoiStats spMatte = AnalyzeRoi(imgSpec, 210u, 255u, 275u, 295u);
    const RoiStats grey80 = AnalyzeRoi(imgGrey, 210u, 255u, 275u, 295u);

    const double ratio80 = f80On.meanLum / std::max(f80Off.meanLum, 1e-4);
    const double ratio100 = f100On.meanLum / std::max(f100Off.meanLum, 1e-4);
    const double rb80On = f80On.meanR / std::max(f80On.meanB, 1e-5);
    const double rb80Off = f80Off.meanR / std::max(f80Off.meanB, 1e-5);
    const double rbWallOn = wallOn.meanR / std::max(wallOn.meanB, 1e-5);
    const double rbWallOff = wallOff.meanR / std::max(wallOff.meanB, 1e-5);
    const double glossSpecRatio = SrgbToLinear(spGloss.meanLum) / std::max(SrgbToLinear(spMatte.meanLum), 1e-6);

    std::printf(
        "Scenario 33 [%s]: f80 on=%.3f/off=%.3f (%.2fx RB %.2f vs %.2f) "
        "f100=%.3f/%.3f (%.2fx) wallRB %.2f vs %.2f glossSep=%.2fx grey80=%.3f\n",
        label, f80On.meanLum, f80Off.meanLum, ratio80, rb80On, rb80Off,
        f100On.meanLum, f100Off.meanLum, ratio100, rbWallOn, rbWallOff, glossSpecRatio, grey80.meanLum);

    const std::string pfx = std::string("Scenario 33 ") + label;
    return Require(ratio80 <= 1.50 && ratio100 <= 1.50,
                   (pfx + " FG ON grazing rough copper floor has no white film blowout").c_str()) &&
           Require(rb80On >= 0.72 * rb80Off && rbWallOn >= 0.72 * rbWallOff,
                   (pfx + " FG ON preserves warm copper/red chroma on grazing rough surfaces").c_str()) &&
           Require(glossSpecRatio > 4.0,
                   (pfx + " glossy floor strip stays >4x brighter than rough matte floor in specular").c_str()) &&
           Require(grey80.nonFiniteCount == 0u && grey80.meanLum < 0.85,
                   (pfx + " grey view remains neutral without white wash").c_str());
}

bool RunScenario33FgRoughDielectricNoWhiteFilm(SmokeHarness &h)
{
    QrMaterial r80Mat = QR_NO_MATERIAL;
    QrMaterial r100Mat = QR_NO_MATERIAL;
    QrMaterial r20Mat = QR_NO_MATERIAL;
    if (!CreateScenario33FloorMat(h.Instance(), 0.80f, &r80Mat) ||
        !CreateScenario33FloorMat(h.Instance(), 1.00f, &r100Mat) ||
        !CreateScenario33FloorMat(h.Instance(), 0.20f, &r20Mat))
    {
        return false;
    }

    const float darkSky[3] = { 0.0f, 0.0f, 0.0f };
    h.SetSkyAppearance(darkSky, 0.0f, 1.0f);
    h.SetSuppressAutoEyeJitter(true);
    bool ok = UploadScenario33Room(h.Instance(), r80Mat, r100Mat, r20Mat, h.WhiteMat()) &&
              VerifyScenario33Mode(h, QR_TONEMAP_MODE_Q2RTX, "Q2RTX") &&
              VerifyScenario33Mode(h, QR_TONEMAP_MODE_AGX, "AgX") &&
              VerifyScenario33Mode(h, QR_TONEMAP_MODE_SDR, "SDR");

    if (ok)
    {
        const float eye[3] = { 240.0f, 0.4f, 1.05f };
        QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
        illum.finalGatherEnabled = 1u;
        illum.lightVolumeEnabled = 1u;
        illum.radianceCacheEnabled = 1u;
        auto upload = [&](uint32_t) -> bool {
            return UploadScenario33TeleporterLight(h.Instance(), h.WhiteMat());
        };
        h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
        h.StartLinearEyeMotionY(0.03f);
        Rgba16fImage m0, m1;
        ok = h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, upload, m0) &&
             h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, m1);
        h.StopLinearEyeMotionY();
        if (ok)
        {
            const TemporalDiffStats dt = AnalyzeTemporalDiffRoi(m0, m1, 210u, 255u, 430u, 295u);
            std::printf("Scenario 33 [Q2RTX motion]: meanAbsDiff=%.4f\n", dt.meanAbsLumDiff);
            ok = Require(dt.meanAbsLumDiff < 0.04, "Scenario 33 grazing floor motion stability clean");
        }
    }

    h.SetDebugDrawFlags(0u);
    h.SetAdaptedLuminance(0.25f);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    qrDestroyMaterial(h.Instance(), r80Mat);
    qrDestroyMaterial(h.Instance(), r100Mat);
    qrDestroyMaterial(h.Instance(), r20Mat);
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 33 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario34SkylightCeiling(QrInstance instance, QrMaterial whiteMat)
{
    constexpr float kX0 = 315.0f;
    constexpr float kX1 = 325.0f;
    constexpr float kY0 = -2.0f;
    constexpr float kY1 = 20.0f;
    constexpr float kZ1 = 6.0f;
    constexpr float kSX0 = 318.0f;
    constexpr float kSX1 = 322.0f;
    constexpr float kSY0 = 8.0f;
    constexpr float kSY1 = 14.0f;
    constexpr uint32_t kCluster = 5u;

    auto ceilQuad = [&](uint64_t id, float xa, float xb, float ya, float yb,
                        QrGeometryPrimaryVisibilityType vis) -> bool {
        QuadSpec q = {};
        q.mat0 = whiteMat;
        q.uniqueID = id;
        q.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        q.pts[0][0] = xa; q.pts[0][1] = yb; q.pts[0][2] = kZ1;
        q.pts[1][0] = xb; q.pts[1][1] = yb; q.pts[1][2] = kZ1;
        q.pts[2][0] = xb; q.pts[2][1] = ya; q.pts[2][2] = kZ1;
        q.pts[3][0] = xa; q.pts[3][1] = ya; q.pts[3][2] = kZ1;
        q.normal[2] = -1.0f;
        const float alb = (vis == QR_GEOMETRY_VISIBILITY_TYPE_SKY) ? 1.0f : 0.16f;
        q.color[0] = alb;
        q.color[1] = alb * 0.96f;
        q.color[2] = alb * 0.92f;
        q.roughness = 0.88f;
        return UploadScenario31Quad(instance, q, vis, kCluster);
    };

    return ceilQuad(34110ull, kX0, kX1, kY0, kSY0, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0) &&
           ceilQuad(34111ull, kX0, kX1, kSY1, kY1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0) &&
           ceilQuad(34112ull, kX0, kSX0, kSY0, kSY1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0) &&
           ceilQuad(34113ull, kSX1, kX1, kSY0, kSY1, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0) &&
           ceilQuad(34114ull, kSX0, kSX1, kSY0, kSY1, QR_GEOMETRY_VISIBILITY_TYPE_SKY);
}

bool UploadScenario34SkylightHall(QrInstance instance, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 34 begin static geometries"))
    {
        return false;
    }
    constexpr float kX0 = 315.0f;
    constexpr float kX1 = 325.0f;
    constexpr float kY0 = -2.0f;
    constexpr float kY1 = 20.0f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 6.0f;
    constexpr uint32_t kCluster = 5u;

    const std::array<QuadSpec, 5> shell = { {
        { whiteMat, QR_NO_MATERIAL, 34100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.14f, 0.13f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 34101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 34102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 34103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 0.18f, 0.17f, 0.15f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 34104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.15f, 0.14f, 0.13f }, 0.88f, 0.0f, 0.0f, 0.0f },
    } };

    bool ok = true;
    for (const QuadSpec &q : shell)
    {
        ok = ok && UploadScenario31Quad(instance, q, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kCluster);
    }
    ok = ok && UploadScenario34SkylightCeiling(instance, whiteMat);
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 34 submit static geometries");
}

struct Scenario34LightState
{
    bool  explosionOn = false;
    float explosionScale = 0.0f;
    bool  nailOn = false;
    float nailY = 17.5f;
    bool  muzzleOn = false;
};

bool UploadScenario34Lights(QrInstance instance, const Scenario34LightState &st)
{
    const float fillPos[3] = { 316.2f, 17.5f, 2.2f };
    const float fillCol[3] = { 3.5f, 3.2f, 2.8f };
    if (!UploadSpherical(instance, 34200ull, fillPos, fillCol, 0.30f))
    {
        return false;
    }
    if (st.explosionOn && st.explosionScale > 0.0f)
    {
        const float expPos[3] = { 320.0f, 19.3f, 2.4f };
        const float expCol[3] = { 12.0f * st.explosionScale, 7.5f * st.explosionScale, 3.0f * st.explosionScale };
        if (!UploadSpherical(instance, 34201ull, expPos, expCol, 0.25f))
        {
            return false;
        }
    }
    if (st.nailOn)
    {
        const float nailPos[3] = { 320.0f, st.nailY, 2.0f };
        const float nailCol[3] = { 0.10f, 0.10f, 0.10f };
        if (!UploadSpherical(instance, 34202ull, nailPos, nailCol, 0.08f))
        {
            return false;
        }
    }
    if (st.muzzleOn)
    {
        const float muzPos[3] = { 320.0f, 0.8f, 1.8f };
        const float muzCol[3] = { 42.0f, 28.0f, 12.0f };
        if (!UploadSpherical(instance, 34203ull, muzPos, muzCol, 0.18f))
        {
            return false;
        }
    }
    return true;
}

struct Scenario34ExpMetrics
{
    double minWall = 1e9;
    double minCeil = 1e9;
    double lastWall = 0.0;
};

bool MeasureScenario34PostExpAndNail(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                     const float eye[3], Scenario34LightState &st,
                                     Scenario34ExpMetrics &expOut, double &minNailWall)
{
    auto upload = [&](uint32_t) -> bool { return UploadScenario34Lights(h.Instance(), st); };
    Rgba16fImage tmpImg;
    static constexpr uint32_t kPostSteps[4] = { 1u, 1u, 2u, 4u };
    for (uint32_t step : kPostSteps)
    {
        if (!h.RunFramesAndCapture(step, eye, &illum, kWidth, kHeight, false, upload, tmpImg))
        {
            return false;
        }
        const RoiStats w = AnalyzeRoi(tmpImg, 260u, 145u, 380u, 215u);
        const RoiStats c = AnalyzeRoi(tmpImg, 250u, 75u, 390u, 115u);
        expOut.minWall = std::min(expOut.minWall, w.meanLum);
        expOut.minCeil = std::min(expOut.minCeil, c.meanLum);
        expOut.lastWall = w.meanLum;
        if (!Require(w.nonFiniteCount == 0u && c.nonFiniteCount == 0u,
                     "Scenario 34 post-explosion pixels finite"))
        {
            return false;
        }
    }
    st.nailOn = true;
    for (int f = 0; f < 4; f++)
    {
        st.nailY = 18.0f + 0.6f * float(f);
        if (!h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, tmpImg))
        {
            return false;
        }
    }
    st.nailOn = false;
    minNailWall = 1e9;
    static constexpr uint32_t kNailPost[3] = { 1u, 1u, 2u };
    for (uint32_t step : kNailPost)
    {
        if (!h.RunFramesAndCapture(step, eye, &illum, kWidth, kHeight, false, upload, tmpImg))
        {
            return false;
        }
        minNailWall = std::min(minNailWall, AnalyzeRoi(tmpImg, 260u, 145u, 380u, 215u).meanLum);
    }
    return true;
}

bool CheckScenario34ExplosionAndNail(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                     const float eye[3], const char *label)
{
    Scenario34LightState st = {};
    auto upload = [&](uint32_t) -> bool { return UploadScenario34Lights(h.Instance(), st); };
    Rgba16fImage baseImg, tmpImg;
    if (!FlushScenario21LightingCaches(h) ||
        !h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, upload, baseImg))
    {
        return false;
    }
    const RoiStats baseWall = AnalyzeRoi(baseImg, 260u, 145u, 380u, 215u);
    const RoiStats baseCeil = AnalyzeRoi(baseImg, 250u, 75u, 390u, 115u);

    st.explosionOn = true;
    st.explosionScale = 1.0f;
    bool ok = h.RunFramesAndCapture(2u, eye, &illum, kWidth, kHeight, false, upload, tmpImg);
    st.explosionScale = 0.36f;
    ok = ok && h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, tmpImg);
    st.explosionOn = false;
    st.explosionScale = 0.0f;

    Scenario34ExpMetrics expM;
    double minNailWall = 1e9;
    ok = ok && MeasureScenario34PostExpAndNail(h, illum, eye, st, expM, minNailWall);

    std::printf("Scenario 34 [exp+nail-%s]: baseW=%.4f minExpW=%.4f(%.2fx) lastW=%.4f "
                "baseC=%.4f minExpC=%.4f(%.2fx) minNailW=%.4f(%.2fx)\n",
                label, baseWall.meanLum, expM.minWall, expM.minWall / std::max(baseWall.meanLum, 1e-4),
                expM.lastWall, baseCeil.meanLum, expM.minCeil, expM.minCeil / std::max(baseCeil.meanLum, 1e-4),
                minNailWall, minNailWall / std::max(baseWall.meanLum, 1e-4));

    const std::string pfx = std::string("Scenario 34 ") + label;
    return ok &&
           Require(baseWall.meanLum > 0.02 && baseCeil.meanLum > 0.02,
                   (pfx + " skylight hall baseline lit").c_str()) &&
           Require(expM.minWall >= 0.88 * baseWall.meanLum,
                   (pfx + " rocket explosion leaves no dark dome on wall").c_str()) &&
           Require(expM.minCeil >= 0.88 * baseCeil.meanLum,
                   (pfx + " rocket explosion leaves no dark dome on ceiling").c_str()) &&
           Require(minNailWall >= 0.90 * baseWall.meanLum,
                   (pfx + " weak nail impact leaves no dark spot on wall").c_str());
}

bool CheckScenario34MuzzleBurst(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                const float eye[3], const char *label)
{
    Scenario34LightState st = {};
    auto upload = [&](uint32_t) -> bool { return UploadScenario34Lights(h.Instance(), st); };
    Rgba16fImage baseImg, peakImg, postImg;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(16u, eye, &illum, kWidth, kHeight, false, upload, baseImg);
    if (!ok)
    {
        return false;
    }
    const RoiStats baseWall = AnalyzeRoi(baseImg, 260u, 145u, 380u, 215u);
    const RoiStats baseCeil = AnalyzeRoi(baseImg, 250u, 75u, 390u, 115u);

    double peakWall = 0.0;
    for (int p = 0; ok && p < 3; p++)
    {
        st.muzzleOn = true;
        ok = h.RunFramesAndCapture(1u, eye, &illum, kWidth, kHeight, false, upload, peakImg);
        if (ok)
        {
            peakWall = std::max(peakWall, AnalyzeRoi(peakImg, 260u, 145u, 380u, 215u).meanLum);
        }
        st.muzzleOn = false;
        ok = ok && h.RunFramesAndCapture(2u, eye, &illum, kWidth, kHeight, false, upload, postImg);
    }
    ok = ok && h.RunFramesAndCapture(6u, eye, &illum, kWidth, kHeight, false, upload, postImg);
    if (!ok)
    {
        return false;
    }
    const RoiStats postWall = AnalyzeRoi(postImg, 260u, 145u, 380u, 215u);
    const RoiStats postCeil = AnalyzeRoi(postImg, 250u, 75u, 390u, 115u);
    const double peakRatio = peakWall / std::max(baseWall.meanLum, 1e-4);
    const double postWallErr = std::fabs(postWall.meanLum - baseWall.meanLum) / std::max(baseWall.meanLum, 1e-4);
    const double postCeilErr = std::fabs(postCeil.meanLum - baseCeil.meanLum) / std::max(baseCeil.meanLum, 1e-4);

    std::printf("Scenario 34 [burst-%s]: baseW=%.4f peakW=%.4f(%.2fx) postW=%.4f(err=%.2f%%) "
                "baseC=%.4f postC=%.4f(err=%.2f%%)\n",
                label, baseWall.meanLum, peakWall, peakRatio, postWall.meanLum, postWallErr * 100.0,
                baseCeil.meanLum, postCeil.meanLum, postCeilErr * 100.0);

    const std::string pfx = std::string("Scenario 34 burst-") + label;
    return Require(peakRatio <= 1.75,
                   (pfx + " distant wall does not flare excessively during 10Hz muzzle burst").c_str()) &&
           Require(postWallErr <= 0.15 && postCeilErr <= 0.15,
                   (pfx + " distant wall and ceiling recover cleanly after burst").c_str());
}

RoiStats AnalyzeAnnulus(const Rgba16fImage &img, float cx, float cy, float rMin, float rMax)
{
    RoiStats stats = {};
    const uint32_t x0 = uint32_t(std::clamp(int(std::floor(cx - rMax)), 0, int(img.width) - 1));
    const uint32_t x1 = uint32_t(std::clamp(int(std::ceil(cx + rMax)) + 1, 0, int(img.width)));
    const uint32_t y0 = uint32_t(std::clamp(int(std::floor(cy - rMax)), 0, int(img.height) - 1));
    const uint32_t y1 = uint32_t(std::clamp(int(std::ceil(cy + rMax)) + 1, 0, int(img.height)));
    const float rMinSq = rMin * rMin;
    const float rMaxSq = rMax * rMax;
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    double sumLum = 0.0;
    double maxLum = 0.0;
    uint64_t count = 0u;
    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            const float dx = float(x) + 0.5f - cx;
            const float dy = float(y) + 0.5f - cy;
            const float dSq = dx * dx + dy * dy;
            if (dSq < rMinSq || dSq > rMaxSq)
            {
                continue;
            }
            const size_t idx = (size_t(y) * size_t(img.width) + size_t(x)) * 4u;
            const float r = img.rgba[idx + 0u];
            const float g = img.rgba[idx + 1u];
            const float b = img.rgba[idx + 2u];
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b))
            {
                stats.nonFiniteCount++;
                continue;
            }
            const double lum = 0.2126 * double(r) + 0.7152 * double(g) + 0.0722 * double(b);
            sumR += double(r);
            sumG += double(g);
            sumB += double(b);
            sumLum += lum;
            maxLum = std::max(maxLum, lum);
            count++;
        }
    }
    stats.pixelCount = count;
    if (count > 0u)
    {
        stats.meanR = sumR / double(count);
        stats.meanG = sumG / double(count);
        stats.meanB = sumB / double(count);
        stats.meanLum = sumLum / double(count);
        stats.maxLum = maxLum;
        stats.maxImpulseRatio = maxLum / std::max(stats.meanLum, 1e-4);
    }
    return stats;
}

void FindPeakCenter(const Rgba16fImage &litImg, const Rgba16fImage &baseImg,
                    float &outCx, float &outCy)
{
    double bestDelta = -1e9;
    outCx = float(litImg.width) * 0.5f;
    outCy = float(litImg.height) * 0.5f;
    for (uint32_t y = 115u; y < 235u; y += 2u)
    {
        for (uint32_t x = 220u; x < 420u; x += 2u)
        {
            const size_t idx = (size_t(y) * size_t(litImg.width) + size_t(x)) * 4u;
            const float lr = litImg.rgba[idx + 0u];
            const float lg = litImg.rgba[idx + 1u];
            const float lb = litImg.rgba[idx + 2u];
            const float br = baseImg.rgba[idx + 0u];
            const float bg = baseImg.rgba[idx + 1u];
            const float bb = baseImg.rgba[idx + 2u];
            const double delta = (0.2126 * double(lr - br) + 0.7152 * double(lg - bg) + 0.0722 * double(lb - bb));
            if (delta > bestDelta)
            {
                bestDelta = delta;
                outCx = float(x) + 0.5f;
                outCy = float(y) + 0.5f;
            }
        }
    }
}

struct Scenario34PureLightState
{
    bool  explosionOn = false;
    bool  explosionFade = false;
    bool  muzzleOn = false;
    bool  nailOn = false;
    float nailY = 13.0f;
    bool  burstNailsOn = false;
    float burstNailBaseY = 9.0f;
};

bool UploadScenario34PureLights(QrInstance instance, const Scenario34PureLightState &st)
{
    if (st.explosionOn)
    {
        const float expPos[3] = { 320.0f, 19.3f, 2.4f };
        const float dlCol[3] = { 10.0f, 10.0f, 10.0f };
        const float spScale = st.explosionFade ? 0.5f : 1.0f;
        const float spCol[3] = { 4.0f * spScale, 3.6f * spScale, 3.1f * spScale };
        if (!UploadSpherical(instance, 34301ull, expPos, dlCol, 0.10f) ||
            !UploadSpherical(instance, 34302ull, expPos, spCol, 0.10f))
        {
            return false;
        }
    }
    if (st.nailOn)
    {
        const float nPos[3] = { 320.0f, st.nailY, 2.4f };
        const float nCol[3] = { 0.10f, 0.10f, 0.10f };
        if (!UploadSpherical(instance, 34305ull, nPos, nCol, 0.025f))
        {
            return false;
        }
    }
    if (st.muzzleOn)
    {
        const float muzPos[3] = { 320.0f, 8.6f, 1.8f };
        const float muzCol[3] = { 10.0f, 10.0f, 10.0f };
        if (!UploadSpherical(instance, 34303ull, muzPos, muzCol, 0.10f))
        {
            return false;
        }
    }
    if (st.burstNailsOn)
    {
        static constexpr float kNailCol[3] = { 0.10f, 0.10f, 0.10f };
        for (uint32_t i = 0u; i < 4u; i++)
        {
            const float ny = std::min(st.burstNailBaseY + float(i) * 1.4f, 17.5f);
            const float nPos[3] = { 320.0f, ny, 2.0f };
            if (!UploadSpherical(instance, 34310ull + uint64_t(i), nPos, kNailCol, 0.025f))
            {
                return false;
            }
        }
    }
    return true;
}

struct Scenario34PureBaseline
{
    float    cx = 0.0f;
    float    cy = 0.0f;
    RoiStats center;
    RoiStats inner;
    RoiStats outer;
    RoiStats ceil;
    RoiStats wall;
};

struct Scenario34PureMetrics
{
    double minCenterR = 1e9;
    double minInnerR = 1e9;
    double minOuterR = 1e9;
    double minCeilR = 1e9;
    double minHaloRatio = 1e9;
    double f6CenterR = 0.0;
    double f6InnerR = 0.0;
    double nailMinCenterR = 1e9;
    double nailMinInnerR = 1e9;
    double nailF4CenterR = 0.0;
    double burstPeakR = 0.0;
    double burstPeakImp = 0.0;
    double burstPostR = 0.0;
};

bool MeasureScenario34PureExplosion(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                    Scenario34PureLightState &st, const Scenario34PureBaseline &base,
                                    Scenario34PureMetrics &m)
{
    const float eye12[3] = { 320.0f, 8.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario34PureLights(h.Instance(), st); };
    Rgba16fImage postImg;
    st.explosionOn = false;
    st.explosionFade = false;
    static constexpr uint32_t kExpFrames[8] = { 1u, 2u, 3u, 4u, 6u, 8u, 12u, 16u };
    uint32_t curFrame = 0u;
    for (uint32_t target : kExpFrames)
    {
        if (!h.RunFramesAndCapture(target - curFrame, eye12, &illum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        curFrame = target;
        const RoiStats cRoi = AnalyzeAnnulus(postImg, base.cx, base.cy, 0.0f, 20.0f);
        const RoiStats iRoi = AnalyzeAnnulus(postImg, base.cx, base.cy, 26.0f, 62.0f);
        const RoiStats oRoi = AnalyzeAnnulus(postImg, base.cx, base.cy, 66.0f, 115.0f);
        const RoiStats ceRoi = AnalyzeRoi(postImg, 250u, 75u, 390u, 115u);
        const double cr = cRoi.meanLum / std::max(base.center.meanLum, 1e-4);
        const double ir = iRoi.meanLum / std::max(base.inner.meanLum, 1e-4);
        m.minCenterR = std::min(m.minCenterR, cr);
        m.minInnerR = std::min(m.minInnerR, ir);
        m.minOuterR = std::min(m.minOuterR, oRoi.meanLum / std::max(base.outer.meanLum, 1e-4));
        m.minCeilR = std::min(m.minCeilR, ceRoi.meanLum / std::max(base.ceil.meanLum, 1e-4));
        m.minHaloRatio = std::min(m.minHaloRatio, ir / std::max(cr, 1e-4));
        if (target == 6u)
        {
            m.f6CenterR = cr;
            m.f6InnerR = ir;
        }
        if (!Require(cRoi.nonFiniteCount == 0u && iRoi.nonFiniteCount == 0u &&
                         oRoi.nonFiniteCount == 0u && ceRoi.nonFiniteCount == 0u,
                     "Scenario 34 radial rings finite"))
        {
            return false;
        }
    }
    return true;
}

bool MeasureScenario34PureNail(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                               Scenario34PureLightState &st, const Scenario34PureBaseline &base,
                               Scenario34PureMetrics &m)
{
    const float eye12[3] = { 320.0f, 8.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario34PureLights(h.Instance(), st); };
    Rgba16fImage postImg;
    st.nailOn = true;
    for (int f = 0; f < 12; f++)
    {
        st.nailY = 13.0f + float(f) * (6.7f / 11.0f);
        if (!h.RunFramesAndCapture(1u, eye12, &illum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
    }
    st.nailOn = false;
    static constexpr uint32_t kNailFrames[6] = { 1u, 2u, 3u, 4u, 6u, 8u };
    uint32_t curFrame = 0u;
    for (uint32_t target : kNailFrames)
    {
        if (!h.RunFramesAndCapture(target - curFrame, eye12, &illum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        curFrame = target;
        const double cr = AnalyzeAnnulus(postImg, base.cx, base.cy, 0.0f, 20.0f).meanLum / std::max(base.center.meanLum, 1e-4);
        const double ir = AnalyzeAnnulus(postImg, base.cx, base.cy, 26.0f, 62.0f).meanLum / std::max(base.inner.meanLum, 1e-4);
        m.nailMinCenterR = std::min(m.nailMinCenterR, cr);
        m.nailMinInnerR = std::min(m.nailMinInnerR, ir);
        if (target == 4u)
        {
            m.nailF4CenterR = cr;
        }
    }
    return true;
}

bool MeasureScenario34PureBurst(SmokeHarness &h, const QrDrawFrameIlluminationParams &illum,
                                Scenario34PureLightState &st, const Scenario34PureBaseline &base,
                                Scenario34PureMetrics &m)
{
    const float eye12[3] = { 320.0f, 8.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario34PureLights(h.Instance(), st); };
    Rgba16fImage postImg;
    for (int p = 0; p < 4; p++)
    {
        st.muzzleOn = true;
        st.burstNailsOn = true;
        st.burstNailBaseY = 9.0f + float(p) * 1.2f;
        if (!h.RunFramesAndCapture(2u, eye12, &illum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        const RoiStats w = AnalyzeRoi(postImg, 260u, 145u, 380u, 215u);
        m.burstPeakR = std::max(m.burstPeakR, w.meanLum / std::max(base.wall.meanLum, 1e-4));
        m.burstPeakImp = std::max(m.burstPeakImp, w.maxImpulseRatio);
        st.muzzleOn = false;
        st.burstNailsOn = false;
        if (!h.RunFramesAndCapture(4u, eye12, &illum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
    }
    if (!h.RunFramesAndCapture(6u, eye12, &illum, kWidth, kHeight, false, upload, postImg))
    {
        return false;
    }
    m.burstPostR = AnalyzeRoi(postImg, 260u, 145u, 380u, 215u).meanLum / std::max(base.wall.meanLum, 1e-4);
    return true;
}

bool VerifyScenario34PureExpResults(const Scenario34PureBaseline &base,
                                    const Scenario34PureMetrics &m, const std::string &pfx)
{
    const bool baseOk = base.center.meanLum > 0.01 && base.inner.meanLum > 0.01 && base.ceil.meanLum > 0.01;
    const bool ringsOk = m.minCenterR >= 0.90 && m.minInnerR >= 0.90 &&
                         m.minOuterR >= 0.90 && m.minCeilR >= 0.90;
    return Require(baseOk, (pfx + " skylight-only baseline lit").c_str()) &&
           Require(ringsOk, (pfx + " rocket explosion rings stay >= 0.90x baseline").c_str()) &&
           Require(m.minHaloRatio >= 0.88,
                   (pfx + " rocket explosion leaves no concentric dark bullseye halo").c_str()) &&
           Require(m.f6CenterR <= 1.20 && m.f6InnerR <= 1.15,
                   (pfx + " rocket explosion glow clears by frame 6").c_str());
}

bool VerifyScenario34PureResults(const Scenario34PureBaseline &base,
                                 const Scenario34PureMetrics &m, const char *label)
{
    std::printf("Scenario 34 [radial-%s] center=(%.1f,%.1f) base(C=%.4f I=%.4f O=%.4f Ceil=%.4f W=%.4f): "
                "expMin(C=%.2fx I=%.2fx O=%.2fx Ceil=%.2fx halo=%.2fx f6C=%.2fx f6I=%.2fx) "
                "nail(minC=%.2fx minI=%.2fx f4C=%.2fx) "
                "burst(peak=%.2fx imp=%.2f post=%.2fx)\n",
                label, double(base.cx), double(base.cy),
                base.center.meanLum, base.inner.meanLum, base.outer.meanLum, base.ceil.meanLum, base.wall.meanLum,
                m.minCenterR, m.minInnerR, m.minOuterR, m.minCeilR, m.minHaloRatio, m.f6CenterR, m.f6InnerR,
                m.nailMinCenterR, m.nailMinInnerR, m.nailF4CenterR,
                m.burstPeakR, m.burstPeakImp, m.burstPostR);

    const std::string pfx = std::string("Scenario 34 radial-") + label;
    return VerifyScenario34PureExpResults(base, m, pfx) &&
           Require(m.nailMinCenterR >= 0.92 && m.nailMinInnerR >= 0.92 && m.nailF4CenterR <= 1.15,
                   (pfx + " flying nail extinction leaves no dark ring and clears by frame 4").c_str()) &&
           Require(m.burstPeakR <= 1.35 && m.burstPeakImp < 2.1,
                   (pfx + " 10Hz muzzle+nail burst does not flare distant wall").c_str()) &&
           Require(m.burstPostR >= 0.92 && m.burstPostR <= 1.12,
                   (pfx + " distant wall recovers cleanly after burst").c_str());
}

bool CheckScenario34PureSkylightRadialRings(SmokeHarness &h,
                                             const QrDrawFrameIlluminationParams &illum,
                                             const char *label)
{
    const float eye12[3] = { 320.0f, 8.0f, 2.0f };
    const float cyanSky[3] = { 0.0f, 0.66f, 1.0f };
    h.SetSkyAppearance(cyanSky, 30.0f, 1.0f);
    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetAdaptedLuminance(0.045f);

    Scenario34PureLightState st = {};
    auto upload = [&](uint32_t) -> bool { return UploadScenario34PureLights(h.Instance(), st); };
    Rgba16fImage baseImg, litImg, postImg;
    if (!FlushScenario21LightingCaches(h) ||
        !h.RunFramesAndCapture(96u, eye12, &illum, kWidth, kHeight, false, upload, baseImg))
    {
        return false;
    }

    st.explosionOn = true;
    st.explosionFade = false;
    bool ok = h.RunFramesAndCapture(18u, eye12, &illum, kWidth, kHeight, false, upload, litImg);
    st.explosionFade = true;
    ok = ok && h.RunFramesAndCapture(18u, eye12, &illum, kWidth, kHeight, false, upload, postImg);
    if (!ok)
    {
        return false;
    }

    Scenario34PureBaseline base;
    FindPeakCenter(litImg, baseImg, base.cx, base.cy);
    base.center = AnalyzeAnnulus(baseImg, base.cx, base.cy, 0.0f, 20.0f);
    base.inner = AnalyzeAnnulus(baseImg, base.cx, base.cy, 26.0f, 62.0f);
    base.outer = AnalyzeAnnulus(baseImg, base.cx, base.cy, 66.0f, 115.0f);
    base.ceil = AnalyzeRoi(baseImg, 250u, 75u, 390u, 115u);
    base.wall = AnalyzeRoi(baseImg, 260u, 145u, 380u, 215u);

    Scenario34PureMetrics m;
    ok = MeasureScenario34PureExplosion(h, illum, st, base, m) &&
         MeasureScenario34PureNail(h, illum, st, base, m) &&
         MeasureScenario34PureBurst(h, illum, st, base, m);
    return ok && VerifyScenario34PureResults(base, m, label);
}

bool RunScenario34SkylightExplosionNailAndMuzzleBurst(SmokeHarness &h)
{
    const float eye[3] = { 320.0f, 0.0f, 2.0f };
    const float cyanSky[3] = { 0.0f, 0.66f, 1.0f };
    h.SetSkyAppearance(cyanSky, 1.0f, 1.0f);
    h.SetTonemapMode(QR_TONEMAP_MODE_SDR);
    h.SetForceAntiFirefly(true);
    h.SetSuppressAutoEyeJitter(true);
    h.SetAdaptedLuminance(0.22f);

    QrDrawFrameIlluminationParams illumTex = MakeW36FullStackIllum(h, 1u);
    illumTex.enableSecondBounceForIndirect = QR_TRUE;
    illumTex.finalGatherEnabled = 1u;
    illumTex.lightVolumeEnabled = 1u;
    illumTex.radianceCacheEnabled = 1u;
    illumTex.lightVolumeRays = 32u;
    illumTex.fixedAlbedo = 0.0f;

    QrDrawFrameIlluminationParams illumGrey = illumTex;
    illumGrey.fixedAlbedo = 0.5f;

    const bool ok = UploadScenario34SkylightHall(h.Instance(), h.WhiteMat()) &&
                    CheckScenario34ExplosionAndNail(h, illumTex, eye, "tex") &&
                    CheckScenario34ExplosionAndNail(h, illumGrey, eye, "grey") &&
                    CheckScenario34MuzzleBurst(h, illumTex, eye, "tex") &&
                    CheckScenario34MuzzleBurst(h, illumGrey, eye, "grey") &&
                    CheckScenario34PureSkylightRadialRings(h, illumTex, "tex") &&
                    CheckScenario34PureSkylightRadialRings(h, illumGrey, "grey");

    h.SetForceAntiFirefly(false);
    h.SetAdaptedLuminance(0.25f);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 34 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario35MultiLightRoom(QrInstance instance, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 35 begin static geometries"))
    {
        return false;
    }
    constexpr float kX0 = 395.0f;
    constexpr float kX1 = 405.0f;
    constexpr float kY0 = -2.0f;
    constexpr float kY1 = 20.0f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 6.0f;
    constexpr uint32_t kCluster = 5u;

    const std::array<QuadSpec, 8> quads = { {
        // Floor, left wall, right wall, back wall, front wall, ceiling
        { whiteMat, QR_NO_MATERIAL, 35100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 0.22f, 0.21f, 0.19f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35105ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 0.16f, 0.15f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        // Two side baffles shielding 24 bright side lights from the central back wall (y=20)
        { whiteMat, QR_NO_MATERIAL, 35106ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 396.3f, 10.0f, kZ0 }, { 396.3f, 19.99f, kZ0 }, { 396.3f, 19.99f, kZ1 }, { 396.3f, 10.0f, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.14f, 0.14f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 35107ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 403.7f, 19.99f, kZ0 }, { 403.7f, 10.0f, kZ0 }, { 403.7f, 10.0f, kZ1 }, { 403.7f, 19.99f, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.14f, 0.14f, 0.14f }, 0.88f, 0.0f, 0.0f, 0.0f },
    } };
    bool ok = true;
    for (const QuadSpec &q : quads)
    {
        ok = ok && UploadScenario31Quad(instance, q, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kCluster);
    }
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 35 submit static geometries");
}

struct Scenario35State
{
    bool  explosionOn = false;
    bool  nailOn = false;
    float nailY = 13.0f;
};

bool UploadScenario35Lights(QrInstance instance, const Scenario35State &st)
{
    static constexpr float kVisA[3] = { 398.5f, 17.5f, 3.0f };
    static constexpr float kVisB[3] = { 401.5f, 17.5f, 3.0f };
    static constexpr float kVisCol[3] = { 0.8f, 1.0f, 1.3f };
    bool ok = UploadSpherical(instance, 35200ull, kVisA, kVisCol, 0.25f) &&
              UploadSpherical(instance, 35201ull, kVisB, kVisCol, 0.25f);
    // 24 occluded lights in the same LightGrid cell so ReSTIR runs (Adaptive NEE bypassed).
    static constexpr float kOccCol[3] = { 4.0f, 3.2f, 2.2f };
    for (uint32_t i = 0u; ok && i < 24u; i++)
    {
        const bool left = (i < 12u);
        const uint32_t idx = left ? i : (i - 12u);
        const float pos[3] = {
            left ? 395.5f : 404.5f,
            11.0f + float(idx) * 0.72f,
            1.5f + float(idx % 3u) * 1.2f,
        };
        ok = UploadSpherical(instance, 35210ull + uint64_t(i), pos, kOccCol, 0.15f);
    }
    if (ok && st.explosionOn)
    {
        static constexpr float kExpPos[3] = { 400.0f, 19.3f, 2.2f };
        static constexpr float kExpCol[3] = { 16.0f, 8.0f, 3.0f };
        ok = UploadSpherical(instance, 35250ull, kExpPos, kExpCol, 0.25f);
    }
    if (ok && st.nailOn)
    {
        const float nailPos[3] = { 400.0f, st.nailY, 2.0f };
        static constexpr float kNailCol[3] = { 0.15f, 0.15f, 0.15f };
        ok = UploadSpherical(instance, 35251ull, nailPos, kNailCol, 0.05f);
    }
    return ok;
}

struct Scenario35Baseline
{
    float  cx = 0.0f;
    float  cy = 0.0f;
    double baseC = 0.0;
    double baseI = 0.0;
    double baseO = 0.0;
};

struct Scenario35Ratios
{
    double minC = 1e9;
    double minI = 1e9;
    double minO = 1e9;
};

bool MeasureScenario35PostExplosion(SmokeHarness &h,
                                    const QrDrawFrameIlluminationParams &onIllum,
                                    Scenario35State &st,
                                    const Scenario35Baseline &base,
                                    Scenario35Ratios &out)
{
    const float eye[3] = { 400.0f, 8.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario35Lights(h.Instance(), st); };
    Rgba16fImage postImg;
    st.explosionOn = false;
    static constexpr uint32_t kPost[9] = { 1u, 2u, 3u, 4u, 6u, 8u, 12u, 16u, 24u };
    uint32_t cur = 0u;
    for (uint32_t target : kPost)
    {
        if (!h.RunFramesAndCapture(target - cur, eye, &onIllum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        cur = target;
        const RoiStats cR = AnalyzeAnnulus(postImg, base.cx, base.cy, 0.0f, 20.0f);
        const RoiStats iR = AnalyzeAnnulus(postImg, base.cx, base.cy, 26.0f, 62.0f);
        const RoiStats oR = AnalyzeAnnulus(postImg, base.cx, base.cy, 66.0f, 115.0f);
        if (!Require(cR.nonFiniteCount == 0u && iR.nonFiniteCount == 0u && oR.nonFiniteCount == 0u,
                     "Scenario 35 post-explosion finite"))
        {
            return false;
        }
        out.minC = std::min(out.minC, cR.meanLum / std::max(base.baseC, 1e-4));
        out.minI = std::min(out.minI, iR.meanLum / std::max(base.baseI, 1e-4));
        out.minO = std::min(out.minO, oR.meanLum / std::max(base.baseO, 1e-4));
    }
    return true;
}

bool MeasureScenario35PostNail(SmokeHarness &h,
                               const QrDrawFrameIlluminationParams &onIllum,
                               Scenario35State &st,
                               const Scenario35Baseline &base,
                               Scenario35Ratios &out)
{
    const float eye[3] = { 400.0f, 8.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario35Lights(h.Instance(), st); };
    Rgba16fImage postImg;
    st.nailOn = true;
    for (int f = 0; f < 6; f++)
    {
        st.nailY = 13.0f + float(f) * (6.7f / 5.0f);
        if (!h.RunFramesAndCapture(1u, eye, &onIllum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
    }
    st.nailOn = false;
    static constexpr uint32_t kNailPost[5] = { 1u, 2u, 4u, 8u, 12u };
    uint32_t cur = 0u;
    for (uint32_t target : kNailPost)
    {
        if (!h.RunFramesAndCapture(target - cur, eye, &onIllum, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        cur = target;
        const double cRatio = AnalyzeAnnulus(postImg, base.cx, base.cy, 0.0f, 20.0f).meanLum / std::max(base.baseC, 1e-4);
        const double iRatio = AnalyzeAnnulus(postImg, base.cx, base.cy, 26.0f, 62.0f).meanLum / std::max(base.baseI, 1e-4);
        out.minC = std::min(out.minC, cRatio);
        out.minI = std::min(out.minI, iRatio);
    }
    return true;
}

bool CheckScenario35Mode(SmokeHarness &h,
                         const QrDrawFrameIlluminationParams &baseIllum,
                         uint32_t debugFlags,
                         const char *label)
{
    const float eye[3] = { 400.0f, 8.0f, 2.0f };
    Scenario35State st = {};
    auto upload = [&](uint32_t) -> bool { return UploadScenario35Lights(h.Instance(), st); };

    // Capture denoiser-off reference baseline.
    QrDrawFrameIlluminationParams offIllum = baseIllum;
    offIllum.denoiserEnabled = QR_FALSE;
    h.SetDebugDrawFlags(debugFlags);
    Rgba16fImage refBaseImg, litImg, postImg;
    bool ok = FlushScenario21LightingCaches(h) &&
              h.RunFramesAndCapture(24u, eye, &offIllum, kWidth, kHeight, false, upload, refBaseImg);

    // Run denoiser-on steady -> explosion (16f) -> extinguish -> post frames.
    QrDrawFrameIlluminationParams onIllum = baseIllum;
    onIllum.denoiserEnabled = QR_TRUE;
    ok = ok && FlushScenario21LightingCaches(h) &&
         h.RunFramesAndCapture(24u, eye, &onIllum, kWidth, kHeight, false, upload, postImg);
    st.explosionOn = true;
    ok = ok && h.RunFramesAndCapture(16u, eye, &onIllum, kWidth, kHeight, false, upload, litImg);
    if (!ok)
    {
        h.SetDebugDrawFlags(0u);
        return false;
    }

    Scenario35Baseline base;
    FindPeakCenter(litImg, refBaseImg, base.cx, base.cy);
    base.baseC = AnalyzeAnnulus(refBaseImg, base.cx, base.cy, 0.0f, 20.0f).meanLum;
    base.baseI = AnalyzeAnnulus(refBaseImg, base.cx, base.cy, 26.0f, 62.0f).meanLum;
    base.baseO = AnalyzeAnnulus(refBaseImg, base.cx, base.cy, 66.0f, 115.0f).meanLum;

    Scenario35Ratios expR, nailR;
    ok = MeasureScenario35PostExplosion(h, onIllum, st, base, expR) &&
         MeasureScenario35PostNail(h, onIllum, st, base, nailR);
    h.SetDebugDrawFlags(0u);

    std::printf("Scenario 35 [%s] base(C=%.4f I=%.4f O=%.4f) expMin(C=%.2fx I=%.2fx O=%.2fx) "
                "nailMin(C=%.2fx I=%.2fx)\n",
                label, base.baseC, base.baseI, base.baseO,
                expR.minC, expR.minI, expR.minO, nailR.minC, nailR.minI);
    const std::string pfx = std::string("Scenario 35 ") + label;
    return ok &&
           Require(base.baseC > 0.005 && base.baseI > 0.005 && base.baseO > 0.005,
                   (pfx + " baseline lit").c_str()) &&
           Require(expR.minC >= 0.85 && expR.minI >= 0.85 && expR.minO >= 0.85,
                   (pfx + " post-explosion annuli >= 0.85x denoiser-off baseline").c_str()) &&
           Require(nailR.minC >= 0.85 && nailR.minI >= 0.85,
                   (pfx + " post-nail annuli >= 0.85x denoiser-off baseline").c_str());
}

bool RunScenario35DirectRestirMultiLightPostExplosionNoDarkRing(SmokeHarness &h)
{
    const float darkSky[3] = { 0.0f, 0.0f, 0.0f };
    h.SetSkyAppearance(darkSky, 0.0f, 1.0f);
    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetForceAntiFirefly(true);
    h.SetSuppressAutoEyeJitter(true);
    h.SetAdaptedLuminance(0.08f);

    QrDrawFrameIlluminationParams illumTex = MakeW36FullStackIllum(h, 1u);
    illumTex.enableSecondBounceForIndirect = QR_TRUE;
    illumTex.finalGatherEnabled = 1u;
    illumTex.lightVolumeEnabled = 1u;
    illumTex.radianceCacheEnabled = 1u;
    illumTex.lightVolumeRays = 32u;
    illumTex.directDiffuseSensitivityToChange = 0.4f;
    illumTex.restirEnabled = 1u;
    illumTex.fixedAlbedo = 0.0f;

    QrDrawFrameIlluminationParams illumGrey = illumTex;
    illumGrey.fixedAlbedo = 0.5f;

    const bool ok = UploadScenario35MultiLightRoom(h.Instance(), h.WhiteMat()) &&
                    CheckScenario35Mode(h, illumTex, QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT, "direct-only") &&
                    CheckScenario35Mode(h, illumTex, 0u, "full-tex") &&
                    CheckScenario35Mode(h, illumGrey, 0u, "full-grey");

    h.SetForceAntiFirefly(false);
    h.SetAdaptedLuminance(0.25f);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 35 zero Vulkan/NVRHI validation errors");
}

bool UploadScenario36DarkRoom(QrInstance instance, QrMaterial whiteMat)
{
    if (!CheckQr(qrBeginStaticGeometries(instance), "Scenario 36 begin static geometries"))
    {
        return false;
    }
    constexpr float kX0 = 393.0f;
    constexpr float kX1 = 407.0f;
    constexpr float kY0 = -2.0f;
    constexpr float kY1 = 20.0f;
    constexpr float kZ0 = 0.0f;
    constexpr float kZ1 = 6.0f;
    constexpr uint32_t kCluster = 5u;
    const std::array<QuadSpec, 8> quads = { {
        { whiteMat, QR_NO_MATERIAL, 36100ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY1, kZ0 }, { kX0, kY1, kZ0 } },
          { 0.0f, 0.0f, 1.0f }, { 0.14f, 0.14f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY0, kZ0 }, { kX0, kY1, kZ0 }, { kX0, kY1, kZ1 }, { kX0, kY0, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.14f, 0.14f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY1, kZ0 }, { kX1, kY0, kZ0 }, { kX1, kY0, kZ1 }, { kX1, kY1, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.14f, 0.14f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36103ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ0 }, { kX1, kY1, kZ0 }, { kX1, kY1, kZ1 }, { kX0, kY1, kZ1 } },
          { 0.0f, -1.0f, 0.0f }, { 0.20f, 0.19f, 0.17f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36104ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX1, kY0, kZ0 }, { kX0, kY0, kZ0 }, { kX0, kY0, kZ1 }, { kX1, kY0, kZ1 } },
          { 0.0f, 1.0f, 0.0f }, { 0.14f, 0.14f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36105ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { kX0, kY1, kZ1 }, { kX1, kY1, kZ1 }, { kX1, kY0, kZ1 }, { kX0, kY0, kZ1 } },
          { 0.0f, 0.0f, -1.0f }, { 0.18f, 0.14f, 0.11f }, 0.88f, 0.0f, 0.0f, 0.0f },
        // Two side baffles shielding 60 bright occluded map lights from the central room
        { whiteMat, QR_NO_MATERIAL, 36106ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 395.5f, 8.0f, kZ0 }, { 395.5f, 19.99f, kZ0 }, { 395.5f, 19.99f, kZ1 }, { 395.5f, 8.0f, kZ1 } },
          { 1.0f, 0.0f, 0.0f }, { 0.12f, 0.12f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
        { whiteMat, QR_NO_MATERIAL, 36107ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
          QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT,
          { { 404.5f, 19.99f, kZ0 }, { 404.5f, 8.0f, kZ0 }, { 404.5f, 8.0f, kZ1 }, { 404.5f, 19.99f, kZ1 } },
          { -1.0f, 0.0f, 0.0f }, { 0.12f, 0.12f, 0.12f }, 0.88f, 0.0f, 0.0f, 0.0f },
    } };
    bool ok = true;
    for (const QuadSpec &q : quads)
    {
        ok = ok && UploadScenario31Quad(instance, q, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, kCluster);
    }
    return ok && CheckQr(qrSubmitStaticGeometries(instance), "Scenario 36 submit static geometries");
}

struct Scenario36State
{
    float expScale = 0.0f;
    bool  nailOn = false;
    float nailY = 12.0f;
};

bool UploadScenario36Lights(QrInstance instance, const Scenario36State &st)
{
    static constexpr float kVisA[3] = { 397.0f, 12.0f, 1.8f };
    static constexpr float kVisB[3] = { 403.0f, 12.0f, 1.8f };
    static constexpr float kVisCol[3] = { 0.16f, 0.22f, 0.24f };
    bool ok = UploadSpherical(instance, 36200ull, kVisA, kVisCol, 0.25f) &&
              UploadSpherical(instance, 36201ull, kVisB, kVisCol, 0.25f);
    static constexpr float kOccCol[3] = { 4.0f, 3.0f, 2.0f };
    for (uint32_t i = 0u; ok && i < 60u; i++)
    {
        const bool left = (i < 30u);
        const uint32_t idx = left ? i : (i - 30u);
        const uint32_t row = idx / 15u;
        const float pos[3] = {
            left ? 394.2f : 405.8f,
            9.0f + float(idx % 15u) * 0.72f,
            1.0f + float(row) * 2.5f + float(idx % 3u) * 0.5f,
        };
        ok = UploadSpherical(instance, 36210ull + uint64_t(i), pos, kOccCol, 0.15f);
    }
    if (ok && st.expScale > 0.0f)
    {
        static constexpr float kExpPos[3] = { 400.0f, 19.65f, 2.3f };
        const float col[3] = { 60.0f * st.expScale, 24.0f * st.expScale, 6.0f * st.expScale };
        ok = UploadSpherical(instance, 36300ull, kExpPos, col, 0.20f);
    }
    if (ok && st.nailOn)
    {
        const float pos[3] = { 400.0f, st.nailY, 2.3f };
        static constexpr float kNailCol[3] = { 0.8f, 0.65f, 0.45f };
        ok = UploadSpherical(instance, 36301ull, pos, kNailCol, 0.06f);
    }
    return ok;
}

struct Scenario36Baseline
{
    float  cx = 0.0f;
    float  cy = 0.0f;
    double ann[5] = {};
};

struct Scenario36Metrics
{
    double minEarly = 1e9;
    double ratioT2 = 0.0;
    double ratioT4 = 0.0;
    double maxT16 = 0.0;
    double minLate = 1e9;
    double maxLate = 0.0;
};

bool EvalScenario36Annuli(const Rgba16fImage &img,
                          const Scenario36Baseline &base,
                          double &outMin,
                          double &outMax)
{
    static constexpr float kR0[5] = { 0.0f, 22.0f, 55.0f, 100.0f, 150.0f };
    static constexpr float kR1[5] = { 20.0f, 52.0f, 95.0f, 145.0f, 210.0f };
    outMin = 1e9;
    outMax = 0.0;
    for (int k = 0; k < 5; k++)
    {
        const RoiStats stats = AnalyzeAnnulus(img, base.cx, base.cy, kR0[k], kR1[k]);
        if (!Require(stats.nonFiniteCount == 0u, "Scenario 36 finite annulus pixels"))
        {
            return false;
        }
        const double ratio = stats.meanLum / std::max(base.ann[k], 1e-4);
        outMin = std::min(outMin, ratio);
        outMax = std::max(outMax, ratio);
    }
    return true;
}

bool CaptureScenario36Baseline(SmokeHarness &h,
                               const QrDrawFrameIlluminationParams &il,
                               Scenario36State &st,
                               Scenario36Baseline &base)
{
    const float eye[3] = { 400.0f, 7.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario36Lights(h.Instance(), st); };
    Rgba16fImage baseImg;
    Rgba16fImage litImg;
    st = {};
    if (!FlushScenario21LightingCaches(h) ||
        !h.RunFramesAndCapture(40u, eye, &il, kWidth, kHeight, false, upload, baseImg))
    {
        return false;
    }
    st.expScale = 1.0f;
    if (!h.RunFramesAndCapture(15u, eye, &il, kWidth, kHeight, false, upload, litImg))
    {
        return false;
    }
    FindPeakCenter(litImg, baseImg, base.cx, base.cy);
    static constexpr float kR0[5] = { 0.0f, 22.0f, 55.0f, 100.0f, 150.0f };
    static constexpr float kR1[5] = { 20.0f, 52.0f, 95.0f, 145.0f, 210.0f };
    for (int k = 0; k < 5; k++)
    {
        base.ann[k] = std::max(AnalyzeAnnulus(baseImg, base.cx, base.cy, kR0[k], kR1[k]).meanLum, 1e-4);
    }
    return true;
}

bool MeasureScenario36InstantRocket(SmokeHarness &h,
                                    const QrDrawFrameIlluminationParams &il,
                                    Scenario36State &st,
                                    const Scenario36Baseline &base,
                                    Scenario36Metrics &out)
{
    const float eye[3] = { 400.0f, 7.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario36Lights(h.Instance(), st); };
    static constexpr uint32_t kTargets[5] = { 2u, 4u, 8u, 16u, 32u };
    Rgba16fImage postImg;
    st.expScale = 0.0f;
    uint32_t cur = 0u;
    for (uint32_t t : kTargets)
    {
        if (!h.RunFramesAndCapture(t - cur, eye, &il, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        cur = t;
        double mn = 0.0;
        double mx = 0.0;
        if (!EvalScenario36Annuli(postImg, base, mn, mx))
        {
            return false;
        }
        if (t <= 8u)
        {
            out.minEarly = std::min(out.minEarly, mn);
        }
        if (t == 2u)
        {
            out.ratioT2 = mx / std::max(mn, 1e-3);
        }
        if (t == 4u)
        {
            out.ratioT4 = mx / std::max(mn, 1e-3);
        }
        if (t == 16u)
        {
            out.maxT16 = mx;
        }
        if (t == 32u)
        {
            out.minLate = mn;
            out.maxLate = mx;
        }
    }
    return true;
}

bool MeasureScenario36DecayingRocket(SmokeHarness &h,
                                     const QrDrawFrameIlluminationParams &il,
                                     Scenario36State &st,
                                     const Scenario36Baseline &base,
                                     Scenario36Metrics &out)
{
    const float eye[3] = { 400.0f, 7.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario36Lights(h.Instance(), st); };
    Rgba16fImage postImg;
    st = {};
    if (!FlushScenario21LightingCaches(h) ||
        !h.RunFramesAndCapture(30u, eye, &il, kWidth, kHeight, false, upload, postImg))
    {
        return false;
    }
    for (int f = 0; f < 20; f++)
    {
        st.expScale = 1.0f - float(f) / 20.0f;
        if (!h.RunFramesAndCapture(1u, eye, &il, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
    }
    return MeasureScenario36InstantRocket(h, il, st, base, out);
}

bool MeasureScenario36RapidNailgun(SmokeHarness &h,
                                   const QrDrawFrameIlluminationParams &il,
                                   Scenario36State &st,
                                   const Scenario36Baseline &base,
                                   Scenario36Metrics &out)
{
    const float eye[3] = { 400.0f, 7.0f, 2.0f };
    auto upload = [&](uint32_t) -> bool { return UploadScenario36Lights(h.Instance(), st); };
    Rgba16fImage postImg;
    st = {};
    if (!FlushScenario21LightingCaches(h) ||
        !h.RunFramesAndCapture(30u, eye, &il, kWidth, kHeight, false, upload, postImg))
    {
        return false;
    }
    for (int burst = 0; burst < 3; burst++)
    {
        st.nailOn = true;
        for (int f = 0; f < 6; f++)
        {
            st.nailY = 12.0f + float(f) * (7.6f / 5.0f);
            if (!h.RunFramesAndCapture(1u, eye, &il, kWidth, kHeight, false, upload, postImg))
            {
                return false;
            }
        }
        st.nailOn = false;
        if (!h.RunFramesAndCapture(2u, eye, &il, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
    }
    static constexpr uint32_t kTargets[4] = { 1u, 4u, 16u, 32u };
    uint32_t cur = 0u;
    for (uint32_t t : kTargets)
    {
        if (!h.RunFramesAndCapture(t - cur, eye, &il, kWidth, kHeight, false, upload, postImg))
        {
            return false;
        }
        cur = t;
        double mn = 0.0;
        double mx = 0.0;
        if (!EvalScenario36Annuli(postImg, base, mn, mx))
        {
            return false;
        }
        if (t <= 4u)
        {
            out.minEarly = std::min(out.minEarly, mn);
        }
        if (t == 16u)
        {
            out.maxT16 = mx;
        }
        if (t == 32u)
        {
            out.minLate = mn;
            out.maxLate = mx;
        }
    }
    return true;
}

bool CheckScenario36Mode(SmokeHarness &h,
                         const QrDrawFrameIlluminationParams &illum,
                         uint32_t debugFlags,
                         const char *label)
{
    QrDrawFrameIlluminationParams il = illum;
    il.denoiserEnabled = QR_TRUE;
    h.SetDebugDrawFlags(debugFlags);

    Scenario36State st = {};
    Scenario36Baseline base;
    Scenario36Metrics instM;
    Scenario36Metrics decayM;
    Scenario36Metrics nailM;
    const bool ok = CaptureScenario36Baseline(h, il, st, base) &&
                    MeasureScenario36InstantRocket(h, il, st, base, instM) &&
                    MeasureScenario36DecayingRocket(h, il, st, base, decayM) &&
                    MeasureScenario36RapidNailgun(h, il, st, base, nailM);
    h.SetDebugDrawFlags(0u);

    std::printf("Scenario 36 [%s] inst(minE=%.2fx r2=%.2fx r4=%.2fx t32=[%.2fx,%.2fx]) "
                "decay(minE=%.2fx r2=%.2fx t32=[%.2fx,%.2fx]) "
                "nail(t16=%.2fx t32=[%.2fx,%.2fx])\n",
                label,
                instM.minEarly, instM.ratioT2, instM.ratioT4, instM.minLate, instM.maxLate,
                decayM.minEarly, decayM.ratioT2, decayM.minLate, decayM.maxLate,
                nailM.maxT16, nailM.minLate, nailM.maxLate);
    const std::string pfx = std::string("Scenario 36 ") + label;
    return ok &&
           Require(instM.minEarly >= 0.72 && instM.ratioT4 <= 1.65 &&
                       instM.minLate >= 0.85 && instM.maxLate <= 1.20,
                   (pfx + " instant rocket recovery & no stuck glow").c_str()) &&
           Require(decayM.minEarly >= 0.85 && decayM.ratioT2 <= 1.50 &&
                       decayM.minLate >= 0.85 && decayM.maxLate <= 1.25,
                   (pfx + " decaying rocket recovery & no stuck glow").c_str()) &&
           Require(nailM.maxT16 <= 1.25 && nailM.minLate >= 0.85 && nailM.maxLate <= 1.18,
                   (pfx + " rapid nailgun recovery & no stuck glow").c_str());
}

bool RunScenario36DarkRoomFlashRecoveryAndNoStuckGlow(SmokeHarness &h)
{
    const float darkSky[3] = { 0.0f, 0.0f, 0.0f };
    h.SetSkyAppearance(darkSky, 0.0f, 1.0f);
    h.SetTonemapMode(QR_TONEMAP_MODE_Q2RTX);
    h.SetForceAntiFirefly(true);
    h.SetSuppressAutoEyeJitter(true);
    h.SetAdaptedLuminance(0.03f);

    QrDrawFrameIlluminationParams illum = MakeW36FullStackIllum(h, 1u);
    illum.enableSecondBounceForIndirect = QR_TRUE;
    illum.finalGatherEnabled = 1u;
    illum.lightVolumeEnabled = 1u;
    illum.radianceCacheEnabled = 1u;
    illum.lightVolumeRays = 32u;
    illum.directDiffuseSensitivityToChange = 0.4f;
    illum.restirEnabled = 1u;
    illum.fixedAlbedo = 0.0f;

    const bool ok = UploadScenario36DarkRoom(h.Instance(), h.WhiteMat()) &&
                    CheckScenario36Mode(h, illum, QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT, "direct-only") &&
                    CheckScenario36Mode(h, illum, 0u, "full-tex");

    h.SetForceAntiFirefly(false);
    h.SetAdaptedLuminance(0.25f);
    h.ResetSkyAppearance();
    h.SetSuppressAutoEyeJitter(false);
    h.SetTonemapMode(QR_TONEMAP_MODE_OFF);
    const bool restored = h.RestoreScene();
    return ok && restored &&
           Require(h.ValidationErrors() == 0u,
                   "Scenario 36 zero Vulkan/NVRHI validation errors");
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2 || argv[1] == nullptr)
    {
        std::fprintf(stderr, "Usage: %s <shader_build_dir>\n", argv[0]);
        return 2;
    }

    SmokeHarness harness;
    if (!harness.Init(argv[1]))
    {
        harness.Shutdown();
        return 1;
    }

    using ScenarioFn = bool (*)(SmokeHarness &);
    static constexpr ScenarioFn kScenarios[] = {
        RunScenario1DefaultOn,
        RunScenario2DenseLightGrid,
        RunScenario3RestirChurn,
        RunScenario4VolumesAndCache,
        RunScenario5RestirGiAndResize,
        RunScenario6Froxels,
        RunScenario6bFroxelSingleCountAndConsumerParity,
        RunScenario7FinalGatherHalfRes,
        RunScenario8FinalGatherQuarterResSwitch,
        RunScenario9SsdoMicroOcclusion,
        RunScenario10Wave2FullAsyncCompute,
        RunScenario11W31RgbShAndWrcWarmup,
        RunScenario12W32IndirectSpecular,
        RunScenario12cViewmodelGrazingSpecularNoSalt,
        RunScenario12dDistantCreviceAndWaterGiStability,
        RunScenario12eDynamicMuzzleFlashRecovery,
        RunScenario13W33PomSsdoAndContactShadows,
        RunScenario14W35LocalVolumeStreamingTeleportAndObb,
        RunScenario15W36AsyncSkySplitTimingsAndLazyVram,
        RunScenario16DirectRestirVisSpatialSun,
        RunScenario17LightMemStaticGridAndFallback,
        RunScenario18TailPoolDtalSpreadAndEmissiveStability,
        RunScenario18dMovingMovableBrushCartStability,
        RunScenario18eBlinkingIndicatorAndActiveDirtyBoxStability,
        RunScenario19WallDtalRestirNoHaloAndMotionStability,
        RunScenario20PomCornerNoSunLeakAndMidRoughMetalStability,
        RunScenario21DarkRoomBlotchesAndCornerMicroLeak,
        RunScenario22PbrRoughGlossNoPlasticWashSdrAndAgx,
        RunScenario23RayOnlyNonEmissiveWrcCache,
        RunScenario30MultiClusterPillarRoomSmoothLightGrid,
        RunScenario31SunlitWindowRoomMultiBounceGi,
        RunScenario18gReachFalloffSdrAndHdr,
        RunScenario32LightGridCellBoundaryContinuity,
        RunScenario33DisjointDtalGroupVsLocalSphereNoBlotch,
        RunScenario34DirectSmoothnessNoStepsOrSpeckles,
        RunScenario32ExtinguishedDlightNoDarkSpot,
        RunScenario33FgRoughDielectricNoWhiteFilm,
        RunScenario34SkylightExplosionNailAndMuzzleBurst,
        RunScenario35DirectRestirMultiLightPostExplosionNoDarkRing,
        RunScenario36DarkRoomFlashRecoveryAndNoStuckGlow,
    };

    size_t firstIdx = 0u;
    size_t endIdx = std::size(kScenarios);
    if (argc >= 3 && argv[2] != nullptr)
    {
        const unsigned long idx = std::strtoul(argv[2], nullptr, 10);
        if (idx >= endIdx)
        {
            std::fprintf(stderr, "Invalid scenario index %lu (max %zu)\n", idx, endIdx - 1u);
            harness.Shutdown();
            return 2;
        }
        firstIdx = size_t(idx);
        endIdx = firstIdx + 1u;
    }

    bool ok = true;
    for (size_t i = firstIdx; i < endIdx; i++)
    {
        if (!kScenarios[i](harness))
        {
            ok = false;
            break;
        }
    }
    harness.Shutdown();
    ok = ok && Require(harness.ValidationErrors() == 0u,
                       "zero Vulkan/NVRHI validation errors overall (incl. shutdown)");
    if (!ok)
    {
        std::fprintf(stderr, "qray_idtech8_lighting_gpu FAILED\n");
        return 1;
    }
    std::printf("qray_idtech8_lighting_gpu PASSED (all %zu scenarios clean)\n", endIdx - firstIdx);
    return 0;
}
