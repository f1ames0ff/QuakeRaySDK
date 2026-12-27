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

#include "Tests/VulkanTestContext.h"
#include "Tests/VulkanValidationConfig.h"
#include "RHI/RhiCommandRecorder.h"
#include "RHI/RhiFrameContext.h"
#include "qray/qray.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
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

constexpr uint32_t kWidth = 480u;
constexpr uint32_t kHeight = 270u;
constexpr uint32_t kBlueNoiseSize = 128u;
constexpr uint32_t kBlueNoiseLayers = 128u;
constexpr uint32_t kSuiteLanes = 4u;
constexpr uint32_t kSuiteExtraAuxIndices[3] = { 12u, 13u, 14u };
static_assert(qray::rhi::RhiFrameContext::kMaxAuxGraphicsLists >= 16u,
              "RhiFrameContext aux pool must hold Wave 2 and Post-Wave-2 lists");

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
        wc.lpszClassName = L"QuakeRayParallelCmdGpu";
        if (RegisterClassExW(&wc) == 0)
        {
            return false;
        }
        handle = CreateWindowExW(0, wc.lpszClassName, L"QuakeRay Parallel Cmd Recording",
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
            std::fprintf(stderr, "FAIL: XOpenDisplay failed\n");
            return false;
        }
        XSetWindowAttributes attrs = {};
        attrs.override_redirect = 1;
        handle = XCreateWindow(display, DefaultRootWindow(display), -32000, -32000, kWidth, kHeight,
                               0, CopyFromParent, InputOutput, CopyFromParent, CWOverrideRedirect, &attrs);
        if (handle == 0)
        {
            Destroy();
            return false;
        }
        XStoreName(display, handle, "QuakeRay Parallel Cmd Recording");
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

struct SuiteAResources
{
    nvrhi::BufferHandle upload[kSuiteLanes];
    nvrhi::BufferHandle deviceBuf[kSuiteLanes];
    nvrhi::BufferHandle readback;
    nvrhi::TextureHandle keepTex[kSuiteLanes];
    nvrhi::TextureHandle dynamicTex[kSuiteLanes];
    nvrhi::TimerQueryHandle timers[2][kSuiteLanes];
    std::atomic<uint32_t> recordedMask[2] = {};
};

bool InitSuiteAResources(nvrhi::IDevice *device, SuiteAResources &res)
{
    for (uint32_t i = 0u; i < kSuiteLanes; ++i)
    {
        nvrhi::BufferDesc upDesc;
        upDesc.byteSize = 256u;
        upDesc.cpuAccess = nvrhi::CpuAccessMode::Write;
        upDesc.debugName = "SuiteA upload";
        res.upload[i] = device->createBuffer(upDesc);

        nvrhi::BufferDesc devDesc;
        devDesc.byteSize = 256u;
        devDesc.initialState = nvrhi::ResourceStates::CopyDest;
        devDesc.keepInitialState = true;
        devDesc.debugName = "SuiteA device";
        res.deviceBuf[i] = device->createBuffer(devDesc);

        nvrhi::TextureDesc keepDesc;
        keepDesc.width = 32u;
        keepDesc.height = 32u;
        keepDesc.format = nvrhi::Format::RGBA8_UNORM;
        keepDesc.isUAV = true;
        keepDesc.isShaderResource = true;
        keepDesc.initialState = nvrhi::ResourceStates::ShaderResource;
        keepDesc.keepInitialState = true;
        keepDesc.debugName = "SuiteA keepTex";
        res.keepTex[i] = device->createTexture(keepDesc);

        nvrhi::TextureDesc dynDesc = keepDesc;
        dynDesc.keepInitialState = false;
        dynDesc.initialState = nvrhi::ResourceStates::Common;
        dynDesc.debugName = "SuiteA dynTex";
        res.dynamicTex[i] = device->createTexture(dynDesc);

        for (uint32_t s = 0u; s < 2u; ++s)
        {
            res.timers[s][i] = device->createTimerQuery();
        }
        if (res.upload[i] == nullptr || res.deviceBuf[i] == nullptr ||
            res.keepTex[i] == nullptr || res.dynamicTex[i] == nullptr ||
            res.timers[0][i] == nullptr || res.timers[1][i] == nullptr)
        {
            return false;
        }
    }

    nvrhi::BufferDesc rbDesc;
    rbDesc.byteSize = 256u;
    rbDesc.cpuAccess = nvrhi::CpuAccessMode::Read;
    rbDesc.debugName = "SuiteA readback";
    res.readback = device->createBuffer(rbDesc);
    return res.readback != nullptr;
}

void RecordSuiteAWarmFrame(nvrhi::ICommandList *cmd, SuiteAResources &res)
{
    for (uint32_t i = 0u; i < kSuiteLanes; ++i)
    {
        cmd->clearTextureFloat(res.keepTex[i], nvrhi::AllSubresources, nvrhi::Color(0.2f, 0.3f, 0.4f, 1.0f));
        cmd->setTextureState(res.keepTex[i], nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);
    }
}

