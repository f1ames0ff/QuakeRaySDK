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

#include "RhiWaterMurkPass.h"

#include "RhiFrameContext.h"
#include "RhiLightSetAccess.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <string>

namespace qray
{

namespace
{

constexpr const char *CLASSIFY_SHADER_FILE_NAME = "CmWaterMurkClassify.comp.spv";
constexpr const char *SHADER_FILE_NAME = "CmWaterMurk.comp.spv";
constexpr const char *INDIRECT_SHADER_FILE_NAME = "CmWaterMurkIndirect.comp.spv";
constexpr const char *UPSAMPLE_SHADER_FILE_NAME = "CmWaterMurkUpsample.comp.spv";
constexpr float kTeleportResetDistanceSq = 64.0f;

constexpr FramebufferImageIndex MURK_FB_IMAGES[RhiWaterMurkPass::FB_INPUT_COUNT] = {
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_VIEW_DIRECTION,
    FB_IMAGE_INDEX_THROUGHPUT,
    FB_IMAGE_INDEX_Q2_GOD_RAYS_THROUGHPUT_DIST,
    FB_IMAGE_INDEX_IS_SKY,
    FB_IMAGE_INDEX_Q2_FOG_ACCUM,
};

constexpr const char *MURK_FB_NAMES[RhiWaterMurkPass::FB_INPUT_COUNT] = {
    "RhiWaterMurkPass surface position",
    "RhiWaterMurkPass view direction",
    "RhiWaterMurkPass throughput",
    "RhiWaterMurkPass godrays dist",
    "RhiWaterMurkPass is sky",
    "RhiWaterMurkPass fog accum",
};

void LogMessage(const RhiWaterMurkPass::PrintFunction &print, const std::string &msg)
{
    if (print)
    {
        print(msg.c_str());
    }
}

nvrhi::VulkanBindingOffsets DirectRawOffsets()
{
    return nvrhi::VulkanBindingOffsets()
        .setShaderResourceOffset(0u)
        .setSamplerOffset(0u)
        .setConstantBufferOffset(0u)
        .setUnorderedAccessViewOffset(0u);
}

std::string BuildShaderPath(const char *folder, const char *fileName)
{
    std::string path = (folder != nullptr) ? std::string(folder) : std::string();
    if (!path.empty() && path.back() != '/' && path.back() != '\\')
    {
        path.push_back('/');
    }
    path += fileName;
    return path;
}

bool ValidateCreateInputs(const RhiWaterMurkPass::CreateDesc &desc)
{
    return desc.device != nullptr &&
           desc.frameContext != nullptr &&
           desc.textureTable != nullptr &&
           desc.primaryPass != nullptr &&
           desc.directPass != nullptr &&
           desc.shaderFolderPath != nullptr &&
           desc.shaderFolderPath[0] != '\0' &&
           desc.primaryPass->GetTlasLayout() != nullptr &&
           desc.primaryPass->GetUniformLayout() != nullptr &&
           desc.primaryPass->GetRayStatsLayout() != nullptr &&
           desc.primaryPass->GetRayStatsSet(0) != nullptr &&
           desc.textureTable->GetLayout() != nullptr &&
           desc.directPass->GetLightLayout(rhi::LightSetConsumer::WaterMurk) != nullptr;
}

bool IsAboveWaterMurkActive(const ShGlobalUniform *uniform)
{
    if (uniform == nullptr ||
        (uniform->debugShowFlags & ~static_cast<uint32_t>(DEBUG_SHOW_FLAG_RAY_STATS)) != 0u ||
        uniform->reflectRefractMaxDepth == 0u)
    {
        return false;
    }

    if (uniform->cameraMediaType == MEDIA_TYPE_WATER || uniform->cameraMediaType == MEDIA_TYPE_ACID)
    {
        return false;
    }

    const float intensity = uniform->transparencyFroxelBlendParams[1];
    const float density = uniform->transparencyFroxelBlendParams[2];
    return std::isfinite(intensity) && intensity > 1e-4f &&
           std::isfinite(density) && density > 1e-4f;
}

bool CameraTeleported(const float curPos[4],
                      const std::array<float, 3u> &prevPos,
                      bool hasPrevPos)
{
    if (!hasPrevPos)
    {
        return true;
    }

    const float dx = curPos[0] - prevPos[0];
    const float dy = curPos[1] - prevPos[1];
    const float dz = curPos[2] - prevPos[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    return !std::isfinite(distSq) || distSq > kTeleportResetDistanceSq;
}

nvrhi::TextureHandle CreateHistoryTarget(nvrhi::IDevice *device,
                                         nvrhi::Format format,
                                         uint32_t width,
                                         uint32_t height,
                                         const std::string &debugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.width = width;
    desc.height = height;
    desc.depth = 1u;
    desc.mipLevels = 1u;
    desc.arraySize = 1u;
    desc.format = format;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = debugName;
    return rhi::createTexture(device, desc, desc.debugName);
}

struct MurkSetKeys
{
    uint32_t writeIndex = 0u;
    nvrhi::IBuffer *cb = nullptr;
    nvrhi::IBuffer *bboxState = nullptr;
    nvrhi::IBuffer *indirectArgs = nullptr;
    nvrhi::IBuffer *activeTiles = nullptr;
    nvrhi::IBuffer *traceArgs = nullptr;
    nvrhi::ITexture *colorCur = nullptr;
    nvrhi::ITexture *guideCur = nullptr;
    nvrhi::ITexture *tileMaskCur = nullptr;
};

template <typename Target>
bool IsMurkSetCacheValid(const Target &target, const MurkSetKeys &keys)
{
    const uint32_t w = keys.writeIndex;
    return target.murkUniformRef == keys.cb &&
           target.bboxStateRef == keys.bboxState &&
           target.indirectArgsRef == keys.indirectArgs &&
           target.activeTilesRef == keys.activeTiles &&
           target.traceArgsRef == keys.traceArgs &&
           target.indirectSet != nullptr &&
           target.classifySets[w] != nullptr &&
           target.murkSets[w] != nullptr &&
           target.upsampleSets[w] != nullptr &&
           target.colorRefs[w] == keys.colorCur &&
           target.guideRefs[w] == keys.guideCur &&
           target.tileMaskRefs[w] == keys.tileMaskCur;
}

bool AreMurkHistoryTexturesReady(const nvrhi::TextureHandle *colorTex,
                                 const nvrhi::TextureHandle *guideTex,
                                 const nvrhi::TextureHandle *tileMaskTex)
{
    return colorTex[0] != nullptr && colorTex[1] != nullptr &&
           guideTex[0] != nullptr && guideTex[1] != nullptr &&
           tileMaskTex[0] != nullptr && tileMaskTex[1] != nullptr;
}

bool AreMurkSetInputsReady(const MurkSetKeys &keys,
                           nvrhi::ITexture *colorPrev,
                           nvrhi::ITexture *guidePrev,
                           nvrhi::ITexture *tileMaskPrev)
{
    return keys.cb != nullptr && keys.bboxState != nullptr && keys.indirectArgs != nullptr &&
           keys.activeTiles != nullptr && keys.traceArgs != nullptr &&
           keys.colorCur != nullptr && keys.guideCur != nullptr && keys.tileMaskCur != nullptr &&
           colorPrev != nullptr && guidePrev != nullptr && tileMaskPrev != nullptr;
}

template <typename Ctx, typename Target>
void RetireMurkSlotSets(Ctx *frameContext, Target &target, uint32_t writeIndex)
{
    if (target.classifySets[writeIndex] != nullptr)
    {
        frameContext->Retire(target.classifySets[writeIndex]);
        target.classifySets[writeIndex] = nullptr;
    }
    if (target.murkSets[writeIndex] != nullptr)
    {
        frameContext->Retire(target.murkSets[writeIndex]);
        target.murkSets[writeIndex] = nullptr;
    }
    if (target.upsampleSets[writeIndex] != nullptr)
    {
        frameContext->Retire(target.upsampleSets[writeIndex]);
        target.upsampleSets[writeIndex] = nullptr;
    }
}

} // namespace

WaterMurkGrid ComputeWaterMurkGrid(uint32_t fullWidth, uint32_t fullHeight)
{
    WaterMurkGrid grid;
    if (fullWidth == 0u || fullHeight == 0u)
    {
        return grid;
    }

    grid.fullWidth = fullWidth;
    grid.fullHeight = fullHeight;
    grid.sep = 0u;
    grid.oddWidth = fullWidth;
    grid.halfOddWidth = std::max(1u, (fullWidth + 3u) / 4u);
    grid.halfHeight = std::max(1u, (fullHeight + 3u) / 4u);
    return grid;
}

RhiWaterMurkPass::RhiWaterMurkPass() = default;

RhiWaterMurkPass::~RhiWaterMurkPass()
{
    Destroy();
}

bool RhiWaterMurkPass::CreateShadersAndLayouts(const char *shaderFolderPath)
{
    classifyShader = rhi::loadShader(
        device, BuildShaderPath(shaderFolderPath, CLASSIFY_SHADER_FILE_NAME),
        nvrhi::ShaderType::Compute, "RhiWaterMurkPass classify");
    computeShader = rhi::loadShader(
        device, BuildShaderPath(shaderFolderPath, SHADER_FILE_NAME),
        nvrhi::ShaderType::Compute, "RhiWaterMurkPass shader");
    indirectShader = rhi::loadShader(
        device, BuildShaderPath(shaderFolderPath, INDIRECT_SHADER_FILE_NAME),
        nvrhi::ShaderType::Compute, "RhiWaterMurkPass indirect");
    upsampleShader = rhi::loadShader(
        device, BuildShaderPath(shaderFolderPath, UPSAMPLE_SHADER_FILE_NAME),
        nvrhi::ShaderType::Compute, "RhiWaterMurkPass upsample");
    if (classifyShader == nullptr || computeShader == nullptr ||
        indirectShader == nullptr || upsampleShader == nullptr)
    {
        return false;
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(8u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(9u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(10u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(11u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(12u));
        classifyLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(8u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(9u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(10u));
        murkLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2u));
        indirectLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(8u));
        upsampleLayout = device->createBindingLayout(desc);
    }

    if (classifyLayout == nullptr || murkLayout == nullptr ||
        indirectLayout == nullptr || upsampleLayout == nullptr ||
        !cloudShadowBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create RhiWaterMurkPass binding layouts");
        return false;
    }

    return true;
}

bool RhiWaterMurkPass::CreatePipelines()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = classifyShader;
        desc.bindingLayouts = {
            classifyLayout,
            primaryPass->GetUniformLayout(),
        };
        classifyPipeline = rhi::createComputePipeline(device, desc, "RhiWaterMurkPass classify pipeline");
        if (classifyPipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterMurkPass classify pipeline");
            return false;
        }
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = computeShader;
        desc.bindingLayouts = {
            primaryPass->GetTlasLayout(),
            murkLayout,
            primaryPass->GetUniformLayout(),
            textureTable->GetLayout(),
            directPass->GetLightLayout(rhi::LightSetConsumer::WaterMurk),
            cloudShadowBinding.GetLayout(),
            primaryPass->GetRayStatsLayout(),
        };
        pipeline = rhi::createComputePipeline(device, desc, "RhiWaterMurkPass pipeline");
        if (pipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterMurkPass compute pipeline");
            return false;
        }
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = indirectShader;
        desc.bindingLayouts = {
            indirectLayout,
        };
        indirectPipeline = rhi::createComputePipeline(device, desc, "RhiWaterMurkPass indirect pipeline");
        if (indirectPipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterMurkPass indirect pipeline");
            return false;
        }
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = upsampleShader;
        desc.bindingLayouts = {
            upsampleLayout,
            primaryPass->GetUniformLayout(),
        };
        upsamplePipeline = rhi::createComputePipeline(device, desc, "RhiWaterMurkPass upsample pipeline");
        if (upsamplePipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterMurkPass upsample pipeline");
            return false;
        }
    }

