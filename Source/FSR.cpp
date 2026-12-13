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

#include "FSR.h"

#include <ffx_api.h>
#include <ffx_upscale.h>
#include <vk/ffx_api_vk.h>

#include "FfxApiLoader.h"
#include "RenderResolutionHelper.h"
#include "QrException.h"

#ifdef _WIN32
#include <Windows.h>
#endif
#include <cstdio>
#include <vector>

#ifndef _WIN32
static void OutputDebugStringA(const char *text)
{
    fputs(text, stderr);
}
#endif

namespace
{
    void FsrMessageCallback(uint32_t type, const wchar_t* msg)
    {
        char buf[512];
#ifdef _WIN32
        snprintf(buf, sizeof(buf), "[FSR] type=%u: %S\n", type, msg);
        OutputDebugStringA(buf);
#else
        snprintf(buf, sizeof(buf), "[FSR] type=%u: %ls\n", type, msg);
        fputs(buf, stderr);
#endif
    }

    FfxApiSurfaceFormat MapVkFormat(VkFormat fmt)
    {
        struct FormatMapping
        {
            VkFormat vkFormat;
            FfxApiSurfaceFormat ffxFormat;
        };

        static const FormatMapping mappings[] =
        {
            { VK_FORMAT_R16G16B16A16_SFLOAT,        FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT },
            { VK_FORMAT_R32G32B32A32_SFLOAT,        FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT },
            { VK_FORMAT_R32G32_SFLOAT,              FFX_API_SURFACE_FORMAT_R32G32_FLOAT },
            { VK_FORMAT_R32_SFLOAT,                 FFX_API_SURFACE_FORMAT_R32_FLOAT },
            { VK_FORMAT_R16G16_SFLOAT,              FFX_API_SURFACE_FORMAT_R16G16_FLOAT },
            { VK_FORMAT_R16_SFLOAT,                 FFX_API_SURFACE_FORMAT_R16_FLOAT },
            { VK_FORMAT_R8G8B8A8_UNORM,             FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM },
            { VK_FORMAT_R8_UNORM,                   FFX_API_SURFACE_FORMAT_R8_UNORM },
            { VK_FORMAT_B8G8R8A8_UNORM,             FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM },
            { VK_FORMAT_B10G11R11_UFLOAT_PACK32,    FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT },
            { VK_FORMAT_A2B10G10R10_UNORM_PACK32,   FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM },
            { VK_FORMAT_R16G16_UINT,                FFX_API_SURFACE_FORMAT_R16G16_UINT },
        };

        for (const FormatMapping &mapping : mappings)
        {
            if (mapping.vkFormat == fmt)
            {
                return mapping.ffxFormat;
            }
        }

        return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }

    constexpr qray::FramebufferImageIndex OUTPUT_IMAGE_INDEX = qray::FB_IMAGE_INDEX_UPSCALED_PING;

    FfxApiResource ToFfxApiResource(
        qray::FramebufferImageIndex fbImage, uint32_t frameIndex,
        const qray::Framebuffers& framebuffers,
        const qray::ResolutionState& resolutionState)
    {
        auto [image, view, format, sz] = framebuffers.GetImageHandles(fbImage, frameIndex, resolutionState);
        const bool isOutput = fbImage == OUTPUT_IMAGE_INDEX;

        FfxApiResource res = {};
        res.resource = (void*)image;
        res.description.type     = FFX_API_RESOURCE_TYPE_TEXTURE2D;
        res.description.format   = MapVkFormat(format);
        res.description.width    = sz.width;
        res.description.height   = sz.height;
        res.description.depth    = 1;
        res.description.mipCount = 1;
        res.description.flags    = FFX_API_RESOURCE_FLAGS_NONE;
        res.description.usage    = isOutput ? FFX_API_RESOURCE_USAGE_UAV : FFX_API_RESOURCE_USAGE_READ_ONLY;
        res.state                = isOutput ? FFX_API_RESOURCE_STATE_UNORDERED_ACCESS : FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
        return res;
    }

