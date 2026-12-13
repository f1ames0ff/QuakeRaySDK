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

#include "FrameGeneration.h"

#include <ffx_api.h>
#include <ffx_framegeneration.h>
#include <vk/ffx_api_vk.h>
#include <vk/ffx_api_framegeneration_vk.h>

#include "FfxApiLoader.h"
#include "FfxSpirvLegalize.h"
#include "Queues.h"
#include "RenderResolutionHelper.h"

#include <cmath>
#include <cstdio>
#include <cstring>

#ifndef _WIN32
static void OutputDebugStringA(const char *text)
{
    fputs(text, stderr);
}
#endif

namespace qray
{
namespace FidelityFX
{

namespace
{

const FfxApiFunctions *Ffx()
{
    return FfxApiLoader::Instance().Get();
}

bool QueryIsMesaRadv(VkPhysicalDevice physDevice)
{
    if (physDevice == VK_NULL_HANDLE)
    {
        return false;
    }

    VkPhysicalDeviceProperties2 props2 = {};
    props2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
    vkGetPhysicalDeviceProperties2(physDevice, &props2);
    if (props2.properties.apiVersion < VK_API_VERSION_1_2)
    {
        return false;
    }

    VkPhysicalDeviceDriverProperties driverProps = {};
    driverProps.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;
    props2.pNext = &driverProps;
    vkGetPhysicalDeviceProperties2(physDevice, &props2);
    return driverProps.driverID == VK_DRIVER_ID_MESA_RADV;
}

VKAPI_ATTR VkResult VKAPI_CALL FfxRadvCreateShaderModule(VkDevice device,
                                                         const VkShaderModuleCreateInfo *pCreateInfo,
                                                         const VkAllocationCallbacks *pAllocator,
                                                         VkShaderModule *pShaderModule)
{
    std::vector<uint32_t> patched;
    if (pCreateInfo != nullptr && pCreateInfo->pCode != nullptr &&
        (pCreateInfo->codeSize % sizeof(uint32_t)) == 0 &&
        LegalizeHalfSampledImageSpirv(pCreateInfo->pCode, pCreateInfo->codeSize / sizeof(uint32_t), patched))
    {
        VkShaderModuleCreateInfo patchedInfo = *pCreateInfo;
        patchedInfo.codeSize = patched.size() * sizeof(uint32_t);
        patchedInfo.pCode = patched.data();
        return vkCreateShaderModule(device, &patchedInfo, pAllocator, pShaderModule);
    }
    return vkCreateShaderModule(device, pCreateInfo, pAllocator, pShaderModule);
}

VKAPI_ATTR PFN_vkVoidFunction VKAPI_CALL FfxRadvDeviceProcAddr(VkDevice device, const char *pName)
{
    if (pName != nullptr && std::strcmp(pName, "vkCreateShaderModule") == 0)
    {
        return reinterpret_cast<PFN_vkVoidFunction>(&FfxRadvCreateShaderModule);
    }
    return vkGetDeviceProcAddr(device, pName);
}

FfxApiSurfaceFormat MapVkFormat(VkFormat fmt)
{
    switch (fmt)
    {
        case VK_FORMAT_R16G16B16A16_SFLOAT:      return FFX_API_SURFACE_FORMAT_R16G16B16A16_FLOAT;
        case VK_FORMAT_R32G32B32A32_SFLOAT:      return FFX_API_SURFACE_FORMAT_R32G32B32A32_FLOAT;
        case VK_FORMAT_R32G32_SFLOAT:            return FFX_API_SURFACE_FORMAT_R32G32_FLOAT;
        case VK_FORMAT_R32_SFLOAT:               return FFX_API_SURFACE_FORMAT_R32_FLOAT;
        case VK_FORMAT_R16G16_SFLOAT:            return FFX_API_SURFACE_FORMAT_R16G16_FLOAT;
        case VK_FORMAT_R16_SFLOAT:               return FFX_API_SURFACE_FORMAT_R16_FLOAT;
        case VK_FORMAT_R8G8B8A8_UNORM:           return FFX_API_SURFACE_FORMAT_R8G8B8A8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:            return FFX_API_SURFACE_FORMAT_R8G8B8A8_SRGB;
        case VK_FORMAT_B8G8R8A8_UNORM:           return FFX_API_SURFACE_FORMAT_B8G8R8A8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB:            return FFX_API_SURFACE_FORMAT_B8G8R8A8_SRGB;
        case VK_FORMAT_B10G11R11_UFLOAT_PACK32:  return FFX_API_SURFACE_FORMAT_R11G11B10_FLOAT;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32: return FFX_API_SURFACE_FORMAT_R10G10B10A2_UNORM;
        default:                                 return FFX_API_SURFACE_FORMAT_UNKNOWN;
    }
}

FfxApiResource ToReadOnlyFfxResource(VkImage image, VkFormat format, uint32_t width, uint32_t height)
{
    FfxApiResource res = {};
    res.resource             = reinterpret_cast<void *>(image);
    res.description.type     = FFX_API_RESOURCE_TYPE_TEXTURE2D;
    res.description.format   = MapVkFormat(format);
    res.description.width    = width;
    res.description.height   = height;
    res.description.depth    = 1;
    res.description.mipCount = 1;
    res.description.flags    = FFX_API_RESOURCE_FLAGS_NONE;
    res.description.usage    = FFX_API_RESOURCE_USAGE_READ_ONLY;
    res.state                = FFX_API_RESOURCE_STATE_PIXEL_COMPUTE_READ;
    return res;
}

void InsertPrepareBarriers(VkCommandBuffer cmd,
                           uint32_t frameIndex,
                           const Framebuffers &framebuffers,
                           bool isBackwards)
{
    using FI = qray::FramebufferImageIndex;
    static constexpr FI kImages[2] = {
        FI::FB_IMAGE_INDEX_DEPTH_NDC,
        FI::FB_IMAGE_INDEX_MOTION_DLSS,
    };

    VkImageMemoryBarrier2 barriers[2] = {};
    for (uint32_t i = 0; i < 2; i++)
    {
        VkImageMemoryBarrier2 &b = barriers[i];
        b.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER_2;
        b.srcStageMask = VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR | VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.srcAccessMask = VK_ACCESS_2_SHADER_WRITE_BIT | VK_ACCESS_2_SHADER_READ_BIT;
        b.dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT;
        b.dstAccessMask = VK_ACCESS_2_SHADER_READ_BIT;
        b.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
        b.newLayout = VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
        b.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        b.image = framebuffers.GetImage(kImages[i], frameIndex);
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
        }
    }

