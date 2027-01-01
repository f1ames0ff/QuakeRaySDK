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
#include <span>
#include <string>
#include <vector>

#include <nvrhi/nvrhi.h>

#include "../VertexCollector.h"

namespace qray
{

// Depth-only directional sun shadow map pass for NVRHI god-rays occlusion.
// Renders static (with optional static depth caching) and dynamic world geometry into
// a persistent 4096x4096 D32 texture with a clamp-to-border MIN-reduction sampler.
class RhiShadowMapPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t SHADOW_MAP_SIZE = 4096u;

    struct GeometryBuffers
    {
        nvrhi::IBuffer *staticVertices = nullptr;
        nvrhi::IBuffer *staticIndices = nullptr;
        nvrhi::IBuffer *dynamicVertices = nullptr;
        nvrhi::IBuffer *dynamicIndices = nullptr;
    };

    struct DrawBatch
    {
        float model[16] = {};
        uint32_t baseVertex = 0u;
        uint32_t firstIndex = 0u;
        uint32_t indexCount = 0u;
        uint32_t vertexCount = 0u;
    };

    struct RenderInputs
    {
        const float *sunDirection = nullptr;
        const float *aabbMin = nullptr;
        const float *aabbMax = nullptr;
        const VertexCollector *staticCollector = nullptr;
        const VertexCollector *dynamicCollector = nullptr;
        GeometryBuffers geometryBuffers = {};
        const std::vector<VertexCollector::GeometryDrawInfo> *instancedDraws = nullptr;
    };

    struct BatchRenderInputs
    {
        const float *sunDirection = nullptr;
        const float *aabbMin = nullptr;
        const float *aabbMax = nullptr;
        std::span<const DrawBatch> staticBatches = {};
        std::span<const DrawBatch> instancedBatches = {};
        std::span<const DrawBatch> dynamicBatches = {};
        GeometryBuffers geometryBuffers = {};
        bool useStaticCache = false;
        uint64_t staticGeneration = 0u;
    };

    RhiShadowMapPass();
    ~RhiShadowMapPass();

    RhiShadowMapPass(const RhiShadowMapPass &other) = delete;
    RhiShadowMapPass(RhiShadowMapPass &&other) noexcept = delete;
    RhiShadowMapPass &operator=(const RhiShadowMapPass &other) = delete;
    RhiShadowMapPass &operator=(RhiShadowMapPass &&other) noexcept = delete;

    bool Create(nvrhi::IDevice *pDevice,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    bool Render(nvrhi::ICommandList *pCommandList,
                const RenderInputs &inputs,
                float outViewProjection[16],
                float *outDepthScale);

    bool RenderBatches(nvrhi::ICommandList *pCommandList,
                       const BatchRenderInputs &inputs,
                       float outViewProjection[16],
                       float *outDepthScale);

    nvrhi::ITexture *GetTexture() const;
    nvrhi::ISampler *GetSampler() const;

    const float *GetViewProjection() const { return lastViewProjection.data(); }
    float GetDepthScale() const { return lastDepthScale; }
    bool IsReadyForParallel() const { return created && renderedOnce; }
    uint64_t GetStaticCacheBuildCount() const { return staticCacheBuildCount; }

    static void ComputeShadowViewProjection(const float sunDirection[3],
                                            const float aabbMin[3],
                                            const float aabbMax[3],
                                            float outViewProjection[16],
                                            float *outDepthScale);

private:
    bool CreateDepthResources();
    bool CreatePipelineResources();
    bool EnsureStaticCacheResources();
    void ReleaseResources();

    void UpdateDrawLists(const VertexCollector *pStaticCollector,
                         const VertexCollector *pDynamicCollector,
                         const std::vector<VertexCollector::GeometryDrawInfo> *pInstancedDraws);
    void UpdateDrawListsFromBatches(const BatchRenderInputs &inputs);

    bool ValidateGeometryBuffers(std::span<const DrawBatch> staticBatches,
                                 std::span<const DrawBatch> dynamicBatches,
                                 const GeometryBuffers &geometryBuffers);
    void WarnMissingBufferUsageFlags(const GeometryBuffers &geometryBuffers);

    void RenderDirectUncached(nvrhi::ICommandList *pCommandList,
                              const GeometryBuffers &geometryBuffers);
    void RenderUsingStaticCache(nvrhi::ICommandList *pCommandList,
                                const GeometryBuffers &geometryBuffers,
                                const float viewProjection[16]);

    void RecordBatchList(nvrhi::ICommandList *pCommandList,
                         nvrhi::IFramebuffer *pFramebuffer,
                         std::span<const DrawBatch> batches,
                         nvrhi::IBuffer *pVertexBuffer,
                         nvrhi::IBuffer *pIndexBuffer);

    static void AppendDrawInfos(const std::vector<VertexCollector::GeometryDrawInfo> &infos,
                                std::vector<DrawBatch> &outBatches);

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    nvrhi::ShaderHandle vertexShader;
    nvrhi::InputLayoutHandle inputLayout;
    nvrhi::BindingLayoutHandle pushConstantLayout;
    nvrhi::TextureHandle depthTexture;
    nvrhi::TextureHandle staticDepthTexture;
    nvrhi::SamplerHandle shadowSampler;
    nvrhi::FramebufferHandle framebuffer;
    nvrhi::FramebufferHandle staticFramebuffer;
    nvrhi::GraphicsPipelineHandle pipeline;

    std::array<float, 16> lastViewProjection = {};
    float lastDepthScale = 0.0f;

    std::array<float, 16> cachedStaticVP = {};
    const VertexCollector *cachedStaticCollector = nullptr;
    uint64_t cachedNonMovableGen = UINT64_MAX;
    nvrhi::IBuffer *cachedStaticVertices = nullptr;
    nvrhi::IBuffer *cachedStaticIndices = nullptr;
    bool staticDepthValid = false;
    bool depthMatchesStaticOnly = false;
    bool cachedFromBatches = false;
    uint64_t staticCacheBuildCount = 0u;

    std::vector<VertexCollector::GeometryDrawInfo> scratchDrawInfos;
    std::vector<DrawBatch> nonMovableDraws;
    std::vector<DrawBatch> movableStaticDraws;
    std::vector<DrawBatch> instancedDraws;
    std::vector<DrawBatch> dynamicDraws;

    bool warnedMissingGeometryBuffers = false;
    bool warnedBufferFlags = false;
    bool renderedOnce = false;
    bool created = false;
};

} // namespace qray
