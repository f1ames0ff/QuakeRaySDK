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
#include <qray/gpu_context.h>

#ifdef _WIN32
    #define WIN32_LEAN_AND_MEAN
    #define NOMINMAX
    #include <process.h>
    #include <windows.h>
#else
    #include <X11/Xlib.h>
    #undef None
    #undef Success
    #undef Always
    #undef Bool
    #undef True
    #undef False
    #undef Status
    #undef Convex
    #undef Complex
    #undef TileShape
    #include <unistd.h>
#endif

#include "Tests/VulkanValidationConfig.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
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

constexpr uint32_t kDefaultWidth = 640;
constexpr uint32_t kDefaultHeight = 360;
constexpr uint32_t kBenchWidth = 1280;
constexpr uint32_t kBenchHeight = 720;

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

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
    if (!std::filesystem::is_regular_file(fsPath, ec))
    {
        return;
    }

    std::ifstream file(fsPath, std::ios::binary | std::ios::ate);
    if (!file)
    {
        return;
    }

    const std::streamsize length = file.tellg();
    if (length <= 0)
    {
        return;
    }

    auto *blob = new FileBlob();
    blob->bytes.resize(size_t(length));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(blob->bytes.data()), length);
    if (!file)
    {
        delete blob;
        return;
    }

    *data = blob->bytes.data();
    *size = uint32_t(blob->bytes.size());
    *fileHandle = blob;
}

void CloseFile(void *fileHandle, void *)
{
    delete static_cast<FileBlob *>(fileHandle);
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

struct TempConfigFile
{
    std::filesystem::path path;

    ~TempConfigFile()
    {
        if (!path.empty())
        {
            std::error_code ec;
            std::filesystem::remove(path, ec);
        }
    }

    bool Create(bool enableValidation)
    {
#ifdef _WIN32
        const unsigned long pid = static_cast<unsigned long>(_getpid());
#else
        const unsigned long pid = static_cast<unsigned long>(getpid());
#endif
        path = std::filesystem::temp_directory_path() /
               ("qray_glass_water_cfg_" + std::to_string(pid) + "_" +
                std::to_string(enableValidation ? 1 : 0) + ".cfg");
        std::ofstream out(path, std::ios::trunc);
        if (!out)
        {
            return false;
        }
        if (enableValidation)
        {
            out << "vulkanvalidation\n";
        }
        else
        {
            out << "\n";
        }
        return static_cast<bool>(out);
    }
};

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
        wc.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        wc.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        wc.lpszClassName = L"QuakeRayGlassWaterRegression";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Glass Water Regression",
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
            std::fprintf(stderr, "open X11 display failed\n");
            return false;
        }
        XSetWindowAttributes attributes = {};
        attributes.override_redirect = 1;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, width, height,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                               &attributes);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay glass water regression");
        XMapWindow(display, handle);
        XSync(display, 0);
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

struct FrameMetrics
{
    uint32_t width = 0;
    uint32_t height = 0;
    float centerRgb[3] = {};
    float meanLuma = 0.0f;
    float minEvenColLuma = 0.0f;
    float minOddColLuma = 0.0f;
    float checkerColDiff = 0.0f;
    float centerDiscLuma = 0.0f;
    float centerFlankLuma = 0.0f;
};

struct BenchResult
{
    std::string name;
    double avgMs = 0.0;
    double fps = 0.0;
    double avgGpuMs = 0.0;
    double gpuFps = 0.0;
    FrameMetrics metrics = {};
    std::string gpuPassSummary;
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

void PushQuad(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices,
              const float p0[3], const float p1[3], const float p2[3], const float p3[3],
              const float n[3], float uvScale = 2.0f)
{
    const uint32_t base = uint32_t(verts.size());
    const float *pts[4] = { p0, p1, p2, p3 };
    const float uvs[4][2] = { { 0.0f, 0.0f }, { uvScale, 0.0f }, { uvScale, uvScale }, { 0.0f, uvScale } };
    for (int i = 0; i < 4; i++)
    {
        QrVertex v = {};
        v.position[0] = pts[i][0];
        v.position[1] = pts[i][1];
        v.position[2] = pts[i][2];
        v.normal[0] = n[0];
        v.normal[1] = n[1];
        v.normal[2] = n[2];
        v.texCoord[0] = uvs[i][0];
        v.texCoord[1] = uvs[i][1];
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = 1u;
        verts.push_back(v);
    }
    const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
    const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
    const float cx = e1[1] * e2[2] - e1[2] * e2[1];
    const float cy = e1[2] * e2[0] - e1[0] * e2[2];
    const float cz = e1[0] * e2[1] - e1[1] * e2[0];
    const float dotN = cx * n[0] + cy * n[1] + cz * n[2];
    const uint32_t ccw[6] = { base, base + 1u, base + 2u, base, base + 2u, base + 3u };
    const uint32_t cw[6] = { base, base + 2u, base + 1u, base, base + 3u, base + 2u };
    const uint32_t *quad = (dotN >= 0.0f) ? ccw : cw;
    indices.insert(indices.end(), quad, quad + 6);
}

bool WritePpmImage(const std::filesystem::path &path, uint32_t width, uint32_t height,
                   uint32_t rowPitch, const std::vector<uint8_t> &rgba)
{
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out << "P6\n" << width << " " << height << "\n255\n";
    std::vector<uint8_t> rowRgb(size_t(width) * 3u);
    for (uint32_t y = 0; y < height; y++)
    {
        const uint8_t *src = rgba.data() + size_t(y) * rowPitch;
        for (uint32_t x = 0; x < width; x++)
        {
            rowRgb[x * 3u + 0u] = src[x * 4u + 0u];
            rowRgb[x * 3u + 1u] = src[x * 4u + 1u];
            rowRgb[x * 3u + 2u] = src[x * 4u + 2u];
        }
        out.write(reinterpret_cast<const char *>(rowRgb.data()), std::streamsize(rowRgb.size()));
    }
    return static_cast<bool>(out);
}

struct CenterDiscAccumulator
{
    int cx = 0;
    int cy = 0;
    int discR = 2;
    int flankLo = 4;
    int flankHi = 6;
    double discSum = 0.0;
    double flankSum = 0.0;
    uint64_t discCount = 0;
    uint64_t flankCount = 0;

