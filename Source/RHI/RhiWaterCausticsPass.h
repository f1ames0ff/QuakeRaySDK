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
#include "../LiquidWaveMesh.h"
#include "RhiLiquidWaveBinding.h"
#include "RhiRtPrimaryPass.h"
#include "qray/qray.h"

#include <nvrhi/nvrhi.h>
#include <vulkan/vulkan.h>

#include <array>
#include <cstdint>
#include <functional>
#include <vector>

namespace qray
{

class Framebuffers;
class RhiLiquidWavePass;
class RhiRtDirectPass;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

static constexpr uint32_t WATER_CAUSTICS_MAX_POOLS = 64u;
static constexpr uint32_t WATER_CAUSTICS_MEDIUM_WATER = 1u;
static constexpr uint32_t WATER_CAUSTICS_MEDIUM_ACID = 2u;

struct WaterCausticsHalfGrid
{
    uint32_t fullWidth = 0u;
    uint32_t fullHeight = 0u;
    uint32_t sep = 0u;
    uint32_t halfSep = 0u;
    uint32_t halfWidth = 0u;
    uint32_t halfHeight = 0u;
};

// Computes parity-isolated half-resolution dimensions for a checkerboarded render target.
WaterCausticsHalfGrid ComputeWaterCausticsHalfGrid(uint32_t fullWidth, uint32_t fullHeight);

// GPU pool record matching `ShWaterCausticsPool` in `WaterCaustics.hlsli`.
struct alignas(16) ShWaterCausticsPool
{
    float minMaxXY[4] = {};     // minX, minY, maxX, maxY in LiquidWave basis
    float planeAndMeta[4] = {}; // planeHeight, medium (1=water, 2=acid), area, pad
};
static_assert(sizeof(ShWaterCausticsPool) == 32u, "ShWaterCausticsPool must be 32 bytes");

// Constant buffer payload matching `WaterCausticsParams_BT` in `WaterCaustics.hlsli`.
struct alignas(16) WaterCausticsParams
{
    float worldUpAndTime[4] = { 0.0f, 0.0f, 1.0f, 0.0f };
    float axisXAndIntensity[4] = { 1.0f, 0.0f, 0.0f, 1.0f };
    float axisYAndReflected[4] = { 0.0f, 1.0f, 0.0f, 1.0f };
    float tuning[4] = { 1.0f, 1.0f, 12.0f, 1.0f };
    uint32_t countsAndSize[4] = {};  // poolCount, fullWidth, fullHeight, 0
    uint32_t halfAndSepSize[4] = {}; // halfWidth, halfHeight, halfSep, sep
};
static_assert(sizeof(WaterCausticsParams) == 96u, "WaterCausticsParams must be 96 bytes");

// Resolved per-frame settings consumed by `RhiWaterCausticsPass`.
struct WaterCausticsSettings
{
    bool enabled = true;
    float intensity = 1.0f;
    float reflectedIntensity = 1.0f;
    float scale = 1.0f;
    float dispersion = 1.0f;
    float maxDistance = 12.0f;
    float timeSec = 0.0f;
    float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
    float unitScale = 1.0f;