    bool IsValidReactiveMask(const qray::FidelityFX::FsrReactiveMask *pReactiveMask)
    {
        return pReactiveMask != nullptr &&
               pReactiveMask->image != VK_NULL_HANDLE &&
               pReactiveMask->width > 0 &&
               pReactiveMask->height > 0 &&
               MapVkFormat(pReactiveMask->format) != FFX_API_SURFACE_FORMAT_UNKNOWN;
    }

    FfxApiResource ToReactiveFfxResource(const qray::FidelityFX::FsrReactiveMask &reactiveMask)
    {
        FfxApiResource res = {};
        res.resource = (void *)reactiveMask.image;
        res.description.type = FFX_API_RESOURCE_TYPE_TEXTURE2D;
        res.description.format = MapVkFormat(reactiveMask.format);
        res.description.width = reactiveMask.width;
        res.description.height = reactiveMask.height;
        res.description.depth = 1;
        res.description.mipCount = 1;
        res.description.flags = FFX_API_RESOURCE_FLAGS_NONE;
        res.description.usage = FFX_API_RESOURCE_USAGE_READ_ONLY;
        res.state = FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
        return res;
    }

    VkImageMemoryBarrier2 MakeFsrBarrier(VkImage image, bool isOutput, bool isBackwards)
    {
        VkImageMemoryBarrier2 b = {};
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        b.srcStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask = isOutput ? VK_ACCESS_2_SHADER_WRITE_BIT : VK_ACCESS_2_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout = isOutput ? VK_IMAGE_LAYOUT_GENERAL : VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = image;
        b.subresourceRange.aspectMask = VK_IMAGE_ASPECT_COLOR_BIT;
        b.subresourceRange.baseMipLevel = 0;
        b.subresourceRange.levelCount = 1;
        b.subresourceRange.baseArrayLayer = 0;
        b.subresourceRange.layerCount = 1;

        if (isBackwards)
        {
            std::swap(b.srcStageMask, b.dstStageMask);
            std::swap(b.srcAccessMask, b.dstAccessMask);
            std::swap(b.oldLayout, b.newLayout);
            std::swap(b.srcQueueFamilyIndex, b.dstQueueFamilyIndex);
        }

        return b;
    }

    void InsertFsrBarriers(
        VkCommandBuffer cmd,
        uint32_t frameIndex,
        const qray::Framebuffers &framebuffers,
        VkImage reactiveImage,
        bool isBackwards)
    {
        using FI = qray::FramebufferImageIndex;
        static constexpr FI kBaseImages[4] =
        {
            FI::FB_IMAGE_INDEX_FINAL,
            FI::FB_IMAGE_INDEX_DEPTH_NDC,
            FI::FB_IMAGE_INDEX_MOTION_DLSS,
            OUTPUT_IMAGE_INDEX
        };

        VkImageMemoryBarrier2 barriers[5];
        uint32_t barrierCount = 0;
        for (FI fbImage : kBaseImages)
        {
            barriers[barrierCount++] = MakeFsrBarrier(
                framebuffers.GetImage(fbImage, frameIndex),
                fbImage == OUTPUT_IMAGE_INDEX,
                isBackwards);
        }

        if (reactiveImage != VK_NULL_HANDLE)
        {
            barriers[barrierCount++] = MakeFsrBarrier(reactiveImage, false, isBackwards);
        }

        VkDependencyInfoKHR depInfo = {};
        depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO_KHR;
        depInfo.imageMemoryBarrierCount = barrierCount;
        depInfo.pImageMemoryBarriers = barriers;

        qray::svkCmdPipelineBarrier2KHR(cmd, &depInfo);
    }

    void LogFirstDispatchIfNeeded(
        bool &loggedFirstDispatch,
        qray::UserPrint *pUserPrint,
        const qray::ResolutionState &resolutionState,
        uint32_t displayWidth,
        uint32_t displayHeight,
        const qray::FidelityFX::FsrApplyParams &params)
    {
        if (loggedFirstDispatch)
        {
            return;
        }

        loggedFirstDispatch = true;

        char buf[256];
        snprintf(buf, sizeof(buf),
            "FSR: upscale dispatch %ux%u -> %ux%u (jitter %.3f, %.3f, reset=%d)",
            resolutionState.renderWidth, resolutionState.renderHeight,
            displayWidth, displayHeight,
            (double)params.jitterOffset.data[0], (double)params.jitterOffset.data[1],
            params.resetAccumulation ? 1 : 0);
        OutputDebugStringA(buf);
        if (pUserPrint)
        {
            pUserPrint->Print(buf);
        }
    }
}

