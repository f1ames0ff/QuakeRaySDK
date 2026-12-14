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

#include "Swapchain.h"

#include <algorithm>
#include <bit>
#include <chrono>
#include <cmath>
#include <utility>

#include "QrException.h"
#include "Utils.h"

#ifdef _WIN32
#include <vulkan/vulkan_win32.h>
#endif

using namespace qray;

namespace
{
    bool IsNullExtent(const VkExtent2D &extent)
    {
        return extent.width == 0 || extent.height == 0;
    }

    bool AreExtentsEqual(const VkExtent2D &a, const VkExtent2D &b)
    {
        return a.width == b.width && a.height == b.height;
    }

    const char *VkPresentModeName(VkPresentModeKHR mode)
    {
        switch (mode)
        {
        case VK_PRESENT_MODE_IMMEDIATE_KHR: return "immediate";
        case VK_PRESENT_MODE_MAILBOX_KHR: return "mailbox";
        case VK_PRESENT_MODE_FIFO_RELAXED_KHR: return "fifo_relaxed";
        case VK_PRESENT_MODE_FIFO_LATEST_READY_KHR: return "fifo_latest_ready";
        case VK_PRESENT_MODE_FIFO_KHR: return "fifo";
        default: return "unknown";
        }
    }
}

Swapchain::Swapchain(
    VkDevice _device,
    VkSurfaceKHR _surface,
    VkPhysicalDevice _physDevice,
    std::shared_ptr<CommandBufferManager> _cmdManager,
    bool _presentWait2Supported,
    bool _swapchainMaintenance1Supported,
    bool _fullScreenExclusiveSupported,
    void *_win32Hwnd,
    PFN_vkAcquireFullScreenExclusiveModeEXT _acquireFullScreenExclusiveMode,
    PFN_vkReleaseFullScreenExclusiveModeEXT _releaseFullScreenExclusiveMode)
    : device(_device)
    , surface(_surface)
    , physDevice(_physDevice)
    , cmdManager(std::move(_cmdManager))
    , surfaceFormat{}
    , supportedPresentModes{}
    , fullScreenExclusiveSupported(_fullScreenExclusiveSupported)
    , exclusiveWin32Hwnd(_win32Hwnd)
    , acquireFullScreenExclusive(_acquireFullScreenExclusiveMode)
    , releaseFullScreenExclusive(_releaseFullScreenExclusiveMode)
    , requestedPresentMode(QR_PRESENT_MODE_MAILBOX)
    , surfaceExtent{ UINT32_MAX, UINT32_MAX }
    , isPresentMode(QR_PRESENT_MODE_MAILBOX)
    , swapchain(VK_NULL_HANDLE)
    , swapchainImages{}
    , swapchainViews{}
    , presentFencesSupported(_swapchainMaintenance1Supported)
    , usePresentFences(_swapchainMaintenance1Supported)
    , presentWait2Supported(_presentWait2Supported)
    , surfacePresentWait2Supported(false)
    , usePresentWait2(false)
    , currentPresentId(0)
    , waitablePresentId(0)
    , maxFrameLatency(0)
    , presentFpsX10(0)
    , recreatePending(false)
    , currentSwapchainIndex(UINT32_MAX)
    , subscribers{}
    , cachedSurfaceCaps{}
    , cachedSurfaceCapsResult(VK_SUCCESS)
    , cachedSurfaceCapsValid(false)
    , cachedIsExtentOptimal(false)
{
    RefreshSurfaceFormats();
    SelectActiveSurfaceFormat();

    uint32_t presentModeCount = 0;
    VkResult r = vkGetPhysicalDeviceSurfacePresentModesKHR(physDevice, surface, &presentModeCount, nullptr);
    VK_CHECKERROR(r);

    std::vector<VkPresentModeKHR> presentModes(presentModeCount);
    r = vkGetPhysicalDeviceSurfacePresentModesKHR(physDevice, surface, &presentModeCount, presentModes.data());
    VK_CHECKERROR(r);

    supportedPresentModes = std::move(presentModes);
}

bool Swapchain::IsExtentOptimal() const
{
    if (cachedSurfaceCapsValid && cachedIsExtentOptimal)
    {
        return true;
    }

    ResetSurfaceCapabilitiesCache();

    VkSurfaceCapabilitiesKHR surfCapabilities;
    const VkResult r = GetSurfaceCapabilities(&surfCapabilities);

    if (r == VK_ERROR_SURFACE_LOST_KHR)
    {
        return false;
    }

    VK_CHECKERROR(r);

    return cachedIsExtentOptimal;
}

bool Swapchain::HasValidExtent() const
{
    ResetSurfaceCapabilitiesCache();
    return IsExtentOptimal();
}

VkResult Swapchain::GetSurfaceCapabilities(VkSurfaceCapabilitiesKHR *outCaps) const
{
    if (!cachedSurfaceCapsValid)
    {
        cachedSurfaceCapsResult = vkGetPhysicalDeviceSurfaceCapabilitiesKHR(physDevice, surface, &cachedSurfaceCaps);
        cachedSurfaceCapsValid = (cachedSurfaceCapsResult == VK_SUCCESS);

        if (cachedSurfaceCapsValid)
        {
            cachedIsExtentOptimal =
                !IsNullExtent(cachedSurfaceCaps.maxImageExtent) &&
                !IsNullExtent(cachedSurfaceCaps.currentExtent);
        }
    }

    *outCaps = cachedSurfaceCaps;
    return cachedSurfaceCapsResult;
}

void Swapchain::ResetSurfaceCapabilitiesCache() const
{
    cachedSurfaceCapsValid = false;
}

bool Swapchain::TryGetOptimalExtent(VkExtent2D &outExtent) const
{
    VkSurfaceCapabilitiesKHR surfCapabilities;
    const VkResult r = GetSurfaceCapabilities(&surfCapabilities);
    if (r != VK_SUCCESS)
    {
        return false;
    }

    if (IsNullExtent(surfCapabilities.maxImageExtent) || IsNullExtent(surfCapabilities.currentExtent))
    {
        return false;
    }

    if (surfCapabilities.currentExtent.width == UINT32_MAX || surfCapabilities.currentExtent.height == UINT32_MAX)
    {
        outExtent = surfCapabilities.maxImageExtent;
        return true;
    }

    outExtent = surfCapabilities.currentExtent;
    return true;
}

VkExtent2D Swapchain::GetOptimalExtent() const
{
    VkSurfaceCapabilitiesKHR surfCapabilities;
    VK_CHECKERROR(GetSurfaceCapabilities(&surfCapabilities));

    if (IsNullExtent(surfCapabilities.maxImageExtent) || IsNullExtent(surfCapabilities.currentExtent))
    {
        throw QrException(QR_WRONG_FUNCTION_CALL, "Surface has 0 extent. Prevent calling qray functions in that case");
    }

    if (surfCapabilities.currentExtent.width == UINT32_MAX || surfCapabilities.currentExtent.height == UINT32_MAX)
    {
        return surfCapabilities.maxImageExtent;
    }

    return surfCapabilities.currentExtent;
}

