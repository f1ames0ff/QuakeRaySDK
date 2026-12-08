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

#include "RHI/DynamicBlasShape.h"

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
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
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

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

void PrintMessage(const char *message, void *)
{
    if (message != nullptr)
    {
        std::fprintf(stderr, "%s\n", message);
    }
}

bool Require(bool cond, const char *what)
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

    std::vector<uint8_t> z;
    z.reserve(raw.size() + 256u);
    z.push_back(0x78u);
    z.push_back(0x01u);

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
        wc.lpszClassName = L"QuakeRayAccelStructSpikeTest";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay AccelStruct Spike Test",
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
        XStoreName(display, handle, "QuakeRay accel struct spike test");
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

bool TestMonotonicPeakEnvelopeCpu()
{
    auto makeShape = [](const std::vector<std::pair<uint32_t, uint32_t>> &items) {
        std::vector<uint32_t> s;
        s.reserve(items.size() * 5u);
        for (const auto &[prims, verts] : items)
        {
            s.push_back(prims);
            s.push_back(verts);
            s.push_back(80u);
            s.push_back(1u);
            s.push_back(0u);
        }
        return s;
    };

    std::vector<std::pair<uint32_t, uint32_t>> burstItems;
    burstItems.reserve(40);
    for (uint32_t i = 0; i < 40; i++)
    {
        burstItems.emplace_back(20u + i, 30u + i);
    }
    const std::vector<uint32_t> burst40 = makeShape(burstItems);
    const std::vector<uint32_t> quiet2 = makeShape({ { 5u, 10u }, { 10u, 20u } });

    std::vector<uint32_t> peakPrims;
    std::vector<uint32_t> peakVerts;
    std::vector<uint32_t> scratchPrims;
    std::vector<uint32_t> scratchVerts;

    qray::rhi::MergeMonotonicPeakCounts(burst40, peakPrims, peakVerts, scratchPrims, scratchVerts);
    if (!Require(peakPrims.size() == 40u && peakVerts.size() == 40u, "burst40 peak size") ||
        !Require(peakPrims[0] == 59u && peakPrims[39] == 20u, "burst40 sorted peak prims") ||
        !Require(peakVerts[0] == 69u && peakVerts[39] == 30u, "burst40 sorted peak verts"))
    {
        return false;
    }

    qray::rhi::MergeMonotonicPeakCounts(quiet2, peakPrims, peakVerts, scratchPrims, scratchVerts);
    if (!Require(peakPrims.size() == 40u && peakVerts.size() == 40u, "quiet2 must not shrink peak size") ||
        !Require(peakPrims[0] == 59u && peakPrims[39] == 20u, "quiet2 must retain peak prims") ||
        !Require(peakVerts[0] == 69u && peakVerts[39] == 30u, "quiet2 must retain peak verts"))
    {
        return false;
    }

    std::vector<uint32_t> envelopeCounts;
    std::vector<uint32_t> fitScratch;
    qray::rhi::BuildSortedShapeCounts(burst40, envelopeCounts);
    if (!Require(qray::rhi::DynamicShapeSortedFitsCached(envelopeCounts, quiet2, fitScratch),
                 "quiet2 fits burst40 sorted envelope") ||
        !Require(qray::rhi::DynamicShapeSortedFitsCached(envelopeCounts, burst40, fitScratch),
                 "second burst40 fits burst40 sorted envelope without recreation"))
    {
        return false;
    }

    const std::vector<uint32_t> tallOne = makeShape({ { 100u, 120u } });
    qray::rhi::MergeMonotonicPeakCounts(tallOne, peakPrims, peakVerts, scratchPrims, scratchVerts);
    if (!Require(peakPrims.size() == 40u && peakPrims[0] == 100u && peakPrims[1] == 58u,
                 "asymmetric rank merge keeps max at rank 0 and older tail"))
    {
        return false;
    }

    std::printf("CPU MergeMonotonicPeakCounts test PASSED\n");
    return true;
}

class AccelStructGpuHarness
{
public:
    explicit AccelStructGpuHarness(std::string shaderDir) : m_shaderDir(std::move(shaderDir))
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~AccelStructGpuHarness()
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
        info.pAppName = "QuakeRay AccelStruct Spike Tests";
        info.pAppGUID = "9d414a22-6e0a-4a51-bf53-982fa31b90a1";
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
        if (!CheckQr(qrCreateMaterial(m_instance, &matInfo, &m_whiteMat), "qrCreateMaterial"))
        {
            return false;
        }

