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
    ~TestWindow() { Destroy(); }

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRaySubdivisionGpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Subdivision GPU Smoke",
                                 WS_OVERLAPPEDWINDOW, -32000, -32000, int(kWidth), int(kHeight),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        return handle != nullptr;
#else
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            std::fprintf(stderr, "FAIL: open X11 display failed\n");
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
        XStoreName(display, handle, "QuakeRay subdivision gpu smoke");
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

QrTransform MakeTranslation(float tx, float ty, float tz)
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

struct MeshData
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
};

MeshData MakeOctahedron(float radius, float deformZ, float uvOffset = 0.0f)
{
    MeshData m;
    auto push = [&](float x, float y, float z, float u, float v) -> uint32_t {
        const float len = std::sqrt(x * x + y * y + z * z);
        const float nx = x / len;
        const float ny = y / len;
        const float nz = z / len;
        QrVertex q = {};
        q.position[0] = nx * radius;
        q.position[1] = ny * radius;
        q.position[2] = nz * radius * deformZ;
        q.normal[0] = nx;
        q.normal[1] = ny;
        q.normal[2] = nz;
        q.texCoord[0] = u + uvOffset;
        q.texCoord[1] = v + uvOffset;
        q.packedColor = 0xFFFFFFFFu;
        q.cluster = 1u;
        m.verts.push_back(q);
        return uint32_t(m.verts.size() - 1u);
    };

    const uint32_t n = push(0.0f, 0.0f, 1.0f, 0.5f, 0.0f);
    const uint32_t s = push(0.0f, 0.0f, -1.0f, 0.5f, 1.0f);
    const uint32_t r[5] = {
        push(1.0f, 0.0f, 0.0f, 0.0f, 0.5f),
        push(0.0f, 1.0f, 0.0f, 0.25f, 0.5f),
        push(-1.0f, 0.0f, 0.0f, 0.5f, 0.5f),
        push(0.0f, -1.0f, 0.0f, 0.75f, 0.5f),
        push(1.0f, 0.0f, 0.0f, 1.0f, 0.5f),
    };
    for (int i = 0; i < 4; ++i)
    {
        m.indices.insert(m.indices.end(), { r[i], r[i + 1], n, r[i + 1], r[i], s });
    }
    return m;
}

MeshData MakeCylinderMesh(uint32_t segs, uint32_t rings, float radius, float halfLen, float uvOffset)
{
    MeshData m;
    constexpr float kTwoPi = 6.28318530717958647692f;
    m.verts.reserve(size_t(segs + 1u) * size_t(rings + 1u));
    for (uint32_t r = 0u; r <= rings; ++r)
    {
        const float t = float(r) / float(rings);
        const float z = -halfLen + 2.0f * halfLen * t;
        for (uint32_t s = 0u; s <= segs; ++s)
        {
            const float u = float(s) / float(segs);
            const float a = u * kTwoPi;
            const float ca = std::cos(a);
            const float sa = std::sin(a);
            QrVertex q = {};
            q.position[0] = radius * ca;
            q.position[1] = radius * sa;
            q.position[2] = z;
            q.normal[0] = ca;
            q.normal[1] = sa;
            q.normal[2] = 0.0f;
            q.texCoord[0] = u + uvOffset;
            q.texCoord[1] = t + uvOffset;
            q.packedColor = 0xFFFFFFFFu;
            q.cluster = 1u;
            m.verts.push_back(q);
        }
    }
    const uint32_t stride = segs + 1u;
    for (uint32_t r = 0u; r < rings; ++r)
    {
        for (uint32_t s = 0u; s < segs; ++s)
        {
            const uint32_t i0 = r * stride + s;
            const uint32_t i1 = i0 + 1u;
            const uint32_t i2 = i0 + stride;
            const uint32_t i3 = i2 + 1u;
            m.indices.insert(m.indices.end(), { i0, i1, i3, i0, i3, i2 });
        }
    }
    return m;
}