    return true;
}

bool RhiWaterMurkPass::CreatePersistentResources()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        nvrhi::BufferDesc cbDesc;
        cbDesc.byteSize = sizeof(WaterMurkParams);
        cbDesc.isConstantBuffer = true;
        cbDesc.isVolatile = false;
        cbDesc.keepInitialState = true;
        cbDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        cbDesc.debugName = "RhiWaterMurkPass params " + std::to_string(f);
        paramsBuffers[f] = rhi::createBuffer(device, cbDesc, cbDesc.debugName);
        if (paramsBuffers[f] == nullptr)
        {
            return false;
        }

        nvrhi::BufferDesc bboxDesc;
        bboxDesc.byteSize = 10u * sizeof(uint32_t);
        bboxDesc.structStride = sizeof(uint32_t);
        bboxDesc.canHaveUAVs = true;
        bboxDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        bboxDesc.keepInitialState = true;
        bboxDesc.debugName = "RhiWaterMurkPass bbox state " + std::to_string(f);
        bboxStateBuffers[f] = rhi::createBuffer(device, bboxDesc, bboxDesc.debugName);
        if (bboxStateBuffers[f] == nullptr)
        {
            return false;
        }

        nvrhi::BufferDesc indDesc;
        indDesc.byteSize = 4u * sizeof(uint32_t);
        indDesc.structStride = sizeof(uint32_t);
        indDesc.canHaveUAVs = true;
        indDesc.isDrawIndirectArgs = true;
        indDesc.initialState = nvrhi::ResourceStates::IndirectArgument;
        indDesc.keepInitialState = true;
        indDesc.debugName = "RhiWaterMurkPass indirect args " + std::to_string(f);
        indirectArgsBuffers[f] = rhi::createBuffer(device, indDesc, indDesc.debugName);
        indDesc.debugName = "RhiWaterMurkPass trace args " + std::to_string(f);
        traceArgsBuffers[f] = rhi::createBuffer(device, indDesc, indDesc.debugName);
        if (indirectArgsBuffers[f] == nullptr || traceArgsBuffers[f] == nullptr)
        {
            return false;
        }

