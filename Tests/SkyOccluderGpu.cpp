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

    FileBlob *blob = new FileBlob();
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
               ("qray_sky_occluder_" + std::to_string(pid) + ".cfg");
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
        windowClass.lpszClassName = L"QuakeRaySkyOccluderTest";

        if (RegisterClassExW(&windowClass) == 0)
        {
            std::fprintf(stderr, "register window class failed\n");
            return false;
        }

        handle = CreateWindowExW(0, windowClass.lpszClassName, L"QuakeRay sky occluder test",
                                 WS_OVERLAPPEDWINDOW, 0, 0, kWidth, kHeight,
                                 nullptr, nullptr, windowClass.hInstance, nullptr);
        if (handle == nullptr)
        {
            std::fprintf(stderr, "create window failed\n");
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
            std::fprintf(stderr, "create X11 window failed\n");
            Destroy();
            return false;
        }

        XStoreName(display, handle, "QuakeRay sky occluder test");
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

struct FrameSample
{
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rowPitch = 0;
    std::vector<uint8_t> pixels;
    float centerMeanRgb[3] = {};
    float edgeMeanRgb[3] = {};
    float centerMeanDepthNdc = 0.0f;
    float centerMinDepthNdc = 0.0f;
    float centerMaxDepthNdc = 0.0f;
    float edgeMeanDepthNdc = 0.0f;
};

struct OverlayUploadSpec
{
    bool lookPlusZ = false;
    float camX = 0.0f;

    bool uploadDepthOnlySky = false;
    bool backFacingSky = false;
    bool uploadSpriteBehind = false;
    float spriteBehindX = 0.0f;
    float spriteBehindHalfWidth = 2.0f;
    bool uploadSpriteInFront = false;
    bool uploadParticleBehind = false;

    bool uploadGpuParticlesBehind = false;
    float gpuParticlesBehindX = 0.0f;
    float gpuParticlesBehindBoxX = 0.0f;
    bool uploadGpuParticlesInFront = false;

    bool uploadVolSmokeBehind = false;
    float volSmokeBehindX = 0.0f;
    bool uploadVolSmokeBehindWide = false;
    bool uploadVolSmokeInFront = false;
};

void MakeRectQuadVertices(float xMin, float xMax, float yMin, float yMax, float z, QrVertex out[4])
{
    const float coords[4][2] = {
        { xMin, yMin },
        { xMax, yMin },
        { xMax, yMax },
        { xMin, yMax },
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
        out[i].position[2] = z;
        out[i].normal[2] = 1.0f;
        out[i].texCoord[0] = uvs[i][0];
        out[i].texCoord[1] = uvs[i][1];
        out[i].packedColor = 0xFFFFFFFFu;
    }
}

void MakeQuadVertices(float halfSize, float z, QrVertex out[4])
{
    MakeRectQuadVertices(-halfSize, +halfSize, -halfSize, +halfSize, z, out);
}

QrTransform MakeIdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

class SkyOccluderHarness
{
public:
    SkyOccluderHarness(const TestWindow &window,
                       std::string shaderFolder,
                       std::string blueNoisePath,
                       std::string configPath)
        : m_window(window)
        , m_shaderFolder(std::move(shaderFolder))
        , m_blueNoisePath(std::move(blueNoisePath))
        , m_configPath(std::move(configPath))
    {
    }