bool Swapchain::RequestPresentMode(QrPresentMode mode)
{
    const QrPresentMode effectiveMode = ResolveEffectivePresentMode(mode, ShouldUseFrameGenerationSwapchain());
    const VkPresentModeKHR vkMode = GetVkPresentMode(effectiveMode);
    if (std::find(supportedPresentModes.begin(), supportedPresentModes.end(), vkMode) == supportedPresentModes.end())
    {
        std::string message = std::string("Requested Vulkan present mode ") + VkPresentModeName(vkMode) + " is unsupported (surface supports:";
        for (const VkPresentModeKHR supported : supportedPresentModes)
        {
            message += ' ';
            message += VkPresentModeName(supported);
        }
        message += ')';

        if (print)
        {
            print(message.c_str());
        }
        throw QrException(QR_FEATURE_UNAVAILABLE, message);
    }

    requestedPresentMode = mode;
    return effectiveMode != isPresentMode;
}

void Swapchain::SetFullscreenExclusive(bool want, bool focus)
{
    const bool regainedFocus = !hasFocus && focus;

    if (!want)
    {
        exclusiveDenied = false;
    }

    wantFullscreenExclusive = want;
    hasFocus = focus;

    if (regainedFocus && surface != VK_NULL_HANDLE)
    {
        RefreshHdrDisplayFormatSelection();
    }
}

void Swapchain::SetPrintFunction(PrintFunction pfnPrint)
{
    print = std::move(pfnPrint);
}

void Swapchain::SetHdrMetadataFunction(PFN_vkSetHdrMetadataEXT pfnSetHdrMetadata)
{
    setHdrMetadata = pfnSetHdrMetadata;
}

void Swapchain::SetFrameGeneration(std::shared_ptr<FidelityFX::FrameGeneration> fg)
{
    const bool instanceChanged = (fg.get() != frameGeneration.get());
    frameGeneration = std::move(fg);
    const QrFrameGenerationMode requestedMode =
        frameGeneration != nullptr ? frameGeneration->GetRequestedConfig().mode : QR_FRAME_GENERATION_MODE_OFF;
    if (instanceChanged || requestedMode != fgFallbackFailedMode)
    {
        fgSwapchainFallbackFailed = false;
        fgFallbackFailedMode = QR_FRAME_GENERATION_MODE_OFF;
    }
    const bool wantFg = frameGeneration != nullptr && frameGeneration->WantsEnabled() &&
                        frameGeneration->IsAvailable(requestedMode) &&
                        !(fgSwapchainFallbackFailed && requestedMode == fgFallbackFailedMode);
    if (wantFg != fgRequested)
    {
        fgRequested = wantFg;
        recreatePending = true;
    }
}

void Swapchain::RefreshSurfaceFormats()
{
    uint32_t formatCount = 0;
    VkResult r = vkGetPhysicalDeviceSurfaceFormatsKHR(physDevice, surface, &formatCount, nullptr);
    VK_CHECKERROR(r);

    std::vector<VkSurfaceFormatKHR> availableFormats(formatCount);
    r = vkGetPhysicalDeviceSurfaceFormatsKHR(physDevice, surface, &formatCount, availableFormats.data());
    VK_CHECKERROR(r);

    if (availableFormats.empty())
    {
        throw QrException(QR_GRAPHICS_API_ERROR, "Vulkan surface reported no supported formats");
    }

    cachedSurfaceFormats = std::move(availableFormats);
    surfaceHdrSupported = HasHdrSurfaceSupport(cachedSurfaceFormats.data(), cachedSurfaceFormats.size());
    PublishHdrDisplayStatus();
}

bool Swapchain::RefreshHdrDisplayFormatSelection()
{
    if (surface != VK_NULL_HANDLE)
    {
        RefreshSurfaceFormats();
    }

    const SwapchainFormatSelection selection = SelectSwapchainSurfaceFormat(
        cachedSurfaceFormats.data(), cachedSurfaceFormats.size(), requestedHdr.mode,
        ShouldUseFrameGenerationSwapchain());
    surfaceHdrSupported = selection.hdrSupported;

    const bool formatChanged = selection.surfaceFormat.format != surfaceFormat.format ||
                               selection.surfaceFormat.colorSpace != surfaceFormat.colorSpace;
    if (formatChanged)
    {
        hdrRecreatePending = true;
        hdrMetadataDirty = true;
    }
    PublishHdrDisplayStatus();
    return formatChanged;
}

void Swapchain::SelectActiveSurfaceFormat()
{
    const SwapchainFormatSelection selection = SelectSwapchainSurfaceFormat(
        cachedSurfaceFormats.data(), cachedSurfaceFormats.size(), requestedHdr.mode,
        ShouldUseFrameGenerationSwapchain());
    surfaceFormat = selection.surfaceFormat;
    activeHdrMode = selection.activeMode;
    surfaceHdrSupported = selection.hdrSupported;
    hdrRecreatePending = false;
    PublishHdrDisplayStatus();
}

void Swapchain::PublishHdrDisplayStatus() noexcept
{
    const uint32_t flags =
        (surfaceHdrSupported ? 1u : 0u) |
        (activeHdrMode != QR_HDR_DISPLAY_MODE_OFF ? 2u : 0u) |
        ((static_cast<uint32_t>(activeHdrMode) & 0xFFu) << 8);
    publishedHdrPeakBits.store(std::bit_cast<uint32_t>(requestedHdr.peakBrightnessNits),
                               std::memory_order_release);
    publishedHdrPaperWhiteBits.store(std::bit_cast<uint32_t>(requestedHdr.paperWhiteNits),
                                     std::memory_order_release);
    publishedHdrFlags.store(flags, std::memory_order_release);
}

void Swapchain::ApplyHdrMetadata()
{
    hdrMetadataDirty = false;
    if (setHdrMetadata == nullptr || swapchain == VK_NULL_HANDLE ||
        activeHdrMode != QR_HDR_DISPLAY_MODE_HDR10_PQ)
    {
        return;
    }

    VkHdrMetadataEXT metadata = {};
    metadata.sType = VK_STRUCTURE_TYPE_HDR_METADATA_EXT;
    metadata.displayPrimaryRed = { 0.708f, 0.292f };
    metadata.displayPrimaryGreen = { 0.170f, 0.797f };
    metadata.displayPrimaryBlue = { 0.131f, 0.046f };
    metadata.whitePoint = { 0.3127f, 0.3290f };
    metadata.maxLuminance = requestedHdr.peakBrightnessNits;
    metadata.minLuminance = 0.001f;
    metadata.maxContentLightLevel = requestedHdr.peakBrightnessNits;
    metadata.maxFrameAverageLightLevel = requestedHdr.paperWhiteNits;
    if (fgSwapchainActive && fgFunctions.setHdrMetadata != nullptr)
    {
        fgFunctions.setHdrMetadata(device, 1, &swapchain, &metadata);
    }
    else
    {
        setHdrMetadata(device, 1, &swapchain, &metadata);
    }
}