    void Add(uint32_t x, uint32_t y, float lum)
    {
        const int dy = std::abs(int(y) - cy);
        if (dy > discR)
        {
            return;
        }
        const int dx = std::abs(int(x) - cx);
        if (dx <= discR)
        {
            discSum += lum;
            discCount++;
        }
        else if (dx >= flankLo && dx <= flankHi)
        {
            flankSum += lum;
            flankCount++;
        }
    }
};

FrameMetrics AnalyzeReadback(uint32_t width, uint32_t height, uint32_t rowPitch,
                             const std::vector<uint8_t> &rgba)
{
    FrameMetrics m = {};
    m.width = width;
    m.height = height;

    double totalSum = 0.0;
    double evenSum = 0.0;
    double oddSum = 0.0;
    uint64_t totalCount = 0;
    uint64_t evenCount = 0;
    uint64_t oddCount = 0;

    const uint32_t y0 = height / 4u;
    const uint32_t y1 = (height * 3u) / 4u;
    const uint32_t x0 = width / 4u;
    const uint32_t x1 = (width * 3u) / 4u;
    double cRgb[3] = { 0.0, 0.0, 0.0 };
    uint64_t cCount = 0;
    CenterDiscAccumulator discAcc = {
        int(width / 2u),
        int(height / 2u),
        std::max(2, int(height / 48u)),
        std::max(4, int(height / 16u)),
        std::max(6, int(height / 11u)),
    };

    for (uint32_t y = 0; y < height; y++)
    {
        const uint8_t *row = rgba.data() + size_t(y) * rowPitch;
        for (uint32_t x = 0; x < width; x++)
        {
            const float r = row[x * 4u + 0u] / 255.0f;
            const float g = row[x * 4u + 1u] / 255.0f;
            const float b = row[x * 4u + 2u] / 255.0f;
            const float lum = 0.2126f * r + 0.7152f * g + 0.0722f * b;
            totalSum += lum;
            totalCount++;
            discAcc.Add(x, y, lum);
            if (x >= x0 && x < x1 && y >= y0 && y < y1)
            {
                cRgb[0] += r;
                cRgb[1] += g;
                cRgb[2] += b;
                cCount++;
                if (((x + y) & 1u) == 0u)
                {
                    evenSum += lum;
                    evenCount++;
                }
                else
                {
                    oddSum += lum;
                    oddCount++;
                }
            }
        }
    }

    m.meanLuma = float(totalSum / std::max<uint64_t>(totalCount, 1u));
    if (cCount > 0)
    {
        m.centerRgb[0] = float(cRgb[0] / double(cCount));
        m.centerRgb[1] = float(cRgb[1] / double(cCount));
        m.centerRgb[2] = float(cRgb[2] / double(cCount));
    }
    m.minEvenColLuma = float(evenSum / std::max<uint64_t>(evenCount, 1u));
    m.minOddColLuma = float(oddSum / std::max<uint64_t>(oddCount, 1u));
    m.checkerColDiff = std::fabs(m.minEvenColLuma - m.minOddColLuma);
    m.centerDiscLuma = float(discAcc.discSum / double(std::max<uint64_t>(discAcc.discCount, 1u)));
    m.centerFlankLuma = float(discAcc.flankSum / double(std::max<uint64_t>(discAcc.flankCount, 1u)));
    return m;
}

class GlassWaterHarness
{
public:
    GlassWaterHarness(uint32_t width, uint32_t height, std::string shaderDir,
                      std::string blueNoisePath, std::string waterNormalPath,
                      std::string configPath)
        : m_width(width)
        , m_height(height)
        , m_shaderDir(std::move(shaderDir))
        , m_blueNoisePath(std::move(blueNoisePath))
        , m_waterNormalPath(std::move(waterNormalPath))
        , m_configPath(std::move(configPath))
    {
    }

    ~GlassWaterHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_gpuContext.pDevice != nullptr)
            {
                m_gpuContext.pDevice->waitForIdle();
            }
            for (QrMaterial mat : { m_wallMat, m_floorMat, m_backAccentMat, m_glassMat, m_waterMat })
            {
                if (mat != QR_NO_MATERIAL)
                {
                    qrDestroyMaterial(m_instance, mat);
                }
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        m_readbackBuffer.clear();
    }

    bool Init()
    {
        if (!m_window.Create(m_width, m_height))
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
        info.pAppName = "QuakeRay Glass Water Regression";
        info.pAppGUID = "d8c437b0-9f4e-4b3b-8df1-88c991a0351e";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pConfigPath = m_configPath.c_str();
        info.pfnPrint = &GlassWaterHarness::OnPrint;
        info.pUserPrintData = this;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
        info.pWaterNormalTexturePath = m_waterNormalPath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = QR_TRUE;
        info.allowGeometryWithSkyFlag = QR_TRUE;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = QR_TRUE;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 256;
        info.textureSamplerForceMinificationFilterLinear = QR_TRUE;
        info.textureSamplerForceNormalMapFilterLinear = QR_TRUE;
        info.originalAlbedoAlphaTextureIsSRGB = QR_TRUE;
        info.overridenAlbedoAlphaTextureIsSRGB = QR_TRUE;

        const nvrhi::Feature requiredFeature = nvrhi::Feature::RayQuery;
        const char *requiredInstExt = VK_KHR_SURFACE_EXTENSION_NAME;
        const char *requiredDevExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        qray::QrayGpuRequirements reqs = {};
        reqs.header = { sizeof(qray::QrayGpuRequirements), qray::kGpuContextContractVersion };
        reqs.minVulkanApiVersion = VK_API_VERSION_1_3;
        reqs.minimumFramesInFlight = 1;
        reqs.requiredNvrhiFeatures = { &requiredFeature, 1 };
        reqs.requiredInstanceExtensions = { &requiredInstExt, 1 };
        reqs.requiredDeviceExtensions = { &requiredDevExt, 1 };

        if (!CheckQr(qray::qrCreateInstanceWithGpuRequirements(&info, &reqs, &m_instance),
                     "qrCreateInstanceWithGpuRequirements"))
        {
            return false;
        }

        m_gpuContext.header = { sizeof(qray::QrayGpuContext), qray::kGpuContextContractVersion };
        if (!CheckQr(qray::qrGetGpuContext(m_instance, &m_gpuContext), "qrGetGpuContext") ||
            m_gpuContext.pDevice == nullptr)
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

        return CreateMaterials();
    }

    enum class SceneMode
    {
        Corridor = 0,
        Glass1 = 1,
        Glass3 = 2,
        Water = 3,
    };

    struct BenchmarkFrameParams
    {
        QrDrawFrameRenderResolutionParams res = {};
        QrDrawFrameSkyParams sky = {};
        QrDrawFrameTonemappingParams tm = {};
        QrDrawFrameBloomParams bloom = {};
        QrDrawFrameTexturesParams tex = {};
        QrDrawFrameIlluminationParams illum = {};
        QrDrawFrameReflectRefractParams rr = {};