        bboxClearPending[f] = true;
    }
    return true;
}

bool RhiWaterMurkPass::Create(const CreateDesc &desc)
{
    Destroy();

    if (!ValidateCreateInputs(desc))
    {
        LogMessage(desc.print, "Warning: RHI: RhiWaterMurkPass missing required creation inputs");
        return false;
    }

    device = desc.device;
    frameContext = desc.frameContext;
    textureTable = desc.textureTable;
    primaryPass = desc.primaryPass;
    directPass = desc.directPass;
    print = desc.print;

    if (!CreateShadersAndLayouts(desc.shaderFolderPath) ||
        !CreatePipelines() ||
        !CreatePersistentResources())
    {
        Destroy();
        return false;
    }

    created = true;
    return true;
}

void RhiWaterMurkPass::RetireFrameTargetSets(FrameTarget &target)
{
    if (frameContext != nullptr)
    {
        for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
        {
            if (target.fbTextures[i] != nullptr)
            {
                frameContext->Retire(target.fbTextures[i]);
            }
        }
        for (uint32_t i = 0u; i < 2u; i++)
        {
            if (target.classifySets[i] != nullptr)
            {
                frameContext->Retire(target.classifySets[i]);
            }
            if (target.murkSets[i] != nullptr)
            {
                frameContext->Retire(target.murkSets[i]);
            }
            if (target.upsampleSets[i] != nullptr)
            {
                frameContext->Retire(target.upsampleSets[i]);
            }
        }
        if (target.indirectSet != nullptr)
        {
            frameContext->Retire(target.indirectSet);
        }
        if (target.tlasSet != nullptr)
        {
            frameContext->Retire(target.tlasSet);
        }
        if (target.uniformSet != nullptr)
        {
            frameContext->Retire(target.uniformSet);
        }
    }
    target = FrameTarget{};
}

