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

#include "PhysicalDevice.h"

#include "GpuContextInternal.h"
#include "MemoryTypeSelection.h"
#include "RHI/NvrhiRequirements.h"

#include <algorithm>
#include <string>
#include <vector>

#include "QrException.h"

using namespace qray;

PhysicalDevice::PhysicalDevice(VkInstance instance, VkSurfaceKHR surface,
                               const QrayGpuRequirements *pRequirements)
    : physDevice(VK_NULL_HANDLE)
    , properties{}
    , driverProperties{}
    , memoryProperties{}
    , rtPipelineProperties{}
    , asProperties{}
{
    const QrayGpuRequirements defaultRequirements = {};
    const QrayGpuRequirements &requirements =
        pRequirements != nullptr ? *pRequirements : defaultRequirements;

    uint32_t deviceCount = 0;
    vkEnumeratePhysicalDevices(instance, &deviceCount, nullptr);

    if (deviceCount == 0)
    {
        throw QrException(QR_CANT_FIND_PHYSICAL_DEVICE, "Can't find physical devices");
    }

    std::vector<VkPhysicalDevice> devices(deviceCount);
    const VkResult enumerateResult = vkEnumeratePhysicalDevices(instance, &deviceCount, devices.data());
    VK_CHECKERROR(enumerateResult);

    if (requirements.preferredPhysicalDevice != VK_NULL_HANDLE)
    {
        const auto preferred = std::find(devices.begin(), devices.end(),
                                         requirements.preferredPhysicalDevice);
        if (preferred != devices.end())
            std::iter_swap(devices.begin(), preferred);
    }

    std::string lastFailure;
    for (const VkPhysicalDevice device : devices)
    {
        VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtFeatures{};
        rtFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;

        VkPhysicalDeviceFeatures2 features2{};
        features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        features2.pNext = &rtFeatures;
        vkGetPhysicalDeviceFeatures2(device, &features2);

        if (!rtFeatures.rayTracingPipeline)
        {
            lastFailure = "physical device has no ray-tracing pipeline support";
            continue;
        }

        const NvrhiRequirements nvrhiRequirements = QueryNvrhiRequirements(device);
        if (!nvrhiRequirements.IsCriticalSupported())
        {
            lastFailure = "physical device does not satisfy critical NVRHI requirements";
            continue;
        }

        if (!gpu::PhysicalDeviceMeetsRequirements(device, surface, requirements, &lastFailure))
            continue;

        physDevice = device;

        rtPipelineProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_PROPERTIES_KHR;
        asProperties.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_PROPERTIES_KHR;

        VkPhysicalDeviceProperties2 properties2{};
        properties2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
        properties2.pNext = &rtPipelineProperties;
        rtPipelineProperties.pNext = &asProperties;

        vkGetPhysicalDeviceProperties2(physDevice, &properties2);
        properties = properties2.properties;

        if (properties.apiVersion >= VK_API_VERSION_1_2)
        {
            VkPhysicalDeviceDriverProperties driverProperties11{};
            driverProperties11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_DRIVER_PROPERTIES;

            VkPhysicalDeviceProperties2 properties11{};
            properties11.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PROPERTIES_2;
            properties11.pNext = &driverProperties11;

            vkGetPhysicalDeviceProperties2(physDevice, &properties11);
            driverProperties = driverProperties11;
        }

        vkGetPhysicalDeviceMemoryProperties(physDevice, &memoryProperties);

        break;
    }

    if (physDevice == VK_NULL_HANDLE)
    {
        std::string message = "Can't find a physical device that satisfies SDK and host GPU requirements";
        if (!lastFailure.empty())
        {
            message += ": ";
            message += lastFailure;
        }
        throw QrException(QR_CANT_FIND_PHYSICAL_DEVICE, message);
    }
}

VkPhysicalDevice PhysicalDevice::Get() const
{
    return physDevice;
}

const VkPhysicalDeviceProperties &PhysicalDevice::GetProperties() const
{
    return properties;
}

const VkPhysicalDeviceDriverProperties &PhysicalDevice::GetDriverProperties() const
{
    return driverProperties;
}

uint32_t PhysicalDevice::GetMemoryTypeIndex(uint32_t memoryTypeBits,
                                            VkFlags requirementsMask,
                                            VkFlags preferredFlags) const
{
    const bool wantsDeviceLocal = (requirementsMask & VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT) != 0;
    const bool wantsHostVisible = (requirementsMask & VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT) != 0;

    VkMemoryPropertyFlags avoidedFlags = 0;
    if (wantsDeviceLocal && !wantsHostVisible)
    {
        avoidedFlags = VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT;
    }
    else if (wantsHostVisible && !wantsDeviceLocal)
    {
        avoidedFlags = VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT;
    }

    uint32_t flags[VK_MAX_MEMORY_TYPES] = {};
    const uint32_t typeCount = std::min<uint32_t>(memoryProperties.memoryTypeCount, VK_MAX_MEMORY_TYPES);
    for (uint32_t i = 0; i < typeCount; i++)
    {
        flags[i] = memoryProperties.memoryTypes[i].propertyFlags;
    }

    const MemoryTypeSelectionQuery query = {
        flags,
        typeCount,
        memoryTypeBits,
        requirementsMask,
        preferredFlags,
        avoidedFlags,
    };

    uint32_t selectedIndex = 0u;
    if (SelectMemoryTypeIndex(query, selectedIndex))
    {
        return selectedIndex;
    }

    throw QrException(QR_GRAPHICS_API_ERROR, "Can't find memory type for given memory property flags (" + std::to_string(requirementsMask) + ")");
}

const VkPhysicalDeviceMemoryProperties &PhysicalDevice::GetMemoryProperties() const
{
    return memoryProperties;
}

const VkPhysicalDeviceRayTracingPipelinePropertiesKHR &PhysicalDevice::GetRTPipelineProperties() const
{
    return rtPipelineProperties;
}

const VkPhysicalDeviceAccelerationStructurePropertiesKHR &PhysicalDevice::GetASProperties() const
{
    return asProperties;
}