    bool IsActive() const
    {
        return enabled && intensity > 1e-4f;
    }
};

// Resolves SDK defaults and explicit `QrDrawFrameReflectRefractParams` overrides.
WaterCausticsSettings ResolveWaterCausticsSettings(const QrDrawFrameReflectRefractParams *pReflectRefract,
                                                   float timeSec,
                                                   const float sceneUp[3],
                                                   float unitScale = 1.0f);

// Merges coplanar adjacent liquid pools of the same medium and returns up to `maxPools` layers ordered by area.
std::vector<ShWaterCausticsPool> BuildWaterCausticsPools(const LiquidWaveBuildResult *pWaveBuild,
                                                         uint32_t maxPools = WATER_CAUSTICS_MAX_POOLS);

// Evaluates physically-grounded hybrid wave-normal optical caustics at half checkerboard resolution
// and bilaterally upsamples parity-isolated fields into full checkerboard RGBA16F (`rgb` = additive
// reflected/refracted caustic irradiance, `a` = underwater direct-diffuse modulation) for compose.
class RhiWaterCausticsPass
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_FRAMES_IN_FLIGHT = qray::MAX_FRAMES_IN_FLIGHT;
    static constexpr uint32_t FB_INPUT_COUNT = 5u;
    static constexpr uint32_t VERTEX_DATA_BUFFER_COUNT = 7u;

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
        RhiRtPrimaryPass::VertexData vertexData;
        const Framebuffers *framebuffers = nullptr;
        const LiquidWaveBuildResult *pWaveBuild = nullptr;
        uint64_t staticGeneration = 0u;
        RhiLiquidWavePass *pLiquidWavePass = nullptr;
        WaterCausticsSettings settings;
        const float *viewProj = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;
    };

    RhiWaterCausticsPass();
    ~RhiWaterCausticsPass();

    RhiWaterCausticsPass(const RhiWaterCausticsPass &) = delete;
    RhiWaterCausticsPass &operator=(const RhiWaterCausticsPass &) = delete;

    bool Create(const CreateDesc &desc);
    void Destroy();
    void ReleaseTargets();

    bool IsCreated() const { return created; }

    // Marks the slot inactive for compose (binding the 1x1 black fallback) and runs 0 dispatches.
    void SkipFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);

    // Evaluates half-res optical caustics + parity-isolated bilateral upsample when active and pools exist.
    void Render(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs);

    nvrhi::BindingLayoutHandle GetComposeBindingLayout() const { return composeLayout; }
    nvrhi::BindingSetHandle GetComposeBindingSet(uint32_t frameIndex) const;