void RhiWaterMurkPass::RetireHistoryTextures()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        RetireFrameTargetSets(targets[f]);
        if (frameContext != nullptr && activeTilesBuffers[f] != nullptr)
        {
            frameContext->Retire(activeTilesBuffers[f]);
        }
        activeTilesBuffers[f] = nullptr;
    }
    for (uint32_t i = 0u; i < 2u; i++)
    {
        if (frameContext != nullptr)
        {
            if (murkColorTextures[i] != nullptr)
            {
                frameContext->Retire(murkColorTextures[i]);
            }
            if (murkGuideTextures[i] != nullptr)
            {
                frameContext->Retire(murkGuideTextures[i]);
            }
            if (tileMaskTextures[i] != nullptr)
            {
                frameContext->Retire(tileMaskTextures[i]);
            }
        }
        murkColorTextures[i] = nullptr;
        murkGuideTextures[i] = nullptr;
        tileMaskTextures[i] = nullptr;
    }
    targetWidth = 0u;
    targetHeight = 0u;
    historyClearPending = false;
    historyValid = false;
    hasPrevCameraPos = false;
}

void RhiWaterMurkPass::ReleaseTargets()
{
    RetireHistoryTextures();
}

void RhiWaterMurkPass::Destroy()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        targets[f] = FrameTarget{};
        paramsBuffers[f] = nullptr;
        bboxStateBuffers[f] = nullptr;
        indirectArgsBuffers[f] = nullptr;
        traceArgsBuffers[f] = nullptr;
        activeTilesBuffers[f] = nullptr;
        bboxClearPending[f] = false;
    }
    for (uint32_t i = 0u; i < 2u; i++)
    {
        murkColorTextures[i] = nullptr;
        murkGuideTextures[i] = nullptr;
        tileMaskTextures[i] = nullptr;
    }

    cloudShadowBinding = rhi::RhiCloudShadowBinding{};
    upsamplePipeline = nullptr;
    indirectPipeline = nullptr;
    classifyPipeline = nullptr;
    pipeline = nullptr;
    upsampleLayout = nullptr;
    indirectLayout = nullptr;
    classifyLayout = nullptr;
    murkLayout = nullptr;
    upsampleShader = nullptr;
    indirectShader = nullptr;
    classifyShader = nullptr;
    computeShader = nullptr;

    historyClearPending = false;
    historyValid = false;
    historyWriteIndex = 0u;
    frameCounter = 0u;
    targetWidth = 0u;
    targetHeight = 0u;
    prevCameraPos = {};
    hasPrevCameraPos = false;
    warnedMissingLightSet = false;

    device = nullptr;
    frameContext = nullptr;
    textureTable = nullptr;
    primaryPass = nullptr;
    directPass = nullptr;
    print = {};
    created = false;
}

void RhiWaterMurkPass::SetCloudShadow(nvrhi::ITexture *texture, nvrhi::ISampler *sampler)
{
    if (created)
    {
        cloudShadowBinding.SetTexture(texture, sampler);
    }
}