    ~SkyOccluderHarness()
    {
        if (m_instance != nullptr)
        {
            qray::qrSetGpuFrameHooks(m_instance, nullptr);
            if (m_gpuContext.pDevice != nullptr)
            {
                m_gpuContext.pDevice->waitForIdle();
            }
            m_depthWraps.clear();
            m_depthStaging = nullptr;
            if (m_greenMaterial != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_greenMaterial);
            }
            if (m_redMaterial != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, m_redMaterial);
            }
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        // Kept alive past qrDestroyInstance as required by the readback contract.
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
        info.pAppName = "QuakeRay Sky Occluder GPU Test";
        info.pAppGUID = "c7c2c105-7f7a-4b92-a3e8-4f16c9d20b01";
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pConfigPath = m_configPath.c_str();
        info.pfnPrint = &SkyOccluderHarness::OnPrint;
        info.pUserPrintData = this;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderFolder.c_str();
        info.pBlueNoiseFilePath = m_blueNoisePath.c_str();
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
                   "create sky occluder instance"))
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

        qray::QrayGpuFrameHooks hooks = {};
        hooks.header = { sizeof(qray::QrayGpuFrameHooks), qray::kGpuContextContractVersion };
        hooks.pfnCallback = &SkyOccluderHarness::OnGpuFrame;
        hooks.pUserData = this;
        if (!Check(qray::qrSetGpuFrameHooks(m_instance, &hooks), "set gpu frame hooks"))
        {
            return false;
        }

        if (!Check(qrSetSmokeRenderMode(m_instance, QR_SMOKE_RENDER_MODE_VOLUMETRIC),
                   "set volumetric smoke mode"))
        {
            return false;
        }

        return CreateMaterials() && UploadStaticScene();
    }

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
        QrDrawFrameInfo draw = {};
    };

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

    bool TryFinishReadback(uint64_t requestId, FrameSample &outSample, bool &completed)
    {
        completed = false;
        QrBool32 done = QR_FALSE;
        if (!Check(qrGetFrameReadbackStatus(m_instance, requestId, &done), "readback status"))
        {
            return false;
        }
        if (done != QR_TRUE)
        {
            return true;
        }
        m_gpuContext.pDevice->waitForIdle();
        outSample.width = m_renderWidth;
        outSample.height = m_renderHeight;
        outSample.rowPitch = m_rowPitch;
        outSample.pixels = m_readbackBuffer;
        ComputeCenterRgb(outSample);
        completed = true;
        return ReadCenterDepthNdc(outSample);
    }

    struct CaseRunState
    {
        DrawFrameBundle bundle;
        uint64_t requestId = 0;
        bool requested = false;
        bool resetGpu = true;
        bool completed = false;
    };

    bool StepCaseFrame(uint32_t frame, const OverlayUploadSpec &spec, CaseRunState &state,
                       FrameSample &outSample)
    {
        state.completed = false;
        if (!BeginFrameWithFallback() || !Check(qrAcquireFrame(m_instance), "acquire frame") ||
            !EnsureReadbackSized(state.bundle))
        {
            return false;
        }

        state.bundle.draw.currentTime = m_simTime;
        m_simTime += 0.016;

        // Pump warmup frames so GPU particle simulation and previous state settle before readback.
        if (frame >= 2 && !state.requested && !TryRequestReadback(state.requestId, state.requested))
        {
            return false;
        }

        if (!UploadFrameOverlays(spec, state.resetGpu && frame == 0) ||
            !Check(qrDrawFrame(m_instance, &state.bundle.draw), "draw frame"))
        {
            return false;
        }

        return !state.requested || TryFinishReadback(state.requestId, outSample, state.completed);
    }

    bool RunCase(const OverlayUploadSpec &spec, FrameSample &outSample, bool resetGpu = true)
    {
        CaseRunState state;
        state.resetGpu = resetGpu;
        InitDrawFrameBundle(state.bundle, spec);

        if (resetGpu && !Check(qrResetGpuParticles(m_instance), "reset gpu particles"))
        {
            return false;
        }

        for (uint32_t frame = 0; frame < 16; frame++)
        {
            if (!StepCaseFrame(frame, spec, state, outSample))
            {
                return false;
            }
            if (state.completed)
            {
                return true;
            }
        }

        std::fprintf(stderr, "sky occluder readback did not complete\n");
        return false;
    }

    bool VerifyApiRejections()
    {
        if (!BeginFrameWithFallback() || !Check(qrAcquireFrame(m_instance), "acquire for api checks"))
        {
            return false;
        }

        QrVertex vert = {};
        vert.position[2] = -5.0f;
        vert.normal[2] = 1.0f;
        vert.packedColor = 0xFFFFFFFFu;

        QrRasterizedGeometryUploadInfo bad = {};
        bad.vertexCount = 1;
        bad.pVertices = &vert;
        bad.transform = MakeIdentityTransform();
        bad.color = { 1.0f, 1.0f, 1.0f, 1.0f };

        bad.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
        bad.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY;
        if (qrUploadRasterizedGeometry(m_instance, &bad, nullptr, nullptr) != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "DEPTH_ONLY on SWAPCHAIN was not rejected\n");
            return false;
        }

        bad.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY;
        bad.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY;
        if (qrUploadRasterizedGeometry(m_instance, &bad, nullptr, nullptr) != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "DEPTH_ONLY on SKY was not rejected\n");
            return false;
        }

        bad.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        const uint32_t badFlags[] = {
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY | QR_RASTERIZED_GEOMETRY_STATE_SMOKE,
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE,
            QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE,
        };
        for (uint32_t flags : badFlags)
        {
            bad.pipelineState = flags;
            if (qrUploadRasterizedGeometry(m_instance, &bad, nullptr, nullptr) != QR_WRONG_ARGUMENT)
            {
                std::fprintf(stderr, "DEPTH_ONLY combined with incompatible state %u was not rejected\n", flags);
                return false;
            }
        }

        QrParticlePoint point = {};
        point.position[2] = -5.0f;
        point.packedColor = 0xFFFFFFFFu;
        point.size = 1.0f;
        point.cluster = 0xFFFFFFFFu;

        QrParticleUploadInfo badParticles = {};
        badParticles.pPoints = &point;
        badParticles.count = 1;
        badParticles.material = m_redMaterial;
        badParticles.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY;
        badParticles.smokeLook = { { 0.0f, 1.0f, 1.0f, 0.0f } };
        badParticles.viewRight = { { 1.0f, 0.0f, 0.0f } };
        badParticles.viewUp = { { 0.0f, 1.0f, 0.0f } };
        if (qrUploadParticles(m_instance, &badParticles) != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "DEPTH_ONLY on qrUploadParticles was not rejected\n");
            return false;
        }

        // Complete the frame cleanly so teardown happens outside an open frame.
        QrDrawFrameRenderResolutionParams res = {};
        res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        res.customRenderSize = { m_renderWidth > 0 ? m_renderWidth : kWidth,
                                 m_renderHeight > 0 ? m_renderHeight : kHeight };
        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 4.0f;
        tm.chromaPreservation = 0.8f;
        tm.minAdaptedLuminance = 0.18f;
        tm.maxAdaptedLuminance = 0.18f;
        QrDrawFrameBloomParams bloom = {};
        QrDrawFrameTexturesParams textures = {};
        textures.normalMapStrength = 1.0f;
        std::fill(std::begin(textures.lightStyleScales), std::end(textures.lightStyleScales), 1.0f);
        QrDrawFrameIlluminationParams illum = {};
        illum.idTech8Configured = QR_TRUE;
        illum.lightGridEnabled = 1u;
        illum.cellWorldSize = 2.0f;
        const float identityView[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };
        QrDrawFrameInfo draw = {};
        std::memcpy(draw.view, identityView, sizeof(identityView));
        draw.worldUpVector = { { 0.0f, 1.0f, 0.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 100.0f;
        draw.rayLength = 100.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.pRenderResolutionParams = &res;
        draw.pTonemappingParams = &tm;
        draw.pBloomParams = &bloom;
        draw.pTexturesParams = &textures;
        draw.pIlluminationParams = &illum;
        return Check(qrDrawFrame(m_instance, &draw), "finish api check frame");
    }

    uint32_t ValidationErrorCount() const
    {
        return m_validationErrors.load(std::memory_order_relaxed);
    }

private:
    void InitDrawFrameBundle(DrawFrameBundle &bundle, const OverlayUploadSpec &spec) const
    {
        bundle.res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        bundle.res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        bundle.res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        bundle.res.customRenderSize = { m_renderWidth, m_renderHeight };

        bundle.sky.skyType = QR_SKY_TYPE_COLOR;
        bundle.sky.skyColorDefault = { 0.02f, 0.05f, 0.25f };
        bundle.sky.skyColorMultiplier = 1.0f;
        bundle.sky.skyColorSaturation = 1.0f;
        bundle.sky.skyAmbientLod = 0.0f;
        bundle.sky.skyLightMultiplier = 1.0f;

        bundle.tonemapping.minLogLuminance = -8.0f;
        bundle.tonemapping.maxLogLuminance = 4.0f;
        bundle.tonemapping.luminanceWhitePoint = 4.0f;
        bundle.tonemapping.exposureBias = 0.0f;
        bundle.tonemapping.tonemapPower = 1.0f;
        bundle.tonemapping.highlightDesaturation = 0.0f;
        bundle.tonemapping.chromaPreservation = 0.8f;
        bundle.tonemapping.exposureSpeedUp = 0.0f;
        bundle.tonemapping.exposureSpeedDown = 0.0f;
        bundle.tonemapping.exposureLowPercentile = 0.0f;
        bundle.tonemapping.exposureHighPercentile = 100.0f;
        bundle.tonemapping.minAdaptedLuminance = 0.18f;
        bundle.tonemapping.maxAdaptedLuminance = 0.18f;
        bundle.tonemapping.tonemapType = 0;

        bundle.bloom.bloomIntensity = 0.0f;
        bundle.bloom.inputThreshold = 1.0f;
        bundle.bloom.bloomEmissionMultiplier = 0.0f;

        bundle.textures.normalMapStrength = 1.0f;
        bundle.textures.emissionMapBoost = 1.0f;
        bundle.textures.emissionMaxScreenColor = 4.0f;
        bundle.textures.emissionSharpMask = 1.0f;
        bundle.textures.minRoughness = 0.02f;
        bundle.textures.emissionBlendStrength = 1.0f;
        std::fill(std::begin(bundle.textures.lightStyleScales),
                  std::end(bundle.textures.lightStyleScales), 1.0f);

        bundle.illum.idTech8Configured = QR_TRUE;
        bundle.illum.lightGridEnabled = 1u;
        bundle.illum.cellWorldSize = 2.0f;
        bundle.illum.giBounceRays = 0.0f;
        bundle.illum.neeLightSamples = 1u;
        bundle.illum.denoiserEnabled = QR_FALSE;
        bundle.illum.q2DepthGradMode = 1u;

        // Right-handed view: camX=0 looking -Z by default, or rotated 180 deg around Y to look +Z.
        const float identityView[16] = {
            spec.lookPlusZ ? -1.0f : 1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, spec.lookPlusZ ? -1.0f : 1.0f, 0.0f,
            spec.lookPlusZ ? spec.camX : -spec.camX, 0.0f, 0.0f, 1.0f,
        };

        std::memcpy(bundle.draw.view, identityView, sizeof(identityView));
        bundle.draw.worldUpVector = { { 0.0f, 1.0f, 0.0f } };
        bundle.draw.fovYRadians = 1.0471975512f;
        bundle.draw.cameraNear = 0.1f;
        bundle.draw.cameraFar = 100.0f;
        bundle.draw.rayLength = 100.0f;
        bundle.draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        bundle.draw.currentTime = 1.0;
        bundle.draw.disableEyeAdaptation = QR_TRUE;
        bundle.draw.forceAntiFirefly = QR_TRUE;
        bundle.draw.pRenderResolutionParams = &bundle.res;
        bundle.draw.pSkyParams = &bundle.sky;
        bundle.draw.pTonemappingParams = &bundle.tonemapping;
        bundle.draw.pBloomParams = &bundle.bloom;
        bundle.draw.pTexturesParams = &bundle.textures;
        bundle.draw.pIlluminationParams = &bundle.illum;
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

        const QrResult reqRes = qrRequestFrameReadback(m_instance, &rb, &requestId);
        if (reqRes == QR_SUCCESS)
        {
            requested = true;
            m_captureNextDepth = true;
            return true;
        }
        if (reqRes != QR_READBACK_BUSY)
        {
            return Check(reqRes, "request readback");
        }
        return true;
    }

    static void OnPrint(const char *message, void *userData)
    {
        if (message == nullptr)
        {
            return;
        }
        auto *self = static_cast<SkyOccluderHarness *>(userData);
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
        auto *self = static_cast<SkyOccluderHarness *>(pUserData);
        if (self == nullptr || pInfo == nullptr || pInfo->pCommandList == nullptr ||
            pInfo->phase != qray::QrayGpuFramePhase::BeforePresent)
        {
            return;
        }
        if (!self->m_captureNextDepth)
        {
            return;
        }
        self->CaptureDepthNdc(pInfo->pCommandList, pInfo->frameIndex);
        self->m_captureNextDepth = false;
    }

    void CaptureDepthNdc(nvrhi::ICommandList *cmd, uint32_t frameIndex)
    {
        qray::gpu::DepthNdcImageInfo depthInfo = {};
        if (!qray::gpu::GetInstanceDepthNdcImage(m_instance, frameIndex, depthInfo))
        {
            return;
        }

        if (m_depthWraps.size() <= frameIndex)
        {
            m_depthWraps.resize(frameIndex + 1);
        }
        DepthWrap &slot = m_depthWraps[frameIndex];
        if (slot.tex == nullptr || slot.img != depthInfo.image ||
            slot.width != depthInfo.width || slot.height != depthInfo.height)
        {
            slot.tex = qray::rhi::wrapEngineStorageImage(
                m_gpuContext.pDevice,
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depthInfo.image)),
                static_cast<uint64_t>(reinterpret_cast<uintptr_t>(depthInfo.view)),
                depthInfo.format, depthInfo.width, depthInfo.height, "SkyOccluder DEPTH_NDC wrap");
            slot.img = depthInfo.image;
            slot.width = depthInfo.width;
            slot.height = depthInfo.height;
        }
        if (slot.tex == nullptr)
        {
            return;
        }

        if (m_depthStaging == nullptr || m_depthStagingWidth != depthInfo.width ||
            m_depthStagingHeight != depthInfo.height)
        {
            nvrhi::TextureDesc stagingDesc;
            stagingDesc.width = depthInfo.width;
            stagingDesc.height = depthInfo.height;
            stagingDesc.format = nvrhi::Format::R32_FLOAT;
            stagingDesc.dimension = nvrhi::TextureDimension::Texture2D;
            stagingDesc.debugName = "SkyOccluderDepthNdcStaging";
            m_depthStaging = m_gpuContext.pDevice->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
            m_depthStagingWidth = depthInfo.width;
            m_depthStagingHeight = depthInfo.height;
        }
        if (m_depthStaging == nullptr)
        {
            return;
        }

        cmd->beginTrackingTextureState(slot.tex, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        cmd->copyTexture(m_depthStaging, nvrhi::TextureSlice(), slot.tex, nvrhi::TextureSlice());
        cmd->setTextureState(slot.tex, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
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
        const uint8_t green[16] = {
            0, 255, 0, 255,   0, 255, 0, 255,
            0, 255, 0, 255,   0, 255, 0, 255,
        };
        const uint8_t red[16] = {
            255, 0, 0, 255,   255, 0, 0, 255,
            255, 0, 0, 255,   255, 0, 0, 255,
        };

        QrMaterialCreateInfo info = {};
        info.size = { 2, 2 };
        info.filter = QR_SAMPLER_FILTER_NEAREST;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

        info.textures.pDataAlbedoAlpha = green;
        if (!Check(qrCreateMaterial(m_instance, &info, &m_greenMaterial), "create green material"))
        {
            return false;
        }

        info.textures.pDataAlbedoAlpha = red;
        return Check(qrCreateMaterial(m_instance, &info, &m_redMaterial), "create red material");
    }

    bool UploadStaticScene()
    {
        if (!Check(qrBeginStaticGeometries(m_instance), "begin static"))
        {
            return false;
        }

        const uint32_t frontIndices[6] = { 0, 1, 2, 0, 2, 3 };
        const QrTransform identity = MakeIdentityTransform();

        QrVertex skyVerts[4] = {};
        MakeQuadVertices(3.0f, -5.0f, skyVerts);

        QrGeometryUploadInfo skyGeom = {};
        skyGeom.uniqueID = 100;
        skyGeom.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        skyGeom.geomType = QR_GEOMETRY_TYPE_STATIC;
        skyGeom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        skyGeom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_SKY;
        skyGeom.vertexCount = 4;
        skyGeom.pVertices = skyVerts;
        skyGeom.indexCount = 6;
        skyGeom.pIndices = frontIndices;
        skyGeom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        skyGeom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        skyGeom.geomMaterial.layerMaterials[0] = m_greenMaterial;
        skyGeom.defaultRoughness = 1.0f;
        skyGeom.transform = identity;

        if (!Check(qrUploadGeometry(m_instance, &skyGeom), "upload RT sky quad"))
        {
            return false;
        }

        QrVertex wallVerts[4] = {};
        MakeRectQuadVertices(-15.0f, -3.1f, -15.0f, +15.0f, -15.0f, wallVerts);

        QrGeometryUploadInfo wallGeom = {};
        wallGeom.uniqueID = 101;
        wallGeom.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        wallGeom.geomType = QR_GEOMETRY_TYPE_STATIC;
        wallGeom.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        wallGeom.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        wallGeom.vertexCount = 4;
        wallGeom.pVertices = wallVerts;
        wallGeom.indexCount = 6;
        wallGeom.pIndices = frontIndices;
        wallGeom.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        wallGeom.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        wallGeom.geomMaterial.layerMaterials[0] = m_greenMaterial;
        wallGeom.defaultRoughness = 0.8f;
        wallGeom.transform = identity;

        if (!Check(qrUploadGeometry(m_instance, &wallGeom), "upload green wall"))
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

        return Check(qrUploadClusterSkyVisibility(m_instance, &skyVis),
                     "upload cluster sky visibility");
    }

    bool UploadFrameSprite(float xCenter, float halfWidth, float z, const uint32_t indices[6],
                           const char *label)
    {
        QrVertex verts[4] = {};
        MakeRectQuadVertices(xCenter - halfWidth, xCenter + halfWidth, -2.0f, +2.0f, z, verts);

        QrRasterizedGeometryUploadInfo sprite = {};
        sprite.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        sprite.vertexCount = 4;
        sprite.pVertices = verts;
        sprite.indexCount = 6;
        sprite.pIndices = indices;
        sprite.transform = MakeIdentityTransform();
        sprite.color = { 1.0f, 1.0f, 1.0f, 1.0f };
        sprite.material = m_redMaterial;
        sprite.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
        return Check(qrUploadRasterizedGeometry(m_instance, &sprite, nullptr, nullptr), label);
    }

    bool UploadVolSmokeQuad(float xCenter, float z, bool wide)
    {
        QrVertex verts[4] = {};
        const std::array<float, 4> posX = wide
            ? std::array<float, 4>{ 1.0f, 2.2f, 3.4f, 4.5f }
            : std::array<float, 4>{ xCenter - 0.3f, xCenter + 0.3f, xCenter, xCenter };
        const std::array<float, 4> posY = wide
            ? std::array<float, 4>{ 0.0f, 0.1f, -0.1f, 0.0f }
            : std::array<float, 4>{ -0.25f, -0.25f, +0.25f, 0.0f };
        for (int i = 0; i < 4; i++)
        {
            verts[i].position[0] = posX[i];
            verts[i].position[1] = posY[i];
            verts[i].position[2] = z;
            verts[i].normal[0] = 0.25f;
            verts[i].normal[1] = 1.6f;
            verts[i].normal[2] = float(i + 1);
            verts[i].texCoordLayer1[0] = 0.95f;
            verts[i].texCoordLayer1[1] = 5.0f;
            verts[i].packedColor = 0xFF0808FFu;
            verts[i].cluster = 0xFFFFFFFFu;
        }

        const uint32_t indices[6] = { 0, 1, 2, 0, 2, 3 };
        QrRasterizedGeometryUploadInfo smoke = {};
        smoke.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        smoke.vertexCount = 4;
        smoke.pVertices = verts;
        smoke.indexCount = 6;
        smoke.pIndices = indices;
        smoke.transform = MakeIdentityTransform();
        smoke.color = { 1.0f, 1.0f, 1.0f, 1.0f };
        smoke.material = QR_NO_MATERIAL;
        smoke.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE |
                              QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                              QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
        smoke.smokeNoise = { { 0.45f, 0.90f, 1.80f, 0.80f } };
        smoke.smokeLook = { { 0.35f, 0.30f, 1.50f, 1.15f } };
        if (!Check(qrUploadRasterizedGeometry(m_instance, &smoke, nullptr, nullptr),
                   "upload volumetric smoke"))
        {
            return false;
        }

        const std::array<float, 2> lightXs = wide
            ? std::array<float, 2>{ 1.0f, 4.5f }
            : std::array<float, 2>{ xCenter, xCenter };
        const int lightCount = wide ? 2 : 1;
        for (int i = 0; i < lightCount; i++)
        {
            QrSphericalLightUploadInfo light = {};
            light.uniqueID = 201ull + uint64_t(i);
            light.color = { 45.0f, 45.0f, 45.0f };
            light.position = { lightXs[i], 1.2f, z + 1.2f };
            light.radius = 0.5f;
            if (!Check(qrUploadSphericalLight(m_instance, &light), "upload smoke fill light"))
            {
                return false;
            }
        }
        return true;
    }

    bool SpawnRedGpuBurst(float xCenter, float z, float boxHalfX, uint32_t count)
    {
        QrParticleBurstInfo burst = {};
        burst.origin = { xCenter, 0.0f, z };
        burst.direction = { 0.0f, 0.0f, 1.0f };
        burst.count = count;
        burst.sizeStartMin = 2.0f;
        burst.sizeStartMax = 2.0f;
        burst.sizeEndScale = 1.0f;
        burst.lifetimeMin = 10.0f;
        burst.lifetimeMax = 10.0f;
        burst.colorStart = { 1.0f, 0.02f, 0.02f, 1.0f };
        burst.colorEnd = { 1.0f, 0.02f, 0.02f, 1.0f };
        burst.emission = 6.0f;
        burst.coreColorPreserve = 1.0f;
        burst.material = QR_NO_MATERIAL;
        burst.renderMode = QR_GPU_PARTICLE_RENDER_BILLBOARD;
        burst.flags = QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT;
        burst.spawnBoxHalfExtents = { boxHalfX, 0.35f, 0.1f };
        return Check(qrSpawnParticleBurst(m_instance, &burst), "spawn red gpu burst");
    }

    bool UploadBehindParticle(float dirSign)
    {
        QrParticlePoint point = {};
        point.position[0] = -1.5f;
        point.position[1] = -1.5f;
        point.position[2] = 10.0f * dirSign;
        point.packedColor = 0xFFFFFFFFu;
        point.size = 4.0f;
        point.cluster = 0xFFFFFFFFu;

        QrParticleUploadInfo particles = {};
        particles.pPoints = &point;
        particles.count = 1;
        particles.material = m_redMaterial;
        particles.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                                  QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                                  QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                                  QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
        particles.smokeLook = { { 0.0f, 1.0f, 10.0f, 0.0f } };
        particles.viewRight = { { 1.0f, 0.0f, 0.0f } };
        particles.viewUp = { { 0.0f, 1.0f, 0.0f } };
        return Check(qrUploadParticles(m_instance, &particles), "upload behind particle");
    }

    bool UploadGpuAndSmokeOverlays(const OverlayUploadSpec &spec, bool spawnGpuBurst, float dirSign)
    {
        if (spawnGpuBurst && spec.uploadGpuParticlesBehind)
        {
            const float boxX = spec.gpuParticlesBehindBoxX;
            const uint32_t count = (boxX > 0.0f) ? 64u : 16u;
            if (!SpawnRedGpuBurst(spec.gpuParticlesBehindX, 10.0f * dirSign, boxX, count))
            {
                return false;
            }
        }
        if (spawnGpuBurst && spec.uploadGpuParticlesInFront &&
            !SpawnRedGpuBurst(0.0f, 2.5f * dirSign, 0.0f, 16u))
        {
            return false;
        }
        if (spec.uploadVolSmokeBehind &&
            !UploadVolSmokeQuad(spec.volSmokeBehindX, 10.0f * dirSign,
                                spec.uploadVolSmokeBehindWide))
        {
            return false;
        }
        return !spec.uploadVolSmokeInFront || UploadVolSmokeQuad(0.0f, 2.5f * dirSign, false);
    }

    bool UploadDepthOnlySkyOccluder(float dirSign, const uint32_t *indices)
    {
        QrVertex skyVerts[4] = {};
        MakeQuadVertices(3.0f, 5.0f * dirSign, skyVerts);

        QrRasterizedGeometryUploadInfo skyOcc = {};
        skyOcc.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
        skyOcc.vertexCount = 4;
        skyOcc.pVertices = skyVerts;
        skyOcc.indexCount = 6;
        skyOcc.pIndices = indices;
        skyOcc.transform = MakeIdentityTransform();
        skyOcc.color = { 1.0f, 1.0f, 1.0f, 1.0f };
        skyOcc.material = QR_NO_MATERIAL;
        skyOcc.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                               QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE |
                               QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY;
        return Check(qrUploadRasterizedGeometry(m_instance, &skyOcc, nullptr, nullptr),
                     "upload depth-only sky occluder");
    }

    bool UploadFrameOverlays(const OverlayUploadSpec &spec, bool spawnGpuBurst)
    {
        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 200;
        sun.color = { 3.0f, 3.0f, 3.0f };
        sun.direction = { 0.0f, -0.28734789f, -0.95782629f };
        sun.angularDiameterDegrees = 1.0f;
        if (!Check(qrUploadDirectionalLight(m_instance, &sun), "upload sun"))
        {
            return false;
        }

        const uint32_t ccwIndices[6] = { 0, 1, 2, 0, 2, 3 };
        const uint32_t cwIndices[6] = { 0, 2, 1, 0, 3, 2 };
        const uint32_t *frontIndices = spec.lookPlusZ ? cwIndices : ccwIndices;
        const uint32_t *backIndices = spec.lookPlusZ ? ccwIndices : cwIndices;
        const float dirSign = spec.lookPlusZ ? +1.0f : -1.0f;

        if (spec.uploadSpriteBehind &&
            !UploadFrameSprite(spec.spriteBehindX, spec.spriteBehindHalfWidth,
                               10.0f * dirSign, frontIndices, "upload behind sprite"))
        {
            return false;
        }
        if (spec.uploadParticleBehind && !UploadBehindParticle(dirSign))
        {
            return false;
        }
        if (!UploadGpuAndSmokeOverlays(spec, spawnGpuBurst, dirSign))
        {
            return false;
        }
        if (spec.uploadSpriteInFront &&
            !UploadFrameSprite(0.0f, 1.5f, 2.0f * dirSign, frontIndices, "upload front sprite"))
        {
            return false;
        }
        // Upload the depth-only sky occluder AFTER visible overlays to also verify pass ordering.
        if (spec.uploadDepthOnlySky &&
            !UploadDepthOnlySkyOccluder(dirSign, spec.backFacingSky ? backIndices : frontIndices))
        {
            return false;
        }

        return true;
    }

    static void ComputeRegionRgb(const FrameSample &sample, uint32_t cx, uint32_t cy,
                                 float outMeanRgb[3])
    {
        double sum[3] = { 0.0, 0.0, 0.0 };
        uint64_t count = 0;

        for (uint32_t y = cy - kRoiHalf; y < cy + kRoiHalf; y++)
        {
            const uint8_t *row = sample.pixels.data() + size_t(y) * sample.rowPitch;
            for (uint32_t x = cx - kRoiHalf; x < cx + kRoiHalf; x++)
            {
                sum[0] += row[x * 4u + 0u];
                sum[1] += row[x * 4u + 1u];
                sum[2] += row[x * 4u + 2u];
                count++;
            }
        }

        for (int c = 0; c < 3; c++)
        {
            outMeanRgb[c] = float(sum[c] / double(count));
        }
    }

    static void ComputeCenterRgb(FrameSample &sample)
    {
        ComputeRegionRgb(sample, sample.width / 2u, sample.height / 2u, sample.centerMeanRgb);
        ComputeRegionRgb(sample, sample.width / 8u, sample.height / 2u, sample.edgeMeanRgb);
    }

    static void SampleDepthRegion(const uint8_t *bytes, size_t rowPitch, uint32_t cx, uint32_t cy,
                                  float &outMean, float &outMin, float &outMax)
    {
        double sum = 0.0;
        float minVal = 10.0f;
        float maxVal = -10.0f;
        uint64_t count = 0;

        for (uint32_t y = cy - kRoiHalf; y < cy + kRoiHalf; y++)
        {
            const uint8_t *rowBytes = bytes + size_t(y) * rowPitch;
            for (uint32_t x = cx - kRoiHalf; x < cx + kRoiHalf; x++)
            {
                float d = 0.0f;
                std::memcpy(&d, rowBytes + size_t(x) * sizeof(float), sizeof(float));
                sum += d;
                minVal = std::min(minVal, d);
                maxVal = std::max(maxVal, d);
                count++;
            }
        }

        outMean = float(sum / double(count));
        outMin = minVal;
        outMax = maxVal;
    }

    bool ReadCenterDepthNdc(FrameSample &sample)
    {
        if (m_depthStaging == nullptr)
        {
            std::fprintf(stderr, "depth NDC staging texture was not captured\n");
            return false;
        }

        size_t rowPitch = 0;
        const void *mapped = m_gpuContext.pDevice->mapStagingTexture(
            m_depthStaging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch);
        if (mapped == nullptr)
        {
            std::fprintf(stderr, "mapStagingTexture for depth NDC failed\n");
            return false;
        }

        const auto *bytes = static_cast<const uint8_t *>(mapped);
        SampleDepthRegion(bytes, rowPitch, m_depthStagingWidth / 2u, m_depthStagingHeight / 2u,
                          sample.centerMeanDepthNdc, sample.centerMinDepthNdc,
                          sample.centerMaxDepthNdc);
        float edgeMin = 0.0f;
        float edgeMax = 0.0f;
        SampleDepthRegion(bytes, rowPitch, m_depthStagingWidth / 8u, m_depthStagingHeight / 2u,
                          sample.edgeMeanDepthNdc, edgeMin, edgeMax);

        m_gpuContext.pDevice->unmapStagingTexture(m_depthStaging);
        return true;
    }

    struct DepthWrap
    {
        VkImage img = VK_NULL_HANDLE;
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::TextureHandle tex;
    };

    const TestWindow &m_window;
    std::string m_shaderFolder;
    std::string m_blueNoisePath;
    std::string m_configPath;

    QrInstance m_instance = nullptr;
    qray::QrayGpuContext m_gpuContext = {};
    QrMaterial m_greenMaterial = QR_NO_MATERIAL;
    QrMaterial m_redMaterial = QR_NO_MATERIAL;
    QrPresentMode m_presentMode = QR_PRESENT_MODE_IMMEDIATE;

    bool m_sized = false;
    uint32_t m_renderWidth = kWidth;
    uint32_t m_renderHeight = kHeight;
    uint32_t m_rowPitch = 0;
    uint64_t m_bufferSize = 0;
    std::vector<uint8_t> m_readbackBuffer;

    bool m_captureNextDepth = false;
    std::vector<DepthWrap> m_depthWraps;
    nvrhi::StagingTextureHandle m_depthStaging;
    uint32_t m_depthStagingWidth = 0;
    uint32_t m_depthStagingHeight = 0;
    double m_simTime = 1.0;

    std::atomic<uint32_t> m_validationErrors{ 0 };
};