struct qray::FidelityFX::FSR::FfxState
{
    VkDeviceContext                     deviceContext = {};
    ffxCreateBackendVKDesc              backendDesc = {};
    ffxCreateBackendVKDesc_DEPRECATED   legacyBackendDesc = {};
    ffxOverrideVersion                  overrideDesc = {};
    ffxCreateContextDescUpscaleVersion  versionDesc = {};
    ffxCreateContextDescUpscale         upscaleDesc = {};
};

namespace
{
    const qray::FidelityFX::FfxApiFunctions *Ffx()
    {
        return qray::FidelityFX::FfxApiLoader::Instance().Get();
    }

    void LogFfxSearchOnce(qray::UserPrint *pUserPrint)
    {
        static bool logged = false;
        if (logged)
        {
            return;
        }
        logged = true;
        for (const std::string &line : qray::FidelityFX::FfxApiLoader::Instance().GetSearchLog())
        {
            OutputDebugStringA((line + "\n").c_str());
            if (pUserPrint)
            {
                pUserPrint->Print(line.c_str());
            }
        }
    }
}

bool qray::FidelityFX::FSR::IsFsrTechnique(QrRenderUpscaleTechnique technique)
{
    return technique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3 || technique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4;
}

qray::FidelityFX::FSR::FSR(VkDevice _device, VkPhysicalDevice _physDevice, UserPrint* pUserPrint)
    : m_device(_device)
    , m_physDevice(_physDevice)
    , m_pUserPrint(pUserPrint)
    , m_context(nullptr)
    , m_requestedTechnique(QR_RENDER_UPSCALE_TECHNIQUE_LINEAR)
    , m_renderWidth(0)
    , m_renderHeight(0)
    , m_displayWidth(0)
    , m_displayHeight(0)
    , m_hasSize(false)
    , m_loggedFirstDispatch(false)
    , m_hdrDisplayActive(false)
    , m_historyResetPending(true)
    , m_contextGeneration(0)
    , m_ffx(std::make_unique<FfxState>())
{
    m_ffx->deviceContext.vkDevice = m_device;
    m_ffx->deviceContext.vkPhysicalDevice = m_physDevice;
    m_ffx->deviceContext.vkDeviceProcAddr = vkGetDeviceProcAddr;
    LogFfxSearchOnce(m_pUserPrint);
}

qray::FidelityFX::FSR::~FSR()
{
    DestroyContext(true);
}

void qray::FidelityFX::FSR::Log(const char *message) const
{
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
    if (m_pUserPrint)
    {
        m_pUserPrint->Print(message);
    }
}

void qray::FidelityFX::FSR::SetHdrDisplayActive(bool active)
{
    if (m_hdrDisplayActive == active)
    {
        return;
    }
    m_hdrDisplayActive = active;
    EnsureContext();
}

void qray::FidelityFX::FSR::SetUpscaleVersion(QrRenderUpscaleTechnique technique)
{
    if (technique != m_requestedTechnique)
    {
        // A different technique may resolve to the same provider (e.g. FSR 4 requested on hardware
        // that only offers 3.x); EnsureContext compares the resolved provider, not the enum.
        m_requestedTechnique = technique;
        m_failedKey = {};
    }
    EnsureContext();
}

void qray::FidelityFX::FSR::OnFramebuffersSizeChange(const ResolutionState& resolutionState)
{
    m_renderWidth  = resolutionState.renderWidth;
    m_renderHeight = resolutionState.renderHeight;
    m_displayWidth  = resolutionState.upscaledWidth;
    m_displayHeight = resolutionState.upscaledHeight;
    m_hasSize = true;
    EnsureContext();
}

