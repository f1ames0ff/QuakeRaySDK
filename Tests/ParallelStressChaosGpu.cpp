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

#include "Tests/VulkanValidationConfig.h"
#include "qray/qray.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <condition_variable>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <mutex>
#include <random>
#include <string>
#include <thread>
#include <vector>

#ifdef _WIN32
#define WIN32_LEAN_AND_MEAN
#include <windows.h>
#else
#include <X11/Xlib.h>
#undef None
#undef Bool
#undef True
#undef False
#undef Status
#undef Success
#undef Always
#undef Convex
#undef Complex
#undef TileShape
#endif

namespace
{

constexpr uint32_t kDefaultWidth = 480u;
constexpr uint32_t kDefaultHeight = 270u;
constexpr uint32_t kBlueNoiseSize = 128u;
constexpr uint32_t kBlueNoiseLayers = 128u;
constexpr uint64_t kDynamicUidBase = 0x4000000000000000ull;

struct CliOptions
{
    std::string shaderDir;
    std::string scenario = "all";
    std::string mode = "both";
    double soakSeconds = 0.0;
    uint32_t seed = 0x5A17C0DEu;
    uint32_t workers = 4u;
};

struct FrameToggleState
{
    bool lightShafts = false;
    bool smoke = false;
    bool gpuParticles = false;
    bool decals = false;
    bool restir = false;
    bool froxels = false;
    bool finalGather = false;
    bool ssdo = false;
    bool lightGrid = false;
    bool lightVolume = false;
    bool radianceCache = false;
    bool asyncCompute = true;
    bool renderUiOnly = false;
    bool fsr3 = false;
    bool denoiserEnabled = true;
    bool albedoWhite = false;
    uint32_t cloudsQuality = 1u;
    uint32_t lightShaftsResolution = 1u;
    uint32_t finalGatherQuality = 0u;
    uint32_t localLightVolumeCount = 0u;
    std::array<QrLightVolumeLocal, QR_LIGHT_VOLUME_MAX_LOCAL> localLightVolumes = {};
    float cameraTeleportOffset = 0.0f;
    QrSkyType skyType = QR_SKY_TYPE_PROCEDURAL;
    QrCubemap skyCubemap = QR_EMPTY_CUBEMAP;
    QrRenderResolutionMode resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
    float lightStyleScale = 1.0f;
    uint32_t distCount = 0u;
    std::array<QrDistortionPrimitive, 64> distPrims = {};
    uint32_t screenDropCount = 0u;
    std::array<QrScreenLiquidDrop, QR_MAX_SCREEN_LIQUID_DROPS> screenDrops = {};
};

bool CheckQr(QrResult result, const char *what)
{
    if (result == QR_SUCCESS)
    {
        return true;
    }
    std::fprintf(stderr, "FAIL: %s -> %d (%s)\n", what, int(result), qrGetResultDescription(result));
    return false;
}

class ScopedEnvVar
{
public:
    ScopedEnvVar(const char *name, const char *value) : m_name(name)
    {
        const char *old = std::getenv(name);
        if (old != nullptr)
        {
            m_hadPrevious = true;
            m_previous = old;
        }
        Set(value);
    }

    ~ScopedEnvVar()
    {
        if (m_hadPrevious)
        {
            Set(m_previous.c_str());
        }
        else
        {
            Unset();
        }
    }

    ScopedEnvVar(const ScopedEnvVar &) = delete;
    ScopedEnvVar &operator=(const ScopedEnvVar &) = delete;

private:
    void Set(const char *val)
    {
#ifdef _WIN32
        _putenv_s(m_name.c_str(), val != nullptr ? val : "");
#else
        if (val != nullptr)
        {
            setenv(m_name.c_str(), val, 1);
        }
        else
        {
            unsetenv(m_name.c_str());
        }
#endif
    }

    void Unset()
    {
#ifdef _WIN32
        _putenv_s(m_name.c_str(), "");
#else
        unsetenv(m_name.c_str());
#endif
    }

    std::string m_name;
    std::string m_previous;
    bool m_hadPrevious = false;
};

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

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
    for (size_t i = 0u; i < size; ++i)
    {
        state ^= data[i];
        for (int b = 0; b < 8; ++b)
        {
            state = (state >> 1u) ^ ((state & 1u) ? 0xEDB88320u : 0u);
        }
    }
    return state ^ 0xFFFFFFFFu;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t size)
{
    uint32_t a = 1u;
    uint32_t b = 0u;
    for (size_t i = 0u; i < size; ++i)
    {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }
    return (b << 16u) | a;
}

