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

#include "RHI/RhiFrameContext.h"
#include "RHI/RhiLiquidWavePass.h"
#include "VulkanTestContext.h"
#include "VulkanValidationConfig.h"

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

namespace
{

constexpr uint32_t kWidth = 320;
constexpr uint32_t kHeight = 180;
constexpr uint32_t kBlueNoiseSize = 128;
constexpr uint32_t kBlueNoiseLayers = 128;

std::atomic<uint32_t> g_validationErrors{ 0u };

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

void PrintMessage(const char *message, void *)
{
    if (message == nullptr)
    {
        return;
    }
    if (qray::test::IsValidationErrorMessage(message))
    {
        g_validationErrors.fetch_add(1u, std::memory_order_relaxed);
    }
    std::fprintf(stderr, "%s\n", message);
}

bool CheckCond(bool cond, const char *what)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", what);
        return false;
    }
    return true;
}

bool CheckQr(QrResult result, const char *what)
{
    if (result != QR_SUCCESS)
    {
        std::fprintf(stderr, "FAIL: %s: %s\n", what, qrGetResultDescription(result));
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
        for (int b = 0; b < 8; b++)
        {
            const uint32_t mask = (state & 1u) ? 0xEDB88320u : 0u;
            state = (state >> 1u) ^ mask;
        }
    }
    return state ^ 0xFFFFFFFFu;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t size)
{
    uint32_t a = 1u;
    uint32_t b = 0u;
    for (size_t i = 0; i < size; i++)
    {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16u) | a;
}

void WritePngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t size)
{
    AppendBe32(out, uint32_t(size));
    const size_t typeOffset = out.size();
    out.insert(out.end(), type, type + 4u);
    if (size > 0u)
    {
        out.insert(out.end(), data, data + size);
    }
    AppendBe32(out, UpdateCrc32(out.data() + typeOffset, 4u + size));
}

std::vector<uint8_t> EncodeRgbaPngMemory(uint32_t width, uint32_t height, uint32_t rowBytes, const uint8_t *rgba)
{
    std::vector<uint8_t> raw;
    raw.reserve(size_t(height) * (size_t(rowBytes) + 1u));
    for (uint32_t y = 0; y < height; y++)
    {
        raw.push_back(0u);
        raw.insert(raw.end(), rgba + size_t(y) * rowBytes, rgba + size_t(y) * rowBytes + rowBytes);
    }

    std::vector<uint8_t> z = { 0x78u, 0x01u };
    size_t offset = 0u;
    while (offset < raw.size())
    {
        const size_t blockLen = std::min<size_t>(65535u, raw.size() - offset);
        const bool isLast = (offset + blockLen) == raw.size();
        z.push_back(isLast ? 0x01u : 0x00u);
        const uint16_t len16 = uint16_t(blockLen);
        const uint16_t nlen16 = uint16_t(~len16);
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
    *size = 0;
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

    if (std::string(path).find("BlueNoise") != std::string::npos)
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
        wc.lpszClassName = L"QuakeRayLiquidWaveGpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Liquid Wave GPU Smoke",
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
            std::fprintf(stderr, "FAIL: open X11 display failed\n");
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
        XStoreName(display, handle, "QuakeRay liquid wave gpu smoke");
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

    const float up[3] = { 0.0f, 0.0f, 1.0f };
    float sx = fwd[1] * up[2] - fwd[2] * up[1];
    float sy = fwd[2] * up[0] - fwd[0] * up[2];
    float sz = fwd[0] * up[1] - fwd[1] * up[0];
    const float slen = std::sqrt(sx * sx + sy * sy + sz * sz);
    sx /= slen;
    sy /= slen;
    sz /= slen;

    const float ux = sy * fwd[2] - sz * fwd[1];
    const float uy = sz * fwd[0] - sx * fwd[2];
    const float uz = sx * fwd[1] - sy * fwd[0];

    outView[0] = sx;  outView[1] = ux;  outView[2] = -fwd[0];  outView[3] = 0.0f;
    outView[4] = sy;  outView[5] = uy;  outView[6] = -fwd[1];  outView[7] = 0.0f;
    outView[8] = sz;  outView[9] = uz;  outView[10] = -fwd[2]; outView[11] = 0.0f;
    outView[12] = -(sx * eye[0] + sy * eye[1] + sz * eye[2]);
    outView[13] = -(ux * eye[0] + uy * eye[1] + uz * eye[2]);
    outView[14] = (fwd[0] * eye[0] + fwd[1] * eye[1] + fwd[2] * eye[2]);
    outView[15] = 1.0f;
}

QrTransform MakeTranslationTransform(float tx, float ty, float tz)
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    t.matrix[0][3] = tx;
    t.matrix[1][3] = ty;
    t.matrix[2][3] = tz;
    return t;
}

