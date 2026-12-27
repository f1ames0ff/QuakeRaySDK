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

#include "RhiShadowMapPass.h"

#include "RhiPipeline.h"
#include "RhiResources.h"

#include "../Generated/ShaderCommonC.h"

#include <algorithm>
#include <array>
#include <cassert>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <iterator>
#include <utility>

namespace qray
{

namespace
{

constexpr const char *VERTEX_SHADER_FILE_NAME = "ShadowMap.vert.spv";
constexpr nvrhi::Format DEPTH_FORMAT = nvrhi::Format::D32;
constexpr float DEPTH_CLEAR_VALUE = 1.0f;
constexpr float MIN_ORTHO_EXTENT = 1e-6f;
constexpr float MIN_SUN_LENGTH = 0.01f;

struct ShadowMapPushBlock
{
    float viewProjection[16];
    float model[16];
};

static_assert(offsetof(ShadowMapPushBlock, viewProjection) == 0);
static_assert(offsetof(ShadowMapPushBlock, model) == 64);
static_assert(sizeof(ShadowMapPushBlock) == 128);

static_assert(offsetof(QrVertex, position) == 0);
static_assert(sizeof(QrVertex) == 80);
static_assert(offsetof(ShVertex, posX) == 0);
static_assert(offsetof(ShVertex, posY) == 4);
static_assert(offsetof(ShVertex, posZ) == 8);
static_assert(sizeof(ShVertex) == 52);
static_assert(sizeof(RhiShadowMapPass::DrawBatch) == 80);

struct SunBasis
{
    float left[3];
    float up[3];
    float look[3];
};

struct AxisBounds
{
    float lo;
    float hi;
};

void LogMessage(const RhiShadowMapPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

void Normalize3(float vec[3])
{
    const float len = std::sqrt(vec[0] * vec[0] + vec[1] * vec[1] + vec[2] * vec[2]);
    if (len > MIN_SUN_LENGTH)
    {
        const float invLen = 1.0f / len;
        vec[0] *= invLen;
        vec[1] *= invLen;
        vec[2] *= invLen;
        return;
    }

    assert(0);
    vec[0] = 0.0f;
    vec[1] = 0.0f;
    vec[2] = 0.0f;
}

void Cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

SunBasis BuildSunBasis(const float sunDirection[3])
{
    SunBasis basis = {};
    basis.look[0] = sunDirection[0];
    basis.look[1] = sunDirection[1];
    basis.look[2] = sunDirection[2];
    Normalize3(basis.look);

    // Avoid a degenerate cross product when the sun shines straight along +Z or -Z.
    const bool nearVertical = std::fabs(basis.look[2]) >= 0.99f;
    const float refUp[3] = {nearVertical ? 1.0f : 0.0f, 0.0f, nearVertical ? 0.0f : 1.0f};

    Cross3(refUp, basis.look, basis.left);
    Normalize3(basis.left);

    Cross3(basis.look, basis.left, basis.up);
    Normalize3(basis.up);
    return basis;
}

AxisBounds ProjectAabbOntoAxis(const float axis[3],
                               const float aabbMin[3],
                               const float aabbMax[3])
{
    AxisBounds range = {0.0f, 0.0f};
    for (int i = 0; i < 3; ++i)
    {
        const float coeff = axis[i];
        range.lo += coeff * (coeff >= 0.0f ? aabbMin[i] : aabbMax[i]);
        range.hi += coeff * (coeff >= 0.0f ? aabbMax[i] : aabbMin[i]);
    }
    return range;
}

void ComputeSunViewProjection(const float sunDirection[3],
                              const float aabbMin[3],
                              const float aabbMax[3],
                              float outViewProjection[16],
                              float *outDepthScale)
{
    const SunBasis basis = BuildSunBasis(sunDirection);
    AxisBounds boundsX = ProjectAabbOntoAxis(basis.left, aabbMin, aabbMax);
    AxisBounds boundsY = ProjectAabbOntoAxis(basis.up, aabbMin, aabbMax);
    const AxisBounds boundsZ = ProjectAabbOntoAxis(basis.look, aabbMin, aabbMax);

    const float extentX = boundsX.hi - boundsX.lo;
    const float extentY = boundsY.hi - boundsY.lo;
    const float squareSpan = std::max(extentX, extentY);
    const float padX = 0.5f * (squareSpan - extentX);
    const float padY = 0.5f * (squareSpan - extentY);
    boundsX.lo -= padX;
    boundsX.hi += padX;
    boundsY.lo -= padY;
    boundsY.hi += padY;

    const float rawWidth = boundsX.hi - boundsX.lo;
    const float rawHeight = boundsY.hi - boundsY.lo;
    const float rawDepth = boundsZ.hi - boundsZ.lo;
    const float safeW = rawWidth > MIN_ORTHO_EXTENT ? rawWidth : 1.0f;
    const float safeH = rawHeight > MIN_ORTHO_EXTENT ? rawHeight : 1.0f;
    const float safeD = rawDepth > MIN_ORTHO_EXTENT ? rawDepth : 1.0f;

    const float sx = 2.0f / safeW;
    const float sy = 2.0f / safeH;
    const float sz = 1.0f / safeD;
    const float tx = -(boundsX.hi + boundsX.lo) / safeW;
    const float ty = -(boundsY.hi + boundsY.lo) / safeH;
    const float tz = -boundsZ.lo / safeD;

    // Column-major product Proj * View so mul(viewProjection, float4(pos, 1)) in HLSL
    // maps world AABB corners to [-1, 1] x [-1, 1] x [0, 1].
    const std::array<float, 16> matrix = {
        sx * basis.left[0], sy * basis.up[0], sz * basis.look[0], 0.0f,
        sx * basis.left[1], sy * basis.up[1], sz * basis.look[1], 0.0f,
        sx * basis.left[2], sy * basis.up[2], sz * basis.look[2], 0.0f,
        tx,                 ty,               tz,                 1.0f,
    };

    std::memcpy(outViewProjection, matrix.data(), sizeof(matrix));
    *outDepthScale = rawDepth;
}

std::string BuildShaderFilePath(const std::string &folder, const char *fileName)
{
    if (folder.empty())
    {
        return fileName;
    }

    const char tail = folder.back();
    if (tail == '/' || tail == '\\')
    {
        return folder + fileName;
    }

    return folder + '/' + fileName;
}

bool HasIndexedBatch(std::span<const RhiShadowMapPass::DrawBatch> batches)
{
    return std::any_of(batches.begin(), batches.end(),
                       [](const RhiShadowMapPass::DrawBatch &batch) { return batch.indexCount > 0u; });
}

bool BatchListHasBuffers(std::span<const RhiShadowMapPass::DrawBatch> batches,
                         nvrhi::IBuffer *pVertexBuffer,
                         nvrhi::IBuffer *pIndexBuffer)
{
    if (batches.empty())
    {
        return true;
    }
    if (pVertexBuffer == nullptr)
    {
        return false;
    }
    return !HasIndexedBatch(batches) || pIndexBuffer != nullptr;
}

bool BufferLacksUsageFlag(nvrhi::IBuffer *pBuffer, bool expectVertex)
{
    if (pBuffer == nullptr)
    {
        return false;
    }
    const nvrhi::BufferDesc &desc = pBuffer->getDesc();
    return expectVertex ? !desc.isVertexBuffer : !desc.isIndexBuffer;
}

bool AreMatricesEqual(const float a[16], const float b[16])
{
    for (int i = 0; i < 16; ++i)
    {
        if (a[i] != b[i])
        {
            return false;
        }
    }
    return true;
}

bool HasRequiredRenderPointers(const float *sunDirection,
                               const float *aabbMin,
                               const float *aabbMax,
                               const float *outViewProjection,
                               const float *outDepthScale)
{
    return sunDirection != nullptr &&
           aabbMin != nullptr &&
           aabbMax != nullptr &&
           outViewProjection != nullptr &&
           outDepthScale != nullptr;
}

std::span<const RhiShadowMapPass::DrawBatch> FirstNonEmptySpan(
    std::span<const RhiShadowMapPass::DrawBatch> a,
    std::span<const RhiShadowMapPass::DrawBatch> b,
    std::span<const RhiShadowMapPass::DrawBatch> c)
{
    if (!a.empty())
    {
        return a;
    }
    return !b.empty() ? b : c;
}

} // namespace

RhiShadowMapPass::RhiShadowMapPass() = default;

RhiShadowMapPass::~RhiShadowMapPass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }
    ReleaseResources();
}