bool Swapchain::SetHdrDisplay(const QrHdrDisplayInfo &info)
{
    const QrHdrDisplayMode mode =
        info.mode <= QR_HDR_DISPLAY_MODE_AUTO ? info.mode : QR_HDR_DISPLAY_MODE_OFF;
    const float peak = (std::isfinite(info.peakBrightnessNits) && info.peakBrightnessNits > 0.0f)
        ? std::clamp(info.peakBrightnessNits, 200.0f, 10000.0f)
        : QR_DEFAULT_HDR_PEAK_NITS;
    const float paperWhite = (std::isfinite(info.paperWhiteNits) && info.paperWhiteNits > 0.0f)
        ? std::clamp(info.paperWhiteNits, 80.0f, std::min(peak, 1000.0f))
        : std::min(QR_DEFAULT_HDR_PAPER_WHITE, peak);

    const bool changed = requestedHdr.mode != mode ||
                         std::abs(requestedHdr.peakBrightnessNits - peak) > 0.1f ||
                         std::abs(requestedHdr.paperWhiteNits - paperWhite) > 0.1f;
    if (!changed)
    {
        return false;
    }

    requestedHdr = { mode, peak, paperWhite };

    if (!RefreshHdrDisplayFormatSelection() && activeHdrMode == QR_HDR_DISPLAY_MODE_HDR10_PQ)
    {
        ApplyHdrMetadata();
    }

    return true;
}

QrHdrDisplayStatus Swapchain::GetHdrDisplayStatus() const
{
    const uint32_t flags = publishedHdrFlags.load(std::memory_order_acquire);
    QrHdrDisplayStatus status = {};
    status.hdrSupported = (flags & 1u) != 0u ? QR_TRUE : QR_FALSE;
    status.hdrActive = (flags & 2u) != 0u ? QR_TRUE : QR_FALSE;
    status.activeMode = static_cast<QrHdrDisplayMode>((flags >> 8) & 0xFFu);
    status.peakBrightnessNits = std::bit_cast<float>(
        publishedHdrPeakBits.load(std::memory_order_acquire));
    status.paperWhiteNits = std::bit_cast<float>(
        publishedHdrPaperWhiteBits.load(std::memory_order_acquire));
    return status;
}

QrHdrDisplayStatus Swapchain::GetEffectiveHdrStatus() const
{
    if (!hdrRecreatePending)
    {
        return GetHdrDisplayStatus();
    }

    const SwapchainFormatSelection selection = SelectSwapchainSurfaceFormat(
        cachedSurfaceFormats.data(), cachedSurfaceFormats.size(), requestedHdr.mode,
        ShouldUseFrameGenerationSwapchain());
    QrHdrDisplayStatus status = {};
    status.hdrSupported = selection.hdrSupported ? QR_TRUE : QR_FALSE;
    status.hdrActive = selection.activeMode != QR_HDR_DISPLAY_MODE_OFF ? QR_TRUE : QR_FALSE;
    status.activeMode = selection.activeMode;
    status.peakBrightnessNits = requestedHdr.peakBrightnessNits;
    status.paperWhiteNits = requestedHdr.paperWhiteNits;
    return status;
}

bool Swapchain::WantFullscreenExclusive() const
{
    return wantFullscreenExclusive && hasFocus && fullScreenExclusiveSupported && !exclusiveDenied;
}

void Swapchain::SetMaxFrameLatency(uint64_t frames)
{
    maxFrameLatency = frames > 8 ? 8 : frames;
}

bool Swapchain::IsPresentWaitActive() const
{
    return usePresentWait2;
}

bool Swapchain::GetPresentFpsX10(uint32_t *pFpsX10) const
{
    const uint32_t fpsX10 = presentFpsX10.load(std::memory_order_acquire);
    if (pFpsX10 != nullptr)
    {
        *pFpsX10 = fpsX10;
    }
    return fpsX10 != 0;
}

const char *Swapchain::GetPresentModeName() const
{
    return VkPresentModeName(GetVkPresentMode(isPresentMode));
}

VkPresentModeKHR Swapchain::GetVkPresentMode(QrPresentMode mode) const
{
    const std::optional<VkPresentModeKHR> vkMode = TryMapPresentMode(mode);
    if (!vkMode)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Unknown QrPresentMode");
    }

    return *vkMode;
}

bool Swapchain::IsWaitablePresentMode(QrPresentMode mode) const
{
    return UsesPresentWait2(mode);
}

bool Swapchain::PrepareForFrame()
{
    return RecreateIfNeeded(true);
}

bool Swapchain::IsRecreatePending() const
{
    return recreatePending;
}

bool Swapchain::EvaluateRecreateParametersChanged(const VkExtent2D &requestedExtent,
                                                  QrPresentMode &outEffectivePresentMode)
{
    if (!AreExtentsEqual(requestedExtent, surfaceExtent) ||
        requestedPresentMode != isPresentMode || hdrRecreatePending)
    {
        fgSwapchainFallbackFailed = false;
    }

    const bool wantFg = ShouldUseFrameGenerationSwapchain();
    fgRequested = wantFg;
    outEffectivePresentMode = ResolveEffectivePresentMode(requestedPresentMode, wantFg);
    const bool wantPresentWait2 =
        WantsPresentWait2(surfacePresentWait2Supported, maxFrameLatency, outEffectivePresentMode, wantFg);
    return swapchain == VK_NULL_HANDLE ||
           !AreExtentsEqual(requestedExtent, surfaceExtent) || outEffectivePresentMode != isPresentMode ||
           usePresentWait2 != wantPresentWait2 || WantFullscreenExclusive() != createdExclusive ||
           hdrRecreatePending || (wantFg != fgSwapchainActive);
}

