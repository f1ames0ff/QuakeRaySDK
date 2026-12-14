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

#pragma once

#include <qray/qray.h>

#include "Framebuffers.h"
#include "UserFunction.h"
#include "FfxProviderSelection.h"

#include <memory>
#include <string>
#include <vector>

using ffxContext = void *;

namespace qray
{
class Queues;
class RenderResolutionHelper;

namespace FidelityFX
{

struct FfxApiFunctions;

struct FrameGenerationSwapchainFunctions
{
    using PfnCreateSwapchain = VkResult (*)(VkDevice device,
                                            const VkSwapchainCreateInfoKHR *pCreateInfo,
                                            const VkAllocationCallbacks *pAllocator,
                                            VkSwapchainKHR *pSwapchain,
                                            void *pContext);
    using PfnDestroySwapchain = void (*)(VkDevice device,
                                         VkSwapchainKHR swapchain,
                                         const VkAllocationCallbacks *pAllocator,
                                         void *pContext);
    using PfnGetLastPresentCount = uint64_t (*)(VkSwapchainKHR swapchain);

    PfnCreateSwapchain             createSwapchain = nullptr;
    PfnDestroySwapchain            destroySwapchain = nullptr;
    PFN_vkGetSwapchainImagesKHR    getSwapchainImages = nullptr;
    PFN_vkAcquireNextImageKHR      acquireNextImage = nullptr;
    PFN_vkQueuePresentKHR          queuePresent = nullptr;
    PFN_vkSetHdrMetadataEXT        setHdrMetadata = nullptr;
    PfnGetLastPresentCount         getLastPresentCount = nullptr;
    void                          *swapchainContext = nullptr;

    bool IsValid() const
    {
        return acquireNextImage != nullptr && getSwapchainImages != nullptr && queuePresent != nullptr;
    }
};

struct FrameGenerationPrepareParams
{
    VkCommandBuffer               cmd = VK_NULL_HANDLE;
    uint32_t                      frameIndex = 0;
    const Framebuffers           *pFramebuffers = nullptr;
    const RenderResolutionHelper *pRenderResolution = nullptr;
    QrFloat2D                     jitterOffset = {};
    float                         timeDelta = 0.0f;
    float                         nearPlane = 0.0f;
    float                         farPlane = 0.0f;
    float                         fovVerticalRad = 0.0f;
    bool                          resetAccumulation = false;
    float                         cameraPosition[3] = {};
    float                         cameraUp[3] = {};
    float                         cameraRight[3] = {};
    float                         cameraForward[3] = {};
};

struct FrameGenerationContextConfig
{
    uint32_t displayWidth = 0;
    uint32_t displayHeight = 0;
    uint32_t maxRenderWidth = 0;
    uint32_t maxRenderHeight = 0;
    VkFormat backBufferFormat = VK_FORMAT_UNDEFINED;
    VkFormat hudlessFormat = VK_FORMAT_UNDEFINED;
    bool     hdrActive = false;

    bool operator==(const FrameGenerationContextConfig &) const = default;
};

struct FrameGenerationConfigureParams
{
    VkSwapchainKHR   swapchain = VK_NULL_HANDLE;
    VkImage          hudlessImage = VK_NULL_HANDLE;
    VkFormat         hudlessFormat = VK_FORMAT_UNDEFINED;
    uint32_t         width = 0;
    uint32_t         height = 0;
    bool             interpolate = false;
    bool             reset = false;
    bool             hdrActive = false;
    bool             hdrScRgb = false;
    float            minLuminance = 0.0f;
    float            maxLuminance = 1000.0f;
};

class FrameGeneration
{
public:
    FrameGeneration(VkDevice device,
                    VkPhysicalDevice physDevice,
                    std::shared_ptr<Queues> queues,
                    UserPrint *pUserPrint);
    ~FrameGeneration();

    FrameGeneration(const FrameGeneration &) = delete;
    FrameGeneration(FrameGeneration &&) noexcept = delete;
    FrameGeneration &operator=(const FrameGeneration &) = delete;
    FrameGeneration &operator=(FrameGeneration &&) noexcept = delete;

