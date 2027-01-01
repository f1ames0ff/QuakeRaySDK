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

// Independent implementation of a frustum froxel lighting/prefix pass and its history
// resources; no reference renderer source is copied.

#pragma once

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include <nvrhi/vulkan.h>

#include "../Common.h"
#include "RhiCloudShadowBinding.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

struct DepthBoundsInput
{
    const Framebuffers *framebuffers = nullptr;
    nvrhi::ITexture *occluderDepth = nullptr;
    uint32_t renderWidth = 0;
    uint32_t renderHeight = 0;
    bool hasLiquidGeometry = true;
};

class RhiLightShaftVolumePass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_LIGHT_SHAFTS = 64;
    static constexpr uint32_t VOLUME_SIZE_X = 192;
    static constexpr uint32_t VOLUME_SIZE_Y = 108;
    static constexpr uint32_t VOLUME_SIZE_Z = 96;
    static constexpr uint32_t MAX_VOLUME_SIZE_X = 256;
    static constexpr uint32_t MAX_VOLUME_SIZE_Y = 144;
    static constexpr uint32_t MAX_VOLUME_SIZE_Z = 128;
    static constexpr uint32_t GROUP_SIZE_X = 4;
    static constexpr uint32_t GROUP_SIZE_Y = 4;
    static constexpr uint32_t GROUP_SIZE_Z = 4;
    static constexpr uint32_t LIGHT_LIST_CAPACITY = 32;
    static constexpr uint32_t LIGHT_LIST_TILE = 8;
    static constexpr uint32_t LIGHT_LIST_Z_BINS = 16;
    static constexpr uint32_t LIGHT_LIST_MAX_TILES_X =
        (MAX_VOLUME_SIZE_X + LIGHT_LIST_TILE - 1) / LIGHT_LIST_TILE;
    static constexpr uint32_t LIGHT_LIST_MAX_TILES_Y =
        (MAX_VOLUME_SIZE_Y + LIGHT_LIST_TILE - 1) / LIGHT_LIST_TILE;
    static constexpr uint32_t LIGHT_LIST_MAX_CLUSTERS =
        LIGHT_LIST_MAX_TILES_X * LIGHT_LIST_MAX_TILES_Y * LIGHT_LIST_Z_BINS;

    struct LightShaft
    {
        float position[4];
        float direction[4];
        float color[4];
        float cone[4];
        float tangentU[4];
        float tangentV[4];
        float surface[4];
        float emission[4];
        float source[4];
    };

    struct Params
    {
        uint32_t lightShaftCount;
        uint32_t lightShaftSamples;
        uint32_t volumeSizeX;
        uint32_t volumeSizeY;
        uint32_t volumeSizeZ;
        uint32_t debugMode;
        uint32_t rayBudget;
        uint32_t lightListCapacity;
        uint32_t tilesX;
        uint32_t tilesY;
        uint32_t zBins;
        uint32_t lightListClusterCount;
        float mediumSigma;
        float mediumAlbedo;
        float mediumLocalScale;
        float mediumHistoryWeight;
        float worldCenter[4];
        float worldHalfSizeInv[4];
        float sunDirection[4];
        float sunColor[4];
        // [0..2]: ambient fog self-emission RGB; [3]: local light-shaft scatter density (1/m).
        float mediumEmissive[4];
        // [0..2]: previous camera position; [3] > 0.5f: transparencyFroxels already pre-populated.
        float prevCameraPosition[4];
        uint32_t historyValid;
        uint32_t sunEnabled;
        uint32_t temporalEnabled;
        uint32_t depthBoundsEnabled;
        uint32_t smokePuffCount;
        uint32_t smokeClusterCapacity;
        float smokeMacroScatteringScale;
        float smokeMacroExtinctionScale;
        float lightShaftIntensity;
        float smokeAnisotropyG;
        float smokeMultiScatterAtten;
        float smokeScatterAlbedo;
        LightShaft lightShafts[MAX_LIGHT_SHAFTS];
    };

    struct SmokeInput
    {
        nvrhi::IBuffer *puffBuffer = nullptr;
        nvrhi::IBuffer *litBuffer = nullptr;
        nvrhi::ITexture *noise3D = nullptr;
        nvrhi::ISampler *noiseSampler = nullptr;
        uint32_t puffCount = 0;
    };

    RhiLightShaftVolumePass();
    ~RhiLightShaftVolumePass();

    RhiLightShaftVolumePass(const RhiLightShaftVolumePass &other) = delete;
    RhiLightShaftVolumePass(RhiLightShaftVolumePass &&other) noexcept = delete;
    RhiLightShaftVolumePass &operator=(const RhiLightShaftVolumePass &other) = delete;
    RhiLightShaftVolumePass &operator=(RhiLightShaftVolumePass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                rhi::RhiTextureTable *pTextureTable,
                nvrhi::IBindingLayout *pLightLayout,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }
    bool HasAllocatedTargets() const { return targetsAllocated; }
    bool IsReadyForParallel(uint32_t frameIndex,
                            uint32_t reqX,
                            uint32_t reqY,
                            uint32_t reqZ,
                            uint32_t renderWidth,
                            uint32_t renderHeight) const
    {
        if (!created || !targetsAllocated || !dummySmokeCleared || !depthBoundsCleared ||
            frameIndex >= MAX_FRAMES_IN_FLIGHT)
        {
            return false;
        }
        const uint32_t expectedX = std::clamp(reqX, 32u, MAX_VOLUME_SIZE_X);
        const uint32_t expectedY = std::clamp(reqY, 32u, MAX_VOLUME_SIZE_Y);
        const uint32_t expectedZ = std::clamp(reqZ, 16u, MAX_VOLUME_SIZE_Z);
        if (volumeSizeX != expectedX || volumeSizeY != expectedY || volumeSizeZ != expectedZ)
        {
            return false;
        }
        const Target &slot = targets[frameIndex];
        return IsTargetReady(slot) && slot.depthBoundsSet != nullptr &&
               slot.primaryToReflRefrTexture != nullptr && slot.primaryToReflRefrHandle != 0 &&
               slot.depthWorldWidth == renderWidth && slot.depthWorldHeight == renderHeight;
    }
    bool IsDryReadyForParallel() const
    {
        return created && dryResources.initialized && dryResources.cleared;
    }
    void ReleaseTargets();

    using DepthBoundsInput = qray::DepthBoundsInput;

    struct VolumeRenderInputs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        uint32_t frameIndex = 0u;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
        nvrhi::IBindingSet *pLightSet = nullptr;
        const Params *pParams = nullptr;
        DepthBoundsInput depthBounds = {};
        bool mediumActive = true;
        bool submergedMurkActive = false;
        const uint32_t *froxelDims = nullptr;
        bool froxelPrepopulated = false;
    };

    bool RenderVolume(const VolumeRenderInputs &inputs);
    bool Render(nvrhi::ICommandList *pCommandList,
                uint32_t frameIndex,
                nvrhi::IBuffer *pUniformBuffer,
                nvrhi::rt::IAccelStruct *pTopLevel,
                nvrhi::IBindingSet *pLightSet,
                const Params &params,
                const DepthBoundsInput &depthBounds = {});

    nvrhi::ITexture *GetTexture(uint32_t frameIndex) const;
    nvrhi::ITexture *GetInjectionTexture(uint32_t frameIndex) const;
    nvrhi::ITexture *GetDepthBoundsTexture(uint32_t frameIndex) const;
    nvrhi::ISampler *GetSampler() const { return sampler; }
    bool ConsumeHistoryReset();
    void SetCloudShadow(nvrhi::ITexture *pTexture, nvrhi::ISampler *pSampler)
    {
        cloudShadowBinding.SetTexture(pTexture, pSampler);
    }
    void SetSmokeInput(const SmokeInput &input)
    {
        smokeInput = input;
    }

