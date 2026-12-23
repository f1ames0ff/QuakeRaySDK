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

#include "Framebuffers.h"

using namespace qray;

#include "Utils.h"

static_assert(MAX_FRAMES_IN_FLIGHT == FRAMEBUFFERS_HISTORY_LENGTH, "Framebuffers class logic must be changed if history length is not equal to max frames in flight");

namespace
{
    int GetDownscaleFactor(FramebufferImageFlags flags)
    {
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_2)  { return 2; }
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_3)  { return 3; }
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_4)  { return 4; }
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_8)  { return 8; }
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_16) { return 16; }
        if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_FORCE_SIZE_1_32) { return 32; }

        return 1;
    }

    bool IsDeadFramebufferIndex(uint32_t i)
    {
        return (i >= 32u && i <= 36u) || (i >= 42u && i <= 58u) || (i >= 66u && i <= 71u) ||
               i == 118u || i == FB_IMAGE_INDEX_VISIBILITY_BUFFER_PREV;
    }

    bool IsLegacyGiFramebufferIndex(uint32_t i)
    {
        return (i >= FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R && i <= FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B) ||
               i == FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR ||
               (i >= FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G_PREV) ||
               (i >= FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G_PREV) ||
               (i >= FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_C_O_C_G);
    }

    bool IsGradientFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_ALBEDO_PREV ||
               i == FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV ||
               i == FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV ||
               i == FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV ||
               i == FB_IMAGE_INDEX_Q2_METALLIC_PREV ||
               i == FB_IMAGE_INDEX_Q2_RNG_SEED_PREV ||
               i == FB_IMAGE_INDEX_Q2_GRAD_SAVED_SURF_POS ||
               i == FB_IMAGE_INDEX_Q2_GRAD_SAVED_VIEW_DIR ||
               (i >= FB_IMAGE_INDEX_Q2_GRAD_L_F_PING && i <= FB_IMAGE_INDEX_Q2_GRAD_SMPL_POS_PREV);
    }

    bool IsGlassBlurFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV ||
               i == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION ||
               i == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV ||
               i == FB_IMAGE_INDEX_Q2_GLASS_HISTORY ||
               i == FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV;
    }

    bool IsTaauFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_Q2_TAA_HISTORY ||
               i == FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV;
    }

    bool ShouldGrowLegacyImage(uint32_t i, bool growGi, bool growGrad, bool growGlassBlur, bool growTaau)
    {
        return (growGi && IsLegacyGiFramebufferIndex(i)) ||
               (growGrad && IsGradientFramebufferIndex(i)) ||
               (growGlassBlur && IsGlassBlurFramebufferIndex(i)) ||
               (growTaau && IsTaauFramebufferIndex(i));
    }

    void SubmitInitBarriersAndZeroClears(CommandBufferManager *cmdManager,
                                         VkCommandBuffer cmd,
                                         const std::vector<VkImageMemoryBarrier> &barriers,
                                         const std::vector<VkImage> &zeroClearImages)
    {
        if (!barriers.empty())
        {
            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                0,
                0, nullptr,
                0, nullptr,
                static_cast<uint32_t>(barriers.size()), barriers.data());
        }

        if (!zeroClearImages.empty())
        {
            const VkClearColorValue zeroColor{};
            const VkImageSubresourceRange range{ VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
            std::vector<VkImageMemoryBarrier> postClearBarriers;
            postClearBarriers.reserve(zeroClearImages.size());

            for (VkImage img : zeroClearImages)
            {
                vkCmdClearColorImage(cmd, img, VK_IMAGE_LAYOUT_GENERAL, &zeroColor, 1, &range);
                VkImageMemoryBarrier post{};
                post.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
                post.srcAccessMask = VK_ACCESS_TRANSFER_WRITE_BIT;
                post.dstAccessMask = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
                post.oldLayout = VK_IMAGE_LAYOUT_GENERAL;
                post.newLayout = VK_IMAGE_LAYOUT_GENERAL;
                post.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
                post.image = img;
                post.subresourceRange = range;
                postClearBarriers.push_back(post);
            }

            vkCmdPipelineBarrier(
                cmd,
                VK_PIPELINE_STAGE_TRANSFER_BIT,
                VK_PIPELINE_STAGE_ALL_COMMANDS_BIT,
                0,
                0, nullptr,
                0, nullptr,
                static_cast<uint32_t>(postClearBarriers.size()), postClearBarriers.data());
        }

        cmdManager->SubmitMaintenance(cmd);
        cmdManager->WaitGraphicsIdle();
    }
}

