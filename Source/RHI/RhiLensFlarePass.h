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

#include <array>
#include <cstdint>
#include <functional>
#include <string>

#include <nvrhi/nvrhi.h>

#include "../Common.h"

namespace qray
{

class Tonemapping;

namespace rhi
{
class RhiFrameContext;
}

class RhiLensFlarePass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t GROUP_SIZE = 16;

    struct Settings
    {
        bool isActive = false;
        float intensity = 0.22f;
        float threshold = 4.5f;
        float knee = 0.30f;
        float centerExclusion = 0.35f;
        float edgeFade = 0.85f;
        uint32_t ghostCount = 3;
        float ghostDispersal = 0.35f;
        float arcIntensity = 0.65f;
        float arcRadius = 0.78f;
        float arcWidth = 0.052f;
        float veilingIntensity = 0.30f;
        float chromaticDispersion = 0.35f;
        float anamorphicIntensity = 0.0f;
        uint32_t quality = 0;
    };

    struct RenderInputs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        uint32_t frameIndex = 0;
        nvrhi::ITexture *pHdrSource = nullptr;
        nvrhi::ITexture *pBloomDownsample = nullptr;
        nvrhi::ITexture *pIsSkyTexture = nullptr;
        uint32_t width = 0;
        uint32_t height = 0;
        float cameraAngle = 0.0f;
    };

    RhiLensFlarePass();
    ~RhiLensFlarePass();

    RhiLensFlarePass(const RhiLensFlarePass &other) = delete;
    RhiLensFlarePass(RhiLensFlarePass &&other) noexcept = delete;
    RhiLensFlarePass &operator=(const RhiLensFlarePass &other) = delete;
    RhiLensFlarePass &operator=(RhiLensFlarePass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                const Tonemapping *pTonemapping,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    void Render(const RenderInputs &inputs, const Settings &settings);

    nvrhi::ITexture *GetResultTexture(uint32_t frameIndex) const;

    void ReleaseTargets();

private:
    struct Level
    {
        nvrhi::TextureHandle texture;
        nvrhi::BindingSetHandle srvSet;
        nvrhi::BindingSetHandle uavSet;
    };

    struct Target
    {
        uint32_t width = 0;
        uint32_t height = 0;
        uint32_t quality = 0;
        bool rendered = false;
        Level bright;
        Level sunBright;
        Level blindingBright;
        Level streakA;
        Level streakB;
        Level softA;
        Level softB;
        Level haloA;
        Level haloB;
        Level sunCorona;
        Level result;
        nvrhi::ITexture *sourceTexture = nullptr;
        nvrhi::ITexture *isSkyTexture = nullptr;
        nvrhi::BindingSetHandle sourceSet;
        nvrhi::BindingSetHandle extractDestSet;
        nvrhi::BindingSetHandle compositeSet;
    };

    struct DispatchDesc
    {
        nvrhi::IComputePipeline *pPipeline = nullptr;
        std::array<nvrhi::IBindingSet *, 3> sets = {};
        uint32_t setCount = 0;
        uint32_t destinationWidth = 0;
        uint32_t destinationHeight = 0;
        const void *pPushData = nullptr;
        uint32_t pushSize = 0;
    };

    bool CreateShaders();
    bool CreateLayouts();
    bool CreatePipelines();
    bool CanRender(const RenderInputs &inputs, const Settings &settings) const;
    bool PrepareTonemappingSet(uint32_t frameIndex);
    bool PrepareSourceSet(Target &target, nvrhi::ITexture *pSource, nvrhi::ITexture *pIsSky);

    bool EnsureTarget(Target &target, uint32_t width, uint32_t height, uint32_t quality);
    bool CreateLevel(Level &level, uint32_t width, uint32_t height, const std::string &name);
    bool CreateExtractDestSet(Target &target);
    bool CreateCompositeSet(Target &target);

    nvrhi::ITexture *ResolveSourceTexture(const RenderInputs &inputs, bool &outUseExternalTracking);
    nvrhi::ITexture *ResolveIsSkyTexture(const RenderInputs &inputs, bool &outUseExternalTracking);

    struct DispatchBlurParams
    {
        uint32_t mode = 0;
        float stepScale = 1.0f;
        float param0 = 0.0f;
        float param1 = 0.0f;
    };

    void RecordExtractPass(const RenderInputs &inputs, const Target &target, const Settings &settings);
    void RecordStreakPasses(nvrhi::ICommandList *pCommandList,
                            const Target &target,
                            const Settings &settings);
    void RecordHaloAndGhostPasses(nvrhi::ICommandList *pCommandList,
                                  const Target &target,
                                  const Settings &settings);
    void RecordSunCoronaPasses(nvrhi::ICommandList *pCommandList,
                               const Target &target,
                               float cameraAngle);
    void RecordCompositePass(const RenderInputs &inputs, const Target &target, const Settings &settings);
    void RecordBlurDispatch(nvrhi::ICommandList *pCommandList,
                            const Level &source,
                            const Level &dest,
                            const DispatchBlurParams &params);
    void RecordDispatch(nvrhi::ICommandList *pCommandList, const DispatchDesc &desc);

    void ReleaseLevel(Level &level);
    void ReleaseTarget(Target &target);
    void ClearLevel(Level &level);
    void ClearTarget(Target &target);

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;
    rhi::RhiFrameContext *frameContext = nullptr;
    const Tonemapping *tonemapping = nullptr;

    nvrhi::ShaderHandle extractShader;
    nvrhi::ShaderHandle featureShader;
    nvrhi::ShaderHandle blurShader;

    nvrhi::BindingLayoutHandle sourceLayout;
    nvrhi::BindingLayoutHandle extractSourceLayout;
    nvrhi::BindingLayoutHandle extractDestLayout;
    nvrhi::BindingLayoutHandle compositeSourceLayout;
    nvrhi::BindingLayoutHandle tonemappingLayout;
    nvrhi::BindingLayoutHandle destinationLayout;
    nvrhi::BindingLayoutHandle extractPushLayout;
    nvrhi::BindingLayoutHandle featurePushLayout;
    nvrhi::BindingLayoutHandle blurPushLayout;

    nvrhi::ComputePipelineHandle extractPipeline;
    nvrhi::ComputePipelineHandle featurePipeline;
    nvrhi::ComputePipelineHandle blurPipeline;

    nvrhi::SamplerHandle sampler;
    nvrhi::TextureHandle dummyIsSkyTexture;
    bool dummyIsSkyCleared = false;

    nvrhi::BufferHandle tonemappingBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle tonemappingSets[MAX_FRAMES_IN_FLIGHT];
    uint64_t tonemappingHandles[MAX_FRAMES_IN_FLIGHT] = {};

    Target targets[MAX_FRAMES_IN_FLIGHT];

    bool warnedBadSource = false;
    bool warnedBadTonemapping = false;
    bool created = false;
};

}
