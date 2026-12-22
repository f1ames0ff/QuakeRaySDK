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

#include "GpuContextInternal.h"
#include "RHI/RhiTextureSource.h"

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

constexpr uint32_t kWidth = 640;
constexpr uint32_t kHeight = 360;
constexpr float kFovY = 1.0471975512f; // 60 deg
constexpr float kTanHalfFovY = 0.57735026919f;
constexpr float kTanHalfFovX = kTanHalfFovY * (float(kWidth) / float(kHeight));

constexpr uint64_t kStaticMirrorId = 100;
constexpr uint64_t kStaticBackWallId = 101;
constexpr uint64_t kMovableMirrorId = 200;
constexpr uint64_t kMovableBackWallId = 201;
constexpr uint64_t kSplitGlassId = 300;
constexpr uint64_t kSplitGlassBackWallId = 301;
constexpr uint64_t kSplitGlassDId = 400;
constexpr uint64_t kSplitGlassDBackWallId = 401;
constexpr uint64_t kSplitGlassDRoomWallId = 402;

constexpr uint64_t kPlayerViewerId = 0x4000000000000101ull;
constexpr uint64_t kDynamicNpcId = 0x4000000000000102ull;
constexpr uint64_t kGlassTargetId = 0x4000000000000103ull;

constexpr float kZoneBOffsetX = 30.0f;
constexpr float kZoneCOffsetX = 60.0f;
constexpr float kZoneDOffsetX = 90.0f;

constexpr uint32_t kFrontIndices[6] = { 0, 1, 2, 0, 2, 3 };
constexpr uint32_t kBackIndices[6] = { 0, 2, 1, 0, 3, 2 };

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

void OpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *data = nullptr;
    *size = 0;
    *fileHandle = nullptr;

    std::ifstream file(path, std::ios::binary | std::ios::ate);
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

bool Check(QrResult result, const char *what)
{
    if (result != QR_SUCCESS)
    {
        std::fprintf(stderr, "%s: %s\n", what, qrGetResultDescription(result));
        return false;
    }
    return true;
}

bool HasValidationLayer()
{
    uint32_t count = 0;
    if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS || count == 0)
    {
        return false;
    }
    std::vector<VkLayerProperties> layers(count);
    if (vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS)
    {
        return false;
    }
    for (const VkLayerProperties &layer : layers)
    {
        if (std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0)
        {
            return true;
        }
    }
    return false;
}

float HalfToFloat(uint16_t h)
{
    const uint32_t sign = uint32_t(h & 0x8000u) << 16;
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;

    uint32_t bits = 0;
    if (exp == 0)
    {
        if (mant != 0)
        {
            uint32_t m = mant;
            int e = -14;
            while ((m & 0x0400u) == 0)
            {
                m <<= 1;
                e--;
            }
            m &= 0x03FFu;
            bits = sign | (uint32_t(e + 127) << 23) | (m << 13);
        }
        else
        {
            bits = sign;
        }
    }
    else if (exp == 31)
    {
        bits = sign | 0x7F800000u | (mant << 13);
    }
    else
    {
        bits = sign | ((exp + 112u) << 23) | (mant << 13);
    }

    float out = 0.0f;
    std::memcpy(&out, &bits, sizeof(out));
    return out;
}

uint32_t CheckerboardX(uint32_t regX, uint32_t regY, uint32_t width)
{
    const uint32_t isOdd = (regX + (regY & 1u)) & 1u;
    return isOdd * (width / 2u) + (regX / 2u);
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
               ("qray_reflection_motion_" + std::to_string(pid) + ".cfg");
        std::ofstream out(path, std::ios::trunc);
        if (!out)
        {
            return false;
        }
        if (enableValidation)
        {
            out << "vulkanvalidation\n";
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

    ~TestWindow()
    {
        Destroy();
    }

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW windowClass = {};
        windowClass.cbSize = sizeof(windowClass);
        windowClass.lpfnWndProc = DefWindowProcW;
        windowClass.hInstance = GetModuleHandleW(nullptr);
        windowClass.hCursor = LoadCursorW(nullptr, IDC_ARROW);
        windowClass.hbrBackground = static_cast<HBRUSH>(GetStockObject(BLACK_BRUSH));
        windowClass.lpszClassName = L"QuakeRayReflectionMotionTest";
        if (RegisterClassExW(&windowClass) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, windowClass.lpszClassName, L"QuakeRay reflection motion test",
                                 WS_OVERLAPPEDWINDOW, 0, 0, kWidth, kHeight,
                                 nullptr, nullptr, windowClass.hInstance, nullptr);
        if (handle == nullptr)
        {
            return false;
        }
        ShowWindow(handle, SW_SHOWNOACTIVATE);
        SetWindowPos(handle, nullptr, -32000, -32000, kWidth, kHeight, SWP_NOZORDER | SWP_NOACTIVATE);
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
        handle = XCreateWindow(display, DefaultRootWindow(display),
                               -32000, -32000, kWidth, kHeight, 0,
                               CopyFromParent, InputOutput, CopyFromParent,
                               CWOverrideRedirect, &attributes);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay reflection motion test");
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

struct RectQuadDesc
{
    float xMin = 0.0f;
    float xMax = 0.0f;
    float yMin = 0.0f;
    float yMax = 0.0f;
    float z = 0.0f;
    float normalZ = 1.0f;
};

void MakeRectQuadVertices(const RectQuadDesc &d, QrVertex out[4])
{
    const float coords[4][2] = {
        { d.xMin, d.yMin },
        { d.xMax, d.yMin },
        { d.xMax, d.yMax },
        { d.xMin, d.yMax },
    };
    const float uvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    for (int i = 0; i < 4; i++)
    {
        out[i] = {};
        out[i].position[0] = coords[i][0];
        out[i].position[1] = coords[i][1];
        out[i].position[2] = d.z;
        out[i].normal[2] = d.normalZ;
        out[i].texCoord[0] = uvs[i][0];
        out[i].texCoord[1] = uvs[i][1];
        out[i].packedColor = 0xFFFFFFFFu;
    }
}

struct QuadUploadDesc
{
    uint64_t uniqueId = 0;
    QrGeometryType geomType = QR_GEOMETRY_TYPE_STATIC;
    QrGeometryPassThroughType passType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    QrGeometryPrimaryVisibilityType visType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    const QrVertex *verts = nullptr;
    const uint32_t *indices = kFrontIndices;
    QrMaterial material = QR_NO_MATERIAL;
    float roughness = 0.8f;
    float metallicity = 0.0f;
    const QrFloat4D *glassIorParams = nullptr;
};

struct FrameStepSpec
{
    float camX = 0.0f;
    float camY = 0.0f;
    float camZ = 0.0f;

    bool hasPlayer = false;
    float playerX = 0.0f;
    float playerZ = -1.0f;
    float playerHalfW = 0.7f;

    bool hasNpc = false;
    float npcX = 0.0f;
    float npcZ = 1.0f;

    bool hasGlassTarget = false;
    float glassTargetX = kZoneCOffsetX;

    float movableMirrorDz = 0.0f;
    bool hasLight = true;
    float lightX = 0.0f;
    float lightY = 1.5f;
    float lightZ = -2.5f;
    QrFloat3D lightColor = { 45.0f, 45.0f, 45.0f };

    bool hasRoomLight = false;
    float roomLightX = kZoneDOffsetX;
    float roomLightY = 1.0f;
    float roomLightZ = -4.5f;
    QrFloat3D roomLightColor = { 18.0f, 18.0f, 18.0f };

    bool denoiserEnabled = false;
    bool motionBlurEnabled = false;
    QrRenderUpscaleTechnique upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
    QrDebugDrawFlags debugFlags = 0;
};

struct MotionRoiStats
{
    float meanMx = 0.0f;
    float meanMy = 0.0f;
    float meanMz = 0.0f;
    float meanDlssX = 0.0f;
    float meanDlssY = 0.0f;
    float maxAbsMx = 0.0f;
    float maxAbsMy = 0.0f;
    float maxAbsDlssX = 0.0f;
    float maxAbsDlssY = 0.0f;
    float maxPairDiffDlss = 0.0f;
    bool allFinite = true;
};

struct CapturedFrame
{
    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<std::array<float, 4>> motion;
    std::vector<std::array<float, 2>> motionDlss;
    uint32_t rgbaRowPitch = 0;
    std::vector<uint8_t> rgba;
};

bool IsFinitePair(const std::array<float, 2> &v)
{
    return std::isfinite(v[0]) && std::isfinite(v[1]);
}

bool IsFiniteMotion(const std::array<float, 4> &m)
{
    return std::isfinite(m[0]) && std::isfinite(m[1]) && std::isfinite(m[2]);
}

void AccumulateMotionSample(const std::array<float, 4> &m,
                            const std::array<float, 2> &d,
                            double (&sumM)[3],
                            double (&sumD)[2],
                            MotionRoiStats &stats)
{
    sumM[0] += m[0];
    sumM[1] += m[1];
    sumM[2] += m[2];
    sumD[0] += d[0];
    sumD[1] += d[1];
    stats.maxAbsMx = std::max(stats.maxAbsMx, std::abs(m[0]));
    stats.maxAbsMy = std::max(stats.maxAbsMy, std::abs(m[1]));
    stats.maxAbsDlssX = std::max(stats.maxAbsDlssX, std::abs(d[0]));
    stats.maxAbsDlssY = std::max(stats.maxAbsDlssY, std::abs(d[1]));
}

void UpdateRowPairDiff(const CapturedFrame &frame, uint32_t y, uint32_t x0, uint32_t x1,
                       MotionRoiStats &stats)
{
    const uint32_t start = ((x0 & ~1u) < x0) ? ((x0 & ~1u) + 2u) : x0;
    for (uint32_t x = start; x + 1u < x1; x += 2u)
    {
        const auto &d0 = frame.motionDlss[size_t(y) * frame.width + x];
        const auto &d1 = frame.motionDlss[size_t(y) * frame.width + x + 1u];
        if (IsFinitePair(d0) && IsFinitePair(d1))
        {
            stats.maxPairDiffDlss = std::max(stats.maxPairDiffDlss,
                                             std::hypot(d0[0] - d1[0], d0[1] - d1[1]));
        }
    }
}

MotionRoiStats ComputeMotionRoi(const CapturedFrame &frame, uint32_t cx, uint32_t cy,
                                uint32_t halfW, uint32_t halfH)
{
    MotionRoiStats stats;
    double sumM[3] = { 0.0, 0.0, 0.0 };
    double sumD[2] = { 0.0, 0.0 };
    uint64_t count = 0;

    const uint32_t x0 = (cx > halfW) ? (cx - halfW) : 0;
    const uint32_t x1 = std::min(frame.width, cx + halfW);
    const uint32_t y0 = (cy > halfH) ? (cy - halfH) : 0;
    const uint32_t y1 = std::min(frame.height, cy + halfH);

    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            const size_t idx = size_t(y) * frame.width + x;
            const auto &m = frame.motion[idx];
            const auto &d = frame.motionDlss[idx];
            if (!IsFiniteMotion(m) || !IsFinitePair(d))
            {
                stats.allFinite = false;
                continue;
            }
            AccumulateMotionSample(m, d, sumM, sumD, stats);
            count++;
        }
        UpdateRowPairDiff(frame, y, x0, x1, stats);
    }

    if (count > 0)
    {
        stats.meanMx = float(sumM[0] / double(count));
        stats.meanMy = float(sumM[1] / double(count));
        stats.meanMz = float(sumM[2] / double(count));
        stats.meanDlssX = float(sumD[0] / double(count));
        stats.meanDlssY = float(sumD[1] / double(count));
    }
    return stats;
}