bool RhiWaterMurkPass::EnsureRenderTargets(uint32_t width, uint32_t height)
{
    const WaterMurkGrid grid = ComputeWaterMurkGrid(width, height);
    if (grid.oddWidth == 0u || grid.halfOddWidth == 0u || grid.halfHeight == 0u)
    {
        return false;
    }

    if (targetWidth == width && targetHeight == height &&
        AreMurkHistoryTexturesReady(murkColorTextures.data(), murkGuideTextures.data(),
                                    tileMaskTextures.data()) &&
        activeTilesBuffers[0] != nullptr)
    {
        return true;
    }

    RetireHistoryTextures();

    const uint32_t tileW = (grid.halfOddWidth + 7u) / 8u;
    const uint32_t tileH = (grid.halfHeight + 7u) / 8u;
    const uint32_t tileCount = std::max(1u, tileW * tileH);
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        nvrhi::BufferDesc tileDesc;
        tileDesc.byteSize = uint64_t(tileCount) * sizeof(uint32_t);
        tileDesc.structStride = sizeof(uint32_t);
        tileDesc.canHaveUAVs = true;
        tileDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
        tileDesc.keepInitialState = true;
        tileDesc.debugName = "RhiWaterMurkPass active tiles " + std::to_string(f);
        activeTilesBuffers[f] = rhi::createBuffer(device, tileDesc, tileDesc.debugName);
        if (activeTilesBuffers[f] == nullptr)
        {
            RetireHistoryTextures();
            return false;
        }
    }
    for (uint32_t i = 0u; i < 2u; i++)
    {
        murkColorTextures[i] = CreateHistoryTarget(
            device, nvrhi::Format::RGBA16_FLOAT, grid.halfOddWidth, grid.halfHeight,
            "RhiWaterMurkPass color " + std::to_string(i));
        murkGuideTextures[i] = CreateHistoryTarget(
            device, nvrhi::Format::RGBA32_FLOAT, grid.halfOddWidth, grid.halfHeight,
            "RhiWaterMurkPass guide " + std::to_string(i));
        tileMaskTextures[i] = CreateHistoryTarget(
            device, nvrhi::Format::R8_UINT, tileW, tileH,
            "RhiWaterMurkPass tile mask " + std::to_string(i));
        if (murkColorTextures[i] == nullptr || murkGuideTextures[i] == nullptr ||
            tileMaskTextures[i] == nullptr)
        {
            RetireHistoryTextures();
            return false;
        }
    }

    targetWidth = width;
    targetHeight = height;
    historyClearPending = true;
    historyValid = false;
    return true;
}

void RhiWaterMurkPass::ClearPendingResources(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    if (pCommandList == nullptr)
    {
        return;
    }

    if (historyClearPending)
    {
        const nvrhi::Color zero(0.0f, 0.0f, 0.0f, 0.0f);
        for (uint32_t i = 0u; i < 2u; i++)
        {
            if (murkColorTextures[i] != nullptr)
            {
                pCommandList->clearTextureFloat(murkColorTextures[i], nvrhi::AllSubresources, zero);
            }
            if (murkGuideTextures[i] != nullptr)
            {
                pCommandList->clearTextureFloat(murkGuideTextures[i], nvrhi::AllSubresources, zero);
            }
            if (tileMaskTextures[i] != nullptr)
            {
                pCommandList->clearTextureUInt(tileMaskTextures[i], nvrhi::AllSubresources, 0u);
            }
        }
        historyClearPending = false;
    }

    if (frameIndex < MAX_FRAMES_IN_FLIGHT && bboxClearPending[frameIndex])
    {
        if (bboxStateBuffers[frameIndex] != nullptr)
        {
            static constexpr uint32_t kInitBboxState[10] = {
                0u, 0u, 0xFFFFu, 0xFFFFu, 0u, 0u, 0xFFFFu, 0xFFFFu, 0u, 0u
            };
            rhi::writeBuffer(pCommandList, bboxStateBuffers[frameIndex],
                             kInitBboxState, sizeof(kInitBboxState));
        }
        if (indirectArgsBuffers[frameIndex] != nullptr)
        {
            static constexpr uint32_t kZeroArgs[4] = {};
            rhi::writeBuffer(pCommandList, indirectArgsBuffers[frameIndex],
                             kZeroArgs, sizeof(kZeroArgs));
        }
        if (traceArgsBuffers[frameIndex] != nullptr)
        {
            static constexpr uint32_t kInitTraceArgs[4] = { 0u, 1u, 1u, 0u };
            rhi::writeBuffer(pCommandList, traceArgsBuffers[frameIndex],
                             kInitTraceArgs, sizeof(kInitTraceArgs));
        }
        bboxClearPending[frameIndex] = false;
    }
}