    VkDependencyInfoKHR depInfo = {};
    depInfo.sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO_KHR;
    depInfo.imageMemoryBarrierCount = 2;
    depInfo.pImageMemoryBarriers = barriers;
    svkCmdPipelineBarrier2KHR(cmd, &depInfo);
}

}

struct FrameGeneration::FfxState
{
    VkDeviceContext                                     deviceContext = {};
    ffxCreateBackendVKDesc                              backendDesc = {};
    ffxOverrideVersion                                  fgOverrideDesc = {};
    ffxCreateContextDescFrameGenerationVersion          fgVersionDesc = {};
    ffxCreateContextDescFrameGenerationHudless          fgHudlessDesc = {};
    ffxCreateContextDescFrameGeneration                 fgDesc = {};

    ffxOverrideVersion                                  scOverrideDesc = {};
    ffxCreateContextDescFrameGenerationSwapChainVersionVK scVersionDesc = {};
    ffxCreateContextDescFrameGenerationSwapChainModeVK  scModeDesc = {};
    ffxCreateContextDescFrameGenerationSwapChainVK      scDesc = {};
};

FrameGeneration::FrameGeneration(VkDevice device,
                                 VkPhysicalDevice physDevice,
                                 std::shared_ptr<Queues> queues,
                                 UserPrint *pUserPrint)
    : m_device(device)
    , m_physDevice(physDevice)
    , m_queues(std::move(queues))
    , m_pUserPrint(pUserPrint)
    , m_isMesaRadv(QueryIsMesaRadv(physDevice))
    , m_ffx(std::make_unique<FfxState>())
{
    m_ffx->deviceContext.vkDevice = m_device;
    m_ffx->deviceContext.vkPhysicalDevice = m_physDevice;
    m_ffx->deviceContext.vkDeviceProcAddr = m_isMesaRadv ? FfxRadvDeviceProcAddr : vkGetDeviceProcAddr;
}

FrameGeneration::~FrameGeneration()
{
    DestroyFrameGenerationContext(true);
    DestroySwapchainContext(true);
}

void FrameGeneration::Log(const char *message) const
{
    OutputDebugStringA(message);
    OutputDebugStringA("\n");
    if (m_pUserPrint)
    {
        m_pUserPrint->Print(message);
    }
}

std::vector<FfxProviderVersion> FrameGeneration::QueryVersions(uint64_t createDescType) const
{
    const bool isSc = (createDescType == FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK);
    auto &cache = isSc ? m_fgScVersionsCache : m_fgVersionsCache;
    bool &queried = isSc ? m_fgScVersionsQueried : m_fgVersionsQueried;
    if (queried)
    {
        return cache;
    }

    std::vector<FfxProviderVersion> result;
    const FfxApiFunctions *ffx = Ffx();
    if (ffx == nullptr)
    {
        queried = true;
        return result;
    }

    VkDeviceContext deviceContext = m_ffx->deviceContext;

    ffxQueryDescGetVersions q = {};
    q.header.type    = FFX_API_QUERY_DESC_TYPE_GET_VERSIONS;
    q.createDescType = createDescType;
    q.device         = &deviceContext;
    uint64_t count   = 0;
    q.outputCount    = &count;

    if (ffx->query(nullptr, &q.header) == FFX_API_RETURN_OK && count > 0)
    {
        std::vector<uint64_t> ids(count);
        std::vector<const char *> names(count);
        q.versionIds   = ids.data();
        q.versionNames = names.data();

        if (ffx->query(nullptr, &q.header) == FFX_API_RETURN_OK)
        {
            for (uint64_t i = 0; i < count; i++)
            {
                result.push_back({ ids[i], names[i] != nullptr ? names[i] : "" });
            }
        }
    }

    cache = result;
    queried = true;
    return result;
}

bool FrameGeneration::IsAvailable(QrFrameGenerationMode mode) const
{
    if (mode == QR_FRAME_GENERATION_MODE_OFF)
    {
        return true;
    }
#ifndef _WIN32
    return false;
#else
    if (Ffx() == nullptr || m_queues == nullptr || !m_queues->GetFrameGenerationPlan().IsValid())
    {
        return false;
    }

    const bool preferMl = (mode == QR_FRAME_GENERATION_MODE_AUTO);
    const auto fgVersions = QueryVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION);
    const auto scVersions = QueryVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK);
    return SelectFfxProvider(fgVersions, preferMl) >= 0 && SelectFfxProvider(scVersions, preferMl) >= 0;
