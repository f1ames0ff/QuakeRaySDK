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
#include <filesystem>
#include <fstream>
#include <memory>
#include <string>
#include <utility>
#include <vector>

#include "VulkanValidationConfig.h"

namespace
{

constexpr uint32_t kWidth = 640u;
constexpr uint32_t kHeight = 360u;
constexpr uint32_t kBlueNoiseSize = 128u;
constexpr uint32_t kBlueNoiseLayers = 128u;

struct FileBlob
{
    std::vector<uint8_t> bytes;
};

struct FrameCapture
{
    std::vector<uint8_t> pixels;
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t rowPitch = 0u;
};

struct RoiMetrics
{
    float meanR = 0.0f;
    float meanG = 0.0f;
    float meanB = 0.0f;
    float meanLum = 0.0f;
    float gradLum = 0.0f;
};

struct DiffMetrics
{
    float meanAbs = 0.0f;
    float maxAbs = 0.0f;
    float dR = 0.0f;
    float dG = 0.0f;
    float dB = 0.0f;
};

void AppendBe32(std::vector<uint8_t> &out, uint32_t v)
{
    out.push_back(uint8_t((v >> 24u) & 0xFFu));
    out.push_back(uint8_t((v >> 16u) & 0xFFu));
    out.push_back(uint8_t((v >> 8u) & 0xFFu));
    out.push_back(uint8_t(v & 0xFFu));
}

uint32_t ComputeCrc32(const uint8_t *data, size_t len)
{
    uint32_t crc = 0xFFFFFFFFu;
    for (size_t i = 0u; i < len; i++)
    {
        crc ^= uint32_t(data[i]);
        for (int bit = 0; bit < 8; bit++)
        {
            crc = (crc >> 1u) ^ ((crc & 1u) != 0u ? 0xEDB88320u : 0u);
        }
    }
    return crc ^ 0xFFFFFFFFu;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t len)
{
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0u; i < len; i++)
    {
        s1 = (s1 + data[i]) % 65521u;
        s2 = (s2 + s1) % 65521u;
    }
    return (s2 << 16u) | s1;
}

void WritePngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t len)
{
    AppendBe32(out, uint32_t(len));
    const size_t start = out.size();
    out.insert(out.end(), type, type + 4);
    if (len > 0u && data != nullptr)
    {
        out.insert(out.end(), data, data + len);
    }
    AppendBe32(out, ComputeCrc32(out.data() + start, out.size() - start));
}