bool RhiWaterMurkPass::CollectFramebufferChanges(const FrameTarget &target,
                                                 uint32_t frameIndex,
                                                 const RenderInputs &inputs,
                                                 MurkFbCapture &outCapture) const
{
    const ResolutionState resState = { inputs.width, inputs.height, inputs.width, inputs.height };
    outCapture.changed = (target.width != inputs.width || target.height != inputs.height);

    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        const auto [img, view, fmt, ext] =
            inputs.framebuffers->GetImageHandles(MURK_FB_IMAGES[i], frameIndex, resState);
        if (img == VK_NULL_HANDLE || view == VK_NULL_HANDLE || ext.width == 0u || ext.height == 0u)
        {
            return false;
        }
        outCapture.images[i] = img;
        outCapture.views[i] = view;
        outCapture.formats[i] = fmt;
        outCapture.extent = ext;

        const bool sameSize =
            target.fbExtent.width == ext.width && target.fbExtent.height == ext.height;
        const bool slotMatches = target.fbTextures[i] != nullptr &&
                                 target.fbImages[i] == img &&
                                 target.fbViews[i] == view && sameSize;
        if (!slotMatches)
        {
            outCapture.changed = true;
        }
    }
    return true;
}

void RhiWaterMurkPass::RetireFramebufferSets(FrameTarget &target)
{
    for (uint32_t i = 0u; i < 2u; i++)
    {
        if (target.murkSets[i] != nullptr)
        {
            frameContext->Retire(target.murkSets[i]);
            target.murkSets[i] = nullptr;
        }
        if (target.upsampleSets[i] != nullptr)
        {
            frameContext->Retire(target.upsampleSets[i]);
            target.upsampleSets[i] = nullptr;
        }
        target.colorRefs[i] = nullptr;
        target.guideRefs[i] = nullptr;
        target.tileMaskRefs[i] = nullptr;
    }
}

bool RhiWaterMurkPass::WrapFramebufferImages(FrameTarget &target, const MurkFbCapture &capture)
{
    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        if (target.fbTextures[i] != nullptr)
        {
            frameContext->Retire(target.fbTextures[i]);
            target.fbTextures[i] = nullptr;
        }
        target.fbTextures[i] = rhi::wrapEngineStorageImage(
            device,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(capture.images[i])),
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(capture.views[i])),
            capture.formats[i],
            capture.extent.width,
            capture.extent.height,
            MURK_FB_NAMES[i]);
        if (target.fbTextures[i] == nullptr)
        {
            return false;
        }
        target.fbImages[i] = capture.images[i];
        target.fbViews[i] = capture.views[i];
    }
    return true;
}

bool RhiWaterMurkPass::EnsureFramebufferWraps(FrameTarget &target,
                                              uint32_t frameIndex,
                                              const RenderInputs &inputs)
{
    MurkFbCapture capture = {};
    if (!CollectFramebufferChanges(target, frameIndex, inputs, capture))
    {
        return false;
    }
    if (!capture.changed)
    {
        return true;
    }

    RetireFramebufferSets(target);
    if (!WrapFramebufferImages(target, capture))
    {
        return false;
    }

    target.fbExtent = capture.extent;
    target.width = inputs.width;
    target.height = inputs.height;
    return true;
}

bool RhiWaterMurkPass::EnsureTlasSet(FrameTarget &target, nvrhi::rt::IAccelStruct *topLevel)
{
    if (target.tlasSet != nullptr && target.topLevelRef == topLevel)
    {
        return true;
    }
    if (target.tlasSet != nullptr)
    {
        frameContext->Retire(target.tlasSet);
    }
    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(
        BINDING_ACCELERATION_STRUCTURE_MAIN, topLevel));
    target.tlasSet = device->createBindingSet(d, primaryPass->GetTlasLayout());
    if (target.tlasSet == nullptr)
    {
        return false;
    }
    target.topLevelRef = topLevel;
    return true;
}

bool RhiWaterMurkPass::EnsureUniformSet(FrameTarget &target, nvrhi::IBuffer *uniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBufferRef == uniformBuffer)
    {
        return true;
    }
    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
    }
    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, uniformBuffer));
    target.uniformSet = device->createBindingSet(d, primaryPass->GetUniformLayout());
    if (target.uniformSet == nullptr)
    {
        return false;
    }
    target.uniformBufferRef = uniformBuffer;
    return true;
}