bool RecordSuiteAParallelFrame(nvrhi::IDevice *device,
                               qray::rhi::RhiFrameContext &frameCtx,
                               qray::rhi::RhiCommandRecorder &recorder,
                               SuiteAResources &res,
                               uint32_t frame,
                               uint32_t slot)
{
    const uint32_t prevMask = res.recordedMask[slot].exchange(0u, std::memory_order_acq_rel);
    for (uint32_t i = 0u; i < kSuiteLanes; ++i)
    {
        if ((prevMask & (1u << i)) != 0u)
        {
            for (int spin = 0; spin < 100000 && !device->pollTimerQuery(res.timers[slot][i]); ++spin)
            {
            }
            (void)device->getTimerQueryTime(res.timers[slot][i]);
            device->resetTimerQuery(res.timers[slot][i]);
        }
    }

    static_assert(kSuiteLanes == 4u, "extra command list offset assumes 4 suite lanes");
    static_assert(kSuiteLanes + 3u < 8u, "lists buffer must hold lanes, extras, and main");
    constexpr uint32_t kTotalSuiteLists = kSuiteLanes + 4u;
    nvrhi::ICommandList *lists[8] = {};
    for (uint32_t i = 0u; i < kSuiteLanes; ++i)
    {
        void *mapped = device->mapBuffer(res.upload[i], nvrhi::CpuAccessMode::Write);
        if (mapped == nullptr)
        {
            return false;
        }
        uint32_t *words = static_cast<uint32_t *>(mapped);
        for (uint32_t w = 0u; w < 64u; ++w)
        {
            words[w] = 0x1000u + frame * 16u + i + w;
        }
        device->unmapBuffer(res.upload[i]);
        lists[i] = frameCtx.GetAuxGraphicsCommandList(slot, i);
        if (lists[i] == nullptr)
        {
            return false;
        }
    }

    for (uint32_t e = 0u; e < 3u; ++e)
    {
        nvrhi::ICommandList *extraCmd = frameCtx.GetAuxGraphicsCommandList(slot, kSuiteExtraAuxIndices[e]);
        if (extraCmd == nullptr)
        {
            return false;
        }
        extraCmd->open();
        extraCmd->close();
        lists[4u + e] = extraCmd;
    }

    auto makeTask = [&](uint32_t lane) {
        return [&, lane]() {
            nvrhi::ICommandList *cmd = lists[lane];
            cmd->open();
            cmd->beginTimerQuery(res.timers[slot][lane]);
            cmd->copyBuffer(res.deviceBuf[lane], 0u, res.upload[lane], 0u, 256u);
            cmd->beginTrackingTextureState(
                res.dynamicTex[lane], nvrhi::AllSubresources, nvrhi::ResourceStates::Common);
            cmd->clearTextureFloat(
                res.dynamicTex[lane], nvrhi::AllSubresources, nvrhi::Color(0.5f, 0.25f, 0.75f, 1.0f));
            cmd->setTextureState(
                res.dynamicTex[lane], nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);
            cmd->clearTextureFloat(
                res.keepTex[lane], nvrhi::AllSubresources, nvrhi::Color(0.1f * float(lane), 0.4f, 0.8f, 1.0f));
            cmd->setTextureState(
                res.keepTex[lane], nvrhi::AllSubresources, nvrhi::ResourceStates::ShaderResource);
            cmd->endTimerQuery(res.timers[slot][lane]);
            res.recordedMask[slot].fetch_or(1u << lane, std::memory_order_acq_rel);
            cmd->close();
        };
    };

    auto l0 = makeTask(0u);
    auto l1 = makeTask(1u);
    auto l2 = makeTask(2u);
    auto l3 = makeTask(3u);
    std::array<qray::rhi::RhiCommandRecorder::Task, kSuiteLanes> tasks = {
        qray::rhi::RhiCommandRecorder::MakeTask(l0),
        qray::rhi::RhiCommandRecorder::MakeTask(l1),
        qray::rhi::RhiCommandRecorder::MakeTask(l2),
        qray::rhi::RhiCommandRecorder::MakeTask(l3),
    };
    recorder.Dispatch(tasks.data(), kSuiteLanes);

    nvrhi::ICommandList *mainCmd = frameCtx.GetCommandList(slot);
    if (frame == 19u)
    {
        mainCmd->copyBuffer(res.readback, 0u, res.deviceBuf[0], 0u, 256u);
    }
    lists[kTotalSuiteLists - 1u] = mainCmd;
    frameCtx.EndSlotBatch(slot, lists, kTotalSuiteLists);
    return true;
}

bool VerifyDefaultWorkerCount(const qray::rhi::RhiCommandRecorder &recorder, uint32_t &outWorkerCount)
{
    const uint32_t hw = std::thread::hardware_concurrency();
    const uint32_t workerCount = recorder.GetWorkerCount();
    const uint32_t expectedWorkers = std::clamp(
        hw > 2u ? hw - 2u : 1u, 1u, qray::rhi::RhiCommandRecorder::kMaxTasks - 1u);
    std::printf("RhiCommandRecorder: hw=%u defaultWorkers=%u expected=%u kMaxTasks=%u\n",
                hw, workerCount, expectedWorkers, qray::rhi::RhiCommandRecorder::kMaxTasks);
    if (workerCount != expectedWorkers)
    {
        std::fprintf(stderr, "FAIL: default worker count %u != expected %u\n", workerCount, expectedWorkers);
        return false;
    }
    if (hw >= 8u && workerCount <= 3u)
    {
        std::fprintf(stderr, "FAIL: expected worker count > 3 on %u-core CPU, got %u\n", hw, workerCount);
        return false;
    }
    outWorkerCount = workerCount;
    return true;
}

bool VerifyParallelForEdgeCases(qray::rhi::RhiCommandRecorder &recorder)
{
    uint32_t emptyCalls = 0u;
    recorder.ParallelFor(0u, 16u, [&](uint32_t, uint32_t) { ++emptyCalls; });
    if (emptyCalls != 0u)
    {
        std::fprintf(stderr, "FAIL: ParallelFor(0) invoked callback %u times\n", emptyCalls);
        return false;
    }

    constexpr uint32_t kZeroGrainItems = 5u;
    std::array<uint32_t, kZeroGrainItems> zeroGrainHits = {};
    recorder.ParallelFor(kZeroGrainItems, 0u, [&](uint32_t begin, uint32_t end) {
        for (uint32_t i = begin; i < end; ++i)
        {
            zeroGrainHits[i]++;
        }
    });
    for (uint32_t i = 0u; i < kZeroGrainItems; ++i)
    {
        if (zeroGrainHits[i] != 1u)
        {
            std::fprintf(stderr, "FAIL: ParallelFor(minGrain=0) item %u hit %u times\n", i, zeroGrainHits[i]);
            return false;
        }
    }
    return true;
}

bool VerifyParallelForFanOut(qray::rhi::RhiCommandRecorder &recorder, uint32_t workerCount)
{
    constexpr uint32_t kItemCount = 4099u;
    constexpr uint32_t kGrain = 128u;
    std::vector<uint32_t> hits(kItemCount, 0u);
    std::atomic<uint32_t> shardCount{ 0u };
    std::atomic<bool> sawWorkerThread{ false };
    const std::thread::id mainId = std::this_thread::get_id();
    recorder.ParallelFor(kItemCount, kGrain, [&](uint32_t begin, uint32_t end) {
        shardCount.fetch_add(1u, std::memory_order_relaxed);
        if (std::this_thread::get_id() != mainId)
        {
            sawWorkerThread.store(true, std::memory_order_relaxed);
        }
        for (uint32_t i = begin; i < end; ++i)
        {
            hits[i]++;
        }
    });
    for (uint32_t i = 0u; i < kItemCount; ++i)
    {
        if (hits[i] != 1u)
        {
            std::fprintf(stderr, "FAIL: ParallelFor item %u hit %u times\n", i, hits[i]);
            return false;
        }
    }
    if (shardCount.load(std::memory_order_relaxed) < 2u ||
        (workerCount >= 2u && !sawWorkerThread.load(std::memory_order_relaxed)))
    {
        std::fprintf(stderr, "FAIL: ParallelFor did not fan out across workers (shards=%u)\n",
                     shardCount.load(std::memory_order_relaxed));
        return false;
    }
    return true;
}

bool VerifyRecorderScalingAndParallelFor()
{
    ScopedEnvVar parallelEnv("QRAY_PARALLEL_CMD_RECORD", "1");
    qray::rhi::RhiCommandRecorder defaultRecorder;
    uint32_t workerCount = 0u;
    if (!VerifyDefaultWorkerCount(defaultRecorder, workerCount) ||
        !VerifyParallelForEdgeCases(defaultRecorder) ||
        !VerifyParallelForFanOut(defaultRecorder, workerCount))
    {
        return false;
    }

    defaultRecorder.SetEnabled(false);
    uint32_t singleHits = 0u;
    defaultRecorder.ParallelFor(1024u, 64u, [&](uint32_t begin, uint32_t end) {
        singleHits += (end - begin);
    });
    if (singleHits != 1024u)
    {
        std::fprintf(stderr, "FAIL: disabled ParallelFor covered %u items\n", singleHits);
        return false;
    }
    return true;
}