std::vector<uint8_t> EncodeRgbaPngMemory(uint32_t w, uint32_t h, uint32_t rowBytes, const uint8_t *rgba)
{
    std::vector<uint8_t> raw;
    raw.reserve(size_t(h) * (1u + size_t(w) * 4u));
    for (uint32_t y = 0u; y < h; y++)
    {
        raw.push_back(0u);
        const uint8_t *row = rgba + size_t(y) * rowBytes;
        raw.insert(raw.end(), row, row + size_t(w) * 4u);
    }

    std::vector<uint8_t> z = { 0x78u, 0x01u };
    size_t off = 0u;
    while (off < raw.size())
    {
        const size_t blk = std::min<size_t>(65535u, raw.size() - off);
        z.push_back((off + blk) == raw.size() ? 0x01u : 0x00u);
        const uint16_t len16 = uint16_t(blk);
        const uint16_t nlen16 = uint16_t(~len16);
        z.push_back(uint8_t(len16 & 0xFFu));
        z.push_back(uint8_t(len16 >> 8u));
        z.push_back(uint8_t(nlen16 & 0xFFu));
        z.push_back(uint8_t(nlen16 >> 8u));
        z.insert(z.end(), raw.data() + off, raw.data() + off + blk);
        off += blk;
    }
    AppendBe32(z, ComputeAdler32(raw.data(), raw.size()));

    std::vector<uint8_t> png = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> ihdr;
    AppendBe32(ihdr, w);
    AppendBe32(ihdr, h);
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
    for (uint32_t layer = 0u; layer < kBlueNoiseLayers; layer++)
    {
        for (uint32_t y = 0u; y < kBlueNoiseSize; y++)
        {
            for (uint32_t x = 0u; x < kBlueNoiseSize; x++)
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

std::vector<uint8_t> SynthesizeWaterNormalPng()
{
    constexpr uint32_t kNormalSize = 128u;
    constexpr float kTwoPi = 6.283185307f;
    std::vector<uint8_t> pixels(size_t(kNormalSize) * kNormalSize * 4u, 255u);
    for (uint32_t y = 0u; y < kNormalSize; y++)
    {
        const float v = float(y) / float(kNormalSize);
        for (uint32_t x = 0u; x < kNormalSize; x++)
        {
            const float u = float(x) / float(kNormalSize);
            const float nx = 0.22f * std::sin(kTwoPi * (3.0f * u + 1.0f * v)) +
                             0.15f * std::cos(kTwoPi * (5.0f * u - 2.0f * v)) +
                             0.09f * std::sin(kTwoPi * (8.0f * u + 4.0f * v));
            const float ny = 0.22f * std::cos(kTwoPi * (1.0f * u + 3.0f * v)) -
                             0.15f * std::sin(kTwoPi * (2.0f * u + 5.0f * v)) +
                             0.09f * std::cos(kTwoPi * (4.0f * u - 7.0f * v));
            const float nz = std::sqrt(std::max(1.0f - nx * nx - ny * ny, 0.1f));
            const size_t idx = (size_t(y) * kNormalSize + x) * 4u;
            pixels[idx + 0u] = uint8_t(std::clamp((nx * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            pixels[idx + 1u] = uint8_t(std::clamp((ny * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            pixels[idx + 2u] = uint8_t(std::clamp((nz * 0.5f + 0.5f) * 255.0f, 0.0f, 255.0f));
            pixels[idx + 3u] = 255u;
        }
    }
    return EncodeRgbaPngMemory(kNormalSize, kNormalSize, kNormalSize * 4u, pixels.data());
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
        return;
    }

    if (std::string(path).find("WaterNormal") != std::string::npos)
    {
        auto *blob = new FileBlob();
        blob->bytes = SynthesizeWaterNormalPng();
        *data = blob->bytes.data();
        *size = uint32_t(blob->bytes.size());
        *fileHandle = blob;
    }
}

void CloseFile(void *fileHandle, void *)
{
    delete static_cast<FileBlob *>(fileHandle);
}

void PrintMessage(const char *message, void *userData)
{
    if (message != nullptr)
    {
        if (userData != nullptr && qray::test::IsValidationErrorMessage(message))
        {
            static_cast<std::atomic<uint32_t> *>(userData)->fetch_add(1u, std::memory_order_relaxed);
        }
        std::fprintf(stderr, "%s\n", message);
    }
}

bool Check(QrResult r, const char *what)
{
    if (r != QR_SUCCESS)
    {
        std::fprintf(stderr, "FAIL: %s: %s\n", what, qrGetResultDescription(r));
        return false;
    }
    return true;
}

float SrgbByteToLinear(uint8_t byte)
{
    const float c = float(byte) / 255.0f;
    if (c <= 0.04045f)
    {
        return c / 12.92f;
    }
    return std::pow((c + 0.055f) / 1.055f, 2.4f);
}

void ReadLinearRgb(const FrameCapture &cap, uint32_t x, uint32_t y, float outRgb[3])
{
    const uint8_t *p = cap.pixels.data() + size_t(y) * cap.rowPitch + size_t(x) * 4u;
    outRgb[0] = SrgbByteToLinear(p[0]);
    outRgb[1] = SrgbByteToLinear(p[1]);
    outRgb[2] = SrgbByteToLinear(p[2]);
}

RoiMetrics MeasureRoi(const FrameCapture &cap, float x0Frac, float y0Frac, float x1Frac, float y1Frac)
{
    RoiMetrics m;
    if (cap.width == 0u || cap.height == 0u || cap.pixels.empty())
    {
        return m;
    }

    const uint32_t x0 = std::min(cap.width - 1u, uint32_t(x0Frac * float(cap.width)));
    const uint32_t y0 = std::min(cap.height - 1u, uint32_t(y0Frac * float(cap.height)));
    const uint32_t x1 = std::max(x0 + 1u, std::min(cap.width, uint32_t(x1Frac * float(cap.width))));
    const uint32_t y1 = std::max(y0 + 1u, std::min(cap.height, uint32_t(y1Frac * float(cap.height))));

    double sumR = 0.0;
    double sumG = 0.0;
    double sumB = 0.0;
    double sumGrad = 0.0;
    uint64_t count = 0u;

    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            float c[3] = {};
            ReadLinearRgb(cap, x, y, c);
            const float lum = 0.2126f * c[0] + 0.7152f * c[1] + 0.0722f * c[2];
            sumR += c[0];
            sumG += c[1];
            sumB += c[2];

            if (x + 1u < x1 && y + 1u < y1)
            {
                float rx[3] = {};
                float dy[3] = {};
                ReadLinearRgb(cap, x + 1u, y, rx);
                ReadLinearRgb(cap, x, y + 1u, dy);
                const float lrx = 0.2126f * rx[0] + 0.7152f * rx[1] + 0.0722f * rx[2];
                const float ldy = 0.2126f * dy[0] + 0.7152f * dy[1] + 0.0722f * dy[2];
                sumGrad += std::fabs(lum - lrx) + std::fabs(lum - ldy);
            }
            count++;
        }
    }

    if (count > 0u)
    {
        const double inv = 1.0 / double(count);
        m.meanR = float(sumR * inv);
        m.meanG = float(sumG * inv);
        m.meanB = float(sumB * inv);
        m.meanLum = 0.2126f * m.meanR + 0.7152f * m.meanG + 0.0722f * m.meanB;
        m.gradLum = float(sumGrad * inv);
    }
    return m;
}

DiffMetrics MeasureDiff(const FrameCapture &a, const FrameCapture &b,
                        float x0Frac, float y0Frac, float x1Frac, float y1Frac)
{
    DiffMetrics d;
    if (a.width != b.width || a.height != b.height || a.width == 0u || a.height == 0u)
    {
        return d;
    }

    const uint32_t x0 = std::min(a.width - 1u, uint32_t(x0Frac * float(a.width)));
    const uint32_t y0 = std::min(a.height - 1u, uint32_t(y0Frac * float(a.height)));
    const uint32_t x1 = std::max(x0 + 1u, std::min(a.width, uint32_t(x1Frac * float(a.width))));
    const uint32_t y1 = std::max(y0 + 1u, std::min(a.height, uint32_t(y1Frac * float(a.height))));

    double sumAbs = 0.0;
    double sumDR = 0.0;
    double sumDG = 0.0;
    double sumDB = 0.0;
    uint64_t count = 0u;

    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            float ca[3] = {};
            float cb[3] = {};
            ReadLinearRgb(a, x, y, ca);
            ReadLinearRgb(b, x, y, cb);
            const float diffR = std::fabs(ca[0] - cb[0]);
            const float diffG = std::fabs(ca[1] - cb[1]);
            const float diffB = std::fabs(ca[2] - cb[2]);
            const float avg = (diffR + diffG + diffB) / 3.0f;
            sumAbs += avg;
            sumDR += ca[0] - cb[0];
            sumDG += ca[1] - cb[1];
            sumDB += ca[2] - cb[2];
            d.maxAbs = std::max(d.maxAbs, std::max(diffR, std::max(diffG, diffB)));
            count++;
        }
    }

    if (count > 0u)
    {
        const double inv = 1.0 / double(count);
        d.meanAbs = float(sumAbs * inv);
        d.dR = float(sumDR * inv);
        d.dG = float(sumDG * inv);
        d.dB = float(sumDB * inv);
    }
    return d;
}

float MeasureChromaSpread(const FrameCapture &cap, float x0Frac, float y0Frac, float x1Frac, float y1Frac)
{
    const uint32_t x0 = std::min(cap.width - 1u, uint32_t(x0Frac * float(cap.width)));
    const uint32_t y0 = std::min(cap.height - 1u, uint32_t(y0Frac * float(cap.height)));
    const uint32_t x1 = std::max(x0 + 1u, std::min(cap.width, uint32_t(x1Frac * float(cap.width))));
    const uint32_t y1 = std::max(y0 + 1u, std::min(cap.height, uint32_t(y1Frac * float(cap.height))));

    double sum = 0.0;
    uint64_t count = 0u;
    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            float c[3] = {};
            ReadLinearRgb(cap, x, y, c);
            sum += std::fabs(c[0] - c[1]) + std::fabs(c[1] - c[2]);
            count++;
        }
    }
    return count > 0u ? float(sum / double(count)) : 0.0f;
}

void DumpPngIfRequested(const char *name, const FrameCapture &cap)
{
    const char *dir = std::getenv("QRAY_CAUSTICS_DUMP_DIR");
    if (dir == nullptr || dir[0] == '\0' || cap.pixels.empty() || cap.width == 0u || cap.height == 0u)
    {
        return;
    }

    std::error_code ec;
    const std::filesystem::path outDir(dir);
    std::filesystem::create_directories(outDir, ec);
    const std::vector<uint8_t> png = EncodeRgbaPngMemory(cap.width, cap.height, cap.rowPitch, cap.pixels.data());
    std::ofstream out(outDir / (std::string(name) + ".png"), std::ios::binary | std::ios::trunc);
    if (out)
    {
        out.write(reinterpret_cast<const char *>(png.data()), std::streamsize(png.size()));
    }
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
    ~TestWindow() { Destroy(); }
    TestWindow(const TestWindow &) = delete;
    TestWindow &operator=(const TestWindow &) = delete;

    bool Create()
    {
#ifdef _WIN32
        WNDCLASSEXW wc = {};
        wc.cbSize = sizeof(wc);
        wc.lpfnWndProc = DefWindowProcW;
        wc.hInstance = GetModuleHandleW(nullptr);
        wc.lpszClassName = L"QuakeRayWaterCausticsGpuSmoke";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Water Caustics Smoke",
                                 WS_OVERLAPPEDWINDOW, 0, 0, int(kWidth), int(kHeight),
                                 nullptr, nullptr, wc.hInstance, nullptr);
        return handle != nullptr;
#else
        display = XOpenDisplay(nullptr);
        if (display == nullptr)
        {
            return false;
        }
        XSetWindowAttributes attr = {};
        attr.override_redirect = True;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, kWidth, kHeight,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attr);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay water caustics smoke");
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

QrTransform IdentityTransform()
{
    QrTransform t = {};
    t.matrix[0][0] = 1.0f;
    t.matrix[1][1] = 1.0f;
    t.matrix[2][2] = 1.0f;
    return t;
}

QrVertex MakeVert(float x, float y, float z, float u, float v)
{
    QrVertex vert = {};
    vert.position[0] = x;
    vert.position[1] = y;
    vert.position[2] = z;
    vert.texCoord[0] = u;
    vert.texCoord[1] = v;
    vert.packedColor = 0xFFFFFFFFu;
    vert.cluster = 0u;
    return vert;
}

void AppendQuad(std::vector<QrVertex> &verts,
                std::vector<uint32_t> &indices,
                const float p[4][3],
                float uvScale)
{
    const uint32_t base = uint32_t(verts.size());
    verts.push_back(MakeVert(p[0][0], p[0][1], p[0][2], 0.0f, 0.0f));
    verts.push_back(MakeVert(p[1][0], p[1][1], p[1][2], uvScale, 0.0f));
    verts.push_back(MakeVert(p[2][0], p[2][1], p[2][2], uvScale, uvScale));
    verts.push_back(MakeVert(p[3][0], p[3][1], p[3][2], 0.0f, uvScale));
    indices.push_back(base + 0u);
    indices.push_back(base + 1u);
    indices.push_back(base + 2u);
    indices.push_back(base + 0u);
    indices.push_back(base + 2u);
    indices.push_back(base + 3u);
}

void AppendSolidBox(std::vector<QrVertex> &verts,
                    std::vector<uint32_t> &indices,
                    const float minP[3],
                    const float maxP[3],
                    float uvScale)
{
    const float faces[6][4][3] = {
        { { minP[0], minP[1], maxP[2] }, { maxP[0], minP[1], maxP[2] },
          { maxP[0], maxP[1], maxP[2] }, { minP[0], maxP[1], maxP[2] } },
        { { minP[0], maxP[1], minP[2] }, { maxP[0], maxP[1], minP[2] },
          { maxP[0], minP[1], minP[2] }, { minP[0], minP[1], minP[2] } },
        { { maxP[0], minP[1], minP[2] }, { maxP[0], maxP[1], minP[2] },
          { maxP[0], maxP[1], maxP[2] }, { maxP[0], minP[1], maxP[2] } },
        { { minP[0], maxP[1], minP[2] }, { minP[0], minP[1], minP[2] },
          { minP[0], minP[1], maxP[2] }, { minP[0], maxP[1], maxP[2] } },
        { { maxP[0], maxP[1], minP[2] }, { minP[0], maxP[1], minP[2] },
          { minP[0], maxP[1], maxP[2] }, { maxP[0], maxP[1], maxP[2] } },
        { { minP[0], minP[1], minP[2] }, { maxP[0], minP[1], minP[2] },
          { maxP[0], minP[1], maxP[2] }, { minP[0], minP[1], maxP[2] } },
    };
    for (int f = 0; f < 6; f++)
    {
        AppendQuad(verts, indices, faces[f], uvScale);
    }
}

void AppendChamberBox(std::vector<QrVertex> &verts,
                      std::vector<uint32_t> &indices,
                      float cx,
                      bool hasCeiling,
                      float wallTopZ,
                      float uvScale)
{
    const float floorMin[3] = { cx - 6.0f, -6.0f, -2.1f };
    const float floorMax[3] = { cx + 6.0f,  6.0f, -1.6f };
    AppendSolidBox(verts, indices, floorMin, floorMax, uvScale);

    const float westMin[3] = { cx - 6.0f, -6.0f, -2.1f };
    const float westMax[3] = { cx - 5.5f,  6.0f, wallTopZ };
    const float eastMin[3] = { cx + 5.5f, -6.0f, -2.1f };
    const float eastMax[3] = { cx + 6.0f,  6.0f, wallTopZ };
    const float southMin[3] = { cx - 5.5f, -6.0f, -2.1f };
    const float southMax[3] = { cx + 5.5f, -5.5f, wallTopZ };
    const float northMin[3] = { cx - 5.5f,  5.5f, -2.1f };
    const float northMax[3] = { cx + 5.5f,  6.0f, wallTopZ };
    AppendSolidBox(verts, indices, westMin, westMax, uvScale);
    AppendSolidBox(verts, indices, eastMin, eastMax, uvScale);
    AppendSolidBox(verts, indices, southMin, southMax, uvScale);
    AppendSolidBox(verts, indices, northMin, northMax, uvScale);

    if (hasCeiling)
    {
        const float roofMin[3] = { cx - 6.0f, -6.0f, wallTopZ };
        const float roofMax[3] = { cx + 6.0f,  6.0f, wallTopZ + 0.5f };
        AppendSolidBox(verts, indices, roofMin, roofMax, uvScale);
    }
}

struct LiquidSheetRect
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float z = 0.0f;
    uint32_t gridN = 8u;
};

void AppendLiquidSheet(std::vector<QrVertex> &verts,
                       std::vector<uint32_t> &indices,
                       const LiquidSheetRect &rect)
{
    const uint32_t base = uint32_t(verts.size());
    for (uint32_t j = 0u; j <= rect.gridN; j++)
    {
        const float fy = float(j) / float(rect.gridN);
        const float y = rect.y0 + (rect.y1 - rect.y0) * fy;
        for (uint32_t i = 0u; i <= rect.gridN; i++)
        {
            const float fx = float(i) / float(rect.gridN);
            const float x = rect.x0 + (rect.x1 - rect.x0) * fx;
            verts.push_back(MakeVert(x, y, rect.z, fx * 2.0f, fy * 2.0f));
        }
    }
    const uint32_t stride = rect.gridN + 1u;
    for (uint32_t j = 0u; j < rect.gridN; j++)
    {
        for (uint32_t i = 0u; i < rect.gridN; i++)
        {
            const uint32_t v00 = base + j * stride + i;
            const uint32_t v10 = v00 + 1u;
            const uint32_t v01 = v00 + stride;
            const uint32_t v11 = v01 + 1u;
            indices.push_back(v00);
            indices.push_back(v10);
            indices.push_back(v11);
            indices.push_back(v00);
            indices.push_back(v11);
            indices.push_back(v01);
        }
    }
}

void AppendCornerChamberGeometry(std::vector<QrVertex> &opaqueVerts, std::vector<uint32_t> &opaqueIndices)
{
    // Chamber 6 (cx = 128): convex 42 deg faceted stone wall corner + wall torch sconce over water.
    AppendChamberBox(opaqueVerts, opaqueIndices, 128.0f, true, 3.0f, 4.0f);
    const float zB = -0.25f;
    const float zT = 3.0f;
    const float cFaceA[4][3] = {
        { 128.2f, 3.6f, zB }, { 130.5f, 1.0f, zB }, { 130.5f, 1.0f, zT }, { 128.2f, 3.6f, zT },
    };
    const float cFaceB[4][3] = {
        { 130.5f, 1.0f, zB }, { 133.4f, 0.65f, zB }, { 133.4f, 0.65f, zT }, { 130.5f, 1.0f, zT },
    };
    const float cSideE[4][3] = {
        { 133.4f, 0.65f, zB }, { 133.4f, 4.2f, zB }, { 133.4f, 4.2f, zT }, { 133.4f, 0.65f, zT },
    };
    const float cBackN[4][3] = {
        { 133.4f, 4.2f, zB }, { 128.2f, 3.6f, zB }, { 128.2f, 3.6f, zT }, { 133.4f, 4.2f, zT },
    };
    const float cTop[4][3] = {
        { 128.2f, 3.6f, zT }, { 130.5f, 1.0f, zT }, { 133.4f, 0.65f, zT }, { 133.4f, 4.2f, zT },
    };
    const float cBot[4][3] = {
        { 133.4f, 4.2f, zB }, { 133.4f, 0.65f, zB }, { 130.5f, 1.0f, zB }, { 128.2f, 3.6f, zB },
    };
    AppendQuad(opaqueVerts, opaqueIndices, cFaceA, 2.0f);
    AppendQuad(opaqueVerts, opaqueIndices, cFaceB, 2.0f);
    AppendQuad(opaqueVerts, opaqueIndices, cSideE, 2.0f);
    AppendQuad(opaqueVerts, opaqueIndices, cBackN, 2.0f);
    AppendQuad(opaqueVerts, opaqueIndices, cTop, 2.0f);
    AppendQuad(opaqueVerts, opaqueIndices, cBot, 2.0f);
    const float sconceMin[3] = { 126.6f, 1.9f, 0.88f };
    const float sconceMax[3] = { 127.0f, 2.3f, 1.08f };
    AppendSolidBox(opaqueVerts, opaqueIndices, sconceMin, sconceMax, 1.0f);
}

void AppendRadialChamberGeometry(std::vector<QrVertex> &opaqueVerts, std::vector<uint32_t> &opaqueIndices)
{
    // Chamber 7 (cx = 166): 20 m enclosed cavern with occluded ceiling lights above z = 3.2 m.
    const float c7FloorMin[3] = { 155.5f, -5.0f, -2.0f };
    const float c7FloorMax[3] = { 176.5f,  5.0f, -1.5f };
    const float c7WestMin[3]  = { 155.5f, -5.0f, -2.0f };
    const float c7WestMax[3]  = { 156.0f,  5.0f,  3.2f };
    const float c7EastMin[3]  = { 176.0f, -5.0f, -2.0f };
    const float c7EastMax[3]  = { 176.5f,  5.0f,  3.2f };
    const float c7SouthMin[3] = { 156.0f, -5.0f, -2.0f };
    const float c7SouthMax[3] = { 176.0f, -4.5f,  3.2f };
    const float c7NorthMin[3] = { 156.0f,  4.5f, -2.0f };
    const float c7NorthMax[3] = { 176.0f,  5.0f,  3.2f };
    const float c7RoofMin[3]  = { 155.5f, -5.0f,  3.2f };
    const float c7RoofMax[3]  = { 176.5f,  5.0f,  3.7f };
    AppendSolidBox(opaqueVerts, opaqueIndices, c7FloorMin, c7FloorMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, c7WestMin, c7WestMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, c7EastMin, c7EastMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, c7SouthMin, c7SouthMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, c7NorthMin, c7NorthMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, c7RoofMin, c7RoofMax, 4.0f);
}

void AppendSubmergedCorridorChamberGeometry(std::vector<QrVertex> &opaqueVerts,
                                            std::vector<uint32_t> &opaqueIndices)
{
    // Chamber 8 (cx = 200): 8x16x4 m enclosed underwater corridor with dark foreground archway
    // pillars at y = -4.6..-3.6 m in front of a lit far chamber (reproduces doorway occlusion).
    const float floorMin[3]  = { 195.5f, -8.5f, -3.0f };
    const float floorMax[3]  = { 204.5f,  8.5f, -2.5f };
    const float roofMin[3]   = { 195.5f, -8.5f,  1.5f };
    const float roofMax[3]   = { 204.5f,  8.5f,  2.0f };
    const float westMin[3]   = { 195.5f, -8.5f, -2.5f };
    const float westMax[3]   = { 196.0f,  8.5f,  1.5f };
    const float eastMin[3]   = { 204.0f, -8.5f, -2.5f };
    const float eastMax[3]   = { 204.5f,  8.5f,  1.5f };
    const float southMin[3]  = { 196.0f, -8.5f, -2.5f };
    const float southMax[3]  = { 204.0f, -8.0f,  1.5f };
    const float northMin[3]  = { 196.0f,  8.0f, -2.5f };
    const float northMax[3]  = { 204.0f,  8.5f,  1.5f };
    const float pilLMin[3]   = { 196.0f, -4.6f, -2.5f };
    const float pilLMax[3]   = { 199.15f, -3.6f, 1.5f };
    const float pilRMin[3]   = { 200.85f, -4.6f, -2.5f };
    const float pilRMax[3]   = { 204.0f, -3.6f,  1.5f };
    const float lintelMin[3] = { 199.15f, -4.6f, -0.15f };
    const float lintelMax[3] = { 200.85f, -3.6f,  1.5f };
    AppendSolidBox(opaqueVerts, opaqueIndices, floorMin, floorMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, roofMin, roofMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, westMin, westMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, eastMin, eastMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, southMin, southMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, northMin, northMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, pilLMin, pilLMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, pilRMin, pilRMax, 4.0f);
    AppendSolidBox(opaqueVerts, opaqueIndices, lintelMin, lintelMax, 4.0f);
}

struct RenderConfig
{
    float eye[3] = {};
    float target[3] = {};
    float currentTime = 1.0f;
    bool causticsEnabled = true;
    float causticsIntensity = 1.0f;
    float causticsReflected = 1.0f;
    float causticsDispersion = 1.0f;
    float waterWaveStrength = 1.0f;
    float radialTorchScale = 1.0f;
    bool denoiserEnabled = true;
    float fixedAlbedo = 0.0f;
    uint32_t warmupFrames = 2u;
    QrMediaType cameraMedia = QR_MEDIA_TYPE_VACUUM;
    bool murkEnabled = true;
    float murkIntensity = 1.0f;
    float murkDensity = 1.0f;
    float murkSoftness = 1.0f;
    bool disableLights = false;
    bool froxelsEnabled = false;
    bool spotConeOnly = false;
};

class WaterCausticsSmokeApp
{
public:
    WaterCausticsSmokeApp(std::string shaderDir, TestWindow &win)
        : m_shaderDir(std::move(shaderDir)), m_window(win)
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
    }

    ~WaterCausticsSmokeApp()
    {
        if (m_instance != nullptr)
        {
            qrDestroyInstance(m_instance);
            m_instance = nullptr;
        }
        m_readbackBuffers.clear();
    }

    WaterCausticsSmokeApp(const WaterCausticsSmokeApp &) = delete;
    WaterCausticsSmokeApp &operator=(const WaterCausticsSmokeApp &) = delete;

    uint32_t ValidationErrors() const
    {
        return m_validationErrors.load(std::memory_order_relaxed);
    }

    bool Init()
    {
        if (!m_validation.IsActive())
        {
            std::fprintf(stderr, "FAIL: VK_LAYER_KHRONOS_validation is required\n");
            return false;
        }

#ifdef _WIN32
        QrWin32SurfaceCreateInfo surf = { GetModuleHandleW(nullptr), m_window.handle };
#else
        QrXlibSurfaceCreateInfo surf = { m_window.display, m_window.handle };
#endif

        const std::string blueNoise = m_shaderDir + "BlueNoise_LDR_RGBA_128.png";
        const std::string waterNormal = m_shaderDir + "../Assets/textures/WaterNormal_n.png";
        QrInstanceCreateInfo info = {};
        info.pAppName = "QuakeRay water caustics smoke";
        info.pAppGUID = "c7e09f11-8a4f-4bb5-9b14-56ab91f00e33";
        info.pConfigPath = m_validation.ConfigPath();
#ifdef _WIN32
        info.pWin32SurfaceInfo = &surf;
#else
        info.pXlibSurfaceCreateInfo = &surf;
#endif
        info.pfnPrint = PrintMessage;
        info.pUserPrintData = &m_validationErrors;
        info.pfnOpenFile = OpenFile;
        info.pfnCloseFile = CloseFile;
        info.pShaderFolderPath = m_shaderDir.c_str();
        info.pBlueNoiseFilePath = blueNoise.c_str();
        info.pWaterNormalTexturePath = waterNormal.c_str();
        info.primaryRaysMaxAlbedoLayers = 2u;
        info.indirectIlluminationMaxAlbedoLayers = 1u;
        info.rayCullBackFacingTriangles = 1u;
        info.allowGeometryWithSkyFlag = 1u;
        info.rasterizedMaxVertexCount = 1u << 16;
        info.rasterizedMaxIndexCount = 1u << 17;
        info.rasterizedVertexColorGamma = 1u;
        info.rasterizedSkyCubemapSize = 64u;
        info.maxTextureCount = 256u;
        info.textureSamplerForceMinificationFilterLinear = 1u;
        info.textureSamplerForceNormalMapFilterLinear = 1u;
        info.originalAlbedoAlphaTextureIsSRGB = 1u;
        info.overridenAlbedoAlphaTextureIsSRGB = 1u;

        if (!Check(qrCreateInstance(&info, &m_instance), "create instance"))
        {
            return false;
        }

        QrSpatialConvention conv = {};
        conv.size = sizeof(conv);
        conv.version = QR_SPATIAL_CONVENTION_VERSION;
        conv.sceneXAxis = QR_AXIS_POSITIVE_X;
        conv.sceneYAxis = QR_AXIS_POSITIVE_Y;
        conv.sceneZAxis = QR_AXIS_POSITIVE_Z;
        conv.hostIsRightHanded = QR_TRUE;
        if (!Check(qrSetSpatialConvention(m_instance, &conv), "set spatial convention"))
        {
            return false;
        }

        return CreateMaterials();
    }

    bool UploadLiquidSurface(uint32_t geomId,
                             QrGeometryPassThroughType passType,
                             const LiquidSheetRect &rect,
                             QrMaterial mat)
    {
        std::vector<QrVertex> verts;
        std::vector<uint32_t> indices;
        AppendLiquidSheet(verts, indices, rect);
        return UploadMesh(geomId, passType, verts, indices, mat);
    }

    bool UploadWorldScene()
    {
        if (!Check(qrBeginStaticGeometries(m_instance), "begin static"))
        {
            return false;
        }

        std::vector<QrVertex> opaqueVerts;
        std::vector<uint32_t> opaqueIndices;
        AppendChamberBox(opaqueVerts, opaqueIndices, 0.0f, true, 3.0f, 4.0f);
        AppendChamberBox(opaqueVerts, opaqueIndices, 32.0f, false, 0.4f, 4.0f);
        AppendChamberBox(opaqueVerts, opaqueIndices, 64.0f, false, 0.4f, 4.0f);
        AppendChamberBox(opaqueVerts, opaqueIndices, -12.2f, true, 2.8f, 4.0f);
        AppendChamberBox(opaqueVerts, opaqueIndices, 96.0f, false, 1.8f, 4.0f);
        const float bridgeMin[3] = { 94.0f, -4.5f, 1.15f };
        const float bridgeMax[3] = { 98.0f,  4.5f, 1.50f };
        AppendSolidBox(opaqueVerts, opaqueIndices, bridgeMin, bridgeMax, 4.0f);
        AppendCornerChamberGeometry(opaqueVerts, opaqueIndices);
        AppendRadialChamberGeometry(opaqueVerts, opaqueIndices);
        AppendSubmergedCorridorChamberGeometry(opaqueVerts, opaqueIndices);

        if (!UploadMesh(1u, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, opaqueVerts, opaqueIndices, m_stoneMat))
        {
            return false;
        }

        // Split cave water into three separate touching coplanar BSP-style brushes across 2 m coordinates.
        const float caveSplits[3][2] = { { -4.5f, -1.5f }, { -1.5f, 1.5f }, { 1.5f, 4.5f } };
        for (uint32_t s = 0u; s < 3u; s++)
        {
            const LiquidSheetRect splitRect = { caveSplits[s][0], -4.5f, caveSplits[s][1], 4.5f, 0.0f, 8u };
            if (!UploadLiquidSurface(20u + s, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
                                     splitRect, m_waterMat))
            {
                return false;
            }
        }

        struct LiquidPoolSpec
        {
            uint32_t geomId;
            QrGeometryPassThroughType passType;
            LiquidSheetRect rect;
            QrMaterial mat;
        };
        const LiquidPoolSpec poolSpecs[] = {
            { 3u, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, {  27.0f, -4.5f,  37.0f, 4.5f, 0.0f, 24u }, m_waterMat },
            { 4u, QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT,  {  59.0f, -4.5f,  69.0f, 4.5f, 0.0f, 16u }, m_acidMat  },
            { 5u, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, {  91.0f, -4.5f, 101.0f, 4.5f, 0.0f, 20u }, m_waterMat },
            { 6u, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, { 123.5f, -4.5f, 132.5f, 4.5f, 0.0f, 16u }, m_waterMat },
            { 7u, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, { 156.2f, -4.4f, 175.8f, 4.4f, 0.0f, 32u }, m_waterMat },
        };
        for (const LiquidPoolSpec &spec : poolSpecs)
        {
            if (!UploadLiquidSurface(spec.geomId, spec.passType, spec.rect, spec.mat))
            {
                return false;
            }
        }

        if (!Check(qrSubmitStaticGeometries(m_instance), "submit static"))
        {
            return false;
        }

        const uint8_t skyVisBit = 1u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1u;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        return Check(qrUploadClusterSkyVisibility(m_instance, &skyVis), "upload sky vis");
    }

    bool RenderShot(const RenderConfig &cfg, FrameCapture &outCap)
    {
        if (!PumpFrames(cfg, cfg.warmupFrames, nullptr))
        {
            return false;
        }
        return CaptureFrame(cfg, outCap);
    }

    bool StepSplashAndCapture(const RenderConfig &cfg, uint32_t steps, float dt, FrameCapture &outCap)
    {
        RenderConfig stepCfg = cfg;
        const float startTime = cfg.currentTime - float(steps) * dt;
        for (uint32_t s = 0u; s < steps; s++)
        {
            if (s < 3u)
            {
                QrLiquidWaveImpulseInfo imp = {};
                imp.position = { { 32.0f, 0.0f, 0.0f } };
                imp.velocity = { { 0.0f, 0.0f, -3.5f } };
                imp.radius = 1.6f;
                imp.strength = 3.0f;
                imp.medium = QR_PARTICLE_MEDIUM_WATER;
                if (!Check(qrAddLiquidWaveImpulse(m_instance, &imp), "add wave impulse"))
                {
                    return false;
                }
            }
            stepCfg.currentTime = startTime + float(s + 1u) * dt;
            if (!PumpFrames(stepCfg, 1u, nullptr))
            {
                return false;
            }
        }
        return CaptureFrame(cfg, outCap);
    }

private:
    bool CreateMaterials()
    {
        const uint8_t stoneAlbedo[16] = {
            165, 162, 158, 255, 118, 115, 112, 255,
            118, 115, 112, 255, 165, 162, 158, 255,
        };
        const uint8_t waterAlbedo[16] = {
            210, 230, 240, 255, 210, 230, 240, 255,
            210, 230, 240, 255, 210, 230, 240, 255,
        };
        const uint8_t acidAlbedo[16] = {
            160, 230, 90, 255, 160, 230, 90, 255,
            160, 230, 90, 255, 160, 230, 90, 255,
        };

        auto makeMat = [&](const uint8_t pixels[16], QrMaterial &out) {
            QrMaterialCreateInfo m = {};
            m.size = { 2u, 2u };
            m.textures.pDataAlbedoAlpha = pixels;
            m.filter = QR_SAMPLER_FILTER_LINEAR;
            m.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            m.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;
            return Check(qrCreateMaterial(m_instance, &m, &out), "create material");
        };

        return makeMat(stoneAlbedo, m_stoneMat) &&
               makeMat(waterAlbedo, m_waterMat) &&
               makeMat(acidAlbedo, m_acidMat);
    }

    bool UploadMesh(uint64_t uniqueId,
                    QrGeometryPassThroughType passThrough,
                    const std::vector<QrVertex> &verts,
                    const std::vector<uint32_t> &indices,
                    QrMaterial mat)
    {
        QrGeometryUploadInfo g = {};
        g.uniqueID = uniqueId;
        g.flags = QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT;
        g.geomType = QR_GEOMETRY_TYPE_STATIC;
        g.passThroughType = passThrough;
        g.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
        g.vertexCount = uint32_t(verts.size());
        g.pVertices = verts.data();
        g.indexCount = uint32_t(indices.size());
        g.pIndices = indices.data();
        g.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
        g.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
        g.geomMaterial.layerMaterials[0] = mat;
        g.defaultRoughness = 0.78f;
        g.defaultMetallicity = 0.0f;
        g.defaultEmission = 0.0f;
        g.transform = IdentityTransform();
        return Check(qrUploadGeometry(m_instance, &g), "upload mesh");
    }

    bool UploadLights(float radialTorchScale)
    {
        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 100u;
        sun.color = { 6.5f, 6.0f, 5.2f };
        sun.direction = { 0.22f, 0.14f, -0.965f };
        sun.angularDiameterDegrees = 0.54f;

        QrSphericalLightUploadInfo caveTorch = {};
        caveTorch.uniqueID = 101u;
        caveTorch.color = { { 24.0f, 10.5f, 2.4f } };
        caveTorch.position = { -0.8f, 0.2f, 0.85f };
        caveTorch.radius = 0.14f;

        QrSphericalLightUploadInfo acidLamp = {};
        acidLamp.uniqueID = 102u;
        acidLamp.color = { { 26.0f, 26.0f, 26.0f } };
        acidLamp.position = { 64.0f, 0.0f, 1.9f };
        acidLamp.radius = 0.20f;

        QrSphericalLightUploadInfo dryLamp = {};
        dryLamp.uniqueID = 103u;
        dryLamp.color = { { 12.0f, 12.0f, 12.0f } };
        dryLamp.position = { -12.2f, 0.0f, 1.7f };
        dryLamp.radius = 0.025f;

        // Small-radius (0.01 m, matching authored qray.lights.yaml `radius: 0.01` for
        // light_flame_small_yellow) mounted above the dark bridge deck in Chamber 5: verifies
        // physical solid-angle radiometry without LightVolume probe bleeding under the bridge.
        QrSphericalLightUploadInfo bridgeTopTorch = {};
        bridgeTopTorch.uniqueID = 104u;
        bridgeTopTorch.color = { { 28.0f, 18.0f, 8.0f } };
        bridgeTopTorch.position = { 96.0f, 0.0f, 2.25f };
        bridgeTopTorch.radius = 0.01f;

        QrSphericalLightUploadInfo cornerTorch = {};
        cornerTorch.uniqueID = 105u;
        cornerTorch.color = { { 26.0f, 14.0f, 4.0f } };
        cornerTorch.position = { 126.4f, 2.4f, 1.35f };
        cornerTorch.radius = 0.08f;

        // Chamber 7: 3 bright upper-room lights occluded above z = 3.2 m ceiling + 1 generated-style
        // torch (radius = 0.08 m) inside the cavern over the water sheet.
        QrSphericalLightUploadInfo occCeil0 = {};
        occCeil0.uniqueID = 106u;
        occCeil0.color = { { 140.0f, 100.0f, 55.0f } };
        occCeil0.position = { 162.0f, 2.2f, 4.3f };
        occCeil0.radius = 0.15f;

        QrSphericalLightUploadInfo occCeil1 = {};
        occCeil1.uniqueID = 107u;
        occCeil1.color = { { 140.0f, 100.0f, 55.0f } };
        occCeil1.position = { 166.0f, 2.8f, 4.3f };
        occCeil1.radius = 0.15f;

        QrSphericalLightUploadInfo occCeil2 = {};
        occCeil2.uniqueID = 108u;
        occCeil2.color = { { 140.0f, 100.0f, 55.0f } };
        occCeil2.position = { 170.0f, 2.2f, 4.3f };
        occCeil2.radius = 0.15f;

        QrSphericalLightUploadInfo radialTorch = {};
        radialTorch.uniqueID = 109u;
        radialTorch.color = { {
            18.0f * radialTorchScale,
            10.5f * radialTorchScale,
            3.8f * radialTorchScale,
        } };
        radialTorch.position = { 159.5f, 1.8f, 0.92f };
        radialTorch.radius = 0.08f;

        QrSphericalLightUploadInfo corridorLamp = {};
        corridorLamp.uniqueID = 110u;
        corridorLamp.color = { { 30.0f, 34.0f, 38.0f } };
        corridorLamp.position = { 200.0f, 4.2f, 0.2f };
        corridorLamp.radius = 0.16f;

        return Check(qrUploadDirectionalLight(m_instance, &sun), "upload sun") &&
               Check(qrUploadSphericalLight(m_instance, &caveTorch), "upload cave torch") &&
               Check(qrUploadSphericalLight(m_instance, &acidLamp), "upload acid lamp") &&
               Check(qrUploadSphericalLight(m_instance, &dryLamp), "upload dry lamp") &&
               Check(qrUploadSphericalLight(m_instance, &bridgeTopTorch), "upload bridge top torch") &&
               Check(qrUploadSphericalLight(m_instance, &cornerTorch), "upload corner torch") &&
               Check(qrUploadSphericalLight(m_instance, &occCeil0), "upload occ ceil 0") &&
               Check(qrUploadSphericalLight(m_instance, &occCeil1), "upload occ ceil 1") &&
               Check(qrUploadSphericalLight(m_instance, &occCeil2), "upload occ ceil 2") &&
               Check(qrUploadSphericalLight(m_instance, &radialTorch), "upload radial torch") &&
               Check(qrUploadSphericalLight(m_instance, &corridorLamp), "upload corridor lamp");
    }

    bool UploadSpotConeLight()
    {
        QrSpotLightUploadInfo spot = {};
        spot.uniqueID = 111u;
        spot.color = { 42.0f, 40.0f, 36.0f };
        spot.position = { 32.0f, 0.0f, 2.2f };
        spot.direction = { 0.0f, 0.0f, -1.0f };
        spot.radius = 0.05f;
        spot.angleInner = 0.22f;
        spot.angleOuter = 0.28f;
        spot.lightShafts = QR_FALSE;
        return Check(qrUploadSpotLight(m_instance, &spot), "upload spot cone");
    }

    bool PumpFrames(const RenderConfig &cfg, uint32_t count, const QrDrawFrameRenderResolutionParams *pOverrideRes)
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            if (!DrawSingleFrame(cfg, pOverrideRes))
            {
                return false;
            }
        }
        return true;
    }

    bool DrawSingleFrame(const RenderConfig &cfg, const QrDrawFrameRenderResolutionParams *pOverrideRes)
    {
        QrStartFrameInfo start = {};
        start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
        start.maxFrameLatency = 1u;
        start.hasFocus = QR_TRUE;
        if (!Check(qrStartFrame(m_instance, &start), "start frame") ||
            !Check(qrAcquireFrame(m_instance), "acquire frame"))
        {
            return false;
        }
        return SubmitDrawFrame(cfg, pOverrideRes);
    }

    static void FillReflectRefractAndUnderwaterParams(
        const RenderConfig &cfg,
        QrDrawFrameReflectRefractParams &rr,
        QrPostEffectsUnderwaterParams &fxUnderwater)
    {
        rr.maxReflectRefractDepth = 2u;
        rr.typeOfMediaAroundCamera = cfg.cameraMedia;
        rr.indexOfRefractionGlass = 1.52f;
        rr.indexOfRefractionWater = 1.33f;
        rr.waterWaveNormalStrength = cfg.waterWaveStrength;
        rr.waterWaveTextureDerivativesMultiplier = 5.0f;
        rr.waterWaveSpeed = 0.4f;
        rr.waterTextureAreaScale = 1.0f;
        rr.waterColor = { { 0.84f, 0.93f, 0.98f } };
        rr.acidColor = { { 0.48f, 0.86f, 0.14f } };
        rr.glassShadows = QR_TRUE;
        rr.causticsConfigured = QR_TRUE;
        rr.causticsEnabled = cfg.causticsEnabled ? QR_TRUE : QR_FALSE;
        rr.causticsIntensity = cfg.causticsIntensity;
        rr.causticsReflectedIntensity = cfg.causticsReflected;
        rr.causticsScale = 1.0f;
        rr.causticsDispersion = cfg.causticsDispersion;
        rr.causticsMaxDistance = 12.0f;

        fxUnderwater.isActive = cfg.murkEnabled ? QR_TRUE : QR_FALSE;
        fxUnderwater.murkIntensity = cfg.murkIntensity;
        fxUnderwater.murkDensity = cfg.murkDensity;
        fxUnderwater.blurStrength = 0.0f;
        fxUnderwater.particleIntensity = 0.0f;
        fxUnderwater.particleDensity = 0.0f;
        fxUnderwater.murkSoftnessConfigured = QR_TRUE;
        fxUnderwater.murkSoftness = cfg.murkSoftness;
    }

    static void FillIlluminationAndTexturesParams(
        const RenderConfig &cfg,
        QrDrawFrameTexturesParams &tex,
        QrDrawFrameIlluminationParams &illum)
    {
        tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        tex.normalMapStrength = 1.0f;
        tex.emissionMapBoost = 1.0f;
        tex.emissionMaxScreenColor = 4.0f;
        for (float &s : tex.lightStyleScales)
        {
            s = 1.0f;
        }

        illum.idTech8Configured = QR_TRUE;
        illum.cellWorldSize = 2.0f;
        illum.lightGridEnabled = 1u;
        illum.restirEnabled = 0u;
        illum.neeLightSamples = 1u;
        illum.giBounceRays = 0.0f;
        illum.denoiserEnabled = cfg.denoiserEnabled ? QR_TRUE : QR_FALSE;
        illum.fixedAlbedo = cfg.fixedAlbedo;
        if (cfg.froxelsEnabled)
        {
            illum.lightVolumeEnabled = 1u;
            illum.lightVolumeWeight = 0.25f;
            illum.lightVolumeRays = 16u;
            illum.radianceCacheEnabled = 1u;
            illum.radianceCacheCellSize = 0.25f;
            illum.radianceCacheLodDistance = 25.6f;
            illum.radianceCacheAge = 30.0f;
            illum.radianceCacheSplitEnabled = 1u;
            illum.transparencyFroxelEnabled = 1u;
            illum.transparencyFroxelQuality = 1u;
            illum.transparencyFroxelBlend = 1.0f;
        }
    }

    bool SubmitDrawFrame(const RenderConfig &cfg, const QrDrawFrameRenderResolutionParams *pOverrideRes)
    {
        QrDrawFrameRenderResolutionParams res = {};
        if (pOverrideRes != nullptr)
        {
            res = *pOverrideRes;
        }
        else
        {
            res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
            res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
            res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
            res.customRenderSize = { kWidth, kHeight };
        }

        const float skyScale = (cfg.disableLights || cfg.spotConeOnly) ? 0.0f : 1.0f;
        QrDrawFrameSkyParams sky = {};
        sky.skyType = QR_SKY_TYPE_COLOR;
        sky.skyColorDefault = { 0.10f * skyScale, 0.14f * skyScale, 0.22f * skyScale };
        sky.skyColorMultiplier = skyScale;
        sky.skyColorSaturation = 1.0f;
        sky.sunDiscColor = { skyScale, 0.95f * skyScale, 0.85f * skyScale };
        sky.sunDiscSize = 0.5f;
        sky.skyLightMultiplier = skyScale;
        sky.skyNee = cfg.disableLights ? QR_FALSE : QR_TRUE;

        QrDrawFrameReflectRefractParams rr = {};
        QrPostEffectsUnderwaterParams fxUnderwater = {};
        FillReflectRefractAndUnderwaterParams(cfg, rr, fxUnderwater);

        QrDrawFrameBloomParams legacyBloom = {};
        legacyBloom.bloomIntensity = 0.0f;
        QrPostEffectsBloomParams fxBloom = {};
        fxBloom.isActive = QR_FALSE;
        QrDrawFramePostEffectsParams postFx = {};
        postFx.pBloom = &fxBloom;
        postFx.pUnderwater = &fxUnderwater;

        QrDrawFrameTonemappingParams tm = {};
        tm.minLogLuminance = -8.0f;
        tm.maxLogLuminance = 4.0f;
        tm.luminanceWhitePoint = 1.0f;
        tm.tonemapPower = 1.0f;
        tm.chromaPreservation = 0.8f;
        tm.exposureSpeedUp = 1.0f;
        tm.exposureSpeedDown = 1.0f;
        tm.exposureLowPercentile = 0.0f;
        tm.exposureHighPercentile = 100.0f;
        tm.minAdaptedLuminance = 0.18f;
        tm.maxAdaptedLuminance = 0.18f;

        QrDrawFrameTexturesParams tex = {};
        QrDrawFrameIlluminationParams illum = {};
        FillIlluminationAndTexturesParams(cfg, tex, illum);

        QrDrawFrameInfo draw = {};
        LookAtRhZUp(cfg.eye, cfg.target, draw.view);
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.04719755f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 200.0f;
        draw.rayLength = 200.0f;
        draw.rayCullMaskWorld = cfg.froxelsEnabled
            ? QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT
            : (QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT);
        draw.currentTime = cfg.currentTime;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.forceAntiFirefly = QR_TRUE;
        draw.pRenderResolutionParams = &res;
        draw.pSkyParams = &sky;
        draw.pBloomParams = &legacyBloom;
        draw.pReflectRefractParams = &rr;
        draw.pTonemappingParams = &tm;
        draw.pTexturesParams = &tex;
        draw.pIlluminationParams = &illum;
        draw.postEffectParams = postFx;

        if (cfg.spotConeOnly)
        {
            if (!UploadSpotConeLight())
            {
                return false;
            }
        }
        else if (!cfg.disableLights && !UploadLights(cfg.radialTorchScale))
        {
            return false;
        }

        return Check(qrDrawFrame(m_instance, &draw), "draw frame");
    }

    bool CaptureFrame(const RenderConfig &cfg, FrameCapture &outCap)
    {
        uint32_t w = 0u;
        uint32_t h = 0u;
        uint32_t rowPitch = 0u;
        uint64_t bufSize = 0u;
        uint64_t requestId = 0u;
        bool requested = false;
        std::vector<uint8_t> *dstBuf = nullptr;

        for (uint32_t iter = 0u; iter < 16u; iter++)
        {
            QrStartFrameInfo start = {};
            start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
            start.maxFrameLatency = 1u;
            start.hasFocus = QR_TRUE;
            if (!Check(qrStartFrame(m_instance, &start), "start frame (cap)") ||
                !Check(qrAcquireFrame(m_instance), "acquire frame (cap)"))
            {
                return false;
            }

            if (dstBuf == nullptr)
            {
                if (!Check(qrGetFrameReadbackRequirements(m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
                                                          QR_TRUE, &w, &h, &rowPitch, &bufSize),
                           "readback reqs"))
                {
                    return false;
                }
                m_readbackBuffers.push_back(std::make_unique<std::vector<uint8_t>>(size_t(bufSize)));
                dstBuf = m_readbackBuffers.back().get();
                outCap.width = w;
                outCap.height = h;
                outCap.rowPitch = rowPitch;
            }

            if (!requested)
            {
                QrFrameReadbackInfo rb = {};
                rb.width = outCap.width;
                rb.height = outCap.height;
                rb.rowPitch = outCap.rowPitch;
                rb.bufferSize = uint64_t(dstBuf->size());
                rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
                rb.includeUi = QR_TRUE;
                rb.pDst = dstBuf->data();
                rb.frameId = QR_FRAME_ID_LATEST;

                const QrResult rr = qrRequestFrameReadback(m_instance, &rb, &requestId);
                if (rr == QR_SUCCESS)
                {
                    requested = true;
                }
                else if (rr != QR_READBACK_BUSY)
                {
                    return Check(rr, "request readback");
                }
            }

            QrDrawFrameRenderResolutionParams res = {};
            res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
            res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
            res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
            res.customRenderSize = { outCap.width, outCap.height };
            if (!SubmitDrawFrame(cfg, &res))
            {
                return false;
            }

            QrBool32 done = QR_FALSE;
            if (requested && Check(qrGetFrameReadbackStatus(m_instance, requestId, &done), "readback status") && done)
            {
                outCap.pixels = *dstBuf;
                return true;
            }
        }

        std::fprintf(stderr, "FAIL: timed out waiting for frame readback\n");
        return false;
    }

    qray::test::ScopedVulkanValidationConfig m_validation{ "water_caustics" };
    std::string m_shaderDir;
    TestWindow &m_window;
    QrInstance m_instance = nullptr;
    QrMaterial m_stoneMat = QR_NO_MATERIAL;
    QrMaterial m_waterMat = QR_NO_MATERIAL;
    QrMaterial m_acidMat = QR_NO_MATERIAL;
    std::atomic<uint32_t> m_validationErrors{ 0u };
    std::vector<std::unique_ptr<std::vector<uint8_t>>> m_readbackBuffers;
};