FramebufferImageIndex Framebuffers::FrameIndexToFBIndex(FramebufferImageIndex framebufferImageIndex, uint32_t frameIndex) const
{
    assert(frameIndex < FRAMEBUFFERS_HISTORY_LENGTH);
    assert(framebufferImageIndex >= 0 && framebufferImageIndex < ShFramebuffers_Count);

    if (framebufferImageIndex == FB_IMAGE_INDEX_VISIBILITY_BUFFER ||
        framebufferImageIndex == FB_IMAGE_INDEX_VISIBILITY_BUFFER_PREV)
    {
        return framebufferImageIndex;
    }

    if (!gradientAllocated &&
        (framebufferImageIndex == FB_IMAGE_INDEX_ALBEDO ||
         framebufferImageIndex == FB_IMAGE_INDEX_ALBEDO_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_COLOR_H_F ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_COLOR_SPEC ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_BASE_COLOR ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_METALLIC ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_METALLIC_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_RNG_SEED ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_RNG_SEED_PREV))
    {
        return framebufferImageIndex;
    }

    if (!glassBlurAllocated &&
        (framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_FILTER ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_HISTORY ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV))
    {
        return framebufferImageIndex;
    }

    if (!taauAllocated &&
        (framebufferImageIndex == FB_IMAGE_INDEX_Q2_TAA_HISTORY ||
         framebufferImageIndex == FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV))
    {
        return framebufferImageIndex;
    }

    const bool isSwapped =
        ShFramebuffers_Bindings[framebufferImageIndex] != ShFramebuffers_BindingsSwapped[framebufferImageIndex];

    if (!isSwapped)
    {
        return framebufferImageIndex;
    }

    return frameIndex == 0
        ? static_cast<FramebufferImageIndex>(ShFramebuffers_Bindings[framebufferImageIndex])
        : static_cast<FramebufferImageIndex>(ShFramebuffers_BindingsSwapped[framebufferImageIndex]);
}

Framebuffers::Framebuffers( VkDevice                                _device,
                            std::shared_ptr< MemoryAllocator >      _allocator,
                            std::shared_ptr< CommandBufferManager > _cmdManager,
                            const QrInstanceCreateInfo&             info )
    : device( _device )
    , effectWipeIsUsed( info.effectWipeIsUsed )
    , allocator( std::move( _allocator ) )
    , cmdManager( std::move( _cmdManager ) )
    , currentResolution{}
{
    images.resize( ShFramebuffers_Count );
    imageViews.resize( ShFramebuffers_Count );
}

Framebuffers::~Framebuffers()
{
    DestroyImages();
}

bool Framebuffers::PrepareForSize(ResolutionState resolutionState, bool waitIdle)
{
    if (currentResolution == resolutionState)
    {
        return false;
    }

    if (waitIdle)
    {
        vkDeviceWaitIdle(device);
    }

    DestroyImages();
    CreateImages(resolutionState);

    assert(currentResolution == resolutionState);
    return true;
}

VkImage Framebuffers::GetImage(FramebufferImageIndex fbImageIndex, uint32_t frameIndex) const
{
    fbImageIndex = FrameIndexToFBIndex(fbImageIndex, frameIndex);
    return images[fbImageIndex];
}

VkExtent2D Framebuffers::GetImageExtent(FramebufferImageIndex fbImageIndex, uint32_t frameIndex) const
{
    fbImageIndex = FrameIndexToFBIndex(fbImageIndex, frameIndex);
    return GetFramebufSize(currentResolution, fbImageIndex);
}