bool Swapchain::RecreateIfNeeded(bool allowRecreate)
{
    ResetSurfaceCapabilitiesCache();

    VkExtent2D requestedExtent = {};
    if (!TryGetOptimalExtent(requestedExtent))
    {
        recreatePending = true;
        return false;
    }

    QrPresentMode effectivePresentMode = requestedPresentMode;
    const bool parametersChanged = EvaluateRecreateParametersChanged(requestedExtent, effectivePresentMode);

    const bool forceRecreate = recreateState.BeginAcquire(parametersChanged);
    const bool wasPending = recreatePending;
    if (!parametersChanged && !forceRecreate && !wasPending)
    {
        return false;
    }

    if (!allowRecreate)
    {
        recreatePending = true;
        return false;
    }

    recreatePending = false;
    return TryRecreate(requestedExtent, effectivePresentMode, forceRecreate || wasPending);
}

bool Swapchain::WaitForPresentWait2IfNeeded(bool allowRecreate, SwapchainAcquireTimings &timings)
{
    using Clock = std::chrono::steady_clock;

    if (!usePresentWait2 || sVkWaitForPresent2KHR == nullptr || currentPresentId + 1 <= maxFrameLatency)
    {
        return true;
    }

    const uint64_t targetPresentId = currentPresentId + 1 - maxFrameLatency;
    if (targetPresentId > waitablePresentId)
    {
        return true;
    }

    const Clock::time_point waitStart = Clock::now();

    VkPresentWait2InfoKHR waitInfo = {};
    waitInfo.sType = VK_STRUCTURE_TYPE_PRESENT_WAIT_2_INFO_KHR;
    waitInfo.presentId = targetPresentId;
    waitInfo.timeout = 50ull * 1000ull * 1000ull;

    const VkResult waitResult = sVkWaitForPresent2KHR(device, swapchain, &waitInfo);
    timings.presentWaitMs +=
        std::chrono::duration<float, std::milli>(Clock::now() - waitStart).count();

    if (waitResult == VK_ERROR_OUT_OF_DATE_KHR)
    {
        if (!allowRecreate)
        {
            recreatePending = true;
            return false;
        }

        ResetSurfaceCapabilitiesCache();
        VkExtent2D optimalExtent = {};
        if (!TryGetOptimalExtent(optimalExtent) ||
            !TryRecreate(optimalExtent, requestedPresentMode, true) ||
            swapchain == VK_NULL_HANDLE)
        {
            recreatePending = true;
            return false;
        }
    }

    return true;
}

void Swapchain::UpdateFullscreenExclusiveState()
{
    if (createdExclusive && !exclusiveAcquired && acquireFullScreenExclusive != nullptr)
    {
        if (acquireFullScreenExclusive(device, swapchain) == VK_SUCCESS)
        {
            exclusiveAcquired = true;

            if (print)
            {
                print("RHI: full screen exclusive acquired");
            }
        }
    }
    else if (exclusiveAcquired && !createdExclusive && releaseFullScreenExclusive != nullptr)
    {
        if (releaseFullScreenExclusive(device, swapchain) == VK_SUCCESS)
        {
            exclusiveAcquired = false;

            if (print)
            {
                print("RHI: full screen exclusive released");
            }
        }
    }
}

bool Swapchain::ShouldAbortAcquire() const
{
    return recreatePending || swapchain == VK_NULL_HANDLE || IsNullExtent(surfaceExtent);
}

bool Swapchain::TryHandleAcquireOutOfDate(VkResult r, bool allowRecreate)
{
    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_FULL_SCREEN_EXCLUSIVE_MODE_LOST_EXT)
    {
        if (!allowRecreate)
        {
            recreatePending = true;
            return false;
        }

        ResetSurfaceCapabilitiesCache();
        VkExtent2D optimalExtent = {};
        if (!TryGetOptimalExtent(optimalExtent) ||
            !TryRecreate(optimalExtent, requestedPresentMode, true) ||
            swapchain == VK_NULL_HANDLE)
        {
            recreatePending = true;
            return false;
        }
        return true;
    }

    if (r == VK_ERROR_SURFACE_LOST_KHR)
    {
        ResetSurfaceCapabilitiesCache();
        recreatePending = true;
        return false;
    }

    VK_CHECKERROR(r);
    throw QrException(QR_GRAPHICS_API_ERROR, "Unexpected vkAcquireNextImageKHR result: " + std::to_string(r));
}

SwapchainAcquireTimings Swapchain::AcquireImage(VkSemaphore imageAvailableSemaphore, bool allowRecreate)
{
    using Clock = std::chrono::steady_clock;

    SwapchainAcquireTimings timings;

    RecreateIfNeeded(allowRecreate);
    if (ShouldAbortAcquire())
    {
        recreatePending = true;
        return timings;
    }

    if (hdrMetadataDirty)
    {
        ApplyHdrMetadata();
    }

    PollPresentFences();

    if (!WaitForPresentWait2IfNeeded(allowRecreate, timings))
    {
        return timings;
    }
    UpdateFullscreenExclusiveState();

    constexpr uint32_t MAX_ACQUIRE_ATTEMPTS = 8;
    for (uint32_t attempt = 0; attempt < MAX_ACQUIRE_ATTEMPTS; attempt++)
    {
        if (ShouldAbortAcquire())
        {
            recreatePending = true;
            return timings;
        }

        const Clock::time_point acquireStart = Clock::now();
        const VkResult r = (fgSwapchainActive && fgFunctions.acquireNextImage != nullptr)
            ? fgFunctions.acquireNextImage(device, swapchain, UINT64_MAX,
                                           imageAvailableSemaphore, VK_NULL_HANDLE, &currentSwapchainIndex)
            : vkAcquireNextImageKHR(device, swapchain, UINT64_MAX,
                                    imageAvailableSemaphore, VK_NULL_HANDLE, &currentSwapchainIndex);
        timings.imageAcquireMs +=
            std::chrono::duration<float, std::milli>(Clock::now() - acquireStart).count();

        recreateState.Acquired(r);

        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
        {
            timings.acquired = true;
            return timings;
        }

        if (!TryHandleAcquireOutOfDate(r, allowRecreate))
        {
            return timings;
        }
    }

    recreatePending = true;
    return timings;
}

void Swapchain::PreparePresentFenceForPresent(VkSwapchainPresentFenceInfoKHR &fenceInfo,
                                             VkPresentInfoKHR &presentInfo,
                                             SwapchainPresentTimings &timings)
{
    using Clock = std::chrono::steady_clock;

    if (presentFencePending[currentSwapchainIndex])
    {
        const Clock::time_point waitStart = Clock::now();
        VK_CHECKERROR(vkWaitForFences(device, 1, &presentFences[currentSwapchainIndex], VK_TRUE, UINT64_MAX));
        VK_CHECKERROR(vkResetFences(device, 1, &presentFences[currentSwapchainIndex]));
        timings.fenceWaitMs +=
            std::chrono::duration<float, std::milli>(Clock::now() - waitStart).count();
        presentFencePending[currentSwapchainIndex] = 0;
    }

    fenceInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_PRESENT_FENCE_INFO_KHR;
    fenceInfo.swapchainCount = 1;
    fenceInfo.pFences = &presentFences[currentSwapchainIndex];
    fenceInfo.pNext = presentInfo.pNext;
    presentInfo.pNext = &fenceInfo;
}