private:
    struct FrameTarget
    {
        std::array<nvrhi::TextureHandle, FB_INPUT_COUNT> fbTextures = {};
        std::array<VkImage, FB_INPUT_COUNT> fbImages = {};
        std::array<VkImageView, FB_INPUT_COUNT> fbViews = {};
        VkExtent2D fbExtent = {};

        nvrhi::IBuffer *causticsUniformRef = nullptr;
        nvrhi::IBuffer *causticsPoolRef = nullptr;
        nvrhi::IBuffer *activeTraceTilesRef = nullptr;
        nvrhi::IBuffer *traceArgsRef = nullptr;
        nvrhi::IBuffer *activeUpsampleTilesRef = nullptr;
        nvrhi::IBuffer *upsampleArgsRef = nullptr;
        nvrhi::IBuffer *upsampleSeenRef = nullptr;
        nvrhi::ITexture *causticsHalfRef = nullptr;
        nvrhi::ITexture *causticsOutRef = nullptr;
        std::array<nvrhi::ITexture *, 2u> tileMaskRefs = {};
        std::array<nvrhi::BindingSetHandle, 2u> classifySets = {};
        std::array<nvrhi::BindingSetHandle, 2u> causticsSets = {};
        std::array<nvrhi::BindingSetHandle, 2u> upsampleSets = {};

        nvrhi::rt::IAccelStruct *topLevelRef = nullptr;
        nvrhi::BindingSetHandle tlasSet;

        nvrhi::IBuffer *uniformBufferRef = nullptr;
        nvrhi::BindingSetHandle uniformSet;

        std::array<nvrhi::IBuffer *, VERTEX_DATA_BUFFER_COUNT> vertexBuffers = {};
        nvrhi::BindingSetHandle vertexDataSet;

        uint32_t width = 0u;
        uint32_t height = 0u;
    };

    bool ValidateCreateDesc(const CreateDesc &desc) const;
    bool CreateShaderAndLayouts(const char *shaderFolderPath);
    bool CreatePipelines();
    bool CreatePersistentResources();
    bool EnsureRenderTargets(uint32_t width, uint32_t height);
    void RetireFrameTexturesAndSets();
    void ClearPendingResources(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);
    struct CausticsFbCapture
    {
        std::array<VkImage, FB_INPUT_COUNT> images = {};
        std::array<VkImageView, FB_INPUT_COUNT> views = {};
        std::array<VkFormat, FB_INPUT_COUNT> formats = {};
        VkExtent2D extent = {};
        bool changed = false;
    };
    bool CollectCausticsFramebufferChanges(const FrameTarget &target,
                                           uint32_t frameIndex,
                                           const RenderInputs &inputs,
                                           CausticsFbCapture &outCapture) const;
    void RetireFramebufferResources(FrameTarget &target);
    bool WrapCausticsFramebufferImages(FrameTarget &target, const CausticsFbCapture &capture);
    bool EnsureFramebufferWraps(FrameTarget &target, uint32_t frameIndex, const RenderInputs &inputs);
    bool EnsureTlasSet(FrameTarget &target, nvrhi::rt::IAccelStruct *topLevel);
    bool EnsureUniformSet(FrameTarget &target, nvrhi::IBuffer *uniformBuffer);
    bool EnsureVertexDataSet(FrameTarget &target,
                             const std::array<nvrhi::IBuffer *, VERTEX_DATA_BUFFER_COUNT> &vBuffers);
    bool PrepareSharedSets(FrameTarget &target, const RenderInputs &inputs);
    bool PrepareRenderBindings(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               const RenderInputs &inputs,
                               nvrhi::BindingSetHandle &outLightSet,
                               uint32_t &outActiveAtlas);
    void DispatchCausticsPasses(nvrhi::ICommandList *pCommandList,
                                uint32_t frameIndex,
                                const RenderInputs &inputs,
                                nvrhi::IBindingSet *lightSet,
                                uint32_t activeAtlas);
    bool PrepareCausticsSets(FrameTarget &target, uint32_t frameIndex);
    bool UploadPoolsIfNeeded(nvrhi::ICommandList *pCommandList,
                             const LiquidWaveBuildResult *pWaveBuild,
                             uint64_t staticGeneration);
    bool UpdateLiquidWaveBinding(nvrhi::ICommandList *pCommandList,
                                 RhiLiquidWavePass *pLiquidWavePass,
                                 uint32_t &outActiveAtlas);
    WaterCausticsHalfGrid WriteParams(nvrhi::ICommandList *pCommandList,
                                      uint32_t frameIndex,
                                      const RenderInputs &inputs) const;
    void RetireFrameTargetSets(FrameTarget &target);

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
    nvrhi::ShaderHandle upsampleShader;
    nvrhi::BindingLayoutHandle classifyLayout;
    nvrhi::BindingLayoutHandle causticsLayout;
    nvrhi::BindingLayoutHandle upsampleLayout;
    nvrhi::BindingLayoutHandle composeLayout;
    nvrhi::ComputePipelineHandle classifyPipeline;
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::ComputePipelineHandle upsamplePipeline;
    rhi::RhiLiquidWaveBinding liquidWaveBinding;

    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> paramsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> traceIndirectArgsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> upsampleIndirectArgsBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> activeTraceTilesBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> activeUpsampleTilesBuffers = {};
    std::array<nvrhi::BufferHandle, MAX_FRAMES_IN_FLIGHT> upsampleSeenBuffers = {};
    nvrhi::BufferHandle poolBuffer;
    nvrhi::TextureHandle fallbackBlackTex;
    nvrhi::BindingSetHandle fallbackComposeSet;
    bool fallbackClearPending = false;
    bool poolBufferCleared = false;

    std::array<nvrhi::TextureHandle, MAX_FRAMES_IN_FLIGHT> halfCausticsTextures = {};
    std::array<nvrhi::TextureHandle, MAX_FRAMES_IN_FLIGHT> causticsTextures = {};
    std::array<std::array<nvrhi::TextureHandle, 2u>, MAX_FRAMES_IN_FLIGHT> tileMaskTextures = {};
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> tileMaskParity = {};
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> upsampleFrameTag = {};
    std::array<nvrhi::BindingSetHandle, MAX_FRAMES_IN_FLIGHT> composeBindingSets = {};
    std::array<bool, MAX_FRAMES_IN_FLIGHT> textureClearPending = {};
    std::array<bool, MAX_FRAMES_IN_FLIGHT> frameActive = {};
    std::array<FrameTarget, MAX_FRAMES_IN_FLIGHT> targets = {};

    uint32_t targetWidth = 0u;
    uint32_t targetHeight = 0u;
    uint64_t uploadedStaticGeneration = 0u;
    uint32_t uploadedPoolCount = 0u;
    bool poolsUploaded = false;
    std::vector<ShWaterCausticsPool> cachedAllPools;
};

} // namespace qray