void RhiShadowMapPass::ReleaseResources()
{
    pipeline = nullptr;
    staticFramebuffer = nullptr;
    staticDepthTexture = nullptr;
    framebuffer = nullptr;
    shadowSampler = nullptr;
    depthTexture = nullptr;
    pushConstantLayout = nullptr;
    inputLayout = nullptr;
    vertexShader = nullptr;
    cachedStaticCollector = nullptr;
    cachedNonMovableGen = UINT64_MAX;
    cachedStaticVertices = nullptr;
    cachedStaticIndices = nullptr;
    cachedFromBatches = false;
    staticDepthValid = false;
    depthMatchesStaticOnly = false;
    staticCacheBuildCount = 0u;
    created = false;
}

bool RhiShadowMapPass::Create(nvrhi::IDevice *pDevice,
                              const char *pShaderFolderPath,
                              PrintFunction pfnPrint)
{
    if (created)
    {
        return true;
    }

    device = pDevice;
    print = std::move(pfnPrint);
    shaderFolderPath = pShaderFolderPath != nullptr ? pShaderFolderPath : "";

    if (device == nullptr)
    {
        LogMessage(print, "Warning: RHI: the shadow map pass needs an RHI device");
        return false;
    }

    if (!CreateDepthResources() || !CreatePipelineResources())
    {
        ReleaseResources();
        return false;
    }

    created = true;
    return true;
}