        void Init(uint32_t width, uint32_t height, float fixedAlbedo)
        {
            res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
            res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
            res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
            res.customRenderSize = { width, height };

            sky.skyType = QR_SKY_TYPE_COLOR;
            sky.skyColorDefault = { 0.35f, 0.50f, 0.80f };
            sky.skyColorMultiplier = 1.0f;
            sky.skyColorSaturation = 1.0f;
            sky.skyLightMultiplier = 1.0f;
            sky.godRaysEnabled = QR_TRUE;
            sky.godRaysIntensity = 0.25f;

            tm.minLogLuminance = -8.0f;
            tm.maxLogLuminance = 4.0f;
            tm.luminanceWhitePoint = 4.0f;
            tm.tonemapPower = 1.0f;
            tm.chromaPreservation = 0.8f;
            tm.exposureHighPercentile = 100.0f;
            tm.minAdaptedLuminance = 0.18f;
            tm.maxAdaptedLuminance = 0.18f;

            tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
            tex.normalMapStrength = 1.0f;
            tex.emissionMapBoost = 1.0f;
            tex.emissionMaxScreenColor = 4.0f;
            tex.emissionSharpMask = 1.0f;
            tex.minRoughness = 0.02f;
            tex.emissionBlendStrength = 1.0f;
            std::fill(std::begin(tex.lightStyleScales), std::end(tex.lightStyleScales), 1.0f);

            illum.idTech8Configured = QR_TRUE;
            illum.lightGridEnabled = 1u;
            illum.cellWorldSize = 2.0f;
            illum.restirEnabled = 1u;
            illum.restirCandidates = 8u;
            illum.giBounceRays = 1.0f;
            illum.neeLightSamples = 1u;
            illum.denoiserEnabled = QR_FALSE;
            illum.finalGatherEnabled = 1u;
            illum.ssdoEnabled = 1u;
            illum.ssdoStrength = 1.0f;
            illum.ssdoRadius = 0.45f;
            illum.transparencyFroxelEnabled = 1u;
            illum.q2DepthGradMode = 1u;
            illum.reflRefrEarlyOut = 1u;
            illum.fixedAlbedo = fixedAlbedo;

            rr.maxReflectRefractDepth = 2u;
            rr.typeOfMediaAroundCamera = QR_MEDIA_TYPE_VACUUM;
            rr.indexOfRefractionGlass = 1.5f;
            rr.indexOfRefractionWater = 1.333f;
            rr.waterWaveSpeed = 1.0f;
            rr.waterWaveNormalStrength = 1.0f;
            rr.waterColor = { 0.15f, 0.55f, 0.65f };
            rr.waterWaveTextureDerivativesMultiplier = 1.0f;
            rr.waterTextureAreaScale = 1.0f;
        }

        void BindTo(QrDrawFrameInfo &draw) const
        {
            draw.pRenderResolutionParams = &res;
            draw.pSkyParams = &sky;
            draw.pTonemappingParams = &tm;
            draw.pBloomParams = &bloom;
            draw.pTexturesParams = &tex;
            draw.pIlluminationParams = &illum;
            draw.pReflectRefractParams = &rr;
        }
    };

    bool UploadRoomShell(QrGeometryUploadInfo &wallInfo)
    {
        std::vector<QrVertex> wallVerts;
        std::vector<uint32_t> wallIdx;
        {
            const float p0[3] = { -4, 6, 0 }, p1[3] = { -4, 6, 4 }, p2[3] = { 4, 6, 4 }, p3[3] = { 4, 6, 0 };
            const float n[3] = { 0, -1, 0 };
            PushQuad(wallVerts, wallIdx, p0, p1, p2, p3, n);
        }
        {
            const float p0[3] = { 4, -6, 0 }, p1[3] = { 4, -6, 4 }, p2[3] = { -4, -6, 4 }, p3[3] = { -4, -6, 0 };
            const float n[3] = { 0, 1, 0 };
            PushQuad(wallVerts, wallIdx, p0, p1, p2, p3, n);
        }
        {
            const float p0[3] = { -4, -6, 0 }, p1[3] = { -4, -6, 4 }, p2[3] = { -4, 6, 4 }, p3[3] = { -4, 6, 0 };
            const float n[3] = { 1, 0, 0 };
            PushQuad(wallVerts, wallIdx, p0, p1, p2, p3, n);
        }
        {
            const float p0[3] = { 4, 6, 0 }, p1[3] = { 4, 6, 4 }, p2[3] = { 4, -6, 4 }, p3[3] = { 4, -6, 0 };
            const float n[3] = { -1, 0, 0 };
            PushQuad(wallVerts, wallIdx, p0, p1, p2, p3, n);
        }
        {
            const float p0[3] = { -4, 6, 4 }, p1[3] = { -4, 2, 4 }, p2[3] = { 4, 2, 4 }, p3[3] = { 4, 6, 4 };
            const float n[3] = { 0, 0, -1 };
            PushQuad(wallVerts, wallIdx, p0, p1, p2, p3, n);
            const float q0[3] = { -4, -2, 4 }, q1[3] = { -4, -6, 4 }, q2[3] = { 4, -6, 4 }, q3[3] = { 4, -2, 4 };
            PushQuad(wallVerts, wallIdx, q0, q1, q2, q3, n);
        }

        wallInfo.uniqueID = 100;
        wallInfo.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        wallInfo.geomType = QR_GEOMETRY_TYPE_STATIC;
        wallInfo.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        wallInfo.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        wallInfo.vertexCount = uint32_t(wallVerts.size());
        wallInfo.pVertices = wallVerts.data();
        wallInfo.indexCount = uint32_t(wallIdx.size());
        wallInfo.pIndices = wallIdx.data();
        wallInfo.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        wallInfo.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        wallInfo.texCoordScale[0] = 1.0f;
        wallInfo.texCoordScale[1] = 1.0f;
        wallInfo.geomMaterial.layerMaterials[0] = m_wallMat;
        wallInfo.defaultRoughness = 0.7f;
        wallInfo.transform = MakeIdentityTransform();
        return CheckQr(qrUploadGeometry(m_instance, &wallInfo), "upload walls");
    }

