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
#include "../Shaders/CausticsConstants.h"

#include "RhiRtPrimaryPass.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

class RhiCausticsPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    struct Params
    {
        float sunDirection[4] = {};
        float sunColor[4] = {};
        float gridMinAndTexel[4] = {};
        uint32_t gridSize[4] = {};
        float gatherParams[4] = {};
        float sourceMinAndStep[4] = {};
    };

    struct MapParams
    {
        float mapMin[2] = {};
        float texelSize = 0.0f;
        float invTexelSize = 0.0f;
        float lightRight[3] = {};
        float energyScale = CAUSTICS_MAP_ENERGY_SCALE;
        float lightUp[3] = {};
        float historyWeight = 0.0f;
        float lightDir[3] = {};
        float depthTolerance = 1.0f;
        uint32_t resolution = 0;
        uint32_t padding[3] = {};
    };

    RhiCausticsPass();
    ~RhiCausticsPass();

    RhiCausticsPass(const RhiCausticsPass &other) = delete;
    RhiCausticsPass(RhiCausticsPass &&other) noexcept = delete;
    RhiCausticsPass &operator=(const RhiCausticsPass &other) = delete;
    RhiCausticsPass &operator=(RhiCausticsPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                rhi::RhiTextureTable *pTextureTable,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    struct TraceInputs
    {
        nvrhi::ICommandList *commandList = nullptr;
        uint32_t frameIndex = 0;
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        const RhiRtPrimaryPass::VertexData *vertexData = nullptr;
        const Params *params = nullptr;
        const MapParams *mapParams = nullptr;
    };

    bool IsCreated() const { return created; }

    void RenderTrace(const TraceInputs &inputs);

    void RenderDiagnostics(nvrhi::ICommandList *pCommandList,
                           uint32_t frameIndex,
                           const Framebuffers *pFramebuffers,
                           uint32_t width,
                           uint32_t height,
                           nvrhi::IBuffer *pUniformBuffer);

    nvrhi::IBuffer *GetCellBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetReflCellBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetIndexBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetReflIndexBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetParamsBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetMapFilteredBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetMapDepthBuffer(uint32_t frameIndex) const;
    nvrhi::IBuffer *GetMapParamsBuffer(uint32_t frameIndex) const;
    bool HasTraceResult(uint32_t frameIndex) const;

    void ReleaseTargets();

private:
    static constexpr uint32_t CAUSTICS_IMAGE_COUNT = 4;

    struct Target
    {
        uint64_t imageHandles[CAUSTICS_IMAGE_COUNT] = {};
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::TextureHandle engineTextures[CAUSTICS_IMAGE_COUNT];
        nvrhi::BindingSetHandle framebufferSet;
        nvrhi::BindingSetHandle uniformSet;
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle vertexDataSet;
        const nvrhi::IBuffer *vertexDataBuffers[7] = {};
        nvrhi::BindingSetHandle tlasSet;
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
    };

    bool LoadShaders();
    bool CreateBindingLayouts();
    bool CreateComputePipelines();
    bool CreateFrameResources();
    bool CreateFrameBuffers(uint32_t frameIndex);
    bool CreateFrameBindingSets(uint32_t frameIndex);
    bool ValidateTraceInputs(const TraceInputs &inputs);
    void ResetMapBuffers(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, float historyWeight);
    void ResetIndexBuffers(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, bool reflValid);
    void DispatchMapPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t mapResolution);
    void DispatchBinPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t resolution, bool reflValid);

    void ReleaseFramebufferTarget(Target &target);
    Target *PrepareFrame(uint32_t frameIndex,
                         const Framebuffers *pFramebuffers,
                         uint32_t width,
                         uint32_t height,
                         nvrhi::IBuffer *pUniformBuffer);
    bool PrepareFramebufferSets(Target &target);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData);
    bool PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    std::string shaderFolderPath;
    PrintFunction print;

    nvrhi::ShaderHandle traceShader;
    nvrhi::ShaderHandle compositeShader;
    nvrhi::ShaderHandle binShader;
    nvrhi::ShaderHandle mapTemporalShader;
    nvrhi::ShaderHandle mapFilterShader;

    nvrhi::BindingLayoutHandle tlasLayout;
    nvrhi::BindingLayoutHandle uniformLayout;
    nvrhi::BindingLayoutHandle vertexDataLayout;
    nvrhi::BindingLayoutHandle traceParamsLayout;
    nvrhi::BindingLayoutHandle compositeParamsLayout;
    nvrhi::BindingLayoutHandle binLayout;
    nvrhi::BindingLayoutHandle framebufferLayout;
    nvrhi::BindingLayoutHandle mapTemporalLayout;
    nvrhi::BindingLayoutHandle mapFilterLayout;

    nvrhi::ComputePipelineHandle tracePipeline;
    nvrhi::ComputePipelineHandle compositePipeline;
    nvrhi::ComputePipelineHandle binPipeline;
    nvrhi::ComputePipelineHandle mapTemporalPipeline;
    nvrhi::ComputePipelineHandle mapFilterPipeline;

    nvrhi::BufferHandle paramsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle paramsSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle cellBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle reflCellBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle compositeSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle binSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle reflBinSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle indexBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle reflIndexBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle mapParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle mapEnergyBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle mapDepthBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle mapHistoryBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle mapFilteredBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle mapTemporalSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle mapFilterSets[MAX_FRAMES_IN_FLIGHT];

    Target targets[MAX_FRAMES_IN_FLIGHT];

    bool traceValid[MAX_FRAMES_IN_FLIGHT] = {};
    bool mapBuffersInitialized = false;

    bool created = false;
    bool warnedMissingInputs = false;
    bool warnedBadTable = false;
    bool warnedSkip = false;
};

}