bool RhiShadowMapPass::CreateDepthResources()
{
    nvrhi::TextureDesc depthDesc;
    depthDesc.width = SHADOW_MAP_SIZE;
    depthDesc.height = SHADOW_MAP_SIZE;
    depthDesc.format = DEPTH_FORMAT;
    depthDesc.dimension = nvrhi::TextureDimension::Texture2D;
    depthDesc.mipLevels = 1;
    depthDesc.arraySize = 1;
    depthDesc.sampleCount = 1;
    depthDesc.isShaderResource = true;
    depthDesc.isRenderTarget = true;
    depthDesc.isUAV = false;
    depthDesc.initialState = nvrhi::ResourceStates::DepthWrite;
    depthDesc.keepInitialState = true;

    depthTexture = rhi::createTexture(device, depthDesc, "RhiShadowMap 4096x4096 (D32)");
    if (depthTexture == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map depth image");
        return false;
    }

    const nvrhi::SamplerDesc samplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToBorder)
        .setBorderColor(nvrhi::Color(1.0f, 1.0f, 1.0f, 1.0f))
        .setReductionType(nvrhi::SamplerReductionType::Minimum);

    shadowSampler = rhi::createSampler(device, samplerDesc, "RhiShadowMap sampler (MIN, clamp-to-border)");
    if (shadowSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map sampler");
        return false;
    }

    nvrhi::FramebufferDesc framebufferDesc;
    framebufferDesc.setDepthAttachment(depthTexture);
    framebuffer = device->createFramebuffer(framebufferDesc);
    if (framebuffer == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map framebuffer");
        return false;
    }

    return true;
}

