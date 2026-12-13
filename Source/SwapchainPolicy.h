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

#include <vulkan/vulkan.h>

#include <algorithm>
#include <cstdint>
#include <cstring>
#include <limits>
#include <optional>
#include <span>
#include <string>
#include <vector>

#include <qray/qray.h>

namespace qray
{
inline std::optional<VkPresentModeKHR> TryMapPresentMode(QrPresentMode mode) noexcept
{
    switch (mode)
    {
    case QR_PRESENT_MODE_MAILBOX:   return VK_PRESENT_MODE_MAILBOX_KHR;
    case QR_PRESENT_MODE_VSYNC:     return VK_PRESENT_MODE_FIFO_KHR;
    case QR_PRESENT_MODE_ADAPTIVE:  return VK_PRESENT_MODE_FIFO_RELAXED_KHR;
    case QR_PRESENT_MODE_IMMEDIATE: return VK_PRESENT_MODE_IMMEDIATE_KHR;
    default:                         return std::nullopt;
    }
}

inline QrPresentMode ResolveEffectivePresentMode(QrPresentMode requestedMode,
                                                 bool useFrameGeneration) noexcept
{
    return useFrameGeneration ? QR_PRESENT_MODE_VSYNC : requestedMode;
}

inline bool UsesPresentWait2(QrPresentMode mode) noexcept
{
    return mode == QR_PRESENT_MODE_VSYNC || mode == QR_PRESENT_MODE_ADAPTIVE;
}

inline bool WantsPresentWait2(bool surfacePresentWait2Supported,
                              uint64_t maxFrameLatency,
                              QrPresentMode mode,
                              bool useFrameGeneration) noexcept
{
    return !useFrameGeneration && surfacePresentWait2Supported && maxFrameLatency > 0 && UsesPresentWait2(mode);
}

/** Tracks presented frames per 500 ms window from explicit completions or a monotonic present counter. */
class PresentFpsTracker
{
public:
    static constexpr uint64_t kWindowUs = 500000;

    void Reset() noexcept
    {
        sampleStartUs = 0;
        sampleFrames = 0;
        hasMonotonicCount = false;
        lastMonotonicCount = 0;
    }

    std::optional<uint32_t> ObserveFrames(uint32_t completedFrames, uint64_t nowUs) noexcept
    {
        if (completedFrames == 0)
        {
            return std::nullopt;
        }
        if (sampleStartUs == 0)
        {
            sampleStartUs = nowUs;
        }
        sampleFrames += completedFrames;

        if (nowUs <= sampleStartUs)
        {
            return std::nullopt;
        }

        const uint64_t elapsedUs = nowUs - sampleStartUs;
        if (elapsedUs < kWindowUs)
        {
            return std::nullopt;
        }

        const double fps = static_cast<double>(sampleFrames) * 1000000.0 / static_cast<double>(elapsedUs);
        const uint32_t fpsX10 = static_cast<uint32_t>(std::clamp(fps * 10.0, 0.0, 99999.0));
        sampleStartUs = nowUs;
        sampleFrames = 0;
        return fpsX10;
    }

    std::optional<uint32_t> ObserveMonotonicCount(uint64_t totalPresents, uint64_t nowUs) noexcept
    {
        if (!hasMonotonicCount || totalPresents < lastMonotonicCount)
        {
            hasMonotonicCount = true;
            lastMonotonicCount = totalPresents;
            sampleStartUs = nowUs;
            sampleFrames = 0;
            return std::nullopt;
        }

        const uint64_t delta = totalPresents - lastMonotonicCount;
        lastMonotonicCount = totalPresents;
        if (delta == 0)
        {
            return std::nullopt;
        }

        const uint32_t clamped = static_cast<uint32_t>(
            std::min<uint64_t>(delta, std::numeric_limits<uint32_t>::max()));
        return ObserveFrames(clamped, nowUs);
    }

private:
    uint64_t sampleStartUs = 0;
    uint64_t sampleFrames = 0;
    bool     hasMonotonicCount = false;
    uint64_t lastMonotonicCount = 0;
};

class SwapchainRecreateState
{
public:
    bool BeginAcquire(bool parametersChanged)
    {
        if (parametersChanged)
        {
            forcedRecreateAttempted = false;
        }

        const bool force = !parametersChanged && suboptimal && !forcedRecreateAttempted;
        if (force)
        {
            forcedRecreateAttempted = true;
        }

        suboptimal = false;
        return force;
    }

    void Acquired(VkResult result)
    {
        if (result == VK_SUBOPTIMAL_KHR)
        {
            suboptimal = true;
        }
    }

