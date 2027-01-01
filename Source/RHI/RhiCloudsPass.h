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

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <string>

#include <nvrhi/nvrhi.h>

#include "../Common.h"
#include <qray/qray.h>

namespace qray
{

namespace rhi
{
class RhiFrameContext;
}

class RhiCloudsPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t LAYER_CUBEMAP_SIZE = 1024;
    static constexpr uint32_t LAYER_CUBEMAP_FACE_COUNT = 6;

    static constexpr uint32_t SHADOW_VOLUME_SIZE = 1024;
    static constexpr uint32_t SHADOW_VOLUME_SLICES = 16;
    static constexpr float SHADOW_VOLUME_EXTENT_PER_ALTITUDE = 12.0f;

    static constexpr uint32_t SHAPE_NOISE_SIZE = 128;
    static constexpr uint32_t DETAIL_NOISE_SIZE = 64;
    static constexpr uint32_t WEATHER_MAP_SIZE = 512;

    static constexpr uint32_t LAYER_UAV_SLOT = 3;
    static constexpr uint32_t LAYER_PARAMS_CB_SLOT = 1;
    static constexpr uint32_t LAYER_SHADOW_SRV_SLOT = 5;
    static constexpr uint32_t LAYER_SHADOW_SAMPLER_SLOT = 6;
    static constexpr uint32_t LAYER_SHAPE_NOISE_SRV_SLOT = 7;
    static constexpr uint32_t LAYER_DETAIL_NOISE_SRV_SLOT = 8;
    static constexpr uint32_t LAYER_NOISE_SAMPLER_SLOT = 9;
    static constexpr uint32_t LAYER_WEATHER_SRV_SLOT = 10;

    static constexpr uint32_t SHADOW_UAV_SLOT = 0;
    static constexpr uint32_t SHADOW_PARAMS_CB_SLOT = 1;
    static constexpr uint32_t SHADOW_SHAPE_NOISE_SRV_SLOT = 2;
    static constexpr uint32_t SHADOW_DETAIL_NOISE_SRV_SLOT = 3;
    static constexpr uint32_t SHADOW_NOISE_SAMPLER_SLOT = 4;
    static constexpr uint32_t SHADOW_WEATHER_SRV_SLOT = 5;

    static constexpr uint32_t NOISE_UAV_SLOT = 0;
    static constexpr uint32_t NOISE_PARAMS_CB_SLOT = 1;

    struct LayerParams
    {
        float faceBasis[18][4];
        float sunDirection[4];
        float skyColor[4];
        float skyParams[4];
        float cloudColor[4];
        float cloudParams[4];
        float sunDiscColor[4];
        float sunTint[4];
        float moonDirection[4];
        float moonParams[4];
        float atmosphereParams[4];
        float starParams[4];
        float cloudLayer[4];
        float cloudAnchor[4];
        float cloudShape[4];
        float cloudMarch[4];
        float cloudShadowPlacement[4];
    };

    struct ShadowParams
    {
        float sunDirection[4];
        float cloudLayer[4];
        float cloudMarch[4];
        float mapProjection[4];
        float cloudShape[4];
    };

    static uint32_t GetViewSteps(uint32_t quality);
    static float GetWindSpeed(float setting, float altitude);

    RhiCloudsPass();
    ~RhiCloudsPass();

