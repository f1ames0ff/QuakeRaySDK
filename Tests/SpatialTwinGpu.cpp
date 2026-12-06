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
#include <atomic>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <fstream>
#include <string>
#include <vector>

#include "VulkanValidationConfig.h"

namespace
{

constexpr uint32_t kWidth = 640;
constexpr uint32_t kHeight = 360;
constexpr uint32_t kBlueNoiseSize = 128;
constexpr uint32_t kBlueNoiseLayers = 128;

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

uint32_t HashBlueNoiseU32(uint32_t x)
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
                const uint32_t h0 = HashBlueNoiseU32(base ^ 0x13579BDFu);
                const uint32_t h1 = HashBlueNoiseU32(base ^ 0x2468ACE0u);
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

void PrintMessage(const char *message, void *userData)
{
    if (message != nullptr)
    {
        if (userData != nullptr && qray::test::IsValidationErrorMessage(message))
        {
            auto *errorCount = static_cast<std::atomic<uint32_t> *>(userData);
            errorCount->fetch_add(1u, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }
}

std::string SanitizeDumpToken(const char *raw, const char *fallback)
{
    static constexpr char kAllowed[] =
        "abcdefghijklmnopqrstuvwxyzABCDEFGHIJKLMNOPQRSTUVWXYZ0123456789_-";
    std::string out;
    if (raw != nullptr)
    {
        out.reserve(64);
        for (const char *p = raw; *p != '\0' && out.size() < 64; p++)
        {
            const char *hit = std::strchr(kAllowed, static_cast<unsigned char>(*p));
            if (hit != nullptr)
            {
                out.push_back(kAllowed[hit - kAllowed]);
            }
        }
    }
    return out.empty() ? std::string(fallback) : out;
}

void WriteTwinDumpImage(const std::string &stem, const std::string &label, const char *side,
                        uint32_t width, uint32_t height, uint32_t rowPitch, const uint8_t *pixels)
{
    const std::string sideToken = SanitizeDumpToken(side, "side");
    const std::string path = stem + "_" + label + "_" + sideToken + ".raw";
    FILE *file = std::fopen(path.c_str(), "wb");
    if (file == nullptr)
    {
        return;
    }

    const uint32_t header[3] = { width, height, rowPitch };
    std::fwrite(header, sizeof(header), 1, file);

    for (uint32_t y = 0; y < height; y++)
    {
        std::fwrite(pixels + size_t(y) * rowPitch, 1, size_t(width) * 4, file);
    }

    std::fclose(file);
}

void OpenFile(const char *path, void *, const void **data, uint32_t *size, void **fileHandle)
{
    *data = nullptr;
    *size = 0;
    *fileHandle = nullptr;

    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file)
    {
        if (path != nullptr && std::string(path).find("BlueNoise") != std::string::npos)
        {
            auto *blob = new FileBlob();
            blob->bytes = SynthesizeBlueNoisePng();
            *data = blob->bytes.data();
            *size = uint32_t(blob->bytes.size());
            *fileHandle = blob;
        }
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

float Dot(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void Cross(const float a[3], const float b[3], float result[3])
{
    result[0] = a[1] * b[2] - a[2] * b[1];
    result[1] = a[2] * b[0] - a[0] * b[2];
    result[2] = a[0] * b[1] - a[1] * b[0];
}

void Normalize(float value[3])
{
    const float length = std::sqrt(Dot(value, value));

    if (length > 0.000001f)
    {
        value[0] /= length;
        value[1] /= length;
        value[2] /= length;
    }
}

void LookAt(const float eye[3], const float target[3], const float up[3], bool rightHanded, float view[16])
{
    float forward[3] = { target[0] - eye[0], target[1] - eye[1], target[2] - eye[2] };
    Normalize(forward);

    float side[3] = {};
    Cross(forward, up, side);

    if (!rightHanded)
    {
        side[0] = -side[0];
        side[1] = -side[1];
        side[2] = -side[2];
    }

    Normalize(side);

    float correctedUp[3] = {};

    if (rightHanded)
    {
        Cross(side, forward, correctedUp);
    }
    else
    {
        Cross(forward, side, correctedUp);
    }

    view[0] = side[0];
    view[1] = correctedUp[0];
    view[2] = -forward[0];
    view[3] = 0.0f;

    view[4] = side[1];
    view[5] = correctedUp[1];
    view[6] = -forward[1];
    view[7] = 0.0f;

    view[8] = side[2];
    view[9] = correctedUp[2];
    view[10] = -forward[2];
    view[11] = 0.0f;

    view[12] = -Dot(side, eye);
    view[13] = -Dot(correctedUp, eye);
    view[14] = Dot(forward, eye);
    view[15] = 1.0f;
}

void TransformPoint(const float matrix[16], const float point[3], float out[3])
{
    for (int row = 0; row < 3; row++)
    {
        out[row] = matrix[0 * 4 + row] * point[0] +
                   matrix[1 * 4 + row] * point[1] +
                   matrix[2 * 4 + row] * point[2] +
                   matrix[3 * 4 + row];
    }
}

void TransformDirection(const float matrix[16], const float direction[3], float out[3])
{
    for (int row = 0; row < 3; row++)
    {
        out[row] = matrix[0 * 4 + row] * direction[0] +
                   matrix[1 * 4 + row] * direction[1] +
                   matrix[2 * 4 + row] * direction[2];
    }
}

void MakeYUpFrame(float frame[16], float inverse[16])
{
    const float rotation[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 0.0f, -1.0f },
        { 0.0f, 1.0f, 0.0f },
    };

    std::memset(frame, 0, 16 * sizeof(float));
    std::memset(inverse, 0, 16 * sizeof(float));

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            frame[column * 4 + row] = rotation[row][column];
            inverse[column * 4 + row] = rotation[column][row];
        }
    }

    frame[15] = 1.0f;
    inverse[15] = 1.0f;
}

void MakeMirrorXFrame(float inverse[16])
{
    std::memset(inverse, 0, 16 * sizeof(float));

    inverse[0] = -1.0f;
    inverse[5] = 1.0f;
    inverse[10] = 1.0f;
    inverse[15] = 1.0f;
}

void MakeMirrorXForwardFrame(float frame[16])
{
    std::memset(frame, 0, 16 * sizeof(float));

    frame[0] = -1.0f;
    frame[5] = 1.0f;
    frame[10] = 1.0f;
    frame[15] = 1.0f;
}

void MakeIdentityTransform(QrTransform &transform)
{
    std::memset(&transform, 0, sizeof(transform));
    transform.matrix[0][0] = 1.0f;
    transform.matrix[1][1] = 1.0f;
    transform.matrix[2][2] = 1.0f;
}

void MakeArbitraryCanonicalTransform(QrTransform &transform)
{
    const float angleA = 0.4363323129985824f;
    const float angleB = 0.20943951023931956f;
    const float ca = std::cos(angleA);
    const float sa = std::sin(angleA);
    const float cb = std::cos(angleB);
    const float sb = std::sin(angleB);

    const float rotation[3][3] = {
        { ca, sa * sb, sa * cb },
        { 0.0f, cb, -sb },
        { -sa, ca * sb, ca * cb },
    };
    const float axisScale[3] = { 1.6f, 0.7f, 1.2f };
    const float translation[3] = { 0.5f, -0.75f, 0.25f };

    std::memset(&transform, 0, sizeof(transform));

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            transform.matrix[row][column] = rotation[row][column] * axisScale[column];
        }

        transform.matrix[row][3] = translation[row];
    }
}


// Meter-valued inputs differ between these hosts only by their signed axis mapping.
void MakeHostTransform(const float hostToSceneFrame[16], const QrTransform &canonical,
                       QrTransform &host)
{
    float axis[3][3] = {};

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            axis[row][column] = hostToSceneFrame[column * 4 + row];
        }
    }

    std::memset(&host, 0, sizeof(host));

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            float sum = 0.0f;

            for (int inner = 0; inner < 3; inner++)
            {
                float innerSum = 0.0f;

                for (int k = 0; k < 3; k++)
                {
                    innerSum += canonical.matrix[inner][k] * axis[k][column];
                }

                sum += axis[inner][row] * innerSum;
            }

            host.matrix[row][column] = sum;
        }

        float sum = 0.0f;

        for (int inner = 0; inner < 3; inner++)
        {
            sum += axis[inner][row] * canonical.matrix[inner][3];
        }

        host.matrix[row][3] = sum;
    }
}

