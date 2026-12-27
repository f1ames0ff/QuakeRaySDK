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

#include "VisibilityChunkGraph.h"
#include "VulkanDevice.h"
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
constexpr uint32_t kClusterNone = ~0u;
constexpr uint64_t kDoorUniqueId = 0x4000000000000001ull;
constexpr uint64_t kHiddenDynUniqueId = 0x4000000000000002ull;
constexpr uint64_t kVisibleDynUniqueId = 0x4000000000000003ull;
constexpr uint64_t kRoomAStaticUniqueId = 101ull;

std::atomic<uint32_t> g_validationErrors{ 0u };

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

struct FrameMetrics
{
    double meanLuma = 0.0;
    double centerLuma = 0.0;
    double maxLuma = 0.0;
    double greenMean = 0.0;
    uint32_t blackPixels = 0u;
    uint32_t validPixels = 0u;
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
    for (uint32_t y = 0; y < height; y++)
    {
        uint8_t *row = raw.data() + size_t(y) * rowBytes;
        row[0] = 0u;
        for (uint32_t x = 0; x < width; x++)
        {
            const uint32_t h = (x * 1973u + y * 9277u + 26699u) & 255u;
            row[1u + x * 4u + 0u] = uint8_t(h);
            row[1u + x * 4u + 1u] = uint8_t((h * 5u + 73u) & 255u);
            row[1u + x * 4u + 2u] = uint8_t((h * 9u + 151u) & 255u);
            row[1u + x * 4u + 3u] = 255u;
        }
    }

    std::vector<uint8_t> zstream;
    zstream.push_back(0x78u);
    zstream.push_back(0x01u);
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

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayHybridCullingGpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Hybrid Culling GPU Smoke",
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
        XStoreName(display, handle, "QuakeRay hybrid culling gpu smoke");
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

QrTransform MakeBoxTransform(float cx, float cy, float cz, float sx, float sy, float sz)
{
    QrTransform t = {};
    t.matrix[0][0] = sx;
    t.matrix[1][1] = sy;
    t.matrix[2][2] = sz;
    t.matrix[0][3] = cx;
    t.matrix[1][3] = cy;
    t.matrix[2][3] = cz;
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
                    uint32_t cluster)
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

        // Duplicate reversed winding so interior/exterior rays both hit cleanly.
        const uint32_t back = static_cast<uint32_t>(verts.size());
        const std::array<float, 3> bn = { -n[0], -n[1], -n[2] };
        verts.push_back(makeVert(p0, 0.0f, 0.0f));
        verts.push_back(makeVert(p3, 0.0f, 1.0f));
        verts.push_back(makeVert(p2, 1.0f, 1.0f));
        verts.push_back(makeVert(p1, 1.0f, 0.0f));
        for (uint32_t k = 0; k < 4u; ++k)
        {
            verts[back + k].normal[0] = bn[0];
            verts[back + k].normal[1] = bn[1];
            verts[back + k].normal[2] = bn[2];
        }
        indices.insert(indices.end(), { back + 0u, back + 1u, back + 2u, back + 0u, back + 2u, back + 3u });
    }

    void AppendWallX(float x, float y0, float y1, float z0, float z1, float nx, uint32_t cluster)
    {
        AppendQuad({ x, y0, z0 }, { x, y1, z0 }, { x, y1, z1 }, { x, y0, z1 }, { nx, 0.0f, 0.0f }, cluster);
    }

    void AppendWallY(float y, float x0, float x1, float z0, float z1, float ny, uint32_t cluster)
    {
        AppendQuad({ x0, y, z0 }, { x1, y, z0 }, { x1, y, z1 }, { x0, y, z1 }, { 0.0f, ny, 0.0f }, cluster);
    }

    void AppendFloorZ(float z, float x0, float x1, float y0, float y1, float nz, uint32_t cluster)
    {
        AppendQuad({ x0, y0, z }, { x1, y0, z }, { x1, y1, z }, { x0, y1, z }, { 0.0f, 0.0f, nz }, cluster);
    }
};