RenderConfig CaveConfig(float t, bool enabled, bool grey = false)
{
    RenderConfig c;
    c.eye[0] = -4.2f; c.eye[1] = -3.9f; c.eye[2] = 0.95f;
    c.target[0] = 0.8f; c.target[1] = 1.2f; c.target[2] = 1.95f;
    c.currentTime = t;
    c.causticsEnabled = enabled;
    c.causticsIntensity = 1.25f;
    c.causticsReflected = 1.35f;
    c.fixedAlbedo = grey ? 0.45f : 0.0f;
    return c;
}

RenderConfig SunUnderwaterConfig(float t, bool enabled, float dispersion = 1.0f,
                                 bool denoiser = true, bool grey = false)
{
    RenderConfig c;
    c.eye[0] = 27.6f; c.eye[1] = -3.4f; c.eye[2] = 2.15f;
    c.target[0] = 32.0f; c.target[1] = 0.4f; c.target[2] = -1.55f;
    c.currentTime = t;
    c.causticsEnabled = enabled;
    c.causticsIntensity = 1.2f;
    c.causticsDispersion = dispersion;
    c.denoiserEnabled = denoiser;
    c.fixedAlbedo = grey ? 0.45f : 0.0f;
    return c;
}

RenderConfig AcidConfig(float t, bool enabled)
{
    RenderConfig c;
    c.eye[0] = 59.8f; c.eye[1] = -3.4f; c.eye[2] = 2.05f;
    c.target[0] = 64.0f; c.target[1] = 0.2f; c.target[2] = -1.55f;
    c.currentTime = t;
    c.causticsEnabled = enabled;
    c.causticsIntensity = 1.25f;
    return c;
}

