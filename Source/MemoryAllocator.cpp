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

#include "MemoryAllocator.h"

#include <utility>

#include "Const.h"

using namespace qray;

MemoryAllocator::MemoryAllocator(
    VkInstance _instance,
    VkDevice _device,
    std::shared_ptr<PhysicalDevice> _physDevice)
    : device(_device)
    , physDevice(std::move(_physDevice))
    , allocator(VK_NULL_HANDLE)
{
    VmaAllocatorCreateInfo allocatorInfo{};
    allocatorInfo.instance = _instance;
    allocatorInfo.device = device;
    allocatorInfo.physicalDevice = physDevice->Get();
    allocatorInfo.vulkanApiVersion = VK_API_VERSION_1_2;
    allocatorInfo.frameInUseCount = MAX_FRAMES_IN_FLIGHT;

    allocatorInfo.flags =
        VMA_ALLOCATOR_CREATE_EXTERNALLY_SYNCHRONIZED_BIT |
        VMA_ALLOCATOR_CREATE_KHR_DEDICATED_ALLOCATION_BIT;

    VK_CHECKERROR(vmaCreateAllocator(&allocatorInfo, &allocator));
}

MemoryAllocator::~MemoryAllocator()
{
    assert(bufAllocs.size() == 0);
    assert(imgAllocs.size() == 0);

    vmaDestroyAllocator(allocator);
}

VkBuffer MemoryAllocator::CreateStagingSrcTextureBuffer(const VkBufferCreateInfo *info, const char *pDebugName, void **pOutMappedData, VkDeviceMemory *outMemory)
{
    std::lock_guard<std::mutex> lock(allocMutex);

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.flags = VMA_ALLOCATION_CREATE_MAPPED_BIT | VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;
    allocInfo.pUserData = const_cast<char *>(pDebugName);
    // Use VMA's default TLSF allocator across all vendors instead of a fixed 64 MiB buddy pool,
    // which cannot fit 4096x4096 mipmapped textures (~85 MiB) and fragments on repeated replacements.
    allocInfo.usage = VMA_MEMORY_USAGE_CPU_ONLY;

    VkBuffer buffer = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VmaAllocationInfo allocationInfo{};

    const VkResult r = vmaCreateBuffer(allocator, info, &allocInfo, &buffer, &allocation, &allocationInfo);
    VK_CHECKERROR(r);

    if (r != VK_SUCCESS || buffer == VK_NULL_HANDLE)
    {
        return VK_NULL_HANDLE;
    }

    bufAllocs[buffer] = allocation;

    if (outMemory != nullptr)
    {
        *outMemory = allocationInfo.deviceMemory;
    }

    *pOutMappedData = allocationInfo.pMappedData;
    return buffer;
}

VkImage MemoryAllocator::CreateDstTextureImage(const VkImageCreateInfo *info, const char *pDebugName, VkDeviceMemory *outMemory)
{
    std::lock_guard<std::mutex> lock(allocMutex);

    VkImageCreateInfo adjustedInfo = *info;
    if (hasSharedQueueFamilies && adjustedInfo.sharingMode == VK_SHARING_MODE_EXCLUSIVE &&
        (adjustedInfo.usage & VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT) == 0)
    {
        adjustedInfo.sharingMode = VK_SHARING_MODE_CONCURRENT;
        adjustedInfo.queueFamilyIndexCount = 2u;
        adjustedInfo.pQueueFamilyIndices = sharedQueueFamilies;
    }

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.flags = VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;
    allocInfo.pUserData = const_cast<char *>(pDebugName);
    // Use VMA's default TLSF allocator across all vendors to avoid the 64 MiB buddy-pool ceiling.
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    VmaAllocationInfo allocationInfo{};

    const VkResult r = vmaCreateImage(allocator, &adjustedInfo, &allocInfo, &image, &allocation, &allocationInfo);
    VK_CHECKERROR(r);

    if (r != VK_SUCCESS || image == VK_NULL_HANDLE)
    {
        return VK_NULL_HANDLE;
    }

    imgAllocs[image] = allocation;

    if (outMemory != nullptr)
    {
        *outMemory = allocationInfo.deviceMemory;
    }

    return image;
}