bool RhiWaterMurkPass::PrepareMurkSets(FrameTarget &target, uint32_t frameIndex, uint32_t writeIndex)
{
    nvrhi::IBuffer *const cb = paramsBuffers[frameIndex].Get();
    nvrhi::IBuffer *const bboxBuf = bboxStateBuffers[frameIndex].Get();
    nvrhi::IBuffer *const indBuf = indirectArgsBuffers[frameIndex].Get();
    nvrhi::IBuffer *const activeTiles = activeTilesBuffers[frameIndex].Get();
    nvrhi::IBuffer *const traceArgs = traceArgsBuffers[frameIndex].Get();
    nvrhi::ITexture *const colorCur = murkColorTextures[writeIndex].Get();
    nvrhi::ITexture *const guideCur = murkGuideTextures[writeIndex].Get();
    nvrhi::ITexture *const tileMaskCur = tileMaskTextures[writeIndex].Get();
    nvrhi::ITexture *const colorPrev = murkColorTextures[writeIndex ^ 1u].Get();
    nvrhi::ITexture *const guidePrev = murkGuideTextures[writeIndex ^ 1u].Get();
    nvrhi::ITexture *const tileMaskPrev = tileMaskTextures[writeIndex ^ 1u].Get();
    const MurkSetKeys keys{ writeIndex, cb, bboxBuf, indBuf, activeTiles, traceArgs,
                            colorCur, guideCur, tileMaskCur };
    if (!AreMurkSetInputsReady(keys, colorPrev, guidePrev, tileMaskPrev))
    {
        return false;
    }
    if (IsMurkSetCacheValid(target, keys))
    {
        return true;
    }

    if (target.murkUniformRef != cb || target.bboxStateRef != bboxBuf ||
        target.indirectArgsRef != indBuf || target.activeTilesRef != activeTiles ||
        target.traceArgsRef != traceArgs)
    {
        RetireFramebufferSets(target);
        if (target.indirectSet != nullptr)
        {
            frameContext->Retire(target.indirectSet);
            target.indirectSet = nullptr;
        }
    }
    else
    {
        RetireMurkSlotSets(frameContext, target, writeIndex);
    }

    if (target.indirectSet == nullptr)
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1u, bboxBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2u, indBuf));
        target.indirectSet = device->createBindingSet(d, indirectLayout);
    }

    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, target.fbTextures[0]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[1]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[2]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[3]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[4]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, tileMaskPrev));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(7u, colorCur));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(8u, guideCur));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(9u, tileMaskCur));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(10u, bboxBuf));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(11u, activeTiles));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(12u, traceArgs));
        target.classifySets[writeIndex] = device->createBindingSet(d, classifyLayout);
    }

    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, target.fbTextures[0]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[1]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[2]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[3]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[4]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, colorPrev));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, guidePrev));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(8u, colorCur));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(9u, guideCur));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(10u, activeTiles));
        target.murkSets[writeIndex] = device->createBindingSet(d, murkLayout);
    }

    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, colorCur));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, guideCur));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[2]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[3]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[4]));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(6u, target.fbTextures[5]));
        d.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, tileMaskCur));
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(8u, bboxBuf));
        target.upsampleSets[writeIndex] = device->createBindingSet(d, upsampleLayout);
    }

    if (target.indirectSet == nullptr || target.classifySets[writeIndex] == nullptr ||
        target.murkSets[writeIndex] == nullptr || target.upsampleSets[writeIndex] == nullptr)
    {
        return false;
    }

    target.murkUniformRef = cb;
    target.bboxStateRef = bboxBuf;
    target.indirectArgsRef = indBuf;
    target.activeTilesRef = activeTiles;
    target.traceArgsRef = traceArgs;
    target.colorRefs[writeIndex] = colorCur;
    target.guideRefs[writeIndex] = guideCur;
    target.tileMaskRefs[writeIndex] = tileMaskCur;
    return true;
}

bool RhiWaterMurkPass::PrepareBindings(nvrhi::ICommandList *pCommandList,
                                       uint32_t frameIndex,
                                       const RenderInputs &inputs,
                                       uint32_t writeIndex,
                                       nvrhi::BindingSetHandle &outLightSet)
{
    if (inputs.topLevel == nullptr || inputs.uniformBuffer == nullptr ||
        !inputs.uniformBuffer->getDesc().isConstantBuffer ||
        inputs.uniformBuffer->getDesc().isVolatile)
    {
        return false;
    }

    outLightSet = directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::WaterMurk);
    if (outLightSet == nullptr)
    {
        if (!warnedMissingLightSet)
        {
            warnedMissingLightSet = true;
            LogMessage(print, "Warning: RHI: RhiWaterMurkPass skipped due to missing light set");
        }
        return false;
    }

    if (!EnsureRenderTargets(inputs.width, inputs.height))
    {
        return false;
    }

    ClearPendingResources(pCommandList, frameIndex);

    FrameTarget &target = targets[frameIndex];
    return EnsureFramebufferWraps(target, frameIndex, inputs) &&
           EnsureTlasSet(target, inputs.topLevel) &&
           EnsureUniformSet(target, inputs.uniformBuffer) &&
           PrepareMurkSets(target, frameIndex, writeIndex);
}