bool VerifyAuxPoolSlots(qray::rhi::RhiFrameContext &frameCtx)
{
    for (uint32_t slot = 0u; slot < 2u; ++slot)
    {
        std::array<nvrhi::ICommandList *, qray::rhi::RhiFrameContext::kMaxAuxGraphicsLists> seen = {};
        for (uint32_t aux = 0u; aux < qray::rhi::RhiFrameContext::kMaxAuxGraphicsLists; ++aux)
        {
            nvrhi::ICommandList *cmd = frameCtx.GetAuxGraphicsCommandList(slot, aux);
            if (cmd == nullptr)
            {
                std::fprintf(stderr, "FAIL: Suite A aux[%u][%u] null\n", slot, aux);
                return false;
            }
            for (uint32_t prev = 0u; prev < aux; ++prev)
            {
                if (seen[prev] == cmd)
                {
                    std::fprintf(stderr, "FAIL: Suite A aux[%u][%u] aliases aux[%u]\n", slot, aux, prev);
                    return false;
                }
            }
            seen[aux] = cmd;
        }
    }
    return true;
}

struct SuiteASubmitCounts
{
    uint64_t gfx = 0u;
    uint64_t cmp = 0u;
};

bool RunSuiteARecorderFrames(nvrhi::IDevice *device,
                             qray::rhi::RhiFrameContext &frameCtx,
                             qray::rhi::RhiCommandRecorder &recorder,
                             SuiteASubmitCounts &submits)
{
    SuiteAResources res;
    bool ok = InitSuiteAResources(device, res);
    uint64_t gfxBeforeParallel = 0u;
    uint64_t cmpBeforeParallel = 0u;
    for (uint32_t frame = 0u; ok && frame < 20u; ++frame)
    {
        const uint32_t slot = frame % 2u;
        if (frame == 2u)
        {
            gfxBeforeParallel = qray::rhi::RhiFrameContext::GetTotalGraphicsSubmits();
            cmpBeforeParallel = qray::rhi::RhiFrameContext::GetTotalComputeSubmits();
        }
        frameCtx.BeginSlot(slot);
        if (frame < 2u)
        {
            RecordSuiteAWarmFrame(frameCtx.GetCommandList(slot), res);
            frameCtx.EndSlot(slot);
        }
        else
        {
            ok = RecordSuiteAParallelFrame(device, frameCtx, recorder, res, frame, slot);
        }
    }
    submits.gfx = qray::rhi::RhiFrameContext::GetTotalGraphicsSubmits() - gfxBeforeParallel;
    submits.cmp = qray::rhi::RhiFrameContext::GetTotalComputeSubmits() - cmpBeforeParallel;
    frameCtx.WaitForIdle();
    recorder.Shutdown();

    if (ok)
    {
        void *rb = device->mapBuffer(res.readback, nvrhi::CpuAccessMode::Read);
        ok = (rb != nullptr) && (*static_cast<const uint32_t *>(rb) == 0x1000u + 19u * 16u);
        if (rb != nullptr)
        {
            device->unmapBuffer(res.readback);
        }
    }
    return ok;
}

bool RunSuiteAFrameContextAndRecorder()
{
    std::printf("Running Suite A (RhiFrameContext + RhiCommandRecorder + Vulkan Validation)...\n");
    if (!VerifyRecorderScalingAndParallelFor())
    {
        return false;
    }

    VulkanTestContext ctx;
    if (ctx.context.GetDevice() == nullptr)
    {
        std::fprintf(stderr, "FAIL: VulkanTestContext device null\n");
        return false;
    }
    nvrhi::IDevice *device = ctx.context.GetDevice();

    qray::rhi::RhiFrameContext frameCtx;
    if (!frameCtx.Create(device, 2u))
    {
        std::fprintf(stderr, "FAIL: RhiFrameContext::Create failed\n");
        return false;
    }

    qray::rhi::RhiCommandRecorder recorder(3u);
    recorder.SetEnabled(true);

    bool ok = VerifyAuxPoolSlots(frameCtx);
    SuiteASubmitCounts submits;
    if (ok)
    {
        ok = RunSuiteARecorderFrames(device, frameCtx, recorder, submits);
    }
    else
    {
        recorder.Shutdown();
    }

    if (submits.gfx != 18u || submits.cmp != 0u)
    {
        std::fprintf(stderr, "FAIL: Suite A submit coalescing expected 18 gfx / 0 cmp, got %llu / %llu\n",
                     static_cast<unsigned long long>(submits.gfx),
                     static_cast<unsigned long long>(submits.cmp));
        return false;
    }
    if (ctx.errors.load() != 0u)
    {
        std::fprintf(stderr, "FAIL: Suite A had %u Vulkan validation errors\n", ctx.errors.load());
        return false;
    }
    if (!ok)
    {
        std::fprintf(stderr, "FAIL: Suite A buffer/command recording check failed\n");
        return false;
    }
    std::printf("PASS: Suite A (18/18 coalesced submits, 0 validation errors)\n");
    return true;
}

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

struct ScenarioConfig
{
    const char *name = "";
    bool movingCamera = false;
    float fixedAlbedo = 0.0f;
    bool asyncCompute = true;
};

struct ScenarioCapture
{
    uint32_t width = 0u;
    uint32_t height = 0u;
    uint32_t rowPitch = 0u;
    std::vector<uint8_t> pixels;
    double avgSetupMs = 0.0;
    double avgSceneMs = 0.0;
    double avgSubmitMs = 0.0;
    double avgDrawWallMs = 0.0;
    double avgGpuMs = 0.0;
    uint32_t steadyFrames = 0u;
    uint64_t steadyGfxSubmits = 0u;
    uint64_t steadyCmpSubmits = 0u;
    uint64_t steadyBatchedFrames = 0u;
    uint32_t firstParallelFrame = UINT32_MAX;
};

class ParitySceneRunner
{
public:
    ParitySceneRunner(std::string shaderDir, bool parallelEnabled, const char *validationConfigPath)
        : m_shaderDir(std::move(shaderDir)),
          m_parallelEnabled(parallelEnabled),
          m_validationConfigPath(validationConfigPath)
    {
        if (!m_shaderDir.empty() && m_shaderDir.back() != '/' && m_shaderDir.back() != '\\')
        {
            m_shaderDir.push_back('/');
        }
        s_validationErrors.store(0u, std::memory_order_release);
    }

