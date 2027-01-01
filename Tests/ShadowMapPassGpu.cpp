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

#include "VulkanTestContext.h"
#include "Generated/ShaderCommonC.h"
#include "RHI/RhiResources.h"
#include "RHI/RhiShadowMapPass.h"

#include <qray/qray.h>

#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <stdexcept>
#include <string>
#include <vector>

namespace
{

qray::ShVertex MakeVertex(float x, float y, float z)
{
    qray::ShVertex v = {};
    v.posX = x;
    v.posY = y;
    v.posZ = z;
    return v;
}

void MakeTranslationMatrix(float tx, float ty, float tz, float outModel[16])
{
    std::memset(outModel, 0, sizeof(float) * 16u);
    outModel[0] = 1.0f;
    outModel[5] = 1.0f;
    outModel[10] = 1.0f;
    outModel[12] = tx;
    outModel[13] = ty;
    outModel[14] = tz;
    outModel[15] = 1.0f;
}

nvrhi::BufferHandle CreateGpuBuffer(nvrhi::IDevice *device,
                                    uint64_t byteSize,
                                    bool isVertex,
                                    bool isIndex,
                                    const char *debugName)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.isVertexBuffer = isVertex;
    desc.isIndexBuffer = isIndex;
    desc.initialState = isVertex ? nvrhi::ResourceStates::VertexBuffer : nvrhi::ResourceStates::IndexBuffer;
    desc.keepInitialState = true;
    return qray::rhi::createBuffer(device, desc, debugName);
}

void VerifyPassResources(const qray::RhiShadowMapPass &pass)
{
    nvrhi::ITexture *tex = pass.GetTexture();
    nvrhi::ISampler *sampler = pass.GetSampler();
    Require(tex != nullptr && sampler != nullptr, "Shadow map texture/sampler must be non-null");

    const nvrhi::TextureDesc &td = tex->getDesc();
    Require(td.dimension == nvrhi::TextureDimension::Texture2D, "Shadow map must be Texture2D");
    Require(td.format == nvrhi::Format::D32, "Shadow map format must be D32");
    Require(td.width == qray::RhiShadowMapPass::SHADOW_MAP_SIZE &&
                td.height == qray::RhiShadowMapPass::SHADOW_MAP_SIZE,
            "Shadow map dimensions must be 4096x4096");
    Require(td.mipLevels == 1u && td.arraySize == 1u, "Shadow map must have 1 mip and 1 array layer");
    Require(td.isShaderResource && td.isRenderTarget, "Shadow map must be SRV and render target");

    const nvrhi::SamplerDesc &sd = sampler->getDesc();
    Require(sd.reductionType == nvrhi::SamplerReductionType::Minimum,
            "Shadow map sampler must use MIN reduction");
    Require(sd.minFilter && sd.magFilter && !sd.mipFilter,
            "Shadow map sampler must use linear min/mag and nearest mip");
    Require(sd.addressU == nvrhi::SamplerAddressMode::ClampToBorder &&
                sd.addressV == nvrhi::SamplerAddressMode::ClampToBorder &&
                sd.addressW == nvrhi::SamplerAddressMode::ClampToBorder,
            "Shadow map sampler must clamp to border");
    Require(sd.borderColor == nvrhi::Color(1.0f, 1.0f, 1.0f, 1.0f),
            "Shadow map sampler border color must be opaque white");
}

float ReadDepthTexel(const uint8_t *mapped, size_t rowPitch, uint32_t x, uint32_t y)
{
    float depth = 0.0f;
    std::memcpy(&depth, mapped + static_cast<size_t>(y) * rowPitch + static_cast<size_t>(x) * sizeof(float),
                sizeof(float));
    return depth;
}