    bool UploadRoomFloorAccentsSky(const QrGeometryUploadInfo &wallTemplate)
    {
        {
            std::vector<QrVertex> floorVerts;
            std::vector<uint32_t> floorIdx;
            const float p0[3] = { -4, -6, 0 }, p1[3] = { -4, 6, 0 }, p2[3] = { 4, 6, 0 }, p3[3] = { 4, -6, 0 };
            const float n[3] = { 0, 0, 1 };
            PushQuad(floorVerts, floorIdx, p0, p1, p2, p3, n, 4.0f);
            QrGeometryUploadInfo fl = wallTemplate;
            fl.uniqueID = 101;
            fl.vertexCount = uint32_t(floorVerts.size());
            fl.pVertices = floorVerts.data();
            fl.indexCount = uint32_t(floorIdx.size());
            fl.pIndices = floorIdx.data();
            fl.geomMaterial.layerMaterials[0] = m_floorMat;
            if (!CheckQr(qrUploadGeometry(m_instance, &fl), "upload floor"))
            {
                return false;
            }
        }
        {
            std::vector<QrVertex> accentVerts;
            std::vector<uint32_t> accentIdx;
            const float p0[3] = { 1.5f, -5.85f, 0.5f }, p1[3] = { 1.5f, -5.85f, 3.5f };
            const float p2[3] = { -1.5f, -5.85f, 3.5f }, p3[3] = { -1.5f, -5.85f, 0.5f };
            const float n0[3] = { 0, 1, 0 };
            PushQuad(accentVerts, accentIdx, p0, p1, p2, p3, n0, 1.0f);
            const float q0[3] = { -2.0f, 5.85f, 0.5f }, q1[3] = { -2.0f, 5.85f, 3.5f };
            const float q2[3] = { 2.0f, 5.85f, 3.5f }, q3[3] = { 2.0f, 5.85f, 0.5f };
            const float n1[3] = { 0, -1, 0 };
            PushQuad(accentVerts, accentIdx, q0, q1, q2, q3, n1, 1.0f);
            QrGeometryUploadInfo ac = wallTemplate;
            ac.uniqueID = 102;
            ac.vertexCount = uint32_t(accentVerts.size());
            ac.pVertices = accentVerts.data();
            ac.indexCount = uint32_t(accentIdx.size());
            ac.pIndices = accentIdx.data();
            ac.geomMaterial.layerMaterials[0] = m_backAccentMat;
            ac.defaultRoughness = 0.6f;
            if (!CheckQr(qrUploadGeometry(m_instance, &ac), "upload accents"))
            {
                return false;
            }
        }
        std::vector<QrVertex> skyVerts;
        std::vector<uint32_t> skyIdx;
        const float p0[3] = { -4, 2, 4 }, p1[3] = { -4, -2, 4 }, p2[3] = { 4, -2, 4 }, p3[3] = { 4, 2, 4 };
        const float n[3] = { 0, 0, -1 };
        PushQuad(skyVerts, skyIdx, p0, p1, p2, p3, n, 1.0f);
        QrGeometryUploadInfo sk = wallTemplate;
        sk.uniqueID = 103;
        sk.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_SKY;
        sk.vertexCount = uint32_t(skyVerts.size());
        sk.pVertices = skyVerts.data();
        sk.indexCount = uint32_t(skyIdx.size());
        sk.pIndices = skyIdx.data();
        return CheckQr(qrUploadGeometry(m_instance, &sk), "upload skylight");
    }

    bool UploadGlassBrushes(int paneCount)
    {
        constexpr std::array<float, 3> paneYs = { -1.9f, -1.1f, -0.3f };
        const int clampedCount = std::clamp(paneCount, 0, int(paneYs.size()));
        for (int p = 0; p < clampedCount; p++)
        {
            const float yFront = paneYs[size_t(p)];
            const float yBack = yFront + 0.05f;
            std::vector<QrVertex> gv;
            std::vector<uint32_t> gi;
            const float f0[3] = { -4, yFront, 0 }, f1[3] = { -4, yFront, 4 };
            const float f2[3] = { 4, yFront, 4 }, f3[3] = { 4, yFront, 0 };
            const float nf[3] = { 0, -1, 0 };
            const float nfNeg[3] = { 0, 1, 0 };
            PushQuad(gv, gi, f0, f1, f2, f3, nf, 1.0f);
            PushQuad(gv, gi, f3, f2, f1, f0, nfNeg, 1.0f);
            const float b0[3] = { 4, yBack, 0 }, b1[3] = { 4, yBack, 4 };
            const float b2[3] = { -4, yBack, 4 }, b3[3] = { -4, yBack, 0 };
            const float nb[3] = { 0, 1, 0 };
            const float nbNeg[3] = { 0, -1, 0 };
            PushQuad(gv, gi, b0, b1, b2, b3, nb, 1.0f);
            PushQuad(gv, gi, b3, b2, b1, b0, nbNeg, 1.0f);

            QrGeometryUploadInfo gl = {};
            gl.uniqueID = 200ull + uint64_t(p);
            gl.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
            gl.geomType = QR_GEOMETRY_TYPE_STATIC;
            gl.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
            gl.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
            gl.vertexCount = uint32_t(gv.size());
            gl.pVertices = gv.data();
            gl.indexCount = uint32_t(gi.size());
            gl.pIndices = gi.data();
            gl.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
            gl.layerColors[1] = { 0.75f, 0.90f, 1.0f, 0.0f };
            gl.layerColors[2] = { 1.50f, 0.05f, 0.0f, 0.0f };
            gl.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
            gl.texCoordScale[0] = 1.0f;
            gl.texCoordScale[1] = 1.0f;
            gl.geomMaterial.layerMaterials[0] = m_glassMat;
            gl.defaultRoughness = 0.0f;
            gl.transform = MakeIdentityTransform();
            if (!CheckQr(qrUploadGeometry(m_instance, &gl), "upload glass brush"))
            {
                return false;
            }
        }
        return true;
    }

    bool UploadWaterSurface()
    {
        std::vector<QrVertex> wv;
        std::vector<uint32_t> wi;
        const float p0[3] = { -4, -6, 1.15f }, p1[3] = { -4, 6, 1.15f };
        const float p2[3] = { 4, 6, 1.15f }, p3[3] = { 4, -6, 1.15f };
        const float n[3] = { 0, 0, 1 };
        PushQuad(wv, wi, p0, p1, p2, p3, n, 2.0f);

        QrGeometryUploadInfo wt = {};
        wt.uniqueID = 300ull;
        wt.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT | QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT;
        wt.geomType = QR_GEOMETRY_TYPE_STATIC;
        wt.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT;
        wt.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        wt.vertexCount = uint32_t(wv.size());
        wt.pVertices = wv.data();
        wt.indexCount = uint32_t(wi.size());
        wt.pIndices = wi.data();
        wt.layerColors[0] = { 0.45f, 0.72f, 0.85f, 1.0f };
        wt.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        wt.texCoordScale[0] = 1.0f;
        wt.texCoordScale[1] = 1.0f;
        wt.geomMaterial.layerMaterials[0] = m_waterMat;
        wt.defaultRoughness = 0.05f;
        wt.transform = MakeIdentityTransform();
        wt.waterParams.mode = QR_WATER_MODE_VOLUME;
        wt.waterParams.useCustomColor = QR_TRUE;
        wt.waterParams.color = { 0.15f, 0.55f, 0.65f };
        wt.waterParams.transparency = 0.85f;
        wt.waterParams.ior = 1.333f;
        wt.waterParams.thickness = 0.25f;
        wt.waterParams.reflection = 1.0f;
        wt.waterParams.waveSpeed = 1.0f;
        wt.waterParams.waveStrength = 1.0f;
        wt.waterParams.waveScale = 1.0f;
        wt.waterParams.flowStretch = 3.0f;
        wt.waterParams.foamIntensity = 0.85f;
        wt.waterParams.foamWidth = 0.45f;
        wt.waterParams.foamScale = 1.0f;
        wt.waterParams.foamColor = { 0.92f, 0.96f, 1.0f };
        return CheckQr(qrUploadGeometry(m_instance, &wt), "upload water");
    }

