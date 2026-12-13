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

#include <string>
#include <vector>

namespace qray
{

// Optional device features the AMD FSR 4.x ML upscaler and FSR FG 4.x run on (8-bit/FP8 arithmetic,
// integer dot product, cooperative matrices, compute derivatives). The FFX providers can only use
// what the application enabled on its VkDevice, so the renderer enables every one of them the GPU
// supports; nothing here is required, a missing feature only makes the ML providers unavailable
// (the FFX loader then offers FSR 3.x instead).
struct MlDeviceFeatures
{
    VkPhysicalDeviceCooperativeMatrixFeaturesKHR         cooperativeMatrix = {};
    VkPhysicalDeviceComputeShaderDerivativesFeaturesKHR  computeDerivatives = {};
    VkPhysicalDeviceVariablePointersFeatures             variablePointers = {};
#ifdef VK_EXT_shader_float8
    VkPhysicalDeviceShaderFloat8FeaturesEXT              float8 = {};
#endif
#ifdef VK_EXT_shader_image_atomic_int64
    VkPhysicalDeviceShaderImageAtomicInt64FeaturesEXT    imageAtomicInt64 = {};
#endif

    bool cooperativeMatrixEnabled = false;
    bool computeDerivativesEnabled = false;
    bool variablePointersEnabled = false;
    bool float8Enabled = false;
    bool imageAtomicInt64Enabled = false;

    // Vulkan 1.2 / 1.3 core members that were switched on (for the log).
    std::vector<std::string> enabledCoreFeatures;
};

// Queries the physical device and, for every supported optional feature:
//   * sets the member in `vulkan12` / `vulkan13` (the caller's existing core feature structs),
//   * links the extension feature struct from `out` in front of `*ppNextHead`,
//   * appends the extension name to `deviceExtensions`.
// `out` must outlive vkCreateDevice.
void EnableMlDeviceFeatures(VkPhysicalDevice physDevice,
                            const std::vector<VkExtensionProperties> &supportedExtensions,
                            VkPhysicalDeviceVulkan12Features &vulkan12,
                            VkPhysicalDeviceVulkan13Features &vulkan13,
                            void **ppNextHead,
                            std::vector<const char *> &deviceExtensions,
                            MlDeviceFeatures &out);

std::string DescribeMlDeviceFeatures(const MlDeviceFeatures &features);

}