#endif
}

void FrameGeneration::SetRequestedConfig(const QrFrameGenerationInfo &info)
{
    m_requestedInfo = info;
#ifndef _WIN32
    m_requestedInfo.mode = QR_FRAME_GENERATION_MODE_OFF;
    m_requestedInfo.allowAsyncCompute = QR_FALSE;
#endif
}

bool FrameGeneration::CreateSwapchainContext(const VkSwapchainCreateInfoKHR &createInfo,
                                             VkSwapchainKHR *pSwapchain,
                                             FrameGenerationSwapchainFunctions &outFunctions)
{
    outFunctions = {};
    if (!IsAvailable(m_requestedInfo.mode) || pSwapchain == nullptr)
    {
        return false;
    }

    DestroySwapchainContext(true);

    const bool preferMl = (m_requestedInfo.mode == QR_FRAME_GENERATION_MODE_AUTO);
    const auto scVersions = QueryVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK);
    const int idx = SelectFfxProvider(scVersions, preferMl);
    if (idx < 0)
    {
        return false;
    }

    const FrameGenerationQueuePlan &plan = m_queues->GetFrameGenerationPlan();

    FfxState &s = *m_ffx;
    s.scOverrideDesc = {};
    s.scOverrideDesc.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    s.scOverrideDesc.versionId   = scVersions[idx].id;

    s.scVersionDesc = {};
    s.scVersionDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATIONSWAPCHAIN_VERSION_VK;
    s.scVersionDesc.version     = FFX_FRAMEGENERATION_SWAPCHAIN_VK_VERSION;

    s.scModeDesc = {};
    s.scModeDesc.header.type           = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_MODE_VK;
    s.scModeDesc.composeOnPresentQueue = plan.composeOnPresentQueue;

    s.scDesc = {};
    s.scDesc.header.type    = FFX_API_CREATE_CONTEXT_DESC_TYPE_FGSWAPCHAIN_VK;
    s.scDesc.physicalDevice = m_physDevice;
    s.scDesc.device         = m_device;
    s.scDesc.swapchain      = pSwapchain;
    s.scDesc.allocator      = nullptr;
    s.scDesc.createInfo     = createInfo;

    s.scDesc.gameQueue         = { m_queues->GetGraphics(), m_queues->GetIndexGraphics(), nullptr };
    s.scDesc.presentQueue      = { m_queues->GetFrameGenerationPresent(), plan.present.family, nullptr };
    s.scDesc.asyncComputeQueue = { m_queues->GetFrameGenerationAsyncCompute(), plan.asyncCompute.family, nullptr };
    s.scDesc.imageAcquireQueue = { m_queues->GetFrameGenerationImageAcquire(), plan.imageAcquire.family, nullptr };

    s.scDesc.header.pNext        = &s.scVersionDesc.header;
    s.scVersionDesc.header.pNext = &s.scOverrideDesc.header;
    s.scOverrideDesc.header.pNext = &s.scModeDesc.header;
    s.scModeDesc.header.pNext    = nullptr;

    ffxReturnCode_t r = Ffx()->createContext(&m_swapchainContext, &s.scDesc.header, nullptr);
    if (r != FFX_API_RETURN_OK || m_swapchainContext == nullptr)
    {
        m_swapchainContext = nullptr;
        char buf[160];
        snprintf(buf, sizeof(buf), "Warning: FSR FG: failed to create FG swapchain context (r=%u)", (unsigned)r);
        Log(buf);
        return false;
    }

    ffxQueryDescSwapchainReplacementFunctionsVK fnQuery = {};
    fnQuery.header.type = FFX_API_QUERY_DESC_TYPE_FGSWAPCHAIN_FUNCTIONS_VK;
    if (Ffx()->query(&m_swapchainContext, &fnQuery.header) != FFX_API_RETURN_OK)
    {
        DestroySwapchainContext(true);
        return false;
    }

    outFunctions.createSwapchain     = fnQuery.pOutCreateSwapchainFFXAPI;
    outFunctions.destroySwapchain    = fnQuery.pOutDestroySwapchainFFXAPI;
    outFunctions.getSwapchainImages  = fnQuery.pOutGetSwapchainImagesKHR;
    outFunctions.acquireNextImage    = fnQuery.pOutAcquireNextImageKHR;
    outFunctions.queuePresent        = fnQuery.pOutQueuePresentKHR;
    outFunctions.setHdrMetadata      = fnQuery.pOutSetHdrMetadataEXT;
    outFunctions.getLastPresentCount = fnQuery.pOutGetLastPresentCountFFXAPI;
    outFunctions.swapchainContext    = m_swapchainContext;

    ffxQueryGetProviderVersion pv = {};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    Ffx()->query(&m_swapchainContext, &pv.header);
    m_activeSwapchainProviderName =
        (pv.versionName != nullptr && pv.versionName[0] != '\0') ? pv.versionName : scVersions[idx].name;

    char buf[192];
    snprintf(buf, sizeof(buf), "FSR FG: swapchain context created, provider \"%s\"",
             m_activeSwapchainProviderName.c_str());
    Log(buf);
    return outFunctions.IsValid();
}

