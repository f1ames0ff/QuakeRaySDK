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

#include <cstdint>
#include <functional>
#include <string>

#include <nvrhi/vulkan.h>

#include "../Common.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
}

// Per-object and optional camera motion blur pass executed at display resolution over
// `UPSCALED_PING` / `UPSCALED_PONG` after upscaling and before UI compositing.
//
// Three compute dispatches run per active frame:
//   1. `CmMotionBlurVelocity` (render res, 16x16 tiles): isolates per-object motion by
//      subtracting static camera reprojection from `MOTION_DLSS`, gates sky and first-person
//      weapon pixels, writes `objectVelocityTex` (RG16F), and reduces tile maxima into
//      `tileMaxTex` (RG16F).
//   2. `CmMotionBlurNeighborMax` (tile res, 8x8 groups): 3x3 neighborhood max dilation into
//      `neighborMaxTex` (RG16F).
//   3. `CmMotionBlurApply` (upscaled res, 16x16 groups): fast-copies quiescent tiles and runs
//      McGuire/Guertin soft-Z depth-weighted scatter-as-gather for moving tiles, writing
//      `UPSCALED_PONG`, then copies `UPSCALED_PONG -> UPSCALED_PING` and restores all engine
//      framebuffer wraps to `UnorderedAccess`.
class RhiMotionBlurPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t TILE_SIZE = 16;
    static constexpr uint32_t NEIGHBOR_GROUP_SIZE = 8;
    static constexpr uint32_t APPLY_GROUP_SIZE = 16;

    struct Settings
    {
        bool isActive = false;
        float intensity = 0.5f;
        float cameraMotionScale = 0.0f;
        float maxBlurRadiusPx = 24.0f;
        uint32_t sampleCount = 8;
        bool blurFirstPersonWeapon = false;
    };

    struct RenderInputs
    {
        uint32_t frameIndex = 0;
        const Framebuffers *pFramebuffers = nullptr;
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        Settings settings = {};
    };

    RhiMotionBlurPass();
    ~RhiMotionBlurPass();

    RhiMotionBlurPass(const RhiMotionBlurPass &other) = delete;
    RhiMotionBlurPass(RhiMotionBlurPass &&other) noexcept = delete;
    RhiMotionBlurPass &operator=(const RhiMotionBlurPass &other) = delete;
    RhiMotionBlurPass &operator=(RhiMotionBlurPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    void Render(nvrhi::ICommandList *pCommandList, const RenderInputs &inputs);

    void ReleaseTargets();

private:
    enum ImageSlot : uint32_t
    {
        IMAGE_PING = 0,
        IMAGE_PONG,
        IMAGE_DEPTH_WORLD,
        IMAGE_SURFACE_POSITION,
        IMAGE_MOTION_DLSS,
        IMAGE_MOTION,
        IMAGE_THROUGHPUT,
        IMAGE_IS_SKY,
        IMAGE_COUNT,
    };

    struct EngineImageInfo
    {
        uint64_t imageHandle = 0;
        uint64_t viewHandle = 0;
        VkFormat format = VK_FORMAT_UNDEFINED;
        VkExtent2D extent = {};
    };

    struct Target
    {
        uint64_t imageHandles[IMAGE_COUNT] = {};
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
        uint32_t tileWidth = 0;
        uint32_t tileHeight = 0;

        nvrhi::TextureHandle textures[IMAGE_COUNT];
        nvrhi::TextureHandle objectVelocityTex;
        nvrhi::TextureHandle tileMaxTex;
        nvrhi::TextureHandle neighborMaxTex;

        nvrhi::BindingSetHandle velocityFramebufferSet;
        nvrhi::BindingSetHandle applyFramebufferSet;
        nvrhi::BindingSetHandle velocityOutputSet;
        nvrhi::BindingSetHandle neighborSet;
        nvrhi::BindingSetHandle applyInputSet;

        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;
    };

    bool LoadShaders();
    bool CreateBindingLayouts();
    bool CreatePipelines();

    Target *PrepareTarget(const RenderInputs &inputs);
    bool ResolveEngineImages(const RenderInputs &inputs, EngineImageInfo (&outInfo)[IMAGE_COUNT]);
    bool RebuildTargetResources(Target &target,
                                uint32_t frameIndex,
                                const RenderInputs &inputs,
                                const EngineImageInfo (&info)[IMAGE_COUNT]);
    static bool TargetNeedsRebuild(const Target &target,
                                   const RenderInputs &inputs,
                                   const EngineImageInfo (&info)[IMAGE_COUNT]);
    bool CreateIntermediateTextures(Target &target,
                                    uint32_t frameIndex,
                                    uint32_t renderWidth,
                                    uint32_t renderHeight);
    bool PrepareBindingSets(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);

    void AnnounceEngineImages(nvrhi::ICommandList *pCommandList, const Target &target) const;
    void RestoreEngineImages(nvrhi::ICommandList *pCommandList, const Target &target) const;
    void RecordDispatches(nvrhi::ICommandList *pCommandList,
                          const Target &target,
                          const Settings &settings) const;

    void ReleaseTarget(Target &target);
    void ClearTarget(Target &target);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    nvrhi::ShaderHandle velocityShader;
    nvrhi::ShaderHandle neighborShader;
    nvrhi::ShaderHandle applyShader;

    nvrhi::BindingLayoutHandle velocityFramebufferLayout;
    nvrhi::BindingLayoutHandle applyFramebufferLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle velocityOutputLayout;
    nvrhi::BindingLayoutHandle neighborLayout;
    nvrhi::BindingLayoutHandle applyInputLayout;
    nvrhi::BindingLayoutHandle pushConstantLayout;

    nvrhi::ComputePipelineHandle velocityPipeline;
    nvrhi::ComputePipelineHandle neighborPipeline;
    nvrhi::ComputePipelineHandle applyPipeline;

    nvrhi::SamplerHandle linearSampler;

    Target targets[MAX_FRAMES_IN_FLIGHT];

    bool warnedMissingFramebuffers = false;
    bool warnedMissingUniform = false;
    bool warnedUnexpectedSize = false;
    bool warnedFailedSet = false;

    bool created = false;
};

}