float ComputeMeanLuma(const CapturedFrame &frame, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    double sum = 0.0;
    uint64_t count = 0;
    for (uint32_t y = y0; y < y1; y++)
    {
        const uint8_t *row = frame.rgba.data() + size_t(y) * frame.rgbaRowPitch;
        for (uint32_t x = x0; x < x1; x++)
        {
            const float r = float(row[x * 4u + 0u]);
            const float g = float(row[x * 4u + 1u]);
            const float b = float(row[x * 4u + 2u]);
            sum += 0.2126 * r + 0.7152 * g + 0.0722 * b;
            count++;
        }
    }
    return count > 0 ? float(sum / double(count)) : 0.0f;
}

struct ImageWrap
{
    VkImage img = VK_NULL_HANDLE;
    uint32_t width = 0;
    uint32_t height = 0;
    nvrhi::TextureHandle tex;
};

struct StagingTarget
{
    std::vector<ImageWrap> wraps;
    nvrhi::StagingTextureHandle staging;
    nvrhi::Format format = nvrhi::Format::RGBA16_FLOAT;
    const char *debugName = nullptr;
};

class ReflectionMotionHarness
{
public:
    ReflectionMotionHarness(const TestWindow &window, std::string shaderFolder,
                            std::string blueNoisePath, std::string configPath)
        : m_window(window)
        , m_shaderFolder(std::move(shaderFolder))
        , m_blueNoisePath(std::move(blueNoisePath))
        , m_configPath(std::move(configPath))
    {
        m_motionTarget.format = nvrhi::Format::RGBA16_FLOAT;
        m_motionTarget.debugName = "ReflMotionStaging";
        m_motionDlssTarget.format = nvrhi::Format::RG16_FLOAT;
        m_motionDlssTarget.debugName = "ReflMotionDlssStaging";
    }