void Swapchain::HandlePresentOutOfDate()
{
    ResetSurfaceCapabilitiesCache();
    VkExtent2D optimalExtent = {};
    if (TryGetOptimalExtent(optimalExtent))
    {
        TryRecreate(optimalExtent, requestedPresentMode, true);
    }
    else
    {
        recreatePending = true;
    }
}

SwapchainPresentTimings Swapchain::Present(const std::shared_ptr<Queues> &queues, VkSemaphore renderFinishedSemaphore)
{
    SwapchainPresentTimings timings;
    if (swapchain == VK_NULL_HANDLE || renderFinishedSemaphore == VK_NULL_HANDLE)
    {
        recreatePending = true;
        return timings;
    }

    VkPresentInfoKHR presentInfo{};
    presentInfo.sType = VK_STRUCTURE_TYPE_PRESENT_INFO_KHR;
    presentInfo.waitSemaphoreCount = 1;
    presentInfo.pWaitSemaphores = &renderFinishedSemaphore;
    presentInfo.swapchainCount = 1;
    presentInfo.pSwapchains = &swapchain;
    presentInfo.pImageIndices = &currentSwapchainIndex;

    VkSwapchainPresentFenceInfoKHR presentFenceInfo{};
    if (usePresentFences)
    {
        PreparePresentFenceForPresent(presentFenceInfo, presentInfo, timings);
    }

    const uint64_t nextPresentId = currentPresentId + 1;
    VkPresentId2KHR presentIdInfo{};
    if (usePresentWait2)
    {
        presentIdInfo.sType = VK_STRUCTURE_TYPE_PRESENT_ID_2_KHR;
        presentIdInfo.swapchainCount = 1;
        presentIdInfo.pPresentIds = &nextPresentId;
        presentIdInfo.pNext = presentInfo.pNext;
        presentInfo.pNext = &presentIdInfo;
    }

    const VkResult r = (fgSwapchainActive && fgFunctions.queuePresent != nullptr)
        ? fgFunctions.queuePresent(queues->GetGraphics(), &presentInfo)
        : vkQueuePresentKHR(queues->GetGraphics(), &presentInfo);
    recreateState.Presented(r);
    PollFrameGenerationPresentCount();

    if (usePresentFences &&
        (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR || r == VK_ERROR_OUT_OF_DATE_KHR))
    {
        presentFencePending[currentSwapchainIndex] = 1;
    }

    if (usePresentWait2)
    {
        currentPresentId = nextPresentId;

        if (r == VK_SUCCESS || r == VK_SUBOPTIMAL_KHR)
        {
            waitablePresentId = nextPresentId;
        }
    }

    if (r == VK_ERROR_OUT_OF_DATE_KHR)
    {
        HandlePresentOutOfDate();
    }

    return timings;
}

void Swapchain::PollPresentFences()
{
    PollFrameGenerationPresentCount();

    if (!usePresentFences)
    {
        return;
    }

    for (size_t i = 0; i < presentFences.size(); i++)
    {
        if (!presentFencePending[i])
        {
            continue;
        }

        const VkResult result = vkGetFenceStatus(device, presentFences[i]);
        if (result == VK_NOT_READY)
        {
            continue;
        }

        VK_CHECKERROR(result);
        VK_CHECKERROR(vkResetFences(device, 1, &presentFences[i]));
        presentFencePending[i] = 0;
        ObservePresentCompletion();
    }
}

void Swapchain::PollFrameGenerationPresentCount()
{
    if (!fgSwapchainActive || swapchain == VK_NULL_HANDLE || fgFunctions.getLastPresentCount == nullptr)
    {
        return;
    }

    using Clock = std::chrono::steady_clock;
    const uint64_t nowUs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    const uint64_t count = fgFunctions.getLastPresentCount(swapchain);
    if (const std::optional<uint32_t> fpsX10 = presentFpsTracker.ObserveMonotonicCount(count, nowUs))
    {
        presentFpsX10.store(*fpsX10, std::memory_order_release);
    }
}

void Swapchain::ObservePresentCompletion()
{
    using Clock = std::chrono::steady_clock;

    const uint64_t nowUs = static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::microseconds>(Clock::now().time_since_epoch()).count());
    if (const std::optional<uint32_t> fpsX10 = presentFpsTracker.ObserveFrames(1u, nowUs))
    {
        presentFpsX10.store(*fpsX10, std::memory_order_release);
    }
}

bool Swapchain::TryRecreate(const VkExtent2D &newExtent, QrPresentMode mode, bool force)
{
    if (IsNullExtent(newExtent))
    {
        recreatePending = true;
        return false;
    }

    if (!AreExtentsEqual(surfaceExtent, newExtent) || isPresentMode != mode || hdrRecreatePending)
    {
        fgSwapchainFallbackFailed = false;
    }

    const bool wantFg = ShouldUseFrameGenerationSwapchain();
    fgRequested = wantFg;
    const QrPresentMode effectiveMode = ResolveEffectivePresentMode(mode, wantFg);
    const bool wantPresentWait2 =
        WantsPresentWait2(surfacePresentWait2Supported, maxFrameLatency, effectiveMode, wantFg);

    if (!force && swapchain != VK_NULL_HANDLE &&
        AreExtentsEqual(surfaceExtent, newExtent) && isPresentMode == effectiveMode &&
        usePresentWait2 == wantPresentWait2 && WantFullscreenExclusive() == createdExclusive &&
        !hdrRecreatePending && fgRequested == fgSwapchainActive)
    {
        return false;
    }

    cmdManager->WaitDeviceIdle();

    const VkSwapchainKHR oldSwapchain = DestroyWithoutSwapchain();
    Create(newExtent.width, newExtent.height, effectiveMode, oldSwapchain);

    return swapchain != VK_NULL_HANDLE;
}

bool Swapchain::TryCreateFrameGenerationSwapchain(VkSwapchainCreateInfoKHR &swapchainInfo,
                                                  VkSwapchainKHR &oldSwapchain,
                                                  VkResult &outResult)
{
    swapchainInfo.oldSwapchain = VK_NULL_HANDLE;
    if (oldSwapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(device, oldSwapchain, nullptr);
        oldSwapchain = VK_NULL_HANDLE;
    }
    if (frameGeneration->CreateSwapchainContext(swapchainInfo, &swapchain, fgFunctions))
    {
        outResult = VK_SUCCESS;
        return true;
    }
    swapchain = VK_NULL_HANDLE;
    outResult = vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain);
    return false;
}