        return true;
    }

    bool UploadQuad(uint64_t uniqueID, QrGeometryType geomType, uint64_t instancedMeshKey,
                    float tx, float ty, float tz)
    {
        const QrVertex verts[4] = {
            { { 0.0f, 0.0f, 0.0f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 1.0f, 0.0f, 0.0f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 1.0f, 1.0f, 0.0f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 1.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 0.0f, 1.0f, 0.0f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 1.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
        };
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uniqueID;
        geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        geom.geomType = geomType;
        geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = 4u;
        geom.pVertices = verts;
        geom.indexCount = 6u;
        geom.pIndices = indices;
        geom.layerColors[0] = { 0.8f, 0.8f, 0.8f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = m_whiteMat;
        geom.defaultRoughness = 0.7f;
        geom.defaultMetallicity = 0.0f;
        geom.transform = MakeTranslationTransform(tx, ty, tz);
        geom.instancedMeshKey = instancedMeshKey;
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry");
    }

    template <typename UploadFn>
    bool StepFrame(uint32_t frameNum, UploadFn &&uploadFn, QrFrameStats &outStats)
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
        sky.skyColorDefault = { 0.2f, 0.2f, 0.2f };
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

        const float eye[3] = { -4.0f, -4.0f, 3.0f };
        const float target[3] = { 2.0f, 2.0f, 0.0f };
        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = double(frameNum) / 60.0;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = &illum;
        draw.enableCpuProfiling = 1;

        if (!CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame") ||
            !CheckQr(qrGetFrameStatsEx(m_instance, &outStats), "qrGetFrameStatsEx"))
        {
            return false;
        }
        return true;
    }

    bool RunAll()
    {
        if (!CheckQr(qrSetDynamicShapeRefit(m_instance, QR_FALSE), "qrSetDynamicShapeRefit") ||
            !CheckQr(qrSetMovableBlasRefit(m_instance, QR_TRUE), "qrSetMovableBlasRefit") ||
            !CheckQr(qrSetDynamicShapeSortedReuse(m_instance, QR_TRUE), "qrSetDynamicShapeSortedReuse") ||
            !CheckQr(qrSetDynamicShapeHeadroom(m_instance, 25u), "qrSetDynamicShapeHeadroom"))
        {
            return false;
        }

        // Step 2: Upload static world quad (id 1) + static movable quad (id 2), 4 warm-up frames.
        if (!CheckQr(qrBeginStaticGeometries(m_instance), "begin static") ||
            !UploadQuad(1ull, QR_GEOMETRY_TYPE_STATIC, 0ull, 0.0f, 0.0f, 0.0f) ||
            !UploadQuad(2ull, QR_GEOMETRY_TYPE_STATIC_MOVABLE, 0ull, 2.0f, 0.0f, 0.0f) ||
            !CheckQr(qrSubmitStaticGeometries(m_instance), "submit static"))
        {
            return false;
        }

        uint32_t frameNum = 0;
        for (uint32_t i = 0; i < 4; i++)
        {
            QrFrameStats stats = {};
            if (!StepFrame(frameNum++, []() { return true; }, stats))
            {
                return false;
            }
            if (i >= 1u && !Require(stats.staticWorldRebuilds == 0u, "steady warmup staticWorldRebuilds == 0"))
            {
                return false;
            }
        }

        // Step 3: Move id 2 across 6 frames -> movable refit without static/movable rebuilds.
        uint32_t totalMovableRefits = 0u;
        for (uint32_t i = 0; i < 6; i++)
        {
            QrUpdateTransformInfo upd = {};
            upd.movableStaticUniqueID = 2ull;
            upd.transform = MakeTranslationTransform(2.0f + 0.1f * float(i + 1u), 0.0f, 0.0f);
            if (!CheckQr(qrUpdateGeometryTransform(m_instance, &upd), "qrUpdateGeometryTransform"))
            {
                return false;
            }
            QrFrameStats stats = {};
            if (!StepFrame(frameNum++, []() { return true; }, stats) ||
                !Require(stats.staticWorldRebuilds == 0u, "movable move staticWorldRebuilds == 0") ||
                !Require(stats.staticMovableRebuilds == 0u, "movable move staticMovableRebuilds == 0"))
            {
                return false;
            }
            totalMovableRefits += stats.staticMovableRefits;
        }
        if (!Require(totalMovableRefits >= 6u, "movable refits >= 6"))
        {
            return false;
        }

        // Step 4: Upload 40 (5 frames) then 60 (5 frames) instanced quads sharing 3 keys.
        const uint64_t keys3[3] = { 0x101ull, 0x102ull, 0x103ull };
        for (uint32_t phase = 0; phase < 2; phase++)
        {
            const uint32_t instanceCount = (phase == 0u) ? 40u : 60u;
            for (uint32_t f = 0; f < 5; f++)
            {
                QrFrameStats stats = {};
                if (!StepFrame(
                        frameNum++,
                        [&]() {
                            for (uint32_t k = 0; k < instanceCount; k++)
                            {
                                if (!UploadQuad(10000ull + k, QR_GEOMETRY_TYPE_DYNAMIC, keys3[k % 3u],
                                                float(k % 10u), float(k / 10u), 1.0f))
                                {
                                    return false;
                                }
                            }
                            return true;
                        },
                        stats))
                {
                    return false;
                }
                if (!Require(stats.staticWorldRebuilds == 0u, "instanced staticWorldRebuilds == 0") ||
                    !Require(stats.tlasRecreations == 0u, "instanced tlasRecreations == 0") ||
                    !Require(stats.dynamicBlasRecreations == 0u, "instanced dynamicBlasRecreations == 0"))
                {
                    return false;
                }
                if (phase == 1u &&
                    (!Require(stats.instancedMeshCount == 3u, "instancedMeshCount == 3") ||
                     !Require(stats.instancedInstanceCount == 60u, "instancedInstanceCount == 60")))
                {
                    return false;
                }
            }
        }

        // Step 5: Burst 40 non-instanced -> drop to 4 -> burst 40 again (0 recreations on burst 2).
        const uint32_t burstCounts[3] = { 40u, 4u, 40u };
        for (uint32_t stage = 0; stage < 3; stage++)
        {
            const uint32_t count = burstCounts[stage];
            for (uint32_t f = 0; f < 4; f++)
            {
                QrFrameStats stats = {};
                if (!StepFrame(
                        frameNum++,
                        [&]() {
                            for (uint32_t k = 0; k < count; k++)
                            {
                                if (!UploadQuad(20000ull + k, QR_GEOMETRY_TYPE_DYNAMIC, 0ull,
                                                float(k % 10u), float(k / 10u), 2.0f))
                                {
                                    return false;
                                }
                            }
                            return true;
                        },
                        stats))
                {
                    return false;
                }
                if (!Require(stats.staticWorldRebuilds == 0u, "non-instanced burst staticWorldRebuilds == 0") ||
                    !Require(stats.tlasRecreations == 0u, "non-instanced burst tlasRecreations == 0"))
                {
                    return false;
                }
                if (stage == 2u &&
                    !Require(stats.dynamicBlasRecreations == 0u, "second burst dynamicBlasRecreations == 0"))
                {
                    return false;
                }
            }
        }

        // Step 6: Reset instanced cache + static rebuild, then 3 frames of 10 instances sharing 2 keys.
        if (!CheckQr(qrResetInstancedMeshes(m_instance), "qrResetInstancedMeshes") ||
            !CheckQr(qrBeginStaticGeometries(m_instance), "reset begin static") ||
            !UploadQuad(1ull, QR_GEOMETRY_TYPE_STATIC, 0ull, 0.0f, 0.0f, 0.0f) ||
            !CheckQr(qrSubmitStaticGeometries(m_instance), "reset submit static"))
        {
            return false;
        }

        const uint64_t keys2[2] = { 0x201ull, 0x202ull };
        for (uint32_t f = 0; f < 3; f++)
        {
            QrFrameStats stats = {};
            if (!StepFrame(
                    frameNum++,
                    [&]() {
                        for (uint32_t k = 0; k < 10u; k++)
                        {
                            if (!UploadQuad(30000ull + k, QR_GEOMETRY_TYPE_DYNAMIC, keys2[k % 2u],
                                            float(k % 5u), float(k / 5u), 3.0f))
                            {
                                return false;
                            }
                        }
                        return true;
                    },
                    stats) ||
                !Require(stats.instancedMeshCount == 2u, "post-reset instancedMeshCount == 2") ||
                !Require(stats.instancedInstanceCount == 10u, "post-reset instancedInstanceCount == 10"))
            {
                return false;
            }
        }

        std::printf("GPU AccelStructSpikeTests PASSED (movableRefits=%u)\n", totalMovableRefits);
        return true;
    }

private:
    std::string m_shaderDir;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_whiteMat = QR_NO_MATERIAL;
};

} // namespace

int main(int argc, char **argv)
{
    if (!TestMonotonicPeakEnvelopeCpu())
    {
        return 1;
    }

    const std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? std::string(argv[1]) : std::string("Build");
    AccelStructGpuHarness harness(shaderDir);
    if (!harness.Init() || !harness.RunAll())
    {
        return 1;
    }
    return 0;
}