std::vector<uint8_t> SynthesizeBlueNoisePng()
{
    const uint32_t height = kBlueNoiseSize * kBlueNoiseLayers;
    const uint32_t rowBytes = kBlueNoiseSize * 4u;
    std::vector<uint8_t> raw;
    raw.reserve(size_t(height) * (size_t(rowBytes) + 1u));

    for (uint32_t layer = 0u; layer < kBlueNoiseLayers; ++layer)
    {
        for (uint32_t y = 0u; y < kBlueNoiseSize; ++y)
        {
            raw.push_back(0u);
            for (uint32_t x = 0u; x < kBlueNoiseSize; ++x)
            {
                uint32_t h = (x * 73856093u) ^ (y * 19349663u) ^ (layer * 83492791u);
                h ^= h >> 13u;
                h *= 0x5bd1e995u;
                raw.push_back(uint8_t(h & 0xFFu));
                raw.push_back(uint8_t((h >> 8u) & 0xFFu));
                raw.push_back(uint8_t((h >> 16u) & 0xFFu));
                raw.push_back(uint8_t((h >> 24u) & 0xFFu));
            }
        }
    }

    std::vector<uint8_t> z = { 0x78u, 0x01u };
    size_t offset = 0u;
    while (offset < raw.size())
    {
        const size_t blockLen = std::min<size_t>(65535u, raw.size() - offset);
        z.push_back((offset + blockLen) == raw.size() ? 0x01u : 0x00u);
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

    auto writeChunk = [](std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t size) {
        AppendBe32(out, uint32_t(size));
        const size_t typeOff = out.size();
        out.insert(out.end(), type, type + 4u);
        if (size > 0u)
        {
            out.insert(out.end(), data, data + size);
        }
        AppendBe32(out, UpdateCrc32(out.data() + typeOff, 4u + size));
    };

    std::vector<uint8_t> png = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> ihdr;
    AppendBe32(ihdr, kBlueNoiseSize);
    AppendBe32(ihdr, height);
    ihdr.insert(ihdr.end(), { 8u, 6u, 0u, 0u, 0u });
    writeChunk(png, "IHDR", ihdr.data(), ihdr.size());
    writeChunk(png, "IDAT", z.data(), z.size());
    writeChunk(png, "IEND", nullptr, 0u);
    return png;
}

bool TryLoadRegularFile(const char *path, const void **data, uint32_t *size, void **fileHandle)
{
    std::error_code ec;
    const std::filesystem::path fsPath(path);
    if (!std::filesystem::is_regular_file(fsPath, ec))
    {
        return false;
    }

    std::ifstream file(fsPath, std::ios::binary | std::ios::ate);
    if (!file)
    {
        return false;
    }

    const std::streamsize length = file.tellg();
    if (length <= 0)
    {
        return false;
    }

    auto *blob = new FileBlob();
    blob->bytes.resize(size_t(length));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(blob->bytes.data()), length);
    if (!file)
    {
        delete blob;
        return false;
    }

    *data = blob->bytes.data();
    *size = uint32_t(blob->bytes.size());
    *fileHandle = blob;
    return true;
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

    if (TryLoadRegularFile(path, data, size, fileHandle))
    {
        return;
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
    uint32_t width = kDefaultWidth;
    uint32_t height = kDefaultHeight;

    TestWindow() = default;
    ~TestWindow() { Destroy(); }
    TestWindow(const TestWindow &) = delete;
    TestWindow &operator=(const TestWindow &) = delete;

    bool Create(uint32_t w, uint32_t h, bool overrideRedirect = true)
    {
        width = w;
        height = h;
#ifdef _WIN32
        (void)overrideRedirect;
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayChaosStressGpu";
        RegisterClassExW(&wc);
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Chaos Stress",
                                 WS_OVERLAPPEDWINDOW, 0, 0, int(w), int(h),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        if (handle == nullptr)
        {
            return false;
        }
        ShowWindow(handle, SW_SHOWNOACTIVATE);
        SetWindowPos(handle, nullptr, -32000, -32000, int(w), int(h), SWP_NOZORDER | SWP_NOACTIVATE);
        return true;
#else
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            std::fprintf(stderr, "FAIL: XOpenDisplay failed\n");
            return false;
        }
        XSetWindowAttributes attrs = {};
        attrs.override_redirect = overrideRedirect ? 1 : 0;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, w, h,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attrs);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay Chaos Stress");
        XMapWindow(display, handle);
        XSync(display, 0);
        return true;
#endif
    }

    void SetMapped(bool mapped)
    {
#ifdef _WIN32
        if (handle != nullptr)
        {
            ShowWindow(handle, mapped ? SW_RESTORE : SW_MINIMIZE);
        }
#else
        if (display != nullptr && handle != 0)
        {
            if (mapped)
            {
                XMapWindow(display, handle);
            }
            else
            {
                XUnmapWindow(display, handle);
            }
            XSync(display, 0);
        }
#endif
    }

    void Iconify()
    {
#ifdef _WIN32
        SetMapped(false);
#else
        if (display != nullptr && handle != 0)
        {
            XIconifyWindow(display, handle, DefaultScreen(display));
            XSync(display, 0);
        }
#endif
    }

    void ResizeRaw(uint32_t w, uint32_t h)
    {
        width = w;
        height = h;
#ifdef _WIN32
        if (handle != nullptr && w > 0u && h > 0u)
        {
            SetWindowPos(handle, nullptr, -32000, -32000, int(w), int(h), SWP_NOZORDER | SWP_NOACTIVATE);
        }
#else
        if (display != nullptr && handle != 0 && w > 0u && h > 0u)
        {
            XResizeWindow(display, handle, w, h);
            XSync(display, 0);
        }
#endif
    }

    void Resize(uint32_t w, uint32_t h)
    {
        if (w == 0u || h == 0u)
        {
            return;
        }
        width = (w % 2u == 0u) ? w : (w + 1u);
        height = h;
#ifdef _WIN32
        if (handle != nullptr)
        {
            SetWindowPos(handle, nullptr, -32000, -32000, int(width), int(height), SWP_NOZORDER | SWP_NOACTIVATE);
        }
#else
        if (display != nullptr && handle != 0)
        {
            XResizeWindow(display, handle, width, height);
            XSync(display, 0);
        }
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

class BarrierGate
{
public:
    explicit BarrierGate(uint32_t count) : m_threshold(count), m_remaining(count) {}

    void Wait()
    {
        std::unique_lock<std::mutex> lock(m_mutex);
        const uint32_t gen = m_gen;
        if (--m_remaining == 0u)
        {
            m_gen++;
            m_remaining = m_threshold;
            m_cv.notify_all();
        }
        else
        {
            m_cv.wait(lock, [this, gen]() { return m_gen != gen; });
        }
    }

private:
    std::mutex m_mutex;
    std::condition_variable m_cv;
    uint32_t m_threshold = 0u;
    uint32_t m_remaining = 0u;
    uint32_t m_gen = 0u;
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

void MulMat4(const float a[16], const float b[16], float out[16])
{
    for (int col = 0; col < 4; ++col)
    {
        for (int row = 0; row < 4; ++row)
        {
            float sum = 0.0f;
            for (int k = 0; k < 4; ++k)
            {
                sum += a[k * 4 + row] * b[col * 4 + k];
            }
            out[col * 4 + row] = sum;
        }
    }
}

void BuildPerspectiveZeroToOne(float fovYRadians, float aspect, float zNear, float zFar, float outProj[16])
{
    std::memset(outProj, 0, sizeof(float) * 16u);
    const float f = 1.0f / std::tan(fovYRadians * 0.5f);
    outProj[0] = f / std::max(aspect, 0.1f);
    outProj[5] = -f;
    outProj[10] = zFar / (zNear - zFar);
    outProj[11] = -1.0f;
    outProj[14] = (zNear * zFar) / (zNear - zFar);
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

QrTransform MakeScaleTranslateTransform(float sx, float sy, float sz, float tx, float ty, float tz)
{
    QrTransform t = {};
    t.matrix[0][0] = sx;
    t.matrix[1][1] = sy;
    t.matrix[2][2] = sz;
    t.matrix[0][3] = tx;
    t.matrix[1][3] = ty;
    t.matrix[2][3] = tz;
    return t;
}

QrVertex MakeVertex(const std::array<float, 3> &pos, const std::array<float, 3> &normal, float u, float v)
{
    QrVertex vert = {};
    vert.position[0] = pos[0];
    vert.position[1] = pos[1];
    vert.position[2] = pos[2];
    vert.normal[0] = normal[0];
    vert.normal[1] = normal[1];
    vert.normal[2] = normal[2];
    vert.texCoord[0] = u;
    vert.texCoord[1] = v;
    vert.packedColor = 0xFFFFFFFFu;
    return vert;
}

void MakeTriangleMesh(std::array<QrVertex, 3> &verts, std::array<uint32_t, 3> &indices, float scale)
{
    const std::array<float, 3> n = { 0.0f, 0.0f, 1.0f };
    verts[0] = MakeVertex({ 0.0f, 0.0f, 0.0f }, n, 0.0f, 0.0f);
    verts[1] = MakeVertex({ scale, 0.0f, 0.0f }, n, 1.0f, 0.0f);
    verts[2] = MakeVertex({ 0.0f, scale, 0.25f * scale }, n, 0.0f, 1.0f);
    indices = { 0u, 1u, 2u };
}

void MakeMultiTriangleMesh(uint32_t triCount, float scale,
                           std::vector<QrVertex> &verts, std::vector<uint32_t> &indices)
{
    const uint32_t count = std::max(1u, triCount);
    verts.resize(size_t(count) * 3u);
    indices.resize(size_t(count) * 3u);
    const std::array<float, 3> n = { 0.0f, 0.0f, 1.0f };
    for (uint32_t t = 0u; t < count; ++t)
    {
        const uint32_t row = t / 4u;
        const float ox = float(t % 4u) * scale * 0.4f;
        const float oz = float(row) * scale * 0.4f;
        const uint32_t base = t * 3u;
        verts[base + 0u] = MakeVertex({ ox, 0.0f, oz }, n, 0.0f, 0.0f);
        verts[base + 1u] = MakeVertex({ ox + scale, 0.0f, oz }, n, 1.0f, 0.0f);
        verts[base + 2u] = MakeVertex({ ox, scale, oz + 0.25f * scale }, n, 0.0f, 1.0f);
        indices[base + 0u] = base + 0u;
        indices[base + 1u] = base + 1u;
        indices[base + 2u] = base + 2u;
    }
}

class ChaosGpuRunner
{
public:
    ChaosGpuRunner(std::string shaderDir, bool parallelEnabled, uint32_t workers, uint32_t seed,
                   const char *validationConfigPath)
        : m_shaderDir(std::move(shaderDir)),
          m_parallelEnabled(parallelEnabled),
          m_workers(std::max(1u, workers)),
          m_seed(seed),
          m_validationConfigPath(validationConfigPath)
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
        ResetDiagnostics();
    }

    ~ChaosGpuRunner() { Cleanup(); }
    ChaosGpuRunner(const ChaosGpuRunner &) = delete;
    ChaosGpuRunner &operator=(const ChaosGpuRunner &) = delete;

    bool Init(bool overrideRedirect = true)
    {
        if (!m_window.Create(kDefaultWidth, kDefaultHeight, overrideRedirect))
        {
            return false;
        }
        ScopedEnvVar parallelEnv("QRAY_PARALLEL_CMD_RECORD", m_parallelEnabled ? "1" : "0");

#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surface = { m_window.display, m_window.handle };
#endif

        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay Chaos Stress";
        info.pAppGUID = "e4816f18-9942-46c7-b6f4-174896f2d801";
        info.pConfigPath = m_validationConfigPath;
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pfnPrint = PrintMessage;
        info.pUserPrintData = this;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = "BlueNoise_LDR_RGBA_128.png";
        info.primaryRaysMaxAlbedoLayers = 1u;
        info.indirectIlluminationMaxAlbedoLayers = 1u;
        info.rayCullBackFacingTriangles = QR_TRUE;
        info.allowGeometryWithSkyFlag = QR_TRUE;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = QR_TRUE;
        info.rasterizedSkyCubemapSize = 64u;
        info.maxTextureCount = 2048u;
        info.textureSamplerForceMinificationFilterLinear = QR_TRUE;
        info.textureSamplerForceNormalMapFilterLinear = QR_TRUE;
        info.originalAlbedoAlphaTextureIsSRGB = QR_TRUE;
        info.overridenAlbedoAlphaTextureIsSRGB = QR_TRUE;
        info.maxGpuParticleCount = 262144u;

        m_printLogs = true;
        if (!CheckQr(qrCreateInstance(&info, &m_instance), "qrCreateInstance"))
        {
            m_printLogs = false;
            return false;
        }
        m_printLogs = false;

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

        return CreateBaseMaterials() && UploadBaseStaticWorld(true);
    }

    bool StartFrameOnly()
    {
        if (qrIsSuspended(m_instance) == QR_TRUE)
        {
            return true;
        }
        QrStartFrameInfo start = {};
        start.presentMode = m_presentMode;
        start.maxFrameLatency = (m_presentMode == QR_PRESENT_MODE_VSYNC) ? 1u : 0u;
        start.hasFocus = QR_TRUE;
        QrResult res = qrStartFrame(m_instance, &start);
        if (res == QR_FEATURE_UNAVAILABLE && m_presentMode != QR_PRESENT_MODE_VSYNC)
        {
            m_presentMode = QR_PRESENT_MODE_VSYNC;
            start.presentMode = m_presentMode;
            start.maxFrameLatency = 1u;
            res = qrStartFrame(m_instance, &start);
        }
        return CheckQr(res, "qrStartFrame");
    }

    bool AcquireFrameOnly()
    {
        if (qrIsSuspended(m_instance) == QR_TRUE)
        {
            return true;
        }
        return CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame");
    }

    bool BeginFrame()
    {
        return StartFrameOnly() && AcquireFrameOnly();
    }

    bool DrawFrame(uint32_t frameIdx, const FrameToggleState &cfg)
    {
        return DrawFrameRaw(frameIdx, cfg) == QR_SUCCESS;
    }

    static QrDrawFrameSkyParams BuildChaosSkyParams(const FrameToggleState &cfg)
    {
        QrDrawFrameSkyParams sky = {};
        sky.skyType = cfg.skyType;
        sky.skyColorDefault = { 0.25f, 0.45f, 0.75f };
        sky.skyColorMultiplier = 1.0f;
        sky.skyColorSaturation = 1.0f;
        sky.sunDiscColor = { 1.0f, 0.92f, 0.8f };
        sky.sunDiscSize = 0.8f;
        sky.skyLightMultiplier = 1.0f;
        sky.skyNee = QR_TRUE;
        sky.skyCubemap = cfg.skyCubemap;
        sky.godRaysEnabled = QR_TRUE;
        sky.godRaysIntensity = 0.5f;
        sky.godRaysQuality = 1u;
        float *clouds = &sky.skyCubemapRotationTransform.matrix[0][0];
        if (cfg.skyType == QR_SKY_TYPE_CUBEMAP)
        {
            clouds[0] = 1.0f; clouds[4] = 1.0f; clouds[8] = 1.0f;
        }
        else
        {
            clouds[0] = 1.0f; clouds[1] = 1.0f; clouds[2] = 1.0f;
            clouds[3] = 0.55f; clouds[4] = 0.6f; clouds[5] = 0.02f;
            clouds[6] = 1.0f; clouds[7] = 1200.0f; clouds[8] = 400.0f;
        }
        sky.skyCloudsQuality = std::min(cfg.cloudsQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY));
        sky.lightShaftsEnabled = cfg.lightShafts ? QR_TRUE : QR_FALSE;
        sky.lightShaftsIntensity = 0.8f;
        sky.lightShaftsResolution = cfg.lightShaftsResolution;
        sky.lightShaftsDensity = 0.04f;
        sky.lightShaftsAlbedo = 0.75f;
        sky.lightShaftsLocalFogScale = 1.0f;
        sky.lightShaftsTemporal = QR_TRUE;
        sky.lightShaftsSun = QR_TRUE;
        return sky;
    }

    static QrDrawFrameTexturesParams BuildChaosTexturesParams(const FrameToggleState &cfg)
    {
        QrDrawFrameTexturesParams tex = {};
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.emissionMapBoost = 1.0f;
        tex.emissionMaxScreenColor = 4.0f;
        tex.minRoughness = 0.05f;
        for (float &s : tex.lightStyleScales)
        {
            s = cfg.lightStyleScale;
        }
        return tex;
    }

    static QrDrawFrameTonemappingParams BuildChaosTonemapParams()
    {
        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 4.0f;
        tm.tonemapPower = 1.0f;
        tm.highlightDesaturation = 0.1f;
        tm.chromaPreservation = 0.8f;
        tm.exposureSpeedUp = 1.0f;
        tm.exposureSpeedDown = 1.0f;
        tm.exposureHighPercentile = 100.0f;
        tm.minAdaptedLuminance = 0.18f;
        tm.maxAdaptedLuminance = 0.18f;
        tm.tonemapType = QR_TONEMAP_MODE_AGX;
        return tm;
    }

    static QrDrawFrameIlluminationParams BuildChaosIllumParams(const FrameToggleState &cfg)
    {
        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.maxBounceShadows = 1u;
        illum.enableSecondBounceForIndirect = QR_TRUE;
        illum.cellWorldSize = 2.0f;
        illum.directDiffuseSensitivityToChange = 0.5f;
        illum.indirectDiffuseSensitivityToChange = 0.5f;
        illum.specularSensitivityToChange = 0.5f;
        illum.q2DepthGradMode = 1u;
        illum.neeLightSamples = 1u;
        illum.restirEnabled = cfg.restir ? 1u : 0u;
        illum.restirCandidates = 8u;
        illum.giBounceRays = 1.0f;
        illum.denoiserEnabled = cfg.denoiserEnabled ? QR_TRUE : QR_FALSE;
        illum.lightGridEnabled = cfg.lightGrid ? 1u : 0u;
        illum.lightVolumeEnabled = cfg.lightVolume ? 1u : 0u;
        illum.lightVolumeWeight = 0.25f;
        illum.lightVolumeRays = 16u;
        illum.lightVolumeLocalCount = std::min<uint32_t>(cfg.localLightVolumeCount, QR_LIGHT_VOLUME_MAX_LOCAL);
        for (uint32_t lv = 0u; lv < illum.lightVolumeLocalCount; ++lv)
        {
            illum.lightVolumeLocal[lv] = cfg.localLightVolumes[lv];
        }
        illum.radianceCacheEnabled = cfg.radianceCache ? 1u : 0u;
        illum.radianceCacheCellSize = 0.25f;
        illum.radianceCacheLodDistance = 25.6f;
        illum.radianceCacheAge = 30.0f;
        illum.radianceCacheSplitEnabled = 1u;
        illum.transparencyFroxelEnabled = cfg.froxels ? 1u : 0u;
        illum.transparencyFroxelQuality = 1u;
        illum.transparencyFroxelBlend = 1.0f;
        illum.finalGatherEnabled = cfg.finalGather ? 1u : 0u;
        illum.finalGatherQuality = cfg.finalGatherQuality;
        illum.ssdoEnabled = cfg.ssdo ? 1u : 0u;
        illum.ssdoStrength = 1.0f;
        illum.ssdoRadius = 0.45f;
        illum.asyncComputeEnabled = cfg.asyncCompute ? 1u : 0u;
        return illum;
    }

    static QrPostEffectsScreenDropsParams BuildChaosScreenDropsParams(const FrameToggleState &cfg)
    {
        QrPostEffectsScreenDropsParams drops = {};
        if (cfg.screenDropCount > 0u)
        {
            drops.isActive = QR_TRUE;
            drops.bloodIntensity = 1.0f;
            drops.acidIntensity = 1.0f;
            drops.bloodTint = { 0.7f, 0.05f, 0.05f };
            drops.acidTint = { 0.1f, 0.8f, 0.1f };
            drops.dropCount = std::min<uint32_t>(cfg.screenDropCount, QR_MAX_SCREEN_LIQUID_DROPS);
            for (uint32_t i = 0u; i < drops.dropCount; ++i)
            {
                drops.drops[i] = cfg.screenDrops[i];
            }
        }
        return drops;
    }

    QrResult DrawFrameRaw(uint32_t frameIdx, const FrameToggleState &cfg)
    {
        if (qrIsSuspended(m_instance) == QR_TRUE)
        {
            return QR_SUCCESS;
        }
        const float t = float(frameIdx) * 0.08f;
        const float eye[3] = {
            -1.8f + cfg.cameraTeleportOffset + std::sin(t * 0.3f) * 0.4f,
            -0.8f + std::cos(t * 0.5f) * 0.4f,
            2.0f
        };
        const float target[3] = { 5.0f + cfg.cameraTeleportOffset, 0.2f + std::sin(t * 0.7f) * 0.4f, 1.2f };
        float view[16] = {};
        LookAtRhZUp(eye, target, view);

        if (cfg.distCount > 0u)
        {
            const QrResult dr = qrUploadDistortions(m_instance, cfg.distCount, cfg.distPrims.data());
            if (dr != QR_SUCCESS)
            {
                CheckQr(dr, "qrUploadDistortions");
                return dr;
            }
        }

        const uint32_t w = (m_window.width % 2u == 0u) ? m_window.width : (m_window.width - 1u);
        const uint32_t h = std::max(64u, m_window.height);

        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = cfg.fsr3 ? QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3 : QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = cfg.resolutionMode;
        res.customRenderSize = { std::max(2u, w), h };

        QrDrawFrameSkyParams sky = BuildChaosSkyParams(cfg);
        QrDrawFrameTexturesParams tex = BuildChaosTexturesParams(cfg);
        QrDrawFrameTonemappingParams tm = BuildChaosTonemapParams();
        QrDrawFrameBloomParams bloom = {};
        bloom.bloomIntensity = 0.0f;
        bloom.inputThreshold = 1.0f;
        bloom.bloomEmissionMultiplier = 1.0f;

        QrDrawFrameReflectRefractParams refl = {};
        refl.maxReflectRefractDepth = 1u;
        refl.indexOfRefractionGlass = 1.5f;
        refl.indexOfRefractionWater = 1.33f;
        refl.waterWaveSpeed = 0.6f;
        refl.waterWaveNormalStrength = 1.0f;
        refl.waterWaveTextureDerivativesMultiplier = 1.0f;
        refl.waterTextureAreaScale = 2.0f;
        refl.waterColor = { 0.4f, 0.7f, 0.8f };
        refl.acidColor = { 0.2f, 0.8f, 0.2f };

        QrDrawFrameIlluminationParams illum = BuildChaosIllumParams(cfg);
        QrDrawFrameDebugParams debugParams = {};
        if (cfg.albedoWhite)
        {
            debugParams.drawFlags = QR_DEBUG_DRAW_ALBEDO_WHITE_BIT;
        }
        QrPostEffectsScreenDropsParams drops = BuildChaosScreenDropsParams(cfg);

        QrDrawFrameInfo draw = {};
        std::memcpy(draw.view, view, sizeof(view));
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 200.0f;
        draw.rayLength = 200.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT |
                                QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = 1.0 + double(frameIdx) * 0.016;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTexturesParams = &tex;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pReflectRefractParams = &refl;
        draw.pIlluminationParams = &illum;
        draw.pDebugParams = cfg.albedoWhite ? &debugParams : nullptr;
        draw.renderUiOnly = cfg.renderUiOnly ? QR_TRUE : QR_FALSE;
        draw.enableCpuProfiling = QR_TRUE;
        if (cfg.screenDropCount > 0u)
        {
            draw.postEffectParams.pScreenDrops = &drops;
        }

        const QrResult resDraw = qrDrawFrame(m_instance, &draw);
        if (resDraw != QR_SUCCESS)
        {
            CheckQr(resDraw, "qrDrawFrame");
        }
        return resDraw;
    }

    bool ValidateReadbackPixels(uint32_t w, uint32_t h, uint32_t pitch) const
    {
        if (w == 0u || h == 0u || m_readbackBuffer.size() < size_t(h) * pitch)
        {
            std::fprintf(stderr, "FAIL: invalid readback buffer dimensions %ux%u (pitch=%u, size=%zu)\n",
                         w, h, pitch, m_readbackBuffer.size());
            return false;
        }
        uint64_t nonBlack = 0u;
        uint64_t sumRgb = 0u;
        for (uint32_t y = 0u; y < h; ++y)
        {
            const uint8_t *row = m_readbackBuffer.data() + size_t(y) * pitch;
            for (uint32_t x = 0u; x < w; ++x)
            {
                const uint32_t r = row[x * 4u + 0u];
                const uint32_t g = row[x * 4u + 1u];
                const uint32_t b = row[x * 4u + 2u];
                if (r > 0u || g > 0u || b > 0u)
                {
                    nonBlack++;
                    sumRgb += r + g + b;
                }
            }
        }
        if (nonBlack == 0u || sumRgb == 0u)
        {
            std::fprintf(stderr, "FAIL: readback image is completely black (%ux%u)\n", w, h);
            return false;
        }
        return true;
    }

    bool RunReadbackPump(uint32_t &frameCounter, const FrameToggleState &cfg)
    {
        uint32_t w = 0u, h = 0u, pitch = 0u;
        uint64_t bufSize = 0u;
        if (!BeginFrame())
        {
            return false;
        }
        const QrResult reqRes = qrGetFrameReadbackRequirements(
            m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE, &w, &h, &pitch, &bufSize);
        if (!CheckQr(reqRes, "qrGetFrameReadbackRequirements"))
        {
            return false;
        }
        m_readbackBuffer.resize(size_t(bufSize));

        QrFrameReadbackInfo rb = {};
        rb.width = w;
        rb.height = h;
        rb.rowPitch = pitch;
        rb.bufferSize = bufSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackBuffer.data();
        rb.frameId = QR_FRAME_ID_LATEST;
        uint64_t requestId = 0u;
        if (!CheckQr(qrRequestFrameReadback(m_instance, &rb, &requestId), "qrRequestFrameReadback"))
        {
            return false;
        }
        if (!DrawFrame(frameCounter++, cfg))
        {
            return false;
        }

        for (uint32_t attempt = 0u; attempt < 24u; ++attempt)
        {
            QrBool32 done = QR_FALSE;
            if (!CheckQr(qrGetFrameReadbackStatus(m_instance, requestId, &done), "qrGetFrameReadbackStatus"))
            {
                return false;
            }
            if (done == QR_TRUE)
            {
                return ValidateReadbackPixels(w, h, pitch);
            }
            if (!BeginFrame() || !DrawFrame(frameCounter++, cfg))
            {
                return false;
            }
        }
        std::fprintf(stderr, "FAIL: readback did not complete within 24 pumped frames\n");
        return false;
    }

    bool UploadBaseStaticWorld(bool includeLights)
    {
        if (!CheckQr(qrBeginStaticGeometries(m_instance), "qrBeginStaticGeometries"))
        {
            return false;
        }
        const QrTransform id = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
        const float nUp[3] = { 0.0f, 0.0f, 1.0f };
        const float nDown[3] = { 0.0f, 0.0f, -1.0f };
        const float nBack[3] = { -1.0f, 0.0f, 0.0f };
        const float nRight[3] = { 0.0f, 1.0f, 0.0f };
        const float nLeft[3] = { 0.0f, -1.0f, 0.0f };

        const float f0[3] = { -6.0f, -6.0f, 0.0f }, f1[3] = { 8.0f, -6.0f, 0.0f }, f2[3] = { 8.0f, 6.0f, 0.0f }, f3[3] = { -6.0f, 6.0f, 0.0f };
        const float w0[3] = { 8.0f, -6.0f, 0.0f }, w1[3] = { 8.0f, 6.0f, 0.0f }, w2[3] = { 8.0f, 6.0f, 5.0f }, w3[3] = { 8.0f, -6.0f, 5.0f };
        const float l0[3] = { -6.0f, -6.0f, 0.0f }, l1[3] = { 8.0f, -6.0f, 0.0f }, l2[3] = { 8.0f, -6.0f, 5.0f }, l3[3] = { -6.0f, -6.0f, 5.0f };
        const float r0[3] = { 8.0f, 6.0f, 0.0f }, r1[3] = { -6.0f, 6.0f, 0.0f }, r2[3] = { -6.0f, 6.0f, 5.0f }, r3[3] = { 8.0f, 6.0f, 5.0f };
        const float c0[3] = { 2.0f, -4.0f, 5.0f }, c1[3] = { 8.0f, -4.0f, 5.0f }, c2[3] = { 8.0f, 4.0f, 5.0f }, c3[3] = { 2.0f, 4.0f, 5.0f };
        const float p0[3] = { 3.5f, -3.5f, 0.25f }, p1[3] = { 6.5f, -3.5f, 0.25f }, p2[3] = { 6.5f, 0.5f, 0.25f }, p3[3] = { 3.5f, 0.5f, 0.25f };
        const float g0[3] = { 1.5f, -1.5f, 0.5f }, g1[3] = { 1.5f, 1.5f, 0.5f }, g2[3] = { 1.5f, 1.5f, 3.0f }, g3[3] = { 1.5f, -1.5f, 3.0f };

        if (!UploadQuad(10u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, f0, f1, f2, f3, nUp, m_checkerMat, id) ||
            !UploadQuad(11u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, w0, w1, w2, w3, nBack, m_checkerMat, id) ||
            !UploadQuad(12u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, l0, l1, l2, l3, nRight, m_checkerMat, id) ||
            !UploadQuad(13u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, r0, r1, r2, r3, nLeft, m_checkerMat, id) ||
            !UploadQuad(14u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, c0, c1, c2, c3, nDown, m_accentMat, id) ||
            !UploadQuad(15u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, p0, p1, p2, p3, nUp, m_checkerMat, id) ||
            !UploadQuad(16u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, g0, g1, g2, g3, nBack, m_checkerMat, id))
        {
            return false;
        }

        for (uint32_t d = 0u; d < 8u; ++d)
        {
            const float dx = float(d) * 0.6f;
            const float d0[3] = { 0.0f, 0.0f, 0.0f }, d1[3] = { 0.4f, 0.0f, 0.0f };
            const float d2[3] = { 0.4f, 0.0f, 1.2f }, d3[3] = { 0.0f, 0.0f, 1.2f };
            if (!UploadQuad(20u + d, QR_GEOMETRY_TYPE_STATIC_MOVABLE, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                            d0, d1, d2, d3, nLeft, m_accentMat, MakeTranslationTransform(2.0f + dx, 2.5f, 0.0f)))
            {
                return false;
            }
        }

        if (includeLights)
        {
            if (!UploadDefaultSun() || !UploadDefaultPointLight())
            {
                return false;
            }
        }

        if (!CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries"))
        {
            return false;
        }

        const uint8_t skyVisBit = 1u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1u;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        return CheckQr(qrUploadClusterSkyVisibility(m_instance, &skyVis), "qrUploadClusterSkyVisibility");
    }

    bool UploadDefaultSun()
    {
        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 100u;
        sun.color = { 4.0f, 3.6f, 3.1f };
        sun.direction = { -0.45f, 0.35f, -0.82f };
        sun.angularDiameterDegrees = 0.6f;
        return CheckQr(qrUploadDirectionalLight(m_instance, &sun), "sun");
    }

    bool UploadDefaultPointLight(bool shafts = false)
    {
        QrSphericalLightUploadInfo point = {};
        point.uniqueID = 101u;
        point.color = { { 18.0f, 13.0f, 8.0f } };
        point.position = { 3.5f, 0.5f, 2.8f };
        point.radius = 0.25f;
        point.normal = { 0.0f, 0.0f, -1.0f };
        point.lightShafts = shafts ? QR_TRUE : QR_FALSE;
        point.lightShaftsPower = shafts ? 2.5f : 0.0f;
        point.lightShaftsDistance = shafts ? 20.0f : 0.0f;
        point.lightShaftsFalloff = shafts ? 1.0f : 0.0f;
        return CheckQr(qrUploadSphericalLight(m_instance, &point), "point");
    }

    bool UploadQuad(uint64_t uid, QrGeometryType type, QrGeometryPassThroughType passThrough,
                    const float p0[3], const float p1[3], const float p2[3], const float p3[3],
                    const float normal[3], QrMaterial mat, const QrTransform &xform)
    {
        const std::array<float, 3> nArr = { normal[0], normal[1], normal[2] };
        const QrVertex verts[4] = {
            MakeVertex({ p0[0], p0[1], p0[2] }, nArr, 0.0f, 0.0f),
            MakeVertex({ p1[0], p1[1], p1[2] }, nArr, 2.0f, 0.0f),
            MakeVertex({ p2[0], p2[1], p2[2] }, nArr, 2.0f, 2.0f),
            MakeVertex({ p3[0], p3[1], p3[2] }, nArr, 0.0f, 2.0f),
        };
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.geomType = type;
        geom.passThroughType = passThrough;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = 4u;
        geom.pVertices = verts;
        geom.indexCount = 6u;
        geom.pIndices = indices;
        geom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.texCoordScale[0] = 1.0f;
        geom.texCoordScale[1] = 1.0f;
        geom.geomMaterial.layerMaterials[0] = mat;
        geom.defaultRoughness = 0.45f;
        geom.transform = xform;
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry");
    }

    QrInstance Instance() const { return m_instance; }
    QrMaterial CheckerMat() const { return m_checkerMat; }
    QrMaterial AccentMat() const { return m_accentMat; }
    uint32_t Workers() const { return m_workers; }
    uint32_t Seed() const { return m_seed; }
    TestWindow &WindowRef() { return m_window; }
    uint32_t ValidationErrors() const { return m_validationErrors.load(std::memory_order_acquire); }
    uint32_t ReentrancyOverlaps() const { return m_reentrancyOverlaps.load(std::memory_order_acquire); }

    void TrackOwnedMaterial(QrMaterial m)
    {
        if (m != QR_NO_MATERIAL)
        {
            m_ownedMaterials.push_back(m);
        }
    }

    void TrackOwnedCubemap(QrCubemap c)
    {
        if (c != QR_EMPTY_CUBEMAP)
        {
            m_ownedCubemaps.push_back(c);
        }
    }

    void TrackOwnedVectorField(QrVectorField v)
    {
        if (v != QR_EMPTY_VECTOR_FIELD)
        {
            m_ownedVectorFields.push_back(v);
        }
    }

    void Cleanup()
    {
        if (m_instance == nullptr)
        {
            return;
        }
        for (QrMaterial m : m_ownedMaterials)
        {
            qrDestroyMaterial(m_instance, m);
        }
        m_ownedMaterials.clear();
        for (QrCubemap c : m_ownedCubemaps)
        {
            qrDestroyCubemap(m_instance, c);
        }
        m_ownedCubemaps.clear();
        for (QrVectorField v : m_ownedVectorFields)
        {
            qrDestroyVectorField(m_instance, v);
        }
        m_ownedVectorFields.clear();

        if (m_checkerMat != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(m_instance, m_checkerMat);
            m_checkerMat = QR_NO_MATERIAL;
        }
        if (m_accentMat != QR_NO_MATERIAL)
        {
            qrDestroyMaterial(m_instance, m_accentMat);
            m_accentMat = QR_NO_MATERIAL;
        }
        qrDestroyInstance(m_instance);
        m_instance = nullptr;
    }

    void ResetDiagnostics()
    {
        m_validationErrors.store(0u, std::memory_order_release);
        m_reentrancyOverlaps.store(0u, std::memory_order_release);
    }

private:
    static void QRCONV PrintMessage(const char *message, void *pUserData)
    {
        auto *self = static_cast<ChaosGpuRunner *>(pUserData);
        if (self != nullptr)
        {
            const int prev = self->m_activePrintCalls.fetch_add(1, std::memory_order_acq_rel);
            if (prev > 0)
            {
                self->m_reentrancyOverlaps.fetch_add(1u, std::memory_order_relaxed);
            }
        }
        if (qray::test::IsValidationErrorMessage(message))
        {
            std::fprintf(stderr, "VALIDATION ERROR: %s\n", message);
            if (self != nullptr)
            {
                self->m_validationErrors.fetch_add(1u, std::memory_order_acq_rel);
            }
        }
        else if (self != nullptr && self->m_printLogs && message != nullptr)
        {
            std::fprintf(stderr, "QRAY LOG: %s\n", message);
        }
        if (self != nullptr)
        {
            self->m_activePrintCalls.fetch_sub(1, std::memory_order_acq_rel);
        }
    }

    bool CreateBaseMaterials()
    {
        std::vector<uint8_t> checker(64u * 64u * 4u, 255u);
        for (uint32_t y = 0u; y < 64u; ++y)
        {
            for (uint32_t x = 0u; x < 64u; ++x)
            {
                const bool odd = ((x / 8u) + (y / 8u)) % 2u != 0u;
                const size_t idx = (size_t(y) * 64u + x) * 4u;
                checker[idx + 0u] = odd ? 210u : 85u;
                checker[idx + 1u] = odd ? 185u : 115u;
                checker[idx + 2u] = odd ? 150u : 145u;
                checker[idx + 3u] = 255u;
            }
        }

        QrMaterialCreateInfo matInfo = {};
        matInfo.size = { 64u, 64u };
        matInfo.textures.pDataAlbedoAlpha = checker.data();
        matInfo.filter = QR_SAMPLER_FILTER_LINEAR;
        matInfo.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        matInfo.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        if (!CheckQr(qrCreateMaterial(m_instance, &matInfo, &m_checkerMat), "qrCreateMaterial checker"))
        {
            return false;
        }

        const uint8_t accent[16] = {
            220u, 90u, 50u, 255u, 220u, 90u, 50u, 255u,
            220u, 90u, 50u, 255u, 220u, 90u, 50u, 255u,
        };
        matInfo.size = { 2u, 2u };
        matInfo.textures.pDataAlbedoAlpha = accent;
        return CheckQr(qrCreateMaterial(m_instance, &matInfo, &m_accentMat), "qrCreateMaterial accent");
    }

    std::string m_shaderDir;
    bool m_parallelEnabled = false;
    uint32_t m_workers = 4u;
    uint32_t m_seed = 1u;
    const char *m_validationConfigPath = nullptr;
    TestWindow m_window;
    QrInstance m_instance = nullptr;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;
    QrMaterial m_checkerMat = QR_NO_MATERIAL;
    QrMaterial m_accentMat = QR_NO_MATERIAL;
    std::vector<QrMaterial> m_ownedMaterials;
    std::vector<QrCubemap> m_ownedCubemaps;
    std::vector<QrVectorField> m_ownedVectorFields;
    std::vector<uint8_t> m_readbackBuffer;
    std::atomic<uint32_t> m_validationErrors{ 0u };
    std::atomic<int> m_activePrintCalls{ 0 };
    std::atomic<uint32_t> m_reentrancyOverlaps{ 0u };
    bool m_printLogs = false;
};

void BuildSmokeQuadUpload(QrMaterial mat, uint32_t w, uint32_t h, float age01,
                          std::array<QrVertex, 4> &verts, std::array<uint32_t, 6> &indices,
                          QrRasterizedGeometryUploadInfo &info, float viewProj[16])
{
    const std::array<float, 3> smokeN = { age01, 0.8f, 0.0f };
    verts[0] = MakeVertex({ 3.2f, -0.5f, 1.0f }, smokeN, 0.0f, 0.0f);
    verts[1] = MakeVertex({ 3.2f, 0.5f, 1.0f }, smokeN, 1.0f, 0.0f);
    verts[2] = MakeVertex({ 3.2f, 0.5f, 2.0f }, smokeN, 1.0f, 1.0f);
    verts[3] = MakeVertex({ 3.2f, -0.5f, 2.0f }, smokeN, 0.0f, 1.0f);
    for (QrVertex &v : verts)
    {
        v.texCoordLayer1[0] = 0.7f;
        v.texCoordLayer1[1] = 1.0f;
    }
    indices = { 0u, 1u, 2u, 0u, 2u, 3u };

    const float eye[3] = { -1.8f, -0.8f, 2.0f };
    const float target[3] = { 5.0f, 0.2f, 1.2f };
    float view[16] = {}, proj[16] = {};
    LookAtRhZUp(eye, target, view);
    BuildPerspectiveZeroToOne(1.04719755f, float(w) / float(std::max(1u, h)), 0.1f, 200.0f, proj);
    MulMat4(proj, view, viewProj);

    info = {};
    info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    info.vertexCount = 4u;
    info.pVertices = verts.data();
    info.indexCount = 6u;
    info.pIndices = indices.data();
    info.transform = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
    info.color = { 0.8f, 0.8f, 0.8f, 0.7f };
    info.texCoordScale[0] = 1.0f;
    info.texCoordScale[1] = 1.0f;
    info.material = mat;
    info.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE |
                         QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                         QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    info.smokeNoise = { 0.35f, 0.35f, 0.35f, 0.4f };
    info.smokeLook = { 1.0f, 0.8f, 0.5f, 1.2f };
}

bool UploadSmokeOverlay(ChaosGpuRunner &runner, float age01)
{
    std::array<QrVertex, 4> verts = {};
    std::array<uint32_t, 6> indices = {};
    QrRasterizedGeometryUploadInfo info = {};
    float viewProj[16] = {};
    BuildSmokeQuadUpload(runner.CheckerMat(), runner.WindowRef().width, runner.WindowRef().height,
                         age01, verts, indices, info, viewProj);
    const QrViewport vp = { 0.0f, 0.0f, float(runner.WindowRef().width), float(runner.WindowRef().height), 0.0f, 1.0f };
    return CheckQr(qrUploadRasterizedGeometry(runner.Instance(), &info, viewProj, &vp), "qrUploadRasterizedGeometry smoke");
}

QrParticleBurstInfo MakeBurstInfo(QrGpuParticleRenderMode mode, uint32_t count, const float pos[3],
                                  QrGpuParticleFlags flags, QrMaterial mat)
{
    QrParticleBurstInfo b = {};
    b.origin = { pos[0], pos[1], pos[2] };
    b.direction = { 0.0f, 0.0f, 1.0f };
    b.coneHalfAngleRadians = 0.8f;
    b.count = count;
    b.originJitterRadius = 0.2f;
    b.speedMin = 1.5f;
    b.speedMax = 4.5f;
    b.sizeStartMin = 0.04f;
    b.sizeStartMax = 0.09f;
    b.sizeEndScale = 0.5f;
    b.lifetimeMin = 0.5f;
    b.lifetimeMax = 1.4f;
    b.gravityScale = 1.0f;
    b.drag = 0.4f;
    b.restitution = 0.4f;
    b.friction = 0.3f;
    b.colorStart = { 0.9f, 0.4f, 0.15f, 1.0f };
    b.colorEnd = { 0.2f, 0.6f, 0.9f, 0.5f };
    b.emission = 2.0f;
    b.material = mat;
    b.renderMode = mode;
    b.flags = flags;
    b.stain.kind = QR_SURFACE_STAIN_BLOOD;
    b.stain.opacity = 0.8f;
    b.stain.wetness = 0.7f;
    return b;
}

bool ShouldKeepGoing(uint32_t frame, uint32_t targetFrames, double soakSeconds,
                     std::chrono::steady_clock::time_point startTime)
{
    if (soakSeconds <= 0.0)
    {
        return frame < targetFrames;
    }
    const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - startTime).count();
    return elapsed < soakSeconds;
}

bool UploadRasterSkyQuad(ChaosGpuRunner &runner)
{
    std::array<QrVertex, 4> sv = {};
    std::array<uint32_t, 6> si = { 0u, 1u, 2u, 0u, 2u, 3u };
    const std::array<float, 3> skyN = { 0.0f, 0.0f, -1.0f };
    sv[0] = MakeVertex({ -1.0f, -1.0f, 0.5f }, skyN, 0.0f, 0.0f);
    sv[1] = MakeVertex({ 1.0f, -1.0f, 0.5f }, skyN, 1.0f, 0.0f);
    sv[2] = MakeVertex({ 1.0f, 1.0f, 0.5f }, skyN, 1.0f, 1.0f);
    sv[3] = MakeVertex({ -1.0f, 1.0f, 0.5f }, skyN, 0.0f, 1.0f);
    QrRasterizedGeometryUploadInfo skyQuad = {};
    skyQuad.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY;
    skyQuad.vertexCount = 4u;
    skyQuad.pVertices = sv.data();
    skyQuad.indexCount = 6u;
    skyQuad.pIndices = si.data();
    skyQuad.transform = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
    skyQuad.color = { 0.5f, 0.6f, 0.9f, 1.0f };
    skyQuad.texCoordScale[0] = 1.0f;
    skyQuad.texCoordScale[1] = 1.0f;
    skyQuad.material = runner.CheckerMat();
    return CheckQr(qrUploadRasterizedGeometry(runner.Instance(), &skyQuad, nullptr, nullptr), "raster sky");
}

void FillLocalLightVolumes(FrameToggleState &cfg, uint32_t count)
{
    cfg.localLightVolumeCount = std::min<uint32_t>(count, QR_LIGHT_VOLUME_MAX_LOCAL);
    for (uint32_t i = 0u; i < cfg.localLightVolumeCount; ++i)
    {
        QrLightVolumeLocal &lv = cfg.localLightVolumes[i];
        lv.origin = { float(i % 8u) * 1.2f - 3.0f, float((i / 8u) % 4u) * 2.0f - 3.0f, 1.5f };
        lv.bounds = 4.0f;
        lv.halfExtents = { 2.0f, 2.0f, 2.0f };
    }
}

void ConfigureLazyWakeFrame(FrameToggleState &cfg, uint32_t phase, bool fsrAvail, bool asyncMode)
{
    cfg.asyncCompute = asyncMode;
    const bool wakeAll = (phase >= 18u && phase < 28u) || (phase >= 95u);
    if (!wakeAll)
    {
        return;
    }

    cfg.lightShafts = true;
    cfg.smoke = true;
    cfg.gpuParticles = true;
    cfg.decals = true;
    cfg.restir = true;
    cfg.froxels = true;
    cfg.finalGather = true;
    cfg.ssdo = true;
    cfg.lightGrid = true;
    cfg.lightVolume = true;
    cfg.radianceCache = true;
    cfg.fsr3 = fsrAvail && (phase >= 20u);
    cfg.cloudsQuality = (phase >= 95u) ? 2u : 0u;
    cfg.lightShaftsResolution = (phase >= 95u) ? 2u : 1u;
    cfg.finalGatherQuality = (phase >= 95u) ? 1u : 0u;
    cfg.skyType = (phase >= 22u && phase < 25u) ? QR_SKY_TYPE_RASTERIZED_GEOMETRY : QR_SKY_TYPE_PROCEDURAL;
    FillLocalLightVolumes(cfg, (phase >= 95u) ? 8u : 0u);
    cfg.distCount = 4u;
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        cfg.distPrims[i].type = QrDistortionType(i);
        cfg.distPrims[i].position = { 3.5f + float(i) * 0.5f, 0.0f, 1.0f };
        cfg.distPrims[i].axis = { 0.0f, 0.0f, 1.0f };
        cfg.distPrims[i].radius = 0.7f;
        cfg.distPrims[i].height = 1.0f;
        cfg.distPrims[i].strength = 0.15f;
        cfg.distPrims[i].fade = 1.0f;
    }
    cfg.screenDropCount = 4u;
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        cfg.screenDrops[i] = { -0.2f + 0.12f * float(i), 0.1f, 0.02f, 0.06f, float(i), 0.25f, QR_SCREEN_LIQUID_DROP_BLOOD, 0.01f };
    }
}