class LiquidWaveGpuHarness
{
public:
    explicit LiquidWaveGpuHarness(std::string shaderDir) : m_shaderDir(std::move(shaderDir))
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~LiquidWaveGpuHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_whiteMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_whiteMat);
                m_whiteMat = QR_NO_MATERIAL;
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
    }

    bool Init()
    {
        if (!m_window.Create())
        {
            return false;
        }

#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = {
            .hinstance = GetModuleHandleW(nullptr),
            .hwnd = m_window.handle,
        };
#else
        QrXlibSurfaceCreateInfo surface = {
            .dpy = m_window.display,
            .window = m_window.handle,
        };
#endif

        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Liquid Wave GPU Smoke";
        info.pAppGUID = "e5210a3b-61f8-4f63-bf75-a169fa2c4170";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pfnPrint = PrintMessage;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = "BlueNoise_LDR_RGBA_128.png";
        info.primaryRaysMaxAlbedoLayers = 1;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = 1;
        info.allowGeometryWithSkyFlag = 1;
        info.rasterizedMaxVertexCount = 1u << 12;
        info.rasterizedMaxIndexCount = 1u << 13;
        info.rasterizedVertexColorGamma = 1;
        info.rasterizedSkyCubemapSize = 32;
        info.maxTextureCount = 64;
        info.textureSamplerForceMinificationFilterLinear = 1;
        info.textureSamplerForceNormalMapFilterLinear = 1;
        info.originalAlbedoAlphaTextureIsSRGB = 1;
        info.overridenAlbedoAlphaTextureIsSRGB = 1;

        if (!CheckQr(qrCreateInstance(&info, &m_instance), "qrCreateInstance"))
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
        if (!CheckQr(qrSetSpatialConvention(m_instance, &conv), "qrSetSpatialConvention"))
        {
            return false;
        }

        const uint8_t white[16] = {
            255, 255, 255, 255, 255, 255, 255, 255,
            255, 255, 255, 255, 255, 255, 255, 255,
        };
        QrMaterialCreateInfo matInfo = {};
        matInfo.size = { 2, 2 };
        matInfo.textures.pDataAlbedoAlpha = white;
        matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        return CheckQr(qrCreateMaterial(m_instance, &matInfo, &m_whiteMat), "qrCreateMaterial");
    }

    bool UploadLiquidPoolAndWaterfall(uint64_t uid,
                                      QrGeometryPassThroughType passThrough,
                                      uint32_t extraFlags,
                                      float xOffset,
                                      float yOffset,
                                      float zHeight,
                                      bool includeWaterfall)
    {
        std::vector<QrVertex> verts = {
            { { -2.0f, -2.0f, zHeight }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 2.0f, -2.0f, zHeight },  0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 2.0f, 2.0f, zHeight },   0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { -2.0f, 2.0f, zHeight },  0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
        };
        std::vector<uint32_t> indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        if (includeWaterfall)
        {
            verts.push_back({ { 2.0f, 2.0f, zHeight - 2.0f },  0u, { 0.0f, 1.0f, 0.0f }, 0u, { 1.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} });
            verts.push_back({ { -2.0f, 2.0f, zHeight - 2.0f }, 0u, { 0.0f, 1.0f, 0.0f }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} });
            indices.insert(indices.end(), { 3u, 2u, 4u, 3u, 4u, 5u });
        }

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.flags = extraFlags | QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        geom.geomType = QR_GEOMETRY_TYPE_STATIC;
        geom.passThroughType = passThrough;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = uint32_t(verts.size());
        geom.pVertices = verts.data();
        geom.indexCount = uint32_t(indices.size());
        geom.pIndices = indices.data();
        geom.layerColors[0] = { 0.6f, 0.8f, 0.9f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = m_whiteMat;
        geom.defaultRoughness = 0.05f;
        geom.defaultMetallicity = 0.0f;
        geom.transform = MakeTranslationTransform(xOffset, yOffset, 0.0f);
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry liquid");
    }

    bool UploadDynamicBox(uint64_t uid, float xOffset, float yOffset, float zOffset)
    {
        const QrVertex verts[4] = {
            { { -0.35f, -0.35f, -0.35f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 0.35f, -0.35f, -0.35f },  0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 0.35f, 0.35f, 0.35f },    0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { -0.35f, 0.35f, 0.35f },   0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
        };
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = 4u;
        geom.pVertices = verts;
        geom.indexCount = 6u;
        geom.pIndices = indices;
        geom.layerColors[0] = { 0.9f, 0.5f, 0.2f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = m_whiteMat;
        geom.defaultRoughness = 0.6f;
        geom.transform = MakeTranslationTransform(xOffset, yOffset, zOffset);
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry dynamic box");
    }

    template <typename UploadFn>
    bool StepFrame(double simTimeSec, const float eye[3], UploadFn &&uploadFn)
    {
        QrStartFrameInfo start = {};
        start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
        start.maxFrameLatency = 1;
        start.hasFocus = 1;
        if (!CheckQr(qrStartFrame(m_instance, &start), "qrStartFrame") ||
            !CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame"))
        {
            return false;
        }
        if (!uploadFn())
        {
            return false;
        }

        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { kWidth, kHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.25f, 0.30f, 0.40f };
        sky.skyColorMultiplier = 1.0f;
        sky.skyLightMultiplier = 1.0f;

        QrDrawFrameTexturesParams tex = {};
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.minRoughness = 0.02f;
        std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 6.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 1.0f;
        tm.minAdaptedLuminance = 0.25f;
        tm.maxAdaptedLuminance = 0.25f;

        QrDrawFrameIlluminationParams illum = {};
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_FALSE;

        const float target[3] = { 1.5f, 0.0f, 0.0f };
        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = simTimeSec;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = &illum;

        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    bool UploadInitialStaticPools()
    {
        return CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries") &&
               UploadLiquidPoolAndWaterfall(
                   101ull, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, 0u, 0.0f, 0.0f, 0.0f, true) &&
               UploadLiquidPoolAndWaterfall(
                   102ull, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, QR_GEOMETRY_UPLOAD_TURB_WARP_BIT,
                   5.0f, 0.0f, 0.0f, false) &&
               CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries");
    }

    bool EmitInitialImpulses()
    {
        QrLiquidSplashInfo splash = {};
        splash.medium = QR_PARTICLE_MEDIUM_WATER;
        splash.origin = { { 0.2f, 0.1f, 0.0f } };
        splash.normal = { { 0.0f, 0.0f, 1.0f } };
        splash.velocity = { { 0.0f, 0.0f, -6.0f } };
        splash.sizeScale = 1.0f;
        splash.impactEnergy = 1.0f;
        if (!CheckQr(qrSpawnLiquidSplash(m_instance, &splash), "qrSpawnLiquidSplash"))
        {
            return false;
        }

        QrLiquidWaveImpulseInfo lavaImp = {};
        lavaImp.position = { { 5.0f, 0.0f, 0.0f } };
        lavaImp.velocity = { { 0.0f, 0.0f, -5.0f } };
        lavaImp.radius = 0.65f;
        lavaImp.strength = 1.2f;
        lavaImp.medium = QR_PARTICLE_MEDIUM_LAVA;
        lavaImp.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;
        return CheckQr(qrAddLiquidWaveImpulse(m_instance, &lavaImp), "qrAddLiquidWaveImpulse");
    }

    bool RunAll()
    {
        if (!UploadInitialStaticPools())
        {
            return false;
        }

        double simTime = 0.0;
        for (uint32_t f = 0; f < 6; f++)
        {
            simTime += 1.0 / 60.0;
            const float camX = -4.0f + float(f) * 0.25f;
            const float eye[3] = { camX, -4.0f, (f == 2u) ? 0.5f : 2.5f };

            if (f == 1u && !EmitInitialImpulses())
            {
                return false;
            }

            if (!StepFrame(simTime, eye, [&]() {
                    const float boxZ = (f < 2u) ? 0.55f : -0.08f;
                    return UploadDynamicBox(501ull, -1.0f + 0.4f * float(f), 0.0f, boxZ);
                }))
            {
                return false;
            }
        }

        // Frame 6: paused frame (dt == 0) to verify zero-dt wave freeze and GPU counter clear.
        {
            const float eye[3] = { -2.75f, -4.0f, 2.5f };
            if (!StepFrame(simTime, eye, [&]() { return UploadDynamicBox(501ull, 1.0f, 0.0f, 0.05f); }))
            {
                return false;
            }
        }

        // Frame 7..8: reset static scene and rebuild a static water pool cleanly.
        if (!CheckQr(qrBeginStaticGeometries(m_instance), "reset begin static") ||
            !UploadLiquidPoolAndWaterfall(
                201ull, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, 0u, 0.0f, 0.0f, 0.0f, false) ||
            !CheckQr(qrSubmitStaticGeometries(m_instance), "reset submit static"))
        {
            return false;
        }
        {
            simTime += 1.0 / 60.0;
            const float eye[3] = { -3.0f, -3.0f, 2.0f };
            if (!StepFrame(simTime, eye, []() { return true; }))
            {
                return false;
            }
        }

        return CheckCond(g_validationErrors.load(std::memory_order_relaxed) == 0u,
                         "Expected 0 Vulkan validation errors");
    }

private:
    std::string m_shaderDir;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_whiteMat = QR_NO_MATERIAL;
};

qray::LiquidWakeMoverBounds MakeBoxPlungeMover(
    float cx, float cy, float halfXY, float height, float prevZMin, float curZMin)
{
    qray::LiquidWakeMoverBounds m = {};
    m.prevMin[0] = cx - halfXY; m.prevMin[1] = cy - halfXY; m.prevMin[2] = prevZMin;
    m.prevMax[0] = cx + halfXY; m.prevMax[1] = cy + halfXY; m.prevMax[2] = prevZMin + height;
    m.min[0] = cx - halfXY;     m.min[1] = cy - halfXY;     m.min[2] = curZMin;
    m.max[0] = cx + halfXY;     m.max[1] = cy + halfXY;     m.max[2] = curZMin + height;
    m.hasPrev = true;
    m.allowAutoSplash = true;
    return m;
}

qray::LiquidWakeMoverBounds MakePlungeMover(float cx, float cy, float radius, float prevZMin, float curZMin)
{
    return MakeBoxPlungeMover(cx, cy, radius, 0.6f, prevZMin, curZMin);
}

qray::LiquidWaveBuildResult BuildDedupTestPool()
{
    qray::LiquidWaveBuildResult build;
    build.sceneUp[0] = 0.0f;
    build.sceneUp[1] = 0.0f;
    build.sceneUp[2] = 1.0f;
    qray::LiquidPoolSurface pool = {};
    pool.minXY[0] = -4.0f; pool.maxXY[0] = 4.0f;
    pool.minXY[1] = -4.0f; pool.maxXY[1] = 4.0f;
    pool.planeHeight = 0.0f;
    pool.medium = QR_PARTICLE_MEDIUM_WATER;
    build.pools.push_back(pool);
    return build;
}

QrLiquidWaveImpulseInfo MakeHostRingImpulse(float x, float y, float radius)
{
    QrLiquidWaveImpulseInfo ring = {};
    ring.position = { { x, y, 0.0f } };
    ring.velocity = { { 0.0f, 0.0f, -5.0f } };
    ring.radius = radius;
    ring.strength = 1.0f;
    ring.medium = QR_PARTICLE_MEDIUM_WATER;
    ring.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;
    return ring;
}

struct DedupStepArgs
{
    uint32_t fi = 0u;
    float simTime = 0.0f;
    const QrLiquidWaveImpulseInfo *cpuImp = nullptr;
    uint32_t cpuCount = 0u;
    std::vector<qray::LiquidWakeMoverBounds> movers;
};

void ExecuteDedupStep(
    qray::rhi::RhiFrameContext &frameCtx,
    nvrhi::IDevice *dev,
    qray::RhiLiquidWavePass &wavePass,
    const qray::LiquidWaveBuildResult &build,
    const DedupStepArgs &args,
    std::vector<qray::LiquidAutoSplashEvent> &outEvents)
{
    frameCtx.BeginSlot(args.fi % qray::MAX_FRAMES_IN_FLIGHT);
    nvrhi::ICommandList *cmd = frameCtx.GetCommandList(args.fi % qray::MAX_FRAMES_IN_FLIGHT);
    qray::RhiLiquidWavePass::UpdateInputs in = {};
    in.frameIndex = args.fi % qray::MAX_FRAMES_IN_FLIGHT;
    in.staticGeneration = 1u;
    in.pWaveBuild = &build;
    in.pMovers = &args.movers;
    in.pCpuImpulses = args.cpuImp;
    in.cpuImpulseCount = args.cpuCount;
    in.dt = 0.016f;
    in.simTime = args.simTime;
    wavePass.Update(cmd, in);
    wavePass.ConsumeAutoSplashEvents(outEvents);
    frameCtx.EndSlot(args.fi % qray::MAX_FRAMES_IN_FLIGHT);
    dev->waitForIdle();
}

bool VerifyAutoSplashDedupWithRhiPass(std::string shaderDir)
{
    if (!shaderDir.empty() && shaderDir.back() != '/' && shaderDir.back() != '\\')
    {
        shaderDir.push_back('/');
    }

    VulkanTestContext ctx;
    nvrhi::IDevice *dev = ctx.context.GetDevice();
    qray::rhi::RhiFrameContext frameCtx;
    if (!CheckCond(frameCtx.Create(dev, qray::MAX_FRAMES_IN_FLIGHT), "Create RhiFrameContext for dedup check"))
    {
        return false;
    }

    qray::RhiLiquidWavePass wavePass;
    qray::RhiLiquidWavePass::CreateInfo ci = {};
    ci.pDevice = dev;
    ci.pFrameContext = &frameCtx;
    ci.pShaderFolderPath = shaderDir.c_str();
    if (!CheckCond(wavePass.Create(ci), "Create RhiLiquidWavePass for dedup check"))
    {
        return false;
    }

    const qray::LiquidWaveBuildResult build = BuildDedupTestPool();
    bool ok = true;
    std::vector<qray::LiquidAutoSplashEvent> events;
    std::vector<qray::LiquidAutoSplashEvent> hostEvents;
    std::vector<qray::LiquidAutoSplashEvent> secondHostRead;

    // 1. Explicit host RING suppresses auto-splash near same point; distant mover still splashes; queue drains.
    const QrLiquidWaveImpulseInfo hostRing = MakeHostRingImpulse(1.0f, 1.0f, 0.5f);
    ExecuteDedupStep(frameCtx, dev, wavePass, build,
                     { 0u, 1.0f, &hostRing, 1u, { MakePlungeMover(1.1f, 1.0f, 0.25f, 0.05f, -0.05f) } }, events);
    ok &= CheckCond(events.empty(), "Explicit host ring impulse must suppress nearby auto-splash");

    // 2. Overlapping ragdoll sub-meshes dedup to 1; separate chunks >= 0.55m apart each splash.
    ExecuteDedupStep(frameCtx, dev, wavePass, build,
                     { 1u, 1.5f, nullptr, 0u, {
                           MakePlungeMover(0.0f, 0.0f, 0.35f, 0.05f, -0.05f),
                           MakePlungeMover(0.15f, 0.10f, 0.30f, 0.05f, -0.05f),
                           MakePlungeMover(-1.2f, 0.0f, 0.15f, 0.05f, -0.05f),
                       } },
                     events);
    ok &= CheckCond(events.size() == 2u, "Expected 1 merged ragdoll splash + 1 separate chunk splash");

    wavePass.ConsumeAutoSplashEvents(events);
    ok &= CheckCond(events.empty(), "ConsumeAutoSplashEvents must drain queue to 0");
    wavePass.ConsumeHostAutoSplashEvents(hostEvents);
    ok &= CheckCond(hostEvents.size() == 2u, "Expected 2 host auto-splash events queued so far");

    // 3. Same-frame priority: small meat cap before large ragdoll -> large ragdoll wins dedup.
    ExecuteDedupStep(frameCtx, dev, wavePass, build,
                     { 2u, 2.0f, nullptr, 0u, {
                           MakeBoxPlungeMover(0.0f, 0.0f, 0.12f, 0.24f, 0.05f, -0.05f),
                           MakeBoxPlungeMover(0.10f, 0.05f, 0.55f, 1.30f, 0.05f, -0.05f),
                       } },
                     events);
    ok &= CheckCond(events.size() == 1u && events[0].sizeScale > 1.5f,
                    "Large ragdoll must take priority over small meat cap on same frame");

    // 4. Small explicit host bullet ring (0.24m) must NOT suppress large falling ragdoll (1.1x1.1x1.3m).
    const QrLiquidWaveImpulseInfo bulletRing = MakeHostRingImpulse(1.5f, 1.5f, 0.24f);
    ExecuteDedupStep(frameCtx, dev, wavePass, build,
                     { 3u, 2.5f, &bulletRing, 1u, {
                           MakeBoxPlungeMover(1.6f, 1.5f, 0.55f, 1.30f, 0.05f, -0.05f),
                       } },
                     events);
    ok &= CheckCond(events.size() == 1u && events[0].sizeScale > 1.5f,
                    "Small explicit bullet ring must not suppress large falling ragdoll");

    // 5. Comparable explicit host ring (0.55m) still suppresses nearby ragdoll auto-splash.
    const QrLiquidWaveImpulseInfo bigRing = MakeHostRingImpulse(-1.5f, 1.5f, 0.55f);
    ExecuteDedupStep(frameCtx, dev, wavePass, build,
                     { 4u, 3.0f, &bigRing, 1u, {
                           MakeBoxPlungeMover(-1.4f, 1.5f, 0.55f, 1.30f, 0.05f, -0.05f),
                       } },
                     events);
    wavePass.ConsumeHostAutoSplashEvents(hostEvents);
    wavePass.ConsumeHostAutoSplashEvents(secondHostRead);
    ok &= CheckCond(events.empty(), "Comparable explicit host ring must suppress duplicate auto-splash");
    ok &= CheckCond(hostEvents.size() == 2u && secondHostRead.empty(),
                    "ConsumeHostAutoSplashEvents must return queued events and drain cleanly");

    wavePass.ReleaseTargets();
    frameCtx.WaitForIdle();
    return ok && CheckCond(ctx.errors.load() == 0u, "Expected 0 Vulkan validation errors in dedup check");
}

} // namespace

int main(int argc, char **argv)
{
    qray::test::ScopedVulkanValidationConfig validationCfg("liquid_wave_gpu_smoke");
    const std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? std::string(argv[1]) : std::string("Build");
    {
        LiquidWaveGpuHarness harness(shaderDir);
        if (!harness.Init() || !harness.RunAll())
        {
            return 1;
        }
    }
    if (!VerifyAutoSplashDedupWithRhiPass(shaderDir))
    {
        return 1;
    }

    std::printf("LiquidWaveGpuSmoke PASSED\n");
    return 0;
}