std::vector<qray::FidelityFX::FfxProviderVersion> qray::FidelityFX::FSR::QueryVersions() const
{
    // The provider set of a process does not change at run time (the library is loaded once), so
    // the query result is cached: availability checks may run every frame.
    if (m_versionsQueried)
    {
        return m_versionCache;
    }

    std::vector<FfxProviderVersion> result;
    const FfxApiFunctions *ffx = Ffx();
    if (ffx == nullptr)
    {
        m_versionsQueried = true;
        return result;
    }

    // The device context lets the AMD loader (and driver-side providers) filter the providers by
    // what this GPU supports: an ML provider is only listed where it can run.
    VkDeviceContext deviceContext = m_ffx->deviceContext;

    ffxQueryDescGetVersions q = {};
    q.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    q.device         = &deviceContext;
    uint64_t count   = 0;
    q.outputCount    = &count;

    if (ffx->query(nullptr, &q.header) != FFX_API_RETURN_OK || count == 0)
    {
        return result;
    }

    std::vector<uint64_t> ids(count);
    std::vector<const char*> names(count);
    q.versionIds   = ids.data();
    q.versionNames = names.data();

    if (ffx->query(nullptr, &q.header) != FFX_API_RETURN_OK)
    {
        return result;
    }

    for (uint64_t i = 0; i < count; i++)
    {
        result.push_back({ ids[i], names[i] != nullptr ? names[i] : "" });
    }

    std::string list = "FSR: upscale providers:";
    for (const FfxProviderVersion &v : result)
    {
        list += " \"" + v.name + "\"";
    }
    Log(list.c_str());

    m_versionCache = result;
    m_versionsQueried = true;
    return result;
}

int qray::FidelityFX::FSR::SelectVersionIndex(const std::vector<FfxProviderVersion> &versions) const
{
    if (!IsFsrTechnique(m_requestedTechnique))
    {
        return -1;
    }
#ifdef _WIN32
    return SelectFfxProvider(versions, m_requestedTechnique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4);
#else
    if (m_requestedTechnique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4)
    {
        return -1;
    }
    return SelectFfxProvider(versions, false);
#endif
}

bool qray::FidelityFX::FSR::IsUpscaleVersionAvailable(QrRenderUpscaleTechnique technique) const
{
    if (!IsFsrTechnique(technique))
    {
        return false;
    }
    if (technique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4)
    {
#ifdef _WIN32
        return HasFfxMlProvider(QueryVersions());
#else
        return false;
#endif
    }
    return SelectFfxProvider(QueryVersions(), false) >= 0;
}

void qray::FidelityFX::FSR::EnsureContext()
{
    if (!IsFsrTechnique(m_requestedTechnique) || !m_hasSize || Ffx() == nullptr)
    {
        if (m_context)
        {
            DestroyContext(true);
        }
        return;
    }

    const std::vector<FfxProviderVersion> versions = QueryVersions();
    const int index = SelectVersionIndex(versions);
    if (index < 0)
    {
        if (m_context)
        {
            DestroyContext(true);
        }
        static bool warned = false;
        if (!warned)
        {
            warned = true;
            Log("Warning: FSR: no FSR 3.x/4.x upscale provider found in the FidelityFX library");
        }
        return;
    }

    FsrContextKey key;
    key.versionId     = versions[index].id;
    key.renderWidth   = m_renderWidth;
    key.renderHeight  = m_renderHeight;
    key.displayWidth  = m_displayWidth;
    key.displayHeight = m_displayHeight;
    key.hdr           = m_hdrDisplayActive;

    if (m_context && key == m_activeKey)
    {
        return;
    }
    if (!m_context && key == m_failedKey)
    {
        // Creation already failed for exactly this configuration; do not retry every frame.
        return;
    }

    RecreateContext(key, versions);
}