bool UploadLazyFrameSceneObjects(ChaosGpuRunner &runner, const FrameToggleState &cfg, uint32_t frameIdx)
{
    if (!runner.UploadDefaultSun() || !runner.UploadDefaultPointLight(cfg.lightShafts))
    {
        return false;
    }
    if (cfg.skyType == QR_SKY_TYPE_RASTERIZED_GEOMETRY && !UploadRasterSkyQuad(runner))
    {
        return false;
    }
    if (cfg.smoke && !UploadSmokeOverlay(runner, 0.25f))
    {
        return false;
    }
    if (cfg.gpuParticles)
    {
        const float pos[3] = { 4.2f, -1.0f, 1.5f };
        const QrParticleBurstInfo burst = MakeBurstInfo(
            QR_GPU_PARTICLE_RENDER_LIQUID, 64u, pos,
            QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT |
                QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT,
            QR_NO_MATERIAL);
        if (!CheckQr(qrSpawnParticleBurst(runner.Instance(), &burst), "qrSpawnParticleBurst lazy"))
        {
            return false;
        }
    }
    if (cfg.decals)
    {
        QrDecalUploadInfo decal = {};
        decal.transform = MakeScaleTranslateTransform(0.6f, 0.6f, 0.6f, 4.0f, 0.0f, 0.1f);
        decal.material = runner.AccentMat();
        decal.opacity = 0.8f;
        if (!CheckQr(qrUploadDecal(runner.Instance(), &decal), "qrUploadDecal lazy"))
        {
            return false;
        }
        QrPortalUploadInfo pInfo = {};
        pInfo.portalIndex = 0u;
        pInfo.inPosition = { 3.0f, -2.0f, 1.0f };
        pInfo.outPosition = { 5.0f, 0.0f, 2.0f };
        pInfo.outDirection = { -1.0f, 0.0f, 0.0f };
        pInfo.outUp = { 0.0f, 0.0f, 1.0f };
        qrUploadPortal(runner.Instance(), &pInfo);
    }
    for (uint32_t d = 0u; d < 8u; ++d)
    {
        QrUpdateTransformInfo up = {};
        up.movableStaticUniqueID = 20u + d;
        up.transform = MakeTranslationTransform(2.0f + float(d) * 0.6f, 2.5f + std::sin(float(frameIdx) * 0.2f + float(d)) * 0.5f, 0.0f);
        if (!CheckQr(qrUpdateGeometryTransform(runner.Instance(), &up), "qrUpdateGeometryTransform lazy"))
        {
            return false;
        }
    }
    return true;
}

