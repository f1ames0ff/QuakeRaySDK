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
#include "../Framebuffers.h"
#include "RhiRtPrimaryPass.h"
#include "RhiSubpassTimers.h"

#include <nvrhi/nvrhi.h>

#include <array>
#include <cstdint>
#include <functional>
#include <string>

namespace qray
{

class RhiRtDirectPass;
class RhiRtIndirectPass;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

class RhiIdTech8GiPass
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = qray::MAX_FRAMES_IN_FLIGHT;
    static constexpr uint32_t VERTEX_DATA_BUFFER_COUNT = 7;
    static constexpr uint32_t FB_INPUT_COUNT = 15;
    static constexpr uint32_t MAX_HIZ_MIPS = 7u;
    static constexpr uint32_t MAX_HIZ_BATCH_MIPS = 4u;
    static constexpr uint32_t MAX_SCREEN_RADIANCE_MIPS = 6u;
    static constexpr uint32_t MAX_RADIANCE_BATCH_MIPS = 4u;
    static constexpr uint32_t MAX_WRC_WARMUP_CELLS = 8192u;
    static constexpr uint32_t WRC_WARMUP_CELL_STRIDE = 32u;

    struct CreateDesc
    {
        nvrhi::IDevice *device = nullptr;
        rhi::RhiFrameContext *frameContext = nullptr;
        rhi::RhiTextureTable *textureTable = nullptr;
        const RhiRtPrimaryPass *primaryPass = nullptr;
        const RhiRtDirectPass *directPass = nullptr;
        RhiRtIndirectPass *indirectPass = nullptr;
        const char *shaderFolderPath = nullptr;
        PrintFunction print;
    };

    struct RenderInputs
    {
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::IBuffer *uniformBuffer = nullptr;
        RhiRtPrimaryPass::VertexData vertexData;
        const Framebuffers *framebuffers = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        bool finalGatherEnabled = false;
        uint32_t finalGatherQuality = 0;
        bool ssdoEnabled = false;
    };

    RhiIdTech8GiPass();
    ~RhiIdTech8GiPass();

    RhiIdTech8GiPass(const RhiIdTech8GiPass &) = delete;
    RhiIdTech8GiPass &operator=(const RhiIdTech8GiPass &) = delete;

    bool Create(const CreateDesc &desc);
    void Destroy();
    void ReleaseTargets();
    void InvalidateHistory();

    bool IsCreated() const { return created; }

    nvrhi::BindingLayoutHandle GetComposeBindingLayout() const { return composeBindingLayout; }
    nvrhi::BindingSetHandle GetComposeBindingSet(uint32_t frameIndex) const;
    nvrhi::ITexture *GetCurrentDiffuseTexture(uint32_t frameIndex) const;
    nvrhi::ITexture *GetCurrentSsdoTexture(uint32_t frameIndex) const;
    void EnsureComposeReady(nvrhi::ICommandList *pCommandList,
                            uint32_t frameIndex,
                            bool finalGatherEnabled,
                            bool ssdoEnabled);

    void SetSubpassTimerSink(const rhi::SubpassTimerSink &sink) { subpassTimers = sink; }
    bool PrepareForAsyncSsdo(nvrhi::ICommandList *pGraphicsCmd, uint32_t frameIndex, const RenderInputs &inputs);
    void DispatchSsdoAsync(nvrhi::ICommandList *pComputeCmd, uint32_t frameIndex, const RenderInputs &inputs,
                           const rhi::SubpassTimerSink &asyncTimers);
    void RestoreAfterAsyncSsdo(nvrhi::ICommandList *pGraphicsCmd, uint32_t frameIndex);
    void DispatchSsdo(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs);
    void DispatchFinalGatherAndUpscale(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs);
    void Render(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs);
    bool BeginParallelFrame(nvrhi::ICommandList *pSetupCmd, uint32_t frameIndex, const RenderInputs &inputs);

    void CaptureScreenRadiance(nvrhi::ICommandList *pCommandList,
                               nvrhi::ITexture *pBloomInputTexture,
                               uint32_t width,
                               uint32_t height);
    nvrhi::ITexture *PrepareScreenRadianceMip0Target(uint32_t width, uint32_t height);
    void FinalizeScreenRadianceMip0Capture(nvrhi::ICommandList *pCommandList,
                                           uint32_t width,
                                           uint32_t height);

private:
    struct ComposeSetCache
    {
        nvrhi::ITexture *diffuse = nullptr;
        nvrhi::ITexture *specular = nullptr;
        nvrhi::ITexture *ssdo = nullptr;
        nvrhi::BindingSetHandle set;
    };

