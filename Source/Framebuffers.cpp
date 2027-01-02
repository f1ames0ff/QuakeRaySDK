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
               i == 118u || i == FB_IMAGE_INDEX_VISIBILITY_BUFFER_PREV ||
               i == FB_IMAGE_INDEX_DEPTH_WORLD || i == FB_IMAGE_INDEX_DEPTH_WORLD_PREV;
    }

    bool IsLegacyGiFramebufferIndex(uint32_t i)
    {
        return (i >= FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_R && i <= FB_IMAGE_INDEX_UNFILTERED_INDIRECT_S_H_B) ||
               i == FB_IMAGE_INDEX_UNFILTERED_INDIRECT_SPECULAR ||
               (i >= FB_IMAGE_INDEX_Q2_COLOR_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_COLOR_L_F_C_O_C_G_PREV) ||
               (i >= FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_HIST_COLOR_L_F_C_O_C_G_PREV) ||
               (i >= FB_IMAGE_INDEX_Q2_ATROUS_PING_L_F_S_H && i <= FB_IMAGE_INDEX_Q2_ATROUS_PONG_L_F_C_O_C_G);
    }

    enum LazyGroupBits : uint32_t
    {
        LAZY_GROUP_LEGACY_GI   = 1u << 0,
        LAZY_GROUP_GRADIENT    = 1u << 1,
        LAZY_GROUP_GLASS_BLUR  = 1u << 2,
        LAZY_GROUP_TAAU        = 1u << 3,
        LAZY_GROUP_REFL_REFR   = 1u << 4,
        LAZY_GROUP_SSS         = 1u << 5,
        LAZY_GROUP_FOG_VOLUMES = 1u << 6,
        LAZY_GROUP_GOD_RAYS    = 1u << 7,
    };

    bool IsGradientFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_ALBEDO_PREV ||
               i == FB_IMAGE_INDEX_VIEW_DIRECTION_PREV ||
               i == FB_IMAGE_INDEX_Q2_CLUSTER_PREV ||
               i == FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV ||
               i == FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV ||
               i == FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV ||
               i == FB_IMAGE_INDEX_Q2_METALLIC_PREV ||
               i == FB_IMAGE_INDEX_Q2_RNG_SEED ||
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

    bool IsReflRefrFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_Q2_BASE_COLOR ||
               i == FB_IMAGE_INDEX_Q2_METALLIC ||
               i == FB_IMAGE_INDEX_Q2_BOUNCE_THROUGHPUT ||
               i == FB_IMAGE_INDEX_Q2_TRANSPARENT ||
               i == FB_IMAGE_INDEX_Q2_PARTICLE_LAYER;
    }

    bool IsSssFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_Q2_SUBSURFACE ||
               i == FB_IMAGE_INDEX_Q2_SSS_DIFFUSE ||
               i == FB_IMAGE_INDEX_Q2_SSS_TEMP;
    }

    bool IsFogVolumesFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_ACID_FOG_R_T ||
               i == FB_IMAGE_INDEX_ACID_FOG ||
               i == FB_IMAGE_INDEX_Q2_FOG_ACCUM;
    }

    bool IsGodRaysFramebufferIndex(uint32_t i)
    {
        return i == FB_IMAGE_INDEX_GOD_RAYS ||
               i == FB_IMAGE_INDEX_GOD_RAYS_FILTERED ||
               i == FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST;
    }

    bool IsAnyLazyOrHistoryFramebufferIndex(uint32_t i)
    {
        return IsLegacyGiFramebufferIndex(i) ||
               IsGradientFramebufferIndex(i) ||
               IsGlassBlurFramebufferIndex(i) ||
               IsTaauFramebufferIndex(i) ||
               IsReflRefrFramebufferIndex(i) ||
               IsSssFramebufferIndex(i) ||
               IsFogVolumesFramebufferIndex(i) ||
               IsGodRaysFramebufferIndex(i);
    }

    uint32_t GetLazyFramebufferGroupMask(uint32_t i)
    {
        uint32_t mask = 0u;
        if (IsLegacyGiFramebufferIndex(i))   { mask |= LAZY_GROUP_LEGACY_GI; }
        if (IsGradientFramebufferIndex(i))   { mask |= LAZY_GROUP_GRADIENT; }
        if (IsGlassBlurFramebufferIndex(i))  { mask |= LAZY_GROUP_GLASS_BLUR; }
        if (IsTaauFramebufferIndex(i))       { mask |= LAZY_GROUP_TAAU; }
        if (IsReflRefrFramebufferIndex(i))   { mask |= LAZY_GROUP_REFL_REFR; }
        if (IsSssFramebufferIndex(i))        { mask |= LAZY_GROUP_SSS; }
        if (IsFogVolumesFramebufferIndex(i)) { mask |= LAZY_GROUP_FOG_VOLUMES; }
        if (IsGodRaysFramebufferIndex(i))    { mask |= LAZY_GROUP_GOD_RAYS; }
        return mask;
    }

    uint32_t BuildRequestedLegacyMask(const LegacyAllocRequest &req)
    {
        uint32_t mask = 0u;
        if (req.needLegacyGi)   { mask |= LAZY_GROUP_LEGACY_GI; }
        if (req.needGradient)   { mask |= LAZY_GROUP_GRADIENT; }
        if (req.needGlassBlur)  { mask |= LAZY_GROUP_GLASS_BLUR; }
        if (req.needTaau)       { mask |= LAZY_GROUP_TAAU; }
        if (req.needReflRefr)   { mask |= LAZY_GROUP_REFL_REFR; }
        if (req.needSss)        { mask |= LAZY_GROUP_SSS; }
        if (req.needFogVolumes) { mask |= LAZY_GROUP_FOG_VOLUMES; }
        if (req.needGodRays)    { mask |= LAZY_GROUP_GOD_RAYS; }
        return mask;
    }

    bool ShouldGrowLegacyImage(uint32_t i, uint32_t growMask)
    {
        return (GetLazyFramebufferGroupMask(i) & growMask) != 0u;
    }

    bool IsUnswappedGradientPair(FramebufferImageIndex idx)
    {
        static constexpr FramebufferImageIndex kIndices[] = {
            FB_IMAGE_INDEX_ALBEDO,
            FB_IMAGE_INDEX_ALBEDO_PREV,
            FB_IMAGE_INDEX_VIEW_DIRECTION,
            FB_IMAGE_INDEX_VIEW_DIRECTION_PREV,
            FB_IMAGE_INDEX_Q2_CLUSTER,
            FB_IMAGE_INDEX_Q2_CLUSTER_PREV,
            FB_IMAGE_INDEX_Q2_COLOR_H_F,
            FB_IMAGE_INDEX_Q2_COLOR_H_F_PREV,
            FB_IMAGE_INDEX_Q2_COLOR_SPEC,
            FB_IMAGE_INDEX_Q2_COLOR_SPEC_PREV,
            FB_IMAGE_INDEX_Q2_BASE_COLOR,
            FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV,
            FB_IMAGE_INDEX_Q2_METALLIC,
            FB_IMAGE_INDEX_Q2_METALLIC_PREV,
            FB_IMAGE_INDEX_Q2_RNG_SEED,
            FB_IMAGE_INDEX_Q2_RNG_SEED_PREV,
        };
        for (FramebufferImageIndex entry : kIndices)
        {
            if (idx == entry)
            {
                return true;
            }
        }
        return false;
    }

    bool IsUnswappedReflRefrPair(FramebufferImageIndex idx)
    {
        return idx == FB_IMAGE_INDEX_Q2_BASE_COLOR ||
               idx == FB_IMAGE_INDEX_Q2_BASE_COLOR_PREV ||
               idx == FB_IMAGE_INDEX_Q2_METALLIC ||
               idx == FB_IMAGE_INDEX_Q2_METALLIC_PREV;
    }

    bool IsUnswappedGlassBlurPair(FramebufferImageIndex idx)
    {
        return idx == FB_IMAGE_INDEX_Q2_GLASS_FILTER ||
               idx == FB_IMAGE_INDEX_Q2_GLASS_FILTER_PREV ||
               idx == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION ||
               idx == FB_IMAGE_INDEX_Q2_GLASS_REFLECTION_PREV ||
               idx == FB_IMAGE_INDEX_Q2_GLASS_HISTORY ||
               idx == FB_IMAGE_INDEX_Q2_GLASS_HISTORY_PREV;
    }

    bool IsUnswappedTaauPair(FramebufferImageIndex idx)
    {
        return idx == FB_IMAGE_INDEX_Q2_TAA_HISTORY ||
               idx == FB_IMAGE_INDEX_Q2_TAA_HISTORY_PREV;
    }

    bool IsUnswappedLazyPair(FramebufferImageIndex idx, uint32_t allocatedMask)
    {
        uint32_t groupMask = 0u;
        if (IsUnswappedGradientPair(idx))  { groupMask |= LAZY_GROUP_GRADIENT; }
        if (IsUnswappedReflRefrPair(idx))  { groupMask |= LAZY_GROUP_REFL_REFR; }
        if (IsUnswappedGlassBlurPair(idx)) { groupMask |= LAZY_GROUP_GLASS_BLUR; }
        if (IsUnswappedTaauPair(idx))      { groupMask |= LAZY_GROUP_TAAU; }
        return (groupMask & ~allocatedMask) != 0u;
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

uint32_t Framebuffers::BuildLegacyAllocatedMask() const
{
    uint32_t mask = 0u;
    if (legacyGiAllocated)   { mask |= LAZY_GROUP_LEGACY_GI; }
    if (gradientAllocated)   { mask |= LAZY_GROUP_GRADIENT; }
    if (glassBlurAllocated)  { mask |= LAZY_GROUP_GLASS_BLUR; }
    if (taauAllocated)       { mask |= LAZY_GROUP_TAAU; }
    if (reflRefrAllocated)   { mask |= LAZY_GROUP_REFL_REFR; }
    if (sssAllocated)        { mask |= LAZY_GROUP_SSS; }
    if (fogVolumesAllocated) { mask |= LAZY_GROUP_FOG_VOLUMES; }
    if (godRaysAllocated)    { mask |= LAZY_GROUP_GOD_RAYS; }
    return mask;
}

void Framebuffers::MarkLegacyGroupsAllocated(uint32_t growMask)
{
    if ((growMask & LAZY_GROUP_LEGACY_GI) != 0u)   { legacyGiAllocated = true; }
    if ((growMask & LAZY_GROUP_GRADIENT) != 0u)    { gradientAllocated = true; }
    if ((growMask & LAZY_GROUP_GLASS_BLUR) != 0u)  { glassBlurAllocated = true; }
    if ((growMask & LAZY_GROUP_TAAU) != 0u)        { taauAllocated = true; }
    if ((growMask & LAZY_GROUP_REFL_REFR) != 0u)   { reflRefrAllocated = true; }
    if ((growMask & LAZY_GROUP_SSS) != 0u)         { sssAllocated = true; }
    if ((growMask & LAZY_GROUP_FOG_VOLUMES) != 0u) { fogVolumesAllocated = true; }
    if ((growMask & LAZY_GROUP_GOD_RAYS) != 0u)    { godRaysAllocated = true; }
}

FramebufferImageIndex Framebuffers::FrameIndexToFBIndex(FramebufferImageIndex framebufferImageIndex, uint32_t frameIndex) const
{
    assert(frameIndex < FRAMEBUFFERS_HISTORY_LENGTH);
    assert(framebufferImageIndex >= 0 && framebufferImageIndex < ShFramebuffers_Count);

    if (framebufferImageIndex == FB_IMAGE_INDEX_DEPTH_WORLD)
    {
        framebufferImageIndex = FB_IMAGE_INDEX_Q2_VIEW_DEPTH;
    }
    else if (framebufferImageIndex == FB_IMAGE_INDEX_DEPTH_WORLD_PREV)
    {
        framebufferImageIndex = FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV;
    }

    if (framebufferImageIndex == FB_IMAGE_INDEX_VISIBILITY_BUFFER ||
        framebufferImageIndex == FB_IMAGE_INDEX_VISIBILITY_BUFFER_PREV)
    {
        return framebufferImageIndex;
    }

    if (IsUnswappedLazyPair(framebufferImageIndex, BuildLegacyAllocatedMask()))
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
    const uint32_t groupMask = GetLazyFramebufferGroupMask(static_cast<uint32_t>(fbImageIndex));
    return (groupMask & ~BuildLegacyAllocatedMask()) != 0u;
}

bool Framebuffers::NeedsLegacyAllocation(const LegacyAllocRequest &request) const
{
    return (BuildRequestedLegacyMask(request) & ~BuildLegacyAllocatedMask()) != 0u;
}

bool Framebuffers::EnsureLegacyAllocated(const LegacyAllocRequest &request, bool waitIdle)
{
    const uint32_t growMask = BuildRequestedLegacyMask(request) & ~BuildLegacyAllocatedMask();
    if (growMask == 0u)
    {
        return false;
    }
    MarkLegacyGroupsAllocated(growMask);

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
        if (ShouldGrowLegacyImage(i, growMask))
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
    const bool isLazyOrHistory = IsAnyLazyOrHistoryFramebufferIndex(i);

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
