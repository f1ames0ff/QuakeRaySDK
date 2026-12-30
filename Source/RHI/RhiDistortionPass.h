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
#include "../DistortionMath.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
}

class RhiDistortionPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t GROUP_SIZE = 16;
    static constexpr uint32_t MAX_PRIMITIVES = kMaxDistortionPrimitives;

    using PrimitiveType = DistortionPrimitiveType;
    using Primitive = DistortionPrimitive;

    struct Settings
    {
        bool isActive = true;
        float heatHazeScale = 1.0f;
        float shockwaveScale = 1.0f;
        float vortexScale = 1.0f;
        float chromaticScale = 1.0f;
        float maxPixelOffset = 48.0f;
        uint32_t quality = 1;
    };

    struct WavesInput
    {
        bool present = false;
        bool isActive = false;
        float durationIn = 0.0f;
        float durationOut = 0.0f;
        float amplitude = 0.0f;
        float speed = 1.0f;
        float xMultiplier = 1.0f;
    };

    struct RenderInputs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        uint32_t frameIndex = 0;
        const Framebuffers *pFramebuffers = nullptr;
        nvrhi::ITexture *pHdrSource = nullptr;
        nvrhi::ITexture *pOccluderDepth = nullptr;
        nvrhi::ITexture *pBaseReactiveMask = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        const DistortionCamera *pCamera = nullptr;
        const float *pInvView = nullptr;
        const float *pProjection = nullptr;
        const float *pWorldUp = nullptr;
        float cameraNear = 0.0f;
        float cameraFar = 0.0f;
        float currentTime = 0.0f;
        const Primitive *pPrimitives = nullptr;
        uint32_t primitiveCount = 0;
        Settings settings = {};
        WavesInput waves = {};
    };

    RhiDistortionPass();
    ~RhiDistortionPass();

    RhiDistortionPass(const RhiDistortionPass &other) = delete;
    RhiDistortionPass(RhiDistortionPass &&other) noexcept = delete;
    RhiDistortionPass &operator=(const RhiDistortionPass &other) = delete;
    RhiDistortionPass &operator=(RhiDistortionPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    bool WillRender(const RenderInputs &inputs) const;
    void MarkInactive(uint32_t frameIndex, const WavesInput &waves, float currentTime);
    void Render(const RenderInputs &inputs);

    bool WasActive(uint32_t frameIndex) const;
    nvrhi::ITexture *GetReactiveMaskTexture(uint32_t frameIndex) const;

    void ReleaseTargets();

private:
    struct WavesTransition
    {
        bool isCurrentlyActive = false;
        uint32_t transitionType = 0;
        float transitionBeginTime = 0.0f;
        float transitionDuration = 0.0f;
    };

    struct WavesEval
    {
        bool active = false;
        float amplitude = 0.0f;
        float speed = 1.0f;
        float xMultiplier = 1.0f;
        float progress = 0.0f;
    };

    struct Target
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t halfWidth = 0;
        uint32_t halfHeight = 0;
        nvrhi::Format hdrFormat = nvrhi::Format::UNKNOWN;

        uint64_t depthWorldHandle = 0;
        uint64_t surfacePositionHandle = 0;
        nvrhi::TextureHandle depthWorldTexture;
        nvrhi::TextureHandle surfacePositionTexture;

        nvrhi::TextureHandle distortionFieldTexture;
        nvrhi::TextureHandle distortedHdrTexture;
        nvrhi::TextureHandle reactiveMaskTexture;

        nvrhi::BufferHandle paramsBuffer;
        nvrhi::BufferHandle primitivesBuffer;

        nvrhi::BindingSetHandle accumFbSet;
        nvrhi::BindingSetHandle applyFbSet;
        nvrhi::BindingSetHandle accumPassSet;
        nvrhi::BindingSetHandle applyPassSet;

        nvrhi::ITexture *hdrSourcePtr = nullptr;
        uint64_t hdrSourceNative = 0;
        nvrhi::ITexture *occluderDepthPtr = nullptr;
        uint64_t occluderDepthNative = 0;
        nvrhi::ITexture *baseReactivePtr = nullptr;
        uint64_t baseReactiveNative = 0;

        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;
    };

    bool CreateLayouts();
    bool CreatePipelines();

    static WavesEval EvaluateWavesState(const WavesInput &waves, float currentTime, WavesTransition &ioTransition);
    WavesEval EvaluateWaves(const WavesInput &waves, float currentTime);
    uint32_t PackFramePrimitives(const RenderInputs &inputs, GpuDistortionPrimitive *outPacked) const;

    bool ValidateRenderSource(const RenderInputs &inputs);
    bool EnsureTargetSizes(Target &target, uint32_t width, uint32_t height, nvrhi::Format hdrFormat, uint32_t frameIndex);
    bool EnsureTargetBuffers(Target &target, uint32_t frameIndex);
    bool PrepareFramebufferSets(Target &target, const RenderInputs &inputs);
    bool RebuildFramebufferWraps(Target &target, const RenderInputs &inputs);
    void EnsureDummyOccluderDepthInitialized(nvrhi::ICommandList *pCommandList);
    nvrhi::ITexture *ResolveOccluderDepth(nvrhi::ICommandList *pCommandList, nvrhi::ITexture *pRequested);
    nvrhi::ITexture *ResolveBaseReactive(nvrhi::ICommandList *pCommandList, nvrhi::ITexture *pRequested);
    bool EnsureAccumPassSet(Target &target, nvrhi::ITexture *pOccluderDepth, bool occluderChanged);
    bool EnsureApplyPassSet(Target &target, nvrhi::ITexture *pHdrSource, uint64_t hdrNative,
                            nvrhi::ITexture *pOccluderDepth, nvrhi::ITexture *pBaseReactive);
    bool PreparePassSets(Target &target, const RenderInputs &inputs);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);

    void RecordDispatches(const RenderInputs &inputs, Target &target);
    void ReleaseTarget(Target &target);
    void ClearTarget(Target &target);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    std::string shaderFolderPath;
    PrintFunction print;

    nvrhi::ShaderHandle accumShader;
    nvrhi::ShaderHandle applyShader;

    nvrhi::BindingLayoutHandle accumFbLayout;
    nvrhi::BindingLayoutHandle applyFbLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle accumPassLayout;
    nvrhi::BindingLayoutHandle applyPassLayout;

    nvrhi::ComputePipelineHandle accumPipeline;
    nvrhi::ComputePipelineHandle applyPipeline;

    nvrhi::SamplerHandle linearSampler;
    nvrhi::TextureHandle dummyOccluderDepthTexture;
    bool dummyOccluderDepthInitialized = false;
    nvrhi::TextureHandle dummyBaseReactiveTexture;
    bool dummyBaseReactiveInitialized = false;

    WavesTransition wavesTransition;
    Target targets[MAX_FRAMES_IN_FLIGHT];
    bool wasActive[MAX_FRAMES_IN_FLIGHT] = {};

    bool warnedBadSource = false;
    bool warnedMissingFramebuffers = false;
    bool warnedMissingUniform = false;
    bool created = false;
};

} // namespace qray
