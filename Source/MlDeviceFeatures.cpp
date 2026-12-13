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

#include "MlDeviceFeatures.h"

#include <algorithm>
#include <cstring>

namespace qray
{

namespace
{

bool HasExtension(const std::vector<VkExtensionProperties> &supported, const char *name)
{
    return std::any_of(supported.cbegin(), supported.cend(),
                       [name](const VkExtensionProperties &ext) { return std::strcmp(ext.extensionName, name) == 0; });
}

void AddUnique(std::vector<const char *> &extensions, const char *name)
{
    const bool present = std::any_of(extensions.cbegin(), extensions.cend(),
                                     [name](const char *e) { return std::strcmp(e, name) == 0; });
    if (!present)
    {
        extensions.push_back(name);
    }
}

void Link(void **ppNextHead, VkBaseOutStructure *node)
{
    node->pNext = static_cast<VkBaseOutStructure *>(*ppNextHead);
    *ppNextHead = node;
}

void EnableCoreFeatures(VkPhysicalDevice physDevice,
                        VkPhysicalDeviceVulkan12Features &vulkan12,
                        VkPhysicalDeviceVulkan13Features &vulkan13,
                        MlDeviceFeatures &out)
{
    VkPhysicalDeviceVulkan13Features supported13 = {};
    supported13.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;

    VkPhysicalDeviceVulkan12Features supported12 = {};
    supported12.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    supported12.pNext = &supported13;

    VkPhysicalDeviceFeatures2 features2 = {};
    features2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    features2.pNext = &supported12;
    vkGetPhysicalDeviceFeatures2(physDevice, &features2);

    struct Entry
    {
        VkBool32    supported;
        VkBool32   *target;
        const char *name;
    };
    const Entry entries[] = {
        { supported12.shaderInt8, &vulkan12.shaderInt8, "shaderInt8" },
        { supported12.storageBuffer8BitAccess, &vulkan12.storageBuffer8BitAccess, "storageBuffer8BitAccess" },
        { supported12.uniformAndStorageBuffer8BitAccess, &vulkan12.uniformAndStorageBuffer8BitAccess,
          "uniformAndStorageBuffer8BitAccess" },
        { supported12.shaderSubgroupExtendedTypes, &vulkan12.shaderSubgroupExtendedTypes, "shaderSubgroupExtendedTypes" },
        { supported12.vulkanMemoryModel, &vulkan12.vulkanMemoryModel, "vulkanMemoryModel" },
        { supported12.vulkanMemoryModelDeviceScope, &vulkan12.vulkanMemoryModelDeviceScope,
          "vulkanMemoryModelDeviceScope" },
        { supported13.shaderIntegerDotProduct, &vulkan13.shaderIntegerDotProduct, "shaderIntegerDotProduct" },
        { supported13.maintenance4, &vulkan13.maintenance4, "maintenance4" },
    };

    for (const Entry &entry : entries)
    {
        if (entry.supported == VK_TRUE && *entry.target != VK_TRUE)
        {
            *entry.target = VK_TRUE;
            out.enabledCoreFeatures.push_back(entry.name);
        }
    }
}

void EnableExtraMlExtensionFeatures(VkPhysicalDevice physDevice,
                                    const std::vector<VkExtensionProperties> &supportedExtensions,
                                    void **ppNextHead,
                                    std::vector<const char *> &deviceExtensions,
                                    MlDeviceFeatures &out)
{
    out.variablePointers.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VARIABLE_POINTERS_FEATURES;
    VkPhysicalDeviceFeatures2 extraQuery = {};
    extraQuery.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    void *queryChain = nullptr;
    Link(&queryChain, reinterpret_cast<VkBaseOutStructure *>(&out.variablePointers));

#ifdef VK_EXT_shader_image_atomic_int64
    out.imageAtomicInt64.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_IMAGE_ATOMIC_INT64_FEATURES_EXT;
    const bool hasImageInt64 =
        HasExtension(supportedExtensions, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
    if (hasImageInt64)
    {
        Link(&queryChain, reinterpret_cast<VkBaseOutStructure *>(&out.imageAtomicInt64));
    }
#endif

    extraQuery.pNext = queryChain;
    vkGetPhysicalDeviceFeatures2(physDevice, &extraQuery);

    if (out.variablePointers.variablePointersStorageBuffer == VK_TRUE ||
        out.variablePointers.variablePointers == VK_TRUE)
    {
        Link(ppNextHead, reinterpret_cast<VkBaseOutStructure *>(&out.variablePointers));
        out.variablePointersEnabled = true;
    }
#ifdef VK_EXT_shader_image_atomic_int64
    if (hasImageInt64 && out.imageAtomicInt64.shaderImageInt64Atomics == VK_TRUE)
    {
        out.imageAtomicInt64.sparseImageInt64Atomics = VK_FALSE;
        Link(ppNextHead, reinterpret_cast<VkBaseOutStructure *>(&out.imageAtomicInt64));
        AddUnique(deviceExtensions, VK_EXT_SHADER_IMAGE_ATOMIC_INT64_EXTENSION_NAME);
        out.imageAtomicInt64Enabled = true;
    }
#endif
}

}

void EnableMlDeviceFeatures(VkPhysicalDevice physDevice,
                            const std::vector<VkExtensionProperties> &supportedExtensions,
                            VkPhysicalDeviceVulkan12Features &vulkan12,
                            VkPhysicalDeviceVulkan13Features &vulkan13,
                            void **ppNextHead,
                            std::vector<const char *> &deviceExtensions,
                            MlDeviceFeatures &out)
{
    EnableCoreFeatures(physDevice, vulkan12, vulkan13, out);
    EnableExtraMlExtensionFeatures(physDevice, supportedExtensions, ppNextHead, deviceExtensions, out);

    out.cooperativeMatrix.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COOPERATIVE_MATRIX_FEATURES_KHR;
    out.computeDerivatives.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_COMPUTE_SHADER_DERIVATIVES_FEATURES_KHR;

    const bool hasCoopMatrix = HasExtension(supportedExtensions, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
    const bool hasDerivatives = HasExtension(supportedExtensions, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);

    // One query for every extension struct the device knows about.
    VkPhysicalDeviceFeatures2 query = {};
    query.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    void *queryChain = nullptr;
    if (hasCoopMatrix)
    {
        Link(&queryChain, reinterpret_cast<VkBaseOutStructure *>(&out.cooperativeMatrix));
    }
    if (hasDerivatives)
    {
        Link(&queryChain, reinterpret_cast<VkBaseOutStructure *>(&out.computeDerivatives));
    }
#ifdef VK_EXT_shader_float8
    out.float8.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SHADER_FLOAT8_FEATURES_EXT;
    const bool hasFloat8 = HasExtension(supportedExtensions, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
    if (hasFloat8)
    {
        Link(&queryChain, reinterpret_cast<VkBaseOutStructure *>(&out.float8));
    }
#endif
    if (queryChain == nullptr)
    {
        return;
    }
    query.pNext = queryChain;
    vkGetPhysicalDeviceFeatures2(physDevice, &query);

    // Re-link only the structs that report something useful into the device creation chain; the
    // queried values are exactly the ones to enable (all optional features the device supports).
    if (hasCoopMatrix && out.cooperativeMatrix.cooperativeMatrix == VK_TRUE)
    {
        out.cooperativeMatrix.cooperativeMatrixRobustBufferAccess = VK_FALSE;
        Link(ppNextHead, reinterpret_cast<VkBaseOutStructure *>(&out.cooperativeMatrix));
        AddUnique(deviceExtensions, VK_KHR_COOPERATIVE_MATRIX_EXTENSION_NAME);
        out.cooperativeMatrixEnabled = true;
    }
    if (hasDerivatives &&
        (out.computeDerivatives.computeDerivativeGroupQuads == VK_TRUE ||
         out.computeDerivatives.computeDerivativeGroupLinear == VK_TRUE))
    {
        Link(ppNextHead, reinterpret_cast<VkBaseOutStructure *>(&out.computeDerivatives));
        AddUnique(deviceExtensions, VK_KHR_COMPUTE_SHADER_DERIVATIVES_EXTENSION_NAME);
        out.computeDerivativesEnabled = true;
    }
#ifdef VK_EXT_shader_float8
    if (hasFloat8 && out.float8.shaderFloat8 == VK_TRUE)
    {
        if (!out.cooperativeMatrixEnabled)
        {
            out.float8.shaderFloat8CooperativeMatrix = VK_FALSE;
        }
        Link(ppNextHead, reinterpret_cast<VkBaseOutStructure *>(&out.float8));
        AddUnique(deviceExtensions, VK_EXT_SHADER_FLOAT8_EXTENSION_NAME);
        out.float8Enabled = true;
    }
#endif
}

std::string DescribeMlDeviceFeatures(const MlDeviceFeatures &features)
{
    std::string text = "RHI: ML (FSR 4 / FG 4) device features:";
    for (const std::string &name : features.enabledCoreFeatures)
    {
        text += " " + name;
    }
    if (features.cooperativeMatrixEnabled)
    {
        text += " VK_KHR_cooperative_matrix";
    }
    if (features.computeDerivativesEnabled)
    {
        text += " VK_KHR_compute_shader_derivatives";
    }
    if (features.float8Enabled)
    {
        text += " VK_EXT_shader_float8";
    }
    if (features.variablePointersEnabled)
    {
        text += " variablePointers";
    }
    if (features.imageAtomicInt64Enabled)
    {
        text += " VK_EXT_shader_image_atomic_int64";
    }
    return text;
}

}
