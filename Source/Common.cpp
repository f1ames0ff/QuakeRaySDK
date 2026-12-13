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

#include "Common.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cstdio>
#include <utility>

#ifdef _WIN32
#include <windows.h>
#endif

namespace
{

constexpr std::array<std::pair<VkResult, const char *>, 15> kVkErrorNames = {{
    {VK_ERROR_OUT_OF_HOST_MEMORY, "VK_ERROR_OUT_OF_HOST_MEMORY"},
    {VK_ERROR_OUT_OF_DEVICE_MEMORY, "VK_ERROR_OUT_OF_DEVICE_MEMORY"},
    {VK_ERROR_INITIALIZATION_FAILED, "VK_ERROR_INITIALIZATION_FAILED"},
    {VK_ERROR_DEVICE_LOST, "VK_ERROR_DEVICE_LOST"},
    {VK_ERROR_MEMORY_MAP_FAILED, "VK_ERROR_MEMORY_MAP_FAILED"},
    {VK_ERROR_LAYER_NOT_PRESENT, "VK_ERROR_LAYER_NOT_PRESENT"},
    {VK_ERROR_EXTENSION_NOT_PRESENT, "VK_ERROR_EXTENSION_NOT_PRESENT"},
    {VK_ERROR_FEATURE_NOT_PRESENT, "VK_ERROR_FEATURE_NOT_PRESENT"},
    {VK_ERROR_INCOMPATIBLE_DRIVER, "VK_ERROR_INCOMPATIBLE_DRIVER"},
    {VK_ERROR_TOO_MANY_OBJECTS, "VK_ERROR_TOO_MANY_OBJECTS"},
    {VK_ERROR_FORMAT_NOT_SUPPORTED, "VK_ERROR_FORMAT_NOT_SUPPORTED"},
    {VK_ERROR_FRAGMENTED_POOL, "VK_ERROR_FRAGMENTED_POOL"},
    {VK_ERROR_OUT_OF_POOL_MEMORY, "VK_ERROR_OUT_OF_POOL_MEMORY"},
    {VK_ERROR_SURFACE_LOST_KHR, "VK_ERROR_SURFACE_LOST_KHR"},
    {VK_ERROR_OUT_OF_DATE_KHR, "VK_ERROR_OUT_OF_DATE_KHR"},
}};

const char *VkResultLabel(VkResult result)
{
    for (const auto &[code, label] : kVkErrorNames)
    {
        if (code == result)
        {
            return label;
        }
    }
    return "VK_ERROR_*";
}

void EmitDiagnosticLine(const char *line)
{
    if (line == nullptr)
    {
        return;
    }

    std::fprintf(stderr, "%s\n", line);
    std::fflush(stderr);

    if (std::FILE *logFile = std::fopen("vk_last_error.txt", "a"); logFile != nullptr)
    {
        std::fprintf(logFile, "%s\n", line);
        std::fclose(logFile);
    }
}

template <typename Pfn>
Pfn ResolveInstanceProc(VkInstance instance, const char *procName)
{
    return reinterpret_cast<Pfn>(vkGetInstanceProcAddr(instance, procName));
}

template <typename Pfn>
Pfn ResolveDeviceProc(VkDevice device, const char *procName)
{
    return reinterpret_cast<Pfn>(vkGetDeviceProcAddr(device, procName));
}

} // namespace