    ~ReflectionMotionHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_gpuContext.pDevice != nullptr)
            {
                m_gpuContext.pDevice->waitForIdle();
            }
            m_motionTarget.staging = nullptr;
            m_motionDlssTarget.staging = nullptr;
            m_motionTarget.wraps.clear();
            m_motionDlssTarget.wraps.clear();
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
    }

    bool Init()
    {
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
        info.pAppName = "QuakeRay Reflection Motion GPU Test";
        info.pAppGUID = "e8c3a501-4b22-4f90-a7d2-89b10f6e2c11";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pConfigPath = m_configPath.c_str();
        info.pfnPrint = &ReflectionMotionHarness::OnPrint;
        info.pUserPrintData = this;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderFolder.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = QR_TRUE;
        info.allowGeometryWithSkyFlag = QR_TRUE;
        info.rasterizedMaxVertexCount = 1u << 14;
        info.rasterizedMaxIndexCount = 1u << 15;
        info.rasterizedVertexColorGamma = QR_TRUE;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 256;
        info.textureSamplerForceMinificationFilterLinear = QR_TRUE;
        info.textureSamplerForceNormalMapFilterLinear = QR_TRUE;
        info.originalAlbedoAlphaTextureIsSRGB = QR_TRUE;
        info.overridenAlbedoAlphaTextureIsSRGB = QR_TRUE;

        const nvrhi::Feature requiredFeature = nvrhi::Feature::RayTracingPipeline;
        const char *requiredInstExt = VK_KHR_SURFACE_EXTENSION_NAME;
        const char *requiredDevExt = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        qray::QrayGpuRequirements reqs = {};
        reqs.header = { sizeof(qray::QrayGpuRequirements), qray::kGpuContextContractVersion };
        reqs.minVulkanApiVersion = VK_API_VERSION_1_3;
        reqs.minimumFramesInFlight = 1;
        reqs.requiredNvrhiFeatures = { &requiredFeature, 1 };
        reqs.requiredInstanceExtensions = { &requiredInstExt, 1 };
        reqs.requiredDeviceExtensions = { &requiredDevExt, 1 };

        if (!Check(qray::qrCreateInstanceWithGpuRequirements(&info, &reqs, &m_instance),
                   "create instance"))
        {
            return false;
        }

        m_gpuContext = {};
        m_gpuContext.header = { sizeof(qray::QrayGpuContext), qray::kGpuContextContractVersion };
        if (!Check(qray::qrGetGpuContext(m_instance, &m_gpuContext), "get gpu context") ||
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
        if (!Check(qrSetSpatialConvention(m_instance, &conv), "set spatial convention"))
        {
            return false;
        }

        qray::QrayGpuFrameHooks hooks = {};
        hooks.header = { sizeof(qray::QrayGpuFrameHooks), qray::kGpuContextContractVersion };
        hooks.pfnCallback = &ReflectionMotionHarness::OnGpuFrame;
        hooks.pUserData = this;
        if (!Check(qray::qrSetGpuFrameHooks(m_instance, &hooks), "set gpu frame hooks"))
        {
            return false;
        }

        return CreateMaterials() && UploadStaticScene();
    }

    bool DrawStep(const FrameStepSpec &spec, bool captureMotion, bool captureRgba,
                  CapturedFrame *outCapture)
    {
        DrawFrameBundle bundle;
        InitDrawFrameBundle(bundle, spec);

        if (!BeginFrameWithFallback() || !Check(qrAcquireFrame(m_instance), "acquire frame") ||
            !EnsureReadbackSized(bundle))
        {
            return false;
        }

        uint64_t requestId = 0;
        bool requestedRgba = false;
        if (captureRgba && !RequestRgbaReadback(requestId, requestedRgba))
        {
            return false;
        }

        m_captureNextMotion = captureMotion;
        bundle.draw.currentTime = m_simTime;
        m_simTime += 0.016;

        if (!UploadFrameScene(spec) ||
            !Check(qrDrawFrame(m_instance, &bundle.draw), "draw frame"))
        {
            m_captureNextMotion = false;
            return false;
        }

        if (captureMotion && outCapture != nullptr)
        {
            m_gpuContext.pDevice->waitForIdle();
            if (!ReadCapturedMotion(*outCapture))
            {
                return false;
            }
        }

        if (requestedRgba && outCapture != nullptr)
        {
            return PumpUntilRgbaReady(spec, requestId, *outCapture);
        }
        return true;
    }

    uint32_t ValidationErrorCount() const
    {
        return m_validationErrors.load(std::memory_order_relaxed);
    }

private:
    struct DrawFrameBundle
    {
        DrawFrameBundle() = default;
        DrawFrameBundle(const DrawFrameBundle &) = delete;
        DrawFrameBundle &operator=(const DrawFrameBundle &) = delete;

        QrDrawFrameRenderResolutionParams res = {};
        QrDrawFrameSkyParams sky = {};
        QrDrawFrameTonemappingParams tonemapping = {};
        QrDrawFrameBloomParams bloom = {};
        QrDrawFrameTexturesParams textures = {};
        QrDrawFrameIlluminationParams illum = {};
        QrDrawFrameReflectRefractParams reflRefr = {};
        QrPostEffectsMotionBlurParams motionBlur = {};
        QrDrawFrameDebugParams debug = {};
        QrDrawFrameInfo draw = {};
    };

    void InitDrawFrameBundle(DrawFrameBundle &bundle, const FrameStepSpec &spec) const
    {
        bundle.res.upscaleTechnique = spec.upscaleTechnique;
        bundle.res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        bundle.res.resolutionMode = (spec.upscaleTechnique == QR_RENDER_UPSCALE_TECHNIQUE_NEAREST)
            ? QR_RENDER_RESOLUTION_MODE_CUSTOM
            : QR_RENDER_RESOLUTION_MODE_NATIVE_AA;
        bundle.res.customRenderSize = { m_renderWidth, m_renderHeight };

        bundle.sky.skyType = QR_SKY_TYPE_COLOR;
        bundle.sky.skyColorDefault = { 0.04f, 0.08f, 0.28f };
        bundle.sky.skyColorMultiplier = 1.0f;
        bundle.sky.skyColorSaturation = 1.0f;
        bundle.sky.skyAmbientLod = 0.0f;
        bundle.sky.skyLightMultiplier = 0.25f;

        bundle.tonemapping.minLogLuminance = -8.0f;
        bundle.tonemapping.maxLogLuminance = 4.0f;
        bundle.tonemapping.luminanceWhitePoint = 4.0f;
        bundle.tonemapping.tonemapPower = 1.0f;
        bundle.tonemapping.chromaPreservation = 0.8f;
        bundle.tonemapping.exposureHighPercentile = 100.0f;
        bundle.tonemapping.minAdaptedLuminance = 0.18f;
        bundle.tonemapping.maxAdaptedLuminance = 0.18f;

        bundle.bloom.bloomIntensity = 0.0f;
        bundle.bloom.inputThreshold = 1.0f;
        bundle.bloom.bloomEmissionMultiplier = 0.0f;

        bundle.textures.normalMapStrength = 1.0f;
        bundle.textures.emissionMapBoost = 1.0f;
        bundle.textures.emissionMaxScreenColor = 4.0f;
        bundle.textures.emissionSharpMask = 1.0f;
        bundle.textures.minRoughness = 0.05f;
        bundle.textures.emissionBlendStrength = 1.0f;
        std::fill(std::begin(bundle.textures.lightStyleScales),
                  std::end(bundle.textures.lightStyleScales), 1.0f);

        bundle.illum.idTech8Configured = QR_TRUE;
        bundle.illum.lightGridEnabled = 1u;
        bundle.illum.cellWorldSize = 2.0f;
        bundle.illum.giBounceRays = 0.0f;
        bundle.illum.neeLightSamples = 1u;
        bundle.illum.denoiserEnabled = spec.denoiserEnabled ? QR_TRUE : QR_FALSE;
        bundle.illum.q2DepthGradMode = 1u;

        bundle.reflRefr.maxReflectRefractDepth = 2;
        bundle.reflRefr.typeOfMediaAroundCamera = QR_MEDIA_TYPE_VACUUM;
        bundle.reflRefr.indexOfRefractionGlass = 1.05f;
        bundle.reflRefr.indexOfRefractionWater = 1.33f;
        bundle.reflRefr.waterColor = { 0.8f, 0.9f, 1.0f };
        bundle.reflRefr.acidColor = { 0.3f, 0.9f, 0.3f };
        bundle.reflRefr.waterTextureAreaScale = 1.0f;

        bundle.motionBlur.isActive = spec.motionBlurEnabled ? QR_TRUE : QR_FALSE;
        bundle.motionBlur.intensity = 1.0f;
        bundle.motionBlur.cameraMotionScale = 0.6f;
        bundle.motionBlur.maxBlurRadiusPx = 24.0f;
        bundle.motionBlur.sampleCount = 8;
        bundle.motionBlur.blurFirstPersonWeapon = QR_FALSE;

        bundle.debug.drawFlags = spec.debugFlags;

        const float viewMat[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            -spec.camX, -spec.camY, -spec.camZ, 1.0f,
        };
        std::memcpy(bundle.draw.view, viewMat, sizeof(viewMat));
        bundle.draw.worldUpVector = { { 0.0f, 1.0f, 0.0f } };
        bundle.draw.fovYRadians = kFovY;
        bundle.draw.cameraNear = 0.1f;
        bundle.draw.cameraFar = 100.0f;
        bundle.draw.rayLength = 100.0f;
        bundle.draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        bundle.draw.disableEyeAdaptation = QR_TRUE;
        bundle.draw.forceAntiFirefly = QR_TRUE;
        bundle.draw.pRenderResolutionParams = &bundle.res;
        bundle.draw.pSkyParams = &bundle.sky;
        bundle.draw.pTonemappingParams = &bundle.tonemapping;
        bundle.draw.pBloomParams = &bundle.bloom;
        bundle.draw.pTexturesParams = &bundle.textures;
        bundle.draw.pIlluminationParams = &bundle.illum;
        bundle.draw.pReflectRefractParams = &bundle.reflRefr;
        bundle.draw.postEffectParams.pMotionBlur = &bundle.motionBlur;
        bundle.draw.pDebugParams = (spec.debugFlags != 0) ? &bundle.debug : nullptr;
    }

    bool EnsureReadbackSized(DrawFrameBundle &bundle)
    {
        if (m_sized)
        {
            return true;
        }
        if (!Check(qrGetFrameReadbackRequirements(
                       m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
                       &m_renderWidth, &m_renderHeight, &m_rowPitch, &m_bufferSize),
                   "readback requirements"))
        {
            return false;
        }
        m_readbackBuffer.resize(size_t(m_bufferSize));
        bundle.res.customRenderSize = { m_renderWidth, m_renderHeight };
        m_sized = true;
        return true;
    }

    bool RequestRgbaReadback(uint64_t &requestId, bool &requested)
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

        const QrResult r = qrRequestFrameReadback(m_instance, &rb, &requestId);
        if (!Check(r, "request readback"))
        {
            return false;
        }
        requested = true;
        return true;
    }

    bool PumpUntilRgbaReady(const FrameStepSpec &spec, uint64_t requestId, CapturedFrame &outCapture)
    {
        for (int attempt = 0; attempt < 12; attempt++)
        {
            QrBool32 done = QR_FALSE;
            if (!Check(qrGetFrameReadbackStatus(m_instance, requestId, &done), "readback status"))
            {
                return false;
            }
            if (done == QR_TRUE)
            {
                m_gpuContext.pDevice->waitForIdle();
                outCapture.width = m_renderWidth;
                outCapture.height = m_renderHeight;
                outCapture.rgbaRowPitch = m_rowPitch;
                outCapture.rgba = m_readbackBuffer;
                return true;
            }

            DrawFrameBundle bundle;
            InitDrawFrameBundle(bundle, spec);
            if (!BeginFrameWithFallback() || !Check(qrAcquireFrame(m_instance), "pump acquire"))
            {
                return false;
            }
            bundle.draw.currentTime = m_simTime;
            m_simTime += 0.016;
            if (!UploadFrameScene(spec) || !Check(qrDrawFrame(m_instance, &bundle.draw), "pump draw"))
            {
                return false;
            }
        }
        std::fprintf(stderr, "frame readback did not complete\n");
        return false;
    }

    bool BeginFrameWithFallback()
    {
        QrStartFrameInfo start = {};
        start.presentMode = m_presentMode;
        start.maxFrameLatency = 1;
        start.hasFocus = QR_TRUE;
        QrResult r = qrStartFrame(m_instance, &start);
        if (r == QR_FEATURE_UNAVAILABLE && m_presentMode == QR_PRESENT_MODE_IMMEDIATE)
        {
            m_presentMode = QR_PRESENT_MODE_VSYNC;
            start.presentMode = m_presentMode;
            r = qrStartFrame(m_instance, &start);
        }
        return Check(r, "start frame");
    }

    bool CreateMaterials()
    {
        const uint8_t white[16] = {
            240, 240, 240, 255, 240, 240, 240, 255,
            240, 240, 240, 255, 240, 240, 240, 255,
        };
        const uint8_t dark[16] = {
            16, 16, 16, 255, 16, 16, 16, 255,
            16, 16, 16, 255, 16, 16, 16, 255,
        };
        const uint8_t mid[16] = {
            130, 145, 165, 255, 130, 145, 165, 255,
            130, 145, 165, 255, 130, 145, 165, 255,
        };

        QrMaterialCreateInfo info = {};
        info.size = { 2, 2 };
        info.filter = QR_SAMPLER_FILTER_NEAREST;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

        info.textures.pDataAlbedoAlpha = white;
        if (!Check(qrCreateMaterial(m_instance, &info, &m_whiteMat), "create white mat"))
        {
            return false;
        }
        info.textures.pDataAlbedoAlpha = dark;
        if (!Check(qrCreateMaterial(m_instance, &info, &m_darkMat), "create dark mat"))
        {
            return false;
        }
        info.textures.pDataAlbedoAlpha = mid;
        return Check(qrCreateMaterial(m_instance, &info, &m_midMat), "create mid mat");
    }

    bool UploadQuadGeometry(const QuadUploadDesc &desc)
    {
        QrGeometryUploadInfo geom = {};
        geom.uniqueID = desc.uniqueId;
        geom.flags = 0;
        geom.geomType = desc.geomType;
        geom.passThroughType = desc.passType;
        geom.visibilityType = desc.visType;
        geom.vertexCount = 4;
        geom.pVertices = desc.verts;
        geom.indexCount = 6;
        geom.pIndices = desc.indices;
        geom.layerColors[0] = { 1.0f, 1.0f, 1.0f, (desc.glassIorParams != nullptr) ? 0.95f : 1.0f };
        geom.layerColors[1] = { 1.0f, 1.0f, 1.0f, 1.0f };
        if (desc.glassIorParams != nullptr)
        {
            geom.layerColors[2] = *desc.glassIorParams;
        }
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geom.geomMaterial.layerMaterials[0] = desc.material;
        geom.defaultRoughness = desc.roughness;
        geom.defaultMetallicity = desc.metallicity;
        geom.transform = MakeTranslationTransform(0.0f, 0.0f, 0.0f);
        return Check(qrUploadGeometry(m_instance, &geom), "upload quad geometry");
    }

    bool UploadStaticScene()
    {
        if (!Check(qrBeginStaticGeometries(m_instance), "begin static"))
        {
            return false;
        }

        QrVertex verts[4] = {};

        // Zone A: static mirror at z=-4, dark back wall at z=+4 (y in [-6, +1.0], upper part open to sky).
        MakeRectQuadVertices({ -8.0f, +8.0f, -4.0f, +4.0f, -4.0f, 1.0f }, verts);
        if (!UploadQuadGeometry({ kStaticMirrorId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kFrontIndices, m_whiteMat, 0.0f, 1.0f }))
        {
            return false;
        }

        MakeRectQuadVertices({ -16.0f, +16.0f, -6.0f, +1.0f, +4.0f, -1.0f }, verts);
        if (!UploadQuadGeometry({ kStaticBackWallId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kBackIndices, m_darkMat, 0.9f, 0.0f }))
        {
            return false;
        }

        // Zone B: movable mirror (STATIC_MOVABLE) centered at x=30, z=-4 + static back wall at z=+4.
        MakeRectQuadVertices({ kZoneBOffsetX - 8.0f, kZoneBOffsetX + 8.0f, -4.0f, +4.0f, -4.0f, 1.0f }, verts);
        if (!UploadQuadGeometry({ kMovableMirrorId, QR_GEOMETRY_TYPE_STATIC_MOVABLE,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kFrontIndices, m_whiteMat, 0.0f, 1.0f }))
        {
            return false;
        }

        MakeRectQuadVertices({ kZoneBOffsetX - 12.0f, kZoneBOffsetX + 12.0f, -6.0f, +6.0f, +4.0f, -1.0f }, verts);
        if (!UploadQuadGeometry({ kMovableBackWallId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kBackIndices, m_midMat, 0.9f, 0.0f }))
        {
            return false;
        }

        // Zone C: split glass centered at x=60, z=-3 + static back wall behind camera at z=+4.
        const QrFloat4D glassParams = { 1.05f, 0.0f, 0.0f, 0.0f };
        MakeRectQuadVertices({ kZoneCOffsetX - 8.0f, kZoneCOffsetX + 8.0f, -4.0f, +4.0f, -3.0f, 1.0f }, verts);
        if (!UploadQuadGeometry({ kSplitGlassId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kFrontIndices, m_whiteMat, 0.0f, 0.0f, &glassParams }))
        {
            return false;
        }

        MakeRectQuadVertices({ kZoneCOffsetX - 12.0f, kZoneCOffsetX + 12.0f, -6.0f, +6.0f, +4.0f, -1.0f }, verts);
        if (!UploadQuadGeometry({ kSplitGlassBackWallId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kBackIndices, m_midMat, 0.9f, 0.0f }))
        {
            return false;
        }

        // Zone D: reflective coated split glass (IOR 1.65) at x=90, z=-3 with dark wall behind camera and lit room behind glass.
        const QrFloat4D coatedGlassParams = { 1.65f, 0.0f, 0.0f, 0.0f };
        MakeRectQuadVertices({ kZoneDOffsetX - 8.0f, kZoneDOffsetX + 8.0f, -4.0f, +4.0f, -3.0f, 1.0f }, verts);
        if (!UploadQuadGeometry({ kSplitGlassDId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kFrontIndices, m_whiteMat, 0.0f, 0.0f, &coatedGlassParams }))
        {
            return false;
        }

        MakeRectQuadVertices({ kZoneDOffsetX - 12.0f, kZoneDOffsetX + 12.0f, -6.0f, +6.0f, +4.0f, -1.0f }, verts);
        if (!UploadQuadGeometry({ kSplitGlassDBackWallId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kBackIndices, m_darkMat, 0.9f, 0.0f }))
        {
            return false;
        }

        MakeRectQuadVertices({ kZoneDOffsetX - 12.0f, kZoneDOffsetX + 12.0f, -6.0f, +6.0f, -8.0f, 1.0f }, verts);
        if (!UploadQuadGeometry({ kSplitGlassDRoomWallId, QR_GEOMETRY_TYPE_STATIC,
                                  QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                  QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                  verts, kFrontIndices, m_midMat, 0.9f, 0.0f }))
        {
            return false;
        }

        if (!Check(qrSubmitStaticGeometries(m_instance), "submit static"))
        {
            return false;
        }

        const uint8_t skyVisBit = 1u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        return Check(qrUploadClusterSkyVisibility(m_instance, &skyVis), "upload sky vis");
    }

    bool UploadFrameScene(const FrameStepSpec &spec)
    {
        QrUpdateTransformInfo update = {};
        update.movableStaticUniqueID = kMovableMirrorId;
        update.transform = MakeTranslationTransform(0.0f, 0.0f, spec.movableMirrorDz);
        if (!Check(qrUpdateGeometryTransform(m_instance, &update), "update movable mirror"))
        {
            return false;
        }

        QrVertex verts[4] = {};
        if (spec.hasPlayer)
        {
            MakeRectQuadVertices({ spec.playerX - spec.playerHalfW, spec.playerX + spec.playerHalfW,
                                   -1.0f, +1.0f, spec.playerZ, -1.0f }, verts);
            if (!UploadQuadGeometry({ kPlayerViewerId, QR_GEOMETRY_TYPE_DYNAMIC,
                                      QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                      QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER,
                                      verts, kBackIndices, m_whiteMat, 0.85f, 0.0f }))
            {
                return false;
            }
        }

        if (spec.hasNpc)
        {
            MakeRectQuadVertices({ spec.npcX - 1.2f, spec.npcX + 1.2f,
                                   -1.2f, +1.2f, spec.npcZ, -1.0f }, verts);
            if (!UploadQuadGeometry({ kDynamicNpcId, QR_GEOMETRY_TYPE_DYNAMIC,
                                      QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                      QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                      verts, kBackIndices, m_midMat, 0.85f, 0.0f }))
            {
                return false;
            }
        }

        if (spec.hasGlassTarget)
        {
            MakeRectQuadVertices({ spec.glassTargetX - 2.5f, spec.glassTargetX + 2.5f,
                                   -2.5f, +2.5f, -6.0f, 1.0f }, verts);
            if (!UploadQuadGeometry({ kGlassTargetId, QR_GEOMETRY_TYPE_DYNAMIC,
                                      QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                                      QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
                                      verts, kFrontIndices, m_midMat, 0.85f, 0.0f }))
            {
                return false;
            }
        }

        if (spec.hasLight)
        {
            QrSphericalLightUploadInfo light = {};
            light.uniqueID = 0x5000000000000001ull;
            light.color = spec.lightColor;
            light.position = { spec.lightX, spec.lightY, spec.lightZ };
            light.radius = 0.25f;
            if (!Check(qrUploadSphericalLight(m_instance, &light), "upload light"))
            {
                return false;
            }
        }

        if (spec.hasRoomLight)
        {
            QrSphericalLightUploadInfo light = {};
            light.uniqueID = 0x5000000000000002ull;
            light.color = spec.roomLightColor;
            light.position = { spec.roomLightX, spec.roomLightY, spec.roomLightZ };
            light.radius = 0.25f;
            if (!Check(qrUploadSphericalLight(m_instance, &light), "upload room light"))
            {
                return false;
            }
        }

        return true;
    }

    static void OnPrint(const char *message, void *userData)
    {
        if (message == nullptr)
        {
            return;
        }
        auto *self = static_cast<ReflectionMotionHarness *>(userData);
        if (self != nullptr &&
            (std::strstr(message, "Vulkan::ERROR::") != nullptr ||
             std::strstr(message, "Validation Error") != nullptr ||
             std::strstr(message, "VUID-") != nullptr))
        {
            self->m_validationErrors.fetch_add(1, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }

    static void QRCONV OnGpuFrame(const qray::QrayGpuFrameCallbackInfo *pInfo, void *pUserData)
    {
        auto *self = static_cast<ReflectionMotionHarness *>(pUserData);
        if (self == nullptr || pInfo == nullptr || pInfo->pCommandList == nullptr ||
            pInfo->phase != qray::QrayGpuFramePhase::BeforePresent || !self->m_captureNextMotion)
        {
            return;
        }
        self->CaptureMotionImages(pInfo->pCommandList, pInfo->frameIndex);
        self->m_captureNextMotion = false;
    }

    void CopyWrappedImageToStaging(nvrhi::ICommandList *cmd, uint32_t frameIndex,
                                   const qray::gpu::DepthNdcImageInfo &info,
                                   StagingTarget &target)
    {
        if (target.wraps.size() <= frameIndex)
        {
            target.wraps.resize(frameIndex + 1);
        }
        ImageWrap &slot = target.wraps[frameIndex];
        if (slot.tex == nullptr || slot.img != info.image ||
            slot.width != info.width || slot.height != info.height)
        {
            slot.tex = qray::rhi::wrapEngineStorageImage(
                m_gpuContext.pDevice,
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(info.image)),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(info.view)),
                info.format, info.width, info.height, target.debugName);
            slot.img = info.image;
            slot.width = info.width;
            slot.height = info.height;
        }
        if (slot.tex == nullptr)
        {
            return;
        }

        if (target.staging == nullptr || m_stagingWidth != info.width || m_stagingHeight != info.height)
        {
            nvrhi::TextureDesc desc;
            desc.width = info.width;
            desc.height = info.height;
            desc.format = target.format;
            desc.dimension = nvrhi::TextureDimension::Texture2D;
            desc.debugName = target.debugName;
            target.staging = m_gpuContext.pDevice->createStagingTexture(desc, nvrhi::CpuAccessMode::Read);
        }
        if (target.staging == nullptr)
        {
            return;
        }

        cmd->beginTrackingTextureState(slot.tex, nvrhi::AllSubresources,
                                       nvrhi::ResourceStates::UnorderedAccess);
        cmd->copyTexture(target.staging, nvrhi::TextureSlice(), slot.tex, nvrhi::TextureSlice());
        cmd->setTextureState(slot.tex, nvrhi::AllSubresources,
                             nvrhi::ResourceStates::UnorderedAccess);
    }

    void CaptureMotionImages(nvrhi::ICommandList *cmd, uint32_t frameIndex)
    {
        qray::gpu::DepthNdcImageInfo motionInfo = {};
        qray::gpu::DepthNdcImageInfo motionDlssInfo = {};
        if (!qray::gpu::GetInstanceMotionImages(m_instance, frameIndex, motionInfo, motionDlssInfo))
        {
            return;
        }

        if (m_stagingWidth != motionInfo.width || m_stagingHeight != motionInfo.height)
        {
            m_motionTarget.staging = nullptr;
            m_motionDlssTarget.staging = nullptr;
        }

        CopyWrappedImageToStaging(cmd, frameIndex, motionInfo, m_motionTarget);
        CopyWrappedImageToStaging(cmd, frameIndex, motionDlssInfo, m_motionDlssTarget);
        m_stagingWidth = motionInfo.width;
        m_stagingHeight = motionInfo.height;
    }

    bool ReadCapturedMotion(CapturedFrame &outCapture)
    {
        if (m_motionTarget.staging == nullptr || m_motionDlssTarget.staging == nullptr ||
            m_stagingWidth == 0 || m_stagingHeight == 0)
        {
            std::fprintf(stderr, "motion staging textures were not captured\n");
            return false;
        }

        size_t motionPitch = 0;
        const void *motionMapped = m_gpuContext.pDevice->mapStagingTexture(
            m_motionTarget.staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &motionPitch);
        size_t dlssPitch = 0;
        const void *dlssMapped = m_gpuContext.pDevice->mapStagingTexture(
            m_motionDlssTarget.staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &dlssPitch);
        if (motionMapped == nullptr || dlssMapped == nullptr)
        {
            if (motionMapped != nullptr)
            {
                m_gpuContext.pDevice->unmapStagingTexture(m_motionTarget.staging);
            }
            if (dlssMapped != nullptr)
            {
                m_gpuContext.pDevice->unmapStagingTexture(m_motionDlssTarget.staging);
            }
            std::fprintf(stderr, "mapStagingTexture failed for motion images\n");
            return false;
        }

        outCapture.width = m_stagingWidth;
        outCapture.height = m_stagingHeight;
        outCapture.motion.resize(size_t(m_stagingWidth) * m_stagingHeight);
        outCapture.motionDlss.resize(size_t(m_stagingWidth) * m_stagingHeight);

        const auto *motionBytes = static_cast<const uint8_t *>(motionMapped);
        const auto *dlssBytes = static_cast<const uint8_t *>(dlssMapped);

        for (uint32_t y = 0; y < m_stagingHeight; y++)
        {
            const uint8_t *mRow = motionBytes + size_t(y) * motionPitch;
            const uint8_t *dRow = dlssBytes + size_t(y) * dlssPitch;
            for (uint32_t x = 0; x < m_stagingWidth; x++)
            {
                const uint32_t cbX = CheckerboardX(x, y, m_stagingWidth);
                uint16_t rawM[4] = {};
                std::memcpy(rawM, mRow + size_t(cbX) * 8u, sizeof(rawM));
                uint16_t rawD[2] = {};
                std::memcpy(rawD, dRow + size_t(x) * 4u, sizeof(rawD));

                const size_t idx = size_t(y) * m_stagingWidth + x;
                outCapture.motion[idx] = {
                    HalfToFloat(rawM[0]), HalfToFloat(rawM[1]),
                    HalfToFloat(rawM[2]), HalfToFloat(rawM[3]),
                };
                outCapture.motionDlss[idx] = {
                    HalfToFloat(rawD[0]), HalfToFloat(rawD[1]),
                };
            }
        }

        m_gpuContext.pDevice->unmapStagingTexture(m_motionTarget.staging);
        m_gpuContext.pDevice->unmapStagingTexture(m_motionDlssTarget.staging);
        return true;
    }

    const TestWindow &m_window;
    std::string m_shaderFolder;
    std::string m_blueNoisePath;
    std::string m_configPath;

    QrInstance m_instance = nullptr;
    qray::QrayGpuContext m_gpuContext = {};
    QrMaterial m_whiteMat = QR_NO_MATERIAL;
    QrMaterial m_darkMat = QR_NO_MATERIAL;
    QrMaterial m_midMat = QR_NO_MATERIAL;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;

    bool m_sized = false;
    uint32_t m_renderWidth = kWidth;
    uint32_t m_renderHeight = kHeight;
    uint32_t m_rowPitch = 0;
    uint64_t m_bufferSize = 0;
    std::vector<uint8_t> m_readbackBuffer;

    bool m_captureNextMotion = false;
    StagingTarget m_motionTarget;
    StagingTarget m_motionDlssTarget;
    uint32_t m_stagingWidth = 0;
    uint32_t m_stagingHeight = 0;
    double m_simTime = 1.0;

    std::atomic<uint32_t> m_validationErrors{ 0 };
};