bool RhiShadowMapPass::CreatePipelineResources()
{
    const std::string shaderPath = BuildShaderFilePath(shaderFolderPath, VERTEX_SHADER_FILE_NAME);
    vertexShader = rhi::loadShader(device, shaderPath, nvrhi::ShaderType::Vertex, VERTEX_SHADER_FILE_NAME);
    if (vertexShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: cannot load the shadow map shader \"" + shaderPath + "\"");
        return false;
    }

    const nvrhi::VertexAttributeDesc vertexAttributes[] = {
        nvrhi::VertexAttributeDesc()
            .setName("POSITION")
            .setFormat(nvrhi::Format::RGB32_FLOAT)
            .setBufferIndex(0)
            .setOffset(offsetof(ShVertex, posX))
            .setElementStride(static_cast<uint32_t>(sizeof(ShVertex))),
    };

    inputLayout = device->createInputLayout(
        vertexAttributes, static_cast<uint32_t>(std::size(vertexAttributes)), vertexShader);
    if (inputLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map input layout");
        return false;
    }

    const nvrhi::BindingLayoutItem layoutItems[] = {
        nvrhi::BindingLayoutItem::PushConstants(0, static_cast<uint32_t>(sizeof(ShadowMapPushBlock))),
    };

    pushConstantLayout = rhi::createBindingLayout(device, layoutItems, "RhiShadowMap push constants");
    if (pushConstantLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map push-constant layout");
        return false;
    }

    nvrhi::GraphicsPipelineDesc pipelineDesc;
    pipelineDesc.setVertexShader(vertexShader);
    pipelineDesc.inputLayout = inputLayout;
    pipelineDesc.primType = nvrhi::PrimitiveType::TriangleList;
    pipelineDesc.renderState.rasterState.setFillSolid();
    pipelineDesc.renderState.rasterState.setCullMode(nvrhi::RasterCullMode::Front);
    pipelineDesc.renderState.rasterState.setFrontCounterClockwise(false);
    pipelineDesc.renderState.rasterState.setDepthClipEnable(true);
    pipelineDesc.renderState.depthStencilState.setDepthFunc(nvrhi::ComparisonFunc::Less);
    pipelineDesc.renderState.depthStencilState.setDepthTestEnable(true);
    pipelineDesc.renderState.depthStencilState.setDepthWriteEnable(true);
    pipelineDesc.renderState.depthStencilState.setStencilEnable(false);
    pipelineDesc.addBindingLayout(pushConstantLayout);

    nvrhi::FramebufferInfo framebufferInfo;
    framebufferInfo.setDepthFormat(DEPTH_FORMAT);
    framebufferInfo.setSampleCount(1);

    pipeline = rhi::createGraphicsPipeline(device, pipelineDesc, framebufferInfo, "RhiShadowMap pipeline");
    if (pipeline == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the shadow map pipeline");
        return false;
    }

    return true;
}

bool RhiShadowMapPass::EnsureStaticCacheResources()
{
    if (staticDepthTexture != nullptr && staticFramebuffer != nullptr)
    {
        return true;
    }

    if (device == nullptr)
    {
        return false;
    }

    nvrhi::TextureDesc staticDesc;
    staticDesc.width = SHADOW_MAP_SIZE;
    staticDesc.height = SHADOW_MAP_SIZE;
    staticDesc.format = DEPTH_FORMAT;
    staticDesc.dimension = nvrhi::TextureDimension::Texture2D;
    staticDesc.mipLevels = 1;
    staticDesc.arraySize = 1;
    staticDesc.sampleCount = 1;
    staticDesc.isShaderResource = false;
    staticDesc.isRenderTarget = true;
    staticDesc.isUAV = false;
    staticDesc.initialState = nvrhi::ResourceStates::CopySource;
    staticDesc.keepInitialState = true;

    staticDepthTexture = rhi::createTexture(device, staticDesc, "RhiShadowMap static cache 4096x4096 (D32)");
    if (staticDepthTexture == nullptr)
    {
        return false;
    }

    nvrhi::FramebufferDesc fbDesc;
    fbDesc.setDepthAttachment(staticDepthTexture);
    staticFramebuffer = device->createFramebuffer(fbDesc);
    if (staticFramebuffer == nullptr)
    {
        staticDepthTexture = nullptr;
        return false;
    }

    staticDepthValid = false;
    return true;
}