bool RunLazyTrapPass(ChaosGpuRunner &runner, const CliOptions &opts, bool asyncMode, uint32_t frameOffset)
{
    const bool fsrAvail =
        (qrIsRenderUpscaleTechniqueAvailable(runner.Instance(), QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3) == QR_TRUE);
    const auto t0 = std::chrono::steady_clock::now();
    const uint32_t totalFrames = 108u;
    for (uint32_t f = 0u; ShouldKeepGoing(f, totalFrames, opts.soakSeconds, t0); ++f)
    {
        if (!runner.BeginFrame())
        {
            return false;
        }
        const uint32_t phase = f % totalFrames;
        FrameToggleState cfg = {};
        ConfigureLazyWakeFrame(cfg, phase, fsrAvail, asyncMode);

        if (!UploadLazyFrameSceneObjects(runner, cfg, f) || !runner.DrawFrame(frameOffset + f, cfg))
        {
            return false;
        }
    }

    uint32_t dummyFrame = frameOffset + totalFrames;
    FrameToggleState finalCfg = {};
    finalCfg.asyncCompute = asyncMode;
    finalCfg.lightShafts = true;
    finalCfg.finalGather = true;
    finalCfg.ssdo = true;
    finalCfg.restir = true;
    return runner.RunReadbackPump(dummyFrame, finalCfg);
}

bool RunScenarioLazyTrap(ChaosGpuRunner &runner, const CliOptions &opts)
{
    if (!RunLazyTrapPass(runner, opts, true, 0u))
    {
        return false;
    }
    return RunLazyTrapPass(runner, opts, false, 140u);
}

void UploadDuplicateCollisionProbe(ChaosGpuRunner &runner, uint32_t worker, uint32_t frame,
                                   const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices)
{
    if (worker >= 2u)
    {
        return;
    }
    QrGeometryUploadInfo g1 = {};
    g1.uniqueID = kDynamicUidBase + 7777ull;
    g1.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    g1.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    g1.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    g1.vertexCount = uint32_t(verts.size());
    g1.pVertices = verts.data();
    g1.indexCount = uint32_t(indices.size());
    g1.pIndices = indices.data();
    g1.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    g1.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    g1.texCoordScale[0] = 1.0f;
    g1.texCoordScale[1] = 1.0f;
    g1.geomMaterial.layerMaterials[0] = runner.AccentMat();
    g1.transform = MakeTranslationTransform(3.0f, -1.0f, 0.8f + 0.05f * float(frame & 3u));
    qrUploadGeometry(runner.Instance(), &g1);

    QrGeometryUploadInfo g2 = g1;
    g2.uniqueID = kDynamicUidBase + 7778ull;
    if (worker == 1u)
    {
        g2.instancedMeshKey = 0x1888ull;
    }
    qrUploadGeometry(runner.Instance(), &g2);
}

struct ChaosMeshVariants
{
    std::array<std::vector<QrVertex>, 4> verts;
    std::array<std::vector<uint32_t>, 4> indices;
};

void UploadThousandModelsWorkerBatch(ChaosGpuRunner &runner,
                                     const ChaosMeshVariants &meshes,
                                     uint32_t w,
                                     uint32_t workerCount,
                                     uint32_t f,
                                     uint32_t totalModels,
                                     std::atomic<bool> &failed)
{
    static constexpr QrGeometryPassThroughType kPt[4] = {
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,
        QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
        QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
    };

    const uint32_t shape = (f + w) % 4u;
    UploadDuplicateCollisionProbe(runner, w, f, meshes.verts[shape], meshes.indices[shape]);
    for (uint32_t idx = w; idx < totalModels; idx += workerCount)
    {
        const uint32_t triVariant = (f + idx) % 4u;
        const uint32_t gridRow = (idx / 20u) % 20u;
        QrGeometryUploadInfo g = {};
        g.uniqueID = kDynamicUidBase + uint64_t(idx) + 1u;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = kPt[idx % 4u];
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = uint32_t(meshes.verts[triVariant].size());
        g.pVertices = meshes.verts[triVariant].data();
        g.indexCount = uint32_t(meshes.indices[triVariant].size());
        g.pIndices = meshes.indices[triVariant].data();
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = (idx & 1u) ? runner.AccentMat() : runner.CheckerMat();
        g.defaultRoughness = 0.5f;
        g.transform = MakeTranslationTransform(
            float(idx % 20u) * 0.35f, -3.0f + float(gridRow) * 0.35f, 0.5f + float(f % 5u) * 0.2f);
        if (idx % 2u == 0u)
        {
            g.instancedMeshKey = 0x100u + uint64_t(idx % 16u);
        }
        if (qrUploadGeometry(runner.Instance(), &g) != QR_SUCCESS)
        {
            failed.store(true, std::memory_order_release);
            break;
        }
        if ((idx & 7u) == 0u)
        {
            QrDecalUploadInfo dInfo = {};
            dInfo.transform = MakeScaleTranslateTransform(0.4f, 0.4f, 0.4f, float(idx % 8u) * 0.7f, -2.0f, 0.1f);
            dInfo.material = runner.AccentMat();
            dInfo.opacity = 0.9f;
            qrUploadDecal(runner.Instance(), &dInfo);
        }
    }
    for (uint32_t d = w; d < 8u; d += workerCount)
    {
        QrUpdateTransformInfo up = {};
        up.movableStaticUniqueID = 20u + d;
        up.transform = MakeTranslationTransform(2.0f + float(d) * 0.6f, 2.5f + std::cos(float(f + d)) * 0.4f, 0.0f);
        qrUpdateGeometryTransform(runner.Instance(), &up);
    }
}

void UploadThousandModelsPostObjects(ChaosGpuRunner &runner)
{
    QrLiquidWaveImpulseInfo wave = {};
    wave.position = { 4.8f, -1.5f, 0.25f };
    wave.velocity = { 0.8f, 0.4f, -1.2f };
    wave.radius = 0.9f;
    wave.strength = 1.4f;
    wave.medium = QR_PARTICLE_MEDIUM_WATER;
    wave.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;
    qrAddLiquidWaveImpulse(runner.Instance(), &wave);
    for (uint8_t p = 0u; p < 4u; ++p)
    {
        QrPortalUploadInfo pInfo = {};
        pInfo.portalIndex = p;
        pInfo.inPosition = { 2.0f + float(p), -4.0f, 1.0f };
        pInfo.outPosition = { 5.0f, float(p), 2.0f };
        pInfo.outDirection = { -1.0f, 0.0f, 0.0f };
        pInfo.outUp = { 0.0f, 0.0f, 1.0f };
        qrUploadPortal(runner.Instance(), &pInfo);
    }
}

bool RunScenarioThousandModels(ChaosGpuRunner &runner, const CliOptions &opts)
{
    ChaosMeshVariants meshes;
    for (uint32_t v = 0u; v < 4u; ++v)
    {
        MakeMultiTriangleMesh(v + 1u, 0.22f, meshes.verts[v], meshes.indices[v]);
    }
    std::mt19937 rng(opts.seed);
    const auto t0 = std::chrono::steady_clock::now();

    for (uint32_t f = 0u; ShouldKeepGoing(f, 30u, opts.soakSeconds, t0); ++f)
    {
        if (f == 15u)
        {
            CheckQr(qrResetInstancedMeshes(runner.Instance()), "qrResetInstancedMeshes");
        }
        if (!runner.BeginFrame())
        {
            return false;
        }
        const uint32_t totalModels = 200u + (rng() % 825u);
        std::atomic<bool> failed{ false };
        std::atomic<bool> stopStats{ false };
        std::thread statsPoller([&]() {
            QrFrameStats stats = {};
            while (!stopStats.load(std::memory_order_acquire))
            {
                qrGetFrameStatsEx(runner.Instance(), &stats);
            }
        });

        const uint32_t workerCount = runner.Workers();
        std::vector<std::thread> threads;
        threads.reserve(workerCount);
        for (uint32_t w = 0u; w < workerCount; ++w)
        {
            threads.emplace_back([&, w]() {
                UploadThousandModelsWorkerBatch(runner, meshes, w, workerCount, f, totalModels, failed);
            });
        }
        for (std::thread &th : threads)
        {
            th.join();
        }
        stopStats.store(true, std::memory_order_release);
        statsPoller.join();
        if (failed.load(std::memory_order_acquire))
        {
            return false;
        }
        UploadThousandModelsPostObjects(runner);

        FrameToggleState cfg = {};
        cfg.restir = true;
        cfg.froxels = true;
        cfg.finalGather = true;
        cfg.ssdo = true;
        cfg.lightGrid = true;
        cfg.decals = true;
        if (!runner.UploadDefaultSun() || !runner.UploadDefaultPointLight() || !runner.DrawFrame(f, cfg))
        {
            return false;
        }
    }
    uint32_t rf = 31u;
    FrameToggleState rbCfg = {};
    rbCfg.finalGather = true;
    return runner.RunReadbackPump(rf, rbCfg);
}

bool SetupParticleFloodVolumes(ChaosGpuRunner &runner)
{
    std::vector<float> vfVecs(8u * 8u * 8u * 3u, 0.5f);
    QrVectorFieldCreateInfo vfInfo = { 8u, 8u, 8u, vfVecs.data() };
    QrVectorField vf = QR_EMPTY_VECTOR_FIELD;
    if (!CheckQr(qrCreateVectorField(runner.Instance(), &vfInfo, &vf), "qrCreateVectorField"))
    {
        return false;
    }
    runner.TrackOwnedVectorField(vf);

    std::array<QrVectorFieldVolume, QR_MAX_VECTOR_FIELD_VOLUMES> vfVols = {};
    for (uint32_t i = 0u; i < QR_MAX_VECTOR_FIELD_VOLUMES; ++i)
    {
        vfVols[i].field = vf;
        vfVols[i].kind = QrVectorFieldKind(i % 5u);
        vfVols[i].worldFromLocal = MakeScaleTranslateTransform(2.0f, 2.0f, 2.0f, 2.0f + float(i % 4u), -2.0f, 1.5f);
        vfVols[i].intensity = 3.0f;
        vfVols[i].maxSpeed = 8.0f;
        vfVols[i].tightness = 0.5f;
        vfVols[i].edgeFalloff = 0.2f;
        vfVols[i].curlFrequency = 0.5f;
        vfVols[i].curlScrollSpeed = 1.0f;
        vfVols[i].axis = { 0.0f, 0.0f, 1.0f };
    }
    std::array<QrMediumVolume, 64> medVols = {};
    for (uint32_t i = 0u; i < 64u; ++i)
    {
        medVols[i].worldFromLocal = MakeScaleTranslateTransform(1.5f, 1.5f, 1.0f, 3.0f, float(i % 4u) - 2.0f, 0.8f);
        medVols[i].kind = QrParticleMediumKind(1u + (i % 3u));
        medVols[i].priority = int32_t(i % 4u);
    }
    return CheckQr(qrSetVectorFieldVolumes(runner.Instance(), QR_MAX_VECTOR_FIELD_VOLUMES, vfVols.data()),
                   "qrSetVectorFieldVolumes") &&
           CheckQr(qrSetMediumVolumes(runner.Instance(), 64u, medVols.data()), "qrSetMediumVolumes");
}