bool Framebuffers::IsLazyStubImage(FramebufferImageIndex fbImageIndex) const
{
    const uint32_t idx = static_cast<uint32_t>(fbImageIndex);
    return (!legacyGiAllocated && IsLegacyGiFramebufferIndex(idx)) ||
           (!gradientAllocated && IsGradientFramebufferIndex(idx)) ||
           (!glassBlurAllocated && IsGlassBlurFramebufferIndex(idx)) ||
           (!taauAllocated && IsTaauFramebufferIndex(idx));
}

bool Framebuffers::NeedsLegacyAllocation(bool needLegacyGi, bool needGradient,
                                         bool needGlassBlur, bool needTaau) const
{
    return (needLegacyGi && !legacyGiAllocated) ||
           (needGradient && !gradientAllocated) ||
           (needGlassBlur && !glassBlurAllocated) ||
           (needTaau && !taauAllocated);
}

bool Framebuffers::EnsureLegacyAllocated(bool needLegacyGi, bool needGradient,
                                         bool needGlassBlur, bool needTaau,
                                         bool waitIdle)
{
    const bool growGi = needLegacyGi && !legacyGiAllocated;
    const bool growGrad = needGradient && !gradientAllocated;
    const bool growGlassBlur = needGlassBlur && !glassBlurAllocated;
    const bool growTaau = needTaau && !taauAllocated;
    if (!growGi && !growGrad && !growGlassBlur && !growTaau)
    {
        return false;
    }

    legacyGiAllocated = legacyGiAllocated || growGi;
    gradientAllocated = gradientAllocated || growGrad;
    glassBlurAllocated = glassBlurAllocated || growGlassBlur;
    taauAllocated = taauAllocated || growTaau;
    if (currentResolution.renderWidth == 0 || currentResolution.renderHeight == 0)
    {
        return false;
    }

    if (waitIdle)
    {
        vkDeviceWaitIdle(device);
    }

    VkCommandBuffer cmd = cmdManager->StartMaintenanceCmd();
    std::vector<VkImageMemoryBarrier> barriers;
    std::vector<VkImage> zeroClearImages;

    for (uint32_t i = 0; i < ShFramebuffers_Count; i++)
    {
        if (ShouldGrowLegacyImage(i, growGi, growGrad, growGlassBlur, growTaau))
        {
            DestroySingleImage(i);
            CreateSingleImage(i, currentResolution, barriers, zeroClearImages);
        }
    }

    SubmitInitBarriersAndZeroClears(cmdManager.get(), cmd, barriers, zeroClearImages);
    NotifySubscribersAboutResize(currentResolution);
    return true;
}

uint64_t Framebuffers::GetAllocatedBytes() const
{
    uint64_t total = 0;
    for (VkImage img : images)
    {
        if (img != VK_NULL_HANDLE)
        {
            VkMemoryRequirements req{};
            vkGetImageMemoryRequirements(device, img, &req);
            total += req.size;
        }
    }
    return total;
}

std::tuple<VkImage, VkImageView, VkFormat> Framebuffers::GetImageHandles(FramebufferImageIndex fbImageIndex, uint32_t frameIndex) const
{
    fbImageIndex = FrameIndexToFBIndex(fbImageIndex, frameIndex);

    return std::make_tuple(images[fbImageIndex], imageViews[fbImageIndex], ShFramebuffers_Formats[fbImageIndex]);
}

std::tuple<VkImage, VkImageView, VkFormat, VkExtent2D> Framebuffers::GetImageHandles(
    FramebufferImageIndex fbImageIndex, uint32_t frameIndex, const ResolutionState &resolutionState) const
{
    auto [image, view, format] = GetImageHandles(fbImageIndex, frameIndex);

    return std::make_tuple( image, view, format, GetFramebufSize( resolutionState, fbImageIndex ) );
}