bool FrameGeneration::CreateFrameGenerationContext(const FrameGenerationContextConfig &config,
                                                   uint64_t versionId,
                                                   const std::string &fallbackName)
{
    FfxState &s = *m_ffx;
    s.fgOverrideDesc = {};
    s.fgOverrideDesc.header.type = FFX_API_DESC_TYPE_OVERRIDE_VERSION;
    s.fgOverrideDesc.versionId   = versionId;

    s.fgVersionDesc = {};
    s.fgVersionDesc.header.type = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_VERSION;
    s.fgVersionDesc.version     = FFX_FRAMEGENERATION_VERSION;

    s.fgHudlessDesc = {};
    s.fgHudlessDesc.header.type             = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION_HUDLESS;
    s.fgHudlessDesc.hudlessBackBufferFormat = MapVkFormat(config.hudlessFormat);

    s.backendDesc = {};
    s.backendDesc.header.type   = FFX_API_CREATE_CONTEXT_DESC_TYPE_BACKEND_VK;
    s.backendDesc.deviceContext = s.deviceContext;

    s.fgDesc = {};
    s.fgDesc.header.type      = FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION;
    s.fgDesc.flags            = FFX_FRAMEGENERATION_ENABLE_ASYNC_WORKLOAD_SUPPORT;
    if (config.hdrActive)
    {
        s.fgDesc.flags |= FFX_FRAMEGENERATION_ENABLE_HIGH_DYNAMIC_RANGE;
    }
    s.fgDesc.displaySize      = { config.displayWidth, config.displayHeight };
    s.fgDesc.maxRenderSize    = { config.maxRenderWidth, config.maxRenderHeight };
    s.fgDesc.backBufferFormat = MapVkFormat(config.backBufferFormat);

    s.fgDesc.header.pNext         = &s.fgVersionDesc.header;
    s.fgVersionDesc.header.pNext  = &s.fgOverrideDesc.header;
    s.fgOverrideDesc.header.pNext = &s.fgHudlessDesc.header;
    s.fgHudlessDesc.header.pNext  = &s.backendDesc.header;
    s.backendDesc.header.pNext    = nullptr;

    ffxReturnCode_t r = Ffx()->createContext(&m_fgContext, &s.fgDesc.header, nullptr);
    if (r != FFX_API_RETURN_OK || m_fgContext == nullptr)
    {
        m_fgContext = nullptr;
        char buf[160];
        snprintf(buf, sizeof(buf), "Warning: FSR FG: ffxCreateContext failed (r=%u)", (unsigned)r);
        Log(buf);
        return false;
    }

    m_activeContextConfig   = config;
    m_activeMode            = m_requestedInfo.mode;
    m_historyResetPending   = true;
    m_lastFrameInterpolated = false;
    m_activeDispatchFlags   = 0;
    m_loggedConfigureError  = false;
    m_loggedPrepareError    = false;
    m_loggedDispatchError   = false;

    ffxQueryGetProviderVersion pv = {};
    pv.header.type = FFX_API_QUERY_DESC_TYPE_GET_PROVIDER_VERSION;
    Ffx()->query(&m_fgContext, &pv.header);
    m_activeFgProviderName =
        (pv.versionName != nullptr && pv.versionName[0] != '\0') ? pv.versionName : fallbackName;

    char buf[192];
    snprintf(buf, sizeof(buf), "FSR FG: context created, provider \"%s\" %ux%u%s",
             m_activeFgProviderName.c_str(), config.displayWidth, config.displayHeight,
             config.hdrActive ? ", HDR" : "");
    Log(buf);
    return true;
}