struct SkyOptions
{
    bool procedural = false;
    bool clouds = false;
    float cloudHeight = 400.0f;
    float cloudThickness = 120.0f;
};

void MakeVertexArray(const float positions[4][3], QrVertex vertices[4]);

struct SceneOptions
{
    QrTransform transform = {};
    bool opaque = true;
    bool water = false;
    bool acid = false;
    bool ui = false;
    bool particles = true;
    uint8_t particleAlpha = 128;
    bool glassParticles = true;
    float waterWaveSpeed = 0.05f;
    float waterTextureAreaScale = 0.0025f;
    float acidDensity = 0.6f;
    QrFloat3D waterColor = { { 0.86f, 0.93f, 0.97f } };
    QrFloat3D acidColor = { { 0.81f, 0.98f, 0.77f } };
    // Pins eye adaptation at unit exposure. A twin comparison then measures the
    // scene conversion instead of the histogram of a stochastic frame, whose
    // sample noise shifts the adapted luminance across unit conventions.
    bool pinnedExposure = true;
};

struct SceneVertices
{
    QrVertex opaque[4];
    QrVertex water[4];
    QrVertex acid[4];
    QrFloat3D lightTriangle[3];
};

struct RenderResult
{
    std::vector<uint8_t> pixels;
    uint32_t width = 0;
    uint32_t height = 0;
    uint32_t rowPitch = 0;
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
        windowClass.lpszClassName = L"QuakeRaySpatialTwin";

        if (RegisterClassExW(&windowClass) == 0)
        {
            std::fprintf(stderr, "register window class failed\n");
            return false;
        }

        handle = CreateWindowExW(0, windowClass.lpszClassName, L"QuakeRay spatial twin",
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
        attributes.override_redirect = True;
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

        XStoreName(display, handle, "QuakeRay spatial twin");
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

class TwinRenderer
{
public:
    TwinRenderer(const TestWindow &window, const char *shaderFolder, const char *blueNoisePath)
        : window(window)
        , shaderFolder(shaderFolder)
        , blueNoisePath(blueNoisePath)
    {
    }

    ~TwinRenderer()
    {
        DestroyInstance();
    }

    void DestroyInstance()
    {
        if (instance != nullptr)
            qray::qrSetGpuFrameHooks(instance, nullptr);
        hostProbeBuffer = nullptr;
        if (instance != nullptr)
        {
            qrDestroyInstance(instance);
            instance = nullptr;
        }
    }

    uint32_t ValidationErrors() const
    {
        return validationErrors.load(std::memory_order_relaxed);
    }

    bool InitHostGpuContextContract()
    {
        qray::QrayGpuContext gpuContext = {};
        gpuContext.header = {
            sizeof(qray::QrayGpuContext),
            qray::kGpuContextContractVersion,
        };
        if (!Check(qray::qrGetGpuContext(instance, &gpuContext), "get shared GPU context"))
            return false;

        if (gpuContext.pDevice == nullptr || gpuContext.pVulkanDevice == nullptr ||
            gpuContext.nativeVulkan.instance == VK_NULL_HANDLE ||
            gpuContext.nativeVulkan.physicalDevice == VK_NULL_HANDLE ||
            gpuContext.nativeVulkan.device == VK_NULL_HANDLE ||
            gpuContext.nativeVulkan.graphicsQueue == VK_NULL_HANDLE ||
            gpuContext.capabilities.graphicsQueueCount == 0 ||
            (gpuContext.capabilities.flags & qray::QRAY_GPU_CAP_SHARED_NVRHI_DEVICE) == 0)
        {
            std::fprintf(stderr, "shared GPU context is incomplete\n");
            return false;
        }

        nvrhi::BufferDesc hostBufferDesc;
        hostBufferDesc.byteSize = 256;
        hostBufferDesc.initialState = nvrhi::ResourceStates::CopyDest;
        hostBufferDesc.keepInitialState = true;
        hostBufferDesc.debugName = "Host GPU-context contract probe";
        hostProbeBuffer = gpuContext.pDevice->createBuffer(hostBufferDesc);
        if (hostProbeBuffer == nullptr)
        {
            std::fprintf(stderr, "host NVRHI resource creation failed\n");
            return false;
        }
        return true;
    }

    bool Create()
    {
        if (!validationConfig.IsActive())
        {
            std::fprintf(stderr, "VK_LAYER_KHRONOS_validation must be available and enabled\n");
            return false;
        }
#ifdef _WIN32
        QrWin32SurfaceCreateInfo surface = {
            .hinstance = GetModuleHandleW(nullptr),
            .hwnd = window.handle,
        };
#else
        QrXlibSurfaceCreateInfo surface = {
            .dpy = window.display,
            .window = window.handle,
        };
#endif

        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay spatial twin";
        info.pAppGUID = "8aeb2a91-6d74-4d32-9a84-0c6a5e4d2a11";
        info.pConfigPath = validationConfig.ConfigPath();
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surface;
#else
        info.pXlibSurfaceCreateInfo = &surface;
#endif
        info.pfnPrint = PrintMessage;
        info.pUserPrintData = &validationErrors;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = shaderFolder.c_str();
        info.pBlueNoiseFilePath = blueNoisePath.c_str();
        info.primaryRaysMaxAlbedoLayers = 2;
        info.indirectIlluminationMaxAlbedoLayers = 1;
        info.rayCullBackFacingTriangles = 1;
        info.allowGeometryWithSkyFlag = 1;
        info.rasterizedMaxVertexCount = 1u << 20;
        info.rasterizedMaxIndexCount = 1u << 21;
        info.rasterizedVertexColorGamma = 1;
        info.rasterizedSkyCubemapSize = 64;
        info.maxTextureCount = 1024;
        info.textureSamplerForceMinificationFilterLinear = 1;
        info.textureSamplerForceNormalMapFilterLinear = 1;
        info.originalAlbedoAlphaTextureIsSRGB = 1;
        info.originalRoughnessMetallicEmissionTextureIsSRGB = 0;
        info.originalNormalTextureIsSRGB = 0;
        info.overridenAlbedoAlphaTextureIsSRGB = 1;
        info.overridenRoughnessMetallicEmissionTextureIsSRGB = 0;
        info.overridenNormalTextureIsSRGB = 0;

        const nvrhi::Feature requiredNvrhiFeature = nvrhi::Feature::RayTracingPipeline;
        const char *requiredInstanceExtension = VK_KHR_SURFACE_EXTENSION_NAME;
        const char *requiredDeviceExtension = VK_KHR_SWAPCHAIN_EXTENSION_NAME;
        qray::QrayGpuFormatRequirement requiredFormat = {};
        requiredFormat.format = VK_FORMAT_R8G8B8A8_UNORM;
        requiredFormat.usage = VK_IMAGE_USAGE_SAMPLED_BIT | VK_IMAGE_USAGE_STORAGE_BIT;
        requiredFormat.tiling = VK_IMAGE_TILING_OPTIMAL;
        requiredFormat.samples = VK_SAMPLE_COUNT_1_BIT;
        requiredFormat.requiredFormatFeatures =
            VK_FORMAT_FEATURE_SAMPLED_IMAGE_BIT | VK_FORMAT_FEATURE_STORAGE_IMAGE_BIT;
        qray::QrayGpuRequirements gpuRequirements = {};
        gpuRequirements.header = {
            sizeof(qray::QrayGpuRequirements),
            qray::kGpuContextContractVersion,
        };
        gpuRequirements.minVulkanApiVersion = VK_API_VERSION_1_3;
        gpuRequirements.minimumFramesInFlight = 1;
        gpuRequirements.requiredNvrhiFeatures = { &requiredNvrhiFeature, 1 };
        gpuRequirements.requiredInstanceExtensions = { &requiredInstanceExtension, 1 };
        gpuRequirements.requiredDeviceExtensions = { &requiredDeviceExtension, 1 };
        gpuRequirements.requiredFormats = { &requiredFormat, 1 };

        if (!Check(qray::qrCreateInstanceWithGpuRequirements(
                       &info, &gpuRequirements, &instance),
                   "create instance with GPU requirements"))
        {
            return false;
        }

        qray::QrayGpuContext gpuContext = {};
        gpuContext.header = { 0, qray::kGpuContextContractVersion };
        if (qray::qrGetGpuContext(instance, &gpuContext) != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "invalid GPU-context header was not rejected\n");
            return false;
        }

        if (!InitHostGpuContextContract())
            return false;

        qray::QrayGpuFrameHooks hooks = {};
        hooks.header = { sizeof(qray::QrayGpuFrameHooks), qray::kGpuContextContractVersion };
        hooks.reserved = 1;
        if (qray::qrSetGpuFrameHooks(instance, &hooks) != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "invalid GPU frame hooks were not rejected\n");
            return false;
        }

        hooks = {};
        hooks.header = {
            sizeof(qray::QrayGpuFrameHooks),
            qray::kGpuContextContractVersion,
        };
        hooks.pfnCallback = &TwinRenderer::FrameCallback;
        hooks.pUserData = this;
        if (!Check(qray::qrSetGpuFrameHooks(instance, &hooks), "set GPU frame hooks"))
            return false;

        return true;
    }

