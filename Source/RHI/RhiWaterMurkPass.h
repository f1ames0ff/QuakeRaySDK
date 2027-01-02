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

#include "../Common.h"
#include "RhiCloudShadowBinding.h"
#include "RhiRtPrimaryPass.h"

#include <nvrhi/nvrhi.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <functional>

namespace qray
{

class Framebuffers;
class RhiRtDirectPass;
struct ShGlobalUniform;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

struct WaterMurkGrid
{
    uint32_t fullWidth = 0u;
    uint32_t fullHeight = 0u;
    uint32_t sep = 0u;
    uint32_t oddWidth = 0u;
    uint32_t halfOddWidth = 0u;
    uint32_t halfHeight = 0u;
};

struct alignas(16) WaterMurkParams
{
    uint32_t dims[4] = {}; // x = halfOddW, y = halfH, z = oddW, w = fullH
    uint32_t meta[4] = {}; // x = sep, y = historyValid (0/1), z = frameCounter, w = flags
};
static_assert(sizeof(WaterMurkParams) == 32u, "WaterMurkParams must be 32 bytes");

WaterMurkGrid ComputeWaterMurkGrid(uint32_t fullWidth, uint32_t fullHeight);

// Dedicated odd-field half-res world-space temporal + bilateral volumetric pass for above-water liquid murk.
class RhiWaterMurkPass
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = qray::MAX_FRAMES_IN_FLIGHT;
    static constexpr uint32_t FB_INPUT_COUNT = 6u;

    struct CreateDesc
    {
        nvrhi::IDevice *device = nullptr;
        rhi::RhiFrameContext *frameContext = nullptr;
        rhi::RhiTextureTable *textureTable = nullptr;
        const RhiRtPrimaryPass *primaryPass = nullptr;
        const RhiRtDirectPass *directPass = nullptr;
        const char *shaderFolderPath = nullptr;
        PrintFunction print;
    };

    struct RenderInputs
    {
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::IBuffer *uniformBuffer = nullptr;
        const Framebuffers *framebuffers = nullptr;
        const ShGlobalUniform *uniform = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;
        bool resetHistory = false;
        float murkSoftness = 1.0f;
        bool hasLiquidGeometry = true;
    };

    RhiWaterMurkPass();
    ~RhiWaterMurkPass();

    RhiWaterMurkPass(const RhiWaterMurkPass &) = delete;
    RhiWaterMurkPass &operator=(const RhiWaterMurkPass &) = delete;

    bool Create(const CreateDesc &desc);
    void Destroy();
    void ReleaseTargets();
    bool IsCreated() const { return created; }

    void SetCloudShadow(nvrhi::ITexture *texture, nvrhi::ISampler *sampler);
    void SkipFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);
    void Render(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs);

    static bool IsActiveForUniform(const ShGlobalUniform *uniform);

