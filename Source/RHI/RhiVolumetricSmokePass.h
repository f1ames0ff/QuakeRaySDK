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
#include <vector>

#include <nvrhi/nvrhi.h>

#include "../Common.h"
#include "../VolumetricSmoke.h"

namespace qray
{

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

class RhiVolumetricSmokePass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    struct CreateInfo
    {
        nvrhi::IDevice *device = nullptr;
        rhi::RhiFrameContext *frameContext = nullptr;
        rhi::RhiTextureTable *textureTable = nullptr;
        nvrhi::IBindingLayout *lightLayout = nullptr;
        const char *shaderFolderPath = nullptr;
        PrintFunction print;
    };

    struct PrepareInput
    {
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::IBindingSet *lightSet = nullptr;
        const VolumetricSmokePuff *puffs = nullptr;
        uint32_t puffCount = 0;
        VolumetricSmokeParams params{};
        bool alreadyCompacted = false;
    };

    RhiVolumetricSmokePass();
    ~RhiVolumetricSmokePass();

    RhiVolumetricSmokePass(const RhiVolumetricSmokePass &) = delete;
    RhiVolumetricSmokePass &operator=(const RhiVolumetricSmokePass &) = delete;
    RhiVolumetricSmokePass(RhiVolumetricSmokePass &&) = delete;
    RhiVolumetricSmokePass &operator=(RhiVolumetricSmokePass &&) = delete;

    bool Create(const CreateInfo &info);
    bool IsCreated() const { return created; }
    bool IsReadyForParallel(uint32_t frameIndex) const
    {
        if (!created || !noise3DGenerated || !dummyResourcesInitialized ||
            frameIndex >= MAX_FRAMES_IN_FLIGHT)
        {
            return false;
        }
        const FrameSlot &slot = slots[frameIndex];
        return slot.paramsBuffer != nullptr && slot.puffBuffer != nullptr &&
               slot.litBuffer != nullptr && slot.uniformSet != nullptr &&
               slot.lightPassSet != nullptr;
    }

    void SetEnvironmentCubemap(nvrhi::ITexture *pTexture, nvrhi::ISampler *pSampler);
    void ReleaseTargets();

    bool PrepareAndLight(nvrhi::ICommandList *pCommandList,
                         uint32_t frameIndex,
                         const PrepareInput &input);

    nvrhi::IBuffer *GetParamsBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetPuffBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetLitBuffer(uint32_t frameIndex) const;
    nvrhi::ITexture *GetNoise3DTexture() const { return noise3DTexture.Get(); }
    nvrhi::ISampler *GetNoiseSampler() const { return noiseSampler.Get(); }
    uint32_t GetActivePuffCount(uint32_t frameIndex) const;

private:
    struct FrameSlot
    {
        nvrhi::BufferHandle paramsBuffer;
        nvrhi::BufferHandle puffBuffer;
        nvrhi::BufferHandle litBuffer;

        nvrhi::BindingSetHandle uniformSet;
        nvrhi::IBuffer *boundUniformBuffer = nullptr;

        nvrhi::BindingSetHandle tlasSet;
        nvrhi::rt::IAccelStruct *boundTopLevel = nullptr;

        nvrhi::BindingSetHandle lightPassSet;
        nvrhi::ITexture *boundEnvTexture = nullptr;
        nvrhi::ISampler *boundEnvSampler = nullptr;

        uint32_t activePuffCount = 0;
        VolumetricSmokeParams lastParams{};
    };

    bool LoadShaders();
    bool CreateBindingLayouts();
    bool CreatePipelines();
    bool CreateSharedResources();
    void EnsureDummyResourcesInitialized(nvrhi::ICommandList *pCommandList);
    void EnsureNoise3DGenerated(nvrhi::ICommandList *pCommandList);
    bool EnsureFrameSlotBuffers(uint32_t frameIndex);
    bool PrepareUniformSet(FrameSlot &slot, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareTlasSet(FrameSlot &slot, nvrhi::rt::IAccelStruct *pTopLevel);
    bool PrepareLightPassSet(FrameSlot &slot);
    void RetireSlot(FrameSlot &slot);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    nvrhi::BindingLayoutHandle externalLightLayout;
    std::string shaderFolderPath;
    PrintFunction print;
    bool created = false;

    nvrhi::ShaderHandle noise3DShader;
    nvrhi::ShaderHandle lightShader;

    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle tlasLayout;
    nvrhi::BindingLayoutHandle noise3DLayout;
    nvrhi::BindingLayoutHandle lightPassLayout;

    nvrhi::ComputePipelineHandle noise3DPipeline;
    nvrhi::ComputePipelineHandle lightPipeline;

    nvrhi::TextureHandle noise3DTexture;
    nvrhi::BindingSetHandle noise3DSet;
    nvrhi::SamplerHandle noiseSampler;
    bool noise3DGenerated = false;

    nvrhi::TextureHandle dummyEnvCubemap;
    nvrhi::SamplerHandle dummyEnvSampler;
    bool dummyResourcesInitialized = false;

    nvrhi::TextureHandle externalEnvCubemap;
    nvrhi::SamplerHandle externalEnvSampler;

    std::vector<VolumetricSmokePuff> compactedPuffs;
    FrameSlot slots[MAX_FRAMES_IN_FLIGHT];
};

}