    bool SetConvention(const QrSpatialConvention &convention)
    {
        return Check(qrSetSpatialConvention(instance, &convention), "set spatial convention");
    }

    bool CheckFailedUploadKeepsConventionMutable(const QrSpatialConvention &convention)
    {
        const QrResult invalid = qrUploadGeometry(instance, nullptr);

        if (invalid != QR_WRONG_ARGUMENT)
        {
            std::fprintf(stderr, "null geometry upload returned %s instead of QR_WRONG_ARGUMENT\n",
                         qrGetResultDescription(invalid));
            return false;
        }

        return SetConvention(convention);
    }

    bool CreateMaterial()
    {
        const uint8_t albedo[16] = {
            220, 190, 150, 255, 90, 80, 70, 255,
            90, 80, 70, 255, 220, 190, 150, 255,
        };

        QrMaterialCreateInfo info = {};
        info.size = { 2, 2 };
        info.textures.pDataAlbedoAlpha = albedo;
        info.filter = QR_SAMPLER_FILTER_NEAREST;
        info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
        info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

        return Check(qrCreateMaterial(instance, &info, &material), "create material");
    }

    bool UploadQuad(const QrTransform &transform, uint32_t uniqueID,
                    QrGeometryPassThroughType passThroughType, const QrVertex vertices[4],
                    const uint32_t indices[6])
    {
        QrGeometryUploadInfo geometry = {};
        geometry.uniqueID = uniqueID;
        geometry.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        geometry.geomType = QR_GEOMETRY_TYPE_STATIC;
        geometry.passThroughType = passThroughType;
        geometry.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        geometry.vertexCount = 4;
        geometry.pVertices = vertices;
        geometry.indexCount = 6;
        geometry.pIndices = indices;
        geometry.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        geometry.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        geometry.geomMaterial.layerMaterials[0] = material;
        geometry.defaultRoughness = 0.8f;
        geometry.defaultMetallicity = 0.0f;
        geometry.defaultEmission = 0.0f;
        geometry.transform = transform;

        return Check(qrUploadGeometry(instance, &geometry), "upload geometry");
    }

    bool UploadScene(const SceneVertices &vertices, const uint32_t indices[6], const SceneOptions &options,
                     const float sunDirection[3], const float pointPosition[3], const float pointNormal[3],
                     float pointRadius, const float pointColor[3], const float clusterMin[3],
                     const float clusterMax[3])
    {
        if (!Check(qrBeginStaticGeometries(instance), "begin static"))
        {
            return false;
        }

        if (options.opaque &&
            !UploadQuad(options.transform, 10, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, vertices.opaque,
                        indices))
        {
            return false;
        }

        if (options.water &&
            !UploadQuad(options.transform, 13, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
                        vertices.water, indices))
        {
            return false;
        }

        if (options.acid &&
            !UploadQuad(options.transform, 14, QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT,
                        vertices.acid, indices))
        {
            return false;
        }

        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 11;
        sun.color = { 3.0f, 3.0f, 3.0f };
        sun.direction = { sunDirection[0], sunDirection[1], sunDirection[2] };
        sun.angularDiameterDegrees = 0.5f;

        QrSphericalLightUploadInfo point = {};
        point.uniqueID = 12;
        point.color = { { pointColor[0], pointColor[1], pointColor[2] } };
        point.position = { pointPosition[0], pointPosition[1], pointPosition[2] };
        point.radius = pointRadius;
        point.normal = { pointNormal[0], pointNormal[1], pointNormal[2] };

        // A polygonal light has no normal field, so its emitted side comes from the
        // vertex order alone; that makes it the one light type the frame conversion
        // has to reorder. It is uploaded unconditionally to keep that conversion on
        // the executed path, but it does not shade this frame: local lights are
        // sampled by the path-traced passes, which the twin skips without a TLAS.
        QrPolygonalLightUploadInfo polygonal = {};
        polygonal.uniqueID = 15;
        polygonal.color = { 2.0f, 1.4f, 0.7f };
        polygonal.positions[0] = vertices.lightTriangle[0];
        polygonal.positions[1] = vertices.lightTriangle[1];
        polygonal.positions[2] = vertices.lightTriangle[2];

        if (!Check(qrUploadDirectionalLight(instance, &sun), "upload sun") ||
            !Check(qrUploadSphericalLight(instance, &point), "upload point light") ||
            !Check(qrUploadPolygonalLight(instance, &polygonal), "upload polygon light") ||
            !Check(qrSubmitStaticGeometries(instance), "submit static"))
        {
            return false;
        }

        const QrFloat3D boundsMin = { { clusterMin[0], clusterMin[1], clusterMin[2] } };
        const QrFloat3D boundsMax = { { clusterMax[0], clusterMax[1], clusterMax[2] } };
        const uint8_t clusterFlags = 0;

        QrWorldLightsUploadInfo world = {};
        world.numClusters = 1;
        world.pClusterMins = &boundsMin;
        world.pClusterMaxs = &boundsMax;
        world.pClusterFlags = &clusterFlags;
        world.clusterGeneration = 1;

        if (!Check(qrUploadWorldLights(instance, &world), "upload world lights"))
        {
            return false;
        }

        return true;
    }