    bool UploadScene(SceneMode mode)
    {
        if (!CheckQr(qrBeginStaticGeometries(m_instance), "begin static"))
        {
            return false;
        }

        QrGeometryUploadInfo wallInfo = {};
        if (!UploadRoomShell(wallInfo) || !UploadRoomFloorAccentsSky(wallInfo))
        {
            return false;
        }
        if ((mode == SceneMode::Glass1 || mode == SceneMode::Glass3) &&
            !UploadGlassBrushes((mode == SceneMode::Glass3) ? 3 : 1))
        {
            return false;
        }
        if (mode == SceneMode::Water && !UploadWaterSurface())
        {
            return false;
        }
        if (!CheckQr(qrSubmitStaticGeometries(m_instance), "submit static"))
        {
            return false;
        }

        const uint8_t skyVis[2] = { 1u, 1u };
        QrClusterSkyVisibilityUploadInfo vis = {};
        vis.numClusters = 2;
        vis.pClusterSkyVisibility = skyVis;
        return CheckQr(qrUploadClusterSkyVisibility(m_instance, &vis), "upload cluster sky");
    }

    void AccumulateGpuFrameSample(bool collectSample, double &gpuFrameSum,
                                  double gpuPassSum[QR_GPU_PASS_COUNT],
                                  double waterPassSum[3],
                                  uint32_t &gpuSamples) const
    {
        if (!collectSample)
        {
            return;
        }
        QrFrameStats stats = {};
        if (qrGetFrameStatsEx(m_instance, &stats) != QR_SUCCESS || stats.gpuTimingValid != QR_TRUE)
        {
            return;
        }
        gpuFrameSum += double(stats.gpuFrameMs);
        for (uint32_t p = 0; p < QR_GPU_PASS_COUNT; p++)
        {
            gpuPassSum[p] += double(stats.gpuPassMs[p]);
        }
        QrWaterGpuTimings wt = {};
        if (qrGetWaterGpuTimings(m_instance, &wt) == QR_SUCCESS && wt.valid == QR_TRUE)
        {
            waterPassSum[0] += double(wt.waterCausticsMs);
            waterPassSum[1] += double(wt.waterMurkMs);
            waterPassSum[2] += double(wt.liquidWavesMs);
        }
        gpuSamples++;
    }

    static void FinalizeGpuBenchResult(bool benchMode, double gpuFrameSum,
                                       const double gpuPassSum[QR_GPU_PASS_COUNT],
                                       const double waterPassSum[3],
                                       uint32_t gpuSamples, BenchResult &outResult)
    {
        if (!benchMode || gpuSamples == 0u)
        {
            return;
        }
        const double invSamples = 1.0 / double(gpuSamples);
        outResult.avgGpuMs = gpuFrameSum * invSamples;
        outResult.gpuFps = (outResult.avgGpuMs > 0.0) ? (1000.0 / outResult.avgGpuMs) : 0.0;
        char buf[128];
        std::snprintf(buf, sizeof(buf), "frame=%.3f", outResult.avgGpuMs);
        outResult.gpuPassSummary = buf;
        for (uint32_t p = 0; p < QR_GPU_PASS_COUNT; p++)
        {
            const double passMs = gpuPassSum[p] * invSamples;
            if (passMs >= 0.05)
            {
                const char *pName = qrGetGpuPassName(p);
                std::snprintf(buf, sizeof(buf), " %s=%.3f",
                              (pName != nullptr && pName[0] != '\0') ? pName : "pass", passMs);
                outResult.gpuPassSummary += buf;
            }
        }
        constexpr const char *kWaterNames[3] = { "caustics", "murk", "waves" };
        for (int w = 0; w < 3; w++)
        {
            const double wMs = waterPassSum[w] * invSamples;
            if (wMs >= 0.01)
            {
                std::snprintf(buf, sizeof(buf), " %s=%.3f", kWaterNames[w], wMs);
                outResult.gpuPassSummary += buf;
            }
        }
    }

    bool MeasureCase(SceneMode mode, const char *name, bool benchMode,
                     float fixedAlbedo, const std::filesystem::path &dumpPath,
                     BenchResult &outResult)
    {
        if (!UploadScene(mode))
        {
            return false;
        }

        const int warmupFrames = benchMode ? 10 : 4;
        const int timedFrames = benchMode ? 40 : 1;
        for (int f = 0; f < warmupFrames; f++)
        {
            if (!DrawOneFrame(mode, f, float(f) * 0.03f, fixedAlbedo, false))
            {
                return false;
            }
        }

        m_gpuContext.pDevice->waitForIdle();
        const auto t0 = std::chrono::steady_clock::now();
        double gpuFrameSum = 0.0;
        double gpuPassSum[QR_GPU_PASS_COUNT] = {};
        double waterPassSum[3] = {};
        uint32_t gpuSamples = 0;
        for (int f = 0; f < timedFrames; f++)
        {
            const float offset = 0.02f * std::sin(float(f) * 0.2f);
            if (!DrawOneFrame(mode, warmupFrames + f, offset, fixedAlbedo, false))
            {
                return false;
            }
            AccumulateGpuFrameSample(benchMode && f >= 4, gpuFrameSum, gpuPassSum, waterPassSum, gpuSamples);
        }
        m_gpuContext.pDevice->waitForIdle();
        const auto t1 = std::chrono::steady_clock::now();

        const double totalMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
        outResult.name = name;
        outResult.avgMs = totalMs / double(timedFrames);
        outResult.fps = (outResult.avgMs > 0.0) ? (1000.0 / outResult.avgMs) : 0.0;
        FinalizeGpuBenchResult(benchMode, gpuFrameSum, gpuPassSum, waterPassSum, gpuSamples, outResult);

        return CaptureFrameMetrics(mode, 0.0f, fixedAlbedo, dumpPath, outResult.metrics);
    }