    struct FrameTarget
    {
        uint64_t fbHandles[FB_INPUT_COUNT] = {};
        nvrhi::TextureHandle fbTextures[FB_INPUT_COUNT];
        uint32_t width = 0;
        uint32_t height = 0;

        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::BindingSetHandle tlasSet;

        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;

        nvrhi::IBuffer *vertexBuffers[VERTEX_DATA_BUFFER_COUNT] = {};
        nvrhi::BindingSetHandle vertexDataSet;

        nvrhi::ITexture *boundScreenPrev = nullptr;
        nvrhi::BindingSetHandle finalGatherSet;
    };

    struct SpecularDispatchParams
    {
        uint32_t fgStep = 2u;
        uint32_t curSlot = 0u;
        bool resetHistory = false;
        nvrhi::ITexture *pScreenPrev = nullptr;
        bool screenPrevValid = false;
    };

    nvrhi::TextureHandle CreateOwnedTexture(uint32_t width,
                                            uint32_t height,
                                            uint32_t mipLevels,
                                            nvrhi::Format format,
                                            const char *debugName) const;
    nvrhi::BindingLayoutHandle CreateSrvUavLayout(uint32_t srvCount,
                                                  uint32_t uavStart,
                                                  uint32_t uavCount) const;
    bool ValidateCreateDependencies() const;
    bool ValidateSsdoInputs(uint32_t frameIndex, const RenderInputs &inputs);
    bool ValidateFinalGatherInputs(uint32_t frameIndex, const RenderInputs &inputs);
    bool ValidateParallelFrameInputs(uint32_t frameIndex, const RenderInputs &inputs);
    bool PrepareParallelFinalGatherSets(uint32_t frameIndex, FrameTarget &target, const RenderInputs &inputs);
    void UpdateFgEnableTransition(bool finalGatherEnabled);
    void UpdateSsdoEnableTransition(bool ssdoEnabled);
    bool CreateLayouts();
    bool CreateSpecularLayouts();
    bool CreateFallbackTextures();
    bool LoadAndCreatePipelines();
    bool CreateGiPipeline();
    bool CreateWrcWarmupResources();
    bool CreateWrcWarmupPipelines();
    bool CreateDenoiseAndUpscalePipelines();
    bool CreateSpecularPipelines();
    bool CreateSsdoPipelines();
    bool EnsureScreenHistoryTargets(uint32_t width, uint32_t height);
    bool EnsureRenderTargets(uint32_t width, uint32_t height, uint32_t fgStep, bool needFg, bool needSsdo);
    bool EnsureSsdoTargets(uint32_t width, uint32_t height);
    bool EnsureFgTargets(uint32_t width, uint32_t height, uint32_t fgW, uint32_t fgH);
    bool EnsureSpecularTargets(uint32_t width, uint32_t height, uint32_t fgW, uint32_t fgH);
    bool EnsureFramebufferWraps(FrameTarget &target, uint32_t frameIndex, const RenderInputs &inputs);
    bool PrepareUniformSet(FrameTarget &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareSharedSets(FrameTarget &target, const RenderInputs &inputs);
    bool EnsureFinalGatherSet(FrameTarget &target, nvrhi::ITexture *pScreenPrev);
    bool EnsureDenoiseSets(uint32_t frameIndex, const FrameTarget &target);
    void DispatchSeparableDenoisePair(nvrhi::ICommandList *pCommandList,
                                      uint32_t frameIndex,
                                      const FrameTarget &target,
                                      nvrhi::IBindingSet *setH,
                                      const uint32_t fgDims[2],
                                      uint32_t stride);
    bool EnsureUpscaleSet(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot, bool ssdoEnabled);
    bool EnsureHiZSets(uint32_t frameIndex, const FrameTarget &target);
    bool EnsureScreenRadianceMipSets(uint32_t slot);
    bool EnsureIndSpecSet(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot, nvrhi::ITexture *pScreenPrev);
    bool EnsureSpecUpscaleSet(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot);
    bool EnsureSsdoSets(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot);
    void BarrierWrcWarmupBuffers(nvrhi::ICommandList *pCommandList);
    void DispatchWrcWarmup(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, FrameTarget &target);
    void DispatchFinalGather(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                             FrameTarget &target, uint32_t width, uint32_t height, uint32_t fgStep);
    void DispatchGiDenoiseAndUpscale(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                     FrameTarget &target, uint32_t fgStep, uint32_t curSlot,
                                     bool ssdoEnabled, bool resetHistory);
    void DispatchHiZMips(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const FrameTarget &target);
    void DispatchScreenRadianceMips(nvrhi::ICommandList *pCommandList, uint32_t slot, uint32_t width, uint32_t height);
    void DispatchHiZAndSpecular(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                FrameTarget &target, const SpecularDispatchParams &params);
    void DispatchSsdoPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                            FrameTarget &target, uint32_t width, uint32_t height,
                            const rhi::SubpassTimerSink &timers);
    void InvalidateFgSets();
    void InvalidateScreenRadianceMipSets();
    void InvalidateSpecularSets();
    void RefreshComposeSets(uint32_t frameIndex, bool finalGatherEnabled, bool ssdoEnabled);
    void RetireBindingSet(nvrhi::BindingSetHandle &set);
    void RetireTexture(nvrhi::TextureHandle &tex);
    void RetireBuffer(nvrhi::BufferHandle &buf);
    void RetireFgTextures();
    void RetireSpecularTextures();
    void RetireAndClearOwnedTextures();
    void ClearPendingTextures(nvrhi::ICommandList *pCommandList);
    void ClearPendingSpecularTargets(nvrhi::ICommandList *pCommandList);
    void DestroySpecularResources();

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    const RhiRtPrimaryPass *primaryPass = nullptr;
    const RhiRtDirectPass *directPass = nullptr;
    RhiRtIndirectPass *indirectPass = nullptr;
    rhi::SubpassTimerSink subpassTimers;
    PrintFunction print;
    std::string shaderFolderPath;
    bool created = false;
    bool fallbackClearPending = false;
    bool fgTexturesClearPending = false;
    bool ssdoTexturesClearPending = false;
    bool warnedMissingSet = false;