    // Rasterized geometry and particles are frame-scoped uploads: the renderer drops
    // them outside a started frame, so they have to be re-sent every frame.
    bool UploadOverlays(const SceneOptions &options, const float particlePosition[3], float particleSize,
                        const float particleRight[3], const float particleUp[3])
    {
        if (options.particles)
        {
            QrParticlePoint particle = {};
            particle.position[0] = particlePosition[0];
            particle.position[1] = particlePosition[1];
            particle.position[2] = particlePosition[2];
            particle.packedColor = (static_cast<uint32_t>(options.particleAlpha) << 24) | 0x00FFFFFFu;
            particle.size = particleSize;
            particle.cluster = 0xFFFFFFFFu;

            QrParticleUploadInfo particles = {};
            particles.pPoints = &particle;
            particles.count = 1;
            particles.material = material;
            particles.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE |
                                       QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST |
                                       QR_RASTERIZED_GEOMETRY_STATE_PARTICLE |
                                       QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
            particles.smokeLook = { { 0.0f, 1.0f, 10.0f, 0.0f } };
            particles.viewRight = { { particleRight[0], particleRight[1], particleRight[2] } };
            particles.viewUp = { { particleUp[0], particleUp[1], particleUp[2] } };

            if (!Check(qrUploadParticles(instance, &particles), "upload particles"))
            {
                return false;
            }
        }

        if (!options.ui)
        {
            return true;
        }

        QrVertex overlayVertices[4] = {};
        const float overlayPositions[4][3] = {
            { -1.0f, 0.4f, 0.5f },
            { -0.3f, 0.4f, 0.5f },
            { -0.3f, 1.0f, 0.5f },
            { -1.0f, 1.0f, 0.5f },
        };
        MakeVertexArray(overlayPositions, overlayVertices);

        // The swapchain overlay is drawn in clip space, so the spatial convention
        // deliberately does not touch it: identity view-projection for every host.
        const float clipSpace[16] = {
            1.0f, 0.0f, 0.0f, 0.0f,
            0.0f, 1.0f, 0.0f, 0.0f,
            0.0f, 0.0f, 1.0f, 0.0f,
            0.0f, 0.0f, 0.0f, 1.0f,
        };

        const uint32_t overlayIndices[6] = { 0, 1, 2, 0, 2, 3 };

        QrRasterizedGeometryUploadInfo overlay = {};
        overlay.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
        overlay.vertexCount = 4;
        overlay.pVertices = overlayVertices;
        overlay.indexCount = 6;
        overlay.pIndices = overlayIndices;
        MakeIdentityTransform(overlay.transform);
        overlay.color = { 1.0f, 0.15f, 0.15f, 1.0f };
        overlay.material = material;
        overlay.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE;

        return Check(qrUploadRasterizedGeometry(instance, &overlay, clipSpace, nullptr), "upload overlay");
    }

    bool Render(const SkyOptions &skyOptions, const SceneOptions &options, const float view[16],
                const float eye[3], const float up[3], float nearPlane, float farPlane, float rayLength,
                float fogDensity, const float particlePosition[3], float particleSize,
                const float particleRight[3], const float particleUp[3], RenderResult &result)
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t rowPitch = 0;
        uint64_t bufferSize = 0;
        bool sized = false;

        QrDrawFrameRenderResolutionParams resolution = {};
        resolution.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        resolution.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        resolution.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;

        QrDrawFrameSkyParams sky = {};
        sky.skyType = skyOptions.procedural ? QR_SKY_TYPE_PROCEDURAL : QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.02f, 0.03f, 0.05f };
        sky.skyColorMultiplier = 1.0f;
        sky.skyColorSaturation = 1.0f;
        sky.sunDiscColor = { 1.0f, 0.95f, 0.85f };
        sky.sunDiscSize = 0.5f;
        sky.skyAmbientLod = 0.0f;
        sky.skyLightMultiplier = 1.0f;
        sky.skyNee = QR_TRUE;

        if (skyOptions.procedural)
        {
            float *clouds = &sky.skyCubemapRotationTransform.matrix[0][0];
            clouds[0] = 1.0f;
            clouds[1] = 1.0f;
            clouds[2] = 1.0f;
            clouds[3] = 0.5f;
            clouds[4] = 0.5f;
            clouds[5] = 0.02f;
            clouds[6] = skyOptions.clouds ? 1.0f : 0.0f;
            clouds[7] = skyOptions.cloudHeight;
            clouds[8] = skyOptions.cloudThickness;
            sky.skyCloudsQuality = 1;
        }

        QrDrawFrameReflectRefractParams reflectRefract = {};
        reflectRefract.maxReflectRefractDepth = 1;
        reflectRefract.indexOfRefractionWater = 1.33f;
        reflectRefract.waterWaveSpeed = options.waterWaveSpeed;
        reflectRefract.waterWaveNormalStrength = 1.0f;
        reflectRefract.waterWaveTextureDerivativesMultiplier = 1.0f;
        reflectRefract.waterTextureAreaScale = options.waterTextureAreaScale;
        reflectRefract.waterColor = options.waterColor;
        reflectRefract.acidColor = options.acidColor;
        reflectRefract.acidDensity = options.acidDensity;
        reflectRefract.glassParticles = options.glassParticles ? QR_TRUE : QR_FALSE;

        QrDrawFrameLevelFogParams levelFog = {};
        levelFog.color = { 0.02f, 0.03f, 0.05f };
        levelFog.density = fogDensity;
        levelFog.skyBlend = 0.0f;

        QrDrawFrameTonemappingParams tonemapping = {};
        tonemapping.minLogLuminance = -8.0f;
        tonemapping.maxLogLuminance = 4.0f;
        tonemapping.luminanceWhitePoint = 1.0f;
        tonemapping.exposureBias = 0.0f;
        tonemapping.tonemapPower = 1.0f;
        tonemapping.highlightDesaturation = 0.0f;
        tonemapping.chromaPreservation = 1.0f;
        tonemapping.exposureSpeedUp = 1.0f;
        tonemapping.exposureSpeedDown = 1.0f;
        tonemapping.exposureLowPercentile = 0.0f;
        tonemapping.exposureHighPercentile = 100.0f;
        tonemapping.minAdaptedLuminance = options.pinnedExposure ? 0.18f : 0.001f;
        tonemapping.maxAdaptedLuminance = options.pinnedExposure ? 0.18f : 100.0f;
        tonemapping.tonemapType = 0;

        QrDrawFrameIlluminationParams illumination = {};
        illumination.idTech8Configured = QR_TRUE;
        illumination.lightGridEnabled = 1u;
        illumination.neeLightSamples = 1;
        illumination.giBounceRays = 0.0f;
        illumination.denoiserEnabled = 0;

        QrDrawFrameInfo draw = {};
        std::memcpy(draw.view, view, 16 * sizeof(float));
        draw.worldUpVector = { { up[0], up[1], up[2] } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = nearPlane;
        draw.cameraFar = farPlane;
        draw.rayLength = rayLength;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = 1.0;
        draw.disableEyeAdaptation = 1;
        draw.forceAntiFirefly = 1;
        draw.pRenderResolutionParams = &resolution;
        draw.pSkyParams = &sky;
        draw.pReflectRefractParams = &reflectRefract;
        draw.pLevelFogParams = &levelFog;
        draw.pTonemappingParams = &tonemapping;
        draw.pIlluminationParams = &illumination;

        uint64_t requestId = 0;
        bool requested = false;

        for (uint32_t frame = 0; frame < 12; frame++)
        {
            QrStartFrameInfo start = {};
            start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
            start.maxFrameLatency = 1;
            start.hasFocus = 1;

            if (!Check(qrStartFrame(instance, &start), "start frame"))
            {
                return false;
            }

            if (!Check(qrAcquireFrame(instance), "acquire frame"))
            {
                return false;
            }

            if (!sized)
            {
                if (!Check(qrGetFrameReadbackRequirements(instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE,
                                                          &width, &height, &rowPitch, &bufferSize),
                           "readback requirements"))
                {
                    return false;
                }

                result.pixels.resize(size_t(bufferSize));
                result.width = width;
                result.height = height;
                result.rowPitch = rowPitch;
                resolution.customRenderSize = { width, height };
                sized = true;
            }

            if (!requested)
            {
                QrFrameReadbackInfo readback = {};
                readback.width = width;
                readback.height = height;
                readback.rowPitch = rowPitch;
                readback.bufferSize = bufferSize;
                readback.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
                readback.includeUi = QR_TRUE;
                readback.pDst = result.pixels.data();
                readback.frameId = QR_FRAME_ID_LATEST;

                QrResult requestResult = qrRequestFrameReadback(instance, &readback, &requestId);

                if (requestResult == QR_SUCCESS)
                {
                    requested = true;
                }
                else if (requestResult != QR_READBACK_BUSY)
                {
                    return Check(requestResult, "request readback");
                }
            }

            if (!UploadOverlays(options, particlePosition, particleSize, particleRight, particleUp))
            {
                return false;
            }

            QrVertex rejectedVertex = {};
            QrRasterizedGeometryUploadInfo rejected = {};
            rejected.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
            rejected.vertexCount = 1;
            rejected.pVertices = &rejectedVertex;
            rejected.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_SMOKE |
                                     QR_RASTERIZED_GEOMETRY_STATE_PARTICLE;

            if (qrUploadRasterizedGeometry(instance, &rejected, nullptr, nullptr) != QR_WRONG_ARGUMENT)
            {
                std::fprintf(stderr, "SMOKE|PARTICLE raster state was not rejected\n");
                return false;
            }

            rejected.renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
            rejected.pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;

            if (qrUploadRasterizedGeometry(instance, &rejected, nullptr, nullptr) != QR_WRONG_ARGUMENT)
            {
                std::fprintf(stderr, "depth-tested SWAPCHAIN raster state was not rejected\n");
                return false;
            }

            if (!Check(qrDrawFrame(instance, &draw), "draw frame"))
            {
                return false;
            }


            QrBool32 done = QR_FALSE;

            if (requested && Check(qrGetFrameReadbackStatus(instance, requestId, &done), "readback status") && done)
            {
                if (beforeRenderCalls == 0 || beforePresentCalls == 0)
                {
                    std::fprintf(stderr, "GPU frame hooks were not invoked\n");
                    return false;
                }
                return true;
            }
        }

        std::fprintf(stderr, "readback did not complete\n");
        return false;
    }

