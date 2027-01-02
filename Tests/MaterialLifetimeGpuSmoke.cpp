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
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

#include "VulkanValidationConfig.h"

namespace
{

constexpr uint32_t kWidth = 640u;
constexpr uint32_t kHeight = 360u;
constexpr uint32_t kBlueNoiseSize = 128u;
constexpr uint32_t kBlueNoiseLayers = 128u;

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

struct ColorStats
{
    double meanR = 0.0;
    double meanG = 0.0;
    double meanB = 0.0;
    uint32_t nonFiniteCount = 0u;
    uint64_t pixelCount = 0u;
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
    ~TestWindow() { Destroy(); }

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayMaterialLifetimeGpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Material Lifetime Smoke",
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
        XStoreName(display, handle, "QuakeRay Material Lifetime Smoke");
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

QrTransform MakeIdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

bool CreateSolidMaterial(QrInstance instance, uint32_t width, uint32_t height,
                         const uint8_t rgbaPixel[4], QrMaterial &outMat)
{
    std::vector<uint8_t> pixels(size_t(width) * size_t(height) * 4u);
    for (size_t i = 0; i < size_t(width) * size_t(height); i++)
    {
        pixels[i * 4u + 0u] = rgbaPixel[0];
        pixels[i * 4u + 1u] = rgbaPixel[1];
        pixels[i * 4u + 2u] = rgbaPixel[2];
        pixels[i * 4u + 3u] = rgbaPixel[3];
    }

    QrMaterialCreateInfo info = {};
    info.size = { width, height };
    info.textures.pDataAlbedoAlpha = pixels.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    return CheckQr(qrCreateMaterial(instance, &info, &outMat), "create solid material");
}

bool UploadStaticWallQuad(QrInstance instance, uint64_t uniqueID, QrMaterial mat)
{
    const float positions[4][3] = {
        { -4.0f, 2.5f, -1.5f },
        {  4.0f, 2.5f, -1.5f },
        {  4.0f, 2.5f,  4.5f },
        { -4.0f, 2.5f,  4.5f },
    };
    const float uvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = positions[i][0];
        verts[i].position[1] = positions[i][1];
        verts[i].position[2] = positions[i][2];
        verts[i].normal[1] = -1.0f;
        verts[i].texCoord[0] = uvs[i][0];
        verts[i].texCoord[1] = uvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 1u;
    }
    const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };

    QrGeometryUploadInfo geom = {};
    geom.uniqueID = uniqueID;
    geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    geom.geomType = QR_GEOMETRY_TYPE_STATIC;
    geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    geom.vertexCount = 4u;
    geom.pVertices = verts;
    geom.indexCount = 6u;
    geom.pIndices = indices;
    geom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    geom.geomMaterial.layerMaterials[0] = mat;
    geom.defaultRoughness = 0.7f;
    geom.defaultEmission = 4.0f;
    geom.transform = MakeIdentityTransform();
    return CheckQr(qrUploadGeometry(instance, &geom), "upload static wall quad");
}

