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

constexpr uint32_t kWidth = 320;
constexpr uint32_t kHeight = 180;
constexpr uint32_t kBlueNoiseSize = 128;
constexpr uint32_t kBlueNoiseLayers = 128;
constexpr uint32_t kClusterNone = ~0u;
constexpr uint64_t kDoorUid = 0x4000000000000101ull;
constexpr uint64_t kRoomBDynBoxUid = 0x4000000000000102ull;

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

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayClosedRoomCullingGpu";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Closed Room Culling GPU",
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
            return false;
        }
        XSetWindowAttributes attrs = {};
        attrs.override_redirect = True;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, kWidth, kHeight,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                               &attrs);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay closed room culling gpu");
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
        const auto addFace = [&](const std::array<float, 3> a, const std::array<float, 3> b,
                                 const std::array<float, 3> c, const std::array<float, 3> d,
                                 const std::array<float, 3> fn) {
            const uint32_t base = static_cast<uint32_t>(verts.size());
            const std::array<float, 3> pts[4] = { a, b, c, d };
            const float uvs[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
            for (int k = 0; k < 4; ++k)
            {
                QrVertex qv = {};
                std::memcpy(qv.position, pts[k].data(), sizeof(qv.position));
                std::memcpy(qv.normal, fn.data(), sizeof(qv.normal));
                qv.texCoord[0] = uvs[k][0];
                qv.texCoord[1] = uvs[k][1];
                qv.packedColor = 0xFFFFFFFFu;
                qv.cluster = cluster;
                verts.push_back(qv);
            }
            indices.insert(indices.end(), { base + 0u, base + 1u, base + 2u, base + 0u, base + 2u, base + 3u });
        };
        addFace(p0, p1, p2, p3, n);
        addFace(p0, p3, p2, p1, { -n[0], -n[1], -n[2] });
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
    double rSum = 0.0;
    double gSum = 0.0;
    double bSum = 0.0;
    uint32_t centerCount = 0u;
    const uint32_t cx0 = width * 2u / 5u;
    const uint32_t cx1 = width * 3u / 5u;
    const uint32_t cy0 = height * 2u / 5u;
    const uint32_t cy1 = height * 3u / 5u;
    const uint32_t total = width * height;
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
            rSum += r;
            gSum += g;
            bSum += b;
            if (x >= cx0 && x < cx1 && y >= cy0 && y < cy1)
            {
                centerSum += luma;
                ++centerCount;
            }
        }
    }
    if (total > 0u)
    {
        m.meanLuma = lumaSum / double(total);
        m.meanR = rSum / double(total);
        m.meanG = gSum / double(total);
        m.meanB = bSum / double(total);
    }
    if (centerCount > 0u)
    {
        m.centerLuma = centerSum / double(centerCount);
    }
    return m;
}

QrVisibilityZoneDesc MakeZoneDesc(float x0, float y0, float z0, float x1, float y1, float z1)
{
    QrVisibilityZoneDesc z = {};
    z.aabbMin = { { x0, y0, z0 } };
    z.aabbMax = { { x1, y1, z1 } };
    return z;
}

void SetPvsBit(std::vector<uint8_t> &matrix, uint32_t stride, uint32_t a, uint32_t b)
{
    matrix[size_t(a) * stride + (b >> 3u)] |= static_cast<uint8_t>(1u << (b & 7u));
}

struct FrameConfig
{
    const float *eye = nullptr;
    const float *target = nullptr;
    bool textured = true;
    bool roomALightOn = true;
    bool uploadDoor = false;
    bool doorGlass = false;
    float doorSlideY = 0.0f;
    bool uploadRoomBFx = true;
};

class ClosedRoomGpuHarness
{
public:
    explicit ClosedRoomGpuHarness(std::string shaderDir) : m_shaderDir(std::move(shaderDir))
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~ClosedRoomGpuHarness()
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
        }
    }

    bool Init()
    {
        if (!m_window.Create())
        {
            return false;
        }
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Closed Room Culling GPU";
        info.pAppGUID = "e5b82b90-54d1-4a7d-91d2-772a30a41901";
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
        m_readbackRowPitch = kWidth * 4u;
        m_readbackBuffer.resize(size_t(m_readbackRowPitch) * kHeight, 0u);
        return CheckQr(qrSetSpatialConvention(m_instance, &conv), "qrSetSpatialConvention") &&
               CreateMaterials() &&
               UploadFourZoneScene();
    }

    bool RunAll()
    {
        return RunScenario1PortalClosedAndOpen() &&
               RunScenario2AutoBlockerDoor() &&
               RunScenario3PvsLCorridor() &&
               RunScenario4HybridPortalPlusPvs() &&
               RunScenario5ClearFailSafe() &&
               CheckCond(g_validationErrors.load(std::memory_order_relaxed) == 0u,
                         "Expected 0 Vulkan validation errors");
    }