void RhiWaterMurkPass::DispatchMurkPasses(nvrhi::ICommandList *pCommandList,
                                          uint32_t frameIndex,
                                          const RenderInputs &inputs,
                                          uint32_t writeIndex,
                                          nvrhi::IBindingSet *lightSet,
                                          bool useHistory)
{
    FrameTarget &target = targets[frameIndex];
    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    textureTable->TrackPendingTextures(pCommandList);

    const WaterMurkGrid grid = ComputeWaterMurkGrid(inputs.width, inputs.height);
    WaterMurkParams params;
    params.dims[0] = grid.halfOddWidth;
    params.dims[1] = grid.halfHeight;
    params.dims[2] = grid.oddWidth;
    params.dims[3] = grid.fullHeight;
    const float softness = std::isfinite(inputs.murkSoftness)
        ? std::clamp(inputs.murkSoftness, 0.0f, 2.0f)
        : 1.0f;
    params.meta[0] = grid.sep;
    params.meta[1] = useHistory ? 1u : 0u;
    params.meta[2] = frameCounter;
    std::memcpy(&params.meta[3], &softness, sizeof(uint32_t));
    rhi::writeBuffer(pCommandList, paramsBuffers[frameIndex], &params, sizeof(params));

    static constexpr uint32_t kInitTraceArgs[4] = { 0u, 1u, 1u, 0u };
    rhi::writeBuffer(pCommandList, traceArgsBuffers[frameIndex], kInitTraceArgs, sizeof(kInitTraceArgs));

    {
        nvrhi::ComputeState clsState;
        clsState.pipeline = classifyPipeline;
        clsState.addBindingSet(target.classifySets[writeIndex]);
        clsState.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(clsState);
        pCommandList->dispatch((grid.halfOddWidth + 7u) / 8u, (grid.halfHeight + 7u) / 8u, 1u);
    }

    {
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.setIndirectParams(traceArgsBuffers[frameIndex]);
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(target.murkSets[writeIndex]);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(lightSet);
        state.addBindingSet(cloudShadowBinding.GetSet());
        state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex));
        pCommandList->setComputeState(state);
        pCommandList->dispatchIndirect(0u);
    }

    {
        nvrhi::ComputeState indState;
        indState.pipeline = indirectPipeline;
        indState.addBindingSet(target.indirectSet);
        pCommandList->setComputeState(indState);
        pCommandList->dispatch(1u, 1u, 1u);
    }

    {
        nvrhi::ComputeState upState;
        upState.pipeline = upsamplePipeline;
        upState.setIndirectParams(indirectArgsBuffers[frameIndex]);
        upState.addBindingSet(target.upsampleSets[writeIndex]);
        upState.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(upState);
        pCommandList->dispatchIndirect(0u);
    }

    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->setTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiWaterMurkPass::SkipFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    ClearPendingResources(pCommandList, frameIndex);
    historyValid = false;
    hasPrevCameraPos = false;
}

bool RhiWaterMurkPass::IsActiveForUniform(const ShGlobalUniform *uniform)
{
    return IsAboveWaterMurkActive(uniform);
}

void RhiWaterMurkPass::Render(nvrhi::ICommandList *pCommandList,
                              uint32_t frameIndex,
                              const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (inputs.framebuffers == nullptr || inputs.width == 0u || inputs.height == 0u ||
        !inputs.hasLiquidGeometry || !IsAboveWaterMurkActive(inputs.uniform))
    {
        SkipFrame(pCommandList, frameIndex);
        return;
    }

    const bool useHistory = historyValid && !inputs.resetHistory &&
                            !CameraTeleported(inputs.uniform->cameraPosition, prevCameraPos, hasPrevCameraPos);
    const uint32_t writeIndex = historyWriteIndex;
    nvrhi::BindingSetHandle lightSet;
    if (!PrepareBindings(pCommandList, frameIndex, inputs, writeIndex, lightSet))
    {
        historyValid = false;
        hasPrevCameraPos = false;
        return;
    }

    const bool effectiveUseHistory = useHistory && historyValid;
    DispatchMurkPasses(pCommandList, frameIndex, inputs, writeIndex, lightSet.Get(), effectiveUseHistory);

    historyWriteIndex = writeIndex ^ 1u;
    prevCameraPos = {
        inputs.uniform->cameraPosition[0],
        inputs.uniform->cameraPosition[1],
        inputs.uniform->cameraPosition[2],
    };
    hasPrevCameraPos = true;
    historyValid = true;
    frameCounter++;
}

} // namespace qray