    RhiCloudsPass(const RhiCloudsPass &other) = delete;
    RhiCloudsPass(RhiCloudsPass &&other) noexcept = delete;
    RhiCloudsPass &operator=(const RhiCloudsPass &other) = delete;
    RhiCloudsPass &operator=(RhiCloudsPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }
    bool AreResourcesAllocated() const { return resourcesAllocated; }
    void SetOnResourcesAllocated(std::function<void()> callback);
    bool EnsureResourcesAllocated(uint32_t requestedQuality);
    bool IsReadyForParallel(uint32_t requestedQuality) const
    {
        return created && resourcesAllocated && layerTexture != nullptr && shadowTexture != nullptr &&
               quality == std::min(requestedQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY));
    }

    bool Render(nvrhi::ICommandList *pCommandList,
                uint32_t frameIndex,
                const LayerParams &params,
                const ShadowParams &shadowParams,
                uint32_t quality = 2);

    static std::array<float, 4> MakeShadowPlacement(const LayerParams &params);
    static std::array<float, 4> MakeShadowPlacement(const LayerParams &params,
                                                    const ShadowParams &shadowParams);
    std::array<float, 4> ResolveShadowPlacement(const LayerParams &params,
                                                const ShadowParams &shadowParams,
                                                uint32_t requestedQuality = 2) const;

    nvrhi::ITexture *GetLayerTexture() const { return layerTexture.Get(); }
    nvrhi::ISampler *GetLayerSampler() const { return layerSampler.Get(); }
    nvrhi::ITexture *GetShadowTexture() const { return shadowTexture.Get(); }
    nvrhi::ISampler *GetShadowSampler() const { return shadowSampler.Get(); }
    nvrhi::ITexture *GetShapeNoiseTexture() const { return shapeNoiseTexture.Get(); }
    nvrhi::ITexture *GetDetailNoiseTexture() const { return detailNoiseTexture.Get(); }
    nvrhi::ITexture *GetWeatherTexture() const { return weatherMapTexture.Get(); }
    nvrhi::ISampler *GetNoiseSampler() const { return noiseSampler.Get(); }
    uint32_t GetNoiseBakeCount() const { return noiseBakeCount; }
    const float *GetShadowPlacement() const { return shadowPlacement; }
    uint32_t GetLastUpdatedFaceOffset() const { return lastUpdatedFaceOffset; }
    uint32_t GetLastUpdatedFaceCount() const { return lastUpdatedFaceCount; }

private:
    bool BakeNoiseTextures();
    bool CreateSlotResources();
    bool SetQuality(uint32_t quality);

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    rhi::RhiFrameContext *frameContext = nullptr;

    nvrhi::ShaderHandle layerShader;
    nvrhi::ShaderHandle shadowShader;

    nvrhi::BindingLayoutHandle layerLayout;
    nvrhi::BindingLayoutHandle shadowLayout;
    nvrhi::ComputePipelineHandle layerPipeline;
    nvrhi::ComputePipelineHandle shadowPipeline;

    nvrhi::TextureHandle layerTexture;
    nvrhi::SamplerHandle layerSampler;
    nvrhi::TextureHandle shadowTexture;
    nvrhi::SamplerHandle shadowSampler;
    nvrhi::TextureHandle shapeNoiseTexture;
    nvrhi::TextureHandle detailNoiseTexture;
    nvrhi::TextureHandle weatherMapTexture;
    nvrhi::SamplerHandle noiseSampler;
    uint32_t noiseBakeCount = 0;

    nvrhi::BufferHandle layerParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle shadowParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle layerSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle shadowSets[MAX_FRAMES_IN_FLIGHT];

    LayerParams lastLayerParams = {};
    ShadowParams lastShadowParams = {};
    float shadowPlacement[4] = { 0.0f, 0.0f, 0.0f, 0.0f };
    float renderedShadowPlacement[4] = { 0.0f, 0.0f, 0.0f, 0.0f };

    std::function<void()> onResourcesAllocated;
    bool resourcesAllocated = false;
    bool created = false;
    bool layerValid = false;
    bool shadowValid = false;
    uint32_t quality = 2;
    uint32_t nextLayerFacePhase = 0;
    uint32_t pendingLayerPhases = 0;
    uint32_t lastUpdatedFaceOffset = 0;
    uint32_t lastUpdatedFaceCount = 0;
};

static_assert(sizeof(RhiCloudsPass::LayerParams) == 544,
              "CmSkyCloudsParams_BT is 34 float4");
static_assert(offsetof(RhiCloudsPass::LayerParams, faceBasis) == 0, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, sunDirection) == 288, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, skyColor) == 304, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, skyParams) == 320, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudColor) == 336, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudParams) == 352, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, sunDiscColor) == 368, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, sunTint) == 384, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, moonDirection) == 400, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, moonParams) == 416, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, atmosphereParams) == 432, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, starParams) == 448, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudLayer) == 464, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudAnchor) == 480, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudShape) == 496, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudMarch) == 512, "measured member offset");
static_assert(offsetof(RhiCloudsPass::LayerParams, cloudShadowPlacement) == 528, "measured member offset");

static_assert(sizeof(RhiCloudsPass::ShadowParams) == 80,
              "CmCloudShadowParams_BT is 5 float4");

}