void ComputeMarginSpikeStats(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b,
                             uint32_t width, uint32_t height, uint32_t rowPitch,
                             float &outMeanDiff, float &outSpikeRatio)
{
    const uint32_t topRows = std::max(1u, (height * 16u) / 100u);
    const uint32_t sideCols = std::max(1u, (width * 8u) / 100u);
    double sum = 0.0;
    uint64_t pixels = 0u;
    uint64_t spikes = 0u;
    for (uint32_t y = 0u; y < height; ++y)
    {
        const uint8_t *ra = a.data() + size_t(y) * rowPitch;
        const uint8_t *rb = b.data() + size_t(y) * rowPitch;
        for (uint32_t x = 0u; x < width; ++x)
        {
            if (y >= topRows && x >= sideCols && x < width - sideCols)
            {
                continue;
            }
            const float d0 = std::fabs(float(ra[x * 4u + 0u]) - float(rb[x * 4u + 0u]));
            const float d1 = std::fabs(float(ra[x * 4u + 1u]) - float(rb[x * 4u + 1u]));
            const float d2 = std::fabs(float(ra[x * 4u + 2u]) - float(rb[x * 4u + 2u]));
            const float dMax = std::max({ d0, d1, d2 });
            sum += double(d0 + d1 + d2) / 3.0;
            if (dMax > 20.0f)
            {
                spikes++;
            }
            pixels++;
        }
    }
    outMeanDiff = float(sum / double(std::max<uint64_t>(1u, pixels)));
    outSpikeRatio = float(double(spikes) / double(std::max<uint64_t>(1u, pixels)));
}

float MeanAbsDiff(const std::vector<uint8_t> &a, const std::vector<uint8_t> &b,
                  uint32_t width, uint32_t height, uint32_t rowPitch)
{
    double sum = 0.0;
    const size_t count = size_t(width) * size_t(height) * 3u;
    for (uint32_t y = 0u; y < height; ++y)
    {
        const uint8_t *ra = a.data() + size_t(y) * rowPitch;
        const uint8_t *rb = b.data() + size_t(y) * rowPitch;
        for (uint32_t x = 0u; x < width; ++x)
        {
            for (uint32_t c = 0u; c < 3u; ++c)
            {
                sum += std::fabs(double(ra[x * 4u + c]) - double(rb[x * 4u + c]));
            }
        }
    }
    return float(sum / double(std::max<size_t>(1u, count)));
}

float MeanLuma(const std::vector<uint8_t> &img, uint32_t width, uint32_t height, uint32_t rowPitch)
{
    double sum = 0.0;
    for (uint32_t y = 0u; y < height; ++y)
    {
        const uint8_t *row = img.data() + size_t(y) * rowPitch;
        for (uint32_t x = 0u; x < width; ++x)
        {
            sum += 0.299 * double(row[x * 4u + 0u]) +
                   0.587 * double(row[x * 4u + 1u]) +
                   0.114 * double(row[x * 4u + 2u]);
        }
    }
    return float(sum / double(size_t(width) * size_t(height)));
}