private:
    struct Target
    {
        nvrhi::TextureHandle texture;
        nvrhi::TextureHandle integratedTexture;
        nvrhi::TextureHandle depthBoundsTexture;
        nvrhi::TextureHandle depthWorldTexture;
        nvrhi::TextureHandle primaryToReflRefrTexture;
        nvrhi::BindingSetHandle uavSet;
        nvrhi::BindingSetHandle integratedUavSet;
        nvrhi::BindingSetHandle prefixSet;
        nvrhi::BindingSetHandle paramsSet;
        nvrhi::BindingSetHandle assignSet;
        nvrhi::BindingSetHandle depthBoundsSet;
        nvrhi::BindingSetHandle uniformSet;
        nvrhi::BindingSetHandle tlasSet;
        nvrhi::BindingSetHandle smokeAssignSet;
        nvrhi::BindingSetHandle smokeVolumeSet;
        nvrhi::BufferHandle paramsBuffer;
        nvrhi::BufferHandle lightListBuffer;
        nvrhi::BufferHandle smokeListBuffer;
        nvrhi::BufferHandle sunVisibilityBuffer;
        nvrhi::BufferHandle rayCounterBuffer;
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::IBuffer *boundSmokePuffBuffer = nullptr;
        nvrhi::IBuffer *boundSmokeLitBuffer = nullptr;
        nvrhi::ITexture *boundSmokeNoise3D = nullptr;
        nvrhi::ISampler *boundSmokeSampler = nullptr;
        uint64_t depthWorldHandle = 0;
        uint64_t primaryToReflRefrHandle = 0;
        uint32_t depthWorldWidth = 0;
        uint32_t depthWorldHeight = 0;
        nvrhi::ITexture *occluderDepthTexture = nullptr;
        uint64_t occluderDepthHandle = 0;
    };

    bool LoadShaders();
    bool CreateBindingLayouts();
    bool CreatePipelines();
    void RetireTarget(Target &target);
    bool AllocateTargetResources(uint32_t slotIndex, uint32_t lightListEntries);
    bool CreateTargetBindingSets(uint32_t slotIndex);
    bool CreateVolumeTargets();
    bool EnsureVolumeSize(const Params &params);
    bool IsTargetReady(const Target &target) const;
    bool PrepareUniformBinding(nvrhi::BindingSetHandle &setHandle,
                               nvrhi::IBuffer *&cachedBuffer,
                               nvrhi::IBuffer *pUniformBuffer);
    bool PrepareTlasBinding(nvrhi::BindingSetHandle &setHandle,
                            nvrhi::rt::IAccelStruct *&cachedTopLevel,
                            nvrhi::rt::IAccelStruct *pTopLevel);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel);
    bool AllocateDryResources();
    void ClearDryResourcesOnce(nvrhi::ICommandList *pCommandList);
    bool EnsureDryResources(nvrhi::ICommandList *pCommandList);
    void DispatchLightShaftAssign(nvrhi::ICommandList *pCommandList,
                                  Target &target,
                                  const Params &effectiveParams);
    void DispatchVolumeAndPrefix(nvrhi::ICommandList *pCommandList,
                                 Target &target,
                                 nvrhi::IBindingSet *pLightSet,
                                 const uint32_t froxelDims[3],
                                 bool submergedMurkActive);
    bool RenderDryFroxelsOnly(nvrhi::ICommandList *pCommandList,
                              uint32_t frameIndex,
                              nvrhi::IBuffer *pUniformBuffer,
                              nvrhi::rt::IAccelStruct *pTopLevel,
                              nvrhi::IBindingSet *pLightSet,
                              const uint32_t froxelDims[3],
                              const DepthBoundsInput &depthBounds);
    struct DryDepthBoundsImages
    {
        uint64_t depthHandle = 0;
        uint64_t depthView = 0;
        VkFormat depthFormat = VK_FORMAT_UNDEFINED;
        VkExtent2D depthExtent = {};
        uint64_t primaryHandle = 0;
        uint64_t primaryView = 0;
        VkFormat primaryFormat = VK_FORMAT_UNDEFINED;
        VkExtent2D primaryExtent = {};
        nvrhi::ITexture *pEffectiveOccluder = nullptr;
        uint64_t occluderHandle = 0;
    };

    void RetireDryDepthBoundsSlot(uint32_t slot);
    bool FetchDryDepthBoundsImages(uint32_t frameIndex,
                                   const DepthBoundsInput &depthBounds,
                                   DryDepthBoundsImages &outImages) const;
    bool AreDryDepthBoundsBindingsStale(uint32_t frameIndex,
                                        const DryDepthBoundsImages &images) const;
    bool RebuildDryDepthBoundsSlot(uint32_t frameIndex,
                                   const DryDepthBoundsImages &images,
                                   const uint32_t froxelDims[3],
                                   bool sizeChanged);
    void DispatchDryDepthBounds(nvrhi::ICommandList *pCommandList,
                                uint32_t frameIndex,
                                const uint32_t froxelDims[3],
                                bool hasLiquidGeometry);
    bool PrepareDryDepthBounds(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               const DepthBoundsInput &depthBounds,
                               const uint32_t froxelDims[3]);
    void RetireDepthBoundsResources(Target &target);
    bool PrepareDepthBoundsSet(Target &target,
                               uint32_t frameIndex,
                               const DepthBoundsInput &depthBounds);
    void ClearDepthBoundsIfNeeded(nvrhi::ICommandList *pCommandList);
    bool CreateSmokeLayouts();
    Params FillEffectiveParams(const Params &params, bool hasDepthBounds, bool froxelPrepopulated) const;
    struct ResolvedSmokeBindings
    {
        nvrhi::IBuffer *puffs = nullptr;
        nvrhi::IBuffer *lit = nullptr;
        nvrhi::ITexture *noise3D = nullptr;
        nvrhi::ISampler *noiseSampler = nullptr;
    };

    void EnsureDummySmokeResources(nvrhi::ICommandList *pCommandList);
    ResolvedSmokeBindings ResolveSmokeBindings() const;
    bool AreSmokeSetsValid(const Target &target, const ResolvedSmokeBindings &resolved) const;
    bool PrepareSmokeSets(Target &target, nvrhi::ICommandList *pCommandList);
    void DispatchDepthBounds(nvrhi::ICommandList *pCommandList, Target &target, bool hasLiquidGeometry);
    bool BuildDepthBoundsSet(Target &target, uint32_t frameIndex,
                             const DepthBoundsInput &depthBounds, nvrhi::ITexture *pEffectiveOccluder);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    nvrhi::BindingLayoutHandle lightLayout;
    std::string shaderFolderPath;
    PrintFunction print;
    bool created = false;

    nvrhi::ShaderHandle volumeShader;
    nvrhi::ShaderHandle volumeSubmergedShader;
    nvrhi::ShaderHandle dryFroxelShader;
    nvrhi::ShaderHandle prefixShader;
    nvrhi::ShaderHandle assignShader;
    nvrhi::ShaderHandle depthBoundsShader;
    nvrhi::BindingLayoutHandle tlasLayout;
    nvrhi::BindingLayoutHandle paramsLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle volumeLayout;
    nvrhi::BindingLayoutHandle prefixLayout;
    nvrhi::BindingLayoutHandle assignLayout;
    nvrhi::BindingLayoutHandle depthBoundsLayout;
    nvrhi::BindingLayoutHandle smokeAssignLayout;
    nvrhi::BindingLayoutHandle smokeVolumeLayout;
    nvrhi::ComputePipelineHandle volumePipeline;
    nvrhi::ComputePipelineHandle volumeSubmergedPipeline;
    nvrhi::ComputePipelineHandle dryFroxelPipeline;
    nvrhi::ComputePipelineHandle prefixPipeline;
    nvrhi::ComputePipelineHandle assignPipeline;
    nvrhi::ComputePipelineHandle depthBoundsPipeline;
    nvrhi::SamplerHandle sampler;
    nvrhi::SamplerHandle dummySmokeSampler;
    nvrhi::TextureHandle dummySmokeNoise3D;
    nvrhi::TextureHandle dummyOccluderDepthTexture;
    nvrhi::BufferHandle dummySmokePuffBuffer;
    nvrhi::BufferHandle dummySmokeLitBuffer;
    bool dummySmokeCleared = false;
    bool dummyOccluderDepthCleared = false;
    SmokeInput smokeInput;

    uint32_t volumeSizeX = 0;
    uint32_t volumeSizeY = 0;
    uint32_t volumeSizeZ = 0;
    bool targetsAllocated = false;
    bool historyReset = true;
    bool depthBoundsCleared = false;

    struct DryResources
    {
        nvrhi::TextureHandle dummyVolumeTex3D;
        nvrhi::TextureHandle dummyHistoryTex3D;
        nvrhi::TextureHandle dummyDepthBoundsTex2D;
        nvrhi::BufferHandle dummyLightListBuffer;
        nvrhi::BufferHandle dummyRayCounterBuffer;
        nvrhi::BufferHandle dummySunVisibilityBuffer;
        nvrhi::BufferHandle dummySmokeListBuffer;
        nvrhi::BindingSetHandle dummyVolumeUavSet;
        nvrhi::BindingSetHandle dummySmokeVolumeSet;
        nvrhi::IBuffer *boundSmokePuffBuffer = nullptr;
        nvrhi::IBuffer *boundSmokeLitBuffer = nullptr;
        nvrhi::ITexture *boundSmokeNoise3D = nullptr;
        nvrhi::ISampler *boundSmokeSampler = nullptr;
        nvrhi::BufferHandle paramsBuffer[MAX_FRAMES_IN_FLIGHT];
        nvrhi::BindingSetHandle paramsSet[MAX_FRAMES_IN_FLIGHT];
        nvrhi::BindingSetHandle uniformSet[MAX_FRAMES_IN_FLIGHT];
        nvrhi::IBuffer *uniformBuffer[MAX_FRAMES_IN_FLIGHT] = {};
        nvrhi::BindingSetHandle tlasSet[MAX_FRAMES_IN_FLIGHT];
        nvrhi::rt::IAccelStruct *topLevel[MAX_FRAMES_IN_FLIGHT] = {};
        nvrhi::TextureHandle depthBoundsTex2D[MAX_FRAMES_IN_FLIGHT];
        nvrhi::TextureHandle depthWorldTexture[MAX_FRAMES_IN_FLIGHT];
        nvrhi::TextureHandle primaryToReflRefrTexture[MAX_FRAMES_IN_FLIGHT];
        nvrhi::BindingSetHandle depthBoundsSet[MAX_FRAMES_IN_FLIGHT];
        nvrhi::BindingSetHandle paramsWithDepthSet[MAX_FRAMES_IN_FLIGHT];
        uint64_t depthWorldHandle[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t primaryToReflRefrHandle[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t depthWorldWidth[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t depthWorldHeight[MAX_FRAMES_IN_FLIGHT] = {};
        nvrhi::ITexture *occluderDepthTexture[MAX_FRAMES_IN_FLIGHT] = {};
        uint64_t occluderDepthHandle[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t depthBoundsWidth[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t depthBoundsHeight[MAX_FRAMES_IN_FLIGHT] = {};
        bool initialized = false;
        bool cleared = false;
    };

    rhi::RhiCloudShadowBinding cloudShadowBinding;
    Target targets[MAX_FRAMES_IN_FLIGHT];
    DryResources dryResources;
};

static_assert(sizeof(RhiLightShaftVolumePass::Params) == 9424,
              "LightShaftVolumeParams_BT layout does not match the C++ mirror");

}
