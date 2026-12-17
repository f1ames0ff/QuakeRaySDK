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
constexpr uint32_t kRoiHalf = 8;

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
               ("qray_glass_emission_blend_" + std::to_string(pid) + ".cfg");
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
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayGlassEmissionBlendTest";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay glass emission test",
                                 WS_OVERLAPPEDWINDOW, 0, 0, kWidth, kHeight, nullptr, nullptr,
                                 wc.hInstance, nullptr);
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
            return false;
        }
        XSetWindowAttributes attributes = {};
        attributes.override_redirect = 1;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, kWidth, kHeight,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect,
                               &attributes);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay glass emission test");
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

struct RegionStats
{
    float meanRgb[3] = {};
    float evenRed = 0.0f;
    float oddRed = 0.0f;
};

struct ReadbackResults
{
    RegionStats directCore;
    RegionStats glassCore;
    RegionStats glassBorder;
    RegionStats directBorder;
};

void FillQuad2x2(uint8_t dst[16], uint8_t r, uint8_t g, uint8_t b, uint8_t a)
{
    for (int i = 0; i < 4; i++)
    {
        dst[i * 4 + 0] = r;
        dst[i * 4 + 1] = g;
        dst[i * 4 + 2] = b;
        dst[i * 4 + 3] = a;
    }
}

void MakeQuad(const float pos[4][3], const float normal[3], QrVertex out[4])
{
    static constexpr float kUvs[4][2] = {
        { 0.0f, 0.0f },
        { 1.0f, 0.0f },
        { 1.0f, 1.0f },
        { 0.0f, 1.0f },
    };
    for (int i = 0; i < 4; i++)
    {
        out[i] = {};
        out[i].position[0] = pos[i][0];
        out[i].position[1] = pos[i][1];
        out[i].position[2] = pos[i][2];
        out[i].normal[0] = normal[0];
        out[i].normal[1] = normal[1];
        out[i].normal[2] = normal[2];
        out[i].texCoord[0] = kUvs[i][0];
        out[i].texCoord[1] = kUvs[i][1];
        out[i].packedColor = 0xFFFFFFFFu;
        out[i].cluster = 1u;
    }
}

QrTransform MakeIdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

class GlassEmissionHarness
{
public:
    GlassEmissionHarness(const TestWindow &window,
                         std::string shaderFolder,
                         std::string blueNoisePath,
                         std::string configPath)
        : m_window(window)
        , m_shaderFolder(std::move(shaderFolder))
        , m_blueNoisePath(std::move(blueNoisePath))
        , m_configPath(std::move(configPath))
    {
    }

    ~GlassEmissionHarness()
    {
        if (m_instance != nullptr)
        {
            if (m_gpuContext.pDevice != nullptr)
            {
                m_gpuContext.pDevice->waitForIdle();
            }
            const std::array<QrMaterial *, 4> mats = {
                &m_wallMaterial,
                &m_dodgeCoreMaterial,
                &m_dodgeBorderMaterial,
                &m_glassMaterial,
            };
            for (QrMaterial *m : mats)
            {
                if (*m != QR_NO_MATERIAL)
                {
                    qrDestroyMaterial(m_instance, *m);
                    *m = QR_NO_MATERIAL;
                }
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        m_readbackBuffer.clear();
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
        info.pAppName = "QuakeRay Glass Emission Blend GPU Test";
        info.pAppGUID = "4e7b5b10-91a3-4a92-b01f-54f9e2144f08";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pConfigPath = m_configPath.c_str();
        info.pfnPrint = &GlassEmissionHarness::OnPrint;
        info.pUserPrintData = this;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderFolder.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = QR_TRUE;
        info.allowGeometryWithSkyFlag = QR_TRUE;
        info.rasterizedMaxVertexCount = 1u << 12;
        info.rasterizedMaxIndexCount = 1u << 13;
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
                   "create glass emission instance"))
        {
            return false;
        }

        m_gpuContext = {};
        m_gpuContext.header = { sizeof(qray::QrayGpuContext), qray::kGpuContextContractVersion };
        if (!Check(qray::qrGetGpuContext(m_instance, &m_gpuContext), "get gpu context") ||
            m_gpuContext.pDevice == nullptr)
        {
            std::fprintf(stderr, "missing NVRHI device\n");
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

        return CreateMaterials() && UploadStaticScene();
    }

    bool RenderAndReadback(bool denoiserEnabled, ReadbackResults &out)
    {
        uint64_t requestId = 0;
        bool requested = false;
        for (uint32_t frame = 0; frame < 16; frame++)
        {
            if (!BeginFrameWithFallback() || !Check(qrAcquireFrame(m_instance), "acquire frame") ||
                !EnsureReadbackSized())
            {
                return false;
            }
            if (frame >= 4 && !requested && !TryRequestReadback(requestId, requested))
            {
                return false;
            }
            if (!UploadFrameLight() || !DrawFrame(double(frame) * 0.016, denoiserEnabled))
            {
                return false;
            }
            if (requested)
            {
                QrBool32 done = QR_FALSE;
                if (!Check(qrGetFrameReadbackStatus(m_instance, requestId, &done),
                           "readback status"))
                {
                    return false;
                }
                if (done == QR_TRUE)
                {
                    m_gpuContext.pDevice->waitForIdle();
                    EvaluateRegions(out);
                    return true;
                }
            }
        }
        std::fprintf(stderr, "glass emission readback did not complete\n");
        return false;
    }

    uint32_t ValidationErrorCount() const
    {
        return m_validationErrors.load(std::memory_order_relaxed);
    }

private:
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

    bool EnsureReadbackSized()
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
        m_sized = true;
        return true;
    }