class SubdivisionGpuHarness
{
public:
    explicit SubdivisionGpuHarness(std::string shaderDir, const char *configPath)
        : m_shaderDir(std::move(shaderDir)), m_configPath(configPath)
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~SubdivisionGpuHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_checkerMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_checkerMat);
            }
            if (m_floorMat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_floorMat);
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
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Subdivision GPU Smoke";
        info.pAppGUID = "c94709ab-31e5-41d2-90ef-684d7a1be520";
        info.pConfigPath = m_configPath;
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
        info.rasterizedMaxVertexCount = 1u << 14;
        info.rasterizedMaxIndexCount = 1u << 15;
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

        // Textured albedo + non-flat normal map to exercise PORTAL_FLAG_SUBD_BAKED_NORMALS.
        std::vector<uint8_t> albedo(16u * 16u * 4u, 255u);
        std::vector<uint8_t> normal(16u * 16u * 4u, 255u);
        for (uint32_t y = 0u; y < 16u; ++y)
        {
            for (uint32_t x = 0u; x < 16u; ++x)
            {
                const size_t i = (size_t(y) * 16u + x) * 4u;
                const bool alt = ((x / 4u) + (y / 4u)) % 2u == 0u;
                albedo[i + 0u] = alt ? 210u : 90u;
                albedo[i + 1u] = alt ? 120u : 155u;
                albedo[i + 2u] = alt ? 85u : 220u;
                albedo[i + 3u] = 255u;
                const float nx = 0.35f * std::sin(float(x) * 0.8f);
                const float ny = 0.35f * std::cos(float(y) * 0.8f);
                const float nz = std::sqrt(std::max(0.05f, 1.0f - nx * nx - ny * ny));
                normal[i + 0u] = uint8_t(std::clamp((nx * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                normal[i + 1u] = uint8_t(std::clamp((ny * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                normal[i + 2u] = uint8_t(std::clamp((nz * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
                normal[i + 3u] = 255u;
            }
        }
        QrMaterialCreateInfo matInfo = {};
        matInfo.size = { 16u, 16u };
        matInfo.textures.pDataAlbedoAlpha = albedo.data();
        matInfo.textures.pDataNormal = normal.data();
        matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        if (!CheckQr(qrCreateMaterial(m_instance, &matInfo, &m_checkerMat), "qrCreateMaterial checker"))
        {
            return false;
        }

        const uint8_t floorPx[16] = {
            160, 160, 160, 255, 160, 160, 160, 255,
            160, 160, 160, 255, 160, 160, 160, 255,
        };
        QrMaterialCreateInfo floorInfo = {};
        floorInfo.size = { 2u, 2u };
        floorInfo.textures.pDataAlbedoAlpha = floorPx;
        floorInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        floorInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        floorInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        if (!CheckQr(qrCreateMaterial(m_instance, &floorInfo, &m_floorMat), "qrCreateMaterial floor"))
        {
            return false;
        }

        return UploadStaticRoom();
    }

    bool UploadStaticRoom()
    {
        const QrVertex floor[4] = {
            { { -8.0f, -8.0f, -1.5f }, 0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 8.0f, -8.0f, -1.5f },  0u, { 0.0f, 0.0f, 1.0f }, 0u, { 4.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { 8.0f, 8.0f, -1.5f },   0u, { 0.0f, 0.0f, 1.0f }, 0u, { 4.0f, 4.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
            { { -8.0f, 8.0f, -1.5f },  0u, { 0.0f, 0.0f, 1.0f }, 0u, { 0.0f, 4.0f }, {}, {}, 0xFFFFFFFFu, 1u, 0u, {} },
        };
        const uint32_t floorIdx[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
        QrGeometryUploadInfo g = {};
        g.uniqueID = 1ull;
        g.geomType = QR_GEOMETRY_TYPE_STATIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = 4u;
        g.pVertices = floor;
        g.indexCount = 6u;
        g.pIndices = floorIdx;
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_floorMat;
        g.defaultRoughness = 0.8f;
        g.transform = MakeTranslation(0.0f, 0.0f, 0.0f);
        return CheckQr(qrBeginStaticGeometries(m_instance), "begin static") &&
               CheckQr(qrUploadGeometry(m_instance, &g), "upload floor") &&
               CheckQr(qrSubmitStaticGeometries(m_instance), "submit static");
    }

    template <typename UploadFn>
    bool StepFrame(double simTime, const float eye[3], bool greyMode, UploadFn &&uploadFn)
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
        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 2ull;
        sun.direction = { { 0.45f, 0.35f, -0.82f } };
        sun.color = { { 6.0f, 5.6f, 5.0f } };
        sun.angularDiameterDegrees = 1.0f;
        if (!CheckQr(qrUploadDirectionalLight(m_instance, &sun), "qrUploadDirectionalLight") ||
            !uploadFn())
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
        sky.skyColorDefault = { 0.2f, 0.25f, 0.35f };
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

        QrDrawFrameBloomParams bloom = {};
        bloom.bloomIntensity = 0.0f;

        QrDrawFrameIlluminationParams illum = {};
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 1.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = QR_FALSE;
        illum.fixedAlbedo = greyMode ? 2.0f : 0.0f;

        const float target[3] = { 0.0f, 0.0f, 0.0f };
        QrDrawFrameInfo draw = {};
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 0.9f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = simTime;
        draw.disableEyeAdaptation = 1;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pIlluminationParams = &illum;
        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    template <typename UploadFn>
    bool CaptureScenario(double &simTime, const float eye[3], bool greyMode,
                         UploadFn &&uploadFn, std::vector<uint8_t> &outPixels)
    {
        // Warm up 2 frames on the new geometry/mode, then request readback and pump until done.
        for (int i = 0; i < 2; ++i)
        {
            simTime += 1.0 / 60.0;
            if (!StepFrame(simTime, eye, greyMode, uploadFn))
            {
                return false;
            }
        }

        if (m_bufferSize == 0u)
        {
            if (!CheckQr(qrGetFrameReadbackRequirements(
                             m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
                             &m_rbWidth, &m_rbHeight, &m_rbRowPitch, &m_bufferSize),
                         "qrGetFrameReadbackRequirements"))
            {
                return false;
            }
            m_readbackBuf.assign(size_t(m_bufferSize), 0u);
        }

        uint64_t reqId = 0ull;
        bool requested = false;
        for (int pump = 0; pump < 20; ++pump)
        {
            simTime += 1.0 / 60.0;
            if (!StepFrame(simTime, eye, greyMode, uploadFn))
            {
                return false;
            }
            if (!requested)
            {
                QrFrameReadbackInfo rb = {};
                rb.width = m_rbWidth;
                rb.height = m_rbHeight;
                rb.rowPitch = m_rbRowPitch;
                rb.bufferSize = m_bufferSize;
                rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
                rb.includeUi = QR_TRUE;
                rb.pDst = m_readbackBuf.data();
                rb.frameId = QR_FRAME_ID_LATEST;
                const QrResult r = qrRequestFrameReadback(m_instance, &rb, &reqId);
                if (r == QR_SUCCESS)
                {
                    requested = true;
                }
                else if (r != QR_READBACK_BUSY)
                {
                    return CheckQr(r, "qrRequestFrameReadback");
                }
            }
            else
            {
                QrBool32 done = QR_FALSE;
                if (!CheckQr(qrGetFrameReadbackStatus(m_instance, reqId, &done),
                             "qrGetFrameReadbackStatus"))
                {
                    return false;
                }
                if (done == QR_TRUE)
                {
                    outPixels = m_readbackBuf;
                    return true;
                }
            }
        }
        return Require(false, "Timed out waiting for frame readback");
    }

    bool UploadMesh(uint64_t uid, const MeshData &mesh, uint32_t flags,
                    float x, float y, float z, uint64_t instancedKey = 0ull,
                    QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                    float metallicity = 0.0f, float roughness = 0.5f)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = uid;
        g.flags = flags;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = passThrough;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = uint32_t(mesh.verts.size());
        g.pVertices = mesh.verts.data();
        g.indexCount = uint32_t(mesh.indices.size());
        g.pIndices = mesh.indices.data();
        g.instancedMeshKey = instancedKey;
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_checkerMat;
        g.defaultMetallicity = metallicity;
        g.defaultRoughness = roughness;
        g.transform = MakeTranslation(x, y, z);
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry mesh");
    }

    bool RunMetallicMirrorPassThroughTest(double &simTime, const float eye[3])
    {
        const MeshData oct = MakeOctahedron(1.25f, 1.0f, 0.31f);
        const uint32_t baseFlags = QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT;
        const uint32_t loopFlags = baseFlags | QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                   QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT |
                                   QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT |
                                   QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;
        const uint32_t ccFlags = baseFlags | QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                 QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT |
                                 QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT |
                                 QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;

        if (!SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 0.0f, 0.0f))
        {
            return false;
        }
        for (bool greyMode : { false, true })
        {
            std::vector<uint8_t> imgCoarse;
            std::vector<uint8_t> imgLoop;
            std::vector<uint8_t> imgCC;
            if (!CaptureScenario(simTime, eye, greyMode,
                                 [&]() {
                                     return UploadMesh(601ull, oct, baseFlags, 0.0f, 0.0f, 0.0f, 0ull,
                                                       QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR, 0.85f, 0.25f);
                                 },
                                 imgCoarse) ||
                !CaptureScenario(simTime, eye, greyMode,
                                 [&]() {
                                     return UploadMesh(601ull, oct, loopFlags, 0.0f, 0.0f, 0.0f, 0ull,
                                                       QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR, 0.85f, 0.25f);
                                 },
                                 imgLoop) ||
                !CaptureScenario(simTime, eye, greyMode,
                                 [&]() {
                                     return UploadMesh(601ull, oct, ccFlags, 0.0f, 0.0f, 0.0f, 0ull,
                                                       QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR, 0.85f, 0.25f);
                                 },
                                 imgCC))
            {
                return false;
            }
            const float diffLoop = MeanAbsDiff(imgCoarse, imgLoop, m_rbWidth, m_rbHeight, m_rbRowPitch);
            const float diffCC = MeanAbsDiff(imgCoarse, imgCC, m_rbWidth, m_rbHeight, m_rbRowPitch);
            float marginLoop = 0.0f;
            float spikesLoop = 0.0f;
            float marginCC = 0.0f;
            float spikesCC = 0.0f;
            ComputeMarginSpikeStats(imgCoarse, imgLoop, m_rbWidth, m_rbHeight, m_rbRowPitch,
                                    marginLoop, spikesLoop);
            ComputeMarginSpikeStats(imgCoarse, imgCC, m_rbWidth, m_rbHeight, m_rbRowPitch,
                                    marginCC, spikesCC);
            std::printf("SubdGPU mirror grey=%d diffLoop=%.3f diffCC=%.3f spikesLoop=%.5f spikesCC=%.5f\n",
                        greyMode ? 1 : 0, diffLoop, diffCC, spikesLoop, spikesCC);
            if (!Require(diffLoop > 1.0f && diffCC > 1.0f,
                         "MIRROR metallic weapon geometry must visibly subdivide for Loop and Catmull-Clark") ||
                !Require(spikesLoop < 0.005f && spikesCC < 0.005f,
                         "MIRROR subdivided geometry must have no background spikes"))
            {
                return false;
            }
        }
        return true;
    }

    bool UploadOctahedron(uint64_t uid, uint32_t flags, float x, float y, float z,
                          float deformZ, uint64_t instancedKey = 0ull,
                          float radius = 1.25f, float uvOffset = 0.0f)
    {
        const MeshData oct = MakeOctahedron(radius, deformZ, uvOffset);
        return UploadMesh(uid, oct, flags, x, y, z, instancedKey);
    }

    bool RunWeightOffsetAndArenaGrowthTest(double &simTime, const float eye[3])
    {
        const MeshData cylMed = MakeCylinderMesh(16u, 8u, 0.55f, 0.65f, 0.0f);
        const MeshData cylBig = MakeCylinderMesh(32u, 12u, 0.55f, 0.65f, 0.1f);
        std::vector<uint8_t> imgRefOct;
        std::vector<uint8_t> imgWarm;
        std::vector<uint8_t> imgOffsetOct;

        if (!SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 0.0f, 0.0f) ||
            !CaptureScenario(simTime, eye, true,
                             [&]() {
                                 return UploadOctahedron(401ull,
                                                         QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                             QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                                         0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgRefOct) ||
            // Push multiple distinct stencil tables past 64 KB arena capacity to force growth + copyBuffer.
            !CaptureScenario(simTime, eye, true,
                             [&]() {
                                 return UploadMesh(402ull, cylMed,
                                                   QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                       QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                                   -1.0f, 0.0f, 0.0f) &&
                                        UploadMesh(403ull, cylMed,
                                                   QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                       QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT,
                                                   1.0f, 0.0f, 0.0f) &&
                                        UploadMesh(404ull, cylBig,
                                                   QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                       QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                                   0.0f, 0.8f, 0.0f);
                             },
                             imgWarm) ||
            // Same 3D octahedron with shifted UVs -> new tableId with stencilWeightOffset > 0.
            !CaptureScenario(simTime, eye, true,
                             [&]() {
                                 return UploadOctahedron(405ull,
                                                         QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                             QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                                         0.0f, 0.0f, 0.0f, 1.0f, 0ull, 1.25f, 0.17f);
                             },
                             imgOffsetOct))
        {
            return false;
        }

        const float diffOffsetOct = MeanAbsDiff(imgRefOct, imgOffsetOct, m_rbWidth, m_rbHeight, m_rbRowPitch);
        std::printf("SubdGPU weightOffset+growth diffOffsetOct=%.3f\n", diffOffsetOct);
        return Require(diffOffsetOct < 2.0f,
                       "Shifted-UV octahedron with non-zero weightOffset after arena growth must match ref");
    }

    bool CheckMultiSectionVariant(double &simTime, const float eye[3], bool greyMode,
                                  const MeshData &cyl, const std::vector<uint8_t> &baseImg,
                                  float baseLuma, uint32_t subdFlags, const char *label)
    {
        std::vector<uint8_t> img;
        const bool ok = CaptureScenario(
            simTime, eye, greyMode,
            [&]() {
                return UploadNonSubdBox(500ull, 0.0f, 0.0f, -0.35f) &&
                       UploadMesh(501ull, cyl, subdFlags, -1.05f, 0.0f, -0.15f) &&
                       UploadOctahedron(502ull, subdFlags, 1.05f, 0.0f, -0.15f, 1.0f, 0ull, 0.45f, 0.23f);
            },
            img);
        if (!ok)
        {
            return false;
        }
        float marginMean = 0.0f;
        float marginSpikes = 0.0f;
        ComputeMarginSpikeStats(baseImg, img, m_rbWidth, m_rbHeight, m_rbRowPitch,
                                marginMean, marginSpikes);
        const float interiorDiff = MeanAbsDiff(baseImg, img, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float luma = MeanLuma(img, m_rbWidth, m_rbHeight, m_rbRowPitch);
        std::printf("SubdGPU multi[%s] grey=%d diff=%.3f marginMean=%.3f spikeRatio=%.5f luma=%.2f\n",
                    label, greyMode ? 1 : 0, interiorDiff, marginMean, marginSpikes, luma);
        return Require(marginMean < 2.0f && marginSpikes < 0.005f, "Background margin must have no spikes") &&
               Require(interiorDiff > 0.2f, "Multi-section subdivision must visibly affect scene") &&
               Require(luma >= baseLuma * 0.6f && luma <= baseLuma * 1.5f,
                       "Multi-section luma must remain consistent");
    }

    bool RunMultiSectionAntiSpikeAndInstancedTest(double &simTime)
    {
        const float eye[3] = { 0.0f, -5.0f, 0.4f };
        const MeshData cyl = MakeCylinderMesh(12u, 6u, 0.45f, 0.45f, 0.05f);
        if (!SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 0.0f, 0.0f))
        {
            return false;
        }
        const struct Variant { uint32_t flags; const char *name; } variants[4] = {
            { QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT |
                  QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT, "LoopL1" },
            { QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT |
                  QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT, "LoopL2" },
            { QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT |
                  QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT, "CCL1" },
            { QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT |
                  QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT, "CCL2" },
        };
        for (bool greyMode : { false, true })
        {
            std::vector<uint8_t> baseImg;
            if (!CaptureScenario(simTime, eye, greyMode,
                                 [&]() {
                                     return UploadNonSubdBox(500ull, 0.0f, 0.0f, -0.35f) &&
                                            UploadMesh(501ull, cyl, 0u, -1.05f, 0.0f, -0.15f) &&
                                            UploadOctahedron(502ull, 0u, 1.05f, 0.0f, -0.15f, 1.0f, 0ull, 0.45f, 0.23f);
                                 },
                                 baseImg))
            {
                return false;
            }
            const float baseLuma = MeanLuma(baseImg, m_rbWidth, m_rbHeight, m_rbRowPitch);
            for (const Variant &v : variants)
            {
                if (!CheckMultiSectionVariant(simTime, eye, greyMode, cyl, baseImg, baseLuma, v.flags, v.name))
                {
                    return false;
                }
            }
        }

        // Moving multi-section frames + instanced mesh key variant toggle (OFF -> Loop L2 -> CC L2).
        const uint64_t sharedKey = 0xDEADBEEF1234ull;
        const uint32_t toggleFlags[3] = {
            0u,
            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT |
                QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT | QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT |
                QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT | QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
        };
        for (int f = 0; f < 4; ++f)
        {
            simTime += 1.0 / 60.0;
            const float moveEye[3] = { 0.15f * float(f) - 0.2f, -5.0f + 0.1f * float(f), 0.4f };
            const float dx = 0.08f * float(f);
            const uint32_t mFlags = (f % 2 == 0) ? variants[1].flags : variants[3].flags;
            if (!StepFrame(simTime, moveEye, (f == 2), [&]() {
                    return UploadNonSubdBox(500ull, dx, 0.0f, -0.35f) &&
                           UploadMesh(501ull, cyl, mFlags, -1.05f + dx, 0.0f, -0.15f) &&
                           UploadOctahedron(502ull, mFlags, 1.05f + dx, 0.0f, -0.15f, 1.0f, 0ull, 0.45f, 0.23f) &&
                           UploadOctahedron(503ull, toggleFlags[f % 3], 0.0f, 1.2f, -0.15f, 1.0f, sharedKey, 0.35f);
                }))
            {
                return false;
            }
        }
        return true;
    }

    bool UploadNonSubdBox(uint64_t uid, float x, float y, float z)
    {
        const MeshData box = MakeOctahedron(0.45f, 1.0f);
        QrGeometryUploadInfo g = {};
        g.uniqueID = uid;
        g.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = uint32_t(box.verts.size());
        g.pVertices = box.verts.data();
        g.indexCount = uint32_t(box.indices.size());
        g.pIndices = box.indices.data();
        g.layerColors[0] = { 0.85f, 0.55f, 0.25f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = m_floorMat;
        g.defaultRoughness = 0.7f;
        g.transform = MakeTranslation(x, y, z);
        return CheckQr(qrUploadGeometry(m_instance, &g), "qrUploadGeometry non-subd box");
    }

    bool UploadSubdOverlay()
    {
        const MeshData m = MakeOctahedron(0.35f, 1.0f);
        QrRasterizedGeometryUploadInfo r = {};
        r.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        r.vertexCount = uint32_t(m.verts.size());
        r.pVertices = m.verts.data();
        r.indexCount = uint32_t(m.indices.size());
        r.pIndices = m.indices.data();
        r.transform = MakeTranslation(-2.2f, 0.4f, 0.2f);
        r.color = { 0.9f, 0.9f, 1.0f, 1.0f };
        r.material = m_checkerMat;
        r.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                          QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE |
                          QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE;
        return CheckQr(qrUploadRasterizedGeometry(m_instance, &r, nullptr, nullptr),
                       "qrUploadRasterizedGeometry subd overlay");
    }

    bool SetSubd(bool enabled, QrSubdivisionScheme scheme, uint32_t level,
                 float lodNear, float lodFar)
    {
        QrSubdivisionParams p = {};
        p.enabled = enabled ? QR_TRUE : QR_FALSE;
        p.scheme = scheme;
        p.maxLevel = level;
        p.creaseAngleDeg = 45.0f;
        p.phongStrength = 0.35f;
        p.bakedNormalBasis = QR_TRUE;
        p.lodLevel2Distance = lodNear;
        p.lodLevel1Distance = lodFar;
        return CheckQr(qrSetSubdivisionParams(m_instance, &p), "qrSetSubdivisionParams");
    }

    bool RunAll()
    {
        double simTime = 0.0;
        const float eye[3] = { 0.0f, -4.2f, 1.1f };
        std::vector<uint8_t> imgCoarse;
        std::vector<uint8_t> imgDisabled;
        std::vector<uint8_t> imgLoop;
        std::vector<uint8_t> imgCC;
        std::vector<uint8_t> imgGreyCoarse;
        std::vector<uint8_t> imgGreyLoop;
        std::vector<uint8_t> imgGreyCC;

        // 1) Textured + normal map (baked normal basis enabled).
        if (!SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 8.0f, 22.0f) ||
            !CaptureScenario(simTime, eye, false,
                             [&]() { return UploadOctahedron(101ull, 0u, 0.0f, 0.0f, 0.0f, 1.0f); },
                             imgCoarse) ||
            !SetSubd(false, QR_SUBDIVISION_SCHEME_LOOP, 2u, 8.0f, 22.0f) ||
            !CaptureScenario(simTime, eye, false,
                             [&]() {
                                 return UploadOctahedron(
                                     101ull,
                                     QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
                                     0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgDisabled) ||
            !SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 8.0f, 22.0f) ||
            !CaptureScenario(simTime, eye, false,
                             [&]() {
                                 return UploadOctahedron(
                                     101ull,
                                     QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
                                     0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgLoop) ||
            !CaptureScenario(simTime, eye, false,
                             [&]() {
                                 return UploadOctahedron(
                                     101ull,
                                     QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
                                     0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgCC))
        {
            return false;
        }

        // 2) Isolated untextured lighting mode (noTextures / grey mode).
        if (!CaptureScenario(simTime, eye, true,
                             [&]() { return UploadOctahedron(101ull, 0u, 0.0f, 0.0f, 0.0f, 1.0f); },
                             imgGreyCoarse) ||
            !CaptureScenario(simTime, eye, true,
                             [&]() {
                                 return UploadOctahedron(
                                     101ull,
                                     QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                     0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgGreyLoop) ||
            !CaptureScenario(simTime, eye, true,
                             [&]() {
                                 return UploadOctahedron(
                                     101ull,
                                     QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                         QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT,
                                     0.0f, 0.0f, 0.0f, 1.0f);
                             },
                             imgGreyCC))
        {
            return false;
        }

        const float lumaCoarse = MeanLuma(imgCoarse, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float diffDisabled = MeanAbsDiff(imgCoarse, imgDisabled, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float diffLoop = MeanAbsDiff(imgCoarse, imgLoop, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float diffCC = MeanAbsDiff(imgCoarse, imgCC, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float diffGreyLoop = MeanAbsDiff(imgGreyCoarse, imgGreyLoop, m_rbWidth, m_rbHeight, m_rbRowPitch);
        const float diffGreyCC = MeanAbsDiff(imgGreyCoarse, imgGreyCC, m_rbWidth, m_rbHeight, m_rbRowPitch);
        std::printf(
            "SubdGPU luma=%.2f diffDisabled=%.3f diffLoop=%.3f diffCC=%.3f greyLoop=%.3f greyCC=%.3f\n",
            lumaCoarse, diffDisabled, diffLoop, diffCC, diffGreyLoop, diffGreyCC);

        if (!Require(lumaCoarse > 1.0f, "Rendered image must be non-black") ||
            !Require(diffDisabled < 1.0f, "Disabled subdivision must match unflagged render") ||
            !Require(diffLoop > 1.5f, "Loop subdivision must visibly change silhouette/shading") ||
            !Require(diffCC > 1.5f, "Catmull-Clark subdivision must visibly change silhouette/shading") ||
            !Require(diffGreyLoop > 1.5f, "Untextured Loop render must visibly change silhouette/shading") ||
            !Require(diffGreyCC > 1.5f, "Untextured Catmull-Clark render must visibly change silhouette/shading"))
        {
            return false;
        }

        // 3) Animated motion + mixed non-subd box + instanced subd prop + LOD L2->L1->L0 + raster subd overlay.
        if (!SetSubd(true, QR_SUBDIVISION_SCHEME_LOOP, 2u, 5.0f, 12.0f))
        {
            return false;
        }
        const float camDists[6] = { -3.5f, -4.5f, -7.5f, -15.0f, -14.5f, -3.5f };
        for (int f = 0; f < 6; ++f)
        {
            simTime += 1.0 / 60.0;
            const float animEye[3] = { 0.0f, camDists[f], 1.2f };
            const float deform = 1.0f + 0.15f * std::sin(float(f) * 0.7f);
            const uint32_t schemeBit = (f % 2 == 0)
                                           ? QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT
                                           : QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT;
            if (!StepFrame(simTime, animEye, (f == 3), [&]() {
                    return UploadOctahedron(101ull,
                                            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT | schemeBit |
                                                QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT,
                                            -0.6f + 0.25f * float(f), 0.0f, 0.0f, deform) &&
                           UploadNonSubdBox(202ull, 2.0f, 0.2f * float(f), 0.0f) &&
                           UploadOctahedron(303ull,
                                            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                            -2.0f, 1.5f, 0.0f, 1.0f, 0xCAFEBABE0001ull) &&
                           UploadOctahedron(304ull,
                                            QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT |
                                                QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT,
                                            2.2f, 1.5f, 0.0f, 1.0f, 0xCAFEBABE0001ull) &&
                           UploadSubdOverlay();
                }))
            {
                return false;
            }
        }

        if (!RunWeightOffsetAndArenaGrowthTest(simTime, eye) ||
            !RunMultiSectionAntiSpikeAndInstancedTest(simTime) ||
            !RunMetallicMirrorPassThroughTest(simTime, eye))
        {
            return false;
        }

        return Require(g_validationErrors.load(std::memory_order_relaxed) == 0u,
                       "Expected 0 Vulkan validation errors");
    }

private:
    std::string m_shaderDir;
    const char *m_configPath = nullptr;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_checkerMat = QR_NO_MATERIAL;
    QrMaterial m_floorMat = QR_NO_MATERIAL;
    uint32_t m_rbWidth = 0u;
    uint32_t m_rbHeight = 0u;
    uint32_t m_rbRowPitch = 0u;
    uint64_t m_bufferSize = 0u;
    std::vector<uint8_t> m_readbackBuf;
};

} // namespace

int main(int argc, char **argv)
{
    qray::test::ScopedVulkanValidationConfig validationCfg("subdivision_gpu_smoke");
    std::printf("Vulkan validation config: %s\n", validationCfg.IsActive() ? "active" : "unavailable");
    const std::string shaderDir = (argc > 1 && argv[1] != nullptr) ? std::string(argv[1]) : std::string("Build");
    SubdivisionGpuHarness harness(shaderDir, validationCfg.ConfigPath());
    if (!harness.Init() || !harness.RunAll())
    {
        return 1;
    }
    std::printf("SubdivisionGpuSmoke PASSED\n");
    return 0;
}