private:
    struct MurkFbCapture
    {
        std::array<VkImage, FB_INPUT_COUNT> images = {};
        std::array<VkImageView, FB_INPUT_COUNT> views = {};
        std::array<VkFormat, FB_INPUT_COUNT> formats = {};
        VkExtent2D extent = {};
        bool changed = false;
    };

    struct FrameTarget
    {
        std::array<nvrhi::TextureHandle, FB_INPUT_COUNT> fbTextures = {};
        std::array<VkImage, FB_INPUT_COUNT> fbImages = {};
        std::array<VkImageView, FB_INPUT_COUNT> fbViews = {};
        VkExtent2D fbExtent = {};

        nvrhi::IBuffer *murkUniformRef = nullptr;
        nvrhi::IBuffer *bboxStateRef = nullptr;
        nvrhi::IBuffer *indirectArgsRef = nullptr;
        nvrhi::IBuffer *activeTilesRef = nullptr;
        nvrhi::IBuffer *traceArgsRef = nullptr;
        nvrhi::BindingSetHandle indirectSet;
        std::array<nvrhi::BindingSetHandle, 2u> classifySets = {};
        std::array<nvrhi::BindingSetHandle, 2u> murkSets = {};
        std::array<nvrhi::BindingSetHandle, 2u> upsampleSets = {};
        std::array<nvrhi::ITexture *, 2u> colorRefs = {};
        std::array<nvrhi::ITexture *, 2u> guideRefs = {};
        std::array<nvrhi::ITexture *, 2u> tileMaskRefs = {};

        nvrhi::rt::IAccelStruct *topLevelRef = nullptr;
        nvrhi::BindingSetHandle tlasSet;

        nvrhi::IBuffer *uniformBufferRef = nullptr;
        nvrhi::BindingSetHandle uniformSet;

        uint32_t width = 0u;
        uint32_t height = 0u;
    };

    bool CreateShadersAndLayouts(const char *shaderFolderPath);
    bool CreatePipelines();
    bool CreatePersistentResources();
    bool EnsureRenderTargets(uint32_t width, uint32_t height);
    void RetireHistoryTextures();
    void RetireFrameTargetSets(FrameTarget &target);
    void ClearPendingResources(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);
    bool CollectFramebufferChanges(const FrameTarget &target,
                                   uint32_t frameIndex,
                                   const RenderInputs &inputs,
                                   MurkFbCapture &outCapture) const;
    void RetireFramebufferSets(FrameTarget &target);
    bool WrapFramebufferImages(FrameTarget &target, const MurkFbCapture &capture);
    bool EnsureFramebufferWraps(FrameTarget &target, uint32_t frameIndex, const RenderInputs &inputs);
    bool EnsureTlasSet(FrameTarget &target, nvrhi::rt::IAccelStruct *topLevel);
    bool EnsureUniformSet(FrameTarget &target, nvrhi::IBuffer *uniformBuffer);
    bool PrepareMurkSets(FrameTarget &target, uint32_t frameIndex, uint32_t writeIndex);
    bool PrepareBindings(nvrhi::ICommandList *pCommandList,
                         uint32_t frameIndex,
                         const RenderInputs &inputs,
                         uint32_t writeIndex,
                         nvrhi::BindingSetHandle &outLightSet);
    void DispatchMurkPasses(nvrhi::ICommandList *pCommandList,
                            uint32_t frameIndex,
                            const RenderInputs &inputs,
                            uint32_t writeIndex,
                            nvrhi::IBindingSet *lightSet,
                            bool useHistory);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    const RhiRtPrimaryPass *primaryPass = nullptr;
    const RhiRtDirectPass *directPass = nullptr;
    PrintFunction print;
    bool created = false;
    bool warnedMissingLightSet = false;

    nvrhi::ShaderHandle classifyShader;
    nvrhi::ShaderHandle computeShader;
    nvrhi::ShaderHandle indirectShader;
    nvrhi::ShaderHandle upsampleShader;
    nvrhi::BindingLayoutHandle classifyLayout;
    nvrhi::BindingLayoutHandle murkLayout;
    nvrhi::BindingLayoutHandle indirectLayout;
    nvrhi::BindingLayoutHandle upsampleLayout;
    nvrhi::ComputePipelineHandle classifyPipeline;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::ComputePipelineHandle indirectPipeline;
    nvrhi::ComputePipelineHandle upsamplePipeline;
    rhi::RhiCloudShadowBinding cloudShadowBinding;

    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> paramsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> bboxStateBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> indirectArgsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> traceArgsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> activeTilesBuffers = {};
    std::array<nvrhi::TextureHandle, 2u> murkColorTextures = {};
    std::array<nvrhi::TextureHandle, 2u> murkGuideTextures = {};
    std::array<nvrhi::TextureHandle, 2u> tileMaskTextures = {};
    std::array<FrameTarget, MAX_FRAMES_IN_FLIGHT> targets = {};

    std::array<bool, MAX_FRAMES_IN_FLIGHT> bboxClearPending = {};
    bool historyClearPending = false;
    bool historyValid = false;
    uint32_t historyWriteIndex = 0u;
    uint32_t frameCounter = 0u;
    uint32_t targetWidth = 0u;
    uint32_t targetHeight = 0u;
    std::array<float, 3u> prevCameraPos = {};
    bool hasPrevCameraPos = false;
};

} // namespace qray