VkImage MemoryAllocator::CreateFramebufferImage(const VkImageCreateInfo *info, const char *pDebugName)
{
    std::lock_guard<std::mutex> lock(allocMutex);

    VmaAllocationCreateInfo allocInfo{};
    allocInfo.flags = VMA_ALLOCATION_CREATE_USER_DATA_COPY_STRING_BIT;
    allocInfo.pUserData = const_cast<char *>(pDebugName);
    allocInfo.usage = VMA_MEMORY_USAGE_GPU_ONLY;

    VkImage image = VK_NULL_HANDLE;
    VmaAllocation allocation = VK_NULL_HANDLE;
    const VkResult r = vmaCreateImage(allocator, info, &allocInfo, &image, &allocation, nullptr);
    VK_CHECKERROR(r);

    if (r != VK_SUCCESS || image == VK_NULL_HANDLE)
    {
        return VK_NULL_HANDLE;
    }

    imgAllocs[image] = allocation;
    return image;
}

void MemoryAllocator::DestroyFramebufferImage(VkImage image)
{
    DestroyTextureImage(image);
}

void MemoryAllocator::DestroyStagingSrcTextureBuffer(VkBuffer buffer)
{
    std::lock_guard<std::mutex> lock(allocMutex);

    const auto it = bufAllocs.find(buffer);

    if (it == bufAllocs.end())
    {
        assert(0);
        return;
    }

    vmaDestroyBuffer(allocator, buffer, it->second);
    bufAllocs.erase(it);
}

void MemoryAllocator::DestroyTextureImage(VkImage image)
{
    std::lock_guard<std::mutex> lock(allocMutex);

    const auto it = imgAllocs.find(image);

    if (it == imgAllocs.end())
    {
        assert(0);
        return;
    }

    vmaDestroyImage(allocator, image, it->second);
    imgAllocs.erase(it);
}

VkDevice MemoryAllocator::GetDevice()
{
    return device;
}

void MemoryAllocator::SetSharedQueueFamilies(uint32_t graphicsFamily, uint32_t computeFamily)
{
    if (graphicsFamily != computeFamily)
    {
        sharedQueueFamilies[0] = graphicsFamily;
        sharedQueueFamilies[1] = computeFamily;
        hasSharedQueueFamilies = true;
    }
    else
    {
        hasSharedQueueFamilies = false;
    }
}

bool MemoryAllocator::GetSharedQueueFamilies(uint32_t (&outFamilies)[2]) const
{
    if (!hasSharedQueueFamilies)
    {
        return false;
    }
    outFamilies[0] = sharedQueueFamilies[0];
    outFamilies[1] = sharedQueueFamilies[1];
    return true;
}

VkDeviceMemory MemoryAllocator::AllocDedicated(const VkMemoryRequirements &memReqs, VkMemoryPropertyFlags properties,
                                               AllocType allocType, const char *pDebugName,
                                               VkMemoryPropertyFlags preferredProperties) const
{
    VkMemoryAllocateFlagsInfo allocFlagsInfo{};
    allocFlagsInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_FLAGS_INFO;
    allocFlagsInfo.flags = VK_MEMORY_ALLOCATE_DEVICE_ADDRESS_BIT;

    VkMemoryAllocateInfo allocInfo{};
    allocInfo.sType = VK_STRUCTURE_TYPE_MEMORY_ALLOCATE_INFO;
    allocInfo.allocationSize = memReqs.size;
    allocInfo.memoryTypeIndex = physDevice->GetMemoryTypeIndex(memReqs.memoryTypeBits, properties, preferredProperties);

    if (allocType == AllocType::WITH_ADDRESS_QUERY)
    {
        allocInfo.pNext = &allocFlagsInfo;
    }

    VkDeviceMemory memory = VK_NULL_HANDLE;
    VkResult r = vkAllocateMemory(device, &allocInfo, nullptr, &memory);
    if (r == VK_ERROR_OUT_OF_DEVICE_MEMORY)
    {
        VK_CHECKERROR_ReportAlloc(memReqs.size, pDebugName);
    }
    VK_CHECKERROR(r);

    SET_DEBUG_NAME(device, memory, VK_OBJECT_TYPE_DEVICE_MEMORY, pDebugName);

    return memory;
}

VkDeviceMemory MemoryAllocator::AllocDedicated(const VkMemoryRequirements2 &memReqs2, VkMemoryPropertyFlags properties,
                                               AllocType allocType, const char *pDebugName,
                                               VkMemoryPropertyFlags preferredProperties) const
{
    return AllocDedicated(memReqs2.memoryRequirements, properties, allocType, pDebugName, preferredProperties);
}

void MemoryAllocator::FreeDedicated(VkDevice device, VkDeviceMemory memory)
{
    vkFreeMemory(device, memory, nullptr);
}
