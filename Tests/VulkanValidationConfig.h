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

#pragma once

#include <vulkan/vulkan.h>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <string>
#include <vector>

namespace qray::test
{

inline bool IsVulkanValidationLayerAvailable()
{
    uint32_t count = 0u;
    if (vkEnumerateInstanceLayerProperties(&count, nullptr) != VK_SUCCESS || count == 0u)
    {
        return false;
    }
    std::vector<VkLayerProperties> layers(count);
    if (vkEnumerateInstanceLayerProperties(&count, layers.data()) != VK_SUCCESS)
    {
        return false;
    }
    for (const VkLayerProperties &layer : layers)
    {
        if (std::strcmp(layer.layerName, "VK_LAYER_KHRONOS_validation") == 0)
        {
            return true;
        }
    }
    return false;
}

inline bool IsValidationErrorMessage(const char *message)
{
    if (message == nullptr)
    {
        return false;
    }
    static constexpr const char *kErrorTags[] = {
        "Vulkan::ERROR",
        "NVRHI::ERROR",
        "Validation Error",
        "VUID-",
        "VK_ERROR",
    };
    for (const char *tag : kErrorTags)
    {
        if (std::strstr(message, tag) != nullptr)
        {
            return true;
        }
    }
    return false;
}

// Writes a temporary LibraryConfig file containing "vulkanvalidation" so full-renderer GPU tests
// that create an instance via qrCreateInstance* always load VK_LAYER_KHRONOS_validation regardless
// of whether a manual qray.txt exists in the test working directory.
class ScopedVulkanValidationConfig
{
public:
    explicit ScopedVulkanValidationConfig(const char *tag)
    {
        if (!IsVulkanValidationLayerAvailable())
        {
            return;
        }

        static std::atomic<uint64_t> s_seq{ 0u };
        const uint64_t seq = s_seq.fetch_add(1u, std::memory_order_relaxed);
        const uint64_t stamp = static_cast<uint64_t>(
            std::chrono::steady_clock::now().time_since_epoch().count());
        const char *safeTag = (tag != nullptr && tag[0] != '\0') ? tag : "gpu";

        std::error_code ec;
        const std::filesystem::path dir = std::filesystem::temp_directory_path(ec);
        if (ec)
        {
            return;
        }

        const std::filesystem::path filePath =
            dir / ("qray_validation_" + std::string(safeTag) + "_" +
                   std::to_string(stamp) + "_" + std::to_string(seq) + ".txt");
        std::ofstream out(filePath, std::ios::out | std::ios::trunc);
        if (!out.is_open())
        {
            return;
        }
        out << "vulkanvalidation\n";
        out.close();
        if (!out.good())
        {
            std::filesystem::remove(filePath, ec);
            return;
        }

        m_path = filePath.string();
        m_active = true;
    }

    ~ScopedVulkanValidationConfig()
    {
        if (!m_path.empty())
        {
            std::error_code ec;
            std::filesystem::remove(m_path, ec);
        }
    }

    ScopedVulkanValidationConfig(const ScopedVulkanValidationConfig &) = delete;
    ScopedVulkanValidationConfig &operator=(const ScopedVulkanValidationConfig &) = delete;

    bool IsActive() const { return m_active; }
    const char *ConfigPath() const { return m_active ? m_path.c_str() : nullptr; }

private:
    std::string m_path;
    bool m_active = false;
};

} // namespace qray::test