void UploadParticleFloodEmitters(ChaosGpuRunner &runner)
{
    std::array<QrParticleEmitterInfo, 16> emitters = {};
    for (uint32_t e = 0u; e < 16u; ++e)
    {
        const uint32_t row = e / 4u;
        const float pos[3] = { 2.5f + float(e % 4u), -2.5f + float(row), 1.5f };
        emitters[e].uniqueID = kDynamicUidBase + 90000u + e;
        emitters[e].spawnRate = 120.0f;
        emitters[e].burst = MakeBurstInfo(
            QrGpuParticleRenderMode(e % 7u), 16u, pos,
            QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
                QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT,
            QR_NO_MATERIAL);
        emitters[e].lightStyleIndex = e;
        emitters[e].lightStyleMode = QR_PARTICLE_LIGHT_STYLE_MODULATE;
    }
    qrUploadParticleEmitters(runner.Instance(), 16u, emitters.data());
}

void RunParticleVfMatChurnThread(ChaosGpuRunner &runner, std::atomic<bool> &stopVfChurn)
{
    const uint8_t tmpPx[16] = { 200u, 100u, 50u, 255u, 50u, 200u, 100u, 255u, 100u, 50u, 200u, 255u, 255u, 255u, 255u, 255u };
    std::vector<float> tmpVecs(4u * 4u * 4u * 3u, 0.35f);
    uint32_t matCreated = 0u;
    while (!stopVfChurn.load(std::memory_order_acquire))
    {
        QrVectorField tmpVf = QR_EMPTY_VECTOR_FIELD;
        const QrVectorFieldCreateInfo tmpVfInfo = { 4u, 4u, 4u, tmpVecs.data() };
        if (qrCreateVectorField(runner.Instance(), &tmpVfInfo, &tmpVf) == QR_SUCCESS)
        {
            qrDestroyVectorField(runner.Instance(), tmpVf);
        }
        if (matCreated < 64u)
        {
            QrMaterial tmpMat = QR_NO_MATERIAL;
            QrMaterialCreateInfo mci = {};
            mci.size = { 2u, 2u };
            mci.textures.pDataAlbedoAlpha = tmpPx;
            if (qrCreateMaterial(runner.Instance(), &mci, &tmpMat) == QR_SUCCESS)
            {
                qrDestroyMaterial(runner.Instance(), tmpMat);
                matCreated++;
            }
        }
    }
}

void SpawnParticleFloodWorkerBatch(ChaosGpuRunner &runner, uint32_t w, uint32_t f)
{
    const float pos[3] = { 3.0f + float(w) * 0.5f, -1.0f, 1.4f };
    for (uint32_t m = 0u; m < 7u; ++m)
    {
        const QrGpuParticleFlags flags =
            QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT | QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT |
            QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT | QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
            QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT | QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT;
        const QrParticleBurstInfo b = MakeBurstInfo(QrGpuParticleRenderMode(m), 4096u, pos, flags, runner.CheckerMat());
        qrSpawnParticleBurst(runner.Instance(), &b);
    }
    QrLiquidSplashInfo splash = {};
    splash.medium = QR_PARTICLE_MEDIUM_WATER;
    splash.origin = { 4.5f, -1.5f, 0.3f };
    splash.normal = { 0.0f, 0.0f, 1.0f };
    splash.sizeScale = 1.2f;
    splash.impactEnergy = 1.5f;
    splash.flags = QR_LIQUID_SPLASH_SCREEN_DROPS_BIT;
    qrSpawnLiquidSplash(runner.Instance(), &splash);

    QrLiquidWaveImpulseInfo wave = {};
    wave.position = { 4.5f, -1.5f, 0.25f };
    wave.velocity = { 1.0f, 0.0f, -1.0f };
    wave.radius = 0.8f;
    wave.strength = 1.2f;
    wave.medium = QR_PARTICLE_MEDIUM_WATER;
    wave.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;
    qrAddLiquidWaveImpulse(runner.Instance(), &wave);

    QrSurfaceStainInfo stain = {};
    stain.position = { 4.0f, float(w) - 1.5f, 0.01f };
    stain.normal = { 0.0f, 0.0f, 1.0f };
    stain.radius = 0.35f;
    stain.color = { 0.6f, 0.05f, 0.05f };
    stain.opacity = 0.85f;
    stain.wetness = 0.9f;
    stain.kind = QR_SURFACE_STAIN_BLOOD;
    stain.seed = f * 17u + w;
    qrStampSurfaceStain(runner.Instance(), &stain);

    std::array<QrParticlePoint, 64> localPts = {};
    for (uint32_t i = 0u; i < 64u; ++i)
    {
        const uint32_t row = i / 8u;
        localPts[i].position[0] = 2.5f + float(w) * 0.5f + float(i % 8u) * 0.15f;
        localPts[i].position[1] = -2.0f + float(row) * 0.2f;
        localPts[i].position[2] = 0.8f + float(f % 4u) * 0.2f;
        localPts[i].packedColor = 0xCC80FF40u;
        localPts[i].size = 0.15f;
    }
    QrParticleUploadInfo lpInfo = {};
    lpInfo.pPoints = localPts.data();
    lpInfo.count = 64u;
    lpInfo.material = runner.AccentMat();
    lpInfo.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                           QR_RASTERIZED_GEOMETRY_STATE_PARTICLE | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
    lpInfo.viewRight = { 0.0f, 1.0f, 0.0f };
    lpInfo.viewUp = { 0.0f, 0.0f, 1.0f };
    qrUploadParticles(runner.Instance(), &lpInfo);
}

bool DrawParticleFloodFrame(ChaosGpuRunner &runner, uint32_t frameIdx)
{
    UploadSmokeOverlay(runner, 0.3f);

    QrGpuParticleScreenHits hits = {};
    QrSurfaceStainStats stainStats = {};
    qrConsumeGpuParticleScreenHits(runner.Instance(), &hits);
    qrGetSurfaceStainStats(runner.Instance(), &stainStats);

    FrameToggleState cfg = {};
    cfg.gpuParticles = true;
    cfg.smoke = true;
    cfg.froxels = true;
    cfg.lightGrid = true;
    cfg.finalGather = true;
    cfg.distCount = 4u;
    for (uint32_t i = 0u; i < 4u; ++i)
    {
        cfg.distPrims[i].type = QrDistortionType(i);
        cfg.distPrims[i].position = { 3.5f + float(i), 0.0f, 1.0f };
        cfg.distPrims[i].axis = { 0.0f, 0.0f, 1.0f };
        cfg.distPrims[i].radius = 0.8f;
        cfg.distPrims[i].height = 1.2f;
        cfg.distPrims[i].strength = 0.2f;
        cfg.distPrims[i].fade = 1.0f;
    }
    return runner.UploadDefaultSun() && runner.UploadDefaultPointLight() && runner.DrawFrame(frameIdx, cfg);
}

bool RunScenarioGpuParticleFlood(ChaosGpuRunner &runner, const CliOptions &opts)
{
    if (!SetupParticleFloodVolumes(runner))
    {
        return false;
    }

    const auto t0 = std::chrono::steady_clock::now();
    for (uint32_t f = 0u; ShouldKeepGoing(f, 45u, opts.soakSeconds, t0); ++f)
    {
        if (f > 0u && (f % 15u == 0u))
        {
            qrResetGpuParticles(runner.Instance());
            qrClearSurfaceStains(runner.Instance());
        }
        qrSetSmokeRenderMode(runner.Instance(), (f & 1u) ? QR_SMOKE_RENDER_MODE_VOLUMETRIC : QR_SMOKE_RENDER_MODE_LEGACY);
        if (!runner.BeginFrame())
        {
            return false;
        }
        UploadParticleFloodEmitters(runner);

        const uint32_t workerCount = runner.Workers();
        BarrierGate burstGate(workerCount);
        std::atomic<bool> stopVfChurn{ false };
        std::thread vfMatChurnThread([&]() { RunParticleVfMatChurnThread(runner, stopVfChurn); });
        std::vector<std::thread> threads;
        threads.reserve(workerCount);
        for (uint32_t w = 0u; w < workerCount; ++w)
        {
            threads.emplace_back([&, w]() {
                burstGate.Wait();
                SpawnParticleFloodWorkerBatch(runner, w, f);
            });
        }
        for (std::thread &th : threads)
        {
            th.join();
        }
        const bool drawn = DrawParticleFloodFrame(runner, f);
        stopVfChurn.store(true, std::memory_order_release);
        vfMatChurnThread.join();
        if (!drawn)
        {
            return false;
        }
    }
    return true;
}

bool UploadPolyAndAreaLights(ChaosGpuRunner &runner, uint32_t frame)
{
    QrPolygonalLightUploadInfo poly = {};
    poly.uniqueID = 35000u;
    poly.color = { { 10.0f, 7.0f, 5.0f } };
    poly.positions[0] = { 2.0f, -1.0f, 4.2f };
    poly.positions[1] = { 3.0f, -1.0f, 4.2f };
    poly.positions[2] = { 2.0f, 0.0f, 4.2f };
    if (!CheckQr(qrUploadPolygonalLight(runner.Instance(), &poly), "qrUploadPolygonalLight"))
    {
        return false;
    }

    QrTexturedAreaLightUploadInfo area = {};
    area.uniqueID = 35001u + (frame & 1u);
    area.color = { { 9.0f, 9.0f, 12.0f } };
    area.A = { 4.0f, -0.5f, 4.4f };
    area.B = { 5.0f, -0.5f, 4.4f };
    area.C = { 4.0f, 0.5f, 4.4f };
    area.normal = { 0.0f, 0.0f, -1.0f };
    area.area = 0.5f;
    area.numVerts = 3;
    area.uvVerts[0] = { 0.0f, 0.0f };
    area.uvVerts[1] = { 1.0f, 0.0f };
    area.uvVerts[2] = { 0.0f, 1.0f };
    area.material = runner.AccentMat();
    area.meanEmiss = 1.0f;
    area.angleOuter = 1.1f;
    area.angleInner = 0.4f;
    area.lightShafts = (frame & 1u) ? QR_TRUE : QR_FALSE;
    area.lightShaftsPower = 1.2f;
    area.lightShaftsDistance = 10.0f;
    area.lightShaftsFalloff = 1.0f;
    return CheckQr(qrUploadTexturedAreaLight(runner.Instance(), &area), "qrUploadTexturedAreaLight");
}

bool CreateChaosLightingCubemap(ChaosGpuRunner &runner, QrCubemap &outCubemap)
{
    std::array<uint8_t, 32 * 32 * 4> facePixels;
    facePixels.fill(160u);
    QrCubemapCreateInfo cmInfo = {};
    for (uint32_t i = 0u; i < 6u; ++i)
    {
        cmInfo.pData[i] = facePixels.data();
    }
    cmInfo.sideSize = 32u;
    cmInfo.filter = QR_SAMPLER_FILTER_LINEAR;
    outCubemap = QR_EMPTY_CUBEMAP;
    if (!CheckQr(qrCreateCubemap(runner.Instance(), &cmInfo, &outCubemap), "qrCreateCubemap"))
    {
        return false;
    }
    runner.TrackOwnedCubemap(outCubemap);
    return true;
}

void UploadLightingChaosWorkerLights(ChaosGpuRunner &runner,
                                     uint32_t w,
                                     uint32_t workerCount,
                                     uint32_t nLights,
                                     uint32_t f,
                                     std::atomic<bool> &failed)
{
    if (qrBeginDeferredLightUploads(runner.Instance(), w) != QR_SUCCESS)
    {
        failed.store(true, std::memory_order_release);
        return;
    }
    for (uint32_t i = w; i < nLights; i += workerCount)
    {
        const uint32_t row = (i / 20u) % 20u;
        const float px = -2.0f + float(i % 20u) * 0.45f;
        const float py = -4.0f + float(row) * 0.4f;
        if ((i & 3u) == 0u)
        {
            QrSpotLightUploadInfo spot = {};
            spot.uniqueID = 20000u + i;
            spot.color = { { 12.0f, 8.0f, 6.0f } };
            spot.position = { px, py, 3.6f };
            spot.direction = { 0.0f, 0.0f, -1.0f };
            spot.radius = 0.2f;
            spot.angleOuter = 0.6f;
            spot.angleInner = 0.25f;
            spot.lightShafts = (f & 1u) ? QR_TRUE : QR_FALSE;
            spot.lightShaftsPower = 1.0f;
            spot.lightShaftsDistance = 12.0f;
            spot.lightShaftsFalloff = 1.0f;
            qrUploadSpotLight(runner.Instance(), &spot);
        }
        else
        {
            QrSphericalLightUploadInfo sph = {};
            sph.uniqueID = 20000u + i;
            sph.color = { { 8.0f, 9.0f, 11.0f } };
            sph.position = { px, py, 2.2f + float(i % 3u) * 0.5f };
            sph.radius = 0.18f;
            sph.lightShafts = ((i < 4u) && (f & 1u)) ? QR_TRUE : QR_FALSE;
            sph.lightShaftsPower = 1.2f;
            sph.lightShaftsDistance = 10.0f;
            sph.lightShaftsFalloff = 1.0f;
            qrUploadSphericalLight(runner.Instance(), &sph);
        }
    }
    if (qrEndDeferredLightUploads(runner.Instance()) != QR_SUCCESS)
    {
        failed.store(true, std::memory_order_release);
    }
}

void UploadLightingChaosFog(ChaosGpuRunner &runner, uint32_t f)
{
    QrFogVolume fogs[QR_MAX_FOG_VOLUMES] = {};
    for (uint32_t i = 0u; i < QR_MAX_FOG_VOLUMES; ++i)
    {
        fogs[i].pointA = { float(i), -3.0f, 0.2f };
        fogs[i].pointB = { float(i) + 1.0f, 3.0f, 2.5f };
        fogs[i].color = { 0.4f, 0.5f, 0.6f };
        fogs[i].halfExtinctionDistance = 12.0f;
    }
    qrSetFogVolumes(runner.Instance(), (f % 3u == 0u) ? 0u : QR_MAX_FOG_VOLUMES, fogs);
}

void UploadLightingChaosDtal(ChaosGpuRunner &runner)
{
    std::array<QrDtalMemberUpload, 4> members = {};
    for (uint32_t m = 0u; m < 4u; ++m)
    {
        members[m].A = { 2.0f + float(m), 1.0f, 4.0f };
        members[m].B = { 2.5f + float(m), 1.0f, 4.0f };
        members[m].C = { 2.0f + float(m), 1.5f, 4.0f };
        members[m].area = 0.125f;
        members[m].numVerts = 3.0f;
        members[m].prob = 0.25f;
        members[m].marginalProb = float(m + 1u) * 0.25f;
        members[m].normal = { 0.0f, 0.0f, -1.0f };
    }
    QrDtalGroupUploadInfo grp = {};
    grp.uniqueID = 40000u;
    grp.color = { { 12.0f, 10.0f, 6.0f } };
    grp.center = { 3.5f, 1.2f, 4.0f };
    grp.normal = { 0.0f, 0.0f, -1.0f };
    grp.boundsMin = { 1.9f, 0.9f, 3.9f };
    grp.boundsMax = { 6.0f, 1.6f, 4.1f };
    grp.material = runner.AccentMat();
    grp.area = 0.5f;
    grp.meanEmiss = 1.0f;
    grp.angleOuter = 1.2f;
    grp.reach = 16.0f;
    grp.estimatedPower = 50.0f;
    grp.boundsRadius = 2.5f;
    grp.memberBase = 0u;
    grp.memberCount = 4u;
    grp.lightShafts = QR_TRUE;
    grp.lightShaftsPower = 1.5f;
    grp.lightShaftsDistance = 12.0f;
    grp.lightShaftsFalloff = 1.0f;
    QrDtalGroupUploadBatch batch = { 1u, &grp, 4u, members.data() };
    qrUploadDtalGroups(runner.Instance(), &batch);
}

FrameToggleState BuildLightingChaosConfig(uint32_t f, QrCubemap cubemap, uint32_t nLights)
{
    static constexpr QrSkyType kSkyTypes[4] = {
        QR_SKY_TYPE_COLOR,
        QR_SKY_TYPE_PROCEDURAL,
        QR_SKY_TYPE_CUBEMAP,
        QR_SKY_TYPE_RASTERIZED_GEOMETRY,
    };
    FrameToggleState cfg = {};
    cfg.skyType = kSkyTypes[f % 4u];
    cfg.skyCubemap = cubemap;
    cfg.lightShafts = (f % 3u) != 0u;
    cfg.lightShaftsResolution = (f % 3u);
    cfg.cloudsQuality = f % 4u;
    cfg.restir = (f % 2u) == 1u;
    cfg.froxels = (f % 3u) == 1u;
    cfg.finalGather = (f % 2u) == 0u;
    cfg.finalGatherQuality = (f % 3u == 0u) ? 1u : 0u;
    cfg.ssdo = (f % 4u) != 0u;
    cfg.denoiserEnabled = (f % 5u) != 0u;
    cfg.albedoWhite = (f % 6u) == 5u;
    cfg.lightGrid = (nLights > 0u);
    cfg.lightVolume = (f % 5u) != 0u;
    FillLocalLightVolumes(cfg, (f % 4u == 1u) ? 32u : ((f % 4u == 2u) ? 16u : 0u));
    cfg.radianceCache = (f % 2u) == 1u;
    cfg.asyncCompute = (f % 2u) == 0u;
    cfg.lightStyleScale = (f & 1u) ? 1.4f : 0.4f;
    return cfg;
}