void qray::FidelityFX::FSR::RecreateContext(const FsrContextKey &key, const std::vector<FfxProviderVersion> &versions)
{
    const std::string previousProvider = m_activeProviderName;

    // The old context may still be referenced by command buffers in flight: wait for the device
    // before it is destroyed. This is mandatory when the provider family changes (ML <-> analytical),
    // and harmless otherwise because recreation only happens on configuration changes.
    DestroyContext(true);

    bool created = TryCreateContext(key.versionId);
    FsrContextKey createdKey = key;

    if (!created)
    {
        // An ML provider may be listed but refuse this device/driver: fall back to the newest 3.x.
        const int fallback = SelectFfxAnalyticalFallback(versions);
        if (fallback >= 0 && versions[fallback].id != key.versionId)
        {
            char buf[256];
            snprintf(buf, sizeof(buf), "Warning: FSR: provider id=0x%llx failed, falling back to \"%s\"",
                     (unsigned long long)key.versionId, versions[fallback].name.c_str());
            Log(buf);
            createdKey.versionId = versions[fallback].id;
            created = TryCreateContext(createdKey.versionId);
        }
    }

    if (!created)
    {
        m_failedKey = key;
        Log("Warning: FSR: failed to create the FSR context, the TAAU upscaler is used instead");
        return;
    }

    m_activeKey = createdKey;
    m_failedKey = {};
    m_historyResetPending = true;
    m_loggedFirstDispatch = false;
    m_contextGeneration++;
    s_contextForJitter = m_context;

    ffxQueryGetProviderVersion pv = {};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    Ffx()->query(&m_context, &pv.header);
    m_activeProviderName = pv.versionName ? pv.versionName : "";

    char buf[256];
    snprintf(buf, sizeof(buf), "FSR: %s context created, provider \"%s\" (id=0x%llx) %ux%u -> %ux%u%s%s%s",
             m_requestedTechnique == QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4 ? "FSR 4" : "FSR 3.1",
             m_activeProviderName.c_str(), (unsigned long long)pv.versionId,
             m_renderWidth, m_renderHeight, m_displayWidth, m_displayHeight,
             m_hdrDisplayActive ? ", HDR" : "",
             previousProvider.empty() ? "" : ", replaced provider ",
             previousProvider.c_str());
    Log(buf);
}

bool qray::FidelityFX::FSR::TryCreateContext(uint64_t versionId)
{
    const FfxApiFunctions *ffx = Ffx();
    if (ffx == nullptr)
    {
        return false;
    }

    FfxState &s = *m_ffx;

    s.overrideDesc = {};
    s.overrideDesc.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    s.overrideDesc.versionId   = versionId;

    s.versionDesc = {};
    s.versionDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE_VERSION;
    s.versionDesc.version     = FFX_UPSCALER_VERSION;

    s.backendDesc = {};
    s.backendDesc.header.type   = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    s.backendDesc.deviceContext = s.deviceContext;

    s.upscaleDesc = {};
    s.upscaleDesc.header.type    = FFX_API_CREATE_CONTEXT_DESC_TYPE_UPSCALE;
    s.upscaleDesc.flags          = m_hdrDisplayActive ? FFX_UPSCALE_ENABLE_HIGH_DYNAMIC_RANGE : 0u;
    s.upscaleDesc.maxRenderSize  = { m_renderWidth, m_renderHeight };
    s.upscaleDesc.maxUpscaleSize = { m_displayWidth, m_displayHeight };
    s.upscaleDesc.fpMessage      = FsrMessageCallback;

    // upscale -> version -> override -> backend
    s.upscaleDesc.header.pNext  = &s.versionDesc.header;
    s.versionDesc.header.pNext  = &s.overrideDesc.header;
    s.overrideDesc.header.pNext = &s.backendDesc.header;
    s.backendDesc.header.pNext  = nullptr;

    ffxReturnCode_t r = ffx->createContext(&m_context, &s.upscaleDesc.header, nullptr);
    if (r == FFX_API_RETURN_OK && m_context != nullptr)
    {
        return true;
    }

    // FidelityFX SDK 1.x providers (the legacy source-built FSR 3.1.4 library) only know the old
    // Vulkan backend descriptor (type 3); SDK 2.x providers ignore that one. Retry with it so an
    // engine updated to SDK 2.4 headers keeps working with an older provider next to it.
    m_context = nullptr;
    s.legacyBackendDesc = {};
    s.legacyBackendDesc.header.type      = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK_DEPRECATED;
    s.legacyBackendDesc.vkDevice         = s.deviceContext.vkDevice;
    s.legacyBackendDesc.vkPhysicalDevice = s.deviceContext.vkPhysicalDevice;
    s.legacyBackendDesc.vkDeviceProcAddr = s.deviceContext.vkDeviceProcAddr;
    s.overrideDesc.header.pNext = &s.legacyBackendDesc.header;

    r = ffx->createContext(&m_context, &s.upscaleDesc.header, nullptr);
    if (r == FFX_API_RETURN_OK && m_context != nullptr)
    {
        return true;
    }

    m_context = nullptr;
    char buf[160];
    snprintf(buf, sizeof(buf), "Warning: FSR: ffxCreateContext failed for provider id=0x%llx (r=%u)",
             (unsigned long long)versionId, (unsigned)r);
    Log(buf);
    return false;
}

