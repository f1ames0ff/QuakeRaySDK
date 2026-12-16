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

#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include <nvrhi/vulkan.h>

#include "../Common.h"
#include "../UserFunction.h"
#include "RhiSubpassTimers.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
}

// The post-upscale effect chain of the traced frame:
//   1. `effectColorTint`     EfColorTint.comp.spv      (bilinear SRV + clamp sampler -> UAV)
//   2. `effectInverseBW`     EfInverseBW.comp.spv      (UAV + sampled ALBEDO)
//   3. `effectHueShift`      EfHueShift.comp.spv       (UAV + sampled ALBEDO)
//   4. `effectDistortedSides` EfDistortedSides.comp.spv (bilinear SRV + clamp sampler -> UAV)
//   5. `effectRadialBlur`    EfRadialBlur.comp.spv     (bilinear SRV + clamp sampler -> UAV)
//   6. `effectPostFinish`    CmPostFinish.comp.spv     (fused CAS, color grading, vignette, feedback, grain)
//   7. `effectWaterDrops`    EfWaterDrops.comp.spv     (procedural screen water droplets lens refraction -> UAV)
//      [the frame then draws the 2D UI overlay]
//   8. `effectWipe`          EfWipe.comp.spv           (post-UI wipe when wipeIsUsed)
//
// Effects ping-pong between framebuffer images 29 (UPSCALED_PING) and 30 (UPSCALED_PONG).
// Bilinear effects sample the source image through its sampled binding (164/165) with the linear
// clamp sampler at raw binding 504 while writing the destination role as a storage image; per-role
// binding sets with 1x1 dummies keep each active image strictly in SRV or UAV, and both images
// are restored to UnorderedAccess (VK_IMAGE_LAYOUT_GENERAL) before returning.
class RhiPostEffectPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    struct RenderInputs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        uint32_t frameIndex = 0;
        const Framebuffers *pFramebuffers = nullptr;
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
        float currentTime = 0.0f;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        QrDrawFramePostEffectsParams params = {};
        QrRenderSharpenTechnique sharpenTechnique = QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        uint32_t cameraMediaType = 0u;
        rhi::SubpassTimerSink timerSink = {};
        bool allowPongOutput = false;
    };

    RhiPostEffectPass();
    ~RhiPostEffectPass();

    RhiPostEffectPass(const RhiPostEffectPass &other) = delete;
    RhiPostEffectPass(RhiPostEffectPass &&other) noexcept = delete;
    RhiPostEffectPass &operator=(const RhiPostEffectPass &other) = delete;
    RhiPostEffectPass &operator=(RhiPostEffectPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                const char *pShaderFolderPath,
                bool wipeIsUsed,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    void Render(const RenderInputs &inputs);

    void Render(nvrhi::ICommandList *pCommandList,
                uint32_t frameIndex,
                const Framebuffers *pFramebuffers,
                uint32_t renderWidth,
                uint32_t renderHeight,
                uint32_t upscaledWidth,
                uint32_t upscaledHeight,
                float currentTime,
                nvrhi::IBuffer *pUniformBuffer,
                const QrDrawFramePostEffectsParams &params);

    void RenderPostUi(nvrhi::ICommandList *pCommandList,
                      uint32_t frameIndex,
                      const Framebuffers *pFramebuffers,
                      uint32_t renderWidth,
                      uint32_t renderHeight,
                      uint32_t upscaledWidth,
                      uint32_t upscaledHeight,
                      float currentTime,
                      nvrhi::IBuffer *pUniformBuffer,
                      const QrDrawFramePostEffectsParams &params,
                      uint32_t frameId);

    void ReleaseTargets();

    void ResetLastOutput(uint32_t frameIndex);
    nvrhi::ITexture *GetLastOutputTexture(uint32_t frameIndex) const;

private:
    enum EffectId : uint32_t
    {
        EFFECT_COLOR_TINT = 0,
        EFFECT_INVERSE_BW,
        EFFECT_HUE_SHIFT,
        EFFECT_DISTORTED_SIDES,
        EFFECT_RADIAL_BLUR,
        EFFECT_POST_FINISH,
        EFFECT_UNDERWATER,
        EFFECT_WATER_DROPS,
        EFFECT_WIPE,
        EFFECT_COUNT,
    };

    enum ImageSlot : uint32_t
    {
        IMAGE_PING = 0,      // 29 UPSCALED_PING  - the upscaler's output, the present's source
        IMAGE_PONG,          // 30 UPSCALED_PONG  - the ping-pong partner and the FSR output
        IMAGE_ALBEDO,        // 0  ALBEDO         - the sampled read of inverseBW/hueShift
        IMAGE_WIPE_SOURCE,   // 72                - the wipe's capture source (only while wipeIsUsed)
        IMAGE_DEPTH_WORLD,   // 9  DEPTH_WORLD    - underwater blur & particle occlusion
        IMAGE_SURFACE_POSITION, // 19 SURFACE_POSITION - first-person weapon mask
        IMAGE_THROUGHPUT,    // 26 THROUGHPUT     - refracted segment media decode
        IMAGE_Q2_GOD_RAYS_THROUGHPUT_DIST, // 89      - refracted exit distance / segment length
        IMAGE_Q2_VIEW_DEPTH, // 81 Q2_VIEW_DEPTH  - primary vs refracted path selection
        IMAGE_GOD_RAYS_FILTERED, // 64 GOD_RAYS_FILTERED - local god-rays particle lighting
        IMAGE_COUNT,
    };

    static constexpr uint32_t UNDERWATER_SRV_COUNT = 6;
    static constexpr uint32_t UNDERWATER_SRV_SLOTS[UNDERWATER_SRV_COUNT] =
    {
        IMAGE_DEPTH_WORLD,
        IMAGE_SURFACE_POSITION,
        IMAGE_THROUGHPUT,
        IMAGE_Q2_GOD_RAYS_THROUGHPUT_DIST,
        IMAGE_Q2_VIEW_DEPTH,
        IMAGE_GOD_RAYS_FILTERED,
    };

    struct Transition
    {
        bool isCurrentlyActive = false;
        uint32_t transitionType = 0; // 0 - in, 1 - out
        float transitionBeginTime = 0.0f;
        float transitionDuration = 0.0f;
    };

    struct Effect
    {
        nvrhi::ShaderHandle shader;
        nvrhi::ShaderHandle specializedShaders[2];
        nvrhi::ComputePipelineHandle pipelines[2];
        Transition transition;
    };

    struct Target
    {
        uint64_t imageHandles[IMAGE_COUNT] = {};
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
        nvrhi::TextureHandle textures[IMAGE_COUNT];

        nvrhi::BindingSetHandle simpleSet;
        nvrhi::BindingSetHandle bilinearPingSet;
        nvrhi::BindingSetHandle bilinearPongSet;
        nvrhi::BindingSetHandle underwaterPingSet;
        nvrhi::BindingSetHandle underwaterPongSet;
        nvrhi::BindingSetHandle albedoSet;
        nvrhi::BindingSetHandle wipeSet;

        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;
    };

    struct TransitionInput
    {
        bool present = false;
        bool isActive = false;
        float durationIn = 0.0f;
        float durationOut = 0.0f;
    };

    struct TransitionOutput
    {
        uint32_t transitionType = 0;
        float transitionBeginTime = 0.0f;
        float transitionDuration = 0.0f;
    };

    struct PostFinishParams
    {
        float casAndVignette[4];
        float vignetteAndGrain[4];
        float feedback0[4];
        float pickupColor[4];
        float gradeBasic[4];
        float gradeSat[4];
        float gradeLift[4];
        float gradeGamma[4];
        float gradeGain[4];
    };
    static_assert(sizeof(PostFinishParams) == 144);

    struct DispatchArgs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        Target *pTarget = nullptr;
        uint32_t frameIndex = 0;
        EffectId effect = EFFECT_COUNT;
        bool sourceIsPing = true;
        const void *pPushConstant = nullptr;
        uint32_t pushConstantSize = 0;
        uint32_t groupsX = 0;
        uint32_t groupsY = 0;
    };

    struct WipeArgs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        Target *pTarget = nullptr;
        uint32_t frameIndex = 0;
        const QrPostEffectWipe *pParams = nullptr;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
        float currentTime = 0.0f;
        uint32_t currentFrameId = 0;
        bool sourceIsPing = true;
    };

    struct RenderState
    {
        const RenderInputs &inputs;
        Target *pTarget = nullptr;
        bool prepareAttempted = false;
        bool sourceIsPing = true;
        bool albedoSampled = false;
        bool bilinearSampled = false;
        bool underwaterSampled = false;
        uint32_t groupsX = 0;
        uint32_t groupsY = 0;
    };

    struct FrameImageInfo
    {
        uint64_t handles[IMAGE_COUNT] = {};
        uint64_t views[IMAGE_COUNT] = {};
        VkFormat formats[IMAGE_COUNT] = {};
        VkExtent2D extents[IMAGE_COUNT] = {};
    };

    struct TargetResolution
    {
        uint32_t renderWidth = 0;
        uint32_t renderHeight = 0;
        uint32_t upscaledWidth = 0;
        uint32_t upscaledHeight = 0;
    };

    template <typename TParams>
    static TransitionInput MakeTransitionInput(const TParams *pParams, bool extraEnabled = true)
    {
        if (pParams == nullptr || !extraEnabled)
        {
            return {};
        }
        return {
            true,
            static_cast<bool>(pParams->isActive),
            pParams->transitionDurationIn,
            pParams->transitionDurationOut,
        };
    }

    bool CreateBindingLayouts();
    bool CreateBilinearResources();
    bool CreatePerFrameUniformResources(size_t byteSize, const char *debugPrefix,
                                        nvrhi::BufferHandle *outBuffers,
                                        nvrhi::BindingSetHandle *outSets);
    bool CreateWipePipeline();
    bool CreateEffectPipelines();
    bool LoadShader(const char *pFileName, nvrhi::ShaderHandle &result);

    bool TryPrepareTransition(EffectId effect,
                              float currentTime,
                              const TransitionInput &input,
                              TransitionOutput &outTransition);

    Target *PrepareFrame(uint32_t frameIndex,
                         const Framebuffers *pFramebuffers,
                         uint32_t renderWidth,
                         uint32_t renderHeight,
                         uint32_t upscaledWidth,
                         uint32_t upscaledHeight,
                         nvrhi::IBuffer *pUniformBuffer);

    bool FetchAndValidateFramebuffers(uint32_t frameIndex,
                                      const Framebuffers *pFramebuffers,
                                      const TargetResolution &resolution,
                                      FrameImageInfo &outInfo);
    bool UpdateTargetImages(Target &target,
                            uint32_t frameIndex,
                            const TargetResolution &resolution,
                            const FrameImageInfo &info);

    bool PrepareFramebufferSets(Target &target);
    bool PrepareBilinearFramebufferSets(Target &target);
    bool PrepareUnderwaterFramebufferSets(Target &target);
    static void AddUnderwaterFramebufferSrvs(nvrhi::BindingSetDesc &setDesc, const nvrhi::TextureHandle *textures);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);

    bool SetupSimple(EffectId effect, float currentTime, bool isActive,
                     float transitionDurationIn, float transitionDurationOut);
    void SetupNull(EffectId effect);

    bool EnsureTargetReady(RenderState &state);
    bool DispatchReadyEffect(RenderState &state, EffectId effect, const void *pPush, uint32_t pushSize);
    void RecordColorTint(RenderState &state);
    void RecordBaseTransition(RenderState &state, EffectId effect, const TransitionInput &input,
                              bool marksAlbedo, bool marksBilinear);
    void RecordPostFinish(RenderState &state);
    void RecordUnderwater(RenderState &state);
    void RecordWaterDrops(RenderState &state);
    void FinalizeRenderStates(const RenderState &state) const;

    static bool BuildPostFinishParams(const QrDrawFramePostEffectsParams &params,
                                      QrRenderSharpenTechnique sharpenTechnique,
                                      PostFinishParams &outParams);

    static nvrhi::IBindingSet *SelectFramebufferBindingSet(const Target &target,
                                                           EffectId effect,
                                                           bool sourceIsPing);

    bool BindEffectResources(const DispatchArgs &args, nvrhi::ComputeState &computeState) const;
    bool DispatchEffect(const DispatchArgs &args) const;
    bool RecordWipe(const WipeArgs &args);

    void AnnounceImage(nvrhi::ICommandList *pCommandList, Target &target, ImageSlot image) const;
    void CopyPongToPing(nvrhi::ICommandList *pCommandList, Target &target) const;

    void ReleaseFramebufferSets(Target &target);
    void ReleaseTarget(Target &target);

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    rhi::RhiFrameContext *frameContext = nullptr;

    bool wipeIsUsed = false;
    bool wipeAvailable = false;
    bool dummyTexturesCleared = false;

    Effect effects[EFFECT_COUNT];

    nvrhi::BindingLayoutHandle simpleFramebufferLayout;
    nvrhi::BindingLayoutHandle bilinearFramebufferLayout;
    nvrhi::BindingLayoutHandle underwaterFramebufferLayout;
    nvrhi::BindingLayoutHandle albedoFramebufferLayout;
    nvrhi::BindingLayoutHandle wipeFramebufferLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle postFinishParamsLayout;
    nvrhi::BindingLayoutHandle pushConstantLayout;

    nvrhi::SamplerHandle linearSampler;
    nvrhi::TextureHandle dummyUavTexture;
    nvrhi::TextureHandle dummySrvTexture;

    nvrhi::BufferHandle postFinishUniforms[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle postFinishSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle underwaterUniforms[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle underwaterSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle waterDropsUniforms[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle waterDropsSets[MAX_FRAMES_IN_FLIGHT];

    struct WipePush
    {
        uint32_t stripWidthInPixels = 0;
        uint32_t startFrameId = 0;
        float beginTime = 0.0f;
        float endTime = 0.0f;
    } wipePush;
    static_assert(sizeof(WipePush) == 16);
    static_assert(offsetof(WipePush, stripWidthInPixels) == 0);
    static_assert(offsetof(WipePush, startFrameId) == 4);
    static_assert(offsetof(WipePush, beginTime) == 8);
    static_assert(offsetof(WipePush, endTime) == 12);

    Target targets[MAX_FRAMES_IN_FLIGHT];
    bool lastOutputIsPong[MAX_FRAMES_IN_FLIGHT] = {};

    bool warnedMissingFramebuffers = false;
    bool warnedMissingUniform = false;
    bool warnedUnexpectedSize = false;
    bool warnedFailedSet = false;
    bool warnedMissingAlbedo = false;
    bool warnedMissingUnderwater = false;
    bool warnedMissingWipe = false;
    bool warnedWipeCapture = false;

    bool created = false;
};

}