bool UploadSwapchainUiQuad(QrInstance instance, QrMaterial mat)
{
    const float positions[4][3] = {
        { -0.45f, -0.45f, 0.0f },
        {  0.45f, -0.45f, 0.0f },
        {  0.45f,  0.45f, 0.0f },
        { -0.45f,  0.45f, 0.0f },
    };
    const float uvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    QrVertex verts[4] = {};
    for (int i = 0; i < 4; i++)
    {
        verts[i].position[0] = positions[i][0];
        verts[i].position[1] = positions[i][1];
        verts[i].position[2] = positions[i][2];
        verts[i].normal[2] = 1.0f;
        verts[i].texCoord[0] = uvs[i][0];
        verts[i].texCoord[1] = uvs[i][1];
        verts[i].packedColor = 0xFFFFFFFFu;
        verts[i].cluster = 0u;
    }
    const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    const float identityProj[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    const QrViewport viewport = { 0.0f, 0.0f, float(kWidth), float(kHeight), 0.0f, 1.0f };

    QrRasterizedGeometryUploadInfo upload = {};
    upload.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
    upload.vertexCount = 4u;
    upload.pVertices = verts;
    upload.indexCount = 6u;
    upload.pIndices = indices;
    upload.transform = MakeIdentityTransform();
    upload.color = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.texCoordScale[0] = 1.0f;
    upload.texCoordScale[1] = 1.0f;
    upload.material = mat;
    upload.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
    upload.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    upload.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    upload.scissor = { 0, 0, kWidth, kHeight };
    return CheckQr(qrUploadRasterizedGeometry(instance, &upload, identityProj, &viewport),
                   "upload swapchain UI quad");
}

ColorStats AnalyzeCenterRoi(const std::vector<uint8_t> &raw, uint32_t width, uint32_t height,
                            uint32_t rowPitch)
{
    ColorStats stats;
    const uint32_t x0 = width / 4u;
    const uint32_t x1 = (width * 3u) / 4u;
    const uint32_t y0 = height / 4u;
    const uint32_t y1 = (height * 3u) / 4u;
    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    for (uint32_t y = y0; y < y1; y++)
    {
        const uint8_t *row = raw.data() + size_t(y) * rowPitch;
        for (uint32_t x = x0; x < x1; x++)
        {
            const uint8_t *px = row + size_t(x) * 4u;
            sumR += double(px[0]) / 255.0;
            sumG += double(px[1]) / 255.0;
            sumB += double(px[2]) / 255.0;
            stats.pixelCount++;
        }
    }
    if (stats.pixelCount > 0u)
    {
        stats.meanR = sumR / double(stats.pixelCount);
        stats.meanG = sumG / double(stats.pixelCount);
        stats.meanB = sumB / double(stats.pixelCount);
    }
    return stats;
}

class LifetimeHarness
{
public:
    bool Init(const std::string &shaderFolder)
    {
        m_shaderDir = shaderFolder;
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
        return m_window.Create() && CreateRendererInstance();
    }

    void Shutdown()
    {
        if (m_instance != nullptr)
        {
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        // Keep readback buffer alive past qrDestroyInstance so pending teardown cannot touch freed memory.
        m_readbackRaw.clear();
        m_window.Destroy();
    }

    bool StartFrame()
    {
        QrStartFrameInfo start = {};
        start.presentMode = m_presentMode;
        start.maxFrameLatency = 1;
        start.hasFocus = 1;
        const QrResult res = qrStartFrame(m_instance, &start);
        if (res == QR_FEATURE_UNAVAILABLE && m_presentMode != QR_PRESENT_MODE_VSYNC)
        {
            m_presentMode = QR_PRESENT_MODE_VSYNC;
            start.presentMode = m_presentMode;
            return CheckQr(qrStartFrame(m_instance, &start), "start frame (vsync fallback)");
        }
        return CheckQr(res, "start frame");
    }

    bool SubmitFrame(bool uploadLight)
    {
        if (uploadLight)
        {
            QrDirectionalLightUploadInfo sun = {};
            sun.uniqueID = 100ull;
            sun.color = { { 4.0f, 4.0f, 4.0f } };
            sun.direction = { { 0.0f, 1.0f, -0.3f } };
            sun.angularDiameterDegrees = 1.0f;
            if (!CheckQr(qrUploadDirectionalLight(m_instance, &sun), "upload directional light"))
            {
                return false;
            }
        }

        const float eye[3] = { 0.0f, 0.0f, 1.5f };
        const float target[3] = { 0.0f, 2.5f, 1.5f };

        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { kWidth, kHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { { 0.05f, 0.05f, 0.05f } };
        sky.skyColorMultiplier = 1.0f;
        sky.skyLightMultiplier = 1.0f;

        QrDrawFrameTexturesParams tex = {};
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.minRoughness = 0.05f;
        std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 8.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 1.0f;
        tm.minAdaptedLuminance = 0.25f;
        tm.maxAdaptedLuminance = 0.25f;

        QrDrawFrameBloomParams bloom = {};
        bloom.bloomIntensity = 0.0f;
        QrPostEffectsBloomParams postBloom = {};
        postBloom.isActive = QR_FALSE;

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
        illum.restirEnabled = 0u;
        illum.restirCandidates = 8u;
        illum.lightGridEnabled = 1u;
        illum.lightVolumeEnabled = 1u;
        illum.lightVolumeWeight = 0.25f;
        illum.lightVolumeRays = 16u;
        illum.radianceCacheEnabled = 1u;
        illum.radianceCacheCellSize = 0.25f;
        illum.radianceCacheLodDistance = 25.6f;
        illum.radianceCacheAge = 30.0f;
        illum.radianceCacheSplitEnabled = 1u;
        illum.finalGatherEnabled = 1u;
        illum.finalGatherQuality = 0u;
        illum.ssdoEnabled = 1u;
        illum.ssdoStrength = 1.0f;
        illum.ssdoRadius = 0.45f;
        illum.asyncComputeEnabled = QR_TRUE;

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = double(m_frameCounter++) / 60.0;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.postEffectParams.pBloom = &postBloom;
        draw.pIlluminationParams = &illum;
        return CheckQr(qrDrawFrame(m_instance, &draw), "draw frame");
    }

    bool CaptureNextFrameAndWait(ColorStats &outStats)
    {
        if (!StartFrame())
        {
            return false;
        }

        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t rowPitch = 0u;
        uint64_t bufferSize = 0u;
        if (!CheckQr(qrGetFrameReadbackRequirements(m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
                                                    QR_TRUE, &width, &height, &rowPitch, &bufferSize),
                     "get readback requirements"))
        {
            return false;
        }
        m_readbackRaw.assign(size_t(bufferSize), 0u);

        QrFrameReadbackInfo rb = {};
        rb.width = width;
        rb.height = height;
        rb.rowPitch = rowPitch;
        rb.bufferSize = bufferSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackRaw.data();
        rb.frameId = QR_FRAME_ID_LATEST;

        uint64_t requestId = 0ull;
        if (!CheckQr(qrRequestFrameReadback(m_instance, &rb, &requestId), "request readback") ||
            !SubmitFrame(true))
        {
            return false;
        }

        for (uint32_t pump = 0; pump < 8u; pump++)
        {
            QrBool32 done = QR_FALSE;
            if (!CheckQr(qrGetFrameReadbackStatus(m_instance, requestId, &done), "readback status"))
            {
                return false;
            }
            if (done != QR_FALSE)
            {
                outStats = AnalyzeCenterRoi(m_readbackRaw, width, height, rowPitch);
                return true;
            }
            if (!StartFrame() || !SubmitFrame(true))
            {
                return false;
            }
        }
        std::fprintf(stderr, "FAIL: frame readback timed out\n");
        return false;
    }

    QrInstance Instance() const { return m_instance; }
    uint32_t ValidationErrors() const { return m_validationErrors.load(std::memory_order_relaxed); }

private:
    bool CreateRendererInstance()
    {
        if (!Require(m_validationConfig.IsActive(),
                     "VK_LAYER_KHRONOS_validation must be available and enabled"))
        {
            return false;
        }

        m_blueNoisePath = "BlueNoise_LDR_RGBA_128.png";
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Material Lifetime Smoke";
        info.pAppGUID = "7b8f9e10-3c4a-4e82-9a10-matlifetime";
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
        info.maxTextureCount = 512;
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

    qray::test::ScopedVulkanValidationConfig m_validationConfig{ "material_lifetime" };
    std::string m_shaderDir;
    std::string m_blueNoisePath;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;
    std::atomic<uint32_t> m_validationErrors{ 0u };
    uint32_t m_frameCounter = 0u;
    std::vector<uint8_t> m_readbackRaw;
};

bool UploadOutOfFrameSceneWithMaterial(QrInstance instance, const uint8_t rgbaPixel[4],
                                       QrMaterial &prevStaticMat)
{
    QrMaterial nextMat = QR_NO_MATERIAL;
    if (!CheckQr(qrBeginStaticGeometries(instance), "begin static geometries") ||
        !CreateSolidMaterial(instance, 256u, 256u, rgbaPixel, nextMat) ||
        !UploadStaticWallQuad(instance, 1ull, nextMat) ||
        !CheckQr(qrSubmitStaticGeometries(instance), "submit static geometries"))
    {
        return false;
    }

    if (prevStaticMat != QR_NO_MATERIAL)
    {
        if (!CheckQr(qrDestroyMaterial(instance, prevStaticMat), "destroy previous static material"))
        {
            return false;
        }
    }
    prevStaticMat = nextMat;
    return true;
}

bool UploadAndCaptureFirstFrameStats(LifetimeHarness &h, QrMaterial &staticMat, const uint8_t px[4],
                                     const char *label, ColorStats &outStats)
{
    if (!UploadOutOfFrameSceneWithMaterial(h.Instance(), px, staticMat) ||
        !h.CaptureNextFrameAndWait(outStats))
    {
        return false;
    }
    std::printf("Test 1 %s first-frame ROI: rgb=(%.3f, %.3f, %.3f)\n", label, outStats.meanR,
                outStats.meanG, outStats.meanB);
    return true;
}

bool RunTest1OutOfFrameStaticUploads(LifetimeHarness &h, QrMaterial &staticMat)
{
    static constexpr uint8_t kGreen[4] = { 20u, 240u, 20u, 255u };
    static constexpr uint8_t kBlue[4] = { 20u, 40u, 240u, 255u };

    // Warm up one frame so swapchainTextures exist before querying readback requirements
    // while keeping lazy acquire active for all subsequent out-of-frame uploads.
    if (!h.StartFrame() || !h.SubmitFrame(true))
    {
        return false;
    }

    ColorStats greenStats;
    if (!UploadAndCaptureFirstFrameStats(h, staticMat, kGreen, "green", greenStats) ||
        !Require(greenStats.meanG > greenStats.meanB * 1.4 && greenStats.meanG > 0.15,
                 "out-of-frame green texture visible on very first frame under async compute"))
    {
        return false;
    }

    ColorStats blueStats;
    if (!UploadAndCaptureFirstFrameStats(h, staticMat, kBlue, "blue", blueStats) ||
        !Require(blueStats.meanB > blueStats.meanG * 1.4 && blueStats.meanB > 0.15,
                 "out-of-frame blue replacement visible on very first frame under async compute"))
    {
        return false;
    }

    for (uint32_t iter = 2u; iter < 20u; iter++)
    {
        const uint8_t *px = (iter % 2u == 0u) ? kGreen : kBlue;
        if (!UploadOutOfFrameSceneWithMaterial(h.Instance(), px, staticMat) ||
            !h.StartFrame() || !h.SubmitFrame(true))
        {
            return false;
        }
    }

    return Require(h.ValidationErrors() == 0u,
                   "zero Vulkan validation errors after 20 out-of-frame static re-uploads");
}

bool RunTest2InFrameUiChurn(LifetimeHarness &h, QrMaterial &deferredUiMat)
{
    static constexpr uint8_t kTeal[4] = { 32u, 210u, 220u, 255u };
    static constexpr uint8_t kAmber[4] = { 235u, 170u, 30u, 255u };

    for (uint32_t frame = 0u; frame < 60u; frame++)
    {
        if (!h.StartFrame())
        {
            return false;
        }

        if (deferredUiMat != QR_NO_MATERIAL)
        {
            if (!CheckQr(qrDestroyMaterial(h.Instance(), deferredUiMat),
                         "destroy deferred UI preview material"))
            {
                return false;
            }
            deferredUiMat = QR_NO_MATERIAL;
        }

        if ((frame % 2u) == 0u)
        {
            QrMaterial transientMat = QR_NO_MATERIAL;
            if (!CreateSolidMaterial(h.Instance(), 128u, 128u, kAmber, transientMat) ||
                !CheckQr(qrDestroyMaterial(h.Instance(), transientMat),
                         "destroy transient in-frame material"))
            {
                return false;
            }
        }

        const uint32_t texDim = ((frame % 10u) == 0u) ? 1024u : 512u;
        QrMaterial curUiMat = QR_NO_MATERIAL;
        if (!CreateSolidMaterial(h.Instance(), texDim, texDim, (frame & 1u) ? kTeal : kAmber,
                                 curUiMat) ||
            !UploadSwapchainUiQuad(h.Instance(), curUiMat) ||
            !h.SubmitFrame(true))
        {
            return false;
        }

        deferredUiMat = curUiMat;
    }

    return Require(h.ValidationErrors() == 0u,
                   "zero Vulkan validation errors after 60 frames of bindless slot churn");
}

bool ReplaceSolidMaterialEx(QrInstance instance, QrMaterial targetMat, uint32_t width,
                            uint32_t height, const uint8_t rgbaPixel[4], bool withPbrMaps)
{
    const size_t pixelsCount = size_t(width) * size_t(height);
    std::vector<uint8_t> albedo(pixelsCount * 4u);
    std::vector<uint8_t> rme;
    std::vector<uint8_t> normal;
    for (size_t i = 0; i < pixelsCount; i++)
    {
        albedo[i * 4u + 0u] = rgbaPixel[0];
        albedo[i * 4u + 1u] = rgbaPixel[1];
        albedo[i * 4u + 2u] = rgbaPixel[2];
        albedo[i * 4u + 3u] = rgbaPixel[3];
    }
    QrMaterialCreateInfo info = {};
    info.size = { width, height };
    info.textures.pDataAlbedoAlpha = albedo.data();
    if (withPbrMaps)
    {
        rme.assign(pixelsCount * 4u, 0u);
        normal.assign(pixelsCount * 4u, 0u);
        for (size_t i = 0; i < pixelsCount; i++)
        {
            rme[i * 4u + 0u] = 160u;
            rme[i * 4u + 2u] = 255u;
            normal[i * 4u + 0u] = 128u;
            normal[i * 4u + 1u] = 128u;
            normal[i * 4u + 2u] = 255u;
            normal[i * 4u + 3u] = 255u;
        }
        info.textures.pDataRoughnessMetallicEmission = rme.data();
        info.textures.pDataNormal = normal.data();
    }
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    return CheckQr(qrReplaceMaterialContents(instance, targetMat, &info),
                   "replace material contents");
}

bool RunTest3ReplaceMaterialContents(LifetimeHarness &h, QrMaterial &staticMat)
{
    static constexpr uint32_t kResolutions[5] = { 256u, 512u, 1024u, 2048u, 512u };
    static constexpr uint8_t kRed[4] = { 235u, 25u, 25u, 255u };
    static constexpr uint8_t kGreen[4] = { 25u, 235u, 25u, 255u };

    if (!CheckQr(qrBeginStaticGeometries(h.Instance()), "Test 3 begin static") ||
        !UploadStaticWallQuad(h.Instance(), 1ull, staticMat) ||
        !CheckQr(qrSubmitStaticGeometries(h.Instance()), "Test 3 submit static"))
    {
        return false;
    }

    for (uint32_t i = 0u; i < 40u; i++)
    {
        const uint32_t dim = kResolutions[i % 5u];
        const bool withPbr = (i % 2u) == 0u;
        const uint8_t *px = (i % 2u == 0u) ? kRed : kGreen;
        if (!ReplaceSolidMaterialEx(h.Instance(), staticMat, dim, dim, px, withPbr) ||
            !h.StartFrame() || !h.SubmitFrame(true))
        {
            return false;
        }
    }

    ColorStats redStats;
    if (!ReplaceSolidMaterialEx(h.Instance(), staticMat, 512u, 512u, kRed, true) ||
        !h.StartFrame() || !h.SubmitFrame(true) ||
        !h.CaptureNextFrameAndWait(redStats))
    {
        return false;
    }
    std::printf("Test 3 red replace ROI: rgb=(%.3f, %.3f, %.3f)\n",
                redStats.meanR, redStats.meanG, redStats.meanB);
    return Require(redStats.meanR > redStats.meanG * 1.3 && redStats.meanR > 0.15,
                   "Test 3 replaced red material visible without static re-upload") &&
           Require(h.ValidationErrors() == 0u,
                   "zero Vulkan validation errors after 40 qrReplaceMaterialContents calls");
}

QrGeometryMaterialUpdateInfo BuildTest4MaterialUpdate(uint32_t i,
                                                      QrMaterial staticMat,
                                                      QrMaterial altMat)
{
    QrGeometryMaterialUpdateInfo upd = {};
    upd.staticUniqueID = 1ull;
    upd.updateMask = QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS;
    upd.geomMaterial.layerMaterials[0] = (i % 2u == 0u) ? altMat : staticMat;
    upd.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upd.layerColors[0] = { (i % 3u == 0u) ? 0.2f : 1.0f,
                           (i % 3u == 1u) ? 0.2f : 1.0f,
                           (i % 3u == 2u) ? 0.2f : 1.0f, 1.0f };
    upd.defaultRoughness = 0.15f + 0.01f * float(i % 50u);
    upd.defaultMetallicity = (i % 4u == 0u) ? 0.8f : 0.0f;
    upd.defaultEmission = 4.0f;
    upd.passThroughType = (i % 5u == 0u) ? QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR
                                         : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    upd.subsurfaceColor = { 1.0f, 0.3f, 0.2f };
    upd.subsurfaceRadius = 0.05f;
    upd.subsurfaceStrength = (i % 6u == 0u) ? 0.5f : 0.0f;
    upd.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT |
                ((i % 6u == 0u) ? QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT : 0u);
    return upd;
}

bool RunTest4UpdateGeometryMaterials(LifetimeHarness &h, QrMaterial staticMat)
{
    static constexpr uint8_t kWhite[4] = { 240u, 240u, 240u, 255u };
    QrMaterial altMat = QR_NO_MATERIAL;
    if (!CreateSolidMaterial(h.Instance(), 256u, 256u, kWhite, altMat))
    {
        return false;
    }

    for (uint32_t i = 0u; i < 60u; i++)
    {
        const QrGeometryMaterialUpdateInfo upd = BuildTest4MaterialUpdate(i, staticMat, altMat);
        if (!CheckQr(qrUpdateGeometryMaterials(h.Instance(), 1u, &upd),
                     "Test 4 update geometry material") ||
            !h.StartFrame() || !h.SubmitFrame(true))
        {
            qrDestroyMaterial(h.Instance(), altMat);
            return false;
        }
    }

    // Verify incompatible BLAS bucket switch (OPAQUE -> GLASS) is rejected cleanly.
    QrGeometryMaterialUpdateInfo glassAttempt = {};
    glassAttempt.staticUniqueID = 1ull;
    glassAttempt.updateMask = QR_GEOMETRY_MATERIAL_UPDATE_FLAGS_BIT;
    glassAttempt.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
    const QrResult glassRes = qrUpdateGeometryMaterials(h.Instance(), 1u, &glassAttempt);
    if (!Require(glassRes == QR_CANT_UPDATE_MATERIAL,
                 "Test 4 OPAQUE->GLASS must return QR_CANT_UPDATE_MATERIAL"))
    {
        qrDestroyMaterial(h.Instance(), altMat);
        return false;
    }

    // Switch to bright blue-tinted white material and verify readback reflects update.
    QrGeometryMaterialUpdateInfo tintUpd = {};
    tintUpd.staticUniqueID = 1ull;
    tintUpd.updateMask = QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS;
    tintUpd.geomMaterial.layerMaterials[0] = altMat;
    tintUpd.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    tintUpd.layerColors[0] = { 0.1f, 0.1f, 1.0f, 1.0f };
    tintUpd.defaultRoughness = 0.7f;
    tintUpd.defaultEmission = 4.0f;
    tintUpd.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    tintUpd.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
    ColorStats blueStats;
    const bool ok = CheckQr(qrUpdateGeometryMaterials(h.Instance(), 1u, &tintUpd),
                            "Test 4 tint update") &&
                    h.StartFrame() && h.SubmitFrame(true) &&
                    h.CaptureNextFrameAndWait(blueStats) &&
                    Require(blueStats.meanB > blueStats.meanR * 1.3 && blueStats.meanB > 0.1,
                            "Test 4 updated layerColors visible without static re-upload") &&
                    Require(h.ValidationErrors() == 0u,
                            "zero Vulkan validation errors after 60 qrUpdateGeometryMaterials calls");
    qrDestroyMaterial(h.Instance(), altMat);
    std::printf("Test 4 blue tint ROI: rgb=(%.3f, %.3f, %.3f)\n",
                blueStats.meanR, blueStats.meanG, blueStats.meanB);
    return ok;
}

bool RunTest5RepeatedOutOfFrameDestroy(LifetimeHarness &h,
                                       const uint8_t colorA[4],
                                       const uint8_t colorB[4])
{
    for (uint32_t i = 0u; i < 30u; i++)
    {
        QrMaterial tmp = QR_NO_MATERIAL;
        if (!CreateSolidMaterial(h.Instance(), 512u, 512u, (i & 1u) ? colorA : colorB, tmp) ||
            !CheckQr(qrDestroyMaterial(h.Instance(), tmp), "Test 5 out-of-frame destroy") ||
            !h.StartFrame() || !h.SubmitFrame(true))
        {
            return false;
        }
    }
    return true;
}

bool RunTest5OutOfFrameDestroyAnd4kAllocation(LifetimeHarness &h)
{
    static constexpr uint8_t kCyan[4] = { 20u, 220u, 220u, 255u };
    static constexpr uint8_t kMagenta[4] = { 220u, 20u, 220u, 255u };

    if (!RunTest5RepeatedOutOfFrameDestroy(h, kCyan, kMagenta))
    {
        return false;
    }

    // 4096x4096 RGBA8 mipmapped (~85.3 MiB) verifies removal of the 64 MiB VMA buddy ceiling.
    QrMaterial tex4k = QR_NO_MATERIAL;
    if (!CreateSolidMaterial(h.Instance(), 4096u, 4096u, kCyan, tex4k) ||
        !h.StartFrame() || !h.SubmitFrame(true) ||
        !ReplaceSolidMaterialEx(h.Instance(), tex4k, 4096u, 4096u, kMagenta, false) ||
        !h.StartFrame() || !h.SubmitFrame(true) ||
        !CheckQr(qrDestroyMaterial(h.Instance(), tex4k), "Test 5 destroy 4k texture") ||
        !h.StartFrame() || !h.SubmitFrame(true))
    {
        return false;
    }

    return Require(h.ValidationErrors() == 0u,
                   "zero Vulkan validation errors after Test 5 out-of-frame destroy + 4K texture");
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2 || argv[1] == nullptr)
    {
        std::fprintf(stderr, "Usage: %s <shader_build_dir>\n", argv[0]);
        return 2;
    }

    LifetimeHarness harness;
    if (!harness.Init(argv[1]))
    {
        harness.Shutdown();
        return 1;
    }

    QrMaterial staticMat = QR_NO_MATERIAL;
    QrMaterial deferredUiMat = QR_NO_MATERIAL;

    bool ok = RunTest1OutOfFrameStaticUploads(harness, staticMat) &&
              RunTest2InFrameUiChurn(harness, deferredUiMat) &&
              RunTest3ReplaceMaterialContents(harness, staticMat) &&
              RunTest4UpdateGeometryMaterials(harness, staticMat) &&
              RunTest5OutOfFrameDestroyAnd4kAllocation(harness);

    if (staticMat != QR_NO_MATERIAL)
    {
        qrDestroyMaterial(harness.Instance(), staticMat);
    }
    if (deferredUiMat != QR_NO_MATERIAL)
    {
        qrDestroyMaterial(harness.Instance(), deferredUiMat);
    }

    harness.Shutdown();
    ok = ok && Require(harness.ValidationErrors() == 0u,
                       "zero Vulkan/NVRHI validation errors overall (incl. shutdown)");
    if (!ok)
    {
        std::fprintf(stderr, "qray_material_lifetime_gpu FAILED\n");
        return 1;
    }
    std::printf("qray_material_lifetime_gpu PASSED\n");
    return 0;
}