void qray::FidelityFX::FSR::DestroyContext(bool waitIdle)
{
    if (m_context)
    {
        if (waitIdle && m_device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(m_device);
        }
        if (const FfxApiFunctions *ffx = Ffx())
        {
            ffx->destroyContext(&m_context, nullptr);
        }
        m_context = nullptr;
    }

    m_activeKey = {};
    m_activeProviderName.clear();
    s_contextForJitter = nullptr;
}

qray::FramebufferImageIndex qray::FidelityFX::FSR::Apply(const FsrApplyParams& params)
{
    if (!m_context)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            OutputDebugStringA("[FSR] Apply SKIPPED - no context\n");
        }
        return FB_IMAGE_INDEX_FINAL;
    }

    if (params.cmd == VK_NULL_HANDLE || params.pFramebuffers == nullptr || params.pRenderResolution == nullptr)
    {
        return FB_IMAGE_INDEX_FINAL;
    }

    using FI = qray::FramebufferImageIndex;

    const bool hasReactiveMask = IsValidReactiveMask(params.pReactiveMask);
    const VkImage reactiveImage = hasReactiveMask ? params.pReactiveMask->image : VK_NULL_HANDLE;
    InsertFsrBarriers(params.cmd, params.frameIndex, *params.pFramebuffers, reactiveImage, false);

    const qray::ResolutionState& resolutionState = params.pRenderResolution->GetResolutionState();

    // The first dispatch of a new context always starts a fresh accumulation: the history the
    // engine thinks it has belongs to the previous provider.
    const bool reset = params.resetAccumulation || m_historyResetPending;

    ffxDispatchDescUpscale info = {};
    info.header.type       = FFX_API_DISPATCH_DESC_TYPE_UPSCALE;
    info.commandList       = params.cmd;
    info.color             = ToFfxApiResource(FI::FB_IMAGE_INDEX_FINAL,       params.frameIndex, *params.pFramebuffers, resolutionState);
    info.depth             = ToFfxApiResource(FI::FB_IMAGE_INDEX_DEPTH_NDC,   params.frameIndex, *params.pFramebuffers, resolutionState);
    info.motionVectors     = ToFfxApiResource(FI::FB_IMAGE_INDEX_MOTION_DLSS, params.frameIndex, *params.pFramebuffers, resolutionState);
    info.exposure          = {};
    info.reactive          = hasReactiveMask ? ToReactiveFfxResource(*params.pReactiveMask) : FfxApiResource{};
    info.transparencyAndComposition = {};
    info.output            = ToFfxApiResource(OUTPUT_IMAGE_INDEX, params.frameIndex, *params.pFramebuffers, resolutionState);
    info.jitterOffset.x    = -params.jitterOffset.data[0];
    info.jitterOffset.y    = -params.jitterOffset.data[1];
    info.motionVectorScale.x = static_cast<float>(resolutionState.renderWidth);
    info.motionVectorScale.y = static_cast<float>(resolutionState.renderHeight);
    info.renderSize.width  = resolutionState.renderWidth;
    info.renderSize.height = resolutionState.renderHeight;
    info.upscaleSize.width  = m_displayWidth;
    info.upscaleSize.height = m_displayHeight;
    info.enableSharpening  = false;
    info.sharpness         = 0.0f;
    info.frameTimeDelta    = params.timeDelta * 1000.0f;
    info.preExposure       = 1.0f;
    info.reset             = reset;
    info.cameraNear        = params.nearPlane;
    info.cameraFar         = params.farPlane;
    info.cameraFovAngleVertical = params.fovVerticalRad;
    info.viewSpaceToMetersFactor = 1.0f;
    info.flags             = 0;

    ffxReturnCode_t r = Ffx()->dispatch(&m_context, &info.header);
    if (r != FFX_API_RETURN_OK)
    {
        char buf[128];
        snprintf(buf, sizeof(buf), "[FSR] ffxDispatch FAILED: r=%u\n", (unsigned)r);
        OutputDebugStringA(buf);
        InsertFsrBarriers(params.cmd, params.frameIndex, *params.pFramebuffers, reactiveImage, true);
        return FB_IMAGE_INDEX_FINAL;
    }

    m_historyResetPending = false;

    InsertFsrBarriers(params.cmd, params.frameIndex, *params.pFramebuffers, reactiveImage, true);
    LogFirstDispatchIfNeeded(
        m_loggedFirstDispatch, m_pUserPrint, resolutionState, m_displayWidth, m_displayHeight, params);

    return OUTPUT_IMAGE_INDEX;
}