RenderConfig DryRoomConfig(float t, bool enabled)
{
    RenderConfig c;
    c.eye[0] = -15.8f; c.eye[1] = -3.4f; c.eye[2] = 1.05f;
    c.target[0] = -8.5f; c.target[1] = 0.5f; c.target[2] = 0.4f;
    c.currentTime = t;
    c.causticsEnabled = enabled;
    c.causticsIntensity = 2.0f;
    c.causticsReflected = 2.0f;
    c.warmupFrames = 4u;
    return c;
}

bool VerifyCaveAndGrey(WaterCausticsSmokeApp &app)
{
    FrameCapture caveOff, caveOn0, caveOn1, greyOff, greyOn0, greyOn1;
    if (!app.RenderShot(CaveConfig(1.0f, false), caveOff) ||
        !app.RenderShot(CaveConfig(1.0f, true), caveOn0) ||
        !app.RenderShot(CaveConfig(2.3f, true), caveOn1) ||
        !app.RenderShot(CaveConfig(1.0f, false, true), greyOff) ||
        !app.RenderShot(CaveConfig(1.0f, true, true), greyOn0) ||
        !app.RenderShot(CaveConfig(2.3f, true, true), greyOn1))
    {
        return false;
    }

    DumpPngIfRequested("cave_off", caveOff);
    DumpPngIfRequested("cave_on_t0", caveOn0);
    DumpPngIfRequested("cave_on_t1", caveOn1);
    DumpPngIfRequested("cave_grey_t0", greyOn0);
    DumpPngIfRequested("cave_grey_t1", greyOn1);

    const RoiMetrics mOff = MeasureRoi(caveOff, 0.10f, 0.15f, 0.90f, 0.68f);
    const RoiMetrics mOn = MeasureRoi(caveOn0, 0.10f, 0.15f, 0.90f, 0.68f);
    const DiffMetrics anim = MeasureDiff(caveOn0, caveOn1, 0.10f, 0.15f, 0.90f, 0.68f);
    const RoiMetrics gOff = MeasureRoi(greyOff, 0.10f, 0.15f, 0.90f, 0.68f);
    const RoiMetrics gOn = MeasureRoi(greyOn0, 0.10f, 0.15f, 0.90f, 0.68f);
    const DiffMetrics gAnim = MeasureDiff(greyOn0, greyOn1, 0.10f, 0.15f, 0.90f, 0.68f);

    std::printf("Cave vault: offLum=%.4f onLum=%.4f offGrad=%.4f onGrad=%.4f anim=%.4f greyDelta=%.4f\n",
                mOff.meanLum, mOn.meanLum, mOff.gradLum, mOn.gradLum, anim.meanAbs, gOn.meanLum - gOff.meanLum);

    if (mOn.meanLum <= mOff.meanLum + 0.003f || mOn.gradLum <= mOff.gradLum + 0.002f ||
        anim.meanAbs <= 0.003f || mOn.meanR <= mOn.meanB ||
        gOn.meanLum <= gOff.meanLum + 0.003f || gAnim.meanAbs <= 0.003f)
    {
        std::fprintf(stderr, "FAIL: cave reflected caustics assertion failed\n");
        return false;
    }
    return true;
}