bool MatchesColor(const FrameSample &a, const FrameSample &b, float maxDelta)
{
    for (int c = 0; c < 3; c++)
    {
        if (std::abs(a.centerMeanRgb[c] - b.centerMeanRgb[c]) > maxDelta)
        {
            return false;
        }
    }
    return true;
}

bool CheckDepthIsSkyNdc(const FrameSample &sample, const char *label)
{
    if (std::abs(sample.centerMinDepthNdc - 1.0f) > 1e-5f ||
        std::abs(sample.centerMaxDepthNdc - 1.0f) > 1e-5f)
    {
        std::fprintf(stderr, "%s: expected framebufDepthNdc == 1.0 at sky pixel, got [%.6f, %.6f]\n",
                     label, sample.centerMinDepthNdc, sample.centerMaxDepthNdc);
        return false;
    }
    return true;
}

bool VerifyPureSkyBaseline(SkyOccluderHarness &harness, FrameSample &outPureSky)
{
    if (!harness.RunCase({}, outPureSky))
    {
        return false;
    }

    if (!CheckDepthIsSkyNdc(outPureSky, "Case 0 (pure sky)") ||
        outPureSky.centerMeanRgb[2] <= outPureSky.centerMeanRgb[0] + 15.0f ||
        outPureSky.centerMeanRgb[2] <= outPureSky.centerMeanRgb[1] + 10.0f ||
        outPureSky.edgeMeanRgb[1] <= outPureSky.edgeMeanRgb[2] + 15.0f ||
        outPureSky.edgeMeanDepthNdc <= 0.9f ||
        outPureSky.edgeMeanDepthNdc >= 0.999f)
    {
        std::fprintf(stderr,
                     "Case 0 (pure sky) failed: centerRGB=(%.1f, %.1f, %.1f) centerDepth=%.6f "
                     "edgeRGB=(%.1f, %.1f, %.1f) edgeDepth=%.6f\n",
                     outPureSky.centerMeanRgb[0], outPureSky.centerMeanRgb[1],
                     outPureSky.centerMeanRgb[2], outPureSky.centerMeanDepthNdc,
                     outPureSky.edgeMeanRgb[0], outPureSky.edgeMeanRgb[1],
                     outPureSky.edgeMeanRgb[2], outPureSky.edgeMeanDepthNdc);
        return false;
    }

    return true;
}