bool CheckPlayerMirrorStrafeFrame(const CapturedFrame &cap, int frameIndex, float expectedWallMx)
{
    const MotionRoiStats playerStats = ComputeMotionRoi(cap, cap.width / 2u, cap.height / 2u, 10, 10);
    const MotionRoiStats wallStats = ComputeMotionRoi(cap, cap.width / 4u, cap.height / 2u, 10, 10);
    const MotionRoiStats skyStats = ComputeMotionRoi(cap, cap.width / 2u, cap.height / 6u, 10, 8);

    const bool playerOk = playerStats.allFinite &&
                          playerStats.maxAbsMx < 0.004f && playerStats.maxAbsMy < 0.004f &&
                          std::abs(playerStats.meanMz) < 0.03f &&
                          playerStats.maxAbsDlssX < 0.004f && playerStats.maxAbsDlssY < 0.004f;
    if (!playerOk)
    {
        std::fprintf(stderr,
                     "Case 1 (player mirror strafe frame %d) failed: motion=(%.5f,%.5f,%.4f) "
                     "maxAbs=(%.5f,%.5f) dlssMax=(%.5f,%.5f)\n",
                     frameIndex, playerStats.meanMx, playerStats.meanMy, playerStats.meanMz,
                     playerStats.maxAbsMx, playerStats.maxAbsMy,
                     playerStats.maxAbsDlssX, playerStats.maxAbsDlssY);
        return false;
    }

    const bool wallOk = wallStats.allFinite &&
                        std::abs(wallStats.meanMx - expectedWallMx) <= 0.003f &&
                        std::abs(wallStats.meanDlssX - expectedWallMx) <= 0.003f;
    if (!wallOk)
    {
        std::fprintf(stderr,
                     "Case 1 (static wall parallax frame %d) failed: wallMx=%.5f dlssX=%.5f expected=%.5f\n",
                     frameIndex, wallStats.meanMx, wallStats.meanDlssX, expectedWallMx);
        return false;
    }

    const bool skyOk = skyStats.allFinite && skyStats.maxAbsDlssX < 0.004f && skyStats.maxAbsDlssY < 0.004f;
    if (!skyOk)
    {
        std::fprintf(stderr,
                     "Case 4b (mirror sky frame %d) failed: finite=%d dlssMax=(%.5f,%.5f)\n",
                     frameIndex, int(skyStats.allFinite), skyStats.maxAbsDlssX, skyStats.maxAbsDlssY);
        return false;
    }

    return true;
}