namespace qray
{

#define VK_EXTENSION_FUNCTION(fname) PFN_##fname s##fname = nullptr;
VK_INSTANCE_DEBUG_UTILS_FUNCTION_LIST
VK_DEVICE_FUNCTION_LIST
VK_DEVICE_DEBUG_UTILS_FUNCTION_LIST
#undef VK_EXTENSION_FUNCTION

PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR sVkGetPhysicalDeviceSurfaceCapabilities2KHR = nullptr;
PFN_vkWaitForPresent2KHR sVkWaitForPresent2KHR = nullptr;

void VK_CHECKERROR_ReportAlloc(const VkDeviceSize size, const char *pDebugName)
{
    char line[512];
    std::snprintf(line, sizeof(line),
                  "qray: out of device memory: %llu bytes for '%s'",
                  static_cast<unsigned long long>(size),
                  pDebugName != nullptr ? pDebugName : "<no name>");
    EmitDiagnosticLine(line);
}

void VK_CHECKERROR_Report(const VkResult r, const char *file, int line)
{
    const char *label = VkResultLabel(r);
    const char *safeFile = file != nullptr ? file : "<unknown>";

    char summary[512];
    std::snprintf(summary, sizeof(summary),
                  "qray: Vulkan call failed: %s (%d) at %s:%d",
                  label, static_cast<int>(r), safeFile, line);
    EmitDiagnosticLine(summary);

#ifdef _WIN32
    char dialogText[1024];
    std::snprintf(dialogText, sizeof(dialogText),
                  "A Vulkan call failed.\n\n%s (%d)\n\nat %s:%d\n\n"
                  "(the same line is appended to vk_last_error.txt)",
                  label, static_cast<int>(r), safeFile, line);
    MessageBoxA(nullptr, dialogText, "qray: Vulkan error", MB_OK | MB_ICONERROR | MB_SETFOREGROUND);
#endif

    assert(r == VK_SUCCESS);
}

void InitInstanceExtensionFunctions_DebugUtils(VkInstance instance)
{
#define VK_EXTENSION_FUNCTION(fname)                                  \
    s##fname = ResolveInstanceProc<PFN_##fname>(instance, #fname);    \
    assert(s##fname != nullptr);

    VK_INSTANCE_DEBUG_UTILS_FUNCTION_LIST
#undef VK_EXTENSION_FUNCTION
}

bool InitInstanceExtensionFunctions_SurfaceCapabilities2(VkInstance instance)
{
    sVkGetPhysicalDeviceSurfaceCapabilities2KHR =
        ResolveInstanceProc<PFN_vkGetPhysicalDeviceSurfaceCapabilities2KHR>(
            instance, "vkGetPhysicalDeviceSurfaceCapabilities2KHR");
    return sVkGetPhysicalDeviceSurfaceCapabilities2KHR != nullptr;
}

void InitDeviceExtensionFunctions(VkDevice device)
{
#define VK_EXTENSION_FUNCTION(fname)                                \
    s##fname = ResolveDeviceProc<PFN_##fname>(device, #fname);      \
    assert(s##fname != nullptr);

    VK_DEVICE_FUNCTION_LIST
#undef VK_EXTENSION_FUNCTION
}

bool InitDeviceExtensionFunctions_PresentWait2(VkDevice device)
{
    sVkWaitForPresent2KHR =
        ResolveDeviceProc<PFN_vkWaitForPresent2KHR>(device, "vkWaitForPresent2KHR");
    return sVkWaitForPresent2KHR != nullptr;
}

void InitDeviceExtensionFunctions_DebugUtils(VkDevice device)
{
#define VK_EXTENSION_FUNCTION(fname)                                \
    s##fname = ResolveDeviceProc<PFN_##fname>(device, #fname);      \
    assert(s##fname != nullptr);

    VK_DEVICE_DEBUG_UTILS_FUNCTION_LIST
#undef VK_EXTENSION_FUNCTION
}

void AddDebugName(VkDevice device, uint64_t obj, VkObjectType type, const char *pName)
{
    if (svkSetDebugUtilsObjectNameEXT == nullptr || pName == nullptr)
    {
        return;
    }

    const VkDebugUtilsObjectNameInfoEXT nameInfo{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_OBJECT_NAME_INFO_EXT,
        .pNext = nullptr,
        .objectType = type,
        .objectHandle = obj,
        .pObjectName = pName,
    };

    VK_CHECKERROR(svkSetDebugUtilsObjectNameEXT(device, &nameInfo));
}

void BeginCmdLabel(VkCommandBuffer cmd, const char *pName, const float pColor[4])
{
    if (svkCmdBeginDebugUtilsLabelEXT == nullptr || pName == nullptr)
    {
        return;
    }

    VkDebugUtilsLabelEXT labelInfo{
        .sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_LABEL_EXT,
        .pNext = nullptr,
        .pLabelName = pName,
        .color = {0.0f, 0.0f, 0.0f, 0.0f},
    };

    if (pColor != nullptr)
    {
        std::copy_n(pColor, 4, labelInfo.color);
    }

    svkCmdBeginDebugUtilsLabelEXT(cmd, &labelInfo);
}

void EndCmdLabel(VkCommandBuffer cmd)
{
    if (svkCmdEndDebugUtilsLabelEXT != nullptr)
    {
        svkCmdEndDebugUtilsLabelEXT(cmd);
    }
}

} // namespace qray
