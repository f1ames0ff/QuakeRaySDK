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

#include <atomic>
#include <functional>
#include <list>
#include <vector>

#include <qray/effects_policy.h>
#include <qray/qray.h>

#include "Common.h"
#include "PhysicalDevice.h"
#include "CommandBufferManager.h"
#include "ISwapchainDependency.h"
#include "SwapchainPolicy.h"
#include "FrameGeneration.h"

#ifndef VK_USE_PLATFORM_WIN32_KHR
typedef VkResult(VKAPI_PTR *PFN_vkAcquireFullScreenExclusiveModeEXT)(VkDevice device, VkSwapchainKHR swapchain);
typedef VkResult(VKAPI_PTR *PFN_vkReleaseFullScreenExclusiveModeEXT)(VkDevice device, VkSwapchainKHR swapchain);
#endif

namespace qray
{

struct SwapchainAcquireTimings
{
    float presentWaitMs = 0.0f;
    float imageAcquireMs = 0.0f;
    bool acquired = false;
};

struct SwapchainPresentTimings
{
    float fenceWaitMs = 0.0f;
};

class Swapchain
{
public:
    using PrintFunction = std::function<void(const char *)>;

    Swapchain(
        VkDevice device,
        VkSurfaceKHR surface,
        VkPhysicalDevice physDevice,
        std::shared_ptr<CommandBufferManager> cmdManager,
        bool presentWait2Supported,
        bool swapchainMaintenance1Supported,
        bool fullScreenExclusiveSupported,
        void *win32Hwnd,
        PFN_vkAcquireFullScreenExclusiveModeEXT acquireFullScreenExclusiveMode,
        PFN_vkReleaseFullScreenExclusiveModeEXT releaseFullScreenExclusiveMode);
    ~Swapchain();

    Swapchain(const Swapchain &other) = delete;
    Swapchain(Swapchain &&other) noexcept = delete;
    Swapchain &operator=(const Swapchain &other) = delete;
    Swapchain &operator=(Swapchain &&other) noexcept = delete;

    bool RequestPresentMode(QrPresentMode mode);
    void SetMaxFrameLatency(uint64_t frames);
    uint64_t GetMaxFrameLatency() const { return maxFrameLatency; }
    void SetFullscreenExclusive(bool want, bool focus);
    void SetPrintFunction(PrintFunction pfnPrint);
    void SetHdrMetadataFunction(PFN_vkSetHdrMetadataEXT pfnSetHdrMetadata);
    bool SetHdrDisplay(const QrHdrDisplayInfo &info);
    QrHdrDisplayStatus GetHdrDisplayStatus() const;
    QrHdrDisplayStatus GetEffectiveHdrStatus() const;
    bool IsPresentWaitActive() const;
    bool GetPresentFpsX10(uint32_t *pFpsX10) const;

    bool PrepareForFrame();
    bool IsRecreatePending() const;

    SwapchainAcquireTimings AcquireImage(VkSemaphore imageAvailableSemaphore, bool allowRecreate = true);
    SwapchainPresentTimings Present(const std::shared_ptr<Queues> &queues, VkSemaphore renderFinishedSemaphore);

    void Subscribe(std::shared_ptr<ISwapchainDependency> subscriber);
    void Unsubscribe(const ISwapchainDependency *subscriber);

    VkFormat GetSurfaceFormat() const;
    uint32_t GetWidth() const;
    uint32_t GetHeight() const;
    uint32_t GetCurrentImageIndex() const;
    uint32_t GetImageCount() const;
    VkImageView GetImageView(uint32_t index) const;
    VkImage GetImage(uint32_t index) const;
    const VkImageView *GetImageViews() const;

    // The semaphore paired with one swapchain image: the render-finished semaphore the submit
    // signals before the present of that image. One per image, not one per frame in flight,
    // because a binary semaphore may only be re-signaled after the present that waited on it
    // finished - which acquiring the image again guarantees (the validation layer's own advice
    // for VUID-vkQueueSubmit-pSignalSemaphores-00067).
    VkSemaphore GetRenderFinishedSemaphore(uint32_t imageIndex) const;

    bool IsExtentOptimal() const;
    bool HasValidExtent() const;
    const char *GetPresentModeName() const;

    void SetFrameGeneration(std::shared_ptr<FidelityFX::FrameGeneration> fg);
    bool IsFrameGenerationActive() const { return fgSwapchainActive; }
    VkSwapchainKHR GetHandle() const { return swapchain; }

private:
    bool TryGetOptimalExtent(VkExtent2D &outExtent) const;
    VkExtent2D GetOptimalExtent() const;
    VkResult GetSurfaceCapabilities(VkSurfaceCapabilitiesKHR *outCaps) const;
    void ResetSurfaceCapabilitiesCache() const;
    VkPresentModeKHR GetVkPresentMode(QrPresentMode mode) const;
    bool IsWaitablePresentMode(QrPresentMode mode) const;
    bool WantFullscreenExclusive() const;

    bool RecreateIfNeeded(bool allowRecreate);
    bool TryRecreate(const VkExtent2D &newExtent, QrPresentMode mode, bool force = false);