private:
    static void QRCONV FrameCallback(const qray::QrayGpuFrameCallbackInfo *pInfo, void *pUserData)
    {
        auto *self = static_cast<TwinRenderer *>(pUserData);
        if (pInfo == nullptr || self == nullptr || pInfo->pCommandList == nullptr)
            return;

        if (pInfo->phase == qray::QrayGpuFramePhase::BeforeRenderer)
        {
            pInfo->pCommandList->setBufferState(
                self->hostProbeBuffer.Get(), nvrhi::ResourceStates::CopyDest);
            self->beforeRenderCalls++;
        }
        else if (pInfo->phase == qray::QrayGpuFramePhase::BeforePresent)
            self->beforePresentCalls++;
    }

    qray::test::ScopedVulkanValidationConfig validationConfig{ "spatial_twin" };
    const TestWindow &window;
    std::string shaderFolder;
    std::string blueNoisePath;
    QrInstance instance = nullptr;
    QrMaterial material = QR_NO_MATERIAL;
    nvrhi::BufferHandle hostProbeBuffer;
    std::atomic<uint32_t> validationErrors{ 0u };
    uint32_t beforeRenderCalls = 0;
    uint32_t beforePresentCalls = 0;
};

void MakeQuad(float canonicalVertices[4][3], uint32_t indices[6])
{
    const float vertices[4][3] = {
        { -1.0f, -2.0f, 0.0f },
        { 3.0f, -2.0f, 0.0f },
        { 3.0f, 2.0f, 0.0f },
        { -1.0f, 2.0f, 0.0f },
    };

    for (int i = 0; i < 4; i++)
    {
        canonicalVertices[i][0] = vertices[i][0];
        canonicalVertices[i][1] = vertices[i][1];
        canonicalVertices[i][2] = vertices[i][2];
    }

    const uint32_t source[6] = { 0, 1, 2, 0, 2, 3 };
    std::memcpy(indices, source, sizeof(source));
}

void MakeVertexArray(const float positions[4][3], QrVertex vertices[4])
{
    for (int i = 0; i < 4; i++)
    {
        vertices[i] = {};
        vertices[i].position[0] = positions[i][0];
        vertices[i].position[1] = positions[i][1];
        vertices[i].position[2] = positions[i][2];
        vertices[i].normal[2] = 1.0f;
        vertices[i].packedColor = 0xFFFFFFFFu;
    }
}

void MakeIdentityFrame(float frame[16])
{
    std::memset(frame, 0, 16 * sizeof(float));
    frame[0] = 1.0f;
    frame[5] = 1.0f;
    frame[10] = 1.0f;
    frame[15] = 1.0f;
}

void MakeSceneVertices(const float canonicalToHost[16], SceneVertices &vertices)
{
    const float opaque[4][3] = {
        { -1.0f, -2.0f, 0.0f },
        { 3.0f, -2.0f, 0.0f },
        { 3.0f, 2.0f, 0.0f },
        { -1.0f, 2.0f, 0.0f },
    };
    const float water[4][3] = {
        { -3.0f, -3.0f, -1.2f },
        { 3.0f, -3.0f, -1.2f },
        { 3.0f, 3.0f, -1.2f },
        { -3.0f, 3.0f, -1.2f },
    };
    const float acid[4][3] = {
        { -1.5f, 2.6f, -1.0f },
        { 1.5f, 2.6f, -1.0f },
        { 1.5f, 2.6f, 2.0f },
        { -1.5f, 2.6f, 2.0f },
    };

    const float(*sources[3])[3] = { opaque, water, acid };
    QrVertex *targets[3] = { vertices.opaque, vertices.water, vertices.acid };

    for (int quad = 0; quad < 3; quad++)
    {
        float positions[4][3] = {};

        for (int i = 0; i < 4; i++)
        {
            TransformPoint(canonicalToHost, sources[quad][i], positions[i]);
        }

        MakeVertexArray(positions, targets[quad]);
    }

    const float light[3][3] = {
        { 0.5f, 0.0f, 1.5f },
        { 0.5f, 1.0f, 1.5f },
        { 1.5f, 0.0f, 1.5f },
    };

    for (int i = 0; i < 3; i++)
    {
        float position[3] = {};
        TransformPoint(canonicalToHost, light[i], position);
        vertices.lightTriangle[i] = { { position[0], position[1], position[2] } };
    }
}

struct ImageDifference
{
    uint32_t maxDifference = 0;
    double meanDifference = 0.0;
    uint32_t changedPixels = 0;
    uint32_t minX = 0;
    uint32_t minY = 0;
    uint32_t maxX = 0;
    uint32_t maxY = 0;
    uint32_t percentile = 0;
    double meanA = 0.0;
    double meanB = 0.0;
};

bool MeasureDifference(const RenderResult &a, const RenderResult &b, ImageDifference &result)
{
    if (a.width != b.width || a.height != b.height || a.rowPitch != b.rowPitch ||
        a.pixels.size() != b.pixels.size())
    {
        std::fprintf(stderr, "image extent mismatch\n");
        return false;
    }

    uint32_t maxDifference = 0;
    uint64_t totalDifference = 0;
    uint32_t changedPixels = 0;
    uint32_t minX = a.width;
    uint32_t minY = a.height;
    uint32_t maxX = 0;
    uint32_t maxY = 0;
    uint64_t histogram[256] = {};
    uint64_t sumA = 0;
    uint64_t sumB = 0;

    for (size_t pixel = 0; pixel + 3 < a.pixels.size(); pixel += 4)
    {
        bool changed = false;

        for (size_t channel = 0; channel < 4; channel++)
        {
            const uint32_t valueA = a.pixels[pixel + channel];
            const uint32_t valueB = b.pixels[pixel + channel];
            const uint32_t difference = uint32_t(std::abs(int(valueA) - int(valueB)));
            maxDifference = std::max(maxDifference, difference);
            totalDifference += difference;
            histogram[std::min(difference, 255u)]++;
            sumA += valueA;
            sumB += valueB;
            changed = changed || difference != 0;
        }

        if (changed)
        {
            const uint32_t x = uint32_t((pixel % a.rowPitch) / 4);
            const uint32_t y = uint32_t(pixel / a.rowPitch);
            minX = std::min(minX, x);
            minY = std::min(minY, y);
            maxX = std::max(maxX, x);
            maxY = std::max(maxY, y);
        }

        changedPixels += changed ? 1u : 0u;
    }

    uint32_t percentile = 0;

    if (!a.pixels.empty())
    {
        const uint64_t total = uint64_t(a.pixels.size());
        const uint64_t target = (total * 995 + 999) / 1000;
        uint64_t accumulated = 0;

        for (uint32_t bin = 0; bin < 256; bin++)
        {
            accumulated += histogram[bin];

            if (accumulated >= target)
            {
                percentile = bin;
                break;
            }
        }
    }

    result.maxDifference = maxDifference;
    result.meanDifference = double(totalDifference) / double(a.pixels.size());
    result.changedPixels = changedPixels;
    result.minX = changedPixels != 0 ? minX : 0;
    result.minY = changedPixels != 0 ? minY : 0;
    result.maxX = changedPixels != 0 ? maxX : 0;
    result.maxY = changedPixels != 0 ? maxY : 0;
    result.percentile = percentile;
    result.meanA = a.pixels.empty() ? 0.0 : double(sumA) / double(a.pixels.size());
    result.meanB = b.pixels.empty() ? 0.0 : double(sumB) / double(b.pixels.size());
    return true;
}