    bool TryRequestReadback(uint64_t &requestId, bool &requested)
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

        const QrResult res = qrRequestFrameReadback(m_instance, &rb, &requestId);
        if (res == QR_SUCCESS)
        {
            requested = true;
            return true;
        }
        return res == QR_READBACK_BUSY ? true : Check(res, "request readback");
    }

    bool CreateMaterials()
    {
        QrMaterialCreateInfo info = {};
        info.size = { 2, 2 };
        info.filter = QR_SAMPLER_FILTER_NEAREST;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

        uint8_t wallAlbedo[16];
        uint8_t wallRme[16];
        FillQuad2x2(wallAlbedo, 155, 75, 75, 255);
        FillQuad2x2(wallRme, 220, 0, 0, 0);
        info.textures = { wallAlbedo, wallRme, nullptr };
        if (!Check(qrCreateMaterial(m_instance, &info, &m_wallMaterial), "create wall material"))
        {
            return false;
        }

        // Core with Color Dodge (rme.a = 6): substantial G/B in albedo so Normal fallback washes out
        // to chalky salmon-pink whereas Color Dodge yields saturated pure red.
        uint8_t coreAlbedo[16];
        uint8_t coreRme[16];
        FillQuad2x2(coreAlbedo, 215, 130, 130, 255);
        FillQuad2x2(coreRme, 200, 0, 220, 6);
        info.textures = { coreAlbedo, coreRme, nullptr };
        if (!Check(qrCreateMaterial(m_instance, &info, &m_dodgeCoreMaterial),
                   "create color dodge core material"))
        {
            return false;
        }

        // Feathered grey border with Color Dodge (rme.a = 6): barely shifts dark base in Color
        // Dodge, whereas Normal fallback exposes a bright chalky grey outline.
        uint8_t borderAlbedo[16];
        uint8_t borderRme[16];
        FillQuad2x2(borderAlbedo, 120, 120, 120, 255);
        FillQuad2x2(borderRme, 200, 0, 80, 6);
        info.textures = { borderAlbedo, borderRme, nullptr };
        if (!Check(qrCreateMaterial(m_instance, &info, &m_dodgeBorderMaterial),
                   "create color dodge border material"))
        {
            return false;
        }

        uint8_t glassAlbedo[16];
        uint8_t glassRme[16];
        uint8_t glassNormal[16];
        FillQuad2x2(glassAlbedo, 255, 255, 255, 255);
        FillQuad2x2(glassRme, 0, 0, 0, 0);
        FillQuad2x2(glassNormal, 128, 128, 255, 150);
        info.textures = { glassAlbedo, glassRme, glassNormal };
        return Check(qrCreateMaterial(m_instance, &info, &m_glassMaterial),
                     "create glass material");
    }

    bool UploadBoxQuad(uint64_t id, const float pos[4][3], const float normal[3],
                       QrMaterial mat, QrGeometryPassThroughType passThrough,
                       float glassTint, float glassIor)
    {
        static constexpr uint32_t kIdx[6] = { 0, 1, 2, 0, 2, 3 };
        QrVertex verts[4] = {};
        MakeQuad(pos, normal, verts);

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = id;
        geom.flags = QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT;
        geom.geomType = QR_GEOMETRY_TYPE_STATIC;
        geom.passThroughType = passThrough;
        geom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geom.vertexCount = 4;
        geom.pVertices = verts;
        geom.indexCount = 6;
        geom.pIndices = kIdx;
        geom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        geom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        if (passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT)
        {
            geom.layerColors[1] = { glassTint, glassTint, glassTint, 1.0f };
            geom.layerColors[2] = { glassIor, 0.0f, 0.0f, 0.0f };
        }
        geom.geomMaterial.layerMaterials[0] = mat;
        geom.defaultRoughness = passThrough == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT
                                    ? 0.0f
                                    : 0.85f;
        geom.transform = MakeIdentityTransform();
        return Check(qrUploadGeometry(m_instance, &geom), "upload test quad");
    }

    bool UploadStaticScene()
    {
        if (!Check(qrBeginStaticGeometries(m_instance), "begin static"))
        {
            return false;
        }

        static constexpr float nPosZ[3] = { 0.0f, 0.0f, 1.0f };
        static constexpr float nNegZ[3] = { 0.0f, 0.0f, -1.0f };
        static constexpr float nPosX[3] = { 1.0f, 0.0f, 0.0f };
        static constexpr float nNegX[3] = { -1.0f, 0.0f, 0.0f };
        static constexpr float nPosY[3] = { 0.0f, 1.0f, 0.0f };
        static constexpr float nNegY[3] = { 0.0f, -1.0f, 0.0f };

        const float backWall[4][3] = {
            { -12.0f, -8.0f, -7.0f },
            { 12.0f, -8.0f, -7.0f },
            { 12.0f, 8.0f, -7.0f },
            { -12.0f, 8.0f, -7.0f },
        };
        const float behindCamWall[4][3] = {
            { 12.0f, -8.0f, 4.0f },
            { -12.0f, -8.0f, 4.0f },
            { -12.0f, 8.0f, 4.0f },
            { 12.0f, 8.0f, 4.0f },
        };
        const float leftWall[4][3] = {
            { -12.0f, -8.0f, 4.0f },
            { -12.0f, -8.0f, -7.0f },
            { -12.0f, 8.0f, -7.0f },
            { -12.0f, 8.0f, 4.0f },
        };
        const float rightWall[4][3] = {
            { 12.0f, -8.0f, -7.0f },
            { 12.0f, -8.0f, 4.0f },
            { 12.0f, 8.0f, 4.0f },
            { 12.0f, 8.0f, -7.0f },
        };
        const float floorWall[4][3] = {
            { -12.0f, -8.0f, 4.0f },
            { 12.0f, -8.0f, 4.0f },
            { 12.0f, -8.0f, -7.0f },
            { -12.0f, -8.0f, -7.0f },
        };
        const float ceilWall[4][3] = {
            { -12.0f, 8.0f, -7.0f },
            { 12.0f, 8.0f, -7.0f },
            { 12.0f, 8.0f, 4.0f },
            { -12.0f, 8.0f, 4.0f },
        };

        // Direct (left) and behind-glass (right) Color Dodge cores and feathered borders at z = -6.
        const float directCore[4][3] = {
            { -4.5f, -0.8f, -6.0f },
            { -2.5f, -0.8f, -6.0f },
            { -2.5f, 0.8f, -6.0f },
            { -4.5f, 0.8f, -6.0f },
        };
        const float directBorder[4][3] = {
            { -2.0f, -0.8f, -6.0f },
            { -0.5f, -0.8f, -6.0f },
            { -0.5f, 0.8f, -6.0f },
            { -2.0f, 0.8f, -6.0f },
        };
        const float glassBorder[4][3] = {
            { 0.5f, -0.8f, -6.0f },
            { 2.0f, -0.8f, -6.0f },
            { 2.0f, 0.8f, -6.0f },
            { 0.5f, 0.8f, -6.0f },
        };
        const float glassCore[4][3] = {
            { 2.5f, -0.8f, -6.0f },
            { 4.5f, -0.8f, -6.0f },
            { 4.5f, 0.8f, -6.0f },
            { 2.5f, 0.8f, -6.0f },
        };
        const float glassPane[4][3] = {
            { 0.2f, -4.0f, -4.0f },
            { 6.0f, -4.0f, -4.0f },
            { 6.0f, 4.0f, -4.0f },
            { 0.2f, 4.0f, -4.0f },
        };

        const bool ok =
            UploadBoxQuad(1ull, backWall, nPosZ, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(2ull, behindCamWall, nNegZ, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(3ull, leftWall, nPosX, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(4ull, rightWall, nNegX, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(5ull, floorWall, nPosY, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(6ull, ceilWall, nNegY, m_wallMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(10ull, directCore, nPosZ, m_dodgeCoreMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(11ull, directBorder, nPosZ, m_dodgeBorderMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(12ull, glassBorder, nPosZ, m_dodgeBorderMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(13ull, glassCore, nPosZ, m_dodgeCoreMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, 1.0f, 1.0f) &&
            UploadBoxQuad(14ull, glassPane, nPosZ, m_glassMaterial, QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT, 0.72f, 1.5f);
        if (!ok || !Check(qrSubmitStaticGeometries(m_instance), "submit static"))
        {
            return false;
        }

        const uint8_t skyVisBit = 0u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        return Check(qrUploadClusterSkyVisibility(m_instance, &skyVis), "upload sky vis");
    }

    bool UploadFrameLight()
    {
        QrSphericalLightUploadInfo light = {};
        light.uniqueID = 100ull;
        light.color = { 0.45f, 0.45f, 0.45f };
        light.position = { 0.0f, 2.0f, -2.5f };
        light.radius = 0.25f;
        return Check(qrUploadSphericalLight(m_instance, &light), "upload room fill light");
    }

    bool DrawFrame(double currentTime, bool denoiserEnabled)
    {
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { m_renderWidth, m_renderHeight };

        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.01f, 0.01f, 0.01f };
        sky.skyColorMultiplier = 1.0f;
        sky.skyColorSaturation = 1.0f;

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 4.0f;
        tm.exposureBias = 0.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 0.8f;
        tm.minAdaptedLuminance = 0.50f;
        tm.maxAdaptedLuminance = 0.50f;
        tm.tonemapType = 0;

        QrDrawFrameBloomParams bloom = {};
        bloom.bloomIntensity = 0.0f;
        bloom.inputThreshold = 1.0f;

        QrDrawFrameTexturesParams textures = {};
        textures.normalMapStrength = 1.0f;
        textures.emissionMapBoost = 1.0f;
        textures.emissionMaxScreenColor = 2.0f;
        textures.emissionSharpMask = 1.0f;
        textures.minRoughness = 0.02f;
        textures.emissionBlendStrength = 1.0f;
        textures.emissionBlendMode = 2u;
        std::fill(std::begin(textures.lightStyleScales), std::end(textures.lightStyleScales), 1.0f);

        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.lightGridEnabled = 1u;
        illum.cellWorldSize = 2.0f;
        illum.giBounceRays = 0.0f;
        illum.neeLightSamples = 1u;
        illum.denoiserEnabled = denoiserEnabled ? QR_TRUE : QR_FALSE;
        illum.q2DepthGradMode = 1u;

        static constexpr float kIdentityView[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        QrDrawFrameInfo draw = {};
        std::memcpy(draw.view, kIdentityView, sizeof(kIdentityView));
        draw.worldUpVector = { { 0.0f, 1.0f, 0.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = currentTime;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.forceAntiFirefly = QR_TRUE;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pTexturesParams = &textures;
        draw.pIlluminationParams = &illum;
        return Check(qrDrawFrame(m_instance, &draw), "draw frame");
    }

    uint32_t WorldXToPixel(float worldX) const
    {
        const float halfW = 6.0f * std::tan(0.5f * 1.0471975512f) *
                            (float(m_renderWidth) / float(m_renderHeight));
        const float ndcX = worldX / halfW;
        const float px = (ndcX * 0.5f + 0.5f) * float(m_renderWidth);
        return uint32_t(std::clamp(int32_t(px), int32_t(kRoiHalf),
                                   int32_t(m_renderWidth) - int32_t(kRoiHalf) - 1));
    }

    RegionStats MeasureRoi(float worldX) const
    {
        const uint32_t cx = WorldXToPixel(worldX);
        const uint32_t cy = m_renderHeight / 2u;
        double sum[3] = {};
        double evenR = 0.0;
        double oddR = 0.0;
        uint64_t count = 0;
        uint64_t evenCount = 0;
        uint64_t oddCount = 0;

        for (uint32_t y = cy - kRoiHalf; y < cy + kRoiHalf; y++)
        {
            const uint8_t *row = m_readbackBuffer.data() + size_t(y) * m_rowPitch;
            for (uint32_t x = cx - kRoiHalf; x < cx + kRoiHalf; x++)
            {
                sum[0] += row[x * 4u + 0u];
                sum[1] += row[x * 4u + 1u];
                sum[2] += row[x * 4u + 2u];
                count++;
                if (((x + (y & 1u)) & 1u) != 0u)
                {
                    oddR += row[x * 4u + 0u];
                    oddCount++;
                }
                else
                {
                    evenR += row[x * 4u + 0u];
                    evenCount++;
                }
            }
        }

        RegionStats s;
        for (int c = 0; c < 3; c++)
        {
            s.meanRgb[c] = float(sum[c] / double(count));
        }
        s.evenRed = evenCount > 0 ? float(evenR / double(evenCount)) : 0.0f;
        s.oddRed = oddCount > 0 ? float(oddR / double(oddCount)) : 0.0f;
        return s;
    }

    void EvaluateRegions(ReadbackResults &out) const
    {
        out.directCore = MeasureRoi(-3.5f);
        out.directBorder = MeasureRoi(-1.25f);
        out.glassBorder = MeasureRoi(1.25f);
        out.glassCore = MeasureRoi(3.5f);
    }

    static void OnPrint(const char *message, void *userData)
    {
        if (message == nullptr)
        {
            return;
        }
        auto *self = static_cast<GlassEmissionHarness *>(userData);
        if (self != nullptr &&
            (std::strstr(message, "Vulkan::ERROR::") != nullptr ||
             std::strstr(message, "Validation Error") != nullptr ||
             std::strstr(message, "VUID-") != nullptr))
        {
            self->m_validationErrors.fetch_add(1, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }

    const TestWindow &m_window;
    std::string m_shaderFolder;
    std::string m_blueNoisePath;
    std::string m_configPath;

    QrInstance m_instance = nullptr;
    qray::QrayGpuContext m_gpuContext = {};
    QrMaterial m_wallMaterial = QR_NO_MATERIAL;
    QrMaterial m_dodgeCoreMaterial = QR_NO_MATERIAL;
    QrMaterial m_dodgeBorderMaterial = QR_NO_MATERIAL;
    QrMaterial m_glassMaterial = QR_NO_MATERIAL;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;

    bool m_sized = false;
    uint32_t m_renderWidth = kWidth;
    uint32_t m_renderHeight = kHeight;
    uint32_t m_rowPitch = 0;
    uint64_t m_bufferSize = 0;
    std::vector<uint8_t> m_readbackBuffer;
    std::atomic<uint32_t> m_validationErrors{ 0 };
};

bool VerifyResults(const ReadbackResults &res)
{
    const float directRatio = res.directCore.meanRgb[0] / std::max(res.directCore.meanRgb[1], 1.0f);
    const float glassRatio = res.glassCore.meanRgb[0] / std::max(res.glassCore.meanRgb[1], 1.0f);
    const float glassParityDiff =
        std::abs(res.glassCore.evenRed - res.glassCore.oddRed) /
        std::max(0.5f * (res.glassCore.evenRed + res.glassCore.oddRed), 1.0f);

    if (res.directCore.meanRgb[0] <= 120.0f || directRatio <= 3.5f)
    {
        std::fprintf(stderr,
                     "direct Color Dodge baseline too dim or desaturated: directCore=(%.1f,%.1f,%.1f) "
                     "glassCore=(%.1f,%.1f,%.1f) directBorder=(%.1f,%.1f,%.1f) "
                     "glassBorder=(%.1f,%.1f,%.1f) ratio=%.2f\n",
                     res.directCore.meanRgb[0], res.directCore.meanRgb[1], res.directCore.meanRgb[2],
                     res.glassCore.meanRgb[0], res.glassCore.meanRgb[1], res.glassCore.meanRgb[2],
                     res.directBorder.meanRgb[0], res.directBorder.meanRgb[1],
                     res.directBorder.meanRgb[2], res.glassBorder.meanRgb[0],
                     res.glassBorder.meanRgb[1], res.glassBorder.meanRgb[2], directRatio);
        return false;
    }

    if (res.glassCore.meanRgb[0] <= 70.0f || glassRatio <= 3.0f ||
        res.glassCore.meanRgb[0] < 0.40f * res.directCore.meanRgb[0] || glassParityDiff >= 0.15f)
    {
        std::fprintf(stderr,
                     "behind-glass Color Dodge collapsed or washed out: directRGB=(%.1f,%.1f,%.1f) "
                     "glassRGB=(%.1f,%.1f,%.1f) glassRatio=%.2f parityDiff=%.3f\n",
                     res.directCore.meanRgb[0], res.directCore.meanRgb[1], res.directCore.meanRgb[2],
                     res.glassCore.meanRgb[0], res.glassCore.meanRgb[1], res.glassCore.meanRgb[2],
                     glassRatio, glassParityDiff);
        return false;
    }

    if (res.glassBorder.meanRgb[1] >= 0.35f * res.glassCore.meanRgb[0] ||
        res.glassBorder.meanRgb[1] > res.directBorder.meanRgb[1] + 15.0f)
    {
        std::fprintf(stderr,
                     "behind-glass feathered border turned into grey halo: directBorder=(%.1f,%.1f,%.1f) "
                     "glassBorder=(%.1f,%.1f,%.1f)\n",
                     res.directBorder.meanRgb[0], res.directBorder.meanRgb[1],
                     res.directBorder.meanRgb[2], res.glassBorder.meanRgb[0],
                     res.glassBorder.meanRgb[1], res.glassBorder.meanRgb[2]);
        return false;
    }

    return true;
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

    GlassEmissionHarness harness(window, shaderFolder, blueNoisePath, configFile.path.string());
    if (!harness.Init())
    {
        return 1;
    }

    ReadbackResults resUnfiltered;
    if (!harness.RenderAndReadback(false, resUnfiltered) || !VerifyResults(resUnfiltered))
    {
        return 1;
    }

    ReadbackResults resDenoised;
    if (!harness.RenderAndReadback(true, resDenoised) || !VerifyResults(resDenoised))
    {
        return 1;
    }

    if (harness.ValidationErrorCount() != 0)
    {
        std::fprintf(stderr, "Vulkan validation reported %u error(s)\n", harness.ValidationErrorCount());
        return 1;
    }

    std::printf("GlassEmissionBlendGpu passed (unfiltered & denoised): directCore=(%.1f,%.1f,%.1f) "
                "glassCore=(%.1f,%.1f,%.1f) denoisedGlassCore=(%.1f,%.1f,%.1f) "
                "glassBorder=(%.1f,%.1f,%.1f) validationErrors=0\n",
                resUnfiltered.directCore.meanRgb[0], resUnfiltered.directCore.meanRgb[1],
                resUnfiltered.directCore.meanRgb[2], resUnfiltered.glassCore.meanRgb[0],
                resUnfiltered.glassCore.meanRgb[1], resUnfiltered.glassCore.meanRgb[2],
                resDenoised.glassCore.meanRgb[0], resDenoised.glassCore.meanRgb[1],
                resDenoised.glassCore.meanRgb[2], resDenoised.glassBorder.meanRgb[0],
                resDenoised.glassBorder.meanRgb[1], resDenoised.glassBorder.meanRgb[2]);
    return 0;
}