    void Create(uint32_t newWidth, uint32_t newHeight, QrPresentMode mode, VkSwapchainKHR oldSwapchain = VK_NULL_HANDLE);
    bool QueryPresentWait2Support(QrPresentMode mode) const;
    bool ShouldUseFrameGenerationSwapchain() const;
    void ApplyFrameGenerationSwapchainUsage(VkSwapchainCreateInfoKHR &swapchainInfo,
                                            const VkSurfaceCapabilitiesKHR &surfCapabilities,
                                            bool useFgSwapchain) const;
    VkResult CreateNativeOrFrameGenerationSwapchain(VkSwapchainCreateInfoKHR &swapchainInfo,
                                                    VkSwapchainKHR &oldSwapchain,
                                                    bool useFgSwapchain);
    PFN_vkGetSwapchainImagesKHR ResolveGetSwapchainImagesFn() const;
    bool TryCreateFrameGenerationSwapchain(VkSwapchainCreateInfoKHR &swapchainInfo,
                                           VkSwapchainKHR &oldSwapchain,
                                           VkResult &outResult);
    void Destroy();
    VkSwapchainKHR DestroyWithoutSwapchain();

    void WaitPresentFences();
    void PollPresentFences();
    void PollFrameGenerationPresentCount();
    void ObservePresentCompletion();

    void CallCreateSubscribers();
    void CallDestroySubscribers();
    void TransitionInitialSwapchainImages() const;
    bool WaitForPresentWait2IfNeeded(bool allowRecreate, SwapchainAcquireTimings &timings);
    void UpdateFullscreenExclusiveState();
    void RefreshSurfaceFormats();
    bool RefreshHdrDisplayFormatSelection();
    void SelectActiveSurfaceFormat();
    void ApplyHdrMetadata();
    void PublishHdrDisplayStatus() noexcept;
    bool ShouldAbortAcquire() const;
    bool TryHandleAcquireOutOfDate(VkResult r, bool allowRecreate);
    void AbortSwapchainCreate(VkSwapchainKHR &oldSwapchain);
    VkExtent2D ResolveSwapchainExtent(const VkSurfaceCapabilitiesKHR &caps, uint32_t newWidth, uint32_t newHeight) const;
    void PreparePresentFenceForPresent(VkSwapchainPresentFenceInfoKHR &fenceInfo,
                                       VkPresentInfoKHR &presentInfo,
                                       SwapchainPresentTimings &timings);
    void HandlePresentOutOfDate();
    void CreateImageViewsAndSyncPrimitives(uint32_t imageCount);
    bool EvaluateRecreateParametersChanged(const VkExtent2D &requestedExtent,
                                           QrPresentMode &outEffectivePresentMode);

private:
    VkDevice device;
    VkSurfaceKHR surface;
    VkPhysicalDevice physDevice;
    std::shared_ptr<CommandBufferManager> cmdManager;

    VkSurfaceFormatKHR surfaceFormat;
    std::vector<VkSurfaceFormatKHR> cachedSurfaceFormats;
    std::vector<VkPresentModeKHR> supportedPresentModes;

    PFN_vkSetHdrMetadataEXT setHdrMetadata = nullptr;
    QrHdrDisplayInfo requestedHdr = {
        QR_HDR_DISPLAY_MODE_OFF,
        QR_DEFAULT_HDR_PEAK_NITS,
        QR_DEFAULT_HDR_PAPER_WHITE
    };
    QrHdrDisplayMode activeHdrMode = QR_HDR_DISPLAY_MODE_OFF;
    bool surfaceHdrSupported = false;
    bool hdrRecreatePending = false;
    bool hdrMetadataDirty = false;
    std::atomic<uint32_t> publishedHdrFlags{ 0 };
    std::atomic<uint32_t> publishedHdrPeakBits{ 0 };
    std::atomic<uint32_t> publishedHdrPaperWhiteBits{ 0 };

    bool fullScreenExclusiveSupported = false;
    void *exclusiveWin32Hwnd = nullptr;
    PFN_vkAcquireFullScreenExclusiveModeEXT acquireFullScreenExclusive = nullptr;
    PFN_vkReleaseFullScreenExclusiveModeEXT releaseFullScreenExclusive = nullptr;
    bool wantFullscreenExclusive = false;
    bool hasFocus = false;
    bool createdExclusive = false;
    bool exclusiveDenied = false;
    bool exclusiveAcquired = false;

    PrintFunction print;

    QrPresentMode requestedPresentMode;
    VkExtent2D surfaceExtent;
    QrPresentMode isPresentMode;

    VkSwapchainKHR swapchain;
    std::vector<VkImage> swapchainImages;
    std::vector<VkImageView> swapchainViews;
    std::vector<VkSemaphore> renderFinishedSemaphores;

    bool presentFencesSupported;
    bool usePresentFences;
    std::vector<VkFence> presentFences;
    std::vector<uint8_t> presentFencePending;

    bool presentWait2Supported;
    bool surfacePresentWait2Supported;
    bool usePresentWait2;
    uint64_t currentPresentId;
    uint64_t waitablePresentId;
    uint64_t maxFrameLatency;
    PresentFpsTracker presentFpsTracker;
    std::atomic<uint32_t> presentFpsX10;

    SwapchainRecreateState recreateState;
    bool recreatePending;

    uint32_t currentSwapchainIndex;

    std::list<std::weak_ptr<ISwapchainDependency>> subscribers;

    mutable VkSurfaceCapabilitiesKHR cachedSurfaceCaps;
    mutable VkResult cachedSurfaceCapsResult;
    mutable bool cachedSurfaceCapsValid;
    mutable bool cachedIsExtentOptimal;

    std::shared_ptr<FidelityFX::FrameGeneration> frameGeneration;
    FidelityFX::FrameGenerationSwapchainFunctions fgFunctions;
    bool fgSwapchainActive = false;
    bool fgRequested = false;
    bool fgSwapchainFallbackFailed = false;
    QrFrameGenerationMode fgFallbackFailedMode = QR_FRAME_GENERATION_MODE_OFF;
};

}
