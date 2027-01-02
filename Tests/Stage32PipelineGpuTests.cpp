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

constexpr uint32_t kBenchWidth = 1920u;
constexpr uint32_t kBenchHeight = 1080u;
constexpr uint32_t kAltWidth = 1280u;
constexpr uint32_t kAltHeight = 720u;
constexpr uint32_t kBlueNoiseSize = 128u;
constexpr uint32_t kBlueNoiseLayers = 128u;
constexpr uint64_t kDryMaxVramBytes = 640ull * 1024ull * 1024ull;
constexpr uint32_t kPassPrimary = 3u;
constexpr uint32_t kPassDirect = 9u;
constexpr uint32_t kPassIndirect = 10u;
constexpr uint32_t kPassCompose = 11u;

std::atomic<uint32_t> g_validationErrors{ 0u };

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

struct FrameMetrics
{
    double meanLuma = 0.0;
    double centerLuma = 0.0;
    double meanR = 0.0;
    double meanG = 0.0;
    double meanB = 0.0;
    uint32_t nonFiniteCount = 0u;
    uint32_t validPixels = 0u;
};

struct RegionRgb
{
    double r = 0.0;
    double g = 0.0;
    double b = 0.0;
};

struct PassTimingsAvg
{
    double primaryMs = 0.0;
    double directMs = 0.0;
    double indirectMs = 0.0;
    double composeMs = 0.0;
    double totalMs = 0.0;
    uint32_t samples = 0u;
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
    for (size_t i = 0; i < size; ++i)
    {
        state ^= data[i];
        for (int b = 0; b < 8; ++b)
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
    for (size_t i = 0; i < size; ++i)
    {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16u) | a;
}

void AppendPngChunk(std::vector<uint8_t> &out, const char type[4], const std::vector<uint8_t> &payload)
{
    AppendBe32(out, uint32_t(payload.size()));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), payload.begin(), payload.end());
    AppendBe32(out, UpdateCrc32(out.data() + start, out.size() - start));
}

std::vector<uint8_t> SynthesizeBlueNoisePng()
{
    const uint32_t width = kBlueNoiseSize;
    const uint32_t height = kBlueNoiseSize * kBlueNoiseLayers;
    const uint32_t rowBytes = 1u + width * 4u;
    std::vector<uint8_t> raw(size_t(rowBytes) * height, 128u);
    for (uint32_t y = 0; y < height; ++y)
    {
        uint8_t *row = raw.data() + size_t(y) * rowBytes;
        row[0] = 0u;
        for (uint32_t x = 0; x < width; ++x)
        {
            const uint32_t h = (x * 1973u + y * 9277u + 26699u) & 255u;
            row[1u + x * 4u + 0u] = uint8_t(h);
            row[1u + x * 4u + 1u] = uint8_t((h * 5u + 73u) & 255u);
            row[1u + x * 4u + 2u] = uint8_t((h * 9u + 151u) & 255u);
            row[1u + x * 4u + 3u] = 255u;
        }
    }

    std::vector<uint8_t> zstream = { 0x78u, 0x01u };
    size_t offset = 0;
    while (offset < raw.size())
    {
        const uint16_t chunk = uint16_t(std::min<size_t>(65535u, raw.size() - offset));
        const bool isLast = (offset + chunk == raw.size());
        zstream.push_back(isLast ? 0x01u : 0x00u);
        zstream.push_back(uint8_t(chunk & 0xFFu));
        zstream.push_back(uint8_t((chunk >> 8u) & 0xFFu));
        const uint16_t nlen = uint16_t(~chunk);
        zstream.push_back(uint8_t(nlen & 0xFFu));
        zstream.push_back(uint8_t((nlen >> 8u) & 0xFFu));
        zstream.insert(zstream.end(), raw.begin() + ptrdiff_t(offset), raw.begin() + ptrdiff_t(offset + chunk));
        offset += chunk;
    }
    AppendBe32(zstream, ComputeAdler32(raw.data(), raw.size()));

    std::vector<uint8_t> png = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> ihdr;
    AppendBe32(ihdr, width);
    AppendBe32(ihdr, height);
    ihdr.insert(ihdr.end(), { 8u, 6u, 0u, 0u, 0u });
    AppendPngChunk(png, "IHDR", ihdr);
    AppendPngChunk(png, "IDAT", zstream);
    AppendPngChunk(png, "IEND", {});
    return png;
}

void OpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *fileHandle = nullptr;
    *data = nullptr;
    *size = 0;
    if (path == nullptr)
    {
        return;
    }
    const std::filesystem::path filePath(path);
    if (std::filesystem::is_regular_file(filePath))
    {
        std::ifstream f(filePath, std::ios::binary | std::ios::ate);
        if (f)
        {
            const std::streamoff len = f.tellg();
            if (len > 0)
            {
                auto *blob = new FileBlob();
                blob->bytes.resize(size_t(len));
                f.seekg(0, std::ios::beg);
                if (f.read(reinterpret_cast<char *>(blob->bytes.data()), len))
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

    bool Create(uint32_t width, uint32_t height)
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayStage32PipelineGpu";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Stage 3.2 GPU Tests",
                                 WS_OVERLAPPEDWINDOW, 0, 0, int(width), int(height),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        if (handle == nullptr)
        {
            return false;
        }
        ShowWindow(handle, SW_SHOWNOACTIVATE);
        SetWindowPos(handle, nullptr, -32000, -32000, int(width), int(height),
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
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, width, height,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                               &attributes);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay Stage 3.2 GPU Tests");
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

QrTransform MakeIdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

QrTransform MakeTranslationTransform(float x, float y, float z)
{
    QrTransform t = MakeIdentityTransform();
    t.matrix[0][3] = x;
    t.matrix[1][3] = y;
    t.matrix[2][3] = z;
    return t;
}

struct MeshBuilder
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;

    void AppendQuad(const std::array<float, 3> p0,
                    const std::array<float, 3> p1,
                    const std::array<float, 3> p2,
                    const std::array<float, 3> p3,
                    const std::array<float, 3> n,
                    uint32_t cluster = 0u)
    {
        const uint32_t base = static_cast<uint32_t>(verts.size());
        const auto makeVert = [&](const std::array<float, 3> &p, float u, float v) {
            QrVertex qv = {};
            qv.position[0] = p[0];
            qv.position[1] = p[1];
            qv.position[2] = p[2];
            qv.normal[0] = n[0];
            qv.normal[1] = n[1];
            qv.normal[2] = n[2];
            qv.texCoord[0] = u;
            qv.texCoord[1] = v;
            qv.packedColor = 0xFFFFFFFFu;
            qv.cluster = cluster;
            return qv;
        };
        verts.push_back(makeVert(p0, 0.0f, 0.0f));
        verts.push_back(makeVert(p1, 1.0f, 0.0f));
        verts.push_back(makeVert(p2, 1.0f, 1.0f));
        verts.push_back(makeVert(p3, 0.0f, 1.0f));
        indices.insert(indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });

        const uint32_t back = static_cast<uint32_t>(verts.size());
        verts.push_back(makeVert(p0, 0.0f, 0.0f));
        verts.push_back(makeVert(p3, 0.0f, 1.0f));
        verts.push_back(makeVert(p2, 1.0f, 1.0f));
        verts.push_back(makeVert(p1, 1.0f, 0.0f));
        for (uint32_t k = 0; k < 4u; ++k)
        {
            verts[back + k].normal[0] = -n[0];
            verts[back + k].normal[1] = -n[1];
            verts[back + k].normal[2] = -n[2];
        }
        indices.insert(indices.end(), { back + 0u, back + 1u, back + 2u, back + 0u, back + 2u, back + 3u });
    }

    void AppendWallX(float x, float y0, float y1, float z0, float z1, float nx)
    {
        AppendQuad({ x, y0, z0 }, { x, y1, z0 }, { x, y1, z1 }, { x, y0, z1 }, { nx, 0.0f, 0.0f });
    }

    void AppendWallY(float y, float x0, float x1, float z0, float z1, float ny)
    {
        AppendQuad({ x0, y, z0 }, { x1, y, z0 }, { x1, y, z1 }, { x0, y, z1 }, { 0.0f, ny, 0.0f });
    }

    void AppendFloorZ(float z, float x0, float x1, float y0, float y1, float nz)
    {
        AppendQuad({ x0, y0, z }, { x1, y0, z }, { x1, y1, z }, { x0, y1, z }, { 0.0f, 0.0f, nz });
    }
};

FrameMetrics AnalyzeRgba8(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t rowPitch)
{
    FrameMetrics m;
    double lumaSum = 0.0;
    double centerSum = 0.0;
    uint32_t centerCount = 0u;
    const uint32_t cx0 = width * 2u / 5u;
    const uint32_t cx1 = width * 3u / 5u;
    const uint32_t cy0 = height * 2u / 5u;
    const uint32_t cy1 = height * 3u / 5u;

    for (uint32_t y = 0; y < height; ++y)
    {
        const uint8_t *row = rgba + size_t(y) * rowPitch;
        for (uint32_t x = 0; x < width; ++x)
        {
            const float r = float(row[x * 4u + 0u]) / 255.0f;
            const float g = float(row[x * 4u + 1u]) / 255.0f;
            const float b = float(row[x * 4u + 2u]) / 255.0f;
            if (!std::isfinite(r) || !std::isfinite(g) || !std::isfinite(b))
            {
                m.nonFiniteCount++;
            }
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            lumaSum += luma;
            m.meanR += r;
            m.meanG += g;
            m.meanB += b;
            if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1)
            {
                centerSum += luma;
                centerCount++;
            }
            m.validPixels++;
        }
    }
    if (m.validPixels > 0u)
    {
        const double inv = 1.0 / double(m.validPixels);
        m.meanLuma = lumaSum * inv;
        m.meanR *= inv;
        m.meanG *= inv;
        m.meanB *= inv;
    }
    if (centerCount > 0u)
    {
        m.centerLuma = centerSum / double(centerCount);
    }
    return m;
}