    bool VerifyDynamicMotion(SceneMode mode, const char *label, float fixedAlbedo,
                             const std::filesystem::path &dumpDir,
                             const std::string &prefix)
    {
        if (!UploadScene(mode))
        {
            return false;
        }
        for (int w = 0; w < 3; w++)
        {
            if (!DrawOneFrame(mode, w, 0.0f, fixedAlbedo, false))
            {
                return false;
            }
        }

        float prevLuma = -1.0f;
        for (int s = 0; s < 4; s++)
        {
            const float pan = (float(s) - 1.5f) * 0.15f;
            std::filesystem::path outPpm;
            if (!dumpDir.empty())
            {
                outPpm = dumpDir / (prefix + "_f" + std::to_string(s) + ".ppm");
            }
            FrameMetrics m = {};
            if (!CaptureFrameMetrics(mode, pan, fixedAlbedo, outPpm, m))
            {
                return false;
            }
            if (!std::isfinite(m.meanLuma) || m.meanLuma <= 0.01f)
            {
                std::fprintf(stderr, "FAIL %s frame %d dark/NaN luma=%.4f\n", label, s, m.meanLuma);
                return false;
            }
            if (m.checkerColDiff > 0.12f)
            {
                std::fprintf(stderr, "FAIL %s frame %d checkerboard mismatch diff=%.4f (even=%.4f odd=%.4f)\n",
                             label, s, m.checkerColDiff, m.minEvenColLuma, m.minOddColLuma);
                return false;
            }
            if (prevLuma > 0.0f && std::fabs(m.meanLuma - prevLuma) > 0.15f)
            {
                std::fprintf(stderr, "FAIL %s frame %d temporal jump %.4f -> %.4f\n",
                             label, s, prevLuma, m.meanLuma);
                return false;
            }
            prevLuma = m.meanLuma;
        }
        return true;
    }

    uint32_t ValidationErrors() const
    {
        return m_validationErrors.load(std::memory_order_relaxed);
    }

private:
    bool IssueFrameReadbackRequest(uint64_t *outReqId, bool *outReqOk)
    {
        QrFrameReadbackInfo rb = {};
        rb.width = m_renderWidth;
        rb.height = m_renderHeight;
        rb.rowPitch = m_rowPitch;
        rb.bufferSize = m_bufferSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = m_readbackBuffer.data();
        rb.frameId = QR_FRAME_ID_LATEST;
        const QrResult rbr = qrRequestFrameReadback(m_instance, &rb, outReqId);
        if (rbr == QR_SUCCESS)
        {
            *outReqOk = true;
            return true;
        }
        return (rbr == QR_READBACK_BUSY) || CheckQr(rbr, "qrRequestFrameReadback");
    }