std::tuple<VkImage, VkImageView, VkFormat> Framebuffers::GetScreenEmissionHandles(uint32_t frameIndex) const
{
    return GetImageHandles(FB_IMAGE_INDEX_SCREEN_EMISSION, frameIndex);
}

std::tuple<VkImage, VkImageView, VkFormat> Framebuffers::GetPrimaryToReflRefrHandles(uint32_t frameIndex) const
{
    return GetImageHandles(FB_IMAGE_INDEX_PRIMARY_TO_REFL_REFR, frameIndex);
}

VkExtent2D Framebuffers::GetFramebufSize( const ResolutionState& resolutionState,
                                          FramebufferImageIndex  index ) const
{
    if (index == FramebufferImageIndex::FB_IMAGE_INDEX_WIPE_EFFECT_SOURCE && !effectWipeIsUsed)
    {
        return { 1, 1 };
    }

    if (IsLazyStubImage(index))
    {
        return { 1, 1 };
    }

    const FramebufferImageFlags flags = ShFramebuffers_Flags[ index ];

    if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_UPSCALED_SIZE)
    {
        return { resolutionState.upscaledWidth, resolutionState.upscaledHeight };
    }

    if (flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_SINGLE_PIXEL_SIZE)
    {
        return { 1, 1 };
    }

    const int downscale = GetDownscaleFactor(flags);

    if (downscale == 1)
    {
        return { resolutionState.renderWidth, resolutionState.renderHeight };
    }

    return {
        std::max(1u, (resolutionState.renderWidth + static_cast<uint32_t>(downscale) - 1u) / static_cast<uint32_t>(downscale)),
        std::max(1u, (resolutionState.renderHeight + static_cast<uint32_t>(downscale) - 1u) / static_cast<uint32_t>(downscale))
    };
}

void Framebuffers::CreateSingleImage(uint32_t i,
                                     const ResolutionState &resolutionState,
                                     std::vector<VkImageMemoryBarrier> &barriers,
                                     std::vector<VkImage> &zeroClearImages)
{
    const auto fbIndex = static_cast<FramebufferImageIndex>(i);
    const VkFormat format = ShFramebuffers_Formats[i];
    const FramebufferImageFlags flags = ShFramebuffers_Flags[i];
    const VkExtent2D extent = GetFramebufSize(resolutionState, fbIndex);
    const bool isLazyOrHistory = IsLegacyGiFramebufferIndex(i) || IsGradientFramebufferIndex(i) ||
                                 IsGlassBlurFramebufferIndex(i) || IsTaauFramebufferIndex(i);

    VkImageCreateInfo imageInfo = {};
    imageInfo.sType = VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO;
    imageInfo.imageType = VK_IMAGE_TYPE_2D;
    imageInfo.format = format;
    imageInfo.extent = { extent.width, extent.height, 1 };
    imageInfo.mipLevels = 1;
    imageInfo.arrayLayers = 1;
    imageInfo.samples = VK_SAMPLE_COUNT_1_BIT;
    imageInfo.tiling = VK_IMAGE_TILING_OPTIMAL;
    imageInfo.usage =
        VK_IMAGE_USAGE_TRANSFER_SRC_BIT |
        VK_IMAGE_USAGE_STORAGE_BIT |
        VK_IMAGE_USAGE_SAMPLED_BIT;
    imageInfo.initialLayout = VK_IMAGE_LAYOUT_UNDEFINED;

    if ((flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_IS_ATTACHMENT) != 0)
    {
        imageInfo.usage |= VK_IMAGE_USAGE_COLOR_ATTACHMENT_BIT;
    }

    if ((flags & FB_IMAGE_FLAGS_FRAMEBUF_FLAGS_USAGE_TRANSFER) || isLazyOrHistory)
    {
        imageInfo.usage |= VK_IMAGE_USAGE_TRANSFER_SRC_BIT | VK_IMAGE_USAGE_TRANSFER_DST_BIT;
    }

    // Async SSDO is disabled, so every framebuffer image uses exclusive queue ownership
    // to enable full AMD RDNA hardware DCC across all core G-buffer targets.
    imageInfo.sharingMode = VK_SHARING_MODE_EXCLUSIVE;

    images[i] = allocator->CreateFramebufferImage(&imageInfo, ShFramebuffers_DebugNames[i]);

    VkImageViewCreateInfo viewInfo = {};
    viewInfo.sType = VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO;
    viewInfo.viewType = VK_IMAGE_VIEW_TYPE_2D;
    viewInfo.format = format;
    viewInfo.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    viewInfo.image = images[i];

    const VkResult r = vkCreateImageView(device, &viewInfo, nullptr, &imageViews[i]);
    VK_CHECKERROR(r);

    SET_DEBUG_NAME(device, images[i], VK_OBJECT_TYPE_IMAGE, ShFramebuffers_DebugNames[i]);
    SET_DEBUG_NAME(device, imageViews[i], VK_OBJECT_TYPE_IMAGE_VIEW, ShFramebuffers_DebugNames[i]);

    VkImageMemoryBarrier barrier{};
    barrier.sType = VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER;
    barrier.srcAccessMask = 0;
    barrier.dstAccessMask = isLazyOrHistory ? VK_ACCESS_TRANSFER_WRITE_BIT : VK_ACCESS_SHADER_WRITE_BIT;
    barrier.oldLayout = VK_IMAGE_LAYOUT_UNDEFINED;
    barrier.newLayout = VK_IMAGE_LAYOUT_GENERAL;
    barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
    barrier.image = images[i];
    barrier.subresourceRange = { VK_IMAGE_ASPECT_COLOR_BIT, 0, 1, 0, 1 };
    barriers.push_back(barrier);

    if (isLazyOrHistory)
    {
        zeroClearImages.push_back(images[i]);
    }
}