qray::FramebufferImageIndex qray::FidelityFX::FSR::Apply(
    VkCommandBuffer cmd, uint32_t frameIndex,
    const std::shared_ptr<Framebuffers>& framebuffers,
    const RenderResolutionHelper& renderResolution,
    QrFloat2D jitterOffset,
    float timeDelta,
    float nearPlane, float farPlane, float fovVerticalRad,
    bool resetAccumulation)
{
    FsrApplyParams params;
    params.cmd = cmd;
    params.frameIndex = frameIndex;
    params.pFramebuffers = framebuffers.get();
    params.pRenderResolution = &renderResolution;
    params.jitterOffset = jitterOffset;
    params.timeDelta = timeDelta;
    params.nearPlane = nearPlane;
    params.farPlane = farPlane;
    params.fovVerticalRad = fovVerticalRad;
    params.resetAccumulation = resetAccumulation;
    return Apply(params);
}

QrFloat2D qray::FidelityFX::FSR::GetJitter(const ResolutionState& resolutionState, uint32_t frameId)
{
    const FfxApiFunctions *ffx = Ffx();
    if (!s_contextForJitter || ffx == nullptr)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            OutputDebugStringA("[FSR] GetJitter SKIPPED - no context\n");
        }
        return { 0, 0 };
    }

    // The phase count is provider-specific (the ML upscaler may use another sequence than 3.x),
    // so it is always queried from the live context rather than cached across recreations.
    ffxQueryDescUpscaleGetJitterPhaseCount phaseCountDesc = {};
    phaseCountDesc.header.type     = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTERPHASECOUNT;
    phaseCountDesc.renderWidth     = resolutionState.renderWidth;
    phaseCountDesc.displayWidth    = resolutionState.upscaledWidth;
    int32_t phaseCount = 0;
    phaseCountDesc.pOutPhaseCount  = &phaseCount;
    ffx->query(&s_contextForJitter, &phaseCountDesc.header);

    if (phaseCount <= 0)
    {
        return { 0, 0 };
    }

    QrFloat2D jitter = {};
    ffxQueryDescUpscaleGetJitterOffset offsetDesc = {};
    offsetDesc.header.type  = FFX_API_QUERY_DESC_TYPE_UPSCALE_GETJITTEROFFSET;
    offsetDesc.index        = static_cast<int32_t>(frameId % phaseCount);
    offsetDesc.phaseCount   = phaseCount;
    offsetDesc.pOutX        = &jitter.data[0];
    offsetDesc.pOutY        = &jitter.data[1];
    ffx->query(&s_contextForJitter, &offsetDesc.header);

    return jitter;
}