void RhiShadowMapPass::AppendDrawInfos(const std::vector<VertexCollector::GeometryDrawInfo> &infos,
                                       std::vector<DrawBatch> &outBatches)
{
    outBatches.reserve(outBatches.size() + infos.size());

    for (const VertexCollector::GeometryDrawInfo &info : infos)
    {
        DrawBatch batch = {};
        std::memcpy(batch.model, info.model, sizeof(batch.model));
        batch.baseVertex = info.baseVertex;
        batch.firstIndex = info.firstIndex;
        batch.indexCount = info.indexCount;
        batch.vertexCount = info.vertexCount;
        outBatches.push_back(batch);
    }
}

void RhiShadowMapPass::UpdateDrawLists(
    const VertexCollector *pStaticCollector,
    const VertexCollector *pDynamicCollector,
    const std::vector<VertexCollector::GeometryDrawInfo> *pInstancedDraws)
{
    const uint64_t currentGen =
        (pStaticCollector != nullptr) ? pStaticCollector->GetNonMovableGeneration() : UINT64_MAX;
    if (cachedFromBatches || (pStaticCollector != cachedStaticCollector) || (currentGen != cachedNonMovableGen))
    {
        nonMovableDraws.clear();
        if (pStaticCollector != nullptr)
        {
            pStaticCollector->GetDrawInfosByFilterMask(
                static_cast<VertexCollectorFilterTypeFlags>(
                    VertexCollectorFilterTypeFlagBits::CF_STATIC_NON_MOVABLE),
                scratchDrawInfos);
            AppendDrawInfos(scratchDrawInfos, nonMovableDraws);
        }
        cachedStaticCollector = pStaticCollector;
        cachedNonMovableGen = currentGen;
        cachedFromBatches = false;
        staticDepthValid = false;
    }

    movableStaticDraws.clear();
    if (pStaticCollector != nullptr)
    {
        pStaticCollector->GetDrawInfosByFilterMask(
            static_cast<VertexCollectorFilterTypeFlags>(
                VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE),
            scratchDrawInfos);
        AppendDrawInfos(scratchDrawInfos, movableStaticDraws);
    }

    instancedDraws.clear();
    if (pInstancedDraws != nullptr)
    {
        AppendDrawInfos(*pInstancedDraws, instancedDraws);
    }

    dynamicDraws.clear();
    if (pDynamicCollector != nullptr)
    {
        pDynamicCollector->GetDrawInfosByFilterMask(
            ~static_cast<VertexCollectorFilterTypeFlags>(0), scratchDrawInfos);
        AppendDrawInfos(scratchDrawInfos, dynamicDraws);
    }
}

void RhiShadowMapPass::UpdateDrawListsFromBatches(const BatchRenderInputs &inputs)
{
    if (!cachedFromBatches || (inputs.staticGeneration != cachedNonMovableGen))
    {
        nonMovableDraws.assign(inputs.staticBatches.begin(), inputs.staticBatches.end());
        cachedStaticCollector = nullptr;
        cachedNonMovableGen = inputs.staticGeneration;
        cachedFromBatches = true;
        staticDepthValid = false;
    }

    movableStaticDraws.clear();
    instancedDraws.assign(inputs.instancedBatches.begin(), inputs.instancedBatches.end());
    dynamicDraws.assign(inputs.dynamicBatches.begin(), inputs.dynamicBatches.end());
}