void Framebuffers::CreateImages(ResolutionState resolutionState)
{
    VkCommandBuffer cmd = cmdManager->StartMaintenanceCmd();

    std::vector<VkImageMemoryBarrier> barriers;
    std::vector<VkImage> zeroClearImages;
    barriers.reserve(ShFramebuffers_Count);

    for (uint32_t i = 0; i < ShFramebuffers_Count; i++)
    {
        if (!IsDeadFramebufferIndex(i))
        {
            CreateSingleImage(i, resolutionState, barriers, zeroClearImages);
        }
    }

    SubmitInitBarriersAndZeroClears(cmdManager.get(), cmd, barriers, zeroClearImages);

    currentResolution = resolutionState;

    NotifySubscribersAboutResize(resolutionState);
}

void Framebuffers::DestroySingleImage(uint32_t i)
{
    if (imageViews[i] != VK_NULL_HANDLE)
    {
        vkDestroyImageView(device, imageViews[i], nullptr);
        imageViews[i] = VK_NULL_HANDLE;
    }
    if (images[i] != VK_NULL_HANDLE)
    {
        allocator->DestroyFramebufferImage(images[i]);
        images[i] = VK_NULL_HANDLE;
    }
}

void Framebuffers::DestroyImages()
{
    for (uint32_t i = 0; i < ShFramebuffers_Count; i++)
    {
        DestroySingleImage(i);
    }
}

void Framebuffers::NotifySubscribersAboutResize(const ResolutionState &resolutionState)
{
    for (auto &weakSubscriber : subscribers)
    {
        if (auto subscriber = weakSubscriber.lock())
        {
            subscriber->OnFramebuffersSizeChange(resolutionState);
        }
    }
}

void Framebuffers::Subscribe(std::shared_ptr<IFramebuffersDependency> subscriber)
{
    subscribers.emplace_back(subscriber);
}

void Framebuffers::Unsubscribe(const IFramebuffersDependency *subscriber)
{
    subscribers.remove_if([subscriber](const std::weak_ptr<IFramebuffersDependency> &weakSubscriber)
    {
        if (const auto sharedSubscriber = weakSubscriber.lock())
        {
            return sharedSubscriber.get() == subscriber;
        }

        return true;
    });
}