RegionRgb SampleRegionRgb(const uint8_t *rgba, uint32_t rowPitch,
                          uint32_t x0, uint32_t y0, uint32_t x1, uint32_t y1)
{
    RegionRgb out;
    uint32_t count = 0u;
    for (uint32_t y = y0; y < y1; ++y)
    {
        const uint8_t *row = rgba + size_t(y) * rowPitch;
        for (uint32_t x = x0; x < x1; ++x)
        {
            out.r += double(row[x * 4u + 0u]) / 255.0;
            out.g += double(row[x * 4u + 1u]) / 255.0;
            out.b += double(row[x * 4u + 2u]) / 255.0;
            count++;
        }
    }
    if (count > 0u)
    {
        const double inv = 1.0 / double(count);
        out.r *= inv;
        out.g *= inv;
        out.b *= inv;
    }
    return out;
}

struct FrameConfig
{
    uint32_t renderW = kBenchWidth;
    uint32_t renderH = kBenchHeight;
    QrRenderUpscaleTechnique upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
    QrRenderResolutionMode resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
    bool restirEnabled = true;
    bool textured = true;
    uint32_t tonemapType = QR_TONEMAP_MODE_SDR;
    bool enableGlassFeatures = false;
    bool enableFog = false;
    float dynamicX = 0.0f;
    float eye[3] = { -4.5f, 0.0f, 1.8f };
    float look[3] = { 4.0f, 0.0f, 1.8f };
};