bool FrameGeneration::EnsureFrameGenerationContext(const FrameGenerationContextConfig &config)
{
    if (m_swapchainContext == nullptr || !WantsEnabled() || Ffx() == nullptr)
    {
        DestroyFrameGenerationContext(true);
        return false;
    }

    if (m_fgContext != nullptr &&
        m_activeContextConfig == config &&
        m_activeMode == m_requestedInfo.mode)
    {
        return true;
    }

    DestroyFrameGenerationContext(true);

    const bool preferMl = (m_requestedInfo.mode == QR_FRAME_GENERATION_MODE_AUTO);
    const auto fgVersions = QueryVersions(FFX_API_CREATE_CONTEXT_DESC_TYPE_FRAMEGENERATION);
    const int idx = SelectFfxProvider(fgVersions, preferMl);
    if (idx < 0)
    {
        return false;
    }

    if (CreateFrameGenerationContext(config, fgVersions[idx].id, fgVersions[idx].name))
    {
        return true;
    }

    if (preferMl)
    {
        const int fallbackIdx = SelectFfxAnalyticalFallback(fgVersions);
        if (fallbackIdx >= 0 && fallbackIdx != idx)
        {
            Log("Warning: FSR FG: ML frame generation failed, falling back to analytical provider");
            return CreateFrameGenerationContext(config, fgVersions[fallbackIdx].id, fgVersions[fallbackIdx].name);
        }
    }
    return false;
}