bool Swapchain::QueryPresentWait2Support(QrPresentMode mode) const
{
    if (!presentWait2Supported || sVkGetPhysicalDeviceSurfaceCapabilities2KHR == nullptr)
    {
        return false;
    }

    VkSurfaceCapabilitiesPresentId2KHR presentId2Capabilities = {};
    presentId2Capabilities.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_ID_2_KHR;

    VkSurfaceCapabilitiesPresentWait2KHR presentWait2Capabilities = {};
    presentWait2Capabilities.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_PRESENT_WAIT_2_KHR;
    presentWait2Capabilities.pNext = &presentId2Capabilities;

    VkSurfacePresentModeKHR presentModeInfo = {};
    presentModeInfo.sType = VK_STRUCTURE_TYPE_SURFACE_PRESENT_MODE_KHR;
    presentModeInfo.presentMode = GetVkPresentMode(mode);

    VkPhysicalDeviceSurfaceInfo2KHR surfaceInfo = {};
    surfaceInfo.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SURFACE_INFO_2_KHR;
    surfaceInfo.pNext = &presentModeInfo;
    surfaceInfo.surface = surface;

    VkSurfaceCapabilities2KHR surfaceCapabilities2 = {};
    surfaceCapabilities2.sType = VK_STRUCTURE_TYPE_SURFACE_CAPABILITIES_2_KHR;
    surfaceCapabilities2.pNext = &presentWait2Capabilities;

    if (sVkGetPhysicalDeviceSurfaceCapabilities2KHR(physDevice, &surfaceInfo, &surfaceCapabilities2) != VK_SUCCESS)
    {
        return false;
    }
    return presentId2Capabilities.presentId2Supported && presentWait2Capabilities.presentWait2Supported;
}

bool Swapchain::ShouldUseFrameGenerationSwapchain() const
{
    if (frameGeneration == nullptr || !frameGeneration->WantsEnabled())
    {
        return false;
    }
    const QrFrameGenerationMode mode = frameGeneration->GetRequestedConfig().mode;
    if (fgSwapchainFallbackFailed && mode == fgFallbackFailedMode)
    {
        return false;
    }
    return frameGeneration->IsAvailable(mode);
}

void Swapchain::ApplyFrameGenerationSwapchainUsage(VkSwapchainCreateInfoKHR &swapchainInfo,
                                                   const VkSurfaceCapabilitiesKHR &surfCapabilities,
                                                   bool useFgSwapchain) const
{
    if (!useFgSwapchain)
    {
        return;
    }
    auto canAddUsage = [&](VkImageUsageFlagBits flag) {
        if ((surfCapabilities.supportedUsageFlags & flag) == 0)
        {
            return false;
        }
        VkImageFormatProperties fmtProps = {};
        return vkGetPhysicalDeviceImageFormatProperties(
            physDevice, swapchainInfo.imageFormat, VK_IMAGE_TYPE_2D,
            VK_IMAGE_TILING_OPTIMAL, swapchainInfo.imageUsage | flag, 0, &fmtProps) == VK_SUCCESS;
    };
    if (canAddUsage(VK_IMAGE_USAGE_SAMPLED_BIT))
    {
        swapchainInfo.imageUsage |= VK_IMAGE_USAGE_SAMPLED_BIT;
    }
    if (canAddUsage(VK_IMAGE_USAGE_STORAGE_BIT))
    {
        swapchainInfo.imageUsage |= VK_IMAGE_USAGE_STORAGE_BIT;
    }
}

VkResult Swapchain::CreateNativeOrFrameGenerationSwapchain(VkSwapchainCreateInfoKHR &swapchainInfo,
                                                           VkSwapchainKHR &oldSwapchain,
                                                           bool useFgSwapchain)
{
    fgSwapchainActive = false;
    fgFunctions = {};
    VkResult result = VK_SUCCESS;
    if (useFgSwapchain)
    {
        fgSwapchainActive = TryCreateFrameGenerationSwapchain(swapchainInfo, oldSwapchain, result);
        if (!fgSwapchainActive && frameGeneration != nullptr)
        {
            fgSwapchainFallbackFailed = true;
            fgFallbackFailedMode = frameGeneration->GetRequestedConfig().mode;
        }
    }
    else
    {
        result = vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain);
    }
    usePresentFences = !fgSwapchainActive && presentFencesSupported;
    return result;
}

PFN_vkGetSwapchainImagesKHR Swapchain::ResolveGetSwapchainImagesFn() const
{
    if (fgSwapchainActive && fgFunctions.getSwapchainImages != nullptr)
    {
        return fgFunctions.getSwapchainImages;
    }
    return vkGetSwapchainImagesKHR;
}

void Swapchain::AbortSwapchainCreate(VkSwapchainKHR &oldSwapchain)
{
    if (oldSwapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(device, oldSwapchain, nullptr);
        oldSwapchain = VK_NULL_HANDLE;
    }
    swapchain = VK_NULL_HANDLE;
    surfaceExtent = { 0u, 0u };
    recreatePending = true;
}

VkExtent2D Swapchain::ResolveSwapchainExtent(const VkSurfaceCapabilitiesKHR &caps,
                                             uint32_t newWidth,
                                             uint32_t newHeight) const
{
    if (caps.currentExtent.width != UINT32_MAX && caps.currentExtent.height != UINT32_MAX)
    {
        return caps.currentExtent;
    }
    return VkExtent2D{
        std::clamp(newWidth, caps.minImageExtent.width, caps.maxImageExtent.width),
        std::clamp(newHeight, caps.minImageExtent.height, caps.maxImageExtent.height),
    };
}