bool VerifyPlayerMirrorStrafe(ReflectionMotionHarness &harness)
{
    const float stepX = 0.4f;
    const float expectedWallMx = stepX / (2.0f * 12.0f * kTanHalfFovX);

    // Run 4 strafing frames; inspect consecutive even (frame 2) and odd (frame 3) frames.
    for (int f = 0; f < 4; f++)
    {
        FrameStepSpec spec;
        spec.camX = float(f) * stepX;
        spec.hasPlayer = true;
        spec.playerX = spec.camX;
        spec.playerZ = -1.0f;
        spec.lightX = spec.camX;

        CapturedFrame cap;
        const bool check = (f == 2 || f == 3);
        if (!harness.DrawStep(spec, check, false, check ? &cap : nullptr))
        {
            return false;
        }
        if (check && !CheckPlayerMirrorStrafeFrame(cap, f, expectedWallMx))
        {
            return false;
        }
    }
    return true;
}

bool VerifyDynamicNpcInMirror(ReflectionMotionHarness &harness)
{
    // Subcase 2a: stationary camera, dynamic WORLD_0 NPC behind camera moving laterally (+0.35m).
    const float lateralStep = 0.35f;
    const float expectedLateralMx = -lateralStep / (2.0f * 9.0f * kTanHalfFovX);

    FrameStepSpec s0;
    s0.hasNpc = true;
    s0.npcX = -lateralStep;
    s0.npcZ = 1.0f;
    if (!harness.DrawStep(s0, false, false, nullptr))
    {
        return false;
    }

    FrameStepSpec s1 = s0;
    s1.npcX = 0.0f;
    CapturedFrame capLat;
    if (!harness.DrawStep(s1, true, false, &capLat))
    {
        return false;
    }

    const MotionRoiStats latStats = ComputeMotionRoi(capLat, capLat.width / 2u, capLat.height / 2u, 10, 10);
    if (!latStats.allFinite ||
        std::abs(latStats.meanMx - expectedLateralMx) > 0.003f ||
        std::abs(latStats.meanDlssX - expectedLateralMx) > 0.003f ||
        std::abs(latStats.meanMz) > 0.03f)
    {
        std::fprintf(stderr,
                     "Case 2a (NPC lateral mirror) failed: motion=(%.5f,%.5f,%.4f) dlssX=%.5f expected=%.5f\n",
                     latStats.meanMx, latStats.meanMy, latStats.meanMz, latStats.meanDlssX, expectedLateralMx);
        return false;
    }

    // Subcase 2b: NPC moves along mirror normal from z=1.5 to z=1.0 (Householder reflects deltaZ).
    FrameStepSpec n0;
    n0.hasNpc = true;
    n0.npcX = 0.0f;
    n0.npcZ = 1.5f;
    if (!harness.DrawStep(n0, false, false, nullptr))
    {
        return false;
    }

    FrameStepSpec n1 = n0;
    n1.npcZ = 1.0f;
    CapturedFrame capNorm;
    if (!harness.DrawStep(n1, true, false, &capNorm))
    {
        return false;
    }

    const MotionRoiStats normStats = ComputeMotionRoi(capNorm, capNorm.width / 2u, capNorm.height / 2u, 10, 10);
    if (!normStats.allFinite || std::abs(normStats.meanMz - 0.50f) > 0.05f)
    {
        std::fprintf(stderr, "Case 2b (NPC normal mirror) failed: motionZ=%.4f expected=+0.50\n",
                     normStats.meanMz);
        return false;
    }
    return true;
}