void FrameGeneration::PrepareFrame(const FrameGenerationPrepareParams &params)
{
    if (!IsActive() || params.cmd == VK_NULL_HANDLE || params.pFramebuffers == nullptr ||
        params.pRenderResolution == nullptr)
    {
        return;
    }

    const ResolutionState &res = params.pRenderResolution->GetResolutionState();
    if (res.renderWidth == 0 || res.renderHeight == 0)
    {
        return;
    }
    InsertPrepareBarriers(params.cmd, params.frameIndex, *params.pFramebuffers, false);

    const auto [depthImg, depthView, depthFmt, depthSz] =
        params.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_DEPTH_NDC, params.frameIndex, res);
    const auto [mvImg, mvView, mvFmt, mvSz] =
        params.pFramebuffers->GetImageHandles(FB_IMAGE_INDEX_MOTION_DLSS, params.frameIndex, res);
    (void)depthView;
    (void)mvView;

    ffxDispatchDescFrameGenerationPrepareV2 prep = {};
    prep.header.type             = FFX_API_DISPATCH_DESC_TYPE_FRAMEGENERATION_PREPARE_V2;
    prep.frameID                 = m_frameId;
    prep.flags                   = m_activeDispatchFlags;
    prep.commandList             = params.cmd;
    prep.renderSize              = { res.renderWidth, res.renderHeight };
    prep.jitterOffset            = { -params.jitterOffset.data[0], -params.jitterOffset.data[1] };
    prep.motionVectorScale       = { static_cast<float>(res.renderWidth), static_cast<float>(res.renderHeight) };
    prep.frameTimeDelta          = (std::isfinite(params.timeDelta) && params.timeDelta > 0.0f)
        ? (params.timeDelta * 1000.0f)
        : 16.667f;
    prep.reset                   = params.resetAccumulation || m_historyResetPending;
    prep.cameraNear              = params.nearPlane;
    prep.cameraFar               = params.farPlane;
    prep.cameraFovAngleVertical  = params.fovVerticalRad;
    prep.viewSpaceToMetersFactor = 1.0f;
    prep.depth                   = ToReadOnlyFfxResource(depthImg, depthFmt, depthSz.width, depthSz.height);
    prep.motionVectors           = ToReadOnlyFfxResource(mvImg, mvFmt, mvSz.width, mvSz.height);

    std::memcpy(prep.cameraPosition, params.cameraPosition, sizeof(prep.cameraPosition));
    std::memcpy(prep.cameraUp,       params.cameraUp,       sizeof(prep.cameraUp));
    std::memcpy(prep.cameraRight,    params.cameraRight,    sizeof(prep.cameraRight));
    std::memcpy(prep.cameraForward,  params.cameraForward,  sizeof(prep.cameraForward));

    const ffxReturnCode_t r = Ffx()->dispatch(&m_fgContext, &prep.header);
    if (r != FFX_API_RETURN_OK && !m_loggedPrepareError)
    {
        m_loggedPrepareError = true;
        char buf[128];
        snprintf(buf, sizeof(buf), "Warning: FSR FG: prepare dispatch failed (r=%u)", (unsigned)r);
        Log(buf);
    }

    InsertPrepareBarriers(params.cmd, params.frameIndex, *params.pFramebuffers, true);
}

uint32_t FrameGeneration::FfxDispatchCallback(void *paramsVoid, void *userCtx)
{
    auto *self = static_cast<FrameGeneration *>(userCtx);
    auto *desc = static_cast<ffxDispatchDescFrameGeneration *>(paramsVoid);
    if (self == nullptr || self->m_fgContext == nullptr || desc == nullptr)
    {
        return FFX_API_RETURN_ERROR_PARAMETER;
    }

    desc->reset = desc->reset || self->m_pendingReset;
    if (self->m_activeContextConfig.hdrActive)
    {
        desc->backbufferTransferFunction = self->m_pendingHdrScRgb
            ? FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SCRGB
            : FFX_API_BACKBUFFER_TRANSFER_FUNCTION_PQ;
        desc->minMaxLuminance[0] = self->m_pendingMinLuminance;
        desc->minMaxLuminance[1] = self->m_pendingMaxLuminance;
    }
    else
    {
        desc->backbufferTransferFunction = FFX_API_BACKBUFFER_TRANSFER_FUNCTION_SRGB;
        desc->minMaxLuminance[0] = 0.0f;
        desc->minMaxLuminance[1] = 100.0f;
    }

    const ffxReturnCode_t r = Ffx()->dispatch(&self->m_fgContext, &desc->header);
    if (r != FFX_API_RETURN_OK && !self->m_loggedDispatchError)
    {
        self->m_loggedDispatchError = true;
        char buf[128];
        snprintf(buf, sizeof(buf), "Warning: FSR FG: frame generation dispatch failed (r=%u)", (unsigned)r);
        self->Log(buf);
    }
    return r;
}

uint32_t FrameGeneration::FfxPresentCallback(void *paramsVoid, void *userCtx)
{
    (void)paramsVoid;
    (void)userCtx;
    return FFX_API_RETURN_OK;
}