    static void ConfigureDrawPose(SceneMode mode, float panOffset, int frameIdx, QrDrawFrameInfo &draw)
    {
        const bool isWater = (mode == SceneMode::Water);
        const float eye[3] = { panOffset, isWater ? -2.2f : -2.5f, isWater ? 1.55f : 1.7f };
        const float target[3] = {
            panOffset * (isWater ? 1.4f : 1.6f),
            isWater ? 1.6f : 2.0f,
            isWater ? 0.75f : 1.7f,
        };
        LookAtRhZUp(eye, target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.05f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = double(frameIdx) * 0.016 + 1.0;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.forceAntiFirefly = QR_TRUE;
    }

    bool DrawOneFrame(SceneMode mode, int frameIdx, float panOffset, float fixedAlbedo,
                      bool withReadbackReq, uint64_t *outReqId = nullptr, bool *outReqOk = nullptr)
    {
        QrStartFrameInfo start = {};
        start.presentMode = m_presentMode;
        start.maxFrameLatency = 1;
        start.hasFocus = QR_TRUE;
        QrResult sr = qrStartFrame(m_instance, &start);
        if (sr == QR_FEATURE_UNAVAILABLE && m_presentMode == QR_PRESENT_MODE_IMMEDIATE)
        {
            std::fprintf(stderr, "WARN: QR_PRESENT_MODE_IMMEDIATE unavailable, falling back to VSYNC\n");
            m_presentMode = QR_PRESENT_MODE_VSYNC;
            start.presentMode = m_presentMode;
            sr = qrStartFrame(m_instance, &start);
        }
        if (!CheckQr(sr, "qrStartFrame") || !CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame") ||
            !EnsureReadbackSized())
        {
            return false;
        }
        if (withReadbackReq && outReqId != nullptr && outReqOk != nullptr &&
            !IssueFrameReadbackRequest(outReqId, outReqOk))
        {
            return false;
        }
        if (!UploadFrameLights())
        {
            return false;
        }

        BenchmarkFrameParams frameParams;
        frameParams.Init(m_renderWidth, m_renderHeight, fixedAlbedo);
        QrDrawFrameInfo draw = {};
        ConfigureDrawPose(mode, panOffset, frameIdx, draw);
        frameParams.BindTo(draw);
        return CheckQr(qrDrawFrame(m_instance, &draw), "qrDrawFrame");
    }

    bool CaptureFrameMetrics(SceneMode mode, float panOffset, float fixedAlbedo,
                             const std::filesystem::path &dumpPath, FrameMetrics &outMetrics)
    {
        uint64_t reqId = 0;
        bool requested = false;
        for (int f = 0; f < 16; f++)
        {
            if (!DrawOneFrame(mode, 100 + f, panOffset, fixedAlbedo, !requested, &reqId, &requested))
            {
                return false;
            }
            if (requested)
            {
                QrBool32 done = QR_FALSE;
                if (!CheckQr(qrGetFrameReadbackStatus(m_instance, reqId, &done), "readback status"))
                {
                    return false;
                }
                if (done == QR_TRUE)
                {
                    m_gpuContext.pDevice->waitForIdle();
                    outMetrics = AnalyzeReadback(m_renderWidth, m_renderHeight, m_rowPitch,
                                                 m_readbackBuffer);
                    if (!dumpPath.empty())
                    {
                        WritePpmImage(dumpPath, m_renderWidth, m_renderHeight, m_rowPitch,
                                      m_readbackBuffer);
                    }
                    return true;
                }
            }
        }
        std::fprintf(stderr, "FAIL: frame readback did not complete\n");
        return false;
    }

    bool UploadFrameLights()
    {
        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 9001ull;
        sun.color = { 3.5f, 3.2f, 2.8f };
        sun.direction = { 0.15f, 0.25f, -0.95f };
        sun.angularDiameterDegrees = 1.5f;
        if (!CheckQr(qrUploadDirectionalLight(m_instance, &sun), "upload sun"))
        {
            return false;
        }

        const float lightPositions[3][3] = {
            { 0.0f, 4.2f, 3.1f },
            { 0.0f, -4.0f, 3.1f },
            { -2.2f, 2.5f, 2.4f },
        };
        const float lightColors[3][3] = {
            { 42.0f, 34.0f, 24.0f },
            { 28.0f, 32.0f, 40.0f },
            { 30.0f, 22.0f, 16.0f },
        };
        for (int i = 0; i < 3; i++)
        {
            QrSphericalLightUploadInfo sp = {};
            sp.uniqueID = 9100ull + uint64_t(i);
            sp.position = { lightPositions[i][0], lightPositions[i][1], lightPositions[i][2] };
            sp.color = { lightColors[i][0], lightColors[i][1], lightColors[i][2] };
            sp.radius = 0.25f;
            if (!CheckQr(qrUploadSphericalLight(m_instance, &sp), "upload spherical light"))
            {
                return false;
            }
        }
        return true;
    }

    bool EnsureReadbackSized()
    {
        if (m_sized)
        {
            return true;
        }
        if (!CheckQr(qrGetFrameReadbackRequirements(
                         m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
                         &m_renderWidth, &m_renderHeight, &m_rowPitch, &m_bufferSize),
                     "readback reqs"))
        {
            return false;
        }
        m_readbackBuffer.resize(size_t(m_bufferSize));
        m_sized = true;
        return true;
    }

    bool CreateMaterials()
    {
        auto makeSolidTex = [&](const uint8_t rgba[4], const uint8_t *nrmOpt, QrMaterial &out) {
            uint8_t alb16[16];
            uint8_t nrm16[16];
            for (int i = 0; i < 4; i++)
            {
                std::memcpy(alb16 + i * 4, rgba, 4);
                if (nrmOpt != nullptr)
                {
                    std::memcpy(nrm16 + i * 4, nrmOpt, 4);
                }
            }
            QrMaterialCreateInfo ci = {};
            ci.size = { 2, 2 };
            ci.filter = QR_SAMPLER_FILTER_LINEAR;
            ci.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            ci.textures.pDataAlbedoAlpha = alb16;
            ci.textures.pDataNormal = (nrmOpt != nullptr) ? nrm16 : nullptr;
            return CheckQr(qrCreateMaterial(m_instance, &ci, &out), "create material");
        };

        const uint8_t wallRgba[4] = { 170, 165, 155, 255 };
        const uint8_t floorRgba[4] = { 110, 125, 130, 255 };
        const uint8_t accentRgba[4] = { 235, 145, 70, 255 };
        const uint8_t glassRgba[4] = { 235, 245, 255, 255 };
        // Flat normal (128,128,255) + glass transparency 0.65 (alpha 166)
        const uint8_t glassNrm[4] = { 128, 128, 255, 166 };
        const uint8_t waterRgba[4] = { 180, 220, 240, 255 };

        return makeSolidTex(wallRgba, nullptr, m_wallMat) &&
               makeSolidTex(floorRgba, nullptr, m_floorMat) &&
               makeSolidTex(accentRgba, nullptr, m_backAccentMat) &&
               makeSolidTex(glassRgba, glassNrm, m_glassMat) &&
               makeSolidTex(waterRgba, nullptr, m_waterMat);
    }

    static void OnPrint(const char *message, void *userData)
    {
        if (message == nullptr)
        {
            return;
        }
        auto *self = static_cast<GlassWaterHarness *>(userData);
        if (self != nullptr && qray::test::IsValidationErrorMessage(message))
        {
            self->m_validationErrors.fetch_add(1u, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }

    uint32_t m_width = kDefaultWidth;
    uint32_t m_height = kDefaultHeight;
    std::string m_shaderDir;
    std::string m_blueNoisePath;
    std::string m_waterNormalPath;
    std::string m_configPath;
    TestWindow m_window;

    QrInstance m_instance = nullptr;
    qray::QrayGpuContext m_gpuContext = {};
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;

    QrMaterial m_wallMat = QR_NO_MATERIAL;
    QrMaterial m_floorMat = QR_NO_MATERIAL;
    QrMaterial m_backAccentMat = QR_NO_MATERIAL;
    QrMaterial m_glassMat = QR_NO_MATERIAL;
    QrMaterial m_waterMat = QR_NO_MATERIAL;

    bool m_sized = false;
    uint32_t m_renderWidth = 0;
    uint32_t m_renderHeight = 0;
    uint32_t m_rowPitch = 0;
    uint64_t m_bufferSize = 0;
    std::vector<uint8_t> m_readbackBuffer;
    std::atomic<uint32_t> m_validationErrors{ 0u };
};

bool VerifySceneVisuals(const std::vector<BenchResult> &results)
{
    const BenchResult &g1 = results[1];
    const BenchResult &g3 = results[2];
    const BenchResult &wt = results[3];

    if (g1.metrics.meanLuma < 0.03f || g1.metrics.checkerColDiff > 0.10f)
    {
        std::fprintf(stderr, "FAIL glass_1 visuals: luma=%.4f checkerDiff=%.4f\n",
                     g1.metrics.meanLuma, g1.metrics.checkerColDiff);
        return false;
    }
    if (g1.metrics.centerFlankLuma > 0.05f &&
        g1.metrics.centerDiscLuma < g1.metrics.centerFlankLuma * 0.94f)
    {
        std::fprintf(stderr, "FAIL glass_1 center disc artifact: disc=%.4f flank=%.4f\n",
                     g1.metrics.centerDiscLuma, g1.metrics.centerFlankLuma);
        return false;
    }
    if (g3.metrics.meanLuma < 0.02f || g3.metrics.checkerColDiff > 0.10f)
    {
        std::fprintf(stderr, "FAIL glass_3 visuals: luma=%.4f checkerDiff=%.4f\n",
                     g3.metrics.meanLuma, g3.metrics.checkerColDiff);
        return false;
    }
    if (g3.metrics.centerFlankLuma > 0.05f &&
        g3.metrics.centerDiscLuma < g3.metrics.centerFlankLuma * 0.94f)
    {
        std::fprintf(stderr, "FAIL glass_3 center disc artifact: disc=%.4f flank=%.4f\n",
                     g3.metrics.centerDiscLuma, g3.metrics.centerFlankLuma);
        return false;
    }
    if (g3.metrics.centerRgb[2] <= g3.metrics.centerRgb[0] * 0.70f)
    {
        std::fprintf(stderr, "FAIL glass_3 tint lost: centerRGB=(%.3f, %.3f, %.3f)\n",
                     g3.metrics.centerRgb[0], g3.metrics.centerRgb[1], g3.metrics.centerRgb[2]);
        return false;
    }
    if (wt.metrics.meanLuma < 0.02f || wt.metrics.checkerColDiff > 0.10f)
    {
        std::fprintf(stderr, "FAIL water visuals: luma=%.4f checkerDiff=%.4f\n",
                     wt.metrics.meanLuma, wt.metrics.checkerColDiff);
        return false;
    }
    return true;
}

struct RegressionPassOptions
{
    uint32_t width = kDefaultWidth;
    uint32_t height = kDefaultHeight;
    bool enableValidation = true;
    bool benchMode = false;
    std::string shaderDir;
    std::string blueNoisePath;
    std::string waterNormalPath;
    std::filesystem::path dumpDir;
};

void PrintCaseBenchResults(const std::vector<BenchResult> &results)
{
    for (const BenchResult &r : results)
    {
        if (r.avgGpuMs > 0.0)
        {
            std::printf("CASE %-20s avg_ms=%.3f fps=%.2f gpu_ms=%.3f gpu_fps=%.2f meanLuma=%.4f centerRGB=(%.3f,%.3f,%.3f) checkerDiff=%.4f\n",
                        r.name.c_str(), r.avgMs, r.fps, r.avgGpuMs, r.gpuFps, r.metrics.meanLuma,
                        r.metrics.centerRgb[0], r.metrics.centerRgb[1], r.metrics.centerRgb[2],
                        r.metrics.checkerColDiff);
        }
        else
        {
            std::printf("CASE %-20s avg_ms=%.3f fps=%.2f meanLuma=%.4f centerRGB=(%.3f,%.3f,%.3f) checkerDiff=%.4f\n",
                        r.name.c_str(), r.avgMs, r.fps, r.metrics.meanLuma,
                        r.metrics.centerRgb[0], r.metrics.centerRgb[1], r.metrics.centerRgb[2],
                        r.metrics.checkerColDiff);
        }
        if (!r.gpuPassSummary.empty())
        {
            std::printf("  GPU_PASSES %-15s %s\n", r.name.c_str(), r.gpuPassSummary.c_str());
        }
    }
    std::fflush(stdout);
}

bool RunStaticBenchCases(GlassWaterHarness &harness, const RegressionPassOptions &opts,
                         std::vector<BenchResult> &outResults)
{
    struct CaseSpec
    {
        GlassWaterHarness::SceneMode mode;
        const char *name;
    };
    const CaseSpec cases[] = {
        { GlassWaterHarness::SceneMode::Corridor, "corridor_baseline" },
        { GlassWaterHarness::SceneMode::Glass1, "glass_1_closeup" },
        { GlassWaterHarness::SceneMode::Glass3, "glass_3_closeup" },
        { GlassWaterHarness::SceneMode::Water, "water_closeup" },
    };

    outResults.resize(4);
    for (size_t i = 0; i < 4; i++)
    {
        const std::filesystem::path dumpPath = opts.dumpDir.empty()
            ? std::filesystem::path()
            : (opts.dumpDir / (std::string(cases[i].name) + ".ppm"));
        if (!harness.MeasureCase(cases[i].mode, cases[i].name, opts.benchMode, 0.0f, dumpPath,
                                 outResults[i]))
        {
            return false;
        }
    }
    return true;
}

bool RunDynamicMotionChecks(GlassWaterHarness &harness, const std::filesystem::path &dumpDir)
{
    return harness.VerifyDynamicMotion(GlassWaterHarness::SceneMode::Glass3, "glass_3_textured",
                                       0.0f, dumpDir, "dyn_glass3_tex") &&
           harness.VerifyDynamicMotion(GlassWaterHarness::SceneMode::Glass3, "glass_3_grey",
                                       0.5f, dumpDir, "dyn_glass3_grey") &&
           harness.VerifyDynamicMotion(GlassWaterHarness::SceneMode::Water, "water_grey",
                                       0.5f, dumpDir, "dyn_water_grey");
}

bool RunRegressionPass(const RegressionPassOptions &opts)
{
    TempConfigFile cfg;
    if (!cfg.Create(opts.enableValidation))
    {
        std::fprintf(stderr, "FAIL: temp config create\n");
        return false;
    }

    GlassWaterHarness harness(opts.width, opts.height, opts.shaderDir, opts.blueNoisePath,
                              opts.waterNormalPath, cfg.path.string());
    if (!harness.Init())
    {
        return false;
    }

    std::vector<BenchResult> results;
    if (!RunStaticBenchCases(harness, opts, results))
    {
        return false;
    }
    PrintCaseBenchResults(results);

    if (!VerifySceneVisuals(results) || !RunDynamicMotionChecks(harness, opts.dumpDir))
    {
        return false;
    }
    if (opts.enableValidation && harness.ValidationErrors() != 0u)
    {
        std::fprintf(stderr, "FAIL: Vulkan validation reported %u error(s)\n",
                     harness.ValidationErrors());
        return false;
    }

    std::printf("VALIDATION_ERRORS=%u\n", harness.ValidationErrors());
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <shader-dir> <texture-dir> [--bench] [--dump-dir <dir>]\n", argv[0]);
        return 1;
    }

    std::string shaderDir = argv[1];
    if (!shaderDir.empty() && shaderDir.back() != '/' && shaderDir.back() != '\\')
    {
        shaderDir.push_back('/');
    }
    const std::string texDir = argv[2];
    const std::string blueNoisePath = texDir + "/BlueNoise_LDR_RGBA_128.png";
    const std::string waterNormalPath = texDir + "/WaterNormal_n.png";

    bool benchMode = false;
    std::filesystem::path dumpDir;
    for (int i = 3; i < argc; i++)
    {
        if (std::strcmp(argv[i], "--bench") == 0)
        {
            benchMode = true;
        }
        else if (std::strcmp(argv[i], "--dump-dir") == 0 && i + 1 < argc)
        {
            dumpDir = argv[++i];
            std::filesystem::create_directories(dumpDir);
        }
    }

    if (benchMode)
    {
        const RegressionPassOptions benchOpts{
            kBenchWidth, kBenchHeight, false, true, shaderDir, blueNoisePath, waterNormalPath, dumpDir,
        };
        if (!RunRegressionPass(benchOpts))
        {
            return 1;
        }
    }

    if (!qray::test::IsVulkanValidationLayerAvailable())
    {
        std::fprintf(stderr, "VK_LAYER_KHRONOS_validation must be available\n");
        return 1;
    }

    const RegressionPassOptions valOpts{
        kDefaultWidth, kDefaultHeight, true, false, shaderDir, blueNoisePath, waterNormalPath,
        benchMode ? std::filesystem::path() : dumpDir,
    };
    if (!RunRegressionPass(valOpts))
    {
        return 1;
    }

    std::printf("GlassWaterRegressionGpu PASSED\n");
    return 0;
}