private:
    bool CreateMaterials()
    {
        const uint8_t wallPx[16] = {
            210, 210, 210, 255, 190, 190, 190, 255,
            190, 190, 190, 255, 210, 210, 210, 255,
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

    bool UploadStaticRoom(uint64_t uid, const MeshBuilder &mesh)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = uid;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_STATIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = static_cast<uint32_t>(mesh.verts.size());
        g.pVertices = mesh.verts.data();
        g.indexCount = static_cast<uint32_t>(mesh.indices.size());
        g.pIndices = mesh.indices.data();
        g.layerColors[0] = { 0.85f, 0.85f, 0.85f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_wallMat;
        g.defaultRoughness = 0.75f;
        g.transform = MakeIdentityTransform();
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry static");
    }

    bool UploadFourZoneScene()
    {
        // Zone 0 (A): x in [-4, -0.02], y in [-4, 4], z in [0, 3], doorway at x=-0.02 (y in [-1, 1], z in [0, 2.2]).
        MeshBuilder roomA;
        roomA.AppendFloorZ(0.0f, -4.0f, -0.02f, -4.0f, 4.0f, 1.0f, 1u);
        roomA.AppendFloorZ(3.0f, -4.0f, -0.02f, -4.0f, 4.0f, -1.0f, 1u);
        roomA.AppendWallX(-4.0f, -4.0f, 4.0f, 0.0f, 3.0f, 1.0f, 1u);
        roomA.AppendWallY(-4.0f, -4.0f, -0.02f, 0.0f, 3.0f, 1.0f, 1u);
        roomA.AppendWallY(4.0f, -4.0f, -0.02f, 0.0f, 3.0f, -1.0f, 1u);
        roomA.AppendWallX(-0.02f, -4.0f, -1.0f, 0.0f, 3.0f, -1.0f, 1u);
        roomA.AppendWallX(-0.02f, 1.0f, 4.0f, 0.0f, 3.0f, -1.0f, 1u);
        roomA.AppendWallX(-0.02f, -1.0f, 1.0f, 2.2f, 3.0f, -1.0f, 1u);

        // Zone 1 (B): x in [0.02, 6], y in [-4, 4], z in [0, 3], opens north (+Y) into Zone 2 (C).
        MeshBuilder roomB;
        roomB.AppendFloorZ(0.0f, 0.02f, 6.0f, -4.0f, 4.0f, 1.0f, 2u);
        roomB.AppendFloorZ(3.0f, 0.02f, 6.0f, -4.0f, 4.0f, -1.0f, 2u);
        roomB.AppendWallX(0.02f, -4.0f, -1.0f, 0.0f, 3.0f, 1.0f, 2u);
        roomB.AppendWallX(0.02f, 1.0f, 4.0f, 0.0f, 3.0f, 1.0f, 2u);
        roomB.AppendWallX(0.02f, -1.0f, 1.0f, 2.2f, 3.0f, 1.0f, 2u);
        roomB.AppendWallX(6.0f, -4.0f, 4.0f, 0.0f, 3.0f, -1.0f, 2u);
        roomB.AppendWallY(-4.0f, 0.02f, 6.0f, 0.0f, 3.0f, 1.0f, 2u);

        // Zone 2 (C): x in [0.02, 6], y in [4.02, 10], z in [0, 3] (around L-corner from A).
        MeshBuilder roomC;
        roomC.AppendFloorZ(0.0f, 0.02f, 6.0f, 4.02f, 10.0f, 1.0f, 3u);
        roomC.AppendFloorZ(3.0f, 0.02f, 6.0f, 4.02f, 10.0f, -1.0f, 3u);
        roomC.AppendWallX(0.02f, 4.02f, 10.0f, 0.0f, 3.0f, 1.0f, 3u);
        roomC.AppendWallX(6.0f, 4.02f, 10.0f, 0.0f, 3.0f, -1.0f, 3u);
        roomC.AppendWallY(10.0f, 0.02f, 6.0f, 0.0f, 3.0f, -1.0f, 3u);

        // Zone 3 (D): x in [12, 18], y in [-4, 4], z in [0, 3] (isolated far room).
        MeshBuilder roomD;
        roomD.AppendFloorZ(0.0f, 12.0f, 18.0f, -4.0f, 4.0f, 1.0f, 4u);
        roomD.AppendFloorZ(3.0f, 12.0f, 18.0f, -4.0f, 4.0f, -1.0f, 4u);
        roomD.AppendWallX(12.0f, -4.0f, 4.0f, 0.0f, 3.0f, 1.0f, 4u);
        roomD.AppendWallX(18.0f, -4.0f, 4.0f, 0.0f, 3.0f, -1.0f, 4u);
        roomD.AppendWallY(-4.0f, 12.0f, 18.0f, 0.0f, 3.0f, 1.0f, 4u);
        roomD.AppendWallY(4.0f, 12.0f, 18.0f, 0.0f, 3.0f, -1.0f, 4u);

        return CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries") &&
               UploadStaticRoom(101ull, roomA) &&
               UploadStaticRoom(102ull, roomB) &&
               UploadStaticRoom(103ull, roomC) &&
               UploadStaticRoom(104ull, roomD) &&
               CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries");
    }

    bool UploadDynamicMesh(uint64_t uid, float cx, float cy, float cz, float hx, float hy, float hz,
                           bool glass)
    {
        MeshBuilder box;
        box.AppendWallX(-hx, -hy, hy, -hz, hz, -1.0f, 0u);
        box.AppendWallX(hx, -hy, hy, -hz, hz, 1.0f, 0u);
        box.AppendWallY(-hy, -hx, hx, -hz, hz, -1.0f, 0u);
        box.AppendWallY(hy, -hx, hx, -hz, hz, 1.0f, 0u);
        QrGeometryUploadInfo g = {};
        g.uniqueID = uid;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = glass ? QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT
                                  : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = static_cast<uint32_t>(box.verts.size());
        g.pVertices = box.verts.data();
        g.indexCount = static_cast<uint32_t>(box.indices.size());
        g.pIndices = box.indices.data();
        g.layerColors[0] = glass ? QrFloat4D{ 0.55f, 0.75f, 0.85f, 1.0f }
                                 : QrFloat4D{ 0.55f, 0.52f, 0.50f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_wallMat;
        g.defaultRoughness = glass ? 0.05f : 0.7f;
        g.transform = MakeBoxTransform(cx, cy, cz, 1.0f, 1.0f, 1.0f);
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry dynamic");
    }

    bool UploadRoomBFx()
    {
        QrDecalUploadInfo decal = {};
        decal.transform = MakeBoxTransform(3.0f, 0.0f, 0.05f, 0.6f, 0.6f, 0.3f);
        decal.material = m_decalMat;
        decal.opacity = 1.0f;
        if (!CheckQr(qrUploadDecal(m_instance, &decal), "qrUploadDecal B"))
        {
            return false;
        }
        QrVertex puff = {};
        puff.position[0] = 3.0f;
        puff.position[1] = 0.0f;
        puff.position[2] = 1.4f;
        puff.normal[0] = 0.25f;
        puff.normal[1] = 0.45f;
        puff.normal[2] = 0.8f;
        puff.texCoordLayer1[0] = 0.5f;
        puff.texCoordLayer1[1] = 0.8f;
        puff.packedColor = 0xFFFFFFFFu;
        puff.cluster = kClusterNone;
        QrRasterizedGeometryUploadInfo smoke = {};
        smoke.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        smoke.vertexCount = 1u;
        smoke.pVertices = &puff;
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
        return CheckQr(qrUploadRasterizedGeometry(m_instance, &smoke, nullptr, nullptr), "smoke B");
    }

    bool UploadLight(uint64_t uid, float x, float y, float z, float r, float g, float b)
    {
        QrSphericalLightUploadInfo li = {};
        li.uniqueID = uid;
        li.position = { { x, y, z } };
        li.color = { { r, g, b } };
        li.radius = 0.15f;
        return CheckQr(qrUploadSphericalLight(m_instance, &li), "qrUploadSphericalLight");
    }

    bool StepFrame(const FrameConfig &cfg, uint64_t *outReqId = nullptr)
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
        if (cfg.uploadDoor &&
            !UploadDynamicMesh(kDoorUid, 0.0f, cfg.doorSlideY, 1.1f, 0.03f, 1.05f, 1.15f, cfg.doorGlass))
        {
            return false;
        }
        if (cfg.uploadRoomBFx)
        {
            if (!UploadDynamicMesh(kRoomBDynBoxUid, 3.0f, 0.0f, 1.0f, 0.4f, 0.4f, 0.4f, false) ||
                !UploadRoomBFx())
            {
                return false;
            }
        }
        const bool lightsOk =
            (!cfg.roomALightOn || UploadLight(2001ull, -2.0f, 0.0f, 2.5f, 14.0f, 14.0f, 14.0f)) &&
            UploadLight(2002ull, 3.0f, 0.0f, 2.2f, 40.0f, 1.0f, 1.0f) &&
            UploadLight(2003ull, 3.0f, 5.5f, 2.2f, 1.0f, 35.0f, 1.0f) &&
            UploadLight(2004ull, 15.0f, 0.0f, 2.2f, 1.0f, 1.0f, 40.0f);
        if (!lightsOk)
        {
            return false;
        }
        if (outReqId != nullptr)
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
        }

        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { kWidth, kHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.02f, 0.02f, 0.03f };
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
        dbg.drawFlags = cfg.textured ? 0u : QR_DEBUG_DRAW_ALBEDO_WHITE_BIT;

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(cfg.eye, cfg.target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 120.0f;
        draw.rayLength = 120.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        m_simTime += 1.0 / 60.0;
        draw.currentTime = m_simTime;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pIlluminationParams = &illum;
        draw.pDebugParams = &dbg;
        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    bool Capture(const FrameConfig &cfg, FrameMetrics &outMetrics, QrVisibilityCullingStats &outStats)
    {
        uint64_t reqId = 0u;
        if (!StepFrame(cfg, &reqId))
        {
            return false;
        }
        for (int i = 0; i < 24; ++i)
        {
            if (reqId != 0u)
            {
                QrBool32 done = QR_FALSE;
                if (!CheckQr(qrGetFrameReadbackStatus(m_instance, reqId, &done), "readback status"))
                {
                    return false;
                }
                if (done != QR_FALSE)
                {
                    outMetrics = AnalyzeRgba8(m_readbackBuffer.data(), kWidth, kHeight, m_readbackRowPitch);
                    return CheckQr(qrGetVisibilityCullingStats(m_instance, &outStats), "get stats");
                }
            }
            if (!StepFrame(cfg, reqId == 0u ? &reqId : nullptr))
            {
                return false;
            }
        }
        return CheckCond(false, "Readback timed out");
    }

    bool Pump(const FrameConfig &cfg, int frames, QrVisibilityCullingStats &outStats)
    {
        for (int i = 0; i < frames; ++i)
        {
            if (!StepFrame(cfg))
            {
                return false;
            }
        }
        return CheckQr(qrGetVisibilityCullingStats(m_instance, &outStats), "get stats");
    }

    bool UploadTwoRoomPortalTopology(QrVisibilityPortalFlags portalFlags)
    {
        const QrVisibilityZoneDesc zones[4] = {
            MakeZoneDesc(-4.0f, -4.0f, 0.0f, 0.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, -4.0f, 0.0f, 6.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, 4.0f, 0.0f, 6.0f, 10.0f, 3.0f),
            MakeZoneDesc(12.0f, -4.0f, 0.0f, 18.0f, 4.0f, 3.0f),
        };
        QrVisibilityPortalDesc portal = {};
        portal.zoneA = 0u;
        portal.zoneB = 1u;
        portal.aabbMin = { { -0.04f, -1.0f, 0.0f } };
        portal.aabbMax = { { 0.04f, 1.0f, 2.2f } };
        portal.initialFlags = portalFlags;
        const uint32_t clusterToZone[5] = { QR_VISIBILITY_ZONE_NONE, 0u, 1u, 2u, 3u };
        QrVisibilityTopologyUploadInfo topo = {};
        topo.zoneCount = 4u;
        topo.pZones = zones;
        topo.portalCount = 1u;
        topo.pPortals = &portal;
        topo.clusterToZoneCount = 5u;
        topo.pClusterToZone = clusterToZone;
        topo.flags = QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS;
        return CheckQr(qrUploadVisibilityTopology(m_instance, &topo), "qrUploadVisibilityTopology");
    }

    bool RunScenario1PortalClosedAndOpen()
    {
        const float eye[3] = { -3.0f, 0.0f, 1.4f };
        const float look[3] = { 4.0f, 0.0f, 1.4f };
        if (!UploadTwoRoomPortalTopology(QR_VISIBILITY_PORTAL_CLOSED_BIT))
        {
            return false;
        }
        FrameMetrics texM;
        FrameMetrics greyM;
        QrVisibilityCullingStats st = {};
        FrameConfig cfg{ eye, look, true, true, true, false, 0.0f, true };
        if (!Pump(cfg, 6, st) || !Capture(cfg, texM, st))
        {
            return false;
        }
        std::fprintf(stderr,
                     "S1 closed: active=%u failSafe=%u culledL=%u culledSC=%u culledDyn=%u culledDec=%u culledSmk=%u luma=%.3f R=%.3f\n",
                     st.active, st.failSafeActive, st.culledLights, st.culledStaticChunks,
                     st.culledDynamicGeoms, st.culledDecals, st.culledSmokePuffs, texM.meanLuma, texM.meanR);
        const bool closedOk =
            CheckCond(st.active == 1u && st.failSafeActive == 0u, "S1 active and not failSafe") &&
            CheckCond(st.culledLights >= 3u, "S1 culledLights >= 3") &&
            CheckCond(st.culledStaticChunks >= 3u, "S1 culledStaticChunks >= 3") &&
            CheckCond(st.culledDynamicGeoms >= 1u, "S1 culledDynamicGeoms >= 1") &&
            CheckCond(st.culledDecals >= 1u, "S1 culledDecals >= 1") &&
            CheckCond(st.culledSmokePuffs >= 1u, "S1 culledSmokePuffs >= 1") &&
            CheckCond(texM.meanLuma > 0.05, "S1 Room A textured lit");
        cfg.textured = false;
        if (!closedOk || !Capture(cfg, greyM, st) || !CheckCond(greyM.meanLuma > 0.05, "S1 Room A grey lit"))
        {
            return false;
        }

        // Empty-grid invariant: Room A light off while Room B bright red light is still uploaded.
        cfg.textured = true;
        cfg.roomALightOn = false;
        FrameMetrics darkM;
        if (!Pump(cfg, 6, st) || !Capture(cfg, darkM, st))
        {
            return false;
        }
        std::fprintf(stderr, "S1 sealed dark Room A: meanLuma=%.4f centerLuma=%.4f rgb=(%.4f,%.4f,%.4f)\n",
                     darkM.meanLuma, darkM.centerLuma, darkM.meanR, darkM.meanG, darkM.meanB);
        if (!CheckCond(darkM.meanLuma < 0.03 && darkM.centerLuma < 0.03,
                       "S1 empty-grid invariant (no leak from sealed Room B)"))
        {
            return false;
        }

        // Open portal -> Room B light + FX wake immediately.
        const uint32_t pid = 0u;
        const QrVisibilityPortalFlags openFlags = 0u;
        if (!CheckQr(qrSetVisibilityPortalStates(m_instance, &pid, &openFlags, 1u), "open P0"))
        {
            return false;
        }
        cfg.uploadDoor = false;
        cfg.roomALightOn = true;
        FrameMetrics openM;
        if (!Pump(cfg, 6, st) || !Capture(cfg, openM, st))
        {
            return false;
        }
        std::fprintf(stderr, "S1 open: closedP=%u culledL=%u culledDec=%u culledSmk=%u meanR=%.3f\n",
                     st.closedPortals, st.culledLights, st.culledDecals, st.culledSmokePuffs, openM.meanR);
        return CheckCond(st.closedPortals == 0u && st.culledDecals == 0u && st.culledSmokePuffs == 0u,
                         "S1 open restores Room B decals/smoke") &&
               CheckCond(st.culledLights == 2u, "S1 open wakes Room B light (keeps C and D culled)") &&
               CheckCond(openM.meanR > texM.meanR * 0.9, "S1 open allows red light into doorway");
    }

    bool RunScenario2AutoBlockerDoor()
    {
        const float eye[3] = { -3.0f, 0.0f, 1.4f };
        const float look[3] = { 4.0f, 0.0f, 1.4f };
        if (!UploadTwoRoomPortalTopology(QR_VISIBILITY_PORTAL_AUTO_BLOCKER_BIT))
        {
            return false;
        }
        QrVisibilityCullingStats st = {};
        FrameConfig closedDoor{ eye, look, true, true, true, false, 0.0f, true };
        FrameMetrics mClosed;
        if (!Pump(closedDoor, 4, st) || !Capture(closedDoor, mClosed, st))
        {
            return false;
        }
        std::fprintf(stderr, "S2 auto closed: closedP=%u culledL=%u center=%.3f\n",
                     st.closedPortals, st.culledLights, mClosed.centerLuma);
        if (!CheckCond(st.closedPortals == 1u && st.culledLights >= 3u, "S2 opaque door seals portal") ||
            !CheckCond(mClosed.centerLuma > 0.03, "S2 closed door remains visible"))
        {
            return false;
        }

        // Slide door open by 0.15 m crack -> portal opens immediately.
        FrameConfig crackedDoor = closedDoor;
        crackedDoor.doorSlideY = 0.15f;
        if (!Pump(crackedDoor, 2, st) || !CheckCond(st.closedPortals == 0u, "S2 15cm crack opens portal"))
        {
            return false;
        }

        // Glass door covering doorway never seals portal.
        FrameConfig glassDoor = closedDoor;
        glassDoor.doorGlass = true;
        return Pump(glassDoor, 2, st) && CheckCond(st.closedPortals == 0u, "S2 glass door stays open");
    }

    bool RunScenario3PvsLCorridor()
    {
        const QrVisibilityZoneDesc zones[4] = {
            MakeZoneDesc(-4.0f, -4.0f, 0.0f, 0.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, -4.0f, 0.0f, 6.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, 4.0f, 0.0f, 6.0f, 10.0f, 3.0f),
            MakeZoneDesc(12.0f, -4.0f, 0.0f, 18.0f, 4.0f, 3.0f),
        };
        std::vector<uint8_t> pvs(4u, 0u);
        SetPvsBit(pvs, 1u, 0u, 1u);
        SetPvsBit(pvs, 1u, 1u, 2u);
        const uint32_t clusterToZone[5] = { QR_VISIBILITY_ZONE_NONE, 0u, 1u, 2u, 3u };
        QrVisibilityTopologyUploadInfo topo = {};
        topo.zoneCount = 4u;
        topo.pZones = zones;
        topo.pPvsMatrix = pvs.data();
        topo.pvsRowStrideBytes = 1u;
        topo.clusterToZoneCount = 5u;
        topo.pClusterToZone = clusterToZone;
        topo.flags = QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS;
        if (!CheckQr(qrUploadVisibilityTopology(m_instance, &topo), "S3 PVS upload"))
        {
            return false;
        }

        const float eye[3] = { -2.5f, -0.5f, 1.4f };
        const float look[3] = { 3.5f, 2.0f, 1.4f };
        QrVisibilityCullingStats st = {};
        FrameConfig cfg{ eye, look, false, true, false, false, 0.0f, false };
        FrameMetrics greyM;
        if (!Pump(cfg, 4, st) || !Capture(cfg, greyM, st))
        {
            return false;
        }
        std::fprintf(stderr, "S3 PVS grey: culledL=%u culledSC=%u meanLuma=%.3f meanG=%.3f\n",
                     st.culledLights, st.culledStaticChunks, greyM.meanLuma, greyM.meanG);
        return CheckCond(st.culledLights == 1u, "S3 PVS keeps C green light, culls D blue light") &&
               CheckCond(st.culledStaticChunks >= 1u, "S3 PVS culls D static chunk") &&
               CheckCond(greyM.meanLuma > 0.05, "S3 PVS grey view lit");
    }

    bool RunScenario4HybridPortalPlusPvs()
    {
        const QrVisibilityZoneDesc zones[4] = {
            MakeZoneDesc(-4.0f, -4.0f, 0.0f, 0.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, -4.0f, 0.0f, 6.0f, 4.0f, 3.0f),
            MakeZoneDesc(0.0f, 4.0f, 0.0f, 6.0f, 10.0f, 3.0f),
            MakeZoneDesc(12.0f, -4.0f, 0.0f, 18.0f, 4.0f, 3.0f),
        };
        QrVisibilityPortalDesc portals[2] = {};
        portals[0].zoneA = 0u;
        portals[0].zoneB = 1u;
        portals[0].aabbMin = { { -0.04f, -1.0f, 0.0f } };
        portals[0].aabbMax = { { 0.04f, 1.0f, 2.2f } };
        portals[0].initialFlags = QR_VISIBILITY_PORTAL_CLOSED_BIT;
        portals[1].zoneA = 1u;
        portals[1].zoneB = 2u;
        portals[1].aabbMin = { { 0.02f, 3.96f, 0.0f } };
        portals[1].aabbMax = { { 6.0f, 4.04f, 3.0f } };
        std::vector<uint8_t> pvs(4u, 0u);
        SetPvsBit(pvs, 1u, 0u, 1u);
        SetPvsBit(pvs, 1u, 1u, 2u);
        const uint32_t clusterToZone[5] = { QR_VISIBILITY_ZONE_NONE, 0u, 1u, 2u, 3u };
        QrVisibilityTopologyUploadInfo topo = {};
        topo.zoneCount = 4u;
        topo.pZones = zones;
        topo.portalCount = 2u;
        topo.pPortals = portals;
        topo.pPvsMatrix = pvs.data();
        topo.pvsRowStrideBytes = 1u;
        topo.clusterToZoneCount = 5u;
        topo.pClusterToZone = clusterToZone;
        topo.flags = QR_VISIBILITY_TOPOLOGY_CULL_ALL_BITS;
        if (!CheckQr(qrUploadVisibilityTopology(m_instance, &topo), "S4 Hybrid upload"))
        {
            return false;
        }
        const float eye[3] = { -3.0f, 0.0f, 1.4f };
        const float look[3] = { 4.0f, 0.0f, 1.4f };
        QrVisibilityCullingStats st = {};
        FrameConfig cfg{ eye, look, true, true, false, false, 0.0f, false };
        if (!Pump(cfg, 4, st))
        {
            return false;
        }
        std::fprintf(stderr, "S4 Hybrid closed: culledL=%u culledSC=%u\n", st.culledLights, st.culledStaticChunks);
        return CheckCond(st.culledLights >= 3u && st.culledStaticChunks >= 3u,
                         "S4 Hybrid seals closed portal and PVS-invisible room");
    }

    bool RunScenario5ClearFailSafe()
    {
        if (!CheckQr(qrUploadVisibilityTopology(m_instance, nullptr), "S5 clear topology"))
        {
            return false;
        }
        const float eye[3] = { -3.0f, 0.0f, 1.4f };
        const float look[3] = { 4.0f, 0.0f, 1.4f };
        QrVisibilityCullingStats st = {};
        FrameConfig cfg{ eye, look, true, true, false, false, 0.0f, true };
        if (!Pump(cfg, 4, st))
        {
            return false;
        }
        std::fprintf(stderr, "S5 cleared: active=%u culledL=%u culledSC=%u culledDyn=%u culledDec=%u culledSmk=%u\n",
                     st.active, st.culledLights, st.culledStaticChunks,
                     st.culledDynamicGeoms, st.culledDecals, st.culledSmokePuffs);
        return CheckCond(st.active == 0u && st.culledLights == 0u && st.culledStaticChunks == 0u &&
                             st.culledDynamicGeoms == 0u && st.culledDecals == 0u && st.culledSmokePuffs == 0u,
                         "S5 clear restores zero culling");
    }

    qray::test::ScopedVulkanValidationConfig m_validationCfg{ "closed_room_culling" };
    std::string m_shaderDir;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_wallMat = QR_NO_MATERIAL;
    QrMaterial m_decalMat = QR_NO_MATERIAL;
    QrMaterial m_smokeMat = QR_NO_MATERIAL;
    uint32_t m_readbackRowPitch = 0u;
    std::vector<uint8_t> m_readbackBuffer;
    double m_simTime = 0.0;
};

} // namespace

int main(int argc, char **argv)
{
    std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? argv[1] : "Build";
    ClosedRoomGpuHarness harness(shaderDir);
    if (!harness.Init() || !harness.RunAll())
    {
        return 1;
    }
    std::fprintf(stderr, "ClosedRoomCullingGpuSmoke PASSED (0 validation errors)\n");
    return 0;
}