void Swapchain::Create(uint32_t newWidth, uint32_t newHeight, QrPresentMode mode, VkSwapchainKHR oldSwapchain)
{
    RefreshSurfaceFormats();
    SelectActiveSurfaceFormat();
    const bool useFgSwapchain = ShouldUseFrameGenerationSwapchain();
    const QrPresentMode effectiveMode = ResolveEffectivePresentMode(mode, useFgSwapchain);
    isPresentMode = effectiveMode;
    surfaceExtent = { newWidth, newHeight };
    currentPresentId = 0;
    waitablePresentId = 0;
    presentFpsTracker.Reset();
    presentFpsX10.store(0, std::memory_order_release);
    exclusiveAcquired = false;

    assert(swapchain == VK_NULL_HANDLE);
    assert(swapchainImages.empty());
    assert(swapchainViews.empty());
    assert(renderFinishedSemaphores.empty());
    assert(presentFences.empty());

    ResetSurfaceCapabilitiesCache();

    VkSurfaceCapabilitiesKHR surfCapabilities = {};
    VkResult r = GetSurfaceCapabilities(&surfCapabilities);
    if (r != VK_SUCCESS || IsNullExtent(surfCapabilities.maxImageExtent) || IsNullExtent(surfCapabilities.currentExtent))
    {
        AbortSwapchainCreate(oldSwapchain);
        return;
    }

    surfaceExtent = ResolveSwapchainExtent(surfCapabilities, newWidth, newHeight);
    if (IsNullExtent(surfaceExtent))
    {
        AbortSwapchainCreate(oldSwapchain);
        return;
    }

    uint32_t imageCount = std::max(3u, surfCapabilities.minImageCount);
    if (surfCapabilities.maxImageCount > 0)
    {
        imageCount = std::min(imageCount, surfCapabilities.maxImageCount);
    }

    surfacePresentWait2Supported = QueryPresentWait2Support(effectiveMode);
    usePresentWait2 = WantsPresentWait2(surfacePresentWait2Supported, maxFrameLatency, effectiveMode, useFgSwapchain);
    usePresentFences = !useFgSwapchain && presentFencesSupported;
    if (print)
    {
        const std::string message =
            std::string("RHI: present wait 2 is ") + (surfacePresentWait2Supported ? "supported" : "unsupported") +
            " for " + GetPresentModeName();
        print(message.c_str());
    }

    VkSwapchainCreateInfoKHR swapchainInfo{};
    swapchainInfo.sType = VK_STRUCTURE_TYPE_SWAPCHAIN_CREATE_INFO_KHR;
    swapchainInfo.surface = surface;
    swapchainInfo.minImageCount = imageCount;
    swapchainInfo.imageFormat = surfaceFormat.format;
    swapchainInfo.imageColorSpace = surfaceFormat.colorSpace;
    swapchainInfo.imageExtent = surfaceExtent;
    swapchainInfo.imageArrayLayers = 1;
    swapchainInfo.imageUsage =
        VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT |
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    ApplyFrameGenerationSwapchainUsage(swapchainInfo, surfCapabilities, useFgSwapchain);
    swapchainInfo.imageSharingMode = VK_SHARING_MODE_EXCLUSIVE;
    swapchainInfo.preTransform = surfCapabilities.currentTransform;
    swapchainInfo.compositeAlpha = VK_COMPOSITE_ALPHA_OPAQUE_BIT_KHR;
    swapchainInfo.presentMode = GetVkPresentMode(effectiveMode);
    if (usePresentWait2)
    {
        swapchainInfo.flags |= VK_SWAPCHAIN_CREATE_PRESENT_ID_2_BIT_KHR | VK_SWAPCHAIN_CREATE_PRESENT_WAIT_2_BIT_KHR;
    }
    swapchainInfo.clipped = VK_FALSE;
    swapchainInfo.oldSwapchain = oldSwapchain;

    const bool useExclusive = WantFullscreenExclusive();

#ifdef _WIN32
    VkSurfaceFullScreenExclusiveInfoEXT fullScreenExclusiveInfo = {};
    VkSurfaceFullScreenExclusiveWin32InfoEXT fullScreenExclusiveWin32Info = {};

    if (useExclusive)
    {
        fullScreenExclusiveWin32Info.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_WIN32_INFO_EXT;
        fullScreenExclusiveWin32Info.hmonitor = MonitorFromWindow((HWND)exclusiveWin32Hwnd, MONITOR_DEFAULTTOPRIMARY);

        fullScreenExclusiveInfo.sType = VK_STRUCTURE_TYPE_SURFACE_FULL_SCREEN_EXCLUSIVE_INFO_EXT;
        fullScreenExclusiveInfo.pNext = &fullScreenExclusiveWin32Info;
        fullScreenExclusiveInfo.fullScreenExclusive = VK_FULL_SCREEN_EXCLUSIVE_APPLICATION_CONTROLLED_EXT;
        swapchainInfo.pNext = &fullScreenExclusiveInfo;
    }
#endif

    createdExclusive = false;
    r = CreateNativeOrFrameGenerationSwapchain(swapchainInfo, oldSwapchain, useFgSwapchain);

    if (r != VK_SUCCESS && useExclusive)
    {
        swapchainInfo.pNext = nullptr;
        r = vkCreateSwapchainKHR(device, &swapchainInfo, nullptr, &swapchain);

        if (r == VK_SUCCESS)
        {
            exclusiveDenied = true;

            if (print)
            {
                print("Warning: RHI: the driver refused a full screen exclusive swap chain, continuing without it");
            }
        }
    }

    if (r == VK_ERROR_OUT_OF_DATE_KHR || r == VK_ERROR_SURFACE_LOST_KHR)
    {
        AbortSwapchainCreate(oldSwapchain);
        return;
    }

    VK_CHECKERROR(r);
    createdExclusive = useExclusive && !exclusiveDenied;
    ApplyHdrMetadata();

    if (oldSwapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(device, oldSwapchain, nullptr);
    }

    auto getImages = ResolveGetSwapchainImagesFn();
    r = getImages(device, swapchain, &imageCount, nullptr);
    VK_CHECKERROR(r);

    swapchainImages.resize(imageCount);

    r = getImages(device, swapchain, &imageCount, swapchainImages.data());
    VK_CHECKERROR(r);

    CreateImageViewsAndSyncPrimitives(imageCount);

    TransitionInitialSwapchainImages();

    CallCreateSubscribers();
}

void Swapchain::CreateImageViewsAndSyncPrimitives(uint32_t imageCount)
{
    swapchainViews.resize(imageCount);
    for (uint32_t i = 0; i < imageCount; i++)
    {
        VkImageViewCreateInfo viewInfo{};
        viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
        viewInfo.image = swapchainImages[i];
        viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
        viewInfo.format = surfaceFormat.format;
        viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };

        const VkResult viewResult = vkCreateImageView(device, &viewInfo, nullptr, &swapchainViews[i]);
        VK_CHECKERROR(viewResult);

        SET_DEBUG_NAME(device, swapchainImages[i], VK_OBJECT_TYPE_IMAGE, "Swapchain image");
        SET_DEBUG_NAME(device, swapchainViews[i], VK_OBJECT_TYPE_IMAGE_VIEW, "Swapchain image view");
    }

    // One render-finished semaphore per swapchain image, re-created with the swapchain (an image
    // count change has to bring its own pair of semaphores with it).
    {
        VkSemaphoreCreateInfo semaphoreInfo = {};
        semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

        renderFinishedSemaphores.resize(imageCount);

        for (uint32_t i = 0; i < imageCount; i++)
        {
            const VkResult semResult =
                vkCreateSemaphore(device, &semaphoreInfo, nullptr, &renderFinishedSemaphores[i]);
            VK_CHECKERROR(semResult);

            SET_DEBUG_NAME(device, renderFinishedSemaphores[i], VK_OBJECT_TYPE_SEMAPHORE,
                           "Render finished semaphore");
        }
    }

    if (usePresentFences)
    {
        VkFenceCreateInfo fenceInfo = {};
        fenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;

        presentFences.resize(imageCount);
        presentFencePending.assign(imageCount, 0);

        for (uint32_t i = 0; i < imageCount; i++)
        {
            const VkResult fenceResult =
                vkCreateFence(device, &fenceInfo, nullptr, &presentFences[i]);
            VK_CHECKERROR(fenceResult);

            SET_DEBUG_NAME(device, presentFences[i], VK_OBJECT_TYPE_FENCE, "Present fence");
        }
    }
}