    bool IsAvailable(QrFrameGenerationMode mode) const;
    bool IsActive() const
    {
        return m_swapchainContext != nullptr && m_fgContext != nullptr &&
               m_activeSwapchainFfx != nullptr && m_activeFgFfx != nullptr;
    }

    void SetRequestedConfig(const QrFrameGenerationInfo &info);
    const QrFrameGenerationInfo &GetRequestedConfig() const { return m_requestedInfo; }
    bool WantsEnabled() const { return m_requestedInfo.mode != QR_FRAME_GENERATION_MODE_OFF; }

    // Called by Swapchain::Create when FG is requested and available. Replaces *pSwapchain with
    // the FFX FG swapchain handle and fills `outFunctions`.
    bool CreateSwapchainContext(const VkSwapchainCreateInfoKHR &createInfo,
                                VkSwapchainKHR *pSwapchain,
                                FrameGenerationSwapchainFunctions &outFunctions);

    // Called when the FG context needs to be created or recreated (e.g. resolution/format/HDR/mode change).
    bool EnsureFrameGenerationContext(const FrameGenerationContextConfig &config);

    void PrepareFrame(const FrameGenerationPrepareParams &params);
    void ConfigureForPresent(const FrameGenerationConfigureParams &params);
    void AdvanceFrameId();

    void WaitForPresents();
    void DestroyFrameGenerationContext(bool waitIdle);
    void DestroySwapchainContext(bool waitIdle);

    const std::string &GetActiveFgProviderName() const { return m_activeFgProviderName; }
    const std::string &GetActiveSwapchainProviderName() const { return m_activeSwapchainProviderName; }

private:
    bool CreateFrameGenerationContext(const FrameGenerationContextConfig &config,
                                      const FfxApiFunctions *fgFfx,
                                      uint64_t versionId,
                                      const std::string &fallbackName);
    std::vector<FfxProviderVersion> QueryVersions(uint64_t createDescType) const;
    void Log(const char *message) const;

    static uint32_t FfxDispatchCallback(void *paramsVoid, void *userCtx);
    static uint32_t FfxPresentCallback(void *paramsVoid, void *userCtx);

    VkDevice                m_device;
    VkPhysicalDevice        m_physDevice;
    std::shared_ptr<Queues> m_queues;
    UserPrint              *m_pUserPrint;

    ffxContext              m_swapchainContext = nullptr;
    ffxContext              m_fgContext = nullptr;
    const FfxApiFunctions  *m_activeSwapchainFfx = nullptr;
    const FfxApiFunctions  *m_activeFgFfx = nullptr;

    QrFrameGenerationInfo   m_requestedInfo = { QR_FRAME_GENERATION_MODE_OFF, QR_TRUE, QR_FALSE, QR_FALSE };

    uint64_t                m_frameId = 1;
    FrameGenerationContextConfig m_activeContextConfig;
    QrFrameGenerationMode   m_activeMode = QR_FRAME_GENERATION_MODE_OFF;

    bool                    m_pendingReset = false;
    bool                    m_historyResetPending = true;
    bool                    m_lastFrameInterpolated = false;
    uint32_t                m_activeDispatchFlags = 0;
    bool                    m_loggedConfigureError = false;
    bool                    m_loggedPrepareError = false;
    bool                    m_loggedDispatchError = false;
    bool                    m_pendingHdrScRgb = false;
    float                   m_pendingMinLuminance = 0.0f;
    float                   m_pendingMaxLuminance = 1000.0f;

    std::string             m_activeFgProviderName;
    std::string             m_activeSwapchainProviderName;

    mutable std::vector<FfxProviderVersion> m_fgVersionsCache;
    mutable std::vector<FfxProviderVersion> m_fgScVersionsCache;
    mutable bool m_fgVersionsQueried = false;
    mutable bool m_fgScVersionsQueried = false;

    struct FfxState;
    std::unique_ptr<FfxState> m_ffx;
};

}
}