struct ShotCaptureSpec
{
    const char *dumpName = nullptr;
    RenderConfig cfg;
    FrameCapture *out = nullptr;
};

bool RenderShotBatch(WaterCausticsSmokeApp &app, const ShotCaptureSpec *specs, size_t count)
{
    for (size_t i = 0u; i < count; i++)
    {
        if (!app.RenderShot(specs[i].cfg, *specs[i].out))
        {
            return false;
        }
        if (specs[i].dumpName != nullptr)
        {
            DumpPngIfRequested(specs[i].dumpName, *specs[i].out);
        }
    }
    return true;
}

struct SunlitCaptures
{
    FrameCapture off;
    FrameCapture on0;
    FrameCapture on1;
    FrameCapture noDisp;
    FrameCapture disp;
    FrameCapture unfOff;
    FrameCapture unfOn;
    FrameCapture greyOff;
    FrameCapture greyOn0;
    FrameCapture greyOn1;
};

bool CheckSunlitCaptures(const SunlitCaptures &c)
{
    const RoiMetrics sOff = MeasureRoi(c.off, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics sOn = MeasureRoi(c.on0, 0.20f, 0.30f, 0.80f, 0.85f);
    const DiffMetrics sAnim = MeasureDiff(c.on0, c.on1, 0.20f, 0.30f, 0.80f, 0.85f);
    const float spread0 = MeasureChromaSpread(c.noDisp, 0.20f, 0.30f, 0.80f, 0.85f);
    const float spread1 = MeasureChromaSpread(c.disp, 0.20f, 0.30f, 0.80f, 0.85f);
    const DiffMetrics dispDiff = MeasureDiff(c.disp, c.noDisp, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics uOff = MeasureRoi(c.unfOff, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics uOn = MeasureRoi(c.unfOn, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics sgOff = MeasureRoi(c.greyOff, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics sgOn = MeasureRoi(c.greyOn0, 0.20f, 0.30f, 0.80f, 0.85f);
    const DiffMetrics sgAnim = MeasureDiff(c.greyOn0, c.greyOn1, 0.20f, 0.30f, 0.80f, 0.85f);

    std::printf("Sun underwater: offLum=%.4f onLum=%.4f grad=%.4f anim=%.4f dispDiff=%.4f spread=(%.4f->%.4f) unf=(%.4f->%.4f)\n",
                sOff.meanLum, sOn.meanLum, sOn.gradLum, sAnim.meanAbs, dispDiff.meanAbs,
                spread0, spread1, uOff.meanLum, uOn.meanLum);

    if (sOn.meanLum <= sOff.meanLum + 0.008f || sOn.gradLum <= sOff.gradLum + 0.004f ||
        sAnim.meanAbs <= 0.004f || dispDiff.meanAbs <= 0.002f ||
        uOn.meanLum <= uOff.meanLum + 0.006f ||
        sgOn.meanLum <= sgOff.meanLum + 0.006f || sgAnim.meanAbs <= 0.004f)
    {
        std::fprintf(stderr, "FAIL: sunlit underwater caustics assertion failed\n");
        return false;
    }
    return true;
}

bool VerifySunlitUnderwater(WaterCausticsSmokeApp &app)
{
    SunlitCaptures cap;
    const ShotCaptureSpec specs[] = {
        { "sun_underwater_off", SunUnderwaterConfig(1.0f, false), &cap.off },
        { "sun_underwater_on_t0", SunUnderwaterConfig(1.0f, true, 1.0f), &cap.on0 },
        { "sun_underwater_on_t1", SunUnderwaterConfig(2.3f, true, 1.0f), &cap.on1 },
        { nullptr, SunUnderwaterConfig(1.0f, true, 0.0f), &cap.noDisp },
        { nullptr, SunUnderwaterConfig(1.0f, true, 1.8f), &cap.disp },
        { nullptr, SunUnderwaterConfig(1.0f, false, 1.0f, false), &cap.unfOff },
        { nullptr, SunUnderwaterConfig(1.0f, true, 1.0f, false), &cap.unfOn },
        { nullptr, SunUnderwaterConfig(1.0f, false, 1.0f, true, true), &cap.greyOff },
        { "sun_underwater_grey_t0", SunUnderwaterConfig(1.0f, true, 1.0f, true, true), &cap.greyOn0 },
        { "sun_underwater_grey_t1", SunUnderwaterConfig(2.3f, true, 1.0f, true, true), &cap.greyOn1 },
    };
    return RenderShotBatch(app, specs, sizeof(specs) / sizeof(specs[0])) && CheckSunlitCaptures(cap);
}

bool VerifyAcidAndDry(WaterCausticsSmokeApp &app)
{
    FrameCapture acidOff, acidOn, dryOff, dryOn;
    const ShotCaptureSpec specs[] = {
        { nullptr, AcidConfig(1.0f, false), &acidOff },
        { "acid_on", AcidConfig(1.0f, true), &acidOn },
        { "dry_room_off", DryRoomConfig(1.0f, false), &dryOff },
        { "dry_room_on", DryRoomConfig(1.0f, true), &dryOn },
    };
    if (!RenderShotBatch(app, specs, sizeof(specs) / sizeof(specs[0])))
    {
        return false;
    }

    const DiffMetrics acidDelta = MeasureDiff(acidOn, acidOff, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics dOffM = MeasureRoi(dryOff, 0.05f, 0.05f, 0.95f, 0.95f);
    const RoiMetrics dOnM = MeasureRoi(dryOn, 0.05f, 0.05f, 0.95f, 0.95f);
    const DiffMetrics dryDelta = MeasureDiff(dryOn, dryOff, 0.05f, 0.05f, 0.95f, 0.95f);

    std::printf("Acid delta: dR=%.4f dG=%.4f dB=%.4f | Dry leak: mean=%.5f max=%.5f dLum=%.5f dGrad=%.5f\n",
                acidDelta.dR, acidDelta.dG, acidDelta.dB, dryDelta.meanAbs, dryDelta.maxAbs,
                dOnM.meanLum - dOffM.meanLum, dOnM.gradLum - dOffM.gradLum);

    if (acidDelta.dG <= 0.005f || acidDelta.dG <= acidDelta.dR || acidDelta.dG <= acidDelta.dB)
    {
        std::fprintf(stderr, "FAIL: acid green-tint caustics assertion failed\n");
        return false;
    }
    if (dryDelta.meanAbs > 0.0025f ||
        std::fabs(dOnM.meanLum - dOffM.meanLum) > 0.0025f ||
        (dOnM.gradLum - dOffM.gradLum) > 0.0015f)
    {
        std::fprintf(stderr, "FAIL: dry walled room leaked caustics\n");
        return false;
    }
    return true;
}

bool VerifyOccludedAndFrustumTransitions(WaterCausticsSmokeApp &app)
{
    // Populate all 3 ring-buffer slots with active full-screen caustics first.
    RenderConfig wetWarmup = SunUnderwaterConfig(1.2f, true, 1.0f, true, true);
    wetWarmup.warmupFrames = 4u;
    FrameCapture dummyWet;
    if (!app.RenderShot(wetWarmup, dummyWet))
    {
        return false;
    }

    // Reference dry grey wall with caustics disabled vs immediate transition after active caustics
    // (pool at x in [-4.5, 4.5] sits 3.2 m behind the x = -7.7 opaque wall inside the frustum).
    RenderConfig dryGreyOn = DryRoomConfig(1.4f, true);
    dryGreyOn.fixedAlbedo = 0.45f;
    dryGreyOn.warmupFrames = 3u;
    RenderConfig dryGreyOff = dryGreyOn;
    dryGreyOff.causticsEnabled = false;

    // Look -X away from all pools (exercises CPU frustum-cull skip), then back at the wall-occluded pool.
    RenderConfig awayGreyOn = dryGreyOn;
    awayGreyOn.eye[0] = -9.0f; awayGreyOn.eye[1] = 0.0f; awayGreyOn.eye[2] = 1.05f;
    awayGreyOn.target[0] = -16.5f; awayGreyOn.target[1] = 0.0f; awayGreyOn.target[2] = 1.05f;

    FrameCapture dryOnCap, awayCap, dryAfterAwayCap, dryOffCap;
    const ShotCaptureSpec specs[] = {
        { nullptr, dryGreyOn, &dryOnCap },
        { nullptr, awayGreyOn, &awayCap },
        { nullptr, dryGreyOn, &dryAfterAwayCap },
        { nullptr, dryGreyOff, &dryOffCap },
    };
    if (!RenderShotBatch(app, specs, sizeof(specs) / sizeof(specs[0])))
    {
        return false;
    }

    const RoiMetrics rOff = MeasureRoi(dryOffCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const RoiMetrics rOn0 = MeasureRoi(dryOnCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const RoiMetrics rOn1 = MeasureRoi(dryAfterAwayCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const DiffMetrics d0 = MeasureDiff(dryOnCap, dryOffCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const DiffMetrics d1 = MeasureDiff(dryAfterAwayCap, dryOffCap, 0.05f, 0.05f, 0.95f, 0.95f);
    std::printf("Occluded/frustum grey transitions: wet->dry(mean=%.5f dLum=%.5f) away->dry(mean=%.5f dLum=%.5f)\n",
                d0.meanAbs, rOn0.meanLum - rOff.meanLum, d1.meanAbs, rOn1.meanLum - rOff.meanLum);
    if (d0.meanAbs > 0.0025f || d1.meanAbs > 0.0025f ||
        std::fabs(rOn0.meanLum - rOff.meanLum) > 0.0025f ||
        std::fabs(rOn1.meanLum - rOff.meanLum) > 0.0025f ||
        (rOn0.gradLum - rOff.gradLum) > 0.0015f ||
        (rOn1.gradLum - rOff.gradLum) > 0.0015f)
    {
        std::fprintf(stderr, "FAIL: stale caustics or wall leak during wet/occluded/frustum transitions\n");
        return false;
    }
    return true;
}

bool VerifySunlitAcidAndDry(WaterCausticsSmokeApp &app)
{
    return VerifySunlitUnderwater(app) &&
           VerifyAcidAndDry(app) &&
           VerifyOccludedAndFrustumTransitions(app);
}

bool VerifyWaveModulation(const std::string &shaderDir, TestWindow &win, uint32_t &outValidationErrors)
{
    FrameCapture calmCap, splashCap;
    {
        WaterCausticsSmokeApp calmApp(shaderDir, win);
        if (!calmApp.Init() || !calmApp.UploadWorldScene() ||
            !calmApp.RenderShot(SunUnderwaterConfig(1.50f, true), calmCap))
        {
            return false;
        }
        outValidationErrors += calmApp.ValidationErrors();
    }
    {
        WaterCausticsSmokeApp splashApp(shaderDir, win);
        if (!splashApp.Init() || !splashApp.UploadWorldScene() ||
            !splashApp.StepSplashAndCapture(SunUnderwaterConfig(1.50f, true), 12u, 0.016f, splashCap))
        {
            return false;
        }
        outValidationErrors += splashApp.ValidationErrors();
    }

    DumpPngIfRequested("sun_splash", splashCap);
    const DiffMetrics waveDiff = MeasureDiff(splashCap, calmCap, 0.25f, 0.35f, 0.75f, 0.80f);
    std::printf("Wave splash modulation: meanAbs=%.4f maxAbs=%.4f\n",
                waveDiff.meanAbs, waveDiff.maxAbs);
    if (waveDiff.meanAbs <= 0.002f)
    {
        std::fprintf(stderr, "FAIL: dynamic wave impulse did not perturb caustics\n");
        return false;
    }
    return true;
}

bool VerifyNearWaterlineRamp(WaterCausticsSmokeApp &app)
{
    // 1. Near-waterline focus ramp on vertical stone wall (grey mode isolates pure caustic lighting).
    RenderConfig wallOff = CaveConfig(1.0f, false, true);
    wallOff.eye[0] = 1.6f; wallOff.eye[1] = 0.0f; wallOff.eye[2] = 0.72f;
    wallOff.target[0] = 5.5f; wallOff.target[1] = 0.0f; wallOff.target[2] = 0.72f;
    RenderConfig wallOn = wallOff;
    wallOn.causticsEnabled = true;
    wallOn.causticsIntensity = 1.4f;
    wallOn.causticsReflected = 1.5f;

    FrameCapture wOffCap, wOnCap;
    const ShotCaptureSpec specs[] = {
        { nullptr, wallOff, &wOffCap },
        { "wall_waterline_grey_on", wallOn, &wOnCap },
    };
    if (!RenderShotBatch(app, specs, 2u))
    {
        return false;
    }

    // Upper half of wall is focal zone (z ~ 0.8..1.8 m); lower band near y=0.63..0.69 is right above z=0 waterline.
    const RoiMetrics focalOff = MeasureRoi(wOffCap, 0.25f, 0.14f, 0.75f, 0.44f);
    const RoiMetrics focalOn  = MeasureRoi(wOnCap,  0.25f, 0.14f, 0.75f, 0.44f);
    const RoiMetrics edgeOff  = MeasureRoi(wOffCap, 0.25f, 0.62f, 0.75f, 0.68f);
    const RoiMetrics edgeOn   = MeasureRoi(wOnCap,  0.25f, 0.62f, 0.75f, 0.68f);
    const float focalGradDelta = focalOn.gradLum - focalOff.gradLum;
    const float edgeGradDelta  = edgeOn.gradLum - edgeOff.gradLum;
    std::printf("Waterline ramp: focalGradDelta=%.5f edgeGradDelta=%.5f\n", focalGradDelta, edgeGradDelta);
    if (edgeGradDelta > focalGradDelta + 0.0015f)
    {
        std::fprintf(stderr, "FAIL: near-waterline caustics sharper/more squashed than focal zone\n");
        return false;
    }
    return true;
}

bool VerifyWaveNormalLockstep(WaterCausticsSmokeApp &app)
{
    // 2. Real wave-normal lockstep: zeroing waterWaveStrength collapses underwater caustic pattern contrast.
    RenderConfig flatWave = SunUnderwaterConfig(1.0f, true, 0.0f, true, true);
    flatWave.waterWaveStrength = 0.0f;
    RenderConfig liveWave = SunUnderwaterConfig(1.0f, true, 0.0f, true, true);
    liveWave.waterWaveStrength = 1.25f;
    FrameCapture flatCap, liveCap;
    if (!app.RenderShot(flatWave, flatCap) || !app.RenderShot(liveWave, liveCap))
    {
        return false;
    }
    const RoiMetrics mFlat = MeasureRoi(flatCap, 0.20f, 0.30f, 0.80f, 0.85f);
    const RoiMetrics mLive = MeasureRoi(liveCap, 0.20f, 0.30f, 0.80f, 0.85f);
    std::printf("Wave normal sync: flatGrad=%.5f liveGrad=%.5f\n", mFlat.gradLum, mLive.gradLum);
    if (mLive.gradLum <= mFlat.gradLum + 0.0015f)
    {
        std::fprintf(stderr, "FAIL: caustics did not respond to WaterNormal_n wave strength\n");
        return false;
    }
    return true;
}

bool VerifyBridgeUndersideFresnel(WaterCausticsSmokeApp &app)
{
    // 3. Shadowed bridge underside over sunlit pool: subdued dielectric Fresnel + 0 reflected RGB dispersion.
    RenderConfig brOff;
    brOff.eye[0] = 95.8f; brOff.eye[1] = -2.2f; brOff.eye[2] = 0.42f;
    brOff.target[0] = 96.0f; brOff.target[1] = 0.8f; brOff.target[2] = 1.15f;
    brOff.currentTime = 1.0f;
    brOff.causticsEnabled = false;
    brOff.warmupFrames = 3u;
    RenderConfig brDisp0 = brOff;
    brDisp0.causticsEnabled = true;
    brDisp0.causticsDispersion = 0.0f;
    RenderConfig brDisp18 = brDisp0;
    brDisp18.causticsDispersion = 1.8f;

    FrameCapture bOffCap, bD0Cap, bD18Cap;
    const ShotCaptureSpec specs[] = {
        { "bridge_underside_off", brOff, &bOffCap },
        { nullptr, brDisp0, &bD0Cap },
        { "bridge_underside_on", brDisp18, &bD18Cap },
    };
    if (!RenderShotBatch(app, specs, 3u))
    {
        return false;
    }

    const RoiMetrics bOffM = MeasureRoi(bOffCap, 0.25f, 0.15f, 0.75f, 0.55f);
    const RoiMetrics bOnM  = MeasureRoi(bD18Cap, 0.25f, 0.15f, 0.75f, 0.55f);
    const DiffMetrics reflDispDiff = MeasureDiff(bD18Cap, bD0Cap, 0.25f, 0.15f, 0.75f, 0.55f);
    const float bridgeDeltaLum = bOnM.meanLum - bOffM.meanLum;
    std::printf("Dark bridge underside: offLum=%.4f onLum=%.4f delta=%.4f reflDispDiff=%.5f\n",
                bOffM.meanLum, bOnM.meanLum, bridgeDeltaLum, reflDispDiff.meanAbs);
    if (bridgeDeltaLum > 0.065f)
    {
        std::fprintf(stderr, "FAIL: dark bridge underside over-brightened like a disco ball\n");
        return false;
    }
    if (reflDispDiff.meanAbs > 0.0015f)
    {
        std::fprintf(stderr, "FAIL: above-water reflected caustics exhibited unphysical RGB dispersion\n");
        return false;
    }
    return true;
}

bool VerifyConvexCornerWrap(WaterCausticsSmokeApp &app)
{
    // 4. Convex 42 deg corner wrap + sconce penumbra continuity (Chamber 6, isolated grey mode).
    RenderConfig cOff = CaveConfig(1.0f, false, true);
    cOff.eye[0] = 127.2f; cOff.eye[1] = -2.8f; cOff.eye[2] = 1.25f;
    cOff.target[0] = 130.6f; cOff.target[1] = 1.3f; cOff.target[2] = 1.15f;
    cOff.warmupFrames = 3u;
    RenderConfig cOn = cOff;
    cOn.causticsEnabled = true;
    cOn.causticsIntensity = 1.4f;
    cOn.causticsReflected = 1.5f;

    FrameCapture cOffCap, cOnCap;
    const ShotCaptureSpec specs[] = {
        { nullptr, cOff, &cOffCap },
        { "corner_wrap_grey_on", cOn, &cOnCap },
    };
    if (!RenderShotBatch(app, specs, 2u))
    {
        return false;
    }

    const RoiMetrics leftOff  = MeasureRoi(cOffCap, 0.18f, 0.25f, 0.44f, 0.65f);
    const RoiMetrics leftOn   = MeasureRoi(cOnCap,  0.18f, 0.25f, 0.44f, 0.65f);
    const RoiMetrics rightOff = MeasureRoi(cOffCap, 0.56f, 0.25f, 0.80f, 0.65f);
    const RoiMetrics rightOn  = MeasureRoi(cOnCap,  0.56f, 0.25f, 0.80f, 0.65f);
    const float leftDelta  = leftOn.meanLum - leftOff.meanLum;
    const float rightDelta = rightOn.meanLum - rightOff.meanLum;
    std::printf("Convex corner wrap: leftDelta=%.4f rightDelta=%.4f\n", leftDelta, rightDelta);
    if (leftDelta <= 0.003f || rightDelta <= 0.0015f)
    {
        std::fprintf(stderr, "FAIL: reflected caustics cut off across 42 deg convex wall corner\n");
        return false;
    }
    return true;
}

bool VerifyWaterlineBridgeAndWaveSync(WaterCausticsSmokeApp &app)
{
    return VerifyNearWaterlineRamp(app) &&
           VerifyWaveNormalLockstep(app) &&
           VerifyBridgeUndersideFresnel(app) &&
           VerifyConvexCornerWrap(app);
}

constexpr int kRadialBands = 8;

struct RadialBandProfile
{
    float bands[kRadialBands] = {};
    float mean = 0.0f;
};

bool CaptureRadialPowerProfile(WaterCausticsSmokeApp &app,
                               const RenderConfig &base,
                               float torchScale,
                               const char *dumpName,
                               RadialBandProfile &out)
{
    RenderConfig offCfg = base;
    offCfg.radialTorchScale = torchScale;
    RenderConfig onCfg = offCfg;
    onCfg.causticsEnabled = true;

    FrameCapture offCap, onCap;
    if (!app.RenderShot(offCfg, offCap) || !app.RenderShot(onCfg, onCap))
    {
        return false;
    }
    DumpPngIfRequested(dumpName, onCap);

    const float span = (0.92f - 0.08f) / float(kRadialBands);
    out.mean = 0.0f;
    for (int b = 0; b < kRadialBands; b++)
    {
        const float bx0 = 0.08f + float(b) * span;
        const float bx1 = bx0 + span;
        out.bands[b] = MeasureRoi(onCap, bx0, 0.22f, bx1, 0.60f).meanLum -
                       MeasureRoi(offCap, bx0, 0.22f, bx1, 0.60f).meanLum;
        out.mean += out.bands[b] / float(kRadialBands);
    }
    return true;
}

bool HasRadialCutoffCliff(const RadialBandProfile &profile, const char *label)
{
    for (int b = 0; b + 1 < kRadialBands; b++)
    {
        if (profile.bands[b] > 0.008f && profile.bands[b + 1] <= profile.bands[b] * 0.18f)
        {
            std::fprintf(stderr, "FAIL: sharp radial cutoff cliff detected at %s power band %d -> %d\n",
                         label, b, b + 1);
            return true;
        }
    }
    return false;
}

bool CheckRadialPowerProfiles(const RadialBandProfile &low,
                              const RadialBandProfile &mid,
                              const RadialBandProfile &high)
{
    if (mid.bands[0] <= 0.005f || mid.bands[3] <= 0.0010f)
    {
        std::fprintf(stderr, "FAIL: occluded ceiling lights stole candidate slots or clipped radial wall caustics\n");
        return false;
    }
    if (!(low.mean + 0.001f < mid.mean && mid.mean + 0.002f < high.mean) ||
        !(low.bands[3] < mid.bands[3] && mid.bands[3] < high.bands[3]))
    {
        std::fprintf(stderr, "FAIL: caustics did not respond smoothly/monotonically to light power scaling\n");
        return false;
    }
    if (mid.bands[7] >= mid.bands[0] * 0.35f || high.bands[7] >= high.bands[0] * 0.45f)
    {
        std::fprintf(stderr, "FAIL: radial caustic intensity did not attenuate sufficiently across long wall\n");
        return false;
    }
    if (HasRadialCutoffCliff(mid, "mid") || HasRadialCutoffCliff(high, "high"))
    {
        return false;
    }
    return true;
}

bool VerifyRadialPowerFalloffAndOcclusion(WaterCausticsSmokeApp &app)
{
    RenderConfig base = CaveConfig(1.0f, false, true);
    base.eye[0] = 166.0f; base.eye[1] = -3.3f; base.eye[2] = 1.25f;
    base.target[0] = 166.0f; base.target[1] = 4.5f; base.target[2] = 1.25f;
    base.causticsIntensity = 1.35f;
    base.causticsReflected = 1.45f;
    base.warmupFrames = 3u;

    RadialBandProfile low, mid, high;
    if (!CaptureRadialPowerProfile(app, base, 0.30f, "radial_power_low_grey", low) ||
        !CaptureRadialPowerProfile(app, base, 1.20f, "radial_power_mid_grey", mid) ||
        !CaptureRadialPowerProfile(app, base, 3.80f, "radial_power_high_grey", high))
    {
        return false;
    }

    std::printf(
        "Radial power falloff (grey): mean=(%.4f, %.4f, %.4f) | "
        "mid=[%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f] | "
        "high=[%.4f %.4f %.4f %.4f %.4f %.4f %.4f %.4f]\n",
        low.mean, mid.mean, high.mean,
        mid.bands[0], mid.bands[1], mid.bands[2], mid.bands[3],
        mid.bands[4], mid.bands[5], mid.bands[6], mid.bands[7],
        high.bands[0], high.bands[1], high.bands[2], high.bands[3],
        high.bands[4], high.bands[5], high.bands[6], high.bands[7]);

    return CheckRadialPowerProfiles(low, mid, high);
}

RenderConfig MakeSubmergedMurkConfig(float cx, QrMediaType media, bool froxels, bool murk, bool disableLights)
{
    RenderConfig c;
    c.eye[0] = cx - 3.0f;
    c.eye[1] = -3.4f;
    c.eye[2] = -0.75f;
    c.target[0] = cx + 2.5f;
    c.target[1] = 2.5f;
    c.target[2] = -0.75f;
    c.causticsEnabled = false;
    c.cameraMedia = media;
    c.murkEnabled = murk;
    c.murkIntensity = 1.35f;
    c.murkDensity = 1.25f;
    c.disableLights = disableLights;
    c.froxelsEnabled = froxels;
    c.warmupFrames = froxels ? 6u : 2u;
    return c;
}

bool CheckDarkMurkCase(WaterCausticsSmokeApp &app, const char *dumpName, const RenderConfig &cfg, const char *label)
{
    FrameCapture cap;
    const ShotCaptureSpec spec = { dumpName, cfg, &cap };
    if (!RenderShotBatch(app, &spec, 1u))
    {
        return false;
    }
    const RoiMetrics roi = MeasureRoi(cap, 0.05f, 0.05f, 0.95f, 0.95f);
    std::printf("Dark murk (%s): meanLum=%.5f\n", label, roi.meanLum);
    if (roi.meanLum >= 0.005f)
    {
        std::fprintf(stderr, "FAIL: dark murk glowed (%s, meanLum=%.5f)\n", label, roi.meanLum);
        return false;
    }
    return true;
}

bool VerifyDarkNoGlowMurk(const std::string &shaderDir, TestWindow &win, uint32_t &outValidationErrors)
{
    WaterCausticsSmokeApp darkApp(shaderDir, win);
    if (!darkApp.Init() || !darkApp.UploadWorldScene())
    {
        return false;
    }

    RenderConfig darkWater = MakeSubmergedMurkConfig(0.0f, QR_MEDIA_TYPE_WATER, true, true, true);
    darkWater.murkIntensity = 1.5f;
    RenderConfig darkAcid = MakeSubmergedMurkConfig(64.0f, QR_MEDIA_TYPE_ACID, true, true, true);
    darkAcid.murkIntensity = 1.5f;
    RenderConfig darkGrey = darkWater;
    darkGrey.fixedAlbedo = 0.45f;
    RenderConfig darkAboveW = SunUnderwaterConfig(1.0f, false);
    darkAboveW.disableLights = true;
    darkAboveW.froxelsEnabled = true;
    darkAboveW.murkIntensity = 1.5f;
    RenderConfig darkAboveA = AcidConfig(1.0f, false);
    darkAboveA.disableLights = true;
    darkAboveA.froxelsEnabled = true;
    darkAboveA.murkIntensity = 1.5f;

    const bool ok =
        CheckDarkMurkCase(darkApp, "murk_dark_water_submerged", darkWater, "submerged water") &&
        CheckDarkMurkCase(darkApp, "murk_dark_acid_submerged", darkAcid, "submerged acid") &&
        CheckDarkMurkCase(darkApp, "murk_dark_water_grey", darkGrey, "submerged grey") &&
        CheckDarkMurkCase(darkApp, "murk_dark_water_above", darkAboveW, "above water") &&
        CheckDarkMurkCase(darkApp, "murk_dark_acid_above", darkAboveA, "above acid");
    outValidationErrors += darkApp.ValidationErrors();
    return ok;
}

bool CheckLitMurkDeltaFromCaptures(const FrameCapture &capOff, const FrameCapture &capOn,
                                    bool expectAcid, const char *label)
{
    const DiffMetrics d = MeasureDiff(capOn, capOff, 0.25f, 0.35f, 0.75f, 0.85f);
    const RoiMetrics onRoi = MeasureRoi(capOn, 0.25f, 0.35f, 0.75f, 0.85f);
    std::printf("Lit murk (%s): meanAbs=%.4f dR=%.4f dG=%.4f dB=%.4f onRGB=(%.3f,%.3f,%.3f)\n",
                label, d.meanAbs, d.dR, d.dG, d.dB, onRoi.meanR, onRoi.meanG, onRoi.meanB);
    const bool minDelta = d.meanAbs > 0.0035f;
    const bool noBlowout = onRoi.meanLum < 0.85f;
    const bool hueOk = expectAcid
        ? (d.dG > d.dR && onRoi.meanG > onRoi.meanR * 1.4f && onRoi.meanG > onRoi.meanB * 2.0f)
        : (d.dB > d.dR && onRoi.meanB >= onRoi.meanR);
    if (!minDelta || !noBlowout || !hueOk)
    {
        std::fprintf(stderr, "FAIL: lit murk check failed (%s)\n", label);
        return false;
    }
    return true;
}

bool CheckLitMurkDelta(WaterCausticsSmokeApp &app, const char *dumpOff, const char *dumpOn,
                       const RenderConfig &cfgOff, const RenderConfig &cfgOn, bool expectAcid, const char *label)
{
    FrameCapture capOff, capOn;
    const ShotCaptureSpec specs[2] = {
        { dumpOff, cfgOff, &capOff },
        { dumpOn, cfgOn, &capOn },
    };
    return RenderShotBatch(app, specs, 2u) &&
           CheckLitMurkDeltaFromCaptures(capOff, capOn, expectAcid, label);
}

bool VerifySubmergedWaterAndCeilingDepth(WaterCausticsSmokeApp &app)
{
    const RenderConfig offCfg = MakeSubmergedMurkConfig(32.0f, QR_MEDIA_TYPE_WATER, true, false, false);
    const RenderConfig onCfg = MakeSubmergedMurkConfig(32.0f, QR_MEDIA_TYPE_WATER, true, true, false);
    FrameCapture capOff, capOn;
    const ShotCaptureSpec specs[2] = {
        { "murk_sub_water_off", offCfg, &capOff },
        { "murk_sub_water_on", onCfg, &capOn },
    };
    if (!RenderShotBatch(app, specs, 2u) ||
        !CheckLitMurkDeltaFromCaptures(capOff, capOn, false, "submerged water"))
    {
        return false;
    }

    const DiffMetrics ceilDiff = MeasureDiff(capOn, capOff, 0.15f, 0.05f, 0.85f, 0.28f);
    std::printf("Submerged water ceiling fade: meanAbs=%.4f dR=%.4f dG=%.4f dB=%.4f\n",
                ceilDiff.meanAbs, ceilDiff.dR, ceilDiff.dG, ceilDiff.dB);
    if (ceilDiff.meanAbs <= 0.006f)
    {
        std::fprintf(stderr, "FAIL: underwater ceiling did not receive volumetric depth fade\n");
        return false;
    }
    return true;
}

RenderConfig MakeSubmergedCorridorConfig(bool murk, bool disableLights, float fixedAlbedo = 0.0f)
{
    RenderConfig c;
    c.eye[0] = 200.0f;
    c.eye[1] = -6.2f;
    c.eye[2] = -0.5f;
    c.target[0] = 200.0f;
    c.target[1] = 8.0f;
    c.target[2] = -0.5f;
    c.causticsEnabled = false;
    c.cameraMedia = QR_MEDIA_TYPE_WATER;
    c.murkEnabled = murk;
    c.murkIntensity = 1.0f;
    c.murkDensity = 1.0f;
    c.disableLights = disableLights;
    c.froxelsEnabled = true;
    c.fixedAlbedo = fixedAlbedo;
    c.warmupFrames = 6u;
    return c;
}

bool VerifySubmergedCorridorSmoothnessAndVisibility(WaterCausticsSmokeApp &app,
                                                    const std::string &shaderDir,
                                                    TestWindow &win,
                                                    uint32_t &outValidationErrors)
{
    {
        WaterCausticsSmokeApp darkApp(shaderDir, win);
        if (!darkApp.Init() || !darkApp.UploadWorldScene())
        {
            return false;
        }
        const RenderConfig darkCorridor = MakeSubmergedCorridorConfig(true, true);
        const bool darkOk = CheckDarkMurkCase(darkApp, "murk_corridor_dark", darkCorridor, "submerged corridor dark");
        outValidationErrors += darkApp.ValidationErrors();
        if (!darkOk)
        {
            return false;
        }
    }

    const RenderConfig offCfg = MakeSubmergedCorridorConfig(false, false);
    const RenderConfig onCfg = MakeSubmergedCorridorConfig(true, false);
    const RenderConfig greyCfg = MakeSubmergedCorridorConfig(true, false, 0.45f);
    FrameCapture offCap, onCap, greyCap;
    const ShotCaptureSpec specs[3] = {
        { "murk_corridor_off", offCfg, &offCap },
        { "murk_corridor_on", onCfg, &onCap },
        { "murk_corridor_grey", greyCfg, &greyCap },
    };
    if (!RenderShotBatch(app, specs, 3u))
    {
        return false;
    }

    const RoiMetrics pillarOff = MeasureRoi(offCap, 0.04f, 0.35f, 0.20f, 0.78f);
    const RoiMetrics pillarOn = MeasureRoi(onCap, 0.04f, 0.35f, 0.20f, 0.78f);
    const RoiMetrics doorOff = MeasureRoi(offCap, 0.36f, 0.38f, 0.64f, 0.78f);
    const RoiMetrics doorOn = MeasureRoi(onCap, 0.36f, 0.38f, 0.64f, 0.78f);
    const RoiMetrics doorGrey = MeasureRoi(greyCap, 0.36f, 0.38f, 0.64f, 0.78f);
    const DiffMetrics doorDiff = MeasureDiff(onCap, offCap, 0.36f, 0.38f, 0.64f, 0.78f);

    std::printf(
        "Submerged corridor: pillar=(off=%.4f on=%.4f) door=(off=%.4f on=%.4f dB=%.4f dR=%.4f greyGrad=%.5f)\n",
        pillarOff.meanLum, pillarOn.meanLum, doorOff.meanLum, doorOn.meanLum,
        doorDiff.dB, doorDiff.dR, doorGrey.gradLum);

    const bool pillarCrisp = pillarOn.meanLum <= pillarOff.meanLum + 0.015f;
    const bool doorMurkVisible = doorDiff.meanAbs > 0.002f && doorDiff.dB >= doorDiff.dR && doorOn.meanB >= doorOn.meanR;
    const bool doorReadable = doorOn.meanLum < 0.85f && doorOn.meanLum >= doorOff.meanLum * 0.45f;
    const bool smoothGrey = doorGrey.gradLum <= 0.025f;
    if (!pillarCrisp || !doorMurkVisible || !doorReadable || !smoothGrey)
    {
        std::fprintf(stderr, "FAIL: submerged corridor smoothness/visibility regression failed\n");
        return false;
    }
    return true;
}

bool VerifyAboveWaterBridgeShadowSmoothness(WaterCausticsSmokeApp &app)
{
    RenderConfig offCfg;
    offCfg.eye[0] = 92.0f; offCfg.eye[1] = -3.5f; offCfg.eye[2] = 1.05f;
    offCfg.target[0] = 96.5f; offCfg.target[1] = 1.5f; offCfg.target[2] = -0.7f;
    offCfg.currentTime = 1.0f;
    offCfg.causticsEnabled = false;
    offCfg.waterWaveStrength = 1.25f;
    offCfg.froxelsEnabled = true;
    offCfg.murkEnabled = false;
    offCfg.warmupFrames = 6u;

    RenderConfig onCfg = offCfg;
    onCfg.murkEnabled = true;
    onCfg.murkIntensity = 1.0f;
    onCfg.murkDensity = 1.0f;

    RenderConfig greyCfg = onCfg;
    greyCfg.fixedAlbedo = 0.45f;

    FrameCapture offCap, onCap, greyCap;
    const ShotCaptureSpec specs[3] = {
        { "murk_bridge_pool_off", offCfg, &offCap },
        { "murk_bridge_pool_on", onCfg, &onCap },
        { "murk_bridge_pool_grey", greyCfg, &greyCap },
    };
    if (!RenderShotBatch(app, specs, 3u))
    {
        return false;
    }

    const DiffMetrics litDiff = MeasureDiff(onCap, offCap, 0.08f, 0.42f, 0.36f, 0.86f);
    const RoiMetrics litOn = MeasureRoi(onCap, 0.08f, 0.42f, 0.36f, 0.86f);
    const RoiMetrics shadowOff = MeasureRoi(offCap, 0.60f, 0.42f, 0.90f, 0.86f);
    const RoiMetrics shadowOn = MeasureRoi(onCap, 0.60f, 0.42f, 0.90f, 0.86f);
    const RoiMetrics greyTrans = MeasureRoi(greyCap, 0.20f, 0.42f, 0.80f, 0.84f);

    std::printf(
        "Above-water bridge pool: litOnLum=%.4f lit(dB=%.4f dR=%.4f) shadow=(off=%.4f on=%.4f) greyGrad=%.5f\n",
        litOn.meanLum, litDiff.dB, litDiff.dR, shadowOff.meanLum, shadowOn.meanLum, greyTrans.gradLum);

    const bool shadowOk = shadowOn.meanLum <= shadowOff.meanLum + 0.08f;
    const bool litOk = litOn.meanLum < 0.85f && litDiff.dB >= litDiff.dR;
    const bool smoothOk = greyTrans.gradLum <= 0.045f;
    if (!shadowOk || !litOk || !smoothOk)
    {
        std::fprintf(stderr, "FAIL: above-water wavy bridge pool murk regression failed\n");
        return false;
    }
    return true;
}

bool VerifyParapetOcclusionInvariance(WaterCausticsSmokeApp &app)
{
    RenderConfig offCfg;
    offCfg.eye[0] = 24.8f; offCfg.eye[1] = 0.0f; offCfg.eye[2] = 0.95f;
    offCfg.target[0] = 30.5f; offCfg.target[1] = 0.0f; offCfg.target[2] = -0.5f;
    offCfg.currentTime = 1.0f;
    offCfg.causticsEnabled = false;
    offCfg.waterWaveStrength = 0.8f;
    offCfg.froxelsEnabled = true;
    offCfg.murkEnabled = false;
    offCfg.warmupFrames = 8u;

    RenderConfig onCfg = offCfg;
    onCfg.murkEnabled = true;
    onCfg.murkIntensity = 1.0f;
    onCfg.murkDensity = 1.0f;

    FrameCapture offCap, onCap;
    const ShotCaptureSpec specs[2] = {
        { "murk_parapet_off", offCfg, &offCap },
        { "murk_parapet_on", onCfg, &onCap },
    };
    if (!RenderShotBatch(app, specs, 2u))
    {
        return false;
    }

    const RoiMetrics rimOff = MeasureRoi(offCap, 0.25f, 0.46f, 0.75f, 0.54f);
    const RoiMetrics rimOn = MeasureRoi(onCap, 0.25f, 0.46f, 0.75f, 0.54f);
    const DiffMetrics rimDiff = MeasureDiff(onCap, offCap, 0.25f, 0.46f, 0.75f, 0.54f);
    const DiffMetrics wallDiff = MeasureDiff(onCap, offCap, 0.25f, 0.58f, 0.75f, 0.76f);
    std::printf("Parapet occlusion rim: offLum=%.4f onLum=%.4f meanAbs=%.4f dB=%.4f dR=%.4f wallLeak=%.5f\n",
                rimOff.meanLum, rimOn.meanLum, rimDiff.meanAbs, rimDiff.dB, rimDiff.dR, wallDiff.meanAbs);
    if (rimDiff.meanAbs <= 0.004f || rimOn.meanLum < rimOff.meanLum * 0.80f ||
        rimDiff.dB < rimDiff.dR || wallDiff.meanAbs >= 0.002f)
    {
        std::fprintf(stderr, "FAIL: dark parapet occlusion band appeared in above-water murk\n");
        return false;
    }
    return true;
}

bool VerifyVerticalJumpStability(WaterCausticsSmokeApp &app)
{
    RenderConfig cfg = SunUnderwaterConfig(1.0f, false);
    cfg.eye[0] = 28.5f; cfg.eye[1] = -2.0f; cfg.eye[2] = 0.95f;
    cfg.target[0] = 33.0f; cfg.target[1] = 1.5f; cfg.target[2] = -0.8f;
    cfg.causticsEnabled = false;
    cfg.froxelsEnabled = true;
    cfg.murkEnabled = true;
    cfg.murkIntensity = 1.25f;
    cfg.murkDensity = 1.15f;
    cfg.fixedAlbedo = 0.45f;
    cfg.warmupFrames = 6u;

    FrameCapture prevCap;
    if (!app.RenderShot(cfg, prevCap))
    {
        return false;
    }
    DumpPngIfRequested("murk_jump_grey_0", prevCap);

    float prevLum = MeasureRoi(prevCap, 0.25f, 0.42f, 0.75f, 0.82f).meanLum;
    float maxStepLumDelta = 0.0f;
    float maxGreyGrad = MeasureRoi(prevCap, 0.25f, 0.42f, 0.75f, 0.82f).gradLum;

    for (uint32_t step = 1u; step <= 4u; step++)
    {
        cfg.eye[2] += 0.15f;
        cfg.currentTime += 0.05f;
        cfg.warmupFrames = 1u;
        FrameCapture curCap;
        if (!app.RenderShot(cfg, curCap))
        {
            return false;
        }
        if (step == 4u)
        {
            DumpPngIfRequested("murk_jump_grey_4", curCap);
        }
        const RoiMetrics roi = MeasureRoi(curCap, 0.25f, 0.42f, 0.75f, 0.82f);
        maxStepLumDelta = std::max(maxStepLumDelta, std::fabs(roi.meanLum - prevLum));
        maxGreyGrad = std::max(maxGreyGrad, roi.gradLum);
        prevLum = roi.meanLum;
    }

    std::printf("Vertical jump stability (grey): maxStepLumDelta=%.5f maxGrad=%.5f\n",
                maxStepLumDelta, maxGreyGrad);
    if (maxStepLumDelta > 0.035f || maxGreyGrad > 0.025f)
    {
        std::fprintf(stderr, "FAIL: vertical jump above water exhibited froxel layer flicker\n");
        return false;
    }
    return true;
}

bool VerifyAboveWaterSpotConeSmoothness(WaterCausticsSmokeApp &app)
{
    RenderConfig offCfg = SunUnderwaterConfig(1.0f, false);
    offCfg.causticsEnabled = false;
    offCfg.froxelsEnabled = true;
    offCfg.murkEnabled = false;
    offCfg.spotConeOnly = true;
    offCfg.warmupFrames = 10u;

    RenderConfig onCfg = offCfg;
    onCfg.murkEnabled = true;
    onCfg.murkIntensity = 1.25f;
    onCfg.murkDensity = 1.15f;
    onCfg.murkSoftness = 1.0f;

    RenderConfig crispCfg = onCfg;
    crispCfg.murkSoftness = 0.0f;

    RenderConfig greyCfg = onCfg;
    greyCfg.fixedAlbedo = 0.45f;

    FrameCapture offCap, onCap, crispCap, greyCap;
    const ShotCaptureSpec specs[4] = {
        { "murk_spot_cone_off", offCfg, &offCap },
        { "murk_spot_cone_on", onCfg, &onCap },
        { "murk_spot_cone_crisp", crispCfg, &crispCap },
        { "murk_spot_cone_grey", greyCfg, &greyCap },
    };
    if (!RenderShotBatch(app, specs, 4u))
    {
        return false;
    }

    const DiffMetrics centerDiff = MeasureDiff(onCap, offCap, 0.35f, 0.28f, 0.68f, 0.62f);
    const DiffMetrics outerDiff = MeasureDiff(onCap, offCap, 0.35f, 0.32f, 0.44f, 0.58f);
    const DiffMetrics crispOuterDiff = MeasureDiff(crispCap, offCap, 0.35f, 0.32f, 0.44f, 0.58f);
    const RoiMetrics greyRoi = MeasureRoi(greyCap, 0.30f, 0.25f, 0.72f, 0.65f);
    std::printf(
        "Spot cone smoothness: center(meanAbs=%.4f dB=%.4f dR=%.4f) outer(dB=%.4f crispDB=%.4f dR=%.4f) greyGrad=%.5f\n",
        centerDiff.meanAbs, centerDiff.dB, centerDiff.dR, outerDiff.dB, crispOuterDiff.dB,
        outerDiff.dR, greyRoi.gradLum);

    const bool centerOk = centerDiff.meanAbs > 0.004f && centerDiff.dB > centerDiff.dR;
    const bool haloOk = outerDiff.dB > 0.002f && outerDiff.dB > outerDiff.dR &&
                        outerDiff.dB > crispOuterDiff.dB + 0.002f;
    const bool smoothOk = greyRoi.gradLum <= 0.030f;
    if (!centerOk || !haloOk || !smoothOk)
    {
        std::fprintf(stderr, "FAIL: spotlight cone transition in liquid murk is too sharp or missing halo\n");
        return false;
    }
    return true;
}

bool VerifyMurkIndirectTransitions(WaterCausticsSmokeApp &app)
{
    RenderConfig wetOff = SunUnderwaterConfig(1.0f, false, 1.0f, true, true);
    wetOff.froxelsEnabled = true;
    wetOff.murkEnabled = false;
    wetOff.warmupFrames = 4u;

    RenderConfig wetOn = wetOff;
    wetOn.murkEnabled = true;
    wetOn.murkIntensity = 1.35f;
    wetOn.murkDensity = 1.25f;

    RenderConfig dryOff = DryRoomConfig(1.4f, false);
    dryOff.fixedAlbedo = 0.45f;
    dryOff.froxelsEnabled = true;
    dryOff.murkEnabled = false;
    dryOff.warmupFrames = 3u;

    RenderConfig dryOn = dryOff;
    dryOn.murkEnabled = true;
    dryOn.murkIntensity = 1.35f;
    dryOn.murkDensity = 1.25f;

    FrameCapture wetOffCap, wetOnCap, dryOffCap, dryOnCap, wetAfterDryCap;
    const ShotCaptureSpec specs[5] = {
        { nullptr, wetOff, &wetOffCap },
        { nullptr, wetOn, &wetOnCap },
        { nullptr, dryOff, &dryOffCap },
        { nullptr, dryOn, &dryOnCap },
        { nullptr, wetOn, &wetAfterDryCap },
    };
    if (!RenderShotBatch(app, specs, 5u))
    {
        return false;
    }

    const RoiMetrics rDryOff = MeasureRoi(dryOffCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const RoiMetrics rDryOn = MeasureRoi(dryOnCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const DiffMetrics dryDiff = MeasureDiff(dryOnCap, dryOffCap, 0.05f, 0.05f, 0.95f, 0.95f);
    const DiffMetrics wetDiff0 = MeasureDiff(wetOnCap, wetOffCap, 0.20f, 0.30f, 0.80f, 0.85f);
    const DiffMetrics wetDiff1 = MeasureDiff(wetAfterDryCap, wetOffCap, 0.20f, 0.30f, 0.80f, 0.85f);
    const DiffMetrics wetConsistency = MeasureDiff(wetAfterDryCap, wetOnCap, 0.20f, 0.30f, 0.80f, 0.85f);

    std::printf(
        "Murk indirect transitions: dry(mean=%.5f dLum=%.5f) wet0(mean=%.4f dB=%.4f dR=%.4f) wet1(mean=%.4f dB=%.4f dR=%.4f) consistency=%.5f\n",
        dryDiff.meanAbs, rDryOn.meanLum - rDryOff.meanLum,
        wetDiff0.meanAbs, wetDiff0.dB, wetDiff0.dR,
        wetDiff1.meanAbs, wetDiff1.dB, wetDiff1.dR,
        wetConsistency.meanAbs);

    const bool dryOk = dryDiff.meanAbs <= 0.0025f &&
                       std::fabs(rDryOn.meanLum - rDryOff.meanLum) <= 0.0025f &&
                       (rDryOn.gradLum - rDryOff.gradLum) <= 0.0015f;
    const bool wet0Ok = wetDiff0.meanAbs > 0.004f && wetDiff0.dB > wetDiff0.dR;
    const bool wet1Ok = wetDiff1.meanAbs > 0.004f && wetDiff1.dB > wetDiff1.dR;
    const bool consistencyOk = wetConsistency.meanAbs <= 0.02f;
    if (!dryOk || !wet0Ok || !wet1Ok || !consistencyOk)
    {
        std::fprintf(stderr, "FAIL: murk wet -> wall-occluded dry -> wet indirect transition failed\n");
        return false;
    }
    return true;
}

bool VerifyLiquidMurkLightingAndAboveWater(WaterCausticsSmokeApp &app,
                                           const std::string &shaderDir,
                                           TestWindow &win,
                                           uint32_t &outValidationErrors)
{
    if (!VerifyDarkNoGlowMurk(shaderDir, win, outValidationErrors) ||
        !VerifySubmergedCorridorSmoothnessAndVisibility(app, shaderDir, win, outValidationErrors) ||
        !VerifyAboveWaterBridgeShadowSmoothness(app) ||
        !VerifyParapetOcclusionInvariance(app) ||
        !VerifyVerticalJumpStability(app) ||
        !VerifyAboveWaterSpotConeSmoothness(app) ||
        !VerifyMurkIndirectTransitions(app))
    {
        return false;
    }

    RenderConfig aboveWaterOff = SunUnderwaterConfig(1.0f, false);
    aboveWaterOff.murkEnabled = false;
    aboveWaterOff.froxelsEnabled = true;
    aboveWaterOff.warmupFrames = 6u;
    RenderConfig aboveWaterOn = aboveWaterOff;
    aboveWaterOn.murkEnabled = true;
    aboveWaterOn.murkIntensity = 1.35f;
    aboveWaterOn.murkDensity = 1.25f;

    RenderConfig aboveAcidOff = AcidConfig(1.0f, false);
    aboveAcidOff.murkEnabled = false;
    aboveAcidOff.froxelsEnabled = true;
    aboveAcidOff.warmupFrames = 6u;
    RenderConfig aboveAcidOn = aboveAcidOff;
    aboveAcidOn.murkEnabled = true;
    aboveAcidOn.murkIntensity = 1.35f;
    aboveAcidOn.murkDensity = 1.25f;

    RenderConfig greyAboveOff = aboveWaterOff;
    greyAboveOff.fixedAlbedo = 0.45f;
    RenderConfig greyAboveOn = aboveWaterOn;
    greyAboveOn.fixedAlbedo = 0.45f;

    return CheckLitMurkDelta(app, "murk_above_water_off", "murk_above_water_on",
                             aboveWaterOff, aboveWaterOn, false, "above water") &&
           CheckLitMurkDelta(app, "murk_above_acid_off", "murk_above_acid_on",
                             aboveAcidOff, aboveAcidOn, true, "above acid") &&
           VerifySubmergedWaterAndCeilingDepth(app) &&
           CheckLitMurkDelta(app, "murk_sub_acid_off", "murk_sub_acid_on",
                             MakeSubmergedMurkConfig(64.0f, QR_MEDIA_TYPE_ACID, true, false, false),
                             MakeSubmergedMurkConfig(64.0f, QR_MEDIA_TYPE_ACID, true, true, false),
                             true, "submerged acid") &&
           CheckLitMurkDelta(app, "murk_above_water_grey_off", "murk_above_water_grey",
                             greyAboveOff, greyAboveOn, false, "above water grey");
}

} // namespace

int main(int argc, char **argv)
{
    const std::string shaderDir = (argc >= 2 && argv[1] != nullptr) ? argv[1] : "Build";

    TestWindow window;
    if (!window.Create())
    {
        std::fprintf(stderr, "FAIL: could not create test window\n");
        return 1;
    }

    uint32_t validationErrors = 0u;
    {
        WaterCausticsSmokeApp app(shaderDir, window);
        if (!app.Init() || !app.UploadWorldScene())
        {
            return 1;
        }
        if (!VerifyCaveAndGrey(app) ||
            !VerifySunlitAcidAndDry(app) ||
            !VerifyWaterlineBridgeAndWaveSync(app) ||
            !VerifyRadialPowerFalloffAndOcclusion(app) ||
            !VerifyLiquidMurkLightingAndAboveWater(app, shaderDir, window, validationErrors))
        {
            return 1;
        }
        validationErrors += app.ValidationErrors();
    }

    if (!VerifyWaveModulation(shaderDir, window, validationErrors))
    {
        return 1;
    }

    if (validationErrors > 0u)
    {
        std::fprintf(stderr, "FAIL: observed %u Vulkan validation error(s)\n", validationErrors);
        return 1;
    }

    std::printf("PASS: WaterCausticsGpuSmoke passed with 0 Vulkan validation errors\n");
    return 0;
}