bool VerifyVisibleRedCase(SkyOccluderHarness &harness, const OverlayUploadSpec &spec,
                          const FrameSample &pureSky, const char *label, FrameSample &outSample,
                          float minRedDelta = 40.0f, bool resetGpu = true)
{
    if (!harness.RunCase(spec, outSample, resetGpu))
    {
        return false;
    }

    if (!CheckDepthIsSkyNdc(outSample, label) ||
        outSample.centerMeanRgb[0] <= pureSky.centerMeanRgb[0] + minRedDelta)
    {
        std::fprintf(stderr, "%s failed: RGB=(%.1f, %.1f, %.1f), pureSkyR=%.1f\n", label,
                     outSample.centerMeanRgb[0], outSample.centerMeanRgb[1],
                     outSample.centerMeanRgb[2], pureSky.centerMeanRgb[0]);
        return false;
    }

    return true;
}

bool VerifyMatchesSkyCase(SkyOccluderHarness &harness, const OverlayUploadSpec &spec,
                          const FrameSample &pureSky, const char *label, FrameSample &outSample,
                          float maxDelta = 2.0f, bool resetGpu = true)
{
    if (!harness.RunCase(spec, outSample, resetGpu))
    {
        return false;
    }

    if (!CheckDepthIsSkyNdc(outSample, label) || !MatchesColor(outSample, pureSky, maxDelta))
    {
        std::fprintf(stderr, "%s failed: got RGB=(%.1f, %.1f, %.1f), pureSky=(%.1f, %.1f, %.1f)\n",
                     label, outSample.centerMeanRgb[0], outSample.centerMeanRgb[1],
                     outSample.centerMeanRgb[2], pureSky.centerMeanRgb[0],
                     pureSky.centerMeanRgb[1], pureSky.centerMeanRgb[2]);
        return false;
    }

    return true;
}