bool CompareImages(const char *what, const RenderResult &a, const RenderResult &b)
{
    ImageDifference difference = {};

    if (!MeasureDifference(a, b, difference))
    {
        return false;
    }

    // A failing pair is hard to reason about from summary numbers alone, so an
    // opted-in dump writes both frames for offline inspection.
    if (const char *dumpPrefix = std::getenv("QRAY_TWIN_DUMP"))
    {
        const std::string stem = SanitizeDumpToken(dumpPrefix, "qray_twin");
        const std::string label = SanitizeDumpToken(what, "frame");
        WriteTwinDumpImage(stem, label, "a", a.width, a.height, a.rowPitch, a.pixels.data());
        WriteTwinDumpImage(stem, label, "b", b.width, b.height, b.rowPitch, b.pixels.data());
    }

    std::printf("%s: max=%u mean=%.4f p99.5=%u gain=%.4f bbox=%u,%u-%u,%u changed=%u\n", what,
                difference.maxDifference, difference.meanDifference, difference.percentile,
                difference.meanA > 0.0 ? difference.meanB / difference.meanA : 1.0, difference.minX,
                difference.minY, difference.maxX, difference.maxY, difference.changedPixels);
    {
        uint64_t sumA = 0;
        uint64_t sumB = 0;
        if (!a.pixels.empty() && !b.pixels.empty())
        {
            for (size_t i = 0; i < a.pixels.size() && i < b.pixels.size(); i++)
            {
                sumA = sumA * 1315423911ull + a.pixels[i];
                sumB = sumB * 1315423911ull + b.pixels[i];
            }
        }
        std::printf("%s: hash-a=%016llx hash-b=%016llx\n", what, (unsigned long long)sumA,
                    (unsigned long long)sumB);
    }

    // A twin pair is the same world expressed through two host conventions, so the
    // canonical scene reaches the GPU with different float rounding and the renderer
    // is stochastic: the tonemapped frames differ by a few levels even when the
    // conversion is exact. The gate therefore bounds the shape of the difference
    // instead of demanding identical bytes - an unchanged mean with no global gain
    // shift rejects a flipped winding, a wrong light direction or a mirrored UV set,
    // while a tight percentile keeps a localized structural error from hiding in it.
    const double gain = difference.meanA > 0.0 ? difference.meanB / difference.meanA : 1.0;
    const bool same = difference.meanDifference <= 2.5 && difference.percentile <= 16 &&
                      std::abs(gain - 1.0) <= 0.01;

    if (!same)
    {
        std::fprintf(stderr, "%s diverged\n", what);
        return false;
    }

    return true;
}

// A feature that quietly stops contributing would make every equivalence check
// pass on an image it never reached, so each one is compared against the same
// scene with that feature switched off.
bool RequireContribution(const char *what, const RenderResult &withFeature, const RenderResult &withoutFeature)
{
    ImageDifference difference = {};

    if (!MeasureDifference(withFeature, withoutFeature, difference))
    {
        return false;
    }

    std::printf("%s contribution: pixels=%u max=%u\n", what, difference.changedPixels,
                difference.maxDifference);

    if (difference.changedPixels < 64)
    {
        std::fprintf(stderr, "%s does not reach the frame (%u changed pixels)\n", what,
                     difference.changedPixels);
        return false;
    }

    return true;
}

}

bool RunPass(const TestWindow &window, const std::string &shaderFolder, const std::string &blueNoisePath,
             const QrSpatialConvention &convention, const SceneVertices &vertices,
             const uint32_t indices[6], const SceneOptions &options, const SkyOptions &sky,
             const float view[16], const float eye[3], const float up[3], float nearPlane,
             float farPlane, float rayLength, float fogDensity, const float sun[3],
             const float pointPosition[3], const float pointNormal[3], float pointRadius,
             const float pointColor[3], const float clusterMin[3], const float clusterMax[3],
             const float particlePosition[3], float particleSize, const float particleRight[3],
             const float particleUp[3], RenderResult &result)
{
    TwinRenderer renderer(window, shaderFolder.c_str(), blueNoisePath.c_str());

    if (!renderer.Create())
    {
        return false;
    }

    if (!renderer.CheckFailedUploadKeepsConventionMutable(convention))
    {
        return false;
    }

    if (!renderer.CreateMaterial())
    {
        return false;
    }

    if (!renderer.UploadScene(vertices, indices, options, sun, pointPosition, pointNormal, pointRadius,
                              pointColor, clusterMin, clusterMax))
    {
        return false;
    }

    const bool rendered = renderer.Render(sky, options, view, eye, up, nearPlane, farPlane, rayLength,
                                          fogDensity, particlePosition, particleSize, particleRight,
                                          particleUp, result);
    renderer.DestroyInstance();
    if (renderer.ValidationErrors() != 0u)
    {
        std::fprintf(stderr, "spatial twin validation errors: %u\n", renderer.ValidationErrors());
        return false;
    }
    return rendered;
}