bool RhiShadowMapPass::ValidateGeometryBuffers(std::span<const DrawBatch> staticBatches,
                                               std::span<const DrawBatch> dynamicBatches,
                                               const GeometryBuffers &geometryBuffers)
{
    const bool staticReady = BatchListHasBuffers(
        staticBatches, geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    const bool dynamicReady = BatchListHasBuffers(
        dynamicBatches, geometryBuffers.dynamicVertices, geometryBuffers.dynamicIndices);

    if (staticReady && dynamicReady)
    {
        return true;
    }

    if (!warnedMissingGeometryBuffers)
    {
        warnedMissingGeometryBuffers = true;
        const char *which = (!staticReady && !dynamicReady) ? "the static and the dynamic"
                            : (!staticReady ? "the static" : "the dynamic");
        LogMessage(print, std::string("Warning: RHI: the shadow map got no geometry buffers for ") +
                              which + " draw list, the shadow map is skipped");
    }
    return false;
}

void RhiShadowMapPass::WarnMissingBufferUsageFlags(const GeometryBuffers &geometryBuffers)
{
    if (warnedBufferFlags)
    {
        return;
    }

    const bool badFlags =
        BufferLacksUsageFlag(geometryBuffers.staticVertices, true) ||
        BufferLacksUsageFlag(geometryBuffers.staticIndices, false) ||
        BufferLacksUsageFlag(geometryBuffers.dynamicVertices, true) ||
        BufferLacksUsageFlag(geometryBuffers.dynamicIndices, false);

    if (badFlags)
    {
        warnedBufferFlags = true;
        LogMessage(print, "Warning: RHI: a shadow map geometry buffer lacks the "
                          "isVertexBuffer/isIndexBuffer flag (and the VkBuffer behind it the "
                          "vertex/index usage bits), so the bind breaks the usage VUIDs");
    }
}

void RhiShadowMapPass::RenderDirectUncached(nvrhi::ICommandList *pCommandList,
                                            const GeometryBuffers &geometryBuffers)
{
    pCommandList->clearDepthStencilTexture(
        depthTexture, nvrhi::AllSubresources, true, DEPTH_CLEAR_VALUE, false, 0);
    RecordBatchList(pCommandList, framebuffer, nonMovableDraws,
                    geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordBatchList(pCommandList, framebuffer, instancedDraws,
                    geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordBatchList(pCommandList, framebuffer, movableStaticDraws,
                    geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordBatchList(pCommandList, framebuffer, dynamicDraws,
                    geometryBuffers.dynamicVertices, geometryBuffers.dynamicIndices);
    depthMatchesStaticOnly = false;
}

void RhiShadowMapPass::RenderUsingStaticCache(nvrhi::ICommandList *pCommandList,
                                              const GeometryBuffers &geometryBuffers,
                                              const float viewProjection[16])
{
    const bool staticCacheHit =
        staticDepthValid &&
        AreMatricesEqual(cachedStaticVP.data(), viewProjection) &&
        cachedStaticVertices == geometryBuffers.staticVertices &&
        cachedStaticIndices == geometryBuffers.staticIndices;

    if (!staticCacheHit)
    {
        pCommandList->clearDepthStencilTexture(
            staticDepthTexture, nvrhi::AllSubresources, true, DEPTH_CLEAR_VALUE, false, 0);
        RecordBatchList(pCommandList, staticFramebuffer, nonMovableDraws,
                        geometryBuffers.staticVertices, geometryBuffers.staticIndices);
        pCommandList->setTextureState(
            staticDepthTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::CopySource);
        pCommandList->commitBarriers();

        std::memcpy(cachedStaticVP.data(), viewProjection, sizeof(cachedStaticVP));
        cachedStaticVertices = geometryBuffers.staticVertices;
        cachedStaticIndices = geometryBuffers.staticIndices;
        staticDepthValid = true;
        depthMatchesStaticOnly = false;
        ++staticCacheBuildCount;
    }

    if (instancedDraws.empty() && movableStaticDraws.empty() && dynamicDraws.empty())
    {
        if (!depthMatchesStaticOnly)
        {
            pCommandList->copyTexture(depthTexture, nvrhi::TextureSlice(),
                                      staticDepthTexture, nvrhi::TextureSlice());
            depthMatchesStaticOnly = true;
        }
        return;
    }

    pCommandList->copyTexture(depthTexture, nvrhi::TextureSlice(),
                              staticDepthTexture, nvrhi::TextureSlice());
    RecordBatchList(pCommandList, framebuffer, instancedDraws,
                    geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordBatchList(pCommandList, framebuffer, movableStaticDraws,
                    geometryBuffers.staticVertices, geometryBuffers.staticIndices);
    RecordBatchList(pCommandList, framebuffer, dynamicDraws,
                    geometryBuffers.dynamicVertices, geometryBuffers.dynamicIndices);
    depthMatchesStaticOnly = false;
}

bool RhiShadowMapPass::Render(nvrhi::ICommandList *pCommandList,
                              const RenderInputs &inputs,
                              float outViewProjection[16],
                              float *outDepthScale)
{
    if (!HasRequiredRenderPointers(inputs.sunDirection, inputs.aabbMin, inputs.aabbMax,
                                   outViewProjection, outDepthScale))
    {
        assert(0);
        return false;
    }

    ComputeSunViewProjection(inputs.sunDirection, inputs.aabbMin, inputs.aabbMax,
                             outViewProjection, outDepthScale);
    std::memcpy(lastViewProjection.data(), outViewProjection, sizeof(lastViewProjection));
    lastDepthScale = *outDepthScale;

    UpdateDrawLists(inputs.staticCollector, inputs.dynamicCollector, inputs.instancedDraws);

    const std::span<const DrawBatch> staticCheckSpan =
        FirstNonEmptySpan(nonMovableDraws, instancedDraws, movableStaticDraws);
    if (staticCheckSpan.empty() && dynamicDraws.empty())
    {
        return false;
    }

    if (!created || pCommandList == nullptr)
    {
        LogMessage(print, "Warning: RHI: the shadow map pass is not created, the shadow map is skipped");
        return false;
    }

    if (!ValidateGeometryBuffers(staticCheckSpan, dynamicDraws, inputs.geometryBuffers))
    {
        return false;
    }

    WarnMissingBufferUsageFlags(inputs.geometryBuffers);

    if (nonMovableDraws.empty() || !EnsureStaticCacheResources())
    {
        RenderDirectUncached(pCommandList, inputs.geometryBuffers);
    }
    else
    {
        RenderUsingStaticCache(pCommandList, inputs.geometryBuffers, outViewProjection);
    }

    pCommandList->setTextureState(
        depthTexture, nvrhi::AllSubresources,
        nvrhi::ResourceStates::NonPixelShaderResource | nvrhi::ResourceStates::DepthRead);
    renderedOnce = true;

    return true;
}

void RhiShadowMapPass::ComputeShadowViewProjection(const float sunDirection[3],
                                                   const float aabbMin[3],
                                                   const float aabbMax[3],
                                                   float outViewProjection[16],
                                                   float *outDepthScale)
{
    if (sunDirection == nullptr || aabbMin == nullptr || aabbMax == nullptr ||
        outViewProjection == nullptr || outDepthScale == nullptr)
    {
        return;
    }

    ComputeSunViewProjection(sunDirection, aabbMin, aabbMax, outViewProjection, outDepthScale);
}

bool RhiShadowMapPass::RenderBatches(nvrhi::ICommandList *pCommandList,
                                     const BatchRenderInputs &inputs,
                                     float outViewProjection[16],
                                     float *outDepthScale)
{
    if (!HasRequiredRenderPointers(inputs.sunDirection, inputs.aabbMin, inputs.aabbMax,
                                   outViewProjection, outDepthScale))
    {
        assert(0);
        return false;
    }

    ComputeSunViewProjection(inputs.sunDirection, inputs.aabbMin, inputs.aabbMax,
                             outViewProjection, outDepthScale);
    std::memcpy(lastViewProjection.data(), outViewProjection, sizeof(lastViewProjection));
    lastDepthScale = *outDepthScale;

    const std::span<const DrawBatch> staticCheckSpan =
        FirstNonEmptySpan(inputs.staticBatches, inputs.instancedBatches, {});
    if (staticCheckSpan.empty() && inputs.dynamicBatches.empty())
    {
        return false;
    }

    if (!created || pCommandList == nullptr)
    {
        LogMessage(print, "Warning: RHI: the shadow map pass is not created, the shadow map is skipped");
        return false;
    }

    if (!ValidateGeometryBuffers(staticCheckSpan, inputs.dynamicBatches, inputs.geometryBuffers))
    {
        return false;
    }

    WarnMissingBufferUsageFlags(inputs.geometryBuffers);

    if (inputs.useStaticCache && !inputs.staticBatches.empty() && EnsureStaticCacheResources())
    {
        UpdateDrawListsFromBatches(inputs);
        RenderUsingStaticCache(pCommandList, inputs.geometryBuffers, outViewProjection);
    }
    else
    {
        pCommandList->clearDepthStencilTexture(
            depthTexture, nvrhi::AllSubresources, true, DEPTH_CLEAR_VALUE, false, 0);

        RecordBatchList(pCommandList, framebuffer, inputs.staticBatches,
                        inputs.geometryBuffers.staticVertices, inputs.geometryBuffers.staticIndices);
        RecordBatchList(pCommandList, framebuffer, inputs.instancedBatches,
                        inputs.geometryBuffers.staticVertices, inputs.geometryBuffers.staticIndices);
        RecordBatchList(pCommandList, framebuffer, inputs.dynamicBatches,
                        inputs.geometryBuffers.dynamicVertices, inputs.geometryBuffers.dynamicIndices);
        depthMatchesStaticOnly = false;
    }

    pCommandList->setTextureState(
        depthTexture, nvrhi::AllSubresources,
        nvrhi::ResourceStates::NonPixelShaderResource | nvrhi::ResourceStates::DepthRead);
    renderedOnce = true;

    return true;
}

void RhiShadowMapPass::RecordBatchList(nvrhi::ICommandList *pCommandList,
                                       nvrhi::IFramebuffer *pFramebuffer,
                                       std::span<const DrawBatch> batches,
                                       nvrhi::IBuffer *pVertexBuffer,
                                       nvrhi::IBuffer *pIndexBuffer)
{
    if (batches.empty())
    {
        return;
    }

    // Invert Y in NVRHI's D3D-style viewport so the Vulkan backend emits positive height (+4096),
    // matching the explicit Y negation in ShadowMap.vert.hlsl and UV mapping in CmGodRays.comp.hlsl.
    const float mapSize = static_cast<float>(SHADOW_MAP_SIZE);
    const nvrhi::Viewport viewport(0.0f, mapSize, mapSize, 0.0f, 0.0f, 1.0f);
    const nvrhi::Rect scissor(0, static_cast<int>(SHADOW_MAP_SIZE), 0, static_cast<int>(SHADOW_MAP_SIZE));

    nvrhi::GraphicsState state;
    state.pipeline = pipeline;
    state.framebuffer = pFramebuffer;
    state.viewport.addViewport(viewport);
    state.viewport.addScissorRect(scissor);
    state.addVertexBuffer(nvrhi::VertexBufferBinding().setBuffer(pVertexBuffer).setSlot(0).setOffset(0));
    if (pIndexBuffer != nullptr)
    {
        state.setIndexBuffer(nvrhi::IndexBufferBinding()
                                 .setBuffer(pIndexBuffer)
                                 .setFormat(nvrhi::Format::R32_UINT)
                                 .setOffset(0));
    }

    pCommandList->setGraphicsState(state);

    ShadowMapPushBlock push = {};
    std::memcpy(push.viewProjection, lastViewProjection.data(), sizeof(push.viewProjection));

    for (const DrawBatch &batch : batches)
    {
        std::memcpy(push.model, batch.model, sizeof(push.model));
        pCommandList->setPushConstants(&push, sizeof(push));

        nvrhi::DrawArguments args;
        if (batch.indexCount > 0u)
        {
            args.vertexCount = batch.indexCount;
            args.startIndexLocation = batch.firstIndex;
            args.startVertexLocation = batch.baseVertex;
            pCommandList->drawIndexed(args);
        }
        else
        {
            args.vertexCount = batch.vertexCount;
            args.startVertexLocation = batch.baseVertex;
            pCommandList->draw(args);
        }
    }
}

nvrhi::ITexture *RhiShadowMapPass::GetTexture() const
{
    return depthTexture.Get();
}

nvrhi::ISampler *RhiShadowMapPass::GetSampler() const
{
    return shadowSampler.Get();
}

} // namespace qray
