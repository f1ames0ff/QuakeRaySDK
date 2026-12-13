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

#include "SwapchainPolicy.h"

#include <cstdio>
#include <iostream>
#include <stdexcept>

using namespace qray;

static void Check(bool condition, const char *message)
{
    if (!condition)
    {
        throw std::runtime_error(message);
    }
}

static bool Frame(SwapchainRecreateState &state, VkResult acquire, VkResult present, bool changed = false)
{
    const bool force = state.BeginAcquire(changed);
    state.Acquired(acquire);
    state.Presented(present);
    return force;
}

static void TestEpisodes(VkResult acquire, VkResult present)
{
    SwapchainRecreateState state;
    Check(!Frame(state, acquire, present), "First suboptimal frame must remain usable");
    Check(Frame(state, acquire, present), "Next frame must rebuild once");
    for (int i = 0; i < 16; i++)
    {
        Check(!Frame(state, acquire, present), "Persistent episode must not rebuild repeatedly");
    }

    Check(!Frame(state, VK_SUCCESS, VK_SUCCESS), "Recovery frame must not rebuild");
    Check(!Frame(state, acquire, present), "New episode must start with a usable frame");
    Check(Frame(state, acquire, present), "Recovered guard must allow a new rebuild");
    Check(!Frame(state, acquire, present, true), "Parameter changes must not request an extra forced rebuild");
    Check(Frame(state, acquire, present), "Changed parameters must rearm the episode guard");
}

static std::vector<VkExtensionProperties> Properties(unsigned mask, const char *khr, const char *ext)
{
    std::vector<VkExtensionProperties> result;
    const char *names[] = { khr, ext };
    for (unsigned i = 0; i < 2; i++)
    {
        if (mask & (1u << i))
        {
            VkExtensionProperties property{};
            std::snprintf(property.extensionName, sizeof(property.extensionName), "%s", names[i]);
            result.push_back(property);
        }
    }
    return result;
}

static void TestExtensions()
{
    for (unsigned instanceMask = 0; instanceMask < 4; instanceMask++)
    {
        const auto instance = Properties(instanceMask, VK_KHR_SURFACE_MAINTENANCE_1_EXTENSION_NAME,
                                        VK_EXT_SURFACE_MAINTENANCE_1_EXTENSION_NAME);
        for (bool capabilities2 : { false, true })
        {
            std::vector<const char *> names;
            AppendSurfaceMaintenanceExtensions(names, instance, capabilities2);
            AppendSurfaceMaintenanceExtensions(names, instance, capabilities2);
            const size_t expectedCount = capabilities2 ? ((instanceMask & 1u) + ((instanceMask >> 1u) & 1u)) : 0;
            Check(names.size() == expectedCount, "Enable all supported instance spellings once, only with dependencies");

            std::vector<std::string> enabled(names.begin(), names.end());
            for (unsigned deviceMask = 0; deviceMask < 4; deviceMask++)
            {
                auto device = Properties(deviceMask, VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME,
                                         VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME);
                for (bool reverse : { false, true })
                {
                    if (reverse)
                    {
                        std::reverse(device.begin(), device.end());
                    }
                    const char *selected = SelectSwapchainMaintenanceExtension(device, enabled);
                    const unsigned pairs = capabilities2 ? (instanceMask & deviceMask) : 0;
                    const char *expected = (pairs & 1u) ? VK_KHR_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME :
                                           (pairs & 2u) ? VK_EXT_SWAPCHAIN_MAINTENANCE_1_EXTENSION_NAME : nullptr;
                    Check((selected == nullptr) == (expected == nullptr), "Select only a complete supported pair");
                    if (expected)
                    {
                        Check(std::strcmp(selected, expected) == 0, "Prefer KHR, but preserve available EXT fallback");
                    }
                }
            }
        }
    }
}