void Swapchain::TransitionInitialSwapchainImages() const
{
    const VkImageLayout targetLayout = fgSwapchainActive
        ? VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
        : VK_IMAGE_LAYOUT_PRESENT_SRC_KHR;
    const VkAccessFlags dstAccess = fgSwapchainActive
        ? VK_ACCESS_SHADER_READ_BIT
        : 0;
    const VkCommandBuffer cmd = cmdManager->StartMaintenanceCmd();

    for (const VkImage image : swapchainImages)
    {
        Utils::BarrierImage(
            cmd, image,
            0, dstAccess,
            VK_IMAGE_LAYOUT_UNDEFINED, targetLayout);
    }

    cmdManager->SubmitMaintenance(cmd);
    cmdManager->WaitGraphicsIdle();
}

void Swapchain::Destroy()
{
    const VkSwapchainKHR oldSwapchain = DestroyWithoutSwapchain();
    if (oldSwapchain != VK_NULL_HANDLE)
    {
        vkDestroySwapchainKHR(device, oldSwapchain, nullptr);
    }
}

VkSwapchainKHR Swapchain::DestroyWithoutSwapchain()
{
    if (fgSwapchainActive && frameGeneration != nullptr)
    {
        frameGeneration->WaitForPresents();
    }

    vkDeviceWaitIdle(device);

    WaitPresentFences();

    if (swapchain != VK_NULL_HANDLE)
    {
        CallDestroySubscribers();
    }

    for (const VkFence fence : presentFences)
    {
        vkDestroyFence(device, fence, nullptr);
    }

    presentFences.clear();
    presentFencePending.clear();

    for (const VkSemaphore semaphore : renderFinishedSemaphores)
    {
        vkDestroySemaphore(device, semaphore, nullptr);
    }

    renderFinishedSemaphores.clear();

    for (const VkImageView view : swapchainViews)
    {
        vkDestroyImageView(device, view, nullptr);
    }

    swapchainViews.clear();
    swapchainImages.clear();

    const VkSwapchainKHR oldSwapchain = swapchain;
    swapchain = VK_NULL_HANDLE;

    if (fgSwapchainActive)
    {
        if (frameGeneration != nullptr)
        {
            frameGeneration->DestroyFrameGenerationContext(false);
            frameGeneration->DestroySwapchainContext(false);
        }
        if (oldSwapchain != VK_NULL_HANDLE && fgFunctions.destroySwapchain != nullptr)
        {
            fgFunctions.destroySwapchain(device, oldSwapchain, nullptr, reinterpret_cast<void *>(oldSwapchain));
        }
        fgSwapchainActive = false;
        fgFunctions = {};
        presentFpsTracker.Reset();
        presentFpsX10.store(0, std::memory_order_release);
        return VK_NULL_HANDLE;
    }

    return oldSwapchain;
}

void Swapchain::WaitPresentFences()
{
    constexpr uint64_t PRESENT_FENCE_TIMEOUT_NS = 2ull * 1000ull * 1000ull * 1000ull;

    for (size_t i = 0; i < presentFences.size(); i++)
    {
        if (!presentFencePending[i])
        {
            continue;
        }

        const VkResult waitResult = vkWaitForFences(device, 1, &presentFences[i], VK_TRUE, PRESENT_FENCE_TIMEOUT_NS);
        if (waitResult != VK_SUCCESS && waitResult != VK_TIMEOUT && waitResult != VK_ERROR_DEVICE_LOST)
        {
            VK_CHECKERROR(waitResult);
        }
        presentFencePending[i] = 0;
    }
}

void Swapchain::CallCreateSubscribers()
{
    for (const std::weak_ptr<ISwapchainDependency> &subscriber : subscribers)
    {
        if (const std::shared_ptr<ISwapchainDependency> locked = subscriber.lock())
        {
            locked->OnSwapchainCreate(this);
        }
    }
}

void Swapchain::CallDestroySubscribers()
{
    for (const std::weak_ptr<ISwapchainDependency> &subscriber : subscribers)
    {
        if (const std::shared_ptr<ISwapchainDependency> locked = subscriber.lock())
        {
            locked->OnSwapchainDestroy();
        }
    }
}

Swapchain::~Swapchain()
{
    Destroy();
}

void Swapchain::Subscribe(std::shared_ptr<ISwapchainDependency> subscriber)
{
    subscribers.push_back(std::move(subscriber));
}

void Swapchain::Unsubscribe(const ISwapchainDependency *subscriber)
{
    subscribers.remove_if([subscriber](const std::weak_ptr<ISwapchainDependency> &weak)
    {
        const std::shared_ptr<ISwapchainDependency> locked = weak.lock();

        if (!locked)
        {
            return true;
        }

        return locked.get() == subscriber;
    });
}

VkFormat Swapchain::GetSurfaceFormat() const
{
    return surfaceFormat.format;
}

uint32_t Swapchain::GetWidth() const
{
    return surfaceExtent.width;
}

uint32_t Swapchain::GetHeight() const
{
    return surfaceExtent.height;
}

uint32_t Swapchain::GetCurrentImageIndex() const
{
    return currentSwapchainIndex;
}

uint32_t Swapchain::GetImageCount() const
{
    assert(swapchainViews.size() == swapchainImages.size());
    return static_cast<uint32_t>(swapchainViews.size());
}

VkImageView Swapchain::GetImageView(uint32_t index) const
{
    assert(index < swapchainViews.size());
    return swapchainViews[index];
}

VkImage Swapchain::GetImage(uint32_t index) const
{
    assert(index < swapchainImages.size());
    return swapchainImages[index];
}

const VkImageView *Swapchain::GetImageViews() const
{
    if (swapchainViews.empty())
    {
        return nullptr;
    }

    return swapchainViews.data();
}

VkSemaphore Swapchain::GetRenderFinishedSemaphore(uint32_t imageIndex) const
{
    if (imageIndex >= renderFinishedSemaphores.size())
    {
        return VK_NULL_HANDLE;
    }
    return renderFinishedSemaphores[imageIndex];
}