FrameMetrics AnalyzeRgba8(const uint8_t *rgba, uint32_t width, uint32_t height, uint32_t rowPitch)
{
    FrameMetrics m;
    double lumaSum = 0.0;
    double centerSum = 0.0;
    uint32_t centerCount = 0u;
    double greenSum = 0.0;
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
            const double luma = 0.2126 * r + 0.7152 * g + 0.0722 * b;
            lumaSum += luma;
            greenSum += g;
            m.maxLuma = std::max(m.maxLuma, luma);
            if (luma <= 0.004)
            {
                m.blackPixels++;
            }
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
        m.meanLuma = lumaSum / double(m.validPixels);
        m.greenMean = greenSum / double(m.validPixels);
    }
    if (centerCount > 0u)
    {
        m.centerLuma = centerSum / double(centerCount);
    }
    return m;
}

class HybridCullingGpuHarness
{
public:
    explicit HybridCullingGpuHarness(std::string shaderDir) : m_shaderDir(std::move(shaderDir))
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~HybridCullingGpuHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_wallMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_wallMat);
            }
            if (m_decalMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_decalMat);
            }
            if (m_smokeMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_smokeMat);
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
        info.pAppName = "QuakeRay Hybrid Culling GPU Smoke";
        info.pAppGUID = "c9f15a2d-77e4-432b-810e-5f4c9a8b1234";
        info.pConfigPath = m_validationCfg.ConfigPath();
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

        m_readbackRowPitch = kWidth * 4u;
        m_readbackBuffer.resize(size_t(m_readbackRowPitch) * kHeight, 0u);
        return CreateMaterials();
    }

    bool RunAll()
    {
        if (!UploadFourRoomScene())
        {
            return false;
        }

        const float eyeA[3] = { -3.0f, 0.0f, 1.8f };
        const float lookDoor[3] = { 0.5f, 0.0f, 1.8f };
        double simTime = 0.0;
        qray::HybridCullingDiagnostics closedDiag = {};
        return RunClosedDoorPhase(eyeA, lookDoor, simTime, closedDiag) &&
               RunOpenDoorPhase(eyeA, lookDoor, simTime, closedDiag) &&
               RunTurnAndValidationPhase(eyeA, simTime);
    }