void VerifyStaticCacheInstancedOverlay(qray::RhiShadowMapPass &pass,
                                       nvrhi::IDevice *device,
                                       nvrhi::ICommandList *cmd,
                                       nvrhi::IStagingTexture *staging,
                                       const qray::RhiShadowMapPass::GeometryBuffers &geomBufs,
                                       const qray::RhiShadowMapPass::DrawBatch &staticBatch)
{
    const float sunDown[3] = {0.0f, 0.0f, -1.0f};
    const float aabbMin[3] = {-10.0f, -10.0f, -10.0f};
    const float aabbMax[3] = {10.0f, 10.0f, 10.0f};

    qray::RhiShadowMapPass::DrawBatch instancedA = {};
    MakeTranslationMatrix(-7.0f, 0.0f, 5.0f, instancedA.model);
    instancedA.indexCount = 3u;
    instancedA.vertexCount = 3u;

    qray::RhiShadowMapPass::DrawBatch instancedB = {};
    MakeTranslationMatrix(0.0f, -7.0f, 4.0f, instancedB.model);
    instancedB.indexCount = 3u;
    instancedB.vertexCount = 3u;

    const std::array<qray::RhiShadowMapPass::DrawBatch, 1> staticBatches = {staticBatch};
    const std::array<qray::RhiShadowMapPass::DrawBatch, 1> instBatchesA = {instancedA};
    const std::array<qray::RhiShadowMapPass::DrawBatch, 1> instBatchesB = {instancedB};

    auto renderAndSample = [&](const qray::RhiShadowMapPass::BatchRenderInputs &inputs,
                               float &outStatic, float &outPosA, float &outPosB) {
        float vp[16] = {};
        float depthScale = 0.0f;
        cmd->open();
        Require(pass.RenderBatches(cmd, inputs, vp, &depthScale), "Cached RenderBatches failed");
        cmd->copyTexture(staging, nvrhi::TextureSlice(), pass.GetTexture(), nvrhi::TextureSlice());
        cmd->close();
        device->executeCommandList(cmd);
        Require(device->waitForIdle(), "waitForIdle failed in static cache regression");

        size_t rowPitch = 0;
        const auto *mapped = static_cast<const uint8_t *>(
            device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
        Require(mapped != nullptr, "mapStagingTexture failed in static cache regression");
        outStatic = ReadDepthTexel(mapped, rowPitch, 2457u, 1638u);
        outPosA = ReadDepthTexel(mapped, rowPitch, 2457u, 3072u);
        outPosB = ReadDepthTexel(mapped, rowPitch, 1024u, 1638u);
        device->unmapStagingTexture(staging);
    };

    qray::RhiShadowMapPass::BatchRenderInputs inputs = {};
    inputs.sunDirection = sunDown;
    inputs.aabbMin = aabbMin;
    inputs.aabbMax = aabbMax;
    inputs.staticBatches = staticBatches;
    inputs.instancedBatches = instBatchesA;
    inputs.geometryBuffers = geomBufs;
    inputs.useStaticCache = true;
    inputs.staticGeneration = 1u;

    const uint64_t buildsBefore = pass.GetStaticCacheBuildCount();
    float s = 0.0f, a = 0.0f, b = 0.0f;

    // Frame 1: builds static cache once (static triangle only) and overlays instanced A.
    renderAndSample(inputs, s, a, b);
    Require(pass.GetStaticCacheBuildCount() == buildsBefore + 1u,
            "Frame 1 must build the static shadow map cache");
    Require(std::fabs(s - 0.5f) < 1e-3f, "Cache frame 1 static depth expected ~0.5");
    Require(std::fabs(a - 0.25f) < 1e-3f, "Cache frame 1 instanced A depth expected ~0.25");
    Require(std::fabs(b - 1.0f) < 1e-5f, "Cache frame 1 pos B expected clear 1.0");

    // Frame 2: moving instanced caster to B must reuse static cache without rebuilding it.
    inputs.instancedBatches = instBatchesB;
    renderAndSample(inputs, s, a, b);
    Require(pass.GetStaticCacheBuildCount() == buildsBefore + 1u,
            "Moving instancedDraws must NOT rebuild the static shadow map cache");
    Require(std::fabs(s - 0.5f) < 1e-3f, "Cache frame 2 static depth expected ~0.5");
    Require(std::fabs(a - 1.0f) < 1e-5f,
            "Cache frame 2 old instanced A position must be cleared (not baked into static cache), got " +
                std::to_string(a));
    Require(std::fabs(b - 0.30f) < 1e-3f,
            "Cache frame 2 moved instanced B depth expected ~0.30, got " + std::to_string(b));

    // Frame 3: removing instanced caster must restore static-only depth via early-out without rebuild.
    inputs.instancedBatches = {};
    renderAndSample(inputs, s, a, b);
    Require(pass.GetStaticCacheBuildCount() == buildsBefore + 1u,
            "Clearing instancedDraws must NOT rebuild the static shadow map cache");
    Require(std::fabs(s - 0.5f) < 1e-3f, "Cache frame 3 static depth expected ~0.5");
    Require(std::fabs(b - 1.0f) < 1e-5f, "Cache frame 3 cleared pos B expected 1.0");

    // Frame 4: bumping staticGeneration must rebuild the static cache.
    inputs.staticGeneration = 2u;
    renderAndSample(inputs, s, a, b);
    Require(pass.GetStaticCacheBuildCount() == buildsBefore + 2u,
            "Changing staticGeneration must rebuild the static shadow map cache");

    // Frame 5: Render() with no non-movable draws and only instancedDraws must take uncached path.
    qray::VertexCollector::GeometryDrawInfo instDraw = {};
    MakeTranslationMatrix(0.0f, -7.0f, 4.0f, instDraw.model);
    instDraw.indexCount = 3u;
    instDraw.vertexCount = 3u;
    std::vector<qray::VertexCollector::GeometryDrawInfo> instVec = {instDraw};

    qray::RhiShadowMapPass::RenderInputs renderInputs = {};
    renderInputs.sunDirection = sunDown;
    renderInputs.aabbMin = aabbMin;
    renderInputs.aabbMax = aabbMax;
    renderInputs.geometryBuffers = geomBufs;
    renderInputs.instancedDraws = &instVec;

    float vp[16] = {};
    float depthScale = 0.0f;
    cmd->open();
    Require(pass.Render(cmd, renderInputs, vp, &depthScale), "Instanced-only Render failed");
    cmd->copyTexture(staging, nvrhi::TextureSlice(), pass.GetTexture(), nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "waitForIdle failed in instanced-only Render");
    Require(pass.GetStaticCacheBuildCount() == buildsBefore + 2u,
            "Instanced-only Render must NOT build the static shadow map cache");

    size_t rowPitch = 0;
    const auto *mapped = static_cast<const uint8_t *>(
        device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
    Require(mapped != nullptr, "mapStagingTexture failed in instanced-only Render");
    const float directB = ReadDepthTexel(mapped, rowPitch, 1024u, 1638u);
    device->unmapStagingTexture(staging);
    Require(std::fabs(directB - 0.30f) < 1e-3f,
            "Instanced-only Render pos B depth expected ~0.30, got " + std::to_string(directB));
}

void RunShadowMapGpuVerification(const char *shaderFolder)
{
    VulkanTestContext gpu;
    nvrhi::IDevice *device = gpu.context.GetDevice();
    Require(device != nullptr, "Expected valid NVRHI device");

    auto print = [&gpu](const char *msg) {
        std::fprintf(stderr, "%s\n", msg);
        if (std::strstr(msg, "ERROR") != nullptr)
        {
            ++gpu.errors;
        }
    };

    qray::RhiShadowMapPass uncreatedFailure;
    Require(!uncreatedFailure.Create(nullptr, shaderFolder, print),
            "Create with null device must fail cleanly");

    qray::RhiShadowMapPass pass;
    Require(pass.Create(device, shaderFolder, print), "RhiShadowMapPass::Create failed");
    Require(pass.IsCreated(), "Pass must report created");
    VerifyPassResources(pass);

    // Static vertices:
    //  [0..2] CCW in framebuffer space -> visible at z = 0.0 (expected depth = 0.5).
    //  [3..5] CW in framebuffer space -> front-face culled (expected background depth = 1.0).
    const std::array<qray::ShVertex, 6> staticVerts = {
        MakeVertex(0.5f, 0.5f, 0.0f),
        MakeVertex(0.5f, 6.5f, 0.0f),
        MakeVertex(6.5f, 0.5f, 0.0f),
        MakeVertex(-0.5f, -0.5f, -2.0f),
        MakeVertex(-6.5f, -0.5f, -2.0f),
        MakeVertex(-0.5f, -6.5f, -2.0f),
    };
    const std::array<uint32_t, 6> staticIndices = {0u, 1u, 2u, 3u, 4u, 5u};

    // Dynamic non-indexed triangle translated by (-7, 0, 5) into [-6.5, -0.5] x [0.5, 6.5] at z = 5.0
    // (expected depth = 0.25).
    const std::array<qray::ShVertex, 3> dynamicVerts = {
        MakeVertex(0.5f, 0.5f, 0.0f),
        MakeVertex(0.5f, 6.5f, 0.0f),
        MakeVertex(6.5f, 0.5f, 0.0f),
    };

    auto staticVb = CreateGpuBuffer(device, sizeof(staticVerts), true, false, "ShadowStaticVB");
    auto staticIb = CreateGpuBuffer(device, sizeof(staticIndices), false, true, "ShadowStaticIB");
    auto dynamicVb = CreateGpuBuffer(device, sizeof(dynamicVerts), true, false, "ShadowDynamicVB");
    Require(staticVb != nullptr && staticIb != nullptr && dynamicVb != nullptr,
            "Failed to allocate shadow test geometry buffers");

    nvrhi::TextureDesc stageDesc = pass.GetTexture()->getDesc();
    stageDesc.isRenderTarget = false;
    stageDesc.isShaderResource = false;
    stageDesc.keepInitialState = false;
    auto staging = device->createStagingTexture(stageDesc, nvrhi::CpuAccessMode::Read);
    Require(staging != nullptr, "Failed to create D32 staging texture");

    qray::RhiShadowMapPass::DrawBatch staticBatch = {};
    MakeTranslationMatrix(0.0f, 0.0f, 0.0f, staticBatch.model);
    staticBatch.indexCount = 6u;
    staticBatch.vertexCount = 6u;

    qray::RhiShadowMapPass::DrawBatch dynamicBatch = {};
    MakeTranslationMatrix(-7.0f, 0.0f, 5.0f, dynamicBatch.model);
    dynamicBatch.vertexCount = 3u;

    const std::array<qray::RhiShadowMapPass::DrawBatch, 1> staticBatches = {staticBatch};
    const std::array<qray::RhiShadowMapPass::DrawBatch, 1> dynamicBatches = {dynamicBatch};

    const float sunDown[3] = {0.0f, 0.0f, -1.0f};
    const float aabbMin[3] = {-10.0f, -10.0f, -10.0f};
    const float aabbMax[3] = {10.0f, 10.0f, 10.0f};

    qray::RhiShadowMapPass::BatchRenderInputs batchInputs = {};
    batchInputs.sunDirection = sunDown;
    batchInputs.aabbMin = aabbMin;
    batchInputs.aabbMax = aabbMax;
    batchInputs.staticBatches = staticBatches;
    batchInputs.dynamicBatches = dynamicBatches;
    batchInputs.geometryBuffers.staticVertices = staticVb;
    batchInputs.geometryBuffers.staticIndices = staticIb;
    batchInputs.geometryBuffers.dynamicVertices = dynamicVb;

    auto cmd = device->createCommandList();
    cmd->open();
    qray::rhi::writeBuffer(cmd, staticVb, staticVerts.data(), sizeof(staticVerts));
    qray::rhi::writeBuffer(cmd, staticIb, staticIndices.data(), sizeof(staticIndices));
    qray::rhi::writeBuffer(cmd, dynamicVb, dynamicVerts.data(), sizeof(dynamicVerts));

    float vp[16] = {};
    float depthScale = 0.0f;
    Require(pass.RenderBatches(cmd, batchInputs, vp, &depthScale), "RenderBatches failed");
    Require(std::fabs(depthScale - 20.0f) < 1e-4f, "Unexpected depthScale for [-10, 10] AABB");

    cmd->copyTexture(staging, nvrhi::TextureSlice(), pass.GetTexture(), nvrhi::TextureSlice());
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "waitForIdle failed after first pass");

    size_t rowPitch = 0;
    const auto *mapped = static_cast<const uint8_t *>(
        device->mapStagingTexture(staging, nvrhi::TextureSlice(), nvrhi::CpuAccessMode::Read, &rowPitch));
    Require(mapped != nullptr, "mapStagingTexture failed");

    const float clearDepth = ReadDepthTexel(mapped, rowPitch, 16u, 16u);
    const float staticDepth = ReadDepthTexel(mapped, rowPitch, 2457u, 1638u);
    const float culledDepth = ReadDepthTexel(mapped, rowPitch, 1638u, 2457u);
    const float dynamicDepth = ReadDepthTexel(mapped, rowPitch, 2457u, 3072u);
    device->unmapStagingTexture(staging);

    Require(std::fabs(clearDepth - 1.0f) < 1e-5f,
            "Cleared corner texel expected 1.0, got " + std::to_string(clearDepth));
    Require(std::fabs(staticDepth - 0.5f) < 1e-3f,
            "Static indexed triangle expected depth ~0.5, got " + std::to_string(staticDepth));
    Require(std::fabs(culledDepth - 1.0f) < 1e-5f,
            "Clockwise front-face triangle should be culled (1.0), got " + std::to_string(culledDepth));
    Require(std::fabs(dynamicDepth - 0.25f) < 1e-3f,
            "Dynamic translated triangle expected depth ~0.25, got " + std::to_string(dynamicDepth));

    // Exercise a second submission with an oblique sun to verify state-tracking reuse.
    const float obliqueSun[3] = {-0.3f, 0.4f, -0.85f};
    batchInputs.sunDirection = obliqueSun;
    cmd->open();
    Require(pass.RenderBatches(cmd, batchInputs, vp, &depthScale), "Oblique RenderBatches failed");
    cmd->close();
    device->executeCommandList(cmd);
    Require(device->waitForIdle(), "waitForIdle failed after second pass");

    VerifyStaticCacheInstancedOverlay(pass, device, cmd, staging, batchInputs.geometryBuffers, staticBatch);

    Require(gpu.errors.load() == 0u,
            "Vulkan validation reported " + std::to_string(gpu.errors.load()) + " error(s)");
}

} // namespace

int main(int argc, char **argv)
{
    if (argc < 2)
    {
        std::fprintf(stderr, "usage: %s <shader-folder-with-ShadowMap.vert.spv>\n", argv[0]);
        return 1;
    }

    try
    {
        RunShadowMapGpuVerification(argv[1]);
        std::puts("ShadowMapPassGpu: all checks passed");
        return 0;
    }
    catch (const std::exception &ex)
    {
        std::fprintf(stderr, "ShadowMapPassGpu FAILED: %s\n", ex.what());
        return 1;
    }
}