bool RunScenarioLightingChaos(ChaosGpuRunner &runner, const CliOptions &opts)
{
    QrCubemap cubemap = QR_EMPTY_CUBEMAP;
    if (!CreateChaosLightingCubemap(runner, cubemap))
    {
        return false;
    }

    const std::array<uint32_t, 6> counts = { 0u, 512u, 0u, 3000u, 1u, 4090u };
    const auto t0 = std::chrono::steady_clock::now();

    for (uint32_t f = 0u; ShouldKeepGoing(f, 40u, opts.soakSeconds, t0); ++f)
    {
        if (!runner.BeginFrame())
        {
            return false;
        }
        const uint32_t nLights = counts[f % counts.size()];
        const uint32_t workerCount = std::min<uint32_t>(runner.Workers(), QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS);
        std::atomic<bool> failed{ false };
        std::vector<std::thread> threads;
        threads.reserve(workerCount + 2u);
        for (uint32_t w = 0u; w < workerCount; ++w)
        {
            threads.emplace_back([&, w]() {
                UploadLightingChaosWorkerLights(runner, w, workerCount, nLights, f, failed);
            });
        }
        threads.emplace_back([&]() { UploadLightingChaosFog(runner, f); });
        threads.emplace_back([&]() { UploadLightingChaosDtal(runner); });
        for (std::thread &th : threads)
        {
            th.join();
        }
        if (failed.load(std::memory_order_acquire) ||
            !CheckQr(qrFlushDeferredLightUploads(runner.Instance()), "qrFlushDeferredLightUploads") ||
            !UploadPolyAndAreaLights(runner, f))
        {
            return false;
        }
        if ((f & 1u) == 0u)
        {
            runner.UploadDefaultSun();
        }

        const FrameToggleState cfg = BuildLightingChaosConfig(f, cubemap, nLights);
        if (cfg.skyType == QR_SKY_TYPE_RASTERIZED_GEOMETRY && !UploadRasterSkyQuad(runner))
        {
            return false;
        }
        if (!runner.DrawFrame(f, cfg))
        {
            return false;
        }
    }
    return true;
}

struct MaterialRacePools
{
    std::array<uint8_t, 16> pxA = { 255u, 40u, 40u, 255u, 40u, 255u, 40u, 255u, 40u, 40u, 255u, 255u, 255u, 255u, 255u, 255u };
    std::array<uint8_t, 16> pxB = { 40u, 200u, 255u, 255u, 255u, 200u, 40u, 255u, 200u, 40u, 255u, 255u, 20u, 20u, 20u, 255u };
    std::vector<QrMaterial> stable = std::vector<QrMaterial>(32u, QR_NO_MATERIAL);
    std::vector<QrMaterial> updatable = std::vector<QrMaterial>(16u, QR_NO_MATERIAL);
    std::vector<QrMaterial> anim = std::vector<QrMaterial>(8u, QR_NO_MATERIAL);
};

bool InitMaterialRacePools(ChaosGpuRunner &runner, MaterialRacePools &pools)
{
    for (uint32_t i = 0u; i < 32u; ++i)
    {
        QrMaterialCreateInfo ci = {};
        ci.size = { 2u, 2u };
        ci.textures.pDataAlbedoAlpha = (i & 1u) ? pools.pxA.data() : pools.pxB.data();
        if (!CheckQr(qrCreateMaterial(runner.Instance(), &ci, &pools.stable[i]), "stablePool"))
        {
            return false;
        }
        runner.TrackOwnedMaterial(pools.stable[i]);
    }
    for (uint32_t i = 0u; i < 16u; ++i)
    {
        QrMaterialCreateInfo ci = {};
        ci.flags = QR_MATERIAL_CREATE_UPDATEABLE_BIT;
        ci.size = { 2u, 2u };
        ci.textures.pDataAlbedoAlpha = pools.pxA.data();
        if (!CheckQr(qrCreateMaterial(runner.Instance(), &ci, &pools.updatable[i]), "updatablePool"))
        {
            return false;
        }
        runner.TrackOwnedMaterial(pools.updatable[i]);
    }
    for (uint32_t i = 0u; i < 8u; ++i)
    {
        QrMaterialCreateInfo frames[4] = {};
        for (uint32_t k = 0u; k < 4u; ++k)
        {
            frames[k].size = { 2u, 2u };
            frames[k].textures.pDataAlbedoAlpha = (k & 1u) ? pools.pxA.data() : pools.pxB.data();
        }
        QrAnimatedMaterialCreateInfo aci = { 4u, frames };
        if (!CheckQr(qrCreateAnimatedMaterial(runner.Instance(), &aci, &pools.anim[i]), "animPool"))
        {
            return false;
        }
        runner.TrackOwnedMaterial(pools.anim[i]);
    }
    return true;
}

void RunMaterialRaceDrawWorker(ChaosGpuRunner &runner,
                               const MaterialRacePools &pools,
                               const std::array<QrVertex, 3> &verts,
                               const std::array<uint32_t, 3> &indices,
                               uint32_t r,
                               uint32_t f)
{
    for (uint32_t idx = 0u; idx < 96u; ++idx)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = kDynamicUidBase + 30000u + uint64_t(r) * 1000u + idx;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = 3u;
        g.pVertices = verts.data();
        g.indexCount = 3u;
        g.pIndices = indices.data();
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        const uint32_t slot = (idx + f) % 56u;
        g.geomMaterial.layerMaterials[0] = (slot < 32u) ? pools.stable[slot]
                                                        : (slot < 48u ? pools.updatable[slot - 32u] : pools.anim[slot - 48u]);
        g.transform = MakeTranslationTransform(float(idx % 12u) * 0.4f, float(r) - 1.5f, 0.7f);
        qrUploadGeometry(runner.Instance(), &g);
    }
}

void RunMaterialRaceChurnWorker(ChaosGpuRunner &runner, const MaterialRacePools &pools, uint32_t c, uint32_t f)
{
    std::vector<QrMaterial> created;
    created.reserve(24u);
    for (uint32_t k = 0u; k < 24u; ++k)
    {
        QrMaterialCreateInfo ci = {};
        ci.size = { 2u, 2u };
        ci.textures.pDataAlbedoAlpha = ((k + c) & 1u) ? pools.pxA.data() : pools.pxB.data();
        QrMaterial m = QR_NO_MATERIAL;
        if (qrCreateMaterial(runner.Instance(), &ci, &m) == QR_SUCCESS)
        {
            created.push_back(m);
        }
    }
    for (uint32_t a = 0u; a < 8u; ++a)
    {
        qrChangeAnimatedMaterialFrame(runner.Instance(), pools.anim[a], (f + a + c) % 4u);
    }
    for (uint32_t u = 0u; u < 16u; ++u)
    {
        QrMaterialUpdateInfo mui = {};
        mui.target = pools.updatable[u];
        mui.textures.pDataAlbedoAlpha = ((f + u + c) & 1u) ? pools.pxB.data() : pools.pxA.data();
        qrUpdateMaterialContents(runner.Instance(), &mui);
    }
    for (QrMaterial m : created)
    {
        qrDestroyMaterial(runner.Instance(), m);
    }
}

bool RunScenarioMaterialRace(ChaosGpuRunner &runner, const CliOptions &opts)
{
    MaterialRacePools pools;
    if (!InitMaterialRacePools(runner, pools))
    {
        return false;
    }

    std::array<QrVertex, 3> verts = {};
    std::array<uint32_t, 3> indices = {};
    MakeTriangleMesh(verts, indices, 0.3f);
    const auto t0 = std::chrono::steady_clock::now();

    for (uint32_t f = 0u; ShouldKeepGoing(f, 40u, opts.soakSeconds, t0); ++f)
    {
        if (!runner.BeginFrame())
        {
            return false;
        }

        std::atomic<bool> stopHdr{ false };
        BarrierGate startGate(4u);
        std::vector<std::thread> workers;
        workers.reserve(4u);
        for (uint32_t r = 0u; r < 2u; ++r)
        {
            workers.emplace_back([&, r]() {
                startGate.Wait();
                RunMaterialRaceDrawWorker(runner, pools, verts, indices, r, f);
            });
        }
        for (uint32_t c = 0u; c < 2u; ++c)
        {
            workers.emplace_back([&, c]() {
                startGate.Wait();
                RunMaterialRaceChurnWorker(runner, pools, c, f);
            });
        }
        for (std::thread &th : workers)
        {
            th.join();
        }

        std::thread hdrThread([&]() {
            QrHdrDisplayStatus status = {};
            while (!stopHdr.load(std::memory_order_acquire))
            {
                qrGetHdrDisplayStatus(runner.Instance(), &status);
            }
        });
        FrameToggleState cfg = {};
        cfg.restir = true;
        cfg.finalGather = true;
        cfg.ssdo = true;
        const bool drawn = runner.UploadDefaultSun() && runner.UploadDefaultPointLight() && runner.DrawFrame(f, cfg);
        stopHdr.store(true, std::memory_order_release);
        hdrThread.join();
        if (!drawn)
        {
            return false;
        }
    }
    return true;
}

bool PrepareLifecycleWindowAndShot(ChaosGpuRunner &runner, uint32_t f, const std::string &shotPath)
{
    static constexpr uint32_t kWidths[5] = { 480u, 640u, 320u, 800u, 480u };
    static constexpr uint32_t kHeights[5] = { 270u, 360u, 180u, 450u, 270u };
    if ((f == 15u || f == 35u) && !runner.UploadBaseStaticWorld(true))
    {
        return false;
    }
    if ((f % 4u) == 0u)
    {
        const uint32_t idx = (f / 4u) % 5u;
        runner.WindowRef().Resize(kWidths[idx], kHeights[idx]);
    }
    if (!runner.BeginFrame())
    {
        return false;
    }
    if ((f % 4u) == 2u)
    {
        const uint32_t midIdx = (f / 2u + 1u) % 5u;
        runner.WindowRef().Resize(kWidths[midIdx], kHeights[midIdx]);
    }
    if (f == 18u || f == 40u)
    {
        qrRequestScreenshot(runner.Instance(), shotPath.c_str());
    }
    return true;
}

bool ExecuteLifecycleDrawAndReadback(ChaosGpuRunner &runner, uint32_t f, bool fsrAvail)
{
    FrameToggleState cfg = {};
    cfg.asyncCompute = true;
    cfg.ssdo = true;
    cfg.finalGather = true;
    cfg.restir = true;
    cfg.lightGrid = true;
    cfg.renderUiOnly = (f % 7u) == 3u;
    cfg.fsr3 = fsrAvail && ((f % 6u) >= 3u);
    cfg.resolutionMode = ((f % 5u) == 4u) ? QR_RENDER_RESOLUTION_MODE_QUALITY : QR_RENDER_RESOLUTION_MODE_CUSTOM;
    if (f == 10u || f == 11u)
    {
        cfg.cameraTeleportOffset = 3.2f;
    }
    else if (f == 30u || f == 31u)
    {
        cfg.cameraTeleportOffset = 135.0f;
    }
    if (!runner.UploadDefaultSun() || !runner.UploadDefaultPointLight() || !runner.DrawFrame(f, cfg))
    {
        return false;
    }
    if (f == 22u || f == 45u)
    {
        uint32_t rf = f + 1u;
        FrameToggleState rbCfg = cfg;
        rbCfg.renderUiOnly = false;
        return runner.RunReadbackPump(rf, rbCfg);
    }
    return true;
}

bool RunScenarioLifecycleResizeReload(ChaosGpuRunner &runner, const CliOptions &opts)
{
    const bool fsrAvail = (qrIsRenderUpscaleTechniqueAvailable(runner.Instance(), QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3) == QR_TRUE);
    const std::string shotPath = "/tmp/qray_chaos_lifecycle_shot.png";
    std::error_code ec;
    std::filesystem::remove(shotPath, ec);
    const auto t0 = std::chrono::steady_clock::now();

    for (uint32_t f = 0u; ShouldKeepGoing(f, 50u, opts.soakSeconds, t0); ++f)
    {
        if (!PrepareLifecycleWindowAndShot(runner, f, shotPath) ||
            !ExecuteLifecycleDrawAndReadback(runner, f, fsrAvail))
        {
            return false;
        }
    }
    std::filesystem::remove(shotPath, ec);
    return true;
}

void UploadRasterSaturationBatch(ChaosGpuRunner &runner)
{
    std::array<QrVertex, 600> verts = {};
    std::array<uint32_t, 900> indices = {};
    for (uint32_t q = 0u; q < 150u; ++q)
    {
        const uint32_t vb = q * 4u;
        const std::array<float, 3> satN = { 0.2f, 0.5f, 0.0f };
        verts[vb + 0u] = MakeVertex({ 2.0f + float(q % 10u) * 0.1f, -0.5f, 1.0f }, satN, 0.0f, 0.0f);
        verts[vb + 1u] = MakeVertex({ 2.05f + float(q % 10u) * 0.1f, -0.5f, 1.0f }, satN, 1.0f, 0.0f);
        verts[vb + 2u] = MakeVertex({ 2.05f + float(q % 10u) * 0.1f, -0.45f, 1.05f }, satN, 1.0f, 1.0f);
        verts[vb + 3u] = MakeVertex({ 2.0f + float(q % 10u) * 0.1f, -0.45f, 1.05f }, satN, 0.0f, 1.0f);
        for (uint32_t k = 0u; k < 4u; ++k)
        {
            verts[vb + k].texCoordLayer1[0] = 0.7f;
            verts[vb + k].texCoordLayer1[1] = 1.0f;
        }
        const uint32_t ib = q * 6u;
        indices[ib + 0u] = vb + 0u;
        indices[ib + 1u] = vb + 1u;
        indices[ib + 2u] = vb + 2u;
        indices[ib + 3u] = vb + 0u;
        indices[ib + 4u] = vb + 2u;
        indices[ib + 5u] = vb + 3u;
    }

    float viewProj[16] = {};
    const float eye[3] = { -1.8f, -0.8f, 2.0f };
    const float target[3] = { 5.0f, 0.2f, 1.2f };
    float view[16] = {}, proj[16] = {};
    LookAtRhZUp(eye, target, view);
    BuildPerspectiveZeroToOne(1.04719755f, 16.0f / 9.0f, 0.1f, 200.0f, proj);
    MulMat4(proj, view, viewProj);

    const QrViewport vp = { 0.0f, 0.0f, float(runner.WindowRef().width), float(runner.WindowRef().height), 0.0f, 1.0f };
    for (uint32_t batch = 0u; batch < 115u; ++batch)
    {
        QrRasterizedGeometryUploadInfo info = {};
        info.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        info.vertexCount = 600u;
        info.pVertices = verts.data();
        info.indexCount = 900u;
        info.pIndices = indices.data();
        info.transform = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
        info.color = { 0.8f, 0.8f, 0.8f, 0.6f };
        info.texCoordScale[0] = 1.0f;
        info.texCoordScale[1] = 1.0f;
        info.material = runner.CheckerMat();
        info.pipelineState = (batch < 20u)
            ? (QR_RASTERIZED_GEOMETRY_STATE_SMOKE | QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
               QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST)
            : (QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST);
        info.blendFuncSrc = QR_BLEND_FACTOR_SRC_ALPHA;
        info.blendFuncDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
        info.smokeNoise = { 0.35f, 0.35f, 0.35f, 0.4f };
        info.smokeLook = { 1.0f, 0.8f, 0.5f, 1.2f };
        qrUploadRasterizedGeometry(runner.Instance(), &info, viewProj, &vp);
    }

    std::array<QrParticlePoint, 512> pts = {};
    for (uint32_t i = 0u; i < 512u; ++i)
    {
        pts[i].position[0] = 3.0f + float(i % 16u) * 0.1f;
        pts[i].position[1] = -1.0f + float((i / 16u) % 16u) * 0.1f;
        pts[i].position[2] = 1.0f;
        pts[i].packedColor = 0xCCFFFFFFu;
        pts[i].size = 0.1f;
    }
    for (uint32_t pBatch = 0u; pBatch < 10u; ++pBatch)
    {
        QrParticleUploadInfo pInfo = {};
        pInfo.pPoints = pts.data();
        pInfo.count = 512u;
        pInfo.material = runner.AccentMat();
        pInfo.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                               QR_RASTERIZED_GEOMETRY_STATE_PARTICLE | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
        pInfo.viewRight = { 0.0f, 1.0f, 0.0f };
        pInfo.viewUp = { 0.0f, 0.0f, 1.0f };
        qrUploadParticles(runner.Instance(), &pInfo);
    }
}