class Stage32GpuHarness
{
public:
    explicit Stage32GpuHarness(std::string shaderDir) : m_shaderDir(std::move(shaderDir))
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~Stage32GpuHarness()
    {
        if (m_instance != nullptr)
        {
            for (QrMaterial mat : { m_wallMat, m_pomMat, m_cutoutMat, m_glassMat })
            {
                if (mat != QR_NO_MATERIAL)
                {
                    qrDestroyMaterial(m_instance, mat);
                }
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
    }

    bool Init()
    {
        if (!m_window.Create(kBenchWidth, kBenchHeight))
        {
            return false;
        }
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Stage 3.2 GPU Tests";
        info.pAppGUID = "e5b3f821-1904-4d98-9d21-6c47e0d20a32";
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
        info.primaryRaysMaxAlbedoLayers = 2;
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

        m_readbackRowPitch = kBenchWidth * 4u;
        m_readbackBuffer.resize(size_t(m_readbackRowPitch) * kBenchHeight, 0u);
        return CreateMaterials();
    }

    bool RunAll()
    {
        uint64_t dryVram = 0u;
        uint64_t complexVram = 0u;
        if (!RunDryOpaqueSuite(dryVram) ||
            !RunMixedComplexSuite(dryVram, complexVram) ||
            !RunResizeRoundTrip())
        {
            return false;
        }
        return CheckCond(g_validationErrors.load(std::memory_order_relaxed) == 0u,
                         "Expected 0 Vulkan/NVRHI validation errors");
    }

private:
    bool CreateMaterials()
    {
        const uint8_t wallPx[16] = {
            210, 198, 185, 255, 190, 180, 170, 255,
            190, 180, 170, 255, 210, 198, 185, 255,
        };
        const uint8_t rmePx[16] = {
            160, 0, 0, 255, 160, 0, 0, 255,
            160, 0, 0, 255, 160, 0, 0, 255,
        };
        const uint8_t nrmPomPx[64] = {
            128, 128, 255, 255, 160, 128, 240, 180, 128, 160, 240, 120, 96, 128, 240, 60,
            128, 128, 255, 220, 160, 128, 240, 150, 128, 160, 240, 90,  96, 128, 240, 40,
            128, 128, 255, 180, 160, 128, 240, 110, 128, 160, 240, 70,  96, 128, 240, 30,
            128, 128, 255, 140, 160, 128, 240, 80,  128, 160, 240, 50,  96, 128, 240, 20,
        };
        const uint8_t cutoutPx[16] = {
            255, 255, 255, 255, 0,   0,   0,   0,
            0,   0,   0,   0,   255, 255, 255, 255,
        };
        const uint8_t glassPx[16] = {
            235, 245, 255, 255, 235, 245, 255, 255,
            235, 245, 255, 255, 235, 245, 255, 255,
        };
        const uint8_t glassNrmPx[16] = {
            128, 128, 255, 210, 128, 128, 255, 210,
            128, 128, 255, 210, 128, 128, 255, 210,
        };

        auto makeMat = [&](uint32_t w, uint32_t h, const uint8_t *albedo,
                           const uint8_t *rme, const uint8_t *nrm, QrMaterial &out) {
            QrMaterialCreateInfo ci = {};
            ci.size = { w, h };
            ci.textures.pDataAlbedoAlpha = albedo;
            ci.textures.pDataRoughnessMetallicEmission = rme;
            ci.textures.pDataNormal = nrm;
            ci.filter = QR_SAMPLER_FILTER_LINEAR;
            ci.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            return CheckQr(qrCreateMaterial(m_instance, &ci, &out), "qrCreateMaterial");
        };
        return makeMat(2u, 2u, wallPx, rmePx, nullptr, m_wallMat) &&
               makeMat(4u, 4u, wallPx, rmePx, nrmPomPx, m_pomMat) &&
               makeMat(2u, 2u, cutoutPx, rmePx, nullptr, m_cutoutMat) &&
               makeMat(2u, 2u, glassPx, nullptr, glassNrmPx, m_glassMat);
    }

    bool UploadDryOpaqueScene()
    {
        MeshBuilder room;
        room.AppendFloorZ(0.0f, -6.0f, 6.0f, -5.0f, 5.0f, 1.0f);
        room.AppendFloorZ(4.0f, -6.0f, 6.0f, -5.0f, 5.0f, -1.0f);
        room.AppendWallX(-6.0f, -5.0f, 5.0f, 0.0f, 4.0f, 1.0f);
        room.AppendWallX(6.0f, -5.0f, 5.0f, 0.0f, 4.0f, -1.0f);
        room.AppendWallY(-5.0f, -6.0f, 6.0f, 0.0f, 4.0f, 1.0f);
        room.AppendWallY(5.0f, -6.0f, 6.0f, 0.0f, 4.0f, -1.0f);

        QrGeometryUploadInfo g = {};
        g.uniqueID = 1001ull;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_STATIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = static_cast<uint32_t>(room.verts.size());
        g.pVertices = room.verts.data();
        g.indexCount = static_cast<uint32_t>(room.indices.size());
        g.pIndices = room.indices.data();
        g.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_wallMat;
        g.defaultRoughness = 0.65f;
        g.transform = MakeIdentityTransform();

        return CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries dry") &&
               CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry dry") &&
               CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries dry");
    }

    struct StaticMeshSpec
    {
        uint64_t uid = 0u;
        const MeshBuilder *mesh = nullptr;
        QrMaterial mat = QR_NO_MATERIAL;
        QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        QrGeometryPrimaryVisibilityType vis = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        QrGeometryUploadFlags extraFlags = 0u;
        float color[4] = { 1.0f, 1.0f, 1.0f, 1.0f };
        float pomScale = 0.0f;
        const float *glassTint = nullptr;
        float glassIor = 0.0f;
        float glassThickness = 0.0f;
    };

    bool UploadStaticMesh(const StaticMeshSpec &spec)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = spec.uid;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT | spec.extraFlags;
        g.geomType = QR_GEOMETRY_TYPE_STATIC;
        g.passThroughType = spec.passThrough;
        g.visibilityType = spec.vis;
        g.vertexCount = static_cast<uint32_t>(spec.mesh->verts.size());
        g.pVertices = spec.mesh->verts.data();
        g.indexCount = static_cast<uint32_t>(spec.mesh->indices.size());
        g.pIndices = spec.mesh->indices.data();
        g.layerColors[0] = { spec.color[0], spec.color[1], spec.color[2], spec.color[3] };
        if (spec.glassTint != nullptr)
        {
            g.layerColors[1] = { spec.glassTint[0], spec.glassTint[1], spec.glassTint[2], 1.0f };
            g.layerColors[2] = { spec.glassIor, spec.glassThickness, 0.0f, 0.0f };
        }
        else if (spec.pomScale > 0.0f)
        {
            g.layerColors[2] = { 0.0f, 0.0f, spec.pomScale, 0.0f };
        }
        if ((spec.extraFlags & QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT) != 0u)
        {
            g.subsurfaceColor = { 0.9f, 0.4f, 0.25f };
            g.subsurfaceRadius = 0.35f;
            g.subsurfaceStrength = 0.8f;
        }
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = spec.mat;
        g.defaultRoughness = (spec.passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT) ? 0.05f : 0.6f;
        g.transform = MakeIdentityTransform();
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry complex mesh");
    }

    bool UploadMixedComplexScene()
    {
        MeshBuilder room, pomWall, texCutout, untexClear, untexSolid, glassPane, sssPanel, skyCap;
        room.AppendFloorZ(0.0f, -6.0f, 6.0f, -5.0f, 5.0f, 1.0f);
        room.AppendWallX(-6.0f, -5.0f, 5.0f, 0.0f, 4.0f, 1.0f);
        room.AppendWallX(6.0f, -5.0f, 5.0f, 0.0f, 4.0f, -1.0f);
        room.AppendWallY(-5.0f, -6.0f, 6.0f, 0.0f, 4.0f, 1.0f);
        room.AppendWallY(5.0f, -6.0f, 6.0f, 0.0f, 4.0f, -1.0f);
        skyCap.AppendFloorZ(4.0f, -6.0f, 6.0f, -5.0f, 5.0f, -1.0f);

        pomWall.AppendWallX(5.9f, -4.5f, -1.2f, 0.2f, 3.5f, -1.0f);
        texCutout.AppendWallX(0.5f, -4.2f, -2.0f, 0.2f, 3.0f, -1.0f);
        untexClear.AppendWallX(1.2f, -1.0f, 0.8f, 0.2f, 2.8f, -1.0f);
        untexSolid.AppendWallX(1.2f, 1.2f, 2.6f, 0.2f, 2.8f, -1.0f);
        glassPane.AppendWallX(0.2f, 2.8f, 4.6f, 0.2f, 3.0f, -1.0f);
        sssPanel.AppendWallX(4.8f, 0.2f, 2.2f, 0.2f, 2.8f, -1.0f);

        const float redTint[3] = { 0.95f, 0.12f, 0.12f };
        const StaticMeshSpec specs[] = {
            { 2001ull, &room,       m_wallMat,      QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,                QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 0.85f, 0.85f, 0.85f, 1.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
            { 2002ull, &pomWall,    m_pomMat,       QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,                QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 0.85f, 0.85f, 0.85f, 1.0f }, 0.08f, nullptr, 0.0f, 0.0f },
            { 2003ull, &texCutout,  m_cutoutMat,    QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,          QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 0.85f, 0.85f, 0.85f, 1.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
            { 2004ull, &untexClear, QR_NO_MATERIAL, QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,          QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 1.0f,  1.0f,  1.0f,  0.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
            { 2005ull, &untexSolid, QR_NO_MATERIAL, QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,          QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 0.4f,  0.4f,  0.4f,  1.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
            { 2006ull, &glassPane,  m_glassMat,     QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, 0u,                                { 0.9f,  0.9f,  0.9f,  1.0f }, 0.0f,  redTint, 1.5f, 0.08f },
            { 2007ull, &sssPanel,   m_wallMat,      QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,                QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0, QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT, { 0.85f, 0.65f, 0.55f, 1.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
            { 2008ull, &skyCap,     QR_NO_MATERIAL, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,                QR_GEOMETRY_VISIBILITY_TYPE_SKY,     0u,                                { 0.85f, 0.85f, 0.85f, 1.0f }, 0.0f,  nullptr, 0.0f, 0.0f },
        };

        if (!CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries complex"))
        {
            return false;
        }
        for (const StaticMeshSpec &spec : specs)
        {
            if (!UploadStaticMesh(spec))
            {
                return false;
            }
        }
        return CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries complex");
    }

    bool UploadDynamicMover(float xOffset)
    {
        MeshBuilder box;
        box.AppendWallX(-0.3f, -0.3f, 0.3f, 0.0f, 0.6f, -1.0f);
        box.AppendWallX(0.3f, -0.3f, 0.3f, 0.0f, 0.6f, 1.0f);
        box.AppendWallY(-0.3f, -0.3f, 0.3f, 0.0f, 0.6f, -1.0f);
        box.AppendWallY(0.3f, -0.3f, 0.3f, 0.0f, 0.6f, 1.0f);
        box.AppendFloorZ(0.6f, -0.3f, 0.3f, -0.3f, 0.3f, 1.0f);

        QrGeometryUploadInfo g = {};
        g.uniqueID = 0x4000000000000010ull;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = static_cast<uint32_t>(box.verts.size());
        g.pVertices = box.verts.data();
        g.indexCount = static_cast<uint32_t>(box.indices.size());
        g.pIndices = box.indices.data();
        g.layerColors[0] = { 0.8f, 0.75f, 0.65f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_wallMat;
        g.defaultRoughness = 0.5f;
        g.transform = MakeTranslationTransform(2.8f + xOffset, -0.2f, 0.0f);
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry mover");
    }

    bool UploadFrameLightsAndFog(bool enableFog)
    {
        QrSphericalLightUploadInfo l0 = {};
        l0.uniqueID = 5001ull;
        l0.position = { { 0.0f, 0.0f, 3.0f } };
        l0.color = { { 28.0f, 25.0f, 22.0f } };
        l0.radius = 0.25f;
        QrSphericalLightUploadInfo l1 = {};
        l1.uniqueID = 5002ull;
        l1.position = { { 3.5f, 3.6f, 1.6f } };
        l1.color = { { 35.0f, 35.0f, 35.0f } };
        l1.radius = 0.20f;
        if (!CheckQr(qrUploadSphericalLight(m_instance, &l0), "light 5001") ||
            !CheckQr(qrUploadSphericalLight(m_instance, &l1), "light 5002"))
        {
            return false;
        }
        if (enableFog)
        {
            QrFogVolume fog = {};
            fog.pointA = { -2.0f, -2.0f, 0.5f };
            fog.pointB = { 3.0f, 2.0f, 2.5f };
            fog.color = { 0.6f, 0.7f, 0.9f };
            fog.halfExtinctionDistance = 6.0f;
            return CheckQr(qrSetFogVolumes(m_instance, 1u, &fog), "qrSetFogVolumes");
        }
        return CheckQr(qrSetFogVolumes(m_instance, 0u, nullptr), "clear fog");
    }

    bool MaybeRequestFrameReadback(bool requestReadback, uint64_t *outReqId)
    {
        if (!requestReadback || outReqId == nullptr)
        {
            return true;
        }
        QrFrameReadbackInfo rb = {};
        rb.width = kBenchWidth;
        rb.height = kBenchHeight;
        rb.rowPitch = m_readbackRowPitch;
        rb.bufferSize = m_readbackBuffer.size();
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackBuffer.data();
        rb.frameId = QR_FRAME_ID_LATEST;
        const QrResult rbr = qrRequestFrameReadback(m_instance, &rb, outReqId);
        if (rbr != QR_SUCCESS && rbr != QR_READBACK_BUSY)
        {
            return CheckQr(rbr, "qrRequestFrameReadback");
        }
        return true;
    }

    bool SubmitDrawFrame(const FrameConfig &cfg, double simTime)
    {
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = cfg.upscaleTechnique;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = cfg.resolutionMode;
        res.customRenderSize = { cfg.renderW, cfg.renderH };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.12f, 0.16f, 0.24f };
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
        tm.luminanceWhitePoint = (cfg.tonemapType == QR_TONEMAP_MODE_AGX) ? 20.0f : 6.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 0.8f;
        tm.minAdaptedLuminance = 0.25f;
        tm.maxAdaptedLuminance = 0.25f;
        tm.tonemapType = cfg.tonemapType;

        QrDrawFrameBloomParams bloom = {};
        bloom.bloomIntensity = 0.0f;

        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.lightGridEnabled = QR_TRUE;
        illum.finalGatherEnabled = QR_TRUE;
        illum.restirEnabled = cfg.restirEnabled ? QR_TRUE : QR_FALSE;
        illum.restirCandidates = 8u;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_FALSE;
        illum.ssdoEnabled = QR_TRUE;
        illum.ssdoStrength = 1.0f;
        illum.lightVolumeEnabled = QR_TRUE;
        illum.radianceCacheEnabled = QR_TRUE;
        illum.transparencyFroxelEnabled = QR_TRUE;

        QrDrawFrameReflectRefractParams rr = {};
        rr.maxReflectRefractDepth = cfg.enableGlassFeatures ? 2u : 0u;
        rr.indexOfRefractionGlass = 1.5f;
        rr.indexOfRefractionWater = 1.33f;
        rr.glassShadows = cfg.enableGlassFeatures ? QR_TRUE : QR_FALSE;
        rr.glassDenoise = cfg.enableGlassFeatures ? QR_TRUE : QR_FALSE;

        QrDrawFrameDebugParams dbg = {};
        dbg.drawFlags = cfg.textured ? 0u : QR_DEBUG_DRAW_ALBEDO_WHITE_BIT;

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(cfg.eye, cfg.look, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 120.0f;
        draw.rayLength = 120.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = simTime;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pIlluminationParams = &illum;
        draw.pReflectRefractParams = &rr;
        draw.pDebugParams = &dbg;
        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    bool StepFrame(const FrameConfig &cfg, double simTime, bool includeMover,
                   bool requestReadback = false, uint64_t *outReqId = nullptr)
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
        if (includeMover && !UploadDynamicMover(cfg.dynamicX))
        {
            return false;
        }
        if (!UploadFrameLightsAndFog(cfg.enableFog) ||
            !MaybeRequestFrameReadback(requestReadback, outReqId))
        {
            return false;
        }
        return SubmitDrawFrame(cfg, simTime);
    }

    bool CaptureFrame(const FrameConfig &cfg, double &simTime, bool includeMover,
                      FrameMetrics &outMetrics, PassTimingsAvg *outTimings = nullptr)
    {
        uint64_t reqId = 0u;
        simTime += 1.0 / 60.0;
        if (!StepFrame(cfg, simTime, includeMover, true, &reqId))
        {
            return false;
        }
        for (int attempt = 0; attempt < 32; ++attempt)
        {
            QrFrameStats fs = {};
            if (outTimings != nullptr && qrGetFrameStatsEx(m_instance, &fs) == QR_SUCCESS &&
                fs.gpuTimingValid != QR_FALSE && fs.gpuFrameMs > 0.0f)
            {
                outTimings->primaryMs += fs.gpuPassMs[kPassPrimary];
                outTimings->directMs += fs.gpuPassMs[kPassDirect];
                outTimings->indirectMs += fs.gpuPassMs[kPassIndirect];
                outTimings->composeMs += fs.gpuPassMs[kPassCompose];
                outTimings->totalMs += fs.gpuFrameMs;
                outTimings->samples++;
            }
            if (reqId != 0u)
            {
                QrBool32 done = QR_FALSE;
                const QrResult st = qrGetFrameReadbackStatus(m_instance, reqId, &done);
                if (st != QR_SUCCESS)
                {
                    return CheckQr(st, "qrGetFrameReadbackStatus");
                }
                if (done != QR_FALSE)
                {
                    outMetrics = AnalyzeRgba8(m_readbackBuffer.data(), kBenchWidth, kBenchHeight, m_readbackRowPitch);
                    return true;
                }
            }
            simTime += 1.0 / 60.0;
            if (!StepFrame(cfg, simTime, includeMover, reqId == 0u, &reqId))
            {
                return false;
            }
        }
        return CheckCond(false, "Timed out waiting for readback");
    }

    bool CheckVariant(const char *label, const FrameConfig &cfg, double &simTime,
                      bool includeMover, PassTimingsAvg *outTimings = nullptr)
    {
        FrameMetrics m;
        if (!CaptureFrame(cfg, simTime, includeMover, m, outTimings))
        {
            return false;
        }
        std::fprintf(stderr, "  [%s] mean=%.3f center=%.3f rgb=(%.3f,%.3f,%.3f)\n",
                     label, m.meanLuma, m.centerLuma, m.meanR, m.meanG, m.meanB);
        return CheckCond(m.nonFiniteCount == 0u, "non-finite pixel detected") &&
               CheckCond(m.meanLuma > 0.03 && m.centerLuma > 0.02, "variant output unexpectedly dark");
    }

    void RecordGpuPassTimings(PassTimingsAvg &avg)
    {
        QrFrameStats fs = {};
        if (qrGetFrameStatsEx(m_instance, &fs) == QR_SUCCESS &&
            fs.gpuTimingValid != QR_FALSE && fs.gpuFrameMs > 0.0f)
        {
            avg.primaryMs += fs.gpuPassMs[kPassPrimary];
            avg.directMs += fs.gpuPassMs[kPassDirect];
            avg.indirectMs += fs.gpuPassMs[kPassIndirect];
            avg.composeMs += fs.gpuPassMs[kPassCompose];
            avg.totalMs += fs.gpuFrameMs;
            avg.samples++;
        }
    }

    bool WarmupAndCheckDryVram(const FrameConfig &cfg, double &simTime, uint64_t &outDryVram)
    {
        PassTimingsAvg avg;
        for (int i = 0; i < 16; ++i)
        {
            simTime += 1.0 / 60.0;
            if (!StepFrame(cfg, simTime, false))
            {
                return false;
            }
            if (i >= 6)
            {
                RecordGpuPassTimings(avg);
            }
        }

        QrIdTech8GpuTimings t8 = {};
        if (!CheckQr(qrGetIdTech8GpuTimings(m_instance, &t8), "qrGetIdTech8GpuTimings dry"))
        {
            return false;
        }
        outDryVram = t8.framebufferAllocatedBytes;
        const double inv = avg.samples > 0u ? (1.0 / double(avg.samples)) : 0.0;
        std::fprintf(stderr,
                     "Stage32 Dry 1080p: FB_VRAM=%.2f MiB (limit 640.00) | samples=%u "
                     "primary=%.3f ms direct=%.3f ms indirect=%.3f ms compose=%.3f ms total=%.3f ms\n",
                     double(outDryVram) / (1024.0 * 1024.0), avg.samples,
                     avg.primaryMs * inv, avg.directMs * inv, avg.indirectMs * inv,
                     avg.composeMs * inv, avg.totalMs * inv);
        return CheckCond(outDryVram > 0u && outDryVram < kDryMaxVramBytes,
                         "dry 1080p framebufferAllocatedBytes exceeded 640 MiB");
    }

    bool CheckDryBalancedFsr3(const FrameConfig &baseCfg,
                              const FrameMetrics &dryBaseMetrics,
                              double &simTime)
    {
        FrameConfig balCfg = baseCfg;
        balCfg.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3;
        balCfg.resolutionMode = QR_RENDER_RESOLUTION_MODE_BALANCED;
        PassTimingsAvg balAvg;
        for (int i = 0; i < 16; ++i)
        {
            simTime += 1.0 / 60.0;
            if (!StepFrame(balCfg, simTime, false))
            {
                return false;
            }
            if (i >= 6)
            {
                RecordGpuPassTimings(balAvg);
            }
        }
        const double invBal = balAvg.samples > 0u ? (1.0 / double(balAvg.samples)) : 0.0;
        std::fprintf(stderr,
                     "Stage32 Dry 1080p Balanced: samples=%u primary=%.3f ms direct=%.3f ms "
                     "indirect=%.3f ms compose=%.3f ms total=%.3f ms\n",
                     balAvg.samples, balAvg.primaryMs * invBal, balAvg.directMs * invBal,
                     balAvg.indirectMs * invBal, balAvg.composeMs * invBal, balAvg.totalMs * invBal);
        FrameMetrics balMetrics;
        if (!CaptureFrame(balCfg, simTime, false, balMetrics))
        {
            return false;
        }
        const double relDiff =
            std::abs(balMetrics.meanLuma - dryBaseMetrics.meanLuma) / std::max(dryBaseMetrics.meanLuma, 1e-4);
        std::fprintf(stderr, "  [dry-balanced-fsr3-sdr] mean=%.3f center=%.3f relDiff=%.4f\n",
                     balMetrics.meanLuma, balMetrics.centerLuma, relDiff);
        return CheckCond(balMetrics.nonFiniteCount == 0u, "balanced non-finite pixel detected") &&
               CheckCond(balMetrics.meanLuma > 0.03 && relDiff < 0.10,
                         "balanced output unexpectedly dark or diverged from native");
    }

    bool RunDryOpaqueSuite(uint64_t &outDryVram)
    {
        if (!UploadDryOpaqueScene())
        {
            return false;
        }
        FrameConfig cfg;
        double simTime = 0.0;
        if (!WarmupAndCheckDryVram(cfg, simTime, outDryVram))
        {
            return false;
        }

        FrameMetrics dryBaseMetrics;
        if (!CaptureFrame(cfg, simTime, false, dryBaseMetrics)) { return false; }
        std::fprintf(stderr, "  [dry-restir-on-tex-sdr] mean=%.3f center=%.3f rgb=(%.3f,%.3f,%.3f)\n",
                     dryBaseMetrics.meanLuma, dryBaseMetrics.centerLuma,
                     dryBaseMetrics.meanR, dryBaseMetrics.meanG, dryBaseMetrics.meanB);
        if (!CheckCond(dryBaseMetrics.nonFiniteCount == 0u, "non-finite pixel detected") ||
            !CheckCond(dryBaseMetrics.meanLuma > 0.03 && dryBaseMetrics.centerLuma > 0.02,
                       "variant output unexpectedly dark"))
        {
            return false;
        }
        if (!CheckDryBalancedFsr3(cfg, dryBaseMetrics, simTime))
        {
            return false;
        }
        cfg.textured = false;
        if (!CheckVariant("dry-restir-on-grey-sdr", cfg, simTime, false)) { return false; }
        cfg.textured = true;
        cfg.restirEnabled = false;
        if (!CheckVariant("dry-restir-off-tex-sdr", cfg, simTime, false)) { return false; }
        cfg.restirEnabled = true;
        cfg.tonemapType = QR_TONEMAP_MODE_AGX;
        if (!CheckVariant("dry-restir-on-tex-agx", cfg, simTime, false)) { return false; }

        cfg.tonemapType = QR_TONEMAP_MODE_SDR;
        for (int step = 0; step < 6; ++step)
        {
            cfg.eye[0] = -4.5f + 0.35f * float(step);
            cfg.eye[1] = 0.25f * float(step - 2);
            simTime += 1.0 / 60.0;
            if (!StepFrame(cfg, simTime, false))
            {
                return false;
            }
        }
        return CheckVariant("dry-motion-sdr", cfg, simTime, false);
    }

    bool RunMixedComplexSuite(uint64_t dryVram, uint64_t &outComplexVram)
    {
        if (!UploadMixedComplexScene())
        {
            return false;
        }
        FrameConfig cfg;
        cfg.enableGlassFeatures = true;
        cfg.enableFog = false;
        double simTime = 1.0;
        for (int i = 0; i < 6; ++i)
        {
            cfg.dynamicX = 0.10f * std::sin(float(i) * 0.5f);
            simTime += 1.0 / 60.0;
            if (!StepFrame(cfg, simTime, true))
            {
                return false;
            }
        }
        if (!CheckVariant("complex-dry-glass-sss-no-fog", cfg, simTime, true))
        {
            return false;
        }

        cfg.enableFog = true;
        for (int i = 0; i < 12; ++i)
        {
            cfg.dynamicX = 0.15f * std::sin(float(i) * 0.5f);
            simTime += 1.0 / 60.0;
            if (!StepFrame(cfg, simTime, true))
            {
                return false;
            }
        }

        QrIdTech8GpuTimings t8 = {};
        if (!CheckQr(qrGetIdTech8GpuTimings(m_instance, &t8), "qrGetIdTech8GpuTimings complex"))
        {
            return false;
        }
        outComplexVram = t8.framebufferAllocatedBytes;
        std::fprintf(stderr, "Stage32 Complex 1080p: FB_VRAM=%.2f MiB (dry=%.2f MiB)\n",
                     double(outComplexVram) / (1024.0 * 1024.0),
                     double(dryVram) / (1024.0 * 1024.0));
        if (!CheckCond(outComplexVram > dryVram,
                       "lazy Framebuffers did not grow when glass/SSS/fog activated"))
        {
            return false;
        }

        FrameMetrics m;
        if (!CaptureFrame(cfg, simTime, true, m))
        {
            return false;
        }
        const RegionRgb glassRegion = SampleRegionRgb(m_readbackBuffer.data(), m_readbackRowPitch,
                                                      40u, 360u, 220u, 620u);
        std::fprintf(stderr, "  [complex-sdr] mean=%.3f center=%.3f glassWinRgb=(%.3f,%.3f,%.3f)\n",
                     m.meanLuma, m.centerLuma, glassRegion.r, glassRegion.g, glassRegion.b);
        return CheckCond(m.nonFiniteCount == 0u, "complex non-finite pixels") &&
               CheckCond(m.meanLuma > 0.03 && m.centerLuma > 0.02, "complex frame unexpectedly dark") &&
               CheckCond(glassRegion.r > glassRegion.b * 1.10, "thick red glass tint missing");
    }

    bool RunResizeRoundTrip()
    {
        FrameConfig cfg;
        cfg.enableGlassFeatures = true;
        cfg.enableFog = true;
        double simTime = 2.0;
        const std::pair<uint32_t, uint32_t> sizes[3] = {
            { kAltWidth, kAltHeight },
            { kBenchWidth, kBenchHeight },
            { kAltWidth, kAltHeight },
        };
        for (const auto &[w, h] : sizes)
        {
            cfg.renderW = w;
            cfg.renderH = h;
            for (int f = 0; f < 4; ++f)
            {
                simTime += 1.0 / 60.0;
                if (!StepFrame(cfg, simTime, true))
                {
                    return false;
                }
            }
        }
        FrameMetrics m;
        if (!CaptureFrame(cfg, simTime, true, m))
        {
            return false;
        }
        std::fprintf(stderr, "  [resize-roundtrip-720p] mean=%.3f center=%.3f\n", m.meanLuma, m.centerLuma);
        return CheckCond(m.nonFiniteCount == 0u && m.meanLuma > 0.03,
                         "resize round-trip produced dark or non-finite frame");
    }

    std::string m_shaderDir;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_wallMat = QR_NO_MATERIAL;
    QrMaterial m_pomMat = QR_NO_MATERIAL;
    QrMaterial m_cutoutMat = QR_NO_MATERIAL;
    QrMaterial m_glassMat = QR_NO_MATERIAL;
    uint32_t m_readbackRowPitch = 0u;
    std::vector<uint8_t> m_readbackBuffer;
};

} // namespace

int main(int argc, char **argv)
{
    std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "Build";
    Stage32GpuHarness harness(shaderDir);
    if (!harness.Init() || !harness.RunAll())
    {
        return 1;
    }
    std::fprintf(stderr, "Stage32PipelineGpuTests PASSED (0 validation errors)\n");
    return 0;
}