bool VerifyOpenVoidSkyBaseline(SkyOccluderHarness &harness, FrameSample &outOpenSky)
{
    if (!harness.RunCase({ .lookPlusZ = true }, outOpenSky))
    {
        return false;
    }

    if (!CheckDepthIsSkyNdc(outOpenSky, "Case D0 (open void sky)") ||
        outOpenSky.centerMeanRgb[2] <= outOpenSky.centerMeanRgb[0] + 15.0f ||
        outOpenSky.centerMeanRgb[2] <= outOpenSky.centerMeanRgb[1] + 10.0f)
    {
        std::fprintf(stderr, "Case D0 (open void sky) failed: RGB=(%.1f, %.1f, %.1f)\n",
                     outOpenSky.centerMeanRgb[0], outOpenSky.centerMeanRgb[1],
                     outOpenSky.centerMeanRgb[2]);
        return false;
    }
    return true;
}

bool VerifyDynamicSkyPan(SkyOccluderHarness &harness, const FrameSample &pureSky)
{
    OverlayUploadSpec panHidden = {
        .camX = 1.0f,
        .uploadSpriteBehind = true,
        .spriteBehindX = 2.75f,
        .spriteBehindHalfWidth = 3.5f,
        .uploadGpuParticlesBehind = true,
        .gpuParticlesBehindX = 2.75f,
        .gpuParticlesBehindBoxX = 2.2f,
        .uploadVolSmokeBehind = true,
        .uploadVolSmokeBehindWide = true,
    };
    OverlayUploadSpec panExposed = panHidden;
    panExposed.camX = 4.5f;

    FrameSample pan0, pan1, pan2;
    return VerifyMatchesSkyCase(harness, panHidden, pureSky,
                                "Case R7a (pan camX=1.0 behind sky quad)", pan0, 3.0f, true) &&
           VerifyVisibleRedCase(harness, panExposed, pureSky,
                                "Case R7b (pan camX=4.5 past sky edge)", pan1, 40.0f, false) &&
           VerifyMatchesSkyCase(harness, panHidden, pureSky,
                                "Case R7c (pan back camX=1.0 behind sky quad)", pan2, 3.0f, false);
}