void UploadDtalSaturationBatch(ChaosGpuRunner &runner)
{
    std::vector<QrDtalMemberUpload> members(4200u);
    for (uint32_t m = 0u; m < 4200u; ++m)
    {
        members[m].A = { 2.0f + float(m % 16u) * 0.1f, 1.0f, 4.0f };
        members[m].B = { 2.1f + float(m % 16u) * 0.1f, 1.0f, 4.0f };
        members[m].C = { 2.0f + float(m % 16u) * 0.1f, 1.1f, 4.0f };
        members[m].area = 0.01f;
        members[m].numVerts = 3.0f;
        members[m].prob = 1.0f / 4200.0f;
        members[m].marginalProb = float(m + 1u) / 4200.0f;
        members[m].normal = { 0.0f, 0.0f, -1.0f };
    }
    QrDtalGroupUploadInfo grp = {};
    grp.uniqueID = 49000u;
    grp.color = { { 10.0f, 9.0f, 7.0f } };
    grp.center = { 3.5f, 1.2f, 4.0f };
    grp.normal = { 0.0f, 0.0f, -1.0f };
    grp.boundsMin = { 1.9f, 0.9f, 3.9f };
    grp.boundsMax = { 6.0f, 2.0f, 4.1f };
    grp.material = runner.AccentMat();
    grp.area = 0.5f;
    grp.meanEmiss = 1.0f;
    grp.angleOuter = 1.2f;
    grp.reach = 16.0f;
    grp.estimatedPower = 50.0f;
    grp.boundsRadius = 2.5f;
    grp.memberBase = 0u;
    grp.memberCount = 4200u;
    QrDtalGroupUploadBatch batch = { 1u, &grp, 4200u, members.data() };
    qrUploadDtalGroups(runner.Instance(), &batch);
}

bool SetupSaturationVolumes(ChaosGpuRunner &runner)
{
    std::vector<float> vfVecs(8u * 8u * 8u * 3u, 0.25f);
    QrVectorFieldCreateInfo vfInfo = { 8u, 8u, 8u, vfVecs.data() };
    QrVectorField vf = QR_EMPTY_VECTOR_FIELD;
    if (!CheckQr(qrCreateVectorField(runner.Instance(), &vfInfo, &vf), "qrCreateVectorField sat"))
    {
        return false;
    }
    runner.TrackOwnedVectorField(vf);

    std::array<QrVectorFieldVolume, QR_MAX_VECTOR_FIELD_VOLUMES> vfVols = {};
    for (uint32_t i = 0u; i < QR_MAX_VECTOR_FIELD_VOLUMES; ++i)
    {
        vfVols[i].field = vf;
        vfVols[i].kind = QR_VECTOR_FIELD_KIND_CURL_NOISE;
        vfVols[i].worldFromLocal = MakeScaleTranslateTransform(2.0f, 2.0f, 2.0f, 3.0f, 0.0f, 1.0f);
        vfVols[i].intensity = 1.0f;
        vfVols[i].maxSpeed = 5.0f;
    }
    std::vector<QrMediumVolume> medVols(QR_MAX_MEDIUM_VOLUMES);
    for (uint32_t i = 0u; i < QR_MAX_MEDIUM_VOLUMES; ++i)
    {
        medVols[i].worldFromLocal = MakeScaleTranslateTransform(1.0f, 1.0f, 1.0f, 3.0f, 0.0f, 1.0f);
        medVols[i].kind = QR_PARTICLE_MEDIUM_WATER;
    }
    qrSetVectorFieldVolumes(runner.Instance(), QR_MAX_VECTOR_FIELD_VOLUMES, vfVols.data());
    qrSetMediumVolumes(runner.Instance(), QR_MAX_MEDIUM_VOLUMES, medVols.data());
    return true;
}

void UploadSaturationLightsAndEntities(ChaosGpuRunner &runner, uint32_t f)
{
    const uint32_t sphCount = (f >= 4u) ? (QR_MAX_REGISTERED_LIGHTS + 2u) : (QR_MAX_REGISTERED_LIGHTS - 1u);
    for (uint32_t i = 0u; i < sphCount; ++i)
    {
        const uint32_t row = (i / 20u) % 20u;
        QrSphericalLightUploadInfo s = {};
        s.uniqueID = 50000u + i;
        s.color = { { 1.5f, 1.2f, 0.9f } };
        s.position = { -2.0f + float(i % 20u) * 0.4f, -3.0f + float(row) * 0.3f, 2.5f };
        s.radius = 0.12f;
        qrUploadSphericalLight(runner.Instance(), &s);
    }

    const uint32_t decalTarget = (f == 3u) ? 4097u : ((f >= 1u) ? 4096u : 512u);
    for (uint32_t d = 0u; d < decalTarget; ++d)
    {
        QrDecalUploadInfo dec = {};
        dec.transform = MakeScaleTranslateTransform(0.15f, 0.15f, 0.15f, 3.0f, -1.0f, 0.05f);
        dec.material = runner.AccentMat();
        dec.opacity = 0.75f;
        qrUploadDecal(runner.Instance(), &dec);
    }
    for (uint8_t p = 0u; p < 63u; ++p)
    {
        QrPortalUploadInfo pInfo = {};
        pInfo.portalIndex = p;
        pInfo.inPosition = { 3.0f, -2.0f + float(p) * 0.05f, 1.0f };
        pInfo.outPosition = { 5.0f, 0.0f, 2.0f };
        pInfo.outDirection = { -1.0f, 0.0f, 0.0f };
        pInfo.outUp = { 0.0f, 0.0f, 1.0f };
        qrUploadPortal(runner.Instance(), &pInfo);
    }
}

void UploadSaturationDynWorker(ChaosGpuRunner &runner,
                               const std::array<QrVertex, 3> &triVerts,
                               const std::array<uint32_t, 3> &triIndices,
                               uint32_t w,
                               uint32_t workerCount)
{
    for (uint32_t i = w; i < 12000u; i += workerCount)
    {
        const uint32_t row = (i / 20u) % 20u;
        QrGeometryUploadInfo g = {};
        g.uniqueID = kDynamicUidBase + 60000u + i;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = 3u;
        g.pVertices = triVerts.data();
        g.indexCount = 3u;
        g.pIndices = triIndices.data();
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = runner.CheckerMat();
        g.transform = MakeTranslationTransform(float(i % 20u) * 0.25f, float(row) * 0.2f - 2.0f, 0.5f);
        if (i >= 3500u)
        {
            g.instancedMeshKey = 0x2000u + uint64_t(i & 3u);
        }
        qrUploadGeometry(runner.Instance(), &g);
    }
}

bool DrawSaturationFrame(ChaosGpuRunner &runner, uint32_t f)
{
    QrFogVolume fogs[QR_MAX_FOG_VOLUMES] = {};
    for (uint32_t i = 0u; i < QR_MAX_FOG_VOLUMES; ++i)
    {
        fogs[i].pointA = { 1.0f, -2.0f, 0.2f };
        fogs[i].pointB = { 5.0f, 2.0f, 2.2f };
        fogs[i].color = { 0.5f, 0.5f, 0.5f };
        fogs[i].halfExtinctionDistance = 8.0f;
    }
    qrSetFogVolumes(runner.Instance(), QR_MAX_FOG_VOLUMES, fogs);

    FrameToggleState cfg = {};
    cfg.smoke = true;
    cfg.restir = true;
    cfg.froxels = true;
    cfg.finalGather = true;
    cfg.ssdo = true;
    cfg.lightGrid = true;
    cfg.decals = true;
    cfg.distCount = QR_MAX_DISTORTION_PRIMITIVES;
    for (uint32_t i = 0u; i < QR_MAX_DISTORTION_PRIMITIVES; ++i)
    {
        cfg.distPrims[i].type = QR_DISTORTION_TYPE_HEAT_HAZE;
        cfg.distPrims[i].position = { 3.5f, 0.0f, 1.0f };
        cfg.distPrims[i].axis = { 0.0f, 0.0f, 1.0f };
        cfg.distPrims[i].radius = 0.5f;
        cfg.distPrims[i].height = 0.8f;
        cfg.distPrims[i].strength = 0.1f;
        cfg.distPrims[i].fade = 1.0f;
    }
    cfg.screenDropCount = QR_MAX_SCREEN_LIQUID_DROPS;
    for (uint32_t i = 0u; i < QR_MAX_SCREEN_LIQUID_DROPS; ++i)
    {
        const uint32_t dropRow = i / 16u;
        cfg.screenDrops[i].x = -0.45f + float(i % 16u) * 0.06f;
        cfg.screenDrops[i].y = -0.3f + float(dropRow) * 0.2f;
        cfg.screenDrops[i].radius = 0.02f;
        cfg.screenDrops[i].trailLength = 0.05f;
        cfg.screenDrops[i].seed = float(i);
        cfg.screenDrops[i].kind = (i & 1u) ? QR_SCREEN_LIQUID_DROP_BLOOD : QR_SCREEN_LIQUID_DROP_ACID;
    }
    return runner.DrawFrame(f, cfg);
}

bool RunScenarioCapacitySaturation(ChaosGpuRunner &runner, const CliOptions &opts)
{
    if (!SetupSaturationVolumes(runner))
    {
        return false;
    }

    std::array<QrVertex, 3> triVerts = {};
    std::array<uint32_t, 3> triIndices = {};
    MakeTriangleMesh(triVerts, triIndices, 0.1f);
    const auto t0 = std::chrono::steady_clock::now();

    for (uint32_t f = 0u; ShouldKeepGoing(f, 6u, opts.soakSeconds, t0); ++f)
    {
        if (!runner.BeginFrame())
        {
            return false;
        }
        runner.UploadDefaultSun();
        UploadDtalSaturationBatch(runner);
        UploadSaturationLightsAndEntities(runner, f);

        const uint32_t workerCount = runner.Workers();
        std::vector<std::thread> threads;
        threads.reserve(workerCount);
        for (uint32_t w = 0u; w < workerCount; ++w)
        {
            threads.emplace_back([&, w]() {
                UploadSaturationDynWorker(runner, triVerts, triIndices, w, workerCount);
            });
        }
        for (std::thread &th : threads)
        {
            th.join();
        }
        UploadRasterSaturationBatch(runner);

        if (!DrawSaturationFrame(runner, f))
        {
            return false;
        }
    }

    uint32_t recoveryFrame = 10u;
    FrameToggleState cleanCfg = {};
    cleanCfg.lightGrid = true;
    cleanCfg.finalGather = true;
    qrSetFogVolumes(runner.Instance(), 0u, nullptr);
    return runner.RunReadbackPump(recoveryFrame, cleanCfg);
}

bool RunScenarioUidOverflow(ChaosGpuRunner &runner, const CliOptions &)
{
    if (!runner.BeginFrame())
    {
        return false;
    }

    std::array<QrVertex, 3> triVerts = {};
    std::array<uint32_t, 3> triIndices = {};
    MakeTriangleMesh(triVerts, triIndices, 0.05f);

    static constexpr QrGeometryPassThroughType kPass[4] = {
        QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
        QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,
        QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
        QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
    };
    static constexpr QrGeometryPrimaryVisibilityType kVis[3] = {
        QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
        QR_GEOMETRY_VISIBILITY_TYPE_WORLD_1,
        QR_GEOMETRY_VISIBILITY_TYPE_SKY,
    };

    uint64_t nextUid = kDynamicUidBase + 100000ull;
    for (uint32_t filterIdx = 0u; filterIdx < 12u; ++filterIdx)
    {
        const QrGeometryPassThroughType pt = kPass[filterIdx % 4u];
        const QrGeometryPrimaryVisibilityType pv = kVis[filterIdx / 4u];
        for (uint32_t item = 0u; item < 2500u; ++item)
        {
            QrGeometryUploadInfo g = {};
            g.uniqueID = nextUid++;
            g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
            g.passThroughType = pt;
            g.visibilityType = pv;
            g.vertexCount = 3u;
            g.pVertices = triVerts.data();
            g.indexCount = 3u;
            g.pIndices = triIndices.data();
            g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
            g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
            g.texCoordScale[0] = 1.0f;
            g.texCoordScale[1] = 1.0f;
            g.geomMaterial.layerMaterials[0] = runner.CheckerMat();
            g.transform = MakeTranslationTransform(3.0f, 0.0f, 1.0f);
            if (!CheckQr(qrUploadGeometry(runner.Instance(), &g), "qrUploadGeometry raw uid_overflow"))
            {
                return false;
            }
        }
    }

    for (uint32_t inst = 0u; inst < 4000u; ++inst)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = nextUid++;
        g.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
        g.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = 3u;
        g.pVertices = triVerts.data();
        g.indexCount = 3u;
        g.pIndices = triIndices.data();
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.texCoordScale[0] = 1.0f;
        g.texCoordScale[1] = 1.0f;
        g.geomMaterial.layerMaterials[0] = runner.AccentMat();
        g.transform = MakeTranslationTransform(3.5f, 0.0f, 1.0f);
        g.instancedMeshKey = 0x1001ull;
        if (!CheckQr(qrUploadGeometry(runner.Instance(), &g), "qrUploadGeometry instanced uid_overflow"))
        {
            return false;
        }
    }

    FrameToggleState cfg = {};
    cfg.lightGrid = true;
    return runner.UploadDefaultSun() && runner.UploadDefaultPointLight() && runner.DrawFrame(0u, cfg);
}

using ScenarioFn = bool (*)(ChaosGpuRunner &, const CliOptions &);

struct ScenarioEntry
{
    const char *name;
    ScenarioFn fn;
    bool overrideRedirectWindow;
};

bool UploadStaticWithTrackedWall(ChaosGpuRunner &runner, QrMaterial wallMat, bool reuploadBase)
{
    if (reuploadBase && !runner.UploadBaseStaticWorld(true))
    {
        return false;
    }
    const float w0[3] = { 2.0f, -2.5f, 0.2f }, w1[3] = { 4.0f, -2.5f, 0.2f };
    const float w2[3] = { 4.0f, -2.5f, 2.2f }, w3[3] = { 2.0f, -2.5f, 2.2f };
    const float nY[3] = { 0.0f, 1.0f, 0.0f };
    if (!CheckQr(qrBeginStaticGeometries(runner.Instance()), "qrBeginStaticGeometries wall"))
    {
        return false;
    }
    const QrTransform id = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
    if (!runner.UploadQuad(17u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, w0, w1, w2, w3, nY, wallMat, id))
    {
        return false;
    }
    return CheckQr(qrSubmitStaticGeometries(runner.Instance()), "qrSubmitStaticGeometries wall");
}

void RunBgMatChurnThread(ChaosGpuRunner &runner,
                           QrMaterial staticWallMat,
                           const std::array<uint8_t, 16> &pxA,
                           const std::array<uint8_t, 16> &pxB,
                           std::atomic<bool> &stop,
                           std::atomic<uint32_t> &frameCounter)
{
    uint32_t iter = 0u;
    uint32_t lastFrame = 0u;
    uint32_t createdThisFrame = 0u;
    while (!stop.load(std::memory_order_acquire))
    {
        QrMaterialUpdateInfo mui = {};
        mui.target = staticWallMat;
        mui.textures.pDataAlbedoAlpha = (iter & 1u) ? pxB.data() : pxA.data();
        qrUpdateMaterialContents(runner.Instance(), &mui);

        const uint32_t curFrame = frameCounter.load(std::memory_order_acquire);
        if (curFrame != lastFrame)
        {
            lastFrame = curFrame;
            createdThisFrame = 0u;
        }
        if (createdThisFrame < 64u)
        {
            QrMaterialCreateInfo tmpCi = {};
            tmpCi.size = { 2u, 2u };
            tmpCi.textures.pDataAlbedoAlpha = (iter & 1u) ? pxA.data() : pxB.data();
            QrMaterial tmp = QR_NO_MATERIAL;
            if (qrCreateMaterial(runner.Instance(), &tmpCi, &tmp) == QR_SUCCESS)
            {
                qrDestroyMaterial(runner.Instance(), tmp);
                createdThisFrame++;
            }
        }
        iter++;
    }
}