    void Presented(VkResult result)
    {
        if (result == VK_SUBOPTIMAL_KHR)
        {
            suboptimal = true;
        }
        else if (result == VK_SUCCESS && !suboptimal)
        {
            forcedRecreateAttempted = false;
        }
    }

private:
    bool suboptimal = false;
    bool forcedRecreateAttempted = false;
};

inline void AppendSurfaceMaintenanceExtensions(
    std::vector<const char *> &enabled,
    std::span<const VkExtensionProperties> supported,
    bool surfaceCapabilities2Supported)
{
    if (!surfaceCapabilities2Supported)
    {
        return;
    }

    for (const char *name : { VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
                             VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME })
    {
        if (std::any_of(supported.begin(), supported.end(),
            [name](const VkExtensionProperties &ext) { return std::strcmp(ext.extensionName, name) == 0; }))
        {
            if (std::none_of(enabled.begin(), enabled.end(),
                [name](const char *ext) { return std::strcmp(ext, name) == 0; }))
            {
                enabled.push_back(name);
            }
        }
    }
}

inline const char *SelectSwapchainMaintenanceExtension(
    std::span<const VkExtensionProperties> supportedDevice,
    std::span<const std::string> enabledInstance)
{
    const char *deviceNames[] = { VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME,
                                 VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME };
    const char *instanceNames[] = { VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
                                   VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME };

    for (size_t i = 0; i < 2; i++)
    {
        const bool deviceSupported = std::any_of(supportedDevice.begin(), supportedDevice.end(),
            [&](const VkExtensionProperties &ext) { return std::strcmp(ext.extensionName, deviceNames[i]) == 0; });
        const bool instanceEnabled = std::any_of(enabledInstance.begin(), enabledInstance.end(),
            [&](const std::string &ext) { return ext == instanceNames[i]; });

        if (deviceSupported && instanceEnabled)
        {
            return deviceNames[i];
        }
    }

    return nullptr;
}

struct SwapchainFormatSelection
{
    VkSurfaceFormatKHR surfaceFormat = {};
    QrHdrDisplayMode activeMode = QR_HDR_DISPLAY_MODE_OFF;
    bool hdrSupported = false;
};

inline std::optional<VkSurfaceFormatKHR> FindSurfaceFormatExact(
    const VkSurfaceFormatKHR *formats, size_t count,
    VkFormat vkFormat, VkColorSpaceKHR colorSpace)
{
    for (size_t i = count; i > 0; --i)
    {
        const VkSurfaceFormatKHR &cand = formats[i - 1];
        if (cand.format == vkFormat && cand.colorSpace == colorSpace)
        {
            return cand;
        }
    }
    return std::nullopt;
}

inline std::optional<VkSurfaceFormatKHR> FindSurfaceFormatAnySpace(
    const VkSurfaceFormatKHR *formats, size_t count, VkFormat vkFormat)
{
    for (size_t i = count; i > 0; --i)
    {
        if (formats[i - 1].format == vkFormat)
        {
            return formats[i - 1];
        }
    }
    return std::nullopt;
}

inline bool HasHdrSurfaceSupport(const VkSurfaceFormatKHR *formats, size_t count)
{
    if (formats == nullptr || count == 0)
    {
        return false;
    }

    return FindSurfaceFormatExact(formats, count, VK_FORMAT_A2B10G10R10_UNORM_PACK32,
                                  VK_COLOR_SPACE_HDR10_ST2084_EXT).has_value() ||
           FindSurfaceFormatExact(formats, count, VK_FORMAT_R16G16B16A16_SFLOAT,
                                  VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT).has_value();
}

inline std::optional<VkSurfaceFormatKHR> FindPreferredSurfaceFormatList(
    const VkSurfaceFormatKHR *formats, size_t count, const VkFormat (&wanted)[2])
{
    for (const VkFormat fmt : wanted)
    {
        if (const auto match = FindSurfaceFormatExact(formats, count, fmt, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR))
        {
            return *match;
        }
    }
    for (const VkFormat fmt : wanted)
    {
        if (const auto match = FindSurfaceFormatAnySpace(formats, count, fmt))
        {
            return *match;
        }
    }
    return std::nullopt;
}

inline VkSurfaceFormatKHR SelectSdrSurfaceFormat(
    const VkSurfaceFormatKHR *formats, size_t count, bool preferUnorm = false)
{
    static constexpr VkFormat UNORM_FORMATS[2] = { VK_FORMAT_R8G8B8A8_UNORM, VK_FORMAT_B8G8R8A8_UNORM };
    static constexpr VkFormat SRGB_FORMATS[2]  = { VK_FORMAT_R8G8B8A8_SRGB,  VK_FORMAT_B8G8R8A8_SRGB };

    if (preferUnorm)
    {
        if (const auto match = FindPreferredSurfaceFormatList(formats, count, UNORM_FORMATS))
        {
            return *match;
        }
    }
    if (const auto match = FindPreferredSurfaceFormatList(formats, count, SRGB_FORMATS))
    {
        return *match;
    }
    return formats[0];
}

inline SwapchainFormatSelection SelectSwapchainSurfaceFormat(
    const VkSurfaceFormatKHR *formats, size_t count, QrHdrDisplayMode requestedMode,
    bool preferUnormSdr = false)
{
    SwapchainFormatSelection result{};
    if (formats == nullptr || count == 0)
    {
        return result;
    }

    result.hdrSupported = HasHdrSurfaceSupport(formats, count);

    const auto tryPq = FindSurfaceFormatExact(
        formats, count, VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT);
    const auto tryScrgb = FindSurfaceFormatExact(
        formats, count, VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT);

    if ((requestedMode == QR_HDR_DISPLAY_MODE_HDR10_PQ || requestedMode == QR_HDR_DISPLAY_MODE_AUTO) &&
        tryPq.has_value())
    {
        result.surfaceFormat = *tryPq;
        result.activeMode = QR_HDR_DISPLAY_MODE_HDR10_PQ;
        return result;
    }

    if ((requestedMode == QR_HDR_DISPLAY_MODE_SCRGB || requestedMode == QR_HDR_DISPLAY_MODE_AUTO) &&
        tryScrgb.has_value())
    {
        result.surfaceFormat = *tryScrgb;
        result.activeMode = QR_HDR_DISPLAY_MODE_SCRGB;
        return result;
    }

    result.surfaceFormat = SelectSdrSurfaceFormat(formats, count, preferUnormSdr);
    result.activeMode = QR_HDR_DISPLAY_MODE_OFF;
    return result;
}
}