bool VerifyMovingMirror(ReflectionMotionHarness &harness)
{
    // Zone B: STATIC_MOVABLE mirror at x=30 translates away from camera by dz=-0.4 -> motionZ = -0.80.
    FrameStepSpec m0;
    m0.camX = kZoneBOffsetX;
    m0.lightX = kZoneBOffsetX;
    m0.movableMirrorDz = 0.0f;
    if (!harness.DrawStep(m0, false, false, nullptr))
    {
        return false;
    }

    FrameStepSpec m1 = m0;
    m1.movableMirrorDz = -0.4f;
    CapturedFrame cap;
    if (!harness.DrawStep(m1, true, false, &cap))
    {
        return false;
    }

    const MotionRoiStats stats = ComputeMotionRoi(cap, cap.width / 2u, cap.height / 2u, 12, 12);
    if (!stats.allFinite || std::abs(stats.meanMz - (-0.80f)) > 0.06f)
    {
        std::fprintf(stderr, "Case 3 (moving mirror) failed: motionZ=%.4f expected=-0.80\n",
                     stats.meanMz);
        return false;
    }
    return true;
}

bool VerifySplitGlassMotion(ReflectionMotionHarness &harness)
{
    // Zone C: checkerboard split glass at z=-3 with moving dynamic target behind glass at z=-6.
    const float stepX = 0.30f;
    const float expectedRefrMx = -stepX / (2.0f * 6.0f * kTanHalfFovX);

    FrameStepSpec g0;
    g0.camX = kZoneCOffsetX;
    g0.lightX = kZoneCOffsetX;
    g0.lightZ = -4.5f;
    g0.hasGlassTarget = true;
    g0.glassTargetX = kZoneCOffsetX - stepX;
    if (!harness.DrawStep(g0, false, false, nullptr))
    {
        return false;
    }

    FrameStepSpec g1 = g0;
    g1.glassTargetX = kZoneCOffsetX;
    CapturedFrame cap;
    if (!harness.DrawStep(g1, true, false, &cap))
    {
        return false;
    }

    const MotionRoiStats stats = ComputeMotionRoi(cap, cap.width / 2u, cap.height / 2u, 16, 16);
    if (!stats.allFinite ||
        stats.maxPairDiffDlss >= 0.005f ||
        std::abs(stats.meanDlssX - expectedRefrMx) > 0.005f)
    {
        std::fprintf(stderr,
                     "Case 4a (split glass) failed: maxPairDiff=%.5f meanDlssX=%.5f expected=%.5f\n",
                     stats.maxPairDiffDlss, stats.meanDlssX, expectedRefrMx);
        return false;
    }
    return true;
}