static void TestPresentModes()
{
    Check(TryMapPresentMode(QR_PRESENT_MODE_MAILBOX) == VK_PRESENT_MODE_MAILBOX_KHR,
          "Mailbox must map to VK_PRESENT_MODE_MAILBOX_KHR");
    Check(TryMapPresentMode(QR_PRESENT_MODE_VSYNC) == VK_PRESENT_MODE_FIFO_KHR,
          "VSync must map to VK_PRESENT_MODE_FIFO_KHR");
    Check(TryMapPresentMode(QR_PRESENT_MODE_ADAPTIVE) == VK_PRESENT_MODE_FIFO_RELAXED_KHR,
          "Adaptive must map to VK_PRESENT_MODE_FIFO_RELAXED_KHR");
    Check(TryMapPresentMode(QR_PRESENT_MODE_IMMEDIATE) == VK_PRESENT_MODE_IMMEDIATE_KHR,
          "Immediate must map to VK_PRESENT_MODE_IMMEDIATE_KHR");
    Check(!TryMapPresentMode(static_cast<QrPresentMode>(99)), "Unknown present modes must be rejected");

    Check(UsesPresentWait2(QR_PRESENT_MODE_VSYNC), "VSync must use present wait");
    Check(UsesPresentWait2(QR_PRESENT_MODE_ADAPTIVE), "Adaptive must use present wait");
    Check(!UsesPresentWait2(QR_PRESENT_MODE_MAILBOX), "Mailbox must not use present wait");
    Check(!UsesPresentWait2(QR_PRESENT_MODE_IMMEDIATE), "Immediate must not use present wait");

    Check(WantsPresentWait2(true, 1, QR_PRESENT_MODE_ADAPTIVE, false), "Adaptive wants presentWait2 when FG is off");
    Check(WantsPresentWait2(true, 1, QR_PRESENT_MODE_VSYNC, false), "VSync wants presentWait2 when FG is off");
    Check(!WantsPresentWait2(true, 1, QR_PRESENT_MODE_ADAPTIVE, true), "Adaptive must disable presentWait2 when FG is active");
    Check(!WantsPresentWait2(true, 1, QR_PRESENT_MODE_VSYNC, true), "VSync must disable presentWait2 when FG is active");
    Check(!WantsPresentWait2(true, 0, QR_PRESENT_MODE_ADAPTIVE, false), "Zero latency disables presentWait2");
}