void FrameGeneration::ConfigureForPresent(const FrameGenerationConfigureParams &params)
{
    if (!IsActive() || params.swapchain == VK_NULL_HANDLE)
    {
        return;
    }

    const bool effectiveReset = params.reset || m_historyResetPending;
    m_pendingReset        = effectiveReset;
    m_pendingHdrScRgb     = params.hdrScRgb;
    m_pendingMinLuminance = params.minLuminance;
    m_pendingMaxLuminance = params.maxLuminance;

    uint32_t flags = 0;
    if (m_requestedInfo.drawDebugPacingLines != 0)
    {
        flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_PACING_LINES;
    }
    if (m_requestedInfo.drawDebugTearLines != 0)
    {
        flags |= FFX_FRAMEGENERATION_FLAG_DRAW_DEBUG_TEAR_LINES;
    }
    m_activeDispatchFlags = flags;

    ffxConfigureDescFrameGeneration cfg = {};
    cfg.header.type                        = FFX_API_CONFIGURE_DESC_TYPE_FRAMEGENERATION;
    cfg.swapChain                          = reinterpret_cast<void *>(params.swapchain);
    cfg.presentCallback                    = nullptr;
    cfg.presentCallbackUserContext         = nullptr;
    cfg.frameGenerationCallback            = reinterpret_cast<FfxApiFrameGenerationDispatchFunc>(FfxDispatchCallback);
    cfg.frameGenerationCallbackUserContext = this;
    cfg.frameGenerationEnabled             = params.interpolate && WantsEnabled();
    cfg.allowAsyncWorkloads                = (m_requestedInfo.allowAsyncCompute != 0);
    cfg.HUDLessColor                       = (params.hudlessImage != VK_NULL_HANDLE)
        ? ToReadOnlyFfxResource(params.hudlessImage, params.hudlessFormat, params.width, params.height)
        : FfxApiResource{};
    cfg.flags                              = flags;
    cfg.onlyPresentGenerated               = false;
    cfg.generationRect                     = { 0, 0, static_cast<int32_t>(params.width), static_cast<int32_t>(params.height) };
    cfg.frameID                            = m_frameId;

    m_lastFrameInterpolated = cfg.frameGenerationEnabled;
    const ffxReturnCode_t r = Ffx()->configure(&m_fgContext, &cfg.header);
    if (r != FFX_API_RETURN_OK && !m_loggedConfigureError)
    {
        m_loggedConfigureError = true;
        char buf[128];
        snprintf(buf, sizeof(buf), "Warning: FSR FG: configure failed (r=%u)", (unsigned)r);
        Log(buf);
    }
}

void FrameGeneration::AdvanceFrameId()
{
    if (!IsActive())
    {
        return;
    }
    m_historyResetPending = !m_lastFrameInterpolated;
    m_frameId++;
}

void FrameGeneration::WaitForPresents()
{
    if (m_swapchainContext != nullptr && Ffx() != nullptr)
    {
        ffxDispatchDescFrameGenerationSwapChainWaitForPresentsVK waitDesc = {};
        waitDesc.header.type = FFX_API_DISPATCH_DESC_TYPE_FGSWAPCHAIN_WAIT_FOR_PRESENTS_VK;
        Ffx()->dispatch(&m_swapchainContext, &waitDesc.header);
    }
}

void FrameGeneration::DestroyFrameGenerationContext(bool waitIdle)
{
    if (m_fgContext != nullptr)
    {
        WaitForPresents();
        if (waitIdle && m_device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(m_device);
        }
        if (const FfxApiFunctions *ffx = Ffx())
        {
            ffx->destroyContext(&m_fgContext, nullptr);
        }
        m_fgContext = nullptr;
    }
    m_activeFgProviderName.clear();
    m_activeContextConfig = {};
    m_activeMode = QR_FRAME_GENERATION_MODE_OFF;
    m_historyResetPending = true;
    m_lastFrameInterpolated = false;
    m_activeDispatchFlags = 0;
}

void FrameGeneration::DestroySwapchainContext(bool waitIdle)
{
    if (m_swapchainContext != nullptr)
    {
        WaitForPresents();
        if (waitIdle && m_device != VK_NULL_HANDLE)
        {
            vkDeviceWaitIdle(m_device);
        }
        if (const FfxApiFunctions *ffx = Ffx())
        {
            ffx->destroyContext(&m_swapchainContext, nullptr);
        }
        m_swapchainContext = nullptr;
    }
    m_activeSwapchainProviderName.clear();
}

}
}