    ~ParitySceneRunner()
    {
        if (m_instance != nullptr)
        {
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
    }

    bool Init()
    {
        if (!m_window.Create())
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
        info.pAppName = "QuakeRay Parallel Cmd Parity";
        info.pAppGUID = "c6a7813f-3bc2-4e7e-9262-84c60fb939a1";
        info.pConfigPath = m_validationConfigPath;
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

        s_printAllLogs = true;
        if (!CheckQr(qrCreateInstance(&info, &m_instance), "qrCreateInstance"))
        {
            return false;
        }
        s_printAllLogs = false;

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

        return CreateMaterials() && UploadStaticScene();
    }

    bool BeginAndEnsureReadbackSize(bool &sized, uint32_t &w, uint32_t &h, uint32_t &pitch,
                                    uint64_t &bufSize, ScenarioCapture &out)
    {
        QrStartFrameInfo start = {};
        start.presentMode = QR_PRESENT_MODE_IMMEDIATE;
        start.maxFrameLatency = 0u;
        start.hasFocus = QR_TRUE;
        if (!CheckQr(qrStartFrame(m_instance, &start), "qrStartFrame") ||
            !CheckQr(qrAcquireFrame(m_instance), "qrAcquireFrame"))
        {
            return false;
        }
        if (sized)
        {
            return true;
        }
        if (!CheckQr(qrGetFrameReadbackRequirements(
                         m_instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE, &w, &h, &pitch, &bufSize),
                     "qrGetFrameReadbackRequirements"))
        {
            return false;
        }
        out.width = w;
        out.height = h;
        out.rowPitch = pitch;
        out.pixels.resize(size_t(bufSize));
        sized = true;
        return true;
    }

    bool MaybeRequestScenarioReadback(uint32_t w, uint32_t h, uint32_t pitch, uint64_t bufSize,
                                      ScenarioCapture &out, uint64_t &requestId, bool &requested)
    {
        QrFrameReadbackInfo rb = {};
        rb.width = w;
        rb.height = h;
        rb.rowPitch = pitch;
        rb.bufferSize = bufSize;
        rb.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
        rb.includeUi = QR_TRUE;
        rb.pDst = out.pixels.data();
        rb.frameId = QR_FRAME_ID_LATEST;
        if (!CheckQr(qrRequestFrameReadback(m_instance, &rb, &requestId), "qrRequestFrameReadback"))
        {
            return false;
        }
        requested = true;
        return true;
    }

    void AccumulateScenarioStats(double &sumSetup, double &sumScene, double &sumSubmit,
                                 double &sumGpu, uint32_t &statSamples)
    {
        QrFrameStats stats = {};
        if (qrGetFrameStatsEx(m_instance, &stats) == QR_SUCCESS && stats.cpuTimingValid)
        {
            sumSetup += stats.cpuPassMs[QR_CPU_PASS_RHI_SETUP];
            sumScene += stats.cpuPassMs[QR_CPU_PASS_SCENE];
            sumSubmit += stats.cpuPassMs[QR_CPU_PASS_RHI_SUBMIT];
            if (stats.gpuTimingValid)
            {
                sumGpu += stats.gpuFrameMs;
            }
            statSamples++;
        }
    }

    bool PollScenarioReadbackDone(uint64_t requestId, bool requested, bool &readbackDone)
    {
        if (!requested || readbackDone)
        {
            return true;
        }
        QrBool32 done = QR_FALSE;
        if (!CheckQr(qrGetFrameReadbackStatus(m_instance, requestId, &done), "qrGetFrameReadbackStatus"))
        {
            return false;
        }
        readbackDone = (done == QR_TRUE);
        return true;
    }

    bool FinalizeScenarioCapture(const char *name,
                                 bool readbackDone,
                                 uint32_t statSamples,
                                 const double (&sums)[4],
                                 double sumWall,
                                 ScenarioCapture &out) const
    {
        if (!readbackDone)
        {
            std::fprintf(stderr, "FAIL: readback never completed for %s\n", name);
            return false;
        }
        if (statSamples > 0u)
        {
            out.avgSetupMs = sums[0] / double(statSamples);
            out.avgSceneMs = sums[1] / double(statSamples);
            out.avgSubmitMs = sums[2] / double(statSamples);
            out.avgDrawWallMs = sumWall / double(statSamples);
            out.avgGpuMs = sums[3] / double(statSamples);
        }
        return s_validationErrors.load(std::memory_order_acquire) == 0u;
    }

    struct ScenarioLoopState
    {
        uint32_t w = 0u;
        uint32_t h = 0u;
        uint32_t pitch = 0u;
        uint64_t bufSize = 0u;
        uint64_t requestId = 0u;
        bool sized = false;
        bool requested = false;
        uint32_t warmupFrames = 14u;
        uint32_t measureFrames = 0u;
        double sums[4] = {};
        double sumWall = 0.0;
        uint32_t statSamples = 0u;
        bool readbackDone = false;
        uint64_t gfxStart = 0u;
        uint64_t cmpStart = 0u;
        uint64_t batchedStart = 0u;
        uint32_t steadyFrames = 0u;
        uint32_t lastFrame = 0u;
    };

    bool PrepareScenarioFrameReadback(uint32_t frame, ScenarioLoopState &st, ScenarioCapture &out)
    {
        if (frame == st.warmupFrames)
        {
            st.gfxStart = qray::rhi::RhiFrameContext::GetTotalGraphicsSubmits();
            st.cmpStart = qray::rhi::RhiFrameContext::GetTotalComputeSubmits();
            st.batchedStart = qray::rhi::RhiFrameContext::GetTotalBatchedFrames();
        }
        if (!BeginAndEnsureReadbackSize(st.sized, st.w, st.h, st.pitch, st.bufSize, out))
        {
            return false;
        }
        const bool needReadbackNow = (st.measureFrames == 0u) && !st.requested && (frame == st.warmupFrames);
        if (needReadbackNow &&
            !MaybeRequestScenarioReadback(st.w, st.h, st.pitch, st.bufSize, out, st.requestId, st.requested))
        {
            return false;
        }
        return true;
    }

    bool DrawAndRecordScenarioFrame(const ScenarioConfig &cfg,
                                    uint32_t frame,
                                    ScenarioLoopState &st,
                                    ScenarioCapture &out)
    {
        const uint64_t batchedBefore = qray::rhi::RhiFrameContext::GetTotalBatchedFrames();
        const uint32_t motionStep = cfg.movingCamera ? frame : 0u;
        if (!UploadDynamicBoxes(motionStep) ||
            !DrawSingleFrame(cfg, motionStep, st.w, st.h, st.sumWall, frame >= st.warmupFrames, 0.0f))
        {
            return false;
        }
        if (out.firstParallelFrame == UINT32_MAX &&
            qray::rhi::RhiFrameContext::GetTotalBatchedFrames() > batchedBefore)
        {
            out.firstParallelFrame = frame;
        }
        if (frame >= st.warmupFrames)
        {
            AccumulateScenarioStats(st.sums[0], st.sums[1], st.sums[2], st.sums[3], st.statSamples);
            st.steadyFrames++;
        }
        return PollScenarioReadbackDone(st.requestId, st.requested, st.readbackDone);
    }

    bool StepScenarioFrame(const ScenarioConfig &cfg,
                           uint32_t frame,
                           ScenarioLoopState &st,
                           ScenarioCapture &out)
    {
        st.lastFrame = frame;
        return PrepareScenarioFrameReadback(frame, st, out) &&
               DrawAndRecordScenarioFrame(cfg, frame, st, out);
    }

    static bool IsScenarioEarlyStop(const ScenarioLoopState &st)
    {
        return st.measureFrames == 0u && st.readbackDone && st.steadyFrames >= 4u;
    }

    bool RunScenario(const ScenarioConfig &cfg, uint32_t measureFrames, ScenarioCapture &out)
    {
        ScenarioLoopState st;
        st.measureFrames = measureFrames;
        st.readbackDone = (measureFrames > 0u);
        const uint32_t totalFrames =
            (measureFrames > 0u) ? (st.warmupFrames + measureFrames) : (st.warmupFrames + 8u);

        for (uint32_t frame = 0u; frame < totalFrames; ++frame)
        {
            if (!StepScenarioFrame(cfg, frame, st, out))
            {
                return false;
            }
            if (IsScenarioEarlyStop(st))
            {
                break;
            }
        }

        if (st.steadyFrames > 0u)
        {
            out.steadyFrames = st.steadyFrames;
            out.steadyGfxSubmits = qray::rhi::RhiFrameContext::GetTotalGraphicsSubmits() - st.gfxStart;
            out.steadyCmpSubmits = qray::rhi::RhiFrameContext::GetTotalComputeSubmits() - st.cmpStart;
            out.steadyBatchedFrames = qray::rhi::RhiFrameContext::GetTotalBatchedFrames() - st.batchedStart;
        }
        if (!FinalizeScenarioCapture(cfg.name, st.readbackDone, st.statSamples, st.sums, st.sumWall, out))
        {
            return false;
        }
        if (m_parallelEnabled && measureFrames == 0u)
        {
            return VerifyCameraCutResumesImmediately(cfg, st.lastFrame, out);
        }
        return true;
    }

    uint32_t GetValidationErrors() const { return s_validationErrors.load(std::memory_order_acquire); }

private:
    static void QRCONV PrintMessage(const char *message, void *)
    {
        if (qray::test::IsValidationErrorMessage(message))
        {
            std::fprintf(stderr, "VALIDATION ERROR: %s\n", message);
            s_validationErrors.fetch_add(1u, std::memory_order_acq_rel);
        }
        else if (s_printAllLogs && message != nullptr)
        {
            std::fprintf(stderr, "QRAY LOG: %s\n", message);
        }
    }

    bool CreateMaterials()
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

    bool UploadQuad(uint64_t uid, QrGeometryType type, QrGeometryPassThroughType passThrough,
                    const float p0[3], const float p1[3], const float p2[3], const float p3[3],
                    const float normal[3], QrMaterial mat, const QrTransform &xform)
    {
        const QrVertex verts[4] = {
            { { p0[0], p0[1], p0[2] }, 0u, { normal[0], normal[1], normal[2] }, 0u, { 0.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 0u, 0u, {} },
            { { p1[0], p1[1], p1[2] }, 0u, { normal[0], normal[1], normal[2] }, 0u, { 4.0f, 0.0f }, {}, {}, 0xFFFFFFFFu, 0u, 0u, {} },
            { { p2[0], p2[1], p2[2] }, 0u, { normal[0], normal[1], normal[2] }, 0u, { 4.0f, 4.0f }, {}, {}, 0xFFFFFFFFu, 0u, 0u, {} },
            { { p3[0], p3[1], p3[2] }, 0u, { normal[0], normal[1], normal[2] }, 0u, { 0.0f, 4.0f }, {}, {}, 0xFFFFFFFFu, 0u, 0u, {} },
        };
        const uint32_t indices[6] = { 0u, 1u, 2u, 0u, 2u, 3u };

        QrGeometryUploadInfo geom = {};
        geom.uniqueID = uid;
        geom.flags = 0u;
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
        geom.defaultMetallicity = 0.0f;
        geom.transform = xform;
        return CheckQr(qrUploadGeometry(m_instance, &geom), "qrUploadGeometry");
    }

    bool UploadStaticScene()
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

        if (!UploadQuad(10u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, f0, f1, f2, f3, nUp, m_checkerMat, id) ||
            !UploadQuad(11u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, w0, w1, w2, w3, nBack, m_checkerMat, id) ||
            !UploadQuad(12u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, l0, l1, l2, l3, nRight, m_checkerMat, id) ||
            !UploadQuad(13u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, r0, r1, r2, r3, nLeft, m_checkerMat, id) ||
            !UploadQuad(14u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, c0, c1, c2, c3, nDown, m_accentMat, id) ||
            !UploadQuad(15u, QR_GEOMETRY_TYPE_STATIC, QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT, p0, p1, p2, p3, nUp, m_checkerMat, id))
        {
            return false;
        }

        QrDirectionalLightUploadInfo sun = {};
        sun.uniqueID = 100u;
        sun.color = { 4.0f, 3.6f, 3.1f };
        sun.direction = { -0.45f, 0.35f, -0.82f };
        sun.angularDiameterDegrees = 0.6f;

        QrSphericalLightUploadInfo point = {};
        point.uniqueID = 101u;
        point.color = { { 18.0f, 13.0f, 8.0f } };
        point.position = { 3.5f, 0.5f, 2.8f };
        point.radius = 0.25f;
        point.normal = { 0.0f, 0.0f, -1.0f };

        QrPolygonalLightUploadInfo poly = {};
        poly.uniqueID = 102u;
        poly.color = { 3.0f, 5.0f, 8.0f };
        poly.positions[0] = { 4.0f, 1.5f, 4.2f };
        poly.positions[1] = { 5.5f, 1.5f, 4.2f };
        poly.positions[2] = { 4.8f, 3.0f, 4.2f };

        if (!CheckQr(qrUploadDirectionalLight(m_instance, &sun), "sun") ||
            !CheckQr(qrUploadSphericalLight(m_instance, &point), "point") ||
            !CheckQr(qrUploadPolygonalLight(m_instance, &poly), "poly") ||
            !CheckQr(qrSubmitStaticGeometries(m_instance), "qrSubmitStaticGeometries"))
        {
            return false;
        }

        const uint8_t skyVisBit = 1u;
        QrClusterSkyVisibilityUploadInfo skyVis = {};
        skyVis.numClusters = 1u;
        skyVis.pClusterSkyVisibility = &skyVisBit;
        return CheckQr(qrUploadClusterSkyVisibility(m_instance, &skyVis), "qrUploadClusterSkyVisibility");
    }

    bool UploadDynamicBoxes(uint32_t motionStep)
    {
        const float dx = std::sin(float(motionStep) * 0.18f) * 0.45f;
        const float dy = std::cos(float(motionStep) * 0.14f) * 0.35f;
        const QrTransform xform = MakeTranslationTransform(4.5f + dx, 1.6f + dy, 0.9f);
        const float p0[3] = { -0.5f, -0.5f, 0.0f }, p1[3] = { 0.5f, -0.5f, 0.0f };
        const float p2[3] = { 0.5f, -0.5f, 1.0f }, p3[3] = { -0.5f, -0.5f, 1.0f };
        const float p4[3] = { -0.5f, -0.5f, 1.0f }, p5[3] = { 0.5f, -0.5f, 1.0f };
        const float p6[3] = { 0.5f, 0.5f, 1.0f }, p7[3] = { -0.5f, 0.5f, 1.0f };
        const float nSide[3] = { 0.0f, -1.0f, 0.0f };
        const float nTop[3] = { 0.0f, 0.0f, 1.0f };
        return UploadQuad(1001u, QR_GEOMETRY_TYPE_DYNAMIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                          p0, p1, p2, p3, nSide, m_accentMat, xform) &&
               UploadQuad(1002u, QR_GEOMETRY_TYPE_DYNAMIC, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                          p4, p5, p6, p7, nTop, m_checkerMat, xform);
    }

    struct FrameDrawParams
    {
        QrDrawFrameRenderResolutionParams res = {};
        QrDrawFrameSkyParams sky = {};
        QrDrawFrameTexturesParams tex = {};
        QrDrawFrameTonemappingParams tm = {};
        QrDrawFrameBloomParams bloom = {};
        QrDrawFrameReflectRefractParams refl = {};
        QrDrawFrameIlluminationParams illum = {};
    };

    static void PopulateFrameDrawParams(const ScenarioConfig &cfg, uint32_t w, uint32_t h, FrameDrawParams &p)
    {
        p.res.upscaleTechnique = QR_RENDER_UPSCALE_TECHNIQUE_NEAREST;
        p.res.sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        p.res.resolutionMode = QR_RENDER_RESOLUTION_MODE_CUSTOM;
        p.res.customRenderSize = { w, h };

        p.sky.skyType = QR_SKY_TYPE_PROCEDURAL;
        p.sky.skyColorDefault = { 0.25f, 0.45f, 0.75f };
        p.sky.skyColorMultiplier = 1.0f;
        p.sky.skyColorSaturation = 1.0f;
        p.sky.sunDiscColor = { 1.0f, 0.92f, 0.8f };
        p.sky.sunDiscSize = 0.8f;
        p.sky.skyLightMultiplier = 1.0f;
        p.sky.skyNee = QR_TRUE;
        p.sky.godRaysEnabled = QR_TRUE;
        p.sky.godRaysIntensity = 0.6f;
        p.sky.godRaysQuality = 1u;
        float *clouds = &p.sky.skyCubemapRotationTransform.matrix[0][0];
        clouds[0] = 1.0f; clouds[1] = 1.0f; clouds[2] = 1.0f;
        clouds[3] = 0.55f; clouds[4] = 0.6f; clouds[5] = 0.02f;
        clouds[6] = 1.0f; clouds[7] = 1200.0f; clouds[8] = 400.0f;
        p.sky.skyCloudsQuality = 1u;

        p.tex.dynamicSamplerFilter = QR_SAMPLER_FILTER_LINEAR;
        p.tex.normalMapStrength = 1.0f;
        p.tex.emissionMapBoost = 1.0f;
        p.tex.emissionMaxScreenColor = 4.0f;
        p.tex.minRoughness = 0.05f;
        for (float &scale : p.tex.lightStyleScales)
        {
            scale = 1.0f;
        }

        p.tm.minLogLuminance = -8.0f;
        p.tm.maxLogLuminance = 4.0f;
        p.tm.luminanceWhitePoint = 4.0f;
        p.tm.tonemapPower = 1.0f;
        p.tm.highlightDesaturation = 0.1f;
        p.tm.chromaPreservation = 0.8f;
        p.tm.exposureSpeedUp = 1.0f;
        p.tm.exposureSpeedDown = 1.0f;
        p.tm.exposureHighPercentile = 100.0f;
        p.tm.minAdaptedLuminance = 0.18f;
        p.tm.maxAdaptedLuminance = 0.18f;
        p.tm.tonemapType = QR_TONEMAP_MODE_AGX;

        p.bloom.bloomIntensity = 0.0f;
        p.bloom.inputThreshold = 1.0f;
        p.bloom.bloomEmissionMultiplier = 1.0f;

        p.refl.maxReflectRefractDepth = 1u;
        p.refl.indexOfRefractionGlass = 1.5f;
        p.refl.indexOfRefractionWater = 1.33f;
        p.refl.waterWaveSpeed = 0.6f;
        p.refl.waterWaveNormalStrength = 1.0f;
        p.refl.waterWaveTextureDerivativesMultiplier = 1.0f;
        p.refl.waterTextureAreaScale = 2.0f;
        p.refl.waterColor = { 0.4f, 0.7f, 0.8f };
        p.refl.acidColor = { 0.2f, 0.8f, 0.2f };

        p.illum.idTech8Configured = QR_TRUE;
        p.illum.maxBounceShadows = 1u;
        p.illum.enableSecondBounceForIndirect = QR_TRUE;
        p.illum.cellWorldSize = 2.0f;
        p.illum.directDiffuseSensitivityToChange = 0.5f;
        p.illum.indirectDiffuseSensitivityToChange = 0.5f;
        p.illum.specularSensitivityToChange = 0.5f;
        p.illum.q2DepthGradMode = 1u;
        p.illum.neeLightSamples = 1u;
        p.illum.restirEnabled = 0u;
        p.illum.restirCandidates = 8u;
        p.illum.giBounceRays = 1.0f;
        p.illum.denoiserEnabled = QR_TRUE;
        p.illum.fixedAlbedo = cfg.fixedAlbedo;
        p.illum.lightGridEnabled = 1u;
        p.illum.lightVolumeEnabled = 1u;
        p.illum.lightVolumeWeight = 0.25f;
        p.illum.lightVolumeRays = 16u;
        p.illum.radianceCacheEnabled = 1u;
        p.illum.radianceCacheCellSize = 0.25f;
        p.illum.radianceCacheLodDistance = 25.6f;
        p.illum.radianceCacheAge = 30.0f;
        p.illum.radianceCacheSplitEnabled = 1u;
        p.illum.transparencyFroxelEnabled = 1u;
        p.illum.transparencyFroxelQuality = 1u;
        p.illum.transparencyFroxelBlend = 1.0f;
        p.illum.finalGatherEnabled = 1u;
        p.illum.finalGatherQuality = 0u;
        p.illum.ssdoEnabled = 1u;
        p.illum.ssdoStrength = 1.0f;
        p.illum.ssdoRadius = 0.45f;
        p.illum.asyncComputeEnabled = cfg.asyncCompute ? 1u : 0u;
    }

    bool VerifyCameraCutResumesImmediately(const ScenarioConfig &cfg,
                                           uint32_t lastFrame,
                                           ScenarioCapture &out)
    {
        bool sized = true;
        uint32_t w = out.width;
        uint32_t h = out.height;
        uint32_t pitch = out.rowPitch;
        uint64_t bufSize = uint64_t(out.pixels.size());
        double ignoredWall = 0.0;
        const uint32_t cutStep = cfg.movingCamera ? (lastFrame + 1u) : 0u;
        const uint64_t beforeCut = qray::rhi::RhiFrameContext::GetTotalBatchedFrames();
        if (!BeginAndEnsureReadbackSize(sized, w, h, pitch, bufSize, out) ||
            !UploadDynamicBoxes(cutStep) ||
            !DrawSingleFrame(cfg, cutStep, w, h, ignoredWall, false, -3.0f))
        {
            return false;
        }
        const uint64_t cutDelta = qray::rhi::RhiFrameContext::GetTotalBatchedFrames() - beforeCut;
        if (cutDelta != 0u)
        {
            std::fprintf(stderr, "FAIL [%s]: camera-cut resetHistory frame expected serial, got %llu batched\n",
                         cfg.name, static_cast<unsigned long long>(cutDelta));
            return false;
        }

        const uint32_t nextStep = cfg.movingCamera ? (lastFrame + 2u) : 0u;
        const uint64_t beforeNext = qray::rhi::RhiFrameContext::GetTotalBatchedFrames();
        if (!BeginAndEnsureReadbackSize(sized, w, h, pitch, bufSize, out) ||
            !UploadDynamicBoxes(nextStep) ||
            !DrawSingleFrame(cfg, nextStep, w, h, ignoredWall, false, -3.0f))
        {
            return false;
        }
        const uint64_t nextDelta = qray::rhi::RhiFrameContext::GetTotalBatchedFrames() - beforeNext;
        if (nextDelta != 1u)
        {
            std::fprintf(stderr, "FAIL [%s]: frame after camera-cut did not resume parallel immediately (%llu batched)\n",
                         cfg.name, static_cast<unsigned long long>(nextDelta));
            return false;
        }
        return s_validationErrors.load(std::memory_order_acquire) == 0u;
    }

    bool DrawSingleFrame(const ScenarioConfig &cfg, uint32_t motionStep, uint32_t w, uint32_t h,
                         double &sumWallMs, bool accumulateWall, float cameraCutOffsetX)
    {
        const float t = float(motionStep) * 0.08f;
        const float eye[3] = { -1.8f + t * 0.6f + cameraCutOffsetX, -0.8f + std::sin(t) * 0.3f, 2.0f };
        const float target[3] = { 5.0f, 0.2f + std::sin(t * 0.7f) * 0.4f, 1.1f };
        float view[16] = {};
        LookAtRhZUp(eye, target, view);

        FrameDrawParams params = {};
        PopulateFrameDrawParams(cfg, w, h, params);

        QrDrawFrameInfo draw = {};
        std::memcpy(draw.view, view, sizeof(view));
        draw.worldUpVector = { { 0.0f, 0.0f, 1.0f } };
        draw.fovYRadians = 1.0471975512f;
        draw.cameraNear = 0.1f;
        draw.cameraFar = 200.0f;
        draw.rayLength = 200.0f;
        draw.rayCullMaskWorld = QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT | QR_DRAW_FRAME_RAY_CULL_SKY_BIT;
        draw.currentTime = 1.0 + double(motionStep) * 0.016;
        draw.disableEyeAdaptation = QR_TRUE;
        draw.pRenderResolutionParams = &params.res;
        draw.pSkyParams = &params.sky;
        draw.pTexturesParams = &params.tex;
        draw.pTonemappingParams = &params.tm;
        draw.pBloomParams = &params.bloom;
        draw.pReflectRefractParams = &params.refl;
        draw.pIlluminationParams = &params.illum;
        draw.enableCpuProfiling = QR_TRUE;

        const auto t0 = std::chrono::steady_clock::now();
        const QrResult resCode = qrDrawFrame(m_instance, &draw);
        const auto t1 = std::chrono::steady_clock::now();
        if (accumulateWall)
        {
            sumWallMs += std::chrono::duration<double, std::milli>(t1 - t0).count();
        }
        return CheckQr(resCode, "qrDrawFrame");
    }

    TestWindow m_window;
    std::string m_shaderDir;
    bool m_parallelEnabled = false;
    const char *m_validationConfigPath = nullptr;
    QrInstance m_instance = nullptr;
    QrMaterial m_checkerMat = QR_NO_MATERIAL;
    QrMaterial m_accentMat = QR_NO_MATERIAL;
    static inline std::atomic<uint32_t> s_validationErrors{ 0u };
    static inline bool s_printAllLogs = true;
};

struct ImageDiffMetrics
{
    double   mae = 0.0;
    double   meanA = 0.0;
    double   meanB = 0.0;
    double   relMeanDiff = 0.0;
    uint32_t maxDiff = 0u;
};

bool ValidateParityExtents(const char *name,
                           const ScenarioCapture &single,
                           const ScenarioCapture &parallel)
{
    if (single.width != parallel.width || single.height != parallel.height ||
        single.pixels.size() != parallel.pixels.size() || single.pixels.empty())
    {
        std::fprintf(stderr, "FAIL [%s]: extent/size mismatch\n", name);
        return false;
    }
    return true;
}

ImageDiffMetrics ComputeImageDiffMetrics(const ScenarioCapture &single,
                                         const ScenarioCapture &parallel)
{
    uint64_t diffSum = 0u;
    uint64_t sumA = 0u;
    uint64_t sumB = 0u;
    uint32_t maxDiff = 0u;
    const size_t pixelCount = size_t(single.width) * single.height;

    for (uint32_t y = 0u; y < single.height; ++y)
    {
        const uint8_t *rowA = single.pixels.data() + size_t(y) * single.rowPitch;
        const uint8_t *rowB = parallel.pixels.data() + size_t(y) * parallel.rowPitch;
        for (uint32_t x = 0u; x < single.width; ++x)
        {
            for (uint32_t c = 0u; c < 3u; ++c)
            {
                const uint32_t a = rowA[x * 4u + c];
                const uint32_t b = rowB[x * 4u + c];
                const uint32_t d = uint32_t(std::abs(int(a) - int(b)));
                diffSum += d;
                sumA += a;
                sumB += b;
                maxDiff = std::max(maxDiff, d);
            }
        }
    }

    const double channels = double(pixelCount) * 3.0;
    ImageDiffMetrics m;
    m.mae = double(diffSum) / channels;
    m.meanA = double(sumA) / channels;
    m.meanB = double(sumB) / channels;
    m.relMeanDiff = (m.meanA > 1e-6) ? (std::fabs(m.meanA - m.meanB) / m.meanA) : std::fabs(m.meanA - m.meanB);
    m.maxDiff = maxDiff;
    return m;
}

bool VerifyImageParity(const char *name,
                       const ScenarioCapture &single,
                       const ScenarioCapture &parallel,
                       bool requireBitExact)
{
    if (!ValidateParityExtents(name, single, parallel))
    {
        return false;
    }

    const ImageDiffMetrics m = ComputeImageDiffMetrics(single, parallel);
    const bool bitExact = (m.mae == 0.0 && m.maxDiff == 0u);
    std::printf("Parity [%s]: MAE=%.4f/255 maxDiff=%u meanA=%.2f meanB=%.2f relDiff=%.4f%%%s\n",
                name, m.mae, m.maxDiff, m.meanA, m.meanB, m.relMeanDiff * 100.0,
                bitExact ? " [BIT-EXACT]" : "");

    if (m.meanA < 5.0 || m.meanB < 5.0)
    {
        std::fprintf(stderr, "FAIL [%s]: dark/blank frame detected (meanA=%.2f meanB=%.2f)\n", name, m.meanA, m.meanB);
        return false;
    }
    if (requireBitExact && !bitExact)
    {
        std::fprintf(stderr, "FAIL [%s]: expected bit-exact parity (MAE=0.0000, maxDiff=0), got MAE=%.4f maxDiff=%u\n",
                     name, m.mae, m.maxDiff);
        return false;
    }
    if (m.mae >= 1.5 || m.relMeanDiff >= 0.01)
    {
        std::fprintf(stderr, "FAIL [%s]: MAE=%.4f (limit 1.5) relDiff=%.4f%% (limit 1%%)\n",
                     name, m.mae, m.relMeanDiff * 100.0);
        return false;
    }
    return true;
}

bool VerifyParallelSubmitBudget(const ScenarioConfig &cfg, const ScenarioCapture &capParallel)
{
    std::printf("Parallel [%s]: firstParallelFrame=%u steadyBatched=%llu/%u\n",
                cfg.name, capParallel.firstParallelFrame,
                static_cast<unsigned long long>(capParallel.steadyBatchedFrames),
                capParallel.steadyFrames);
    if (capParallel.firstParallelFrame != 2u ||
        capParallel.steadyBatchedFrames != capParallel.steadyFrames)
    {
        std::fprintf(stderr,
                     "FAIL [%s]: expected immediate parallel recording (first=2, steady=%u/%u), got first=%u steady=%llu/%u\n",
                     cfg.name, capParallel.steadyFrames, capParallel.steadyFrames,
                     capParallel.firstParallelFrame,
                     static_cast<unsigned long long>(capParallel.steadyBatchedFrames),
                     capParallel.steadyFrames);
        return false;
    }

    const uint64_t maxGfxPerFrame = cfg.asyncCompute ? 3u : 2u;
    const uint64_t maxCmpPerFrame = cfg.asyncCompute ? 1u : 0u;
    const double gfxPerFrame = (capParallel.steadyFrames > 0u)
        ? double(capParallel.steadyGfxSubmits) / double(capParallel.steadyFrames)
        : 0.0;
    const double cmpPerFrame = (capParallel.steadyFrames > 0u)
        ? double(capParallel.steadyCmpSubmits) / double(capParallel.steadyFrames)
        : 0.0;
    std::printf("Submits [%s]: parallel %.2f gfx/f, %.2f cmp/f (over %u frames)\n",
                cfg.name, gfxPerFrame, cmpPerFrame, capParallel.steadyFrames);
    if (capParallel.steadyFrames == 0u ||
        capParallel.steadyGfxSubmits > uint64_t(capParallel.steadyFrames) * maxGfxPerFrame ||
        capParallel.steadyCmpSubmits > uint64_t(capParallel.steadyFrames) * maxCmpPerFrame)
    {
        std::fprintf(stderr, "FAIL [%s]: submit count exceeded limit (%llu gfx / %llu cmp over %u frames; max %llu gfx/f, %llu cmp/f)\n",
                     cfg.name,
                     static_cast<unsigned long long>(capParallel.steadyGfxSubmits),
                     static_cast<unsigned long long>(capParallel.steadyCmpSubmits),
                     capParallel.steadyFrames,
                     static_cast<unsigned long long>(maxGfxPerFrame),
                     static_cast<unsigned long long>(maxCmpPerFrame));
        return false;
    }
    return true;
}

bool RunParityScenarioPair(const std::string &shaderDir,
                           const char *validationConfigPath,
                           const ScenarioConfig &cfg)
{
    ScenarioCapture capSingle;
    ScenarioCapture capParallel;
    {
        ParitySceneRunner singleRunner(shaderDir, false, validationConfigPath);
        if (!singleRunner.Init() || !singleRunner.RunScenario(cfg, 0u, capSingle))
        {
            std::fprintf(stderr, "FAIL: single-list run failed in %s\n", cfg.name);
            return false;
        }
    }
    {
        ParitySceneRunner parallelRunner(shaderDir, true, validationConfigPath);
        if (!parallelRunner.Init() || !parallelRunner.RunScenario(cfg, 0u, capParallel))
        {
            std::fprintf(stderr, "FAIL: parallel run failed in %s\n", cfg.name);
            return false;
        }
    }
    if (!VerifyImageParity(cfg.name, capSingle, capParallel, !cfg.asyncCompute))
    {
        return false;
    }
    return VerifyParallelSubmitBudget(cfg, capParallel);
}

bool RunParitySuite(const std::string &shaderDir, const char *validationConfigPath)
{
    const std::array<ScenarioConfig, 6> scenarios = {{
        { "textured_static_async_on",    false, 0.0f, true },
        { "textured_moving_async_on",    true,  0.0f, true },
        { "gray_albedo_static_async_on", false, 0.5f, true },
        { "gray_albedo_moving_async_on", true,  0.5f, true },
        { "textured_static_async_off",   false, 0.0f, false },
        { "textured_moving_async_off",   true,  0.0f, false },
    }};

    for (const ScenarioConfig &cfg : scenarios)
    {
        if (!RunParityScenarioPair(shaderDir, validationConfigPath, cfg))
        {
            return false;
        }
    }
    return true;
}

bool RunBenchSuite(const std::string &shaderDir, uint32_t benchFrames)
{
    const ScenarioConfig cfg = { "bench_moving_async_on", true, 0.0f, true };
    ScenarioCapture singleCap;
    ScenarioCapture parallelCap;

    {
        ParitySceneRunner singleRunner(shaderDir, false, nullptr);
        if (!singleRunner.Init() || !singleRunner.RunScenario(cfg, benchFrames, singleCap))
        {
            return false;
        }
    }
    {
        ParitySceneRunner parallelRunner(shaderDir, true, nullptr);
        if (!parallelRunner.Init() || !parallelRunner.RunScenario(cfg, benchFrames, parallelCap))
        {
            return false;
        }
    }

    std::printf("BENCH (%u frames): single [setup=%.3f ms scene=%.3f ms submit=%.3f ms drawWall=%.3f ms gpu=%.3f ms]\n",
                benchFrames, singleCap.avgSetupMs, singleCap.avgSceneMs,
                singleCap.avgSubmitMs, singleCap.avgDrawWallMs, singleCap.avgGpuMs);
    std::printf("BENCH (%u frames): parallel [setup=%.3f ms scene=%.3f ms submit=%.3f ms drawWall=%.3f ms gpu=%.3f ms]\n",
                benchFrames, parallelCap.avgSetupMs, parallelCap.avgSceneMs,
                parallelCap.avgSubmitMs, parallelCap.avgDrawWallMs, parallelCap.avgGpuMs);
    return true;
}

} // namespace

int main(int argc, char **argv)
{
    try
    {
        if (argc < 2)
        {
            std::fprintf(stderr, "usage: %s <shader-dir> [--bench N]\n", argv[0]);
            return 2;
        }

        const std::string shaderDir = argv[1];
        uint32_t benchFrames = 0u;
        for (int i = 2; i + 1 < argc; ++i)
        {
            if (std::strcmp(argv[i], "--bench") == 0)
            {
                benchFrames = uint32_t(std::max(0, std::atoi(argv[i + 1])));
            }
        }

        if (benchFrames > 0u)
        {
            return RunBenchSuite(shaderDir, benchFrames) ? 0 : 1;
        }

        qray::test::ScopedVulkanValidationConfig validation("parallel_cmd_rec");

        if (!RunSuiteAFrameContextAndRecorder())
        {
            return 1;
        }
        if (!RunParitySuite(shaderDir, validation.ConfigPath()))
        {
            return 1;
        }
        std::printf("PASS: ParallelCommandRecordingGpu\n");
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "FAIL: unhandled exception: %s\n", ex.what());
        return 1;
    }
}