int main(int argc, char **argv)
{
    if (argc < 3)
    {
        std::fprintf(stderr, "usage: %s <shader-dir> <texture-dir>\n", argv[0]);
        return 1;
    }

    std::string shaderFolder = argv[1];
    if (!shaderFolder.empty() && shaderFolder.back() != '/' && shaderFolder.back() != '\\')
    {
        shaderFolder.push_back('/');
    }

    const std::string blueNoisePath = std::string(argv[2]) + "/BlueNoise_LDR_RGBA_128.png";

    TestWindow window;
    if (!window.Create())
    {
        return 1;
    }

    float canonicalPositions[4][3] = {};
    uint32_t indices[6] = {};
    MakeQuad(canonicalPositions, indices);

    float identityFrame[16] = {};
    MakeIdentityFrame(identityFrame);

    SceneVertices identityVertices = {};
    MakeSceneVertices(identityFrame, identityVertices);

    QrTransform canonicalGeometryTransform = {};
    MakeArbitraryCanonicalTransform(canonicalGeometryTransform);


    const float canonicalWaterWaveSpeed = 0.05f;
    const float canonicalWaterTextureAreaScale = 0.0025f;
    const float canonicalWaterColor[3] = { 0.86f, 0.93f, 0.97f };
    const float canonicalAcidColor[3] = { 0.81f, 0.98f, 0.77f };
    const float canonicalAcidDensity = 0.6f;

    // Spatial values are meters for every host; these variants differ only in
    // axis convention and handedness.
    auto makeSceneOptions = [&](const float hostFrame[16], const QrTransform &canonicalTransform) {
        SceneOptions options = {};
        MakeHostTransform(hostFrame, canonicalTransform, options.transform);
        options.water = true;
        options.acid = true;
        options.ui = true;
        options.waterWaveSpeed = canonicalWaterWaveSpeed;
        options.waterTextureAreaScale = canonicalWaterTextureAreaScale;
        options.waterColor = { { canonicalWaterColor[0], canonicalWaterColor[1],
                                 canonicalWaterColor[2] } };
        options.acidColor = { { canonicalAcidColor[0], canonicalAcidColor[1],
                                canonicalAcidColor[2] } };
        options.acidDensity = canonicalAcidDensity;
        return options;
    };

    auto makeSkyOptions = [](bool clouds) {
        SkyOptions sky = {};
        sky.procedural = true;
        sky.clouds = clouds;
        sky.cloudHeight = 10.0f;
        sky.cloudThickness = 3.0f;
        return sky;
    };

    const float canonicalEye[3] = { 0.0f, -5.0f, 3.0f };
    const float canonicalTarget[3] = { 0.0f, 0.0f, 0.0f };
    const float canonicalUp[3] = { 0.0f, 0.0f, 1.0f };
    const float canonicalSun[3] = { 0.2f, 0.3f, -1.0f };
    const float canonicalPointPosition[3] = { 0.0f, -2.0f, 4.0f };
    const float canonicalPointNormal[3] = { 0.0f, 0.0f, 1.0f };
    const float canonicalPointRadius = 2.0f;
    // Relative power is identical for meter-valued hosts; the SDK applies its
    // fixed meter-to-scene scale.
    const float canonicalPointColor[3] = { 20.0f, 12.0f, 8.0f };
    const float canonicalFogDensity = 0.01f;
    const float canonicalClusterMin[3] = { -10.0f, -10.0f, -10.0f };
    const float canonicalClusterMax[3] = { 10.0f, 10.0f, 10.0f };
    const float canonicalParticlePosition[3] = { 1.0f, 0.0f, 1.0f };
    const float canonicalParticleRight[3] = { 1.0f, 0.0f, 0.0f };
    const float canonicalParticleUp[3] = { 0.0f, 0.0f, 1.0f };
    const float canonicalParticleSize = 1.0f;

    float canonicalView[16] = {};
    LookAt(canonicalEye, canonicalTarget, canonicalUp, true, canonicalView);

    QrSpatialConvention identity = {
        sizeof(QrSpatialConvention), QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Y, QR_AXIS_POSITIVE_Z,
        QR_TRUE, 0, {},
    };

    QrSpatialConvention yUp = {
        sizeof(QrSpatialConvention), QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Z, QR_AXIS_POSITIVE_Y,
        QR_TRUE, 0, {},
    };

    float frame[16] = {};
    float inverseFrame[16] = {};
    MakeYUpFrame(frame, inverseFrame);

    SceneVertices yUpVertices = {};
    MakeSceneVertices(inverseFrame, yUpVertices);

    float yUpEye[3] = {};
    float yUpTarget[3] = {};
    float yUpUp[3] = {};
    TransformPoint(inverseFrame, canonicalEye, yUpEye);
    TransformPoint(inverseFrame, canonicalTarget, yUpTarget);
    TransformDirection(inverseFrame, canonicalUp, yUpUp);
    Normalize(yUpUp);

    float yUpView[16] = {};
    LookAt(yUpEye, yUpTarget, yUpUp, true, yUpView);

    float yUpSun[3] = {};
    TransformDirection(inverseFrame, canonicalSun, yUpSun);
    Normalize(yUpSun);

    float yUpPointPosition[3] = {};
    float yUpPointNormal[3] = {};
    TransformPoint(inverseFrame, canonicalPointPosition, yUpPointPosition);
    TransformDirection(inverseFrame, canonicalPointNormal, yUpPointNormal);
    Normalize(yUpPointNormal);
    const float yUpPointRadius = canonicalPointRadius;
    const float yUpPointColor[3] = {
        canonicalPointColor[0],
        canonicalPointColor[1],
        canonicalPointColor[2],
    };
    const float yUpFogDensity = canonicalFogDensity;
    float yUpClusterMin[3] = {};
    float yUpClusterMax[3] = {};
    TransformPoint(inverseFrame, canonicalClusterMin, yUpClusterMin);
    TransformPoint(inverseFrame, canonicalClusterMax, yUpClusterMax);

    float yUpParticlePosition[3] = {};
    float yUpParticleRight[3] = {};
    float yUpParticleUp[3] = {};
    TransformPoint(inverseFrame, canonicalParticlePosition, yUpParticlePosition);
    TransformDirection(inverseFrame, canonicalParticleRight, yUpParticleRight);
    TransformDirection(inverseFrame, canonicalParticleUp, yUpParticleUp);
    Normalize(yUpParticleRight);
    Normalize(yUpParticleUp);
    const float yUpParticleSize = canonicalParticleSize;

    QrSpatialConvention mirror = identity;
    mirror.sceneXAxis = QR_AXIS_NEGATIVE_X;
    mirror.hostIsRightHanded = QR_FALSE;

    float mirrorInverse[16] = {};
    MakeMirrorXFrame(mirrorInverse);

    float mirrorFrame[16] = {};
    MakeMirrorXForwardFrame(mirrorFrame);

    SceneVertices mirrorVertices = {};
    MakeSceneVertices(mirrorInverse, mirrorVertices);

    // Reflecting a position set reverses the orientation of every triangle, so a
    // host that mirrors its world also reverses each triangle's index order: that
    // is what keeps its own front faces front faces. The SDK undoes the
    // reflection for its right-handed scene, so the mirrored pair must match the
    // identity frame exactly.
    uint32_t mirrorIndices[6] = {};

    for (int index = 0; index + 2 < 6; index += 3)
    {
        mirrorIndices[index] = indices[index];
        mirrorIndices[index + 1] = indices[index + 2];
        mirrorIndices[index + 2] = indices[index + 1];
    }

    // The polygonal light obeys the same rule: its emitted side is the authored
    // vertex order, which a reflected copy has to reverse as well.
    std::swap(mirrorVertices.lightTriangle[1], mirrorVertices.lightTriangle[2]);

    float mirrorEye[3] = {};
    float mirrorTarget[3] = {};
    float mirrorUp[3] = {};
    TransformPoint(mirrorInverse, canonicalEye, mirrorEye);
    TransformPoint(mirrorInverse, canonicalTarget, mirrorTarget);
    TransformDirection(mirrorInverse, canonicalUp, mirrorUp);
    Normalize(mirrorUp);

    float mirrorView[16] = {};
    LookAt(mirrorEye, mirrorTarget, mirrorUp, false, mirrorView);

    float mirrorSun[3] = {};
    TransformDirection(mirrorInverse, canonicalSun, mirrorSun);
    Normalize(mirrorSun);

    float mirrorPointPosition[3] = {};
    float mirrorPointNormal[3] = {};
    TransformPoint(mirrorInverse, canonicalPointPosition, mirrorPointPosition);
    TransformDirection(mirrorInverse, canonicalPointNormal, mirrorPointNormal);
    Normalize(mirrorPointNormal);

    const float mirrorPointRadius = canonicalPointRadius;
    const float mirrorPointColor[3] = {
        canonicalPointColor[0],
        canonicalPointColor[1],
        canonicalPointColor[2],
    };
    const float mirrorFogDensity = canonicalFogDensity;
    float mirrorClusterMin[3] = {};
    float mirrorClusterMax[3] = {};
    TransformPoint(mirrorInverse, canonicalClusterMin, mirrorClusterMin);
    TransformPoint(mirrorInverse, canonicalClusterMax, mirrorClusterMax);

    float mirrorParticlePosition[3] = {};
    float mirrorParticleRight[3] = {};
    float mirrorParticleUp[3] = {};
    TransformPoint(mirrorInverse, canonicalParticlePosition, mirrorParticlePosition);
    TransformDirection(mirrorInverse, canonicalParticleRight, mirrorParticleRight);
    TransformDirection(mirrorInverse, canonicalParticleUp, mirrorParticleUp);
    Normalize(mirrorParticleRight);
    Normalize(mirrorParticleUp);
    const float mirrorParticleSize = canonicalParticleSize;

    SceneOptions identityOptions = makeSceneOptions(identityFrame, canonicalGeometryTransform);
    SceneOptions yUpOptions = makeSceneOptions(frame, canonicalGeometryTransform);
    SceneOptions mirrorOptions = makeSceneOptions(mirrorFrame, canonicalGeometryTransform);

    SkyOptions identitySky = makeSkyOptions(true);
    SkyOptions yUpSky = makeSkyOptions(true);
    SkyOptions mirrorSky = makeSkyOptions(true);

    auto runIdentity = [&](const SceneOptions &options, const SkyOptions &sky, RenderResult &result) {
        return RunPass(window, shaderFolder, blueNoisePath, identity, identityVertices, indices, options,
                       sky, canonicalView, canonicalEye, canonicalUp, 0.1f, 100.0f, 100.0f,
                       canonicalFogDensity, canonicalSun, canonicalPointPosition, canonicalPointNormal,
                       canonicalPointRadius, canonicalPointColor, canonicalClusterMin, canonicalClusterMax,
                       canonicalParticlePosition, canonicalParticleSize, canonicalParticleRight,
                       canonicalParticleUp, result);
    };

    RenderResult identityResult;
    RenderResult yUpResult;
    RenderResult mirrorResult;

    if (!runIdentity(identityOptions, identitySky, identityResult))
    {
        window.Destroy();
        return 1;
    }

    auto runYUp = [&](const SceneOptions &options, const SkyOptions &sky, RenderResult &result) {
        return RunPass(window, shaderFolder, blueNoisePath, yUp, yUpVertices, indices, options, sky,
                       yUpView, yUpEye, yUpUp, 0.1f, 100.0f, 100.0f,
                       yUpFogDensity, yUpSun, yUpPointPosition, yUpPointNormal, yUpPointRadius,
                       yUpPointColor, yUpClusterMin, yUpClusterMax, yUpParticlePosition,
                       yUpParticleSize, yUpParticleRight, yUpParticleUp, result);
    };

    auto runMirror = [&](const SceneOptions &options, const SkyOptions &sky, RenderResult &result) {
        return RunPass(window, shaderFolder, blueNoisePath, mirror, mirrorVertices, mirrorIndices, options,
                       sky, mirrorView, mirrorEye, mirrorUp, 0.1f, 100.0f,
                       100.0f, mirrorFogDensity, mirrorSun, mirrorPointPosition,
                       mirrorPointNormal, mirrorPointRadius, mirrorPointColor, mirrorClusterMin,
                       mirrorClusterMax, mirrorParticlePosition, mirrorParticleSize, mirrorParticleRight,
                       mirrorParticleUp, result);
    };

    auto runProxyAlpha = [&](uint8_t alpha, RenderResult &result) {
        SceneVertices proxyVertices = identityVertices;
        const float waterPositions[4][3] = {
            { -3.0f, 0.0f, -2.0f },
            { 3.0f, 0.0f, -2.0f },
            { 3.0f, 0.0f, 4.0f },
            { -3.0f, 0.0f, 4.0f },
        };
        for (int vertex = 0; vertex < 4; vertex++)
        {
            std::memcpy(proxyVertices.water[vertex].position, waterPositions[vertex], sizeof(float) * 3);
            proxyVertices.water[vertex].normal[0] = 0.0f;
            proxyVertices.water[vertex].normal[1] = -1.0f;
            proxyVertices.water[vertex].normal[2] = 0.0f;
        }

        SceneOptions proxy = identityOptions;
        proxy.opaque = false;
        proxy.water = true;
        proxy.acid = false;
        proxy.ui = false;
        proxy.particles = true;
        proxy.particleAlpha = alpha;

        const float proxyParticlePosition[3] = { 0.0f, 1.0f, 1.0f };
        return RunPass(window, shaderFolder, blueNoisePath, identity, proxyVertices, indices, proxy,
                       identitySky, canonicalView, canonicalEye, canonicalUp, 0.1f, 100.0f, 100.0f,
                       canonicalFogDensity, canonicalSun, canonicalPointPosition, canonicalPointNormal,
                       canonicalPointRadius, canonicalPointColor, canonicalClusterMin, canonicalClusterMax,
                       proxyParticlePosition, 0.75f, canonicalParticleRight, canonicalParticleUp, result);
    };

    if (!runYUp(yUpOptions, yUpSky, yUpResult))
    {
        window.Destroy();
        return 1;
    }

    if (!runMirror(mirrorOptions, mirrorSky, mirrorResult))
    {
        window.Destroy();
        return 1;
    }

    // Equivalence over the identity scene already covers every enabled feature
    // (clouds, water, acid, particles, UI). The gates below prove each optional
    // path actually reaches the frame, so the equivalence is not vacuous.
    SceneOptions noWater = identityOptions;
    noWater.water = false;

    SceneOptions noAcid = identityOptions;
    noAcid.acid = false;

    SceneOptions noUi = identityOptions;
    noUi.ui = false;

    SceneOptions transparentParticle = identityOptions;
    transparentParticle.particleAlpha = 0;

    SceneOptions emptyScene = identityOptions;
    emptyScene.opaque = false;
    emptyScene.water = false;
    emptyScene.acid = false;
    emptyScene.ui = false;
    emptyScene.particles = false;


    const SkyOptions noClouds = makeSkyOptions(false);

    RenderResult noWaterResult;
    RenderResult noAcidResult;
    RenderResult noUiResult;
    RenderResult noCloudsResult;
    RenderResult emptySceneResult;
    RenderResult transparentParticleResult;
    RenderResult proxyParticleResult;
    RenderResult proxyZeroAlphaResult;

    bool gates = true;

    if (!runIdentity(noWater, identitySky, noWaterResult) ||
        !runIdentity(noAcid, identitySky, noAcidResult) ||
        !runIdentity(noUi, identitySky, noUiResult) ||
        !runIdentity(identityOptions, noClouds, noCloudsResult) ||
        !runIdentity(transparentParticle, identitySky, transparentParticleResult) ||
        !runProxyAlpha(128, proxyParticleResult) ||
        !runProxyAlpha(0, proxyZeroAlphaResult) ||
        !runIdentity(emptyScene, noClouds, emptySceneResult))
    {
        window.Destroy();
        return 1;
    }

    gates = RequireContribution("clouds", identityResult, noCloudsResult) && gates;
    gates = RequireContribution("water", identityResult, noWaterResult) && gates;
    gates = RequireContribution("acid", identityResult, noAcidResult) && gates;
    gates = RequireContribution("ui", identityResult, noUiResult) && gates;
    gates = RequireContribution("geometry", identityResult, emptySceneResult) && gates;
    gates = RequireContribution("particle-alpha", identityResult, transparentParticleResult) && gates;
    gates = RequireContribution("particle-proxy-alpha", proxyParticleResult, proxyZeroAlphaResult) && gates;


    const bool yUpSame = CompareImages("y-up-meters", identityResult, yUpResult);
    const bool mirrorSame = CompareImages("mirrored", identityResult, mirrorResult);

    // A mirrored host flips the frame handedness, so every feature that carries its
    // own orientation has to be flipped with it. Naming the offending subsystem is
    // the difference between a usable failure and a bare image diff, so on a
    // mismatched mirror the pair is re-compared with each optional feature removed.
    if (!mirrorSame)
    {
        auto probeMirror = [&](const char *name, bool particles, bool water, bool acid, bool ui) {
            SceneOptions identityVariant = identityOptions;
            identityVariant.particles = particles;
            identityVariant.water = water;
            identityVariant.acid = acid;
            identityVariant.ui = ui;

            SceneOptions mirrorVariant = mirrorOptions;
            mirrorVariant.particles = particles;
            mirrorVariant.water = water;
            mirrorVariant.acid = acid;
            mirrorVariant.ui = ui;

            RenderResult identityProbe;
            RenderResult mirrorProbe;

            if (runIdentity(identityVariant, identitySky, identityProbe) &&
                runMirror(mirrorVariant, mirrorSky, mirrorProbe))
            {
                CompareImages(name, identityProbe, mirrorProbe);
            }
        };

        probeMirror("mirror-without-particles", false, true, true, true);
        probeMirror("mirror-without-water", true, false, true, true);
        probeMirror("mirror-without-acid", true, true, false, true);
        probeMirror("mirror-without-ui", true, true, true, false);
        probeMirror("mirror-geometry-only", false, false, false, false);
    }

    window.Destroy();
    return yUpSame && mirrorSame && gates ? 0 : 1;
}