    std::array<FrameTarget, MAX_FRAMES_IN_FLIGHT> targets;

    nvrhi::BindingLayoutHandle finalGatherLayout;
    nvrhi::BindingLayoutHandle denoiseLayout;
    nvrhi::BindingLayoutHandle upscaleLayout;
    nvrhi::BindingLayoutHandle hiZBuildLayout;
    nvrhi::BindingLayoutHandle hiZPushLayout;
    nvrhi::BindingLayoutHandle screenRadianceMipLayout;
    nvrhi::BindingLayoutHandle indSpecLayout;
    nvrhi::BindingLayoutHandle specUpscaleLayout;
    nvrhi::BindingLayoutHandle pushConstantLayout;
    nvrhi::BindingLayoutHandle wrcWarmupPrepLayout;
    nvrhi::BindingLayoutHandle wrcWarmupShadeLayout;
    nvrhi::BindingLayoutHandle ssdoTraceLayout;
    nvrhi::BindingLayoutHandle ssdoDenoiseLayout;
    nvrhi::BindingLayoutHandle composeBindingLayout;

    nvrhi::ShaderHandle finalGatherShader;
    nvrhi::ShaderHandle wrcWarmupPrepShader;
    nvrhi::ShaderHandle wrcWarmupShadeShader;
    nvrhi::ShaderHandle giDenoiseShader;
    nvrhi::ShaderHandle giUpscaleShader;
    nvrhi::ShaderHandle hiZBuildShader;
    nvrhi::ShaderHandle screenRadianceMipShader;
    nvrhi::ShaderHandle indSpecShader;
    nvrhi::ShaderHandle specUpscaleShader;
    nvrhi::ShaderHandle ssdoTraceShader;
    nvrhi::ShaderHandle ssdoDenoiseShader;

    nvrhi::ComputePipelineHandle finalGatherPipeline;
    nvrhi::ComputePipelineHandle wrcWarmupPrepPipeline;
    nvrhi::ComputePipelineHandle wrcWarmupShadePipeline;
    nvrhi::ComputePipelineHandle giDenoisePipeline;
    nvrhi::ComputePipelineHandle giUpscalePipeline;
    nvrhi::ComputePipelineHandle hiZBuildPipeline;
    nvrhi::ComputePipelineHandle screenRadianceMipPipeline;
    nvrhi::ComputePipelineHandle indSpecPipeline;
    nvrhi::ComputePipelineHandle specUpscalePipeline;
    nvrhi::ComputePipelineHandle ssdoTracePipeline;
    nvrhi::ComputePipelineHandle ssdoDenoisePipeline;