bool RunStrafeSequenceForFrame(ReflectionMotionHarness &harness, int targetFrame,
                               QrRenderUpscaleTechnique upscale, QrDebugDrawFlags debugFlags,
                               CapturedFrame &outFrame)
{
    const float stepX = 0.35f;
    for (int f = 0; f <= targetFrame; f++)
    {
        FrameStepSpec spec;
        spec.camX = float(f) * stepX;
        spec.hasPlayer = true;
        spec.playerX = spec.camX;
        spec.playerZ = -1.0f;
        spec.playerHalfW = 0.55f;
        spec.lightX = spec.camX;
        spec.denoiserEnabled = true;
        spec.upscaleTechnique = upscale;
        spec.debugFlags = debugFlags;

        const bool isTarget = (f == targetFrame);
        if (!harness.DrawStep(spec, false, isTarget, isTarget ? &outFrame : nullptr))
        {
            return false;
        }
    }
    return true;
}

bool VerifyTemporalStrafeMode(ReflectionMotionHarness &harness,
                              QrRenderUpscaleTechnique upscale,
                              QrDebugDrawFlags debugFlags,
                              const char *label)
{
    CapturedFrame evenFrame;
    CapturedFrame oddFrame;
    if (!RunStrafeSequenceForFrame(harness, 4, upscale, debugFlags, evenFrame) ||
        !RunStrafeSequenceForFrame(harness, 5, upscale, debugFlags, oddFrame))
    {
        return false;
    }

    const uint32_t cx = evenFrame.width / 2u;
    const uint32_t cy = evenFrame.height / 2u;
    // Player half-width at virtual depth 7m: 0.55 / (7 * 1.0264) * 320 ~ 24.5 px.
    // Center ROI: [cx-10, cx+10]; trailing background ROI outside silhouette: [cx-64, cx-38].
    const float evenPlayer = ComputeMeanLuma(evenFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float oddPlayer = ComputeMeanLuma(oddFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float evenTrail = ComputeMeanLuma(evenFrame, cx - 64u, cx - 38u, cy - 12u, cy + 12u);
    const float oddTrail = ComputeMeanLuma(oddFrame, cx - 64u, cx - 38u, cy - 12u, cy + 12u);

    const float minPlayerLuma = (debugFlags != 0) ? 55.0f : 80.0f;
    if (evenPlayer < minPlayerLuma || oddPlayer < minPlayerLuma ||
        evenTrail > evenPlayer * 0.45f || oddTrail > oddPlayer * 0.45f ||
        std::abs(evenPlayer - oddPlayer) > 14.0f ||
        std::abs(evenTrail - oddTrail) > 10.0f)
    {
        std::fprintf(stderr,
                     "Case 5 (%s) failed: player=(%.1f, %.1f) trail=(%.1f, %.1f)\n",
                     label, evenPlayer, oddPlayer, evenTrail, oddTrail);
        return false;
    }

    std::printf("  %s: playerLuma=(%.1f, %.1f) trailLuma=(%.1f, %.1f)\n",
                label, evenPlayer, oddPlayer, evenTrail, oddTrail);
    return true;
}

FrameStepSpec MakeNearMirrorStepSpec(float camX, float camZ, QrRenderUpscaleTechnique upscale)
{
    FrameStepSpec spec;
    spec.camX = camX;
    spec.camZ = camZ;
    spec.hasPlayer = true;
    spec.playerX = camX;
    spec.playerZ = camZ - 0.25f;
    spec.playerHalfW = 0.50f;
    spec.lightX = 0.6f;
    spec.lightY = 1.5f;
    spec.lightZ = -2.5f;
    spec.denoiserEnabled = true;
    spec.motionBlurEnabled = true;
    spec.upscaleTechnique = upscale;
    return spec;
}

bool RunNearMirrorSequence(ReflectionMotionHarness &harness,
                           bool perpendicular,
                           int targetFrame,
                           CapturedFrame &outFrame)
{
    for (int f = 0; f <= targetFrame; f++)
    {
        const float camX = perpendicular ? 0.0f : (float(f) * 0.30f);
        const float camZ = perpendicular ? (float(f) * -0.15f) : 0.0f;
        FrameStepSpec spec = MakeNearMirrorStepSpec(camX, camZ, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3);
        const bool isTarget = (f == targetFrame);
        if (!harness.DrawStep(spec, false, isTarget, isTarget ? &outFrame : nullptr))
        {
            return false;
        }
    }
    return true;
}

bool VerifyNearCameraMirrorWithMotionBlur(ReflectionMotionHarness &harness)
{
    CapturedFrame statFrame;
    if (!RunNearMirrorSequence(harness, false, 0, statFrame))
    {
        return false;
    }

    const uint32_t cx = statFrame.width / 2u;
    const uint32_t cy = statFrame.height / 2u;
    const float statPlayer = ComputeMeanLuma(statFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);

    for (int mode = 0; mode < 2; mode++)
    {
        const bool perpendicular = (mode == 1);
        const char *modeName = perpendicular ? "walk" : "strafe";
        CapturedFrame evenFrame;
        CapturedFrame oddFrame;
        if (!RunNearMirrorSequence(harness, perpendicular, 4, evenFrame) ||
            !RunNearMirrorSequence(harness, perpendicular, 5, oddFrame))
        {
            return false;
        }

        const float evenPlayer = ComputeMeanLuma(evenFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
        const float oddPlayer = ComputeMeanLuma(oddFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
        const uint32_t trailOff = perpendicular ? 56u : 46u;
        const float evenTrail = ComputeMeanLuma(evenFrame, cx - trailOff - 16u, cx - trailOff, cy - 12u, cy + 12u);
        const float oddTrail = ComputeMeanLuma(oddFrame, cx - trailOff - 16u, cx - trailOff, cy - 12u, cy + 12u);

        if (statPlayer < 80.0f ||
            evenPlayer < statPlayer * 0.70f || oddPlayer < statPlayer * 0.70f ||
            evenTrail > evenPlayer * 0.45f || oddTrail > oddPlayer * 0.45f ||
            std::abs(evenPlayer - oddPlayer) > 15.0f)
        {
            std::fprintf(stderr,
                         "Case 6 (near-camera mirror + motion blur %s) failed: stat=%.1f player=(%.1f, %.1f) trail=(%.1f, %.1f)\n",
                         modeName, statPlayer, evenPlayer, oddPlayer, evenTrail, oddTrail);
            return false;
        }

        std::printf("  Mirror+MB %s: stat=%.1f playerLuma=(%.1f, %.1f) trailLuma=(%.1f, %.1f)\n",
                    modeName, statPlayer, evenPlayer, oddPlayer, evenTrail, oddTrail);
    }
    return true;
}

FrameStepSpec MakeSplitGlassStepSpec(float camX,
                                     float camZ,
                                     bool hasPlayer,
                                     QrRenderUpscaleTechnique upscale,
                                     QrDebugDrawFlags debugFlags)
{
    FrameStepSpec spec;
    spec.camX = camX;
    spec.camZ = camZ;
    spec.hasPlayer = hasPlayer;
    spec.playerX = camX;
    spec.playerZ = camZ - 0.25f;
    spec.playerHalfW = 0.50f;
    spec.lightX = kZoneDOffsetX + 0.6f;
    spec.lightY = 1.0f;
    spec.lightZ = -1.6f;
    spec.lightColor = { 24.0f, 24.0f, 24.0f };
    spec.hasRoomLight = true;
    spec.roomLightX = kZoneDOffsetX + 0.6f;
    spec.roomLightY = 1.5f;
    spec.roomLightZ = -5.5f;
    spec.roomLightColor = { 6.0f, 6.0f, 6.0f };
    spec.denoiserEnabled = true;
    spec.motionBlurEnabled = true;
    spec.upscaleTechnique = upscale;
    spec.debugFlags = debugFlags;
    return spec;
}

struct SplitGlassRenderMode
{
    QrRenderUpscaleTechnique upscale = QR_RENDER_UPSCALE_TECHNIQUE_LINEAR;
    QrDebugDrawFlags debugFlags = 0;
};

bool RunSplitGlassSequence(ReflectionMotionHarness &harness,
                           float stepX,
                           float stepZ,
                           bool hasPlayer,
                           int targetFrame,
                           const SplitGlassRenderMode &mode,
                           CapturedFrame &outFrame)
{
    for (int f = 0; f <= targetFrame; f++)
    {
        const float camX = kZoneDOffsetX + float(f) * stepX;
        const float camZ = float(f) * stepZ;
        FrameStepSpec spec = MakeSplitGlassStepSpec(camX, camZ, hasPlayer, mode.upscale, mode.debugFlags);
        const bool isTarget = (f == targetFrame);
        if (!harness.DrawStep(spec, false, isTarget, isTarget ? &outFrame : nullptr))
        {
            return false;
        }
    }
    return true;
}

struct SplitGlassMotionFrames
{
    const CapturedFrame &bgEven;
    const CapturedFrame &bgOdd;
    const CapturedFrame &evenFrame;
    const CapturedFrame &oddFrame;
};

bool CheckSplitGlassMotionPair(const SplitGlassMotionFrames &frames,
                               float statPlayer,
                               float statContrast,
                               const char *label,
                               const char *modeName)
{
    const uint32_t cx = frames.evenFrame.width / 2u;
    const uint32_t cy = frames.evenFrame.height / 2u;
    const float evenBgCenter = ComputeMeanLuma(frames.bgEven, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float oddBgCenter = ComputeMeanLuma(frames.bgOdd, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float evenBgTrail = ComputeMeanLuma(frames.bgEven, cx - 54u, cx - 38u, cy - 12u, cy + 12u);
    const float oddBgTrail = ComputeMeanLuma(frames.bgOdd, cx - 54u, cx - 38u, cy - 12u, cy + 12u);
    const float evenPlayer = ComputeMeanLuma(frames.evenFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float oddPlayer = ComputeMeanLuma(frames.oddFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float evenGain = evenPlayer - evenBgCenter;
    const float oddGain = oddPlayer - oddBgCenter;
    const float evenTrail = ComputeMeanLuma(frames.evenFrame, cx - 54u, cx - 38u, cy - 12u, cy + 12u);
    const float oddTrail = ComputeMeanLuma(frames.oddFrame, cx - 54u, cx - 38u, cy - 12u, cy + 12u);

    const bool gainOk = (evenGain >= statContrast * 0.50f) && (oddGain >= statContrast * 0.50f);
    const bool parityOk = std::abs(evenPlayer - oddPlayer) <= 12.0f;
    const bool trailOk = (evenTrail <= evenBgTrail + evenGain * 0.40f + 6.0f) &&
                         (oddTrail <= oddBgTrail + oddGain * 0.40f + 6.0f);
    if (!gainOk || !parityOk || !trailOk)
    {
        std::fprintf(stderr,
                     "Case 7 (%s %s) failed: bg=(%.1f, %.1f) stat=%.1f player=(%.1f, %.1f) bgTrail=(%.1f, %.1f) trail=(%.1f, %.1f)\n",
                     label, modeName, evenBgCenter, oddBgCenter, statPlayer, evenPlayer, oddPlayer,
                     evenBgTrail, oddBgTrail, evenTrail, oddTrail);
        return false;
    }

    std::printf("  SplitGlass %s %s: stat=%.1f bg=(%.1f, %.1f) player=(%.1f, %.1f) trail=(%.1f, %.1f)\n",
                label, modeName, statPlayer, evenBgCenter, oddBgCenter, evenPlayer, oddPlayer, evenTrail, oddTrail);
    return true;
}

bool VerifySplitGlassPlayerMotionMode(ReflectionMotionHarness &harness,
                                     QrRenderUpscaleTechnique upscale,
                                     QrDebugDrawFlags debugFlags,
                                     const char *label)
{
    const SplitGlassRenderMode renderMode = { upscale, debugFlags };
    CapturedFrame bgFrame;
    CapturedFrame statFrame;
    if (!RunSplitGlassSequence(harness, 0.0f, 0.0f, false, 2, renderMode, bgFrame) ||
        !RunSplitGlassSequence(harness, 0.0f, 0.0f, true, 3, renderMode, statFrame))
    {
        return false;
    }

    const uint32_t cx = statFrame.width / 2u;
    const uint32_t cy = statFrame.height / 2u;
    const float bgCenter = ComputeMeanLuma(bgFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float statPlayer = ComputeMeanLuma(statFrame, cx - 10u, cx + 10u, cy - 12u, cy + 12u);
    const float statContrast = statPlayer - bgCenter;
    if (statContrast < 20.0f)
    {
        std::fprintf(stderr,
                     "Case 7 (%s) static baseline contrast too low: bg=%.1f stat=%.1f\n",
                     label, bgCenter, statPlayer);
        return false;
    }

    for (int mode = 0; mode < 2; mode++)
    {
        const bool perpendicular = (mode == 1);
        const char *modeName = perpendicular ? "walk" : "strafe";
        const float stepX = perpendicular ? 0.0f : 0.28f;
        const float stepZ = perpendicular ? -0.14f : 0.0f;
        CapturedFrame bgEven;
        CapturedFrame bgOdd;
        CapturedFrame evenFrame;
        CapturedFrame oddFrame;
        if (!RunSplitGlassSequence(harness, stepX, stepZ, false, 4, renderMode, bgEven) ||
            !RunSplitGlassSequence(harness, stepX, stepZ, false, 5, renderMode, bgOdd) ||
            !RunSplitGlassSequence(harness, stepX, stepZ, true, 4, renderMode, evenFrame) ||
            !RunSplitGlassSequence(harness, stepX, stepZ, true, 5, renderMode, oddFrame))
        {
            return false;
        }
        const SplitGlassMotionFrames frames = { bgEven, bgOdd, evenFrame, oddFrame };
        if (!CheckSplitGlassMotionPair(frames, statPlayer, statContrast, label, modeName))
        {
            return false;
        }
    }

    return true;
}

bool VerifySplitGlassPlayerMotion(ReflectionMotionHarness &harness)
{
    return VerifySplitGlassPlayerMotionMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3, 0, "FSR3 textured") &&
           VerifySplitGlassPlayerMotionMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_LINEAR, 0, "TAAU textured") &&
           VerifySplitGlassPlayerMotionMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_LINEAR, QR_DEBUG_DRAW_LUMA_BIT, "TAAU luma");
}

bool RunAllReflectionMotionChecks(ReflectionMotionHarness &harness)
{
    return VerifyPlayerMirrorStrafe(harness) &&
           VerifyDynamicNpcInMirror(harness) &&
           VerifyMovingMirror(harness) &&
           VerifySplitGlassMotion(harness) &&
           VerifyTemporalStrafeMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_LINEAR, 0, "TAAU textured") &&
           VerifyTemporalStrafeMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_LINEAR, QR_DEBUG_DRAW_LUMA_BIT, "TAAU luma") &&
           VerifyTemporalStrafeMode(harness, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3, 0, "FSR3 textured") &&
           VerifyNearCameraMirrorWithMotionBlur(harness) &&
           VerifySplitGlassPlayerMotion(harness);
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <shader-dir> <texture-dir>\n", argv[0]);
        return 1;
    }

    if (!HasValidationLayer())
    {
        std::fprintf(stderr, "VK_LAYER_KHRONOS_validation must be available\n");
        return 1;
    }

    std::string shaderFolder = argv[1];
    if (!shaderFolder.empty() && shaderFolder.back() != '/' && shaderFolder.back() != '\\')
    {
        shaderFolder.push_back('/');
    }
    const std::string blueNoisePath = std::string(argv[2]) + "/BlueNoise_LDR_RGBA_128.png";

    TempConfigFile configFile;
    if (!configFile.Create(true))
    {
        std::fprintf(stderr, "failed to create temporary config file\n");
        return 1;
    }

    TestWindow window;
    if (!window.Create())
    {
        return 1;
    }

    ReflectionMotionHarness harness(window, shaderFolder, blueNoisePath, configFile.path.string());
    if (!harness.Init() || !RunAllReflectionMotionChecks(harness))
    {
        return 1;
    }

    if (harness.ValidationErrorCount() != 0)
    {
        std::fprintf(stderr, "Vulkan validation reported %u error(s)\n", harness.ValidationErrorCount());
        return 1;
    }

    std::printf("ReflectionMotionGpu passed all checks (validationErrors=0)\n");
    return 0;
}