struct SkyOccluderResults
{
    FrameSample pureSky = {};
    FrameSample openVoidSky = {};
    FrameSample rtOccludedSprite = {};
    FrameSample rtOccludedLegacyParticle = {};
    FrameSample rtOccludedGpuParticles = {};
    FrameSample rtFrontGpuParticles = {};
    FrameSample rtOccludedVolSmoke = {};
    FrameSample rtFrontVolSmoke = {};
    FrameSample spriteRepro = {};
    FrameSample occludedBehind = {};
    FrameSample visibleInFront = {};
    FrameSample backFacingSky = {};
    FrameSample depthOnlyEmpty = {};
};

bool RunAllVerificationCases(SkyOccluderHarness &harness, SkyOccluderResults &results)
{
    return VerifyPureSkyBaseline(harness, results.pureSky) &&
           // Part 1: Automatic RT TLAS sky-brush occlusion (no host DEPTH_ONLY).
           VerifyMatchesSkyCase(harness, { .uploadSpriteBehind = true }, results.pureSky,
                                "Case R1 (RT sky occludes sprite)", results.rtOccludedSprite) &&
           VerifyMatchesSkyCase(harness, { .uploadParticleBehind = true }, results.pureSky,
                                "Case R2 (RT sky occludes legacy particle)",
                                results.rtOccludedLegacyParticle) &&
           VerifyMatchesSkyCase(harness, { .uploadGpuParticlesBehind = true }, results.pureSky,
                                "Case R3 (RT sky occludes GPU particles)",
                                results.rtOccludedGpuParticles) &&
           VerifyVisibleRedCase(harness, { .uploadGpuParticlesInFront = true }, results.pureSky,
                                "Case R4 (GPU particles in front of RT sky)",
                                results.rtFrontGpuParticles, 40.0f) &&
           VerifyMatchesSkyCase(harness, { .uploadVolSmokeBehind = true }, results.pureSky,
                                "Case R5 (RT sky occludes volumetric smoke)",
                                results.rtOccludedVolSmoke, 3.0f) &&
           VerifyVisibleRedCase(harness, { .uploadVolSmokeInFront = true }, results.pureSky,
                                "Case R6 (volumetric smoke in front of RT sky)",
                                results.rtFrontVolSmoke, 20.0f) &&
           VerifyDynamicSkyPan(harness, results.pureSky) &&
           // Part 2: Host DEPTH_ONLY occluder contract looking into open void sky (+Z).
           VerifyOpenVoidSkyBaseline(harness, results.openVoidSky) &&
           VerifyVisibleRedCase(harness, { .lookPlusZ = true, .uploadSpriteBehind = true },
                                results.openVoidSky, "Case D1 (open sky sprite repro)",
                                results.spriteRepro) &&
           VerifyMatchesSkyCase(harness,
                                { .lookPlusZ = true,
                                  .uploadDepthOnlySky = true,
                                  .backFacingSky = false,
                                  .uploadSpriteBehind = true,
                                  .uploadParticleBehind = true },
                                results.openVoidSky, "Case D2 (DEPTH_ONLY occluded behind)",
                                results.occludedBehind) &&
           VerifyVisibleRedCase(harness,
                                { .lookPlusZ = true,
                                  .uploadDepthOnlySky = true,
                                  .backFacingSky = false,
                                  .uploadSpriteInFront = true },
                                results.openVoidSky, "Case D3 (DEPTH_ONLY in front of sky)",
                                results.visibleInFront) &&
           VerifyVisibleRedCase(harness,
                                { .lookPlusZ = true,
                                  .uploadDepthOnlySky = true,
                                  .backFacingSky = true,
                                  .uploadSpriteBehind = true,
                                  .uploadParticleBehind = true },
                                results.openVoidSky, "Case D4 (DEPTH_ONLY back-facing sky)",
                                results.backFacingSky) &&
           VerifyMatchesSkyCase(harness, { .lookPlusZ = true, .uploadDepthOnlySky = true },
                                results.openVoidSky, "Case D5 (DEPTH_ONLY empty overlay)",
                                results.depthOnlyEmpty) &&
           harness.VerifyApiRejections();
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

    SkyOccluderHarness harness(window, shaderFolder, blueNoisePath, configFile.path.string());
    if (!harness.Init())
    {
        return 1;
    }

    SkyOccluderResults results;
    if (!RunAllVerificationCases(harness, results))
    {
        return 1;
    }

    if (harness.ValidationErrorCount() != 0)
    {
        std::fprintf(stderr, "Vulkan validation reported %u error(s)\n", harness.ValidationErrorCount());
        return 1;
    }

    std::printf("SkyOccluderGpu passed: pureSky=(%.1f,%.1f,%.1f) rtOccGpu=(%.1f,%.1f,%.1f) "
                "rtFrontGpu=(%.1f,%.1f,%.1f) rtOccSmoke=(%.1f,%.1f,%.1f) rtFrontSmoke=(%.1f,%.1f,%.1f) "
                "depthOnlyOcc=(%.1f,%.1f,%.1f) depthNdc=%.6f validationErrors=0\n",
                results.pureSky.centerMeanRgb[0], results.pureSky.centerMeanRgb[1],
                results.pureSky.centerMeanRgb[2], results.rtOccludedGpuParticles.centerMeanRgb[0],
                results.rtOccludedGpuParticles.centerMeanRgb[1],
                results.rtOccludedGpuParticles.centerMeanRgb[2],
                results.rtFrontGpuParticles.centerMeanRgb[0],
                results.rtFrontGpuParticles.centerMeanRgb[1],
                results.rtFrontGpuParticles.centerMeanRgb[2],
                results.rtOccludedVolSmoke.centerMeanRgb[0],
                results.rtOccludedVolSmoke.centerMeanRgb[1],
                results.rtOccludedVolSmoke.centerMeanRgb[2],
                results.rtFrontVolSmoke.centerMeanRgb[0],
                results.rtFrontVolSmoke.centerMeanRgb[1],
                results.rtFrontVolSmoke.centerMeanRgb[2],
                results.occludedBehind.centerMeanRgb[0], results.occludedBehind.centerMeanRgb[1],
                results.occludedBehind.centerMeanRgb[2],
                results.occludedBehind.centerMeanDepthNdc);
    return 0;
}