    nvrhi::BufferHandle wrcWarmupCells;
    nvrhi::BufferHandle wrcWarmupIndirectArgs;
    nvrhi::BufferHandle wrcWarmupDispatchArgsBuf;
    nvrhi::BindingSetHandle wrcWarmupPrepSet;
    nvrhi::BindingSetHandle wrcWarmupShadeSet;

    nvrhi::TextureHandle fallbackBlackTex;
    nvrhi::TextureHandle fallbackBlackUIntTex;
    nvrhi::TextureHandle fallbackHiZTex;
    nvrhi::TextureHandle dummyHiZUavTex;
    nvrhi::TextureHandle dummyRadianceUavTex;
    nvrhi::TextureHandle fallbackSsdoTex;
    nvrhi::TextureHandle fallbackZeroRgTex;
    nvrhi::SamplerHandle ssdoLinearSampler;
    nvrhi::SamplerHandle screenRadianceLinearSampler;

    nvrhi::TextureHandle screenRadianceHistory[2];
    nvrhi::TextureHandle hiZDepth;
    nvrhi::TextureHandle specRawTex;
    nvrhi::TextureHandle fgDiffuseShR;
    nvrhi::TextureHandle fgDiffuseShG;
    nvrhi::TextureHandle fgDiffuseShB;
    nvrhi::TextureHandle fgDiffuseMeta;
    nvrhi::TextureHandle fgDiffuseShRH;
    nvrhi::TextureHandle fgDiffuseShGH;
    nvrhi::TextureHandle fgDiffuseShBH;
    nvrhi::TextureHandle fgDiffuseMetaH;
    nvrhi::TextureHandle fgDiffuseShRDenoised;
    nvrhi::TextureHandle fgDiffuseShGDenoised;
    nvrhi::TextureHandle fgDiffuseShBDenoised;
    nvrhi::TextureHandle fgDiffuseMetaDenoised;

    nvrhi::TextureHandle giUpscaledDiffuse[2];
    nvrhi::TextureHandle giUpscaledSpecular[2];
    nvrhi::TextureHandle giPrevMoments[2];
    nvrhi::TextureHandle specPrevMoments[2];

    nvrhi::TextureHandle ssdoRaw;
    nvrhi::TextureHandle ssdoHistory[2];
    nvrhi::TextureHandle ssdoMeta[2];

    uint32_t targetRenderW = 0;
    uint32_t targetRenderH = 0;
    uint32_t targetFgW = 0;
    uint32_t targetFgH = 0;
    uint32_t hiZMipCount = 0;
    uint32_t screenHistMipCount = 0;
    uint32_t screenHistW = 0;
    uint32_t screenHistH = 0;
    bool hasFgTargets = false;
    bool hasSpecularTargets = false;
    bool specularTexturesClearPending = false;
    bool hasSsdoTargets = false;

    uint64_t screenCaptureCount = 0;
    uint32_t giTemporalSeq = 0;
    uint32_t ssdoTemporalSeq = 0;
    bool fgHistoryResetPending = true;
    bool ssdoHistoryResetPending = true;
    bool prevFinalGatherEnabled = false;
    bool prevSsdoEnabled = false;

    nvrhi::BindingSetHandle denoiseSetH[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle denoiseSetH2[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle denoiseSetV[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle upscaleSet[MAX_FRAMES_IN_FLIGHT][2];
    nvrhi::ITexture *upscaleSsdoKey[MAX_FRAMES_IN_FLIGHT][2] = {};
    std::array<std::array<nvrhi::BindingSetHandle, MAX_HIZ_MIPS>, MAX_FRAMES_IN_FLIGHT> hiZBuildSets;
    std::array<std::array<nvrhi::BindingSetHandle, MAX_SCREEN_RADIANCE_MIPS>, 2> screenRadianceMipSets;
    nvrhi::BindingSetHandle indSpecSets[MAX_FRAMES_IN_FLIGHT][2];
    nvrhi::ITexture *indSpecScreenPrevKey[MAX_FRAMES_IN_FLIGHT][2] = {};
    nvrhi::BindingSetHandle specUpscaleSets[MAX_FRAMES_IN_FLIGHT][2];
    nvrhi::BindingSetHandle ssdoTraceSet[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle ssdoDenoiseSet[MAX_FRAMES_IN_FLIGHT][2];
    ComposeSetCache composeCache[MAX_FRAMES_IN_FLIGHT];
};

} // namespace qray