private:
    bool VerifyClosedDoorDiagnostics(const qray::HybridCullingDiagnostics &closedDiag) const
    {
        std::fprintf(stderr,
                     "HybridCulling closed: chunks=%u active=%u culled=%u mask0=0x%x gpuMask0=0x%x culledLights=%u "
                     "decalUp=%u decalCulled=%u smokeUp=%u\n",
                     closedDiag.staticChunkCount, closedDiag.activeStaticChunkCount,
                     closedDiag.culledStaticChunkCount, closedDiag.activeChunkMaskWords[0],
                     closedDiag.lastGpuChunkVisMaskWord0,
                     closedDiag.culledGridLightCount,
                     closedDiag.uploadedDecalCount, closedDiag.culledDecalCount,
                     closedDiag.uploadedSmokePuffCount);

        return CheckCond(closedDiag.staticChunkCount >= 4u, "expected >= 4 static chunks") &&
               CheckCond(closedDiag.culledStaticChunkCount >= 2u,
                         "expected >= 2 culled static chunks with door closed") &&
               CheckCond(closedDiag.culledGridLightCount >= 2u,
                         "expected >= 2 culled lights behind closed door/wall") &&
               CheckCond(closedDiag.culledDecalCount >= 1u && closedDiag.uploadedDecalCount >= 1u,
                         "expected off-frustum decal culled and visible decal kept") &&
               CheckCond(closedDiag.uploadedSmokePuffCount == 1u,
                         "expected off-frustum smoke puff culled (1 visible left)");
    }

    bool VerifyClosedDoorMetrics(double simTime,
                                 const float eyeA[3],
                                 const float lookDoor[3],
                                 FrameMetrics &closedTexMetrics)
    {
        if (!CaptureFrameMetrics(simTime, eyeA, lookDoor, 0.0f, true, closedTexMetrics))
        {
            return false;
        }
        FrameMetrics closedGreyMetrics;
        if (!CaptureFrameMetrics(simTime, eyeA, lookDoor, 0.0f, false, closedGreyMetrics))
        {
            return false;
        }
        std::fprintf(stderr, "Closed roomA: texMean=%.3f greyMean=%.3f center=%.3f\n",
                     closedTexMetrics.meanLuma, closedGreyMetrics.meanLuma, closedTexMetrics.centerLuma);
        if (!CheckCond(closedTexMetrics.meanLuma > 0.05 && closedTexMetrics.centerLuma > 0.03,
                       "closed Room A textured view unexpectedly dark") ||
            !CheckCond(closedGreyMetrics.meanLuma > 0.05 && closedGreyMetrics.centerLuma > 0.03,
                       "closed Room A grey/no-texture view unexpectedly dark"))
        {
            return false;
        }
        return RunDynamicMeshCullingChecks(simTime, eyeA, lookDoor, closedTexMetrics);
    }

    bool RunClosedDoorPhase(const float eyeA[3],
                            const float lookDoor[3],
                            double &simTime,
                            qray::HybridCullingDiagnostics &closedDiag)
    {
        // Phase 1: Door closed steady-state (35 frames looking +X toward closed door).
        for (uint32_t f = 0; f < 36u; ++f)
        {
            simTime += 1.0 / 60.0;
            if (!StepFrame(simTime, eyeA, lookDoor, 0.0f, true, false))
            {
                return false;
            }
        }
        if (!CheckCond(qray::GetHybridCullingDiagnostics(m_instance, closedDiag),
                       "GetHybridCullingDiagnostics closed"))
        {
            return false;
        }
        if (!VerifyClosedDoorDiagnostics(closedDiag))
        {
            return false;
        }
        FrameMetrics closedTexMetrics;
        return VerifyClosedDoorMetrics(simTime, eyeA, lookDoor, closedTexMetrics);
    }

    bool RunOpenDoorPhase(const float eyeA[3],
                          const float lookDoor[3],
                          double &simTime,
                          const qray::HybridCullingDiagnostics &closedDiag)
    {
        // Phase 2: Slide dynamic door open across consecutive frames; Room B must wake on frame 0!
        qray::HybridCullingDiagnostics openFrame0Diag = {};
        for (uint32_t s = 0; s < 5u; ++s)
        {
            simTime += 1.0 / 60.0;
            const float slideY = 0.75f * float(s + 1u);
            if (!StepFrame(simTime, eyeA, lookDoor, slideY, true, false))
            {
                return false;
            }
            if (s == 0u)
            {
                qray::GetHybridCullingDiagnostics(m_instance, openFrame0Diag);
            }
        }
        std::fprintf(stderr,
                     "HybridCulling open frame0: active=%u culled=%u culledLights=%u\n",
                     openFrame0Diag.activeStaticChunkCount, openFrame0Diag.culledStaticChunkCount,
                     openFrame0Diag.culledGridLightCount);
        if (!CheckCond(openFrame0Diag.activeStaticChunkCount > closedDiag.activeStaticChunkCount,
                       "expected Room B chunk to wake immediately on door open frame 0") ||
            !CheckCond(openFrame0Diag.culledGridLightCount < closedDiag.culledGridLightCount,
                       "expected Room B light to wake immediately on door open frame 0"))
        {
            return false;
        }

        FrameMetrics openMetrics;
        if (!CaptureFrameMetrics(simTime, eyeA, lookDoor, 3.75f, true, openMetrics))
        {
            return false;
        }
        std::fprintf(stderr, "Open doorway: mean=%.3f center=%.3f greenMean=%.3f\n",
                     openMetrics.meanLuma, openMetrics.centerLuma, openMetrics.greenMean);
        return CheckCond(openMetrics.centerLuma > 0.04 && openMetrics.greenMean > 0.04,
                         "open doorway Room B pixels dark or unlit");
    }

    bool RunTurnAndValidationPhase(const float eyeA[3], double &simTime)
    {
        // Phase 3: Rapid 180-degree camera snap looking -X toward Room A's back wall.
        const float lookBack[3] = { -6.0f, 0.0f, 1.8f };
        simTime += 1.0 / 60.0;
        FrameMetrics turnMetrics;
        if (!CaptureFrameMetrics(simTime, eyeA, lookBack, 3.75f, true, turnMetrics))
        {
            return false;
        }
        std::fprintf(stderr, "180-deg snap: mean=%.3f center=%.3f\n",
                     turnMetrics.meanLuma, turnMetrics.centerLuma);
        if (!CheckCond(turnMetrics.meanLuma > 0.05 && turnMetrics.centerLuma > 0.04,
                       "rapid 180-degree turn hit black void or pop-in"))
        {
            return false;
        }

        return CheckCond(g_validationErrors.load(std::memory_order_relaxed) == 0u,
                         "Expected 0 Vulkan validation errors");
    }
    bool CreateMaterials()
    {
        const uint8_t wallPx[16] = {
            210, 210, 210, 255, 195, 195, 195, 255,
            195, 195, 195, 255, 210, 210, 210, 255,
        };
        const uint8_t decalPx[16] = {
            255, 220, 40, 255, 255, 220, 40, 255,
            255, 220, 40, 255, 255, 220, 40, 255,
        };
        const uint8_t smokePx[16] = {
            200, 200, 200, 180, 200, 200, 200, 180,
            200, 200, 200, 180, 200, 200, 200, 180,
        };

        auto makeMat = [&](const uint8_t *px, QrMaterial &out) {
            QrMaterialCreateInfo matInfo = {};
            matInfo.size = { 2, 2 };
            matInfo.textures.pDataAlbedoAlpha = px;
            matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
            matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            return CheckQr(qrCreateMaterial(m_instance, &matInfo, &out), "qrCreateMaterial");
        };
        return makeMat(wallPx, m_wallMat) && makeMat(decalPx, m_decalMat) && makeMat(smokePx, m_smokeMat);
    }

    bool UploadStaticRoom(uint64_t uid, const MeshBuilder &mesh, float r, float g, float b)
    {
        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        geom.geomType = QR_GEOMETRY_TYPE_STATIC;
        geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = static_cast<uint32_t>(mesh.verts.size());
        geom.pVertices = mesh.verts.data();
        geom.indexCount = static_cast<uint32_t>(mesh.indices.size());
        geom.pIndices = mesh.indices.data();
        geom.layerColors[0] = { r, g, b, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = m_wallMat;
        geom.defaultRoughness = 0.7f;
        geom.transform = MakeIdentityTransform();
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry static room");
    }

    bool UploadFourRoomScene()
    {
        // Room A: x in [-6, 0], y in [-4, 4], z in [0, 4], doorway at x=0 (y in [-1.2, 1.2], z in [0, 2.8]).
        MeshBuilder roomA;
        roomA.AppendFloorZ(0.0f, -6.0f, 0.0f, -4.0f, 4.0f, 1.0f, 1u);
        roomA.AppendFloorZ(4.0f, -6.0f, 0.0f, -4.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallY(-4.0f, -6.0f, 0.0f, 0.0f, 4.0f, 1.0f, 1u);
        // North wall split around corridor opening to Room D (x in [-4.5, -1.5], z in [0, 2.8]).
        roomA.AppendWallY(4.0f, -6.0f, -4.5f, 0.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallY(4.0f, -1.5f, 0.0f, 0.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallY(4.0f, -4.5f, -1.5f, 2.8f, 4.0f, -1.0f, 1u);
        // Solid opaque -X wall isolating Room C completely (extended slightly beyond bounds).
        roomA.AppendWallX(-6.0f, -4.5f, 4.5f, -0.5f, 4.5f, 1.0f, 1u);
        // +X doorway wall framing opening to Room B.
        roomA.AppendWallX(0.0f, -4.0f, -1.2f, 0.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallX(0.0f, 1.2f, 4.0f, 0.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallX(0.0f, -1.2f, 1.2f, 2.8f, 4.0f, -1.0f, 1u);

        // Room B: x in [0.04, 12.0], y in [-4, 4], z in [0, 4] (watertight behind dynamic sliding door).
        MeshBuilder roomB;
        roomB.AppendFloorZ(0.0f, 0.04f, 12.0f, -4.0f, 4.0f, 1.0f, 2u);
        roomB.AppendFloorZ(4.0f, 0.04f, 12.0f, -4.0f, 4.0f, -1.0f, 2u);
        roomB.AppendWallX(0.04f, -4.0f, -1.2f, 0.0f, 4.0f, 1.0f, 2u);
        roomB.AppendWallX(0.04f, 1.2f, 4.0f, 0.0f, 4.0f, 1.0f, 2u);
        roomB.AppendWallX(0.04f, -1.2f, 1.2f, 2.8f, 4.0f, 1.0f, 2u);
        roomB.AppendWallX(12.0f, -4.0f, 4.0f, 0.0f, 4.0f, -1.0f, 2u);
        roomB.AppendWallY(-4.0f, 0.04f, 12.0f, 0.0f, 4.0f, 1.0f, 2u);
        roomB.AppendWallY(4.0f, 0.04f, 12.0f, 0.0f, 4.0f, -1.0f, 2u);

        // Room C: x in [-16.0, -6.5], y in [-4, 4], z in [0, 4] (sealed behind solid static wall).
        MeshBuilder roomC;
        roomC.AppendFloorZ(0.0f, -16.0f, -6.5f, -4.0f, 4.0f, 1.0f, 3u);
        roomC.AppendFloorZ(4.0f, -16.0f, -6.5f, -4.0f, 4.0f, -1.0f, 3u);
        roomC.AppendWallX(-16.0f, -4.0f, 4.0f, 0.0f, 4.0f, 1.0f, 3u);
        roomC.AppendWallX(-6.5f, -4.0f, 4.0f, 0.0f, 4.0f, -1.0f, 3u);
        roomC.AppendWallY(-4.0f, -16.0f, -6.5f, 0.0f, 4.0f, 1.0f, 3u);
        roomC.AppendWallY(4.0f, -16.0f, -6.5f, 0.0f, 4.0f, -1.0f, 3u);

        // Room D: watertight corridor flush with Room A north wall (y = 4.0 .. 52.0).
        MeshBuilder roomD;
        roomD.AppendFloorZ(0.0f, -6.0f, 0.0f, 4.0f, 52.0f, 1.0f, 4u);
        roomD.AppendFloorZ(4.0f, -6.0f, 0.0f, 4.0f, 52.0f, -1.0f, 4u);
        roomD.AppendWallY(4.0f, -6.0f, -4.5f, 0.0f, 4.0f, 1.0f, 4u);
        roomD.AppendWallY(4.0f, -1.5f, 0.0f, 0.0f, 4.0f, 1.0f, 4u);
        roomD.AppendWallY(4.0f, -4.5f, -1.5f, 2.8f, 4.0f, 1.0f, 4u);
        roomD.AppendWallX(-6.0f, 4.0f, 52.0f, 0.0f, 4.0f, 1.0f, 4u);
        roomD.AppendWallX(0.0f, 4.0f, 52.0f, 0.0f, 4.0f, -1.0f, 4u);
        roomD.AppendWallY(52.0f, -6.0f, 0.0f, 0.0f, 4.0f, -1.0f, 4u);

        // Also include a zero-normal static panel using GPU normal generation in Room A
        // alongside the generated-normal dynamic door so concurrent preprocess paths are tested.
        MeshBuilder genPanel;
        genPanel.AppendWallX(-0.03f, -2.8f, -1.4f, 0.7f, 2.7f, 0.0f, 1u);
        for (QrVertex &v : genPanel.verts)
        {
            v.normal[0] = v.normal[1] = v.normal[2] = 0.0f;
        }
        QrGeometryUploadInfo genGeom = {};
        genGeom.uniqueID = 105ull;
        genGeom.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        genGeom.geomType = QR_GEOMETRY_TYPE_STATIC;
        genGeom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        genGeom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        genGeom.vertexCount = static_cast<uint32_t>(genPanel.verts.size());
        genGeom.pVertices = genPanel.verts.data();
        genGeom.indexCount = static_cast<uint32_t>(genPanel.indices.size());
        genGeom.pIndices = genPanel.indices.data();
        genGeom.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
        genGeom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        genGeom.texCoordScale[0] = 1.0f;
        genGeom.texCoordScale[1] = 1.0f;
        genGeom.geomMaterial.layerMaterials[0] = m_wallMat;
        genGeom.defaultRoughness = 0.7f;
        genGeom.transform = MakeIdentityTransform();

        return CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries") &&
               UploadStaticRoom(101ull, roomA, 0.85f, 0.85f, 0.85f) &&
               UploadStaticRoom(102ull, roomB, 0.50f, 0.95f, 0.70f) &&
               UploadStaticRoom(103ull, roomC, 0.95f, 0.35f, 0.35f) &&
               UploadStaticRoom(104ull, roomD, 0.75f, 0.80f, 0.95f) &&
               CheckQr(qrUploadGeometry(m_instance, &genGeom), "qrUploadGeometry static gen normals") &&
               CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries");
    }

    bool UploadDynamicDoorAndFx(float slideY)
    {
        MeshBuilder door;
        door.AppendWallX(0.02f, -1.4f, 1.4f, -0.05f, 2.95f, 0.0f, 0u);
        for (QrVertex &v : door.verts)
        {
            v.normal[0] = v.normal[1] = v.normal[2] = 0.0f;
        }
        QrGeometryUploadInfo doorGeom = {};
        doorGeom.uniqueID = kDoorUniqueId;
        doorGeom.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        doorGeom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        doorGeom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        doorGeom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        doorGeom.vertexCount = static_cast<uint32_t>(door.verts.size());
        doorGeom.pVertices = door.verts.data();
        doorGeom.indexCount = static_cast<uint32_t>(door.indices.size());
        doorGeom.pIndices = door.indices.data();
        doorGeom.layerColors[0] = { 0.45f, 0.42f, 0.40f, 1.0f };
        doorGeom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        doorGeom.texCoordScale[0] = 1.0f;
        doorGeom.texCoordScale[1] = 1.0f;
        doorGeom.geomMaterial.layerMaterials[0] = m_wallMat;
        doorGeom.defaultRoughness = 0.6f;
        doorGeom.transform = MakeBoxTransform(0.0f, slideY, 0.0f, 1.0f, 1.0f, 1.0f);
        if (!CheckQr(qrUploadGeometry(m_instance, &doorGeom), "qrUploadGeometry door"))
        {
            return false;
        }

        // Visible decal on Room A +X wall (right of doorway) + off-frustum decal in Room C.
        QrDecalUploadInfo visDecal = {};
        visDecal.transform = MakeBoxTransform(-0.05f, 2.4f, 1.8f, 0.4f, 1.0f, 1.0f);
        visDecal.material = m_decalMat;
        visDecal.opacity = 1.0f;
        QrDecalUploadInfo hidDecal = {};
        hidDecal.transform = MakeBoxTransform(-12.0f, 0.0f, 1.8f, 0.5f, 1.0f, 1.0f);
        hidDecal.material = m_decalMat;
        hidDecal.opacity = 1.0f;
        if (!CheckQr(qrUploadDecal(m_instance, &visDecal), "qrUploadDecal vis") ||
            !CheckQr(qrUploadDecal(m_instance, &hidDecal), "qrUploadDecal hid"))
        {
            return false;
        }

        // 1 visible volumetric smoke puff + 1 off-frustum smoke puff behind camera.
        QrVertex puffs[2] = {};
        puffs[0].position[0] = -1.2f; puffs[0].position[1] = -1.6f; puffs[0].position[2] = 1.8f;
        puffs[0].normal[0] = 0.25f;   puffs[0].normal[1] = 0.45f;   puffs[0].normal[2] = 1.0f;
        puffs[0].texCoordLayer1[0] = 0.5f; puffs[0].texCoordLayer1[1] = 0.8f;
        puffs[0].packedColor = 0xFFFFFFFFu;
        puffs[0].cluster = kClusterNone;

        puffs[1].position[0] = -12.0f; puffs[1].position[1] = 0.0f; puffs[1].position[2] = 1.8f;
        puffs[1].normal[0] = 0.25f;    puffs[1].normal[1] = 0.45f;  puffs[1].normal[2] = 2.0f;
        puffs[1].texCoordLayer1[0] = 0.5f; puffs[1].texCoordLayer1[1] = 0.8f;
        puffs[1].packedColor = 0xFFFFFFFFu;
        puffs[1].cluster = kClusterNone;

        QrRasterizedGeometryUploadInfo smoke = {};
        smoke.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        smoke.vertexCount = 2u;
        smoke.pVertices = puffs;
        smoke.transform = MakeIdentityTransform();
        smoke.color = { 1.0f, 1.0f, 1.0f, 1.0f };
        smoke.texCoordScale[0] = 1.0f;
        smoke.texCoordScale[1] = 1.0f;
        smoke.material = m_smokeMat;
        smoke.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;
        smoke.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        smoke.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        smoke.smokeNoise = { 0.45f, 0.90f, 1.80f, 0.80f };
        smoke.smokeLook = { 0.35f, 0.30f, 1.50f, 1.15f };
        return CheckQr(qrUploadRasterizedGeometry(m_instance, &smoke, nullptr, nullptr),
                       "qrUploadRasterizedGeometry smoke");
    }

    bool UploadRoomLights()
    {
        auto uploadLight = [&](uint64_t uid, float x, float y, float z, float r, float g, float b, float rad) {
            QrSphericalLightUploadInfo li = {};
            li.uniqueID = uid;
            li.position = { { x, y, z } };
            li.color = { { r, g, b } };
            li.radius = rad;
            return CheckQr(qrUploadSphericalLight(m_instance, &li), "qrUploadSphericalLight");
        };
        const uint64_t overrideIds[1] = { 1002ull };
        const float overrideReaches[1] = { 6.0f };
        return uploadLight(1001ull, -3.0f, 0.0f, 3.1f, 18.0f, 14.0f, 10.0f, 0.20f) &&
               uploadLight(1002ull, 7.0f, 0.0f, 2.5f, 1.0f, 24.0f, 14.0f, 0.15f) &&
               uploadLight(1003ull, -11.0f, 0.0f, 2.5f, 24.0f, 3.0f, 2.0f, 0.15f) &&
               uploadLight(1004ull, -3.0f, 40.0f, 2.5f, 16.0f, 16.0f, 24.0f, 0.15f) &&
               CheckQr(qrSetLightGridReachOverrides(m_instance, overrideIds, overrideReaches, 1u),
                       "qrSetLightGridReachOverrides");
    }

    bool UploadDynamicBox(uint64_t uid, float cx, float cy, float cz, float halfExtent,
                          QrResult expectedResult = QR_SUCCESS)
    {
        MeshBuilder box;
        box.AppendWallX(-halfExtent, -halfExtent, halfExtent, -halfExtent, halfExtent, 0.0f, 0u);
        box.AppendWallX(halfExtent, -halfExtent, halfExtent, -halfExtent, halfExtent, 0.0f, 0u);
        for (QrVertex &v : box.verts)
        {
            v.normal[0] = v.normal[1] = v.normal[2] = 0.0f;
        }
        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        geom.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        geom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = static_cast<uint32_t>(box.verts.size());
        geom.pVertices = box.verts.data();
        geom.indexCount = static_cast<uint32_t>(box.indices.size());
        geom.pIndices = box.indices.data();
        geom.layerColors[0] = { 0.45f, 0.42f, 0.40f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = m_wallMat;
        geom.defaultRoughness = 0.6f;
        geom.transform = MakeBoxTransform(cx, cy, cz, 1.0f, 1.0f, 1.0f);
        const QrResult result = qrUploadGeometry(m_instance, &geom);
        if (result != expectedResult)
        {
            std::fprintf(stderr, "FAIL: UploadDynamicBox uid=%llu expected=%s got=%s\n",
                         static_cast<unsigned long long>(uid),
                         qrGetResultDescription(expectedResult),
                         qrGetResultDescription(result));
            return false;
        }
        return true;
    }

    bool UploadDynamicCullingProbes()
    {
        // Sealed Room C (x in [-16, -6.5]) at x=-13.5 is >8 m from eyeA (-3.0) and behind +X view.
        return UploadDynamicBox(kHiddenDynUniqueId, -13.5f, 0.0f, 1.0f, 0.5f, QR_SUCCESS) &&
               UploadDynamicBox(kHiddenDynUniqueId, -13.5f, 0.0f, 1.0f, 0.5f, QR_SUCCESS) &&
               UploadDynamicBox(kRoomAStaticUniqueId, -13.5f, 0.0f, 1.0f, 0.5f, QR_WRONG_ARGUMENT) &&
               UploadDynamicBox(kVisibleDynUniqueId, -1.2f, 2.2f, 1.0f, 0.35f, QR_SUCCESS) &&
               UploadDynamicBox(kVisibleDynUniqueId, -1.2f, 2.2f, 1.0f, 0.35f, QR_SUCCESS);
    }

    bool RunDynamicMeshCullingChecks(double &simTimeSec,
                                     const float eye[3],
                                     const float target[3],
                                     const FrameMetrics &closedBaseline)
    {
        QrStartFrameInfo start = {};
        start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
        start.maxFrameLatency = 1;
        start.hasFocus = 1;
        simTimeSec += 1.0 / 60.0;
        if (!CheckQr(qrStartFrame(m_instance, &start), "qrStartFrame dynCull") ||
            !CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame dynCull") ||
            !UploadDynamicDoorAndFx(0.0f) ||
            !UploadRoomLights() ||
            !UploadDynamicCullingProbes())
        {
            return false;
        }

        uint64_t reqId = 0u;
        if (!RequestLatestReadback(&reqId) ||
            !DrawCurrentFrame(simTimeSec, eye, target, true))
        {
            return false;
        }

        qray::HybridCullingDiagnostics dynDiag = {};
        if (!CheckCond(qray::GetHybridCullingDiagnostics(m_instance, dynDiag),
                       "GetHybridCullingDiagnostics dynCull"))
        {
            return false;
        }
        const uint32_t culledDyn = qray::VulkanDevice::GetLastCulledDynamicGeomCount();
        std::fprintf(stderr, "HybridCulling dynCull: culledDyn=%u culledChunks=%u\n",
                     culledDyn, dynDiag.culledStaticChunkCount);
        if (!CheckCond(culledDyn == 1u,
                       "expected exactly 1 culled dynamic mesh (duplicate UID must not double-count)"))
        {
            return false;
        }

        FrameMetrics dynMetrics;
        if (!WaitForReadback(simTimeSec, eye, target, 0.0f, true, reqId, dynMetrics))
        {
            return false;
        }
        const bool lumaOk = dynMetrics.meanLuma > 0.05 && dynMetrics.centerLuma > 0.03;
        const bool stableDoor = std::abs(dynMetrics.centerLuma - closedBaseline.centerLuma) < 0.05;
        return CheckCond(lumaOk && stableDoor,
                         "dynamic culling changed visible Room A / doorway rendering unexpectedly");
    }

    bool RequestLatestReadback(uint64_t *outReqId)
    {
        QrFrameReadbackInfo rb = {};
        rb.width = kWidth;
        rb.height = kHeight;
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

    bool DrawCurrentFrame(double simTimeSec, const float eye[3], const float target[3], bool textured)
    {
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { kWidth, kHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.1f, 0.12f, 0.16f };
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
        illum.idTech8Configured = QR_TRUE;
        illum.lightGridEnabled = QR_TRUE;
        illum.finalGatherEnabled = QR_TRUE;
        illum.restirEnabled = QR_TRUE;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_FALSE;

        QrDrawFrameDebugParams dbg = {};
        dbg.drawFlags = textured ? 0u : QR_DEBUG_DRAW_ALBEDO_WHITE_BIT;

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 120.0f;
        draw.rayLength = 120.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = simTimeSec;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = &illum;
        draw.pDebugParams = &dbg;
        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    bool StepFrame(double simTimeSec,
                   const float eye[3],
                   const float target[3],
                   float slideY,
                   bool textured,
                   bool requestReadback,
                   uint64_t *outReqId = nullptr)
    {
        QrStartFrameInfo start = {};
        start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
        start.maxFrameLatency = 1;
        start.hasFocus = 1;
        if (!CheckQr(qrStartFrame(m_instance, &start), "qrStartFrame") ||
            !CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame") ||
            !UploadDynamicDoorAndFx(slideY) ||
            !UploadRoomLights())
        {
            return false;
        }

        if (requestReadback && outReqId != nullptr && !RequestLatestReadback(outReqId))
        {
            return false;
        }

        return DrawCurrentFrame(simTimeSec, eye, target, textured);
    }

    bool WaitForReadback(double &simTimeSec,
                         const float eye[3],
                         const float target[3],
                         float slideY,
                         bool textured,
                         uint64_t &reqId,
                         FrameMetrics &outMetrics)
    {
        for (int attempt = 0; attempt < 24; ++attempt)
        {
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
                    outMetrics = AnalyzeRgba8(m_readbackBuffer.data(), kWidth, kHeight, m_readbackRowPitch);
                    return true;
                }
            }
            simTimeSec += 1.0 / 60.0;
            if (!StepFrame(simTimeSec, eye, target, slideY, textured, reqId == 0u, &reqId))
            {
                return false;
            }
        }
        return CheckCond(false, "Timed out waiting for frame readback");
    }

    bool CaptureFrameMetrics(double &simTimeSec,
                             const float eye[3],
                             const float target[3],
                             float slideY,
                             bool textured,
                             FrameMetrics &outMetrics)
    {
        uint64_t reqId = 0u;
        simTimeSec += 1.0 / 60.0;
        if (!StepFrame(simTimeSec, eye, target, slideY, textured, true, &reqId))
        {
            return false;
        }
        return WaitForReadback(simTimeSec, eye, target, slideY, textured, reqId, outMetrics);
    }

    qray::test::ScopedVulkanValidationConfig m_validationCfg{ "hybrid_culling" };
    std::string m_shaderDir;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_wallMat = QR_NO_MATERIAL;
    QrMaterial m_decalMat = QR_NO_MATERIAL;
    QrMaterial m_smokeMat = QR_NO_MATERIAL;
    uint32_t m_readbackRowPitch = 0u;
    std::vector<uint8_t> m_readbackBuffer;
};

} // namespace

int main(int argc, char **argv)
{
    std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "Build";
    HybridCullingGpuHarness harness(shaderDir);
    if (!harness.Init() || !harness.RunAll())
    {
        return 1;
    }
    std::fprintf(stderr, "HybridCullingGpuSmoke PASSED (0 validation errors)\n");
    return 0;
}