static void TestHdrSurfaceSelection()
{
    const VkSurfaceFormatKHR sdrOnly[] = {
        { VK_FORMAT_B8G8R8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_DISPLAY_P3_NONLINEAR_EXT },
        { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
    };
    Check(!HasHdrSurfaceSupport(sdrOnly, std::size(sdrOnly)), "SDR-only list reports no HDR support");

    const auto offSdr = SelectSwapchainSurfaceFormat(sdrOnly, std::size(sdrOnly), QR_HDR_DISPLAY_MODE_OFF);
    Check(offSdr.activeMode == QR_HDR_DISPLAY_MODE_OFF && !offSdr.hdrSupported, "OFF reports SDR inactive");
    Check(offSdr.surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB &&
          offSdr.surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
          "SDR must prefer sRGB nonlinear over non-sRGB color spaces");

    const auto pqFallback = SelectSwapchainSurfaceFormat(sdrOnly, std::size(sdrOnly), QR_HDR_DISPLAY_MODE_HDR10_PQ);
    Check(pqFallback.activeMode == QR_HDR_DISPLAY_MODE_OFF, "Unsupported HDR10 falls back to SDR");

    const VkSurfaceFormatKHR wrongTenBit[] = {
        { VK_FORMAT_A2R10G10B10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT },
        { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
    };
    Check(!HasHdrSurfaceSupport(wrongTenBit, std::size(wrongTenBit)),
          "A2R10G10B10 must be rejected for NVRHI R10G10B10A2 parity");

    const VkSurfaceFormatKHR hdrFormats[] = {
        { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT },
        { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT },
    };
    Check(HasHdrSurfaceSupport(hdrFormats, std::size(hdrFormats)), "PQ and scRGB report HDR support");

    const auto offWithHdr = SelectSwapchainSurfaceFormat(hdrFormats, std::size(hdrFormats), QR_HDR_DISPLAY_MODE_OFF);
    Check(offWithHdr.activeMode == QR_HDR_DISPLAY_MODE_OFF && offWithHdr.hdrSupported &&
          offWithHdr.surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB,
          "OFF keeps SDR swapchain while reporting HDR support");

    const auto pqSel = SelectSwapchainSurfaceFormat(hdrFormats, std::size(hdrFormats), QR_HDR_DISPLAY_MODE_HDR10_PQ);
    Check(pqSel.activeMode == QR_HDR_DISPLAY_MODE_HDR10_PQ &&
          pqSel.surfaceFormat.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32 &&
          pqSel.surfaceFormat.colorSpace == VK_COLOR_SPACE_HDR10_ST2084_EXT,
          "HDR10_PQ selects A2B10G10R10 + ST2084_EXT");

    const auto scrgbSel = SelectSwapchainSurfaceFormat(hdrFormats, std::size(hdrFormats), QR_HDR_DISPLAY_MODE_SCRGB);
    Check(scrgbSel.activeMode == QR_HDR_DISPLAY_MODE_SCRGB &&
          scrgbSel.surfaceFormat.format == VK_FORMAT_R16G16B16A16_SFLOAT &&
          scrgbSel.surfaceFormat.colorSpace == VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT,
          "SCRGB selects RGBA16F + EXTENDED_SRGB_LINEAR_EXT");

    const auto autoSel = SelectSwapchainSurfaceFormat(hdrFormats, std::size(hdrFormats), QR_HDR_DISPLAY_MODE_AUTO);
    Check(autoSel.activeMode == QR_HDR_DISPLAY_MODE_HDR10_PQ, "AUTO prefers HDR10_PQ when both exist");

    const VkSurfaceFormatKHR scrgbOnly[] = {
        { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT },
    };
    const auto autoScrgb = SelectSwapchainSurfaceFormat(scrgbOnly, std::size(scrgbOnly), QR_HDR_DISPLAY_MODE_AUTO);
    Check(autoScrgb.activeMode == QR_HDR_DISPLAY_MODE_SCRGB, "AUTO falls back to scRGB before SDR");

    const auto fgSdrUnorm = SelectSwapchainSurfaceFormat(sdrOnly, std::size(sdrOnly), QR_HDR_DISPLAY_MODE_OFF, true);
    Check(fgSdrUnorm.activeMode == QR_HDR_DISPLAY_MODE_OFF && !fgSdrUnorm.hdrSupported,
          "FG SDR reports HDR inactive");
    Check(fgSdrUnorm.surfaceFormat.format == VK_FORMAT_B8G8R8A8_UNORM &&
          fgSdrUnorm.surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
          "FG SDR prefers UNORM + sRGB nonlinear over SRGB");

    const VkSurfaceFormatKHR unormRgba[] = {
        { VK_FORMAT_R8G8B8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R8G8B8A8_UNORM, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
    };
    const auto fgRgbaUnorm = SelectSwapchainSurfaceFormat(unormRgba, std::size(unormRgba), QR_HDR_DISPLAY_MODE_OFF, true);
    Check(fgRgbaUnorm.surfaceFormat.format == VK_FORMAT_R8G8B8A8_UNORM &&
          fgRgbaUnorm.surfaceFormat.colorSpace == VK_COLOR_SPACE_SRGB_NONLINEAR_KHR,
          "FG SDR supports R8G8B8A8_UNORM");

    const VkSurfaceFormatKHR srgbOnly[] = {
        { VK_FORMAT_B8G8R8A8_SRGB, VK_COLOR_SPACE_SRGB_NONLINEAR_KHR },
        { VK_FORMAT_R16G16B16A16_SFLOAT, VK_COLOR_SPACE_EXTENDED_SRGB_LINEAR_EXT },
        { VK_FORMAT_A2B10G10R10_UNORM_PACK32, VK_COLOR_SPACE_HDR10_ST2084_EXT },
    };
    const auto fgSrgbFallback = SelectSwapchainSurfaceFormat(srgbOnly, std::size(srgbOnly), QR_HDR_DISPLAY_MODE_OFF, true);
    Check(fgSrgbFallback.surfaceFormat.format == VK_FORMAT_B8G8R8A8_SRGB,
          "FG SDR falls back to SRGB when no UNORM exists");

    const auto fgHdrPq = SelectSwapchainSurfaceFormat(srgbOnly, std::size(srgbOnly), QR_HDR_DISPLAY_MODE_HDR10_PQ, true);
    Check(fgHdrPq.activeMode == QR_HDR_DISPLAY_MODE_HDR10_PQ &&
          fgHdrPq.surfaceFormat.format == VK_FORMAT_A2B10G10R10_UNORM_PACK32,
          "FG HDR10_PQ stays preserved when preferUnormSdr is true");
}

static void TestPresentFpsTracker()
{
    PresentFpsTracker tracker;

    Check(!tracker.ObserveFrames(0u, 1000).has_value(), "Zero completed frames must be ignored");
    Check(!tracker.ObserveFrames(10u, 1000).has_value(), "First completion opens window without emitting FPS");
    Check(!tracker.ObserveFrames(10u, 1000).has_value(), "Equal timestamp must not divide by zero");
    Check(!tracker.ObserveFrames(10u, 900).has_value(), "Non-monotonic timestamp must not emit FPS");

    tracker.Reset();
    Check(!tracker.ObserveFrames(0u, 1000).has_value(), "Zero completed frames must be ignored after Reset");
    for (int i = 0; i < 29; i++)
    {
        const uint64_t t = 1000000ull + static_cast<uint64_t>(i) * 16667ull;
        Check(!tracker.ObserveFrames(1u, t).has_value(), "Sub-500 ms window must not emit FPS");
    }
    const std::optional<uint32_t> fps60 = tracker.ObserveFrames(1u, 1500000ull);
    Check(fps60.has_value() && *fps60 == 600u, "30 frames over 500,000 us must report 60.0 FPS (600)");

    Check(!tracker.ObserveFrames(1u, 1600000ull).has_value(), "New window under 500 ms must not emit immediately");

    tracker.Reset();
    Check(!tracker.ObserveMonotonicCount(100u, 2000000ull).has_value(), "Initial count must baseline cleanly");
    Check(!tracker.ObserveMonotonicCount(100u, 2600000ull).has_value(), "Zero delta must return nullopt");
    const std::optional<uint32_t> fps48 = tracker.ObserveMonotonicCount(148u, 3000000ull);
    Check(fps48.has_value() && *fps48 == 480u, "48 presents over 1,000,000 us must report 48.0 FPS (480)");

    Check(!tracker.ObserveMonotonicCount(5u, 3600000ull).has_value(), "Counter decrease must re-baseline cleanly");
    const std::optional<uint32_t> fpsAfterRebaseline = tracker.ObserveMonotonicCount(35u, 4600000ull);
    Check(fpsAfterRebaseline.has_value() && *fpsAfterRebaseline == 300u,
          "30 presents over 1,000,000 us after re-baseline must report 30.0 FPS (300)");

    tracker.Reset();
    Check(!tracker.ObserveMonotonicCount(50u, 5000000ull).has_value(), "Reset must clear monotonic baseline");
}

static void TestEffectivePresentModeForFrameGeneration()
{
    const QrPresentMode modes[] = {
        QR_PRESENT_MODE_MAILBOX,
        QR_PRESENT_MODE_VSYNC,
        QR_PRESENT_MODE_ADAPTIVE,
        QR_PRESENT_MODE_IMMEDIATE,
    };
    for (const QrPresentMode m : modes)
    {
        Check(ResolveEffectivePresentMode(m, false) == m,
              "Non-FG swapchain must preserve requested present mode");
        Check(ResolveEffectivePresentMode(m, true) == QR_PRESENT_MODE_VSYNC,
              "FG swapchain must enforce strict VSYNC regardless of requested present mode");
    }
}

int main()
{
    try
    {
        TestEpisodes(VK_SUBOPTIMAL_KHR, VK_SUCCESS);
        TestEpisodes(VK_SUCCESS, VK_SUBOPTIMAL_KHR);
        TestEpisodes(VK_SUBOPTIMAL_KHR, VK_SUBOPTIMAL_KHR);
        SwapchainRecreateState state;
        for (int i = 0; i < 16; i++)
        {
            Check(!Frame(state, VK_SUCCESS, VK_SUCCESS), "Optimal frames must not force recreation");
        }
        TestExtensions();
        TestPresentModes();
        TestHdrSurfaceSelection();
        TestPresentFpsTracker();
        TestEffectivePresentModeForFrameGeneration();
        std::cout << "PASS: suboptimal episodes, 64 extension/order profiles and explicit present modes\n";
        return 0;
    }
    catch (const std::exception &error)
    {
        std::cerr << error.what() << '\n';
        return 1;
    }
}