void UploadBgEnvDtal(ChaosGpuRunner &runner)
{
    std::array<QrDtalMemberUpload, 2> members = {};
    members[0].A = { 2.0f, 1.0f, 4.0f };
    members[0].B = { 2.5f, 1.0f, 4.0f };
    members[0].C = { 2.0f, 1.5f, 4.0f };
    members[0].area = 0.125f;
    members[0].numVerts = 3.0f;
    members[0].prob = 0.5f;
    members[0].marginalProb = 0.5f;
    members[0].normal = { 0.0f, 0.0f, -1.0f };
    members[1] = members[0];
    members[1].marginalProb = 1.0f;
    QrDtalGroupUploadInfo grp = {};
    grp.uniqueID = 41000u;
    grp.color = { { 8.0f, 7.0f, 5.0f } };
    grp.center = { 3.5f, 1.2f, 4.0f };
    grp.normal = { 0.0f, 0.0f, -1.0f };
    grp.boundsMin = { 1.9f, 0.9f, 3.9f };
    grp.boundsMax = { 5.0f, 1.6f, 4.1f };
    grp.material = runner.AccentMat();
    grp.area = 0.25f;
    grp.meanEmiss = 1.0f;
    grp.angleOuter = 1.2f;
    grp.reach = 14.0f;
    grp.estimatedPower = 30.0f;
    grp.boundsRadius = 2.0f;
    grp.memberBase = 0u;
    grp.memberCount = 2u;
    QrDtalGroupUploadBatch batch = { 1u, &grp, 2u, members.data() };
    qrUploadDtalGroups(runner.Instance(), &batch);
}

void RunBgEnvChurnThread(ChaosGpuRunner &runner, std::atomic<bool> &stop)
{
    uint32_t iter = 0u;
    while (!stop.load(std::memory_order_acquire))
    {
        QrFogVolume fogs[2] = {};
        fogs[0].pointA = { 1.0f, -3.0f, 0.2f };
        fogs[0].pointB = { 5.0f, 3.0f, 2.2f };
        fogs[0].color = { 0.4f, 0.5f, 0.6f };
        fogs[0].halfExtinctionDistance = 10.0f;
        fogs[1] = fogs[0];
        qrSetFogVolumes(runner.Instance(), (iter & 1u) ? 2u : 0u, fogs);

        const QrFloat3D wind = { float(iter & 3u) * 0.25f, 0.5f, 0.1f };
        qrSetSmokeWindDirection(runner.Instance(), &wind);
        qrSetSmokeRenderMode(runner.Instance(), (iter & 1u) ? QR_SMOKE_RENDER_MODE_VOLUMETRIC : QR_SMOKE_RENDER_MODE_LEGACY);
        UploadBgEnvDtal(runner);

        QrScreenLiquidSplashInfo splash = {};
        splash.kind = (iter & 1u) ? QR_SCREEN_LIQUID_DROP_BLOOD : QR_SCREEN_LIQUID_DROP_ACID;
        splash.count = 4u;
        splash.sizeScale = 1.0f;
        qrAddScreenLiquidSplash(runner.Instance(), &splash);
        if ((iter % 16u) == 0u)
        {
            qrTriggerScreenLiquidEmerge(runner.Instance(), QR_SCREEN_LIQUID_EMERGE_WATER);
        }
        QrScreenLiquidsStatus liqStatus = {};
        qrGetScreenLiquidsStatus(runner.Instance(), &liqStatus);
        iter++;
    }
}

void RunBgQueryThread(ChaosGpuRunner &runner,
                      const std::string &shotPath,
                      std::atomic<bool> &stop,
                      std::atomic<uint64_t> &activeRequestId)
{
    uint32_t iter = 0u;
    while (!stop.load(std::memory_order_acquire))
    {
        const uint64_t req = activeRequestId.load(std::memory_order_acquire);
        if (req != 0u)
        {
            QrBool32 done = QR_FALSE;
            qrGetFrameReadbackStatus(runner.Instance(), req, &done);
        }
        if ((iter % 250u) == 0u)
        {
            qrRequestScreenshot(runner.Instance(), shotPath.c_str());
        }
        QrFrameStats stats = {};
        qrGetFrameStatsEx(runner.Instance(), &stats);
        QrHdrDisplayStatus hdr = {};
        qrGetHdrDisplayStatus(runner.Instance(), &hdr);
        iter++;
    }
}

void MaybeRequestBgReadback(ChaosGpuRunner &runner,
                            uint32_t f,
                            std::vector<uint8_t> &dummyRb,
                            std::atomic<uint64_t> &activeRequestId)
{
    if ((f % 10u) != 1u)
    {
        return;
    }
    uint32_t rw = 0u, rh = 0u, rp = 0u;
    uint64_t rsz = 0u;
    if (qrGetFrameReadbackRequirements(runner.Instance(), QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE, &rw, &rh, &rp, &rsz) != QR_SUCCESS)
    {
        return;
    }
    dummyRb.resize(size_t(rsz));
    QrFrameReadbackInfo rb = {};
    rb.width = rw;
    rb.height = rh;
    rb.rowPitch = rp;
    rb.bufferSize = rsz;
    rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
    rb.includeUi = QR_TRUE;
    rb.pDst = dummyRb.data();
    rb.frameId = QR_FRAME_ID_LATEST;
    uint64_t reqId = 0u;
    if (qrRequestFrameReadback(runner.Instance(), &rb, &reqId) == QR_SUCCESS)
    {
        activeRequestId.store(reqId, std::memory_order_release);
    }
}

bool RunScenarioBackgroundDrawRace(ChaosGpuRunner &runner, const CliOptions &opts)
{
    const std::array<uint8_t, 16> pxA = { 240u, 80u, 40u, 255u, 40u, 240u, 80u, 255u, 80u, 40u, 240u, 255u, 255u, 255u, 255u, 255u };
    const std::array<uint8_t, 16> pxB = { 40u, 180u, 240u, 255u, 240u, 180u, 40u, 255u, 180u, 40u, 240u, 255u, 30u, 30u, 30u, 255u };

    QrMaterialCreateInfo wallCi = {};
    wallCi.flags = QR_MATERIAL_CREATE_UPDATEABLE_BIT;
    wallCi.size = { 2u, 2u };
    wallCi.textures.pDataAlbedoAlpha = pxA.data();
    QrMaterial staticWallMat = QR_NO_MATERIAL;
    if (!CheckQr(qrCreateMaterial(runner.Instance(), &wallCi, &staticWallMat), "qrCreateMaterial wallMat"))
    {
        return false;
    }
    runner.TrackOwnedMaterial(staticWallMat);
    if (!UploadStaticWithTrackedWall(runner, staticWallMat, false))
    {
        return false;
    }

    const std::string shotPath = "/tmp/qray_chaos_bg_shot.png";
    std::error_code ec;
    std::filesystem::remove(shotPath, ec);

    std::atomic<bool> stop{ false };
    std::atomic<uint64_t> activeRequestId{ 0u };
    std::atomic<uint32_t> frameCounter{ 0u };

    std::thread matThread([&]() { RunBgMatChurnThread(runner, staticWallMat, pxA, pxB, stop, frameCounter); });
    std::thread envThread([&]() { RunBgEnvChurnThread(runner, stop); });
    std::thread queryThread([&]() { RunBgQueryThread(runner, shotPath, stop, activeRequestId); });

    bool loopOk = true;
    const auto t0 = std::chrono::steady_clock::now();
    std::vector<uint8_t> dummyRb;
    for (uint32_t f = 0u; ShouldKeepGoing(f, 40u, opts.soakSeconds, t0); ++f)
    {
        if ((f == 18u && !UploadStaticWithTrackedWall(runner, staticWallMat, true)) || !runner.BeginFrame())
        {
            loopOk = false;
            break;
        }
        frameCounter.fetch_add(1u, std::memory_order_release);
        MaybeRequestBgReadback(runner, f, dummyRb, activeRequestId);

        FrameToggleState cfg = {};
        cfg.restir = true;
        cfg.finalGather = true;
        cfg.ssdo = true;
        cfg.lightGrid = true;
        if (!runner.UploadDefaultSun() || !runner.UploadDefaultPointLight() || !runner.DrawFrame(f, cfg))
        {
            loopOk = false;
            break;
        }
    }

    stop.store(true, std::memory_order_release);
    matThread.join();
    envThread.join();
    queryThread.join();
    std::filesystem::remove(shotPath, ec);
    if (!loopOk)
    {
        return false;
    }

    uint32_t recoveryFrame = 45u;
    FrameToggleState cleanCfg = {};
    cleanCfg.lightGrid = true;
    return runner.RunReadbackPump(recoveryFrame, cleanCfg);
}

bool RunMinimizeCycle(ChaosGpuRunner &runner, uint32_t cycle, const FrameToggleState &cfg)
{
    if (!runner.StartFrameOnly())
    {
        return false;
    }
    // Trigger recreatePending during AcquireFrameOnly without renderUiOnly.
    runner.WindowRef().Resize(320u + cycle * 16u, 180u);
    if (!runner.AcquireFrameOnly())
    {
        return false;
    }
    // Unmap/iconify mid-frame before DrawFrame so CompleteAcquireForPresent / AcquireImage(true) sees hidden/0-extent surface.
    runner.WindowRef().SetMapped(false);
    runner.WindowRef().Iconify();
    if (cycle == 1u)
    {
        runner.WindowRef().ResizeRaw(1u, 1u);
    }

    if (!runner.UploadDefaultSun() || !runner.UploadDefaultPointLight())
    {
        return false;
    }
    // Acceptable outcomes: QR_SUCCESS or graceful non-aborting error (e.g. QR_WRONG_FUNCTION_CALL), never crash/assert/VUID.
    (void)runner.DrawFrameRaw(10u + cycle, cfg);

    runner.WindowRef().SetMapped(true);
    runner.WindowRef().Resize(kDefaultWidth, kDefaultHeight);
    return true;
}

bool RunScenarioMinimizeAsyncAbort(ChaosGpuRunner &runner, const CliOptions &)
{
    FrameToggleState cfg = {};
    cfg.asyncCompute = true;
    cfg.ssdo = true;
    cfg.finalGather = true;
    cfg.restir = true;
    cfg.lightGrid = true;

    for (uint32_t f = 0u; f < 8u; ++f)
    {
        if (!runner.BeginFrame() || !runner.UploadDefaultSun() || !runner.UploadDefaultPointLight() ||
            !runner.DrawFrame(f, cfg))
        {
            return false;
        }
    }

    for (uint32_t cycle = 0u; cycle < 3u; ++cycle)
    {
        if (!RunMinimizeCycle(runner, cycle, cfg))
        {
            return false;
        }
    }

    for (uint32_t r = 0u; r < 16u; ++r)
    {
        if (!runner.BeginFrame() || !runner.UploadDefaultSun() || !runner.UploadDefaultPointLight() ||
            !runner.DrawFrame(20u + r, cfg))
        {
            return false;
        }
    }
    uint32_t rf = 40u;
    return runner.RunReadbackPump(rf, cfg);
}

constexpr std::array<ScenarioEntry, 10> kScenarios = {{
    { "lazy_trap",               RunScenarioLazyTrap,               true },
    { "thousand_models",         RunScenarioThousandModels,         true },
    { "gpu_particle_flood",      RunScenarioGpuParticleFlood,       true },
    { "lighting_chaos",          RunScenarioLightingChaos,          true },
    { "material_race",           RunScenarioMaterialRace,           true },
    { "lifecycle_resize_reload", RunScenarioLifecycleResizeReload,  true },
    { "capacity_saturation",     RunScenarioCapacitySaturation,     true },
    { "uid_overflow",            RunScenarioUidOverflow,            true },
    { "background_draw_race",    RunScenarioBackgroundDrawRace,     true },
    { "minimize_async_abort",    RunScenarioMinimizeAsyncAbort,     false },
}};

bool ParseCli(int argc, char **argv, CliOptions &opts)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <shader-dir> [--scenario <name|all>] [--mode <parallel|single|both>] [--soak <sec>] [--seed <u32>] [--workers <u32>]\n", argv[0]);
        return false;
    }
    opts.shaderDir = argv[1];
    for (int i = 2; i + 1 < argc; ++i)
    {
        if (std::strcmp(argv[i], "--scenario") == 0)
        {
            opts.scenario = argv[++i];
        }
        else if (std::strcmp(argv[i], "--mode") == 0)
        {
            opts.mode = argv[++i];
        }
        else if (std::strcmp(argv[i], "--soak") == 0)
        {
            opts.soakSeconds = std::max(0.0, std::atof(argv[++i]));
        }
        else if (std::strcmp(argv[i], "--seed") == 0)
        {
            opts.seed = uint32_t(std::strtoul(argv[++i], nullptr, 10));
        }
        else if (std::strcmp(argv[i], "--workers") == 0)
        {
            opts.workers = std::max(1u, uint32_t(std::atoi(argv[++i])));
        }
    }
    return true;
}

bool RunScenarioEntry(const ScenarioEntry &entry, const CliOptions &runOpts,
                      bool parallel, const char *validationCfgPath)
{
    const char *modeLabel = parallel ? "parallel" : "single";
    std::printf("=== RUNNING [%s | %s] ===\n", entry.name, modeLabel);
    std::fflush(stdout);
    ChaosGpuRunner runner(runOpts.shaderDir, parallel, runOpts.workers, runOpts.seed, validationCfgPath);
    if (!runner.Init(entry.overrideRedirectWindow))
    {
        std::fprintf(stderr, "FAIL [%s | %s]: Init failed\n", entry.name, modeLabel);
        return false;
    }
    const bool ok = entry.fn(runner, runOpts);
    const uint32_t valErrs = runner.ValidationErrors();
    const uint32_t printRaces = runner.ReentrancyOverlaps();
    if (!ok || valErrs > 0u || printRaces > 0u)
    {
        std::fprintf(stderr, "FAIL [%s | %s]: ok=%d validationErrors=%u loggerOverlaps=%u\n",
                     entry.name, modeLabel, ok ? 1 : 0, valErrs, printRaces);
        return false;
    }
    std::printf("PASS [%s | %s]: validationErrors=0 loggerOverlaps=0\n", entry.name, modeLabel);
    return true;
}

bool RunOneMode(const CliOptions &opts, bool parallel, const char *validationCfgPath, double modeSoakBudget)
{
    if (opts.scenario != "all")
    {
        for (const ScenarioEntry &entry : kScenarios)
        {
            if (opts.scenario == entry.name)
            {
                return RunScenarioEntry(entry, opts, parallel, validationCfgPath);
            }
        }
        std::fprintf(stderr, "Unknown --scenario '%s'\n", opts.scenario.c_str());
        return false;
    }

    if (modeSoakBudget <= 0.0)
    {
        bool allPassed = true;
        for (const ScenarioEntry &entry : kScenarios)
        {
            allPassed = RunScenarioEntry(entry, opts, parallel, validationCfgPath) && allPassed;
        }
        return allPassed;
    }

    CliOptions sliceOpts = opts;
    sliceOpts.soakSeconds = 0.0;
    const auto soakStart = std::chrono::steady_clock::now();
    uint32_t passIndex = 0u;
    while (true)
    {
        for (const ScenarioEntry &entry : kScenarios)
        {
            const double elapsed = std::chrono::duration<double>(std::chrono::steady_clock::now() - soakStart).count();
            if (elapsed >= modeSoakBudget)
            {
                std::printf("SOAK [%s]: completed %.1fs (%u full cycles)\n",
                            parallel ? "parallel" : "single", elapsed, passIndex);
                return true;
            }
            if (!RunScenarioEntry(entry, sliceOpts, parallel, validationCfgPath))
            {
                return false;
            }
        }
        passIndex++;
    }
}

} // namespace

int main(int argc, char **argv)
{
    CliOptions opts;
    if (!ParseCli(argc, argv, opts))
    {
        return 2;
    }

    qray::test::ScopedVulkanValidationConfig validation("parallel_stress_chaos");
    const bool runParallel = (opts.mode == "parallel" || opts.mode == "both");
    const bool runSingle = (opts.mode == "single" || opts.mode == "both");
    const double perModeBudget = (runParallel && runSingle && opts.scenario == "all" && opts.soakSeconds > 0.0)
        ? (opts.soakSeconds * 0.5)
        : opts.soakSeconds;

    bool ok = true;
    if (runParallel)
    {
        ok = RunOneMode(opts, true, validation.ConfigPath(), perModeBudget) && ok;
    }
    if (runSingle)
    {
        ok = RunOneMode(opts, false, validation.ConfigPath(), perModeBudget) && ok;
    }
    return ok ? 0 : 1;
}
