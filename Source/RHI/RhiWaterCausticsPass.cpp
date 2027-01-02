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

#include "RhiWaterCausticsPass.h"

#include "RhiAccelStructs.h"
#include "RhiFrameContext.h"
#include "RhiLightSetAccess.h"
#include "RhiLiquidWavePass.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"

#include <algorithm>
#include <cmath>
#include <limits>
#include <string>
#include <tuple>
#include <utility>

namespace qray
{

namespace
{

constexpr const char *CLASSIFY_SHADER_FILE_NAME = "CmWaterCausticsClassify.comp.spv";
constexpr const char *SHADER_FILE_NAME = "CmWaterCaustics.comp.spv";
constexpr const char *UPSAMPLE_SHADER_FILE_NAME = "CmWaterCausticsUpsample.comp.spv";

constexpr float kCoplanarHeightEps = 0.06f;
constexpr float kCoplanarMergeGap = 4.5f;

constexpr FramebufferImageIndex CAUSTICS_FB_IMAGES[RhiWaterCausticsPass::FB_INPUT_COUNT] = {
    FB_IMAGE_INDEX_SURFACE_POSITION,
    FB_IMAGE_INDEX_NORMAL,
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,
    FB_IMAGE_INDEX_IS_SKY,
    FB_IMAGE_INDEX_THROUGHPUT,
};

constexpr const char *CAUSTICS_FB_NAMES[RhiWaterCausticsPass::FB_INPUT_COUNT] = {
    "RhiWaterCausticsPass surface position",
    "RhiWaterCausticsPass normal",
    "RhiWaterCausticsPass geometry normal",
    "RhiWaterCausticsPass is sky",
    "RhiWaterCausticsPass throughput",
};

constexpr uint32_t CAUSTICS_VERTEX_BINDINGS[RhiWaterCausticsPass::VERTEX_DATA_BUFFER_COUNT] = {
    BINDING_VERTEX_BUFFER_STATIC,
    BINDING_VERTEX_BUFFER_DYNAMIC,
    BINDING_INDEX_BUFFER_STATIC,
    BINDING_INDEX_BUFFER_DYNAMIC,
    BINDING_GEOMETRY_INSTANCES,
    BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
    BINDING_PREV_INDEX_BUFFER_DYNAMIC,
};

void LogMessage(const RhiWaterCausticsPass::PrintFunction &print, const std::string &msg)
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

void NormalizeUpVector(const float inUp[3], float outUp[3])
{
    if (inUp != nullptr &&
        std::isfinite(inUp[0]) && std::isfinite(inUp[1]) && std::isfinite(inUp[2]))
    {
        const float len2 = inUp[0] * inUp[0] + inUp[1] * inUp[1] + inUp[2] * inUp[2];
        if (len2 > 1e-8f)
        {
            const float inv = 1.0f / std::sqrt(len2);
            outUp[0] = inUp[0] * inv;
            outUp[1] = inUp[1] * inv;
            outUp[2] = inUp[2] * inv;
            return;
        }
    }
    outUp[0] = 0.0f;
    outUp[1] = 0.0f;
    outUp[2] = 1.0f;
}

bool ValidateVertexBuffers(const RhiRtPrimaryPass::VertexData &vertexData,
                           std::array<nvrhi::IBuffer *, RhiWaterCausticsPass::VERTEX_DATA_BUFFER_COUNT> &out)
{
    out = {
        vertexData.staticVertices,
        vertexData.dynamicVertices,
        vertexData.staticIndices,
        vertexData.dynamicIndices,
        vertexData.geometryInstances,
        vertexData.dynamicVerticesPrev,
        vertexData.prevDynamicIndices,
    };
    for (nvrhi::IBuffer *buf : out)
    {
        if (buf == nullptr || buf->getDesc().structStride == 0u)
        {
            return false;
        }
    }
    return true;
}

bool CanMergeCoplanarPools(const ShWaterCausticsPool &a, const ShWaterCausticsPool &b)
{
    if (std::fabs(a.planeAndMeta[1] - b.planeAndMeta[1]) > 0.1f)
    {
        return false;
    }
    if (std::fabs(a.planeAndMeta[0] - b.planeAndMeta[0]) > kCoplanarHeightEps)
    {
        return false;
    }
    const float gapX = std::max(a.minMaxXY[0] - b.minMaxXY[2], b.minMaxXY[0] - a.minMaxXY[2]);
    const float gapY = std::max(a.minMaxXY[1] - b.minMaxXY[3], b.minMaxXY[1] - a.minMaxXY[3]);
    return gapX <= kCoplanarMergeGap && gapY <= kCoplanarMergeGap;
}

void MergePoolInto(ShWaterCausticsPool &dst, const ShWaterCausticsPool &src)
{
    const float areaA = std::max(dst.planeAndMeta[2], 1e-6f);
    const float areaB = std::max(src.planeAndMeta[2], 1e-6f);
    const float sumArea = areaA + areaB;
    dst.minMaxXY[0] = std::min(dst.minMaxXY[0], src.minMaxXY[0]);
    dst.minMaxXY[1] = std::min(dst.minMaxXY[1], src.minMaxXY[1]);
    dst.minMaxXY[2] = std::max(dst.minMaxXY[2], src.minMaxXY[2]);
    dst.minMaxXY[3] = std::max(dst.minMaxXY[3], src.minMaxXY[3]);
    dst.planeAndMeta[0] = (dst.planeAndMeta[0] * areaA + src.planeAndMeta[0] * areaB) / sumArea;
    dst.planeAndMeta[2] = dst.planeAndMeta[2] + src.planeAndMeta[2];
}

void MergeCoplanarPoolList(std::vector<ShWaterCausticsPool> &pools)
{
    bool mergedAny = true;
    while (mergedAny && pools.size() > 1u)
    {
        mergedAny = false;
        for (size_t i = 0u; i < pools.size(); i++)
        {
            for (size_t j = i + 1u; j < pools.size();)
            {
                if (CanMergeCoplanarPools(pools[i], pools[j]))
                {
                    MergePoolInto(pools[i], pools[j]);
                    pools[j] = pools.back();
                    pools.pop_back();
                    mergedAny = true;
                }
                else
                {
                    j++;
                }
            }
        }
    }
}

nvrhi::TextureHandle CreateRgba16fTarget(nvrhi::IDevice *device,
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
    desc.format = nvrhi::Format::RGBA16_FLOAT;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = debugName;
    return rhi::createTexture(device, desc, desc.debugName);
}

nvrhi::TextureHandle CreateR8UintTarget(nvrhi::IDevice *device,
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
    desc.format = nvrhi::Format::R8_UINT;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = debugName;
    return rhi::createTexture(device, desc, desc.debugName);
}

} // namespace

WaterCausticsHalfGrid ComputeWaterCausticsHalfGrid(uint32_t fullWidth, uint32_t fullHeight)
{
    WaterCausticsHalfGrid grid;
    if (fullWidth == 0u || fullHeight == 0u)
    {
        return grid;
    }

    grid.fullWidth = fullWidth;
    grid.fullHeight = fullHeight;
    grid.sep = fullWidth / 2u;
    const uint32_t oddWidth = (fullWidth > grid.sep) ? (fullWidth - grid.sep) : 0u;
    const uint32_t maxFieldWidth = std::max(grid.sep, oddWidth);
    grid.halfSep = std::max(1u, (maxFieldWidth + 1u) / 2u);
    grid.halfWidth = grid.halfSep * 2u;
    grid.halfHeight = std::max(1u, (fullHeight + 1u) / 2u);
    return grid;
}

WaterCausticsSettings ResolveWaterCausticsSettings(const QrDrawFrameReflectRefractParams *pReflectRefract,
                                                   float timeSec,
                                                   const float sceneUp[3],
                                                   float unitScale)
{
    WaterCausticsSettings out;
    out.timeSec = std::isfinite(timeSec) ? timeSec : 0.0f;
    NormalizeUpVector(sceneUp, out.sceneUp);
    out.unitScale = (std::isfinite(unitScale) && unitScale > 1e-3f) ? unitScale : 1.0f;

    if (pReflectRefract == nullptr || pReflectRefract->causticsConfigured == 0)
    {
        return out;
    }

    out.enabled = (pReflectRefract->causticsEnabled != 0);
    if (std::isfinite(pReflectRefract->causticsIntensity))
    {
        out.intensity = std::clamp(pReflectRefract->causticsIntensity, 0.0f, 10.0f);
    }
    if (std::isfinite(pReflectRefract->causticsReflectedIntensity))
    {
        out.reflectedIntensity = std::clamp(pReflectRefract->causticsReflectedIntensity, 0.0f, 10.0f);
    }
    if (std::isfinite(pReflectRefract->causticsScale) && pReflectRefract->causticsScale > 0.0f)
    {
        out.scale = std::clamp(pReflectRefract->causticsScale, 0.1f, 8.0f);
    }
    if (std::isfinite(pReflectRefract->causticsDispersion))
    {
        out.dispersion = std::clamp(pReflectRefract->causticsDispersion, 0.0f, 2.0f);
    }
    if (std::isfinite(pReflectRefract->causticsMaxDistance) && pReflectRefract->causticsMaxDistance > 0.0f)
    {
        out.maxDistance = std::clamp(pReflectRefract->causticsMaxDistance, 0.5f, 256.0f);
    }
    return out;
}

std::vector<ShWaterCausticsPool> BuildWaterCausticsPools(const LiquidWaveBuildResult *pWaveBuild,
                                                         uint32_t maxPools)
{
    std::vector<ShWaterCausticsPool> out;
    if (pWaveBuild == nullptr || maxPools == 0u)
    {
        return out;
    }

    for (const LiquidPoolSurface &src : pWaveBuild->pools)
    {
        uint32_t med = 0u;
        if (src.medium == QR_PARTICLE_MEDIUM_WATER)
        {
            med = WATER_CAUSTICS_MEDIUM_WATER;
        }
        else if (src.medium == QR_PARTICLE_MEDIUM_SLIME)
        {
            med = WATER_CAUSTICS_MEDIUM_ACID;
        }
        else
        {
            continue;
        }

        if (!std::isfinite(src.minXY[0]) || !std::isfinite(src.minXY[1]) ||
            !std::isfinite(src.maxXY[0]) || !std::isfinite(src.maxXY[1]) ||
            !std::isfinite(src.planeHeight))
        {
            continue;
        }

        const float dx = src.maxXY[0] - src.minXY[0];
        const float dy = src.maxXY[1] - src.minXY[1];
        if (dx <= 1e-3f || dy <= 1e-3f)
        {
            continue;
        }

        ShWaterCausticsPool dst;
        dst.minMaxXY[0] = src.minXY[0];
        dst.minMaxXY[1] = src.minXY[1];
        dst.minMaxXY[2] = src.maxXY[0];
        dst.minMaxXY[3] = src.maxXY[1];
        dst.planeAndMeta[0] = src.planeHeight;
        dst.planeAndMeta[1] = static_cast<float>(med);
        dst.planeAndMeta[2] = dx * dy;
        dst.planeAndMeta[3] = 0.0f;
        out.push_back(dst);
    }

    MergeCoplanarPoolList(out);

    std::sort(out.begin(), out.end(), [](const ShWaterCausticsPool &a, const ShWaterCausticsPool &b) {
        return a.planeAndMeta[2] > b.planeAndMeta[2];
    });
    if (out.size() > maxPools)
    {
        out.resize(maxPools);
    }

    return out;
}

RhiWaterCausticsPass::RhiWaterCausticsPass() = default;

RhiWaterCausticsPass::~RhiWaterCausticsPass()
{
    Destroy();
}

namespace
{

bool HasValidCoreHandles(const RhiWaterCausticsPass::CreateDesc &desc)
{
    return desc.device != nullptr && desc.frameContext != nullptr &&
           desc.frameContext->IsCreated() && desc.textureTable != nullptr &&
           desc.textureTable->IsCreated() && desc.textureTable->GetLayout() != nullptr &&
           desc.textureTable->GetTable() != nullptr && desc.shaderFolderPath != nullptr;
}

bool HasValidPassDependencies(const RhiWaterCausticsPass::CreateDesc &desc)
{
    if (desc.primaryPass == nullptr || !desc.primaryPass->IsCreated() ||
        desc.directPass == nullptr || !desc.directPass->IsCreated())
    {
        return false;
    }

    return desc.primaryPass->GetTlasLayout() != nullptr &&
           desc.primaryPass->GetUniformLayout() != nullptr &&
           desc.primaryPass->GetVertexDataLayout() != nullptr &&
           desc.primaryPass->GetRayStatsLayout() != nullptr &&
           desc.primaryPass->GetRayStatsSet(0) != nullptr &&
           desc.directPass->GetLightLayout(rhi::LightSetConsumer::WaterCaustics) != nullptr;
}

} // namespace

bool RhiWaterCausticsPass::ValidateCreateDesc(const CreateDesc &desc) const
{
    return HasValidCoreHandles(desc) && HasValidPassDependencies(desc);
}

bool RhiWaterCausticsPass::CreateShaderAndLayouts(const char *shaderFolderPath)
{
    const std::string classifyPath = BuildShaderPath(shaderFolderPath, CLASSIFY_SHADER_FILE_NAME);
    classifyShader = rhi::loadShader(device, classifyPath, nvrhi::ShaderType::Compute, "RhiWaterCausticsPass classify");
    if (classifyShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load " + classifyPath);
        return false;
    }

    const std::string shaderPath = BuildShaderPath(shaderFolderPath, SHADER_FILE_NAME);
    computeShader = rhi::loadShader(device, shaderPath, nvrhi::ShaderType::Compute, "RhiWaterCausticsPass shader");
    if (computeShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load " + shaderPath);
        return false;
    }

    const std::string upsamplePath = BuildShaderPath(shaderFolderPath, UPSAMPLE_SHADER_FILE_NAME);
    upsampleShader = rhi::loadShader(device, upsamplePath, nvrhi::ShaderType::Compute, "RhiWaterCausticsPass upsample");
    if (upsampleShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load " + upsamplePath);
        return false;
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(8u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(9u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(10u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(11u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(12u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(13u));
        classifyLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(2u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(4u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(8u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(9u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(10u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(11u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(12u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(13u));
        causticsLayout = device->createBindingLayout(desc);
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
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(5u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(6u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(7u));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(8u));
        upsampleLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(0u));
        composeLayout = device->createBindingLayout(desc);
    }

    if (!liquidWaveBinding.Create(device, frameContext, nvrhi::ShaderType::Compute))
    {
        LogMessage(print, "Warning: RHI: failed to create caustics liquid-wave binding layout");
        return false;
    }

    if (classifyLayout == nullptr || causticsLayout == nullptr ||
        upsampleLayout == nullptr || composeLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create caustics binding layouts");
        return false;
    }

    return true;
}

bool RhiWaterCausticsPass::CreatePipelines()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = classifyShader;
        desc.bindingLayouts = {
            classifyLayout,
        };
        classifyPipeline = rhi::createComputePipeline(device, desc, "RhiWaterCausticsPass classify pipeline");
        if (classifyPipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterCausticsPass classify pipeline");
            return false;
        }
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = computeShader;
        desc.bindingLayouts = {
            primaryPass->GetTlasLayout(),
            causticsLayout,
            primaryPass->GetUniformLayout(),
            primaryPass->GetVertexDataLayout(),
            textureTable->GetLayout(),
            directPass->GetLightLayout(rhi::LightSetConsumer::WaterCaustics),
            liquidWaveBinding.GetLayout(),
            primaryPass->GetRayStatsLayout(),
        };
        pipeline = rhi::createComputePipeline(device, desc, "RhiWaterCausticsPass pipeline");
        if (pipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterCausticsPass compute pipeline");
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
        upsamplePipeline = rhi::createComputePipeline(device, desc, "RhiWaterCausticsPass upsample pipeline");
        if (upsamplePipeline == nullptr)
        {
            LogMessage(print, "Warning: RHI: failed to create RhiWaterCausticsPass upsample pipeline");
            return false;
        }
    }

    return true;
}

bool RhiWaterCausticsPass::CreatePersistentResources()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        nvrhi::BufferDesc cbDesc;
        cbDesc.byteSize = sizeof(WaterCausticsParams);
        cbDesc.isConstantBuffer = true;
        cbDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        cbDesc.keepInitialState = true;
        cbDesc.debugName = "RhiWaterCausticsPass params";
        paramsBuffers[f] = rhi::createBuffer(device, cbDesc, cbDesc.debugName);
        if (paramsBuffers[f] == nullptr)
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
        indDesc.debugName = "RhiWaterCausticsPass trace args";
        traceIndirectArgsBuffers[f] = rhi::createBuffer(device, indDesc, indDesc.debugName);
        indDesc.debugName = "RhiWaterCausticsPass upsample args";
        upsampleIndirectArgsBuffers[f] = rhi::createBuffer(device, indDesc, indDesc.debugName);
        if (traceIndirectArgsBuffers[f] == nullptr || upsampleIndirectArgsBuffers[f] == nullptr)
        {
            return false;
        }
    }

    nvrhi::BufferDesc poolDesc;
    poolDesc.byteSize = uint64_t(WATER_CAUSTICS_MAX_POOLS) * sizeof(ShWaterCausticsPool);
    poolDesc.structStride = sizeof(ShWaterCausticsPool);
    poolDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    poolDesc.keepInitialState = true;
    poolDesc.debugName = "RhiWaterCausticsPass pools";
    poolBuffer = rhi::createBuffer(device, poolDesc, poolDesc.debugName);
    if (poolBuffer == nullptr)
    {
        return false;
    }

    fallbackBlackTex = CreateRgba16fTarget(device, 1u, 1u, "RhiWaterCausticsPass fallback black");
    if (fallbackBlackTex == nullptr)
    {
        return false;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, fallbackBlackTex));
    fallbackComposeSet = device->createBindingSet(setDesc, composeLayout);
    if (fallbackComposeSet == nullptr)
    {
        return false;
    }

    fallbackClearPending = true;
    poolBufferCleared = false;
    return true;
}

bool RhiWaterCausticsPass::Create(const CreateDesc &desc)
{
    Destroy();

    if (!ValidateCreateDesc(desc))
    {
        LogMessage(desc.print, "Warning: RHI: RhiWaterCausticsPass missing required creation inputs");
        return false;
    }

    device = desc.device;
    frameContext = desc.frameContext;
    textureTable = desc.textureTable;
    primaryPass = desc.primaryPass;
    directPass = desc.directPass;
    print = desc.print;

    if (!CreateShaderAndLayouts(desc.shaderFolderPath) ||
        !CreatePipelines() ||
        !CreatePersistentResources())
    {
        Destroy();
        return false;
    }

    created = true;
    return true;
}

void RhiWaterCausticsPass::RetireFrameTargetSets(FrameTarget &target)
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
        for (uint32_t p = 0u; p < 2u; p++)
        {
            if (target.classifySets[p] != nullptr)
            {
                frameContext->Retire(target.classifySets[p]);
            }
            if (target.causticsSets[p] != nullptr)
            {
                frameContext->Retire(target.causticsSets[p]);
            }
            if (target.upsampleSets[p] != nullptr)
            {
                frameContext->Retire(target.upsampleSets[p]);
            }
        }
        if (target.tlasSet != nullptr)
        {
            frameContext->Retire(target.tlasSet);
        }
        if (target.uniformSet != nullptr)
        {
            frameContext->Retire(target.uniformSet);
        }
        if (target.vertexDataSet != nullptr)
        {
            frameContext->Retire(target.vertexDataSet);
        }
    }
    target = FrameTarget{};
}

void RhiWaterCausticsPass::RetireFrameTexturesAndSets()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        RetireFrameTargetSets(targets[f]);
        if (frameContext != nullptr)
        {
            if (composeBindingSets[f] != nullptr)
            {
                frameContext->Retire(composeBindingSets[f]);
            }
            if (halfCausticsTextures[f] != nullptr)
            {
                frameContext->Retire(halfCausticsTextures[f]);
            }
            if (causticsTextures[f] != nullptr)
            {
                frameContext->Retire(causticsTextures[f]);
            }
            for (uint32_t p = 0u; p < 2u; p++)
            {
                if (tileMaskTextures[f][p] != nullptr)
                {
                    frameContext->Retire(tileMaskTextures[f][p]);
                }
            }
            if (activeTraceTilesBuffers[f] != nullptr)
            {
                frameContext->Retire(activeTraceTilesBuffers[f]);
            }
            if (activeUpsampleTilesBuffers[f] != nullptr)
            {
                frameContext->Retire(activeUpsampleTilesBuffers[f]);
            }
            if (upsampleSeenBuffers[f] != nullptr)
            {
                frameContext->Retire(upsampleSeenBuffers[f]);
            }
        }
        composeBindingSets[f] = nullptr;
        halfCausticsTextures[f] = nullptr;
        causticsTextures[f] = nullptr;
        tileMaskTextures[f] = {};
        tileMaskParity[f] = 0u;
        upsampleFrameTag[f] = 0u;
        activeTraceTilesBuffers[f] = nullptr;
        activeUpsampleTilesBuffers[f] = nullptr;
        upsampleSeenBuffers[f] = nullptr;
        textureClearPending[f] = false;
        frameActive[f] = false;
    }
    targetWidth = 0u;
    targetHeight = 0u;
}

void RhiWaterCausticsPass::ReleaseTargets()
{
    RetireFrameTexturesAndSets();
}

void RhiWaterCausticsPass::Destroy()
{
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        targets[f] = FrameTarget{};
        composeBindingSets[f] = nullptr;
        halfCausticsTextures[f] = nullptr;
        causticsTextures[f] = nullptr;
        tileMaskTextures[f] = {};
        tileMaskParity[f] = 0u;
        upsampleFrameTag[f] = 0u;
        activeTraceTilesBuffers[f] = nullptr;
        activeUpsampleTilesBuffers[f] = nullptr;
        upsampleSeenBuffers[f] = nullptr;
        paramsBuffers[f] = nullptr;
        traceIndirectArgsBuffers[f] = nullptr;
        upsampleIndirectArgsBuffers[f] = nullptr;
        textureClearPending[f] = false;
        frameActive[f] = false;
    }

    fallbackComposeSet = nullptr;
    fallbackBlackTex = nullptr;
    poolBuffer = nullptr;
    upsamplePipeline = nullptr;
    classifyPipeline = nullptr;
    pipeline = nullptr;
    composeLayout = nullptr;
    upsampleLayout = nullptr;
    classifyLayout = nullptr;
    causticsLayout = nullptr;
    upsampleShader = nullptr;
    classifyShader = nullptr;
    computeShader = nullptr;

    targetWidth = 0u;
    targetHeight = 0u;
    uploadedStaticGeneration = 0u;
    uploadedPoolCount = 0u;
    poolsUploaded = false;
    fallbackClearPending = false;
    poolBufferCleared = false;
    warnedMissingLightSet = false;

    device = nullptr;
    frameContext = nullptr;
    textureTable = nullptr;
    primaryPass = nullptr;
    directPass = nullptr;
    print = {};
    created = false;
}

namespace
{
nvrhi::BufferHandle CreateUintUavBuffer(nvrhi::IDevice *device, uint32_t elemCount, const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = uint64_t(std::max(elemCount, 1u)) * sizeof(uint32_t);
    desc.structStride = sizeof(uint32_t);
    desc.canHaveUAVs = true;
    desc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    desc.keepInitialState = true;
    desc.debugName = name;
    return rhi::createBuffer(device, desc, name);
}

bool AreCausticsSlotResourcesComplete(
    const std::array<nvrhi::TextureHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &halfTex,
    const std::array<nvrhi::TextureHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &causticsTex,
    const std::array<std::array<nvrhi::TextureHandle, 2u>, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &tileMasks,
    const std::array<nvrhi::BufferHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &traceTiles,
    const std::array<nvrhi::BufferHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &upsampleTiles,
    const std::array<nvrhi::BufferHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &upsampleSeen,
    const std::array<nvrhi::BindingSetHandle, RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT> &composeSets)
{
    for (uint32_t f = 0u; f < RhiWaterCausticsPass::MAX_FRAMES_IN_FLIGHT; f++)
    {
        if (halfTex[f] == nullptr || causticsTex[f] == nullptr ||
            tileMasks[f][0] == nullptr || tileMasks[f][1] == nullptr ||
            traceTiles[f] == nullptr || upsampleTiles[f] == nullptr ||
            upsampleSeen[f] == nullptr || composeSets[f] == nullptr)
        {
            return false;
        }
    }
    return true;
}

template <typename Ctx, typename Target>
void RetireCausticsTargetSets(Ctx *frameContext, Target &target)
{
    for (uint32_t p = 0u; p < 2u; p++)
    {
        if (target.classifySets[p] != nullptr)
        {
            frameContext->Retire(target.classifySets[p]);
            target.classifySets[p] = nullptr;
        }
        if (target.causticsSets[p] != nullptr)
        {
            frameContext->Retire(target.causticsSets[p]);
            target.causticsSets[p] = nullptr;
        }
        if (target.upsampleSets[p] != nullptr)
        {
            frameContext->Retire(target.upsampleSets[p]);
            target.upsampleSets[p] = nullptr;
        }
    }
}
} // namespace

bool RhiWaterCausticsPass::EnsureRenderTargets(uint32_t width, uint32_t height)
{
    const WaterCausticsHalfGrid grid = ComputeWaterCausticsHalfGrid(width, height);
    if (grid.halfWidth == 0u || grid.halfHeight == 0u)
    {
        return false;
    }

    if (targetWidth == width && targetHeight == height &&
        AreCausticsSlotResourcesComplete(halfCausticsTextures, causticsTextures, tileMaskTextures,
                                         activeTraceTilesBuffers, activeUpsampleTilesBuffers,
                                         upsampleSeenBuffers, composeBindingSets))
    {
        return true;
    }

    RetireFrameTexturesAndSets();

    const uint32_t halfTileW = (grid.halfWidth + 7u) / 8u;
    const uint32_t halfTileH = (grid.halfHeight + 7u) / 8u;
    const uint32_t halfTileCount = std::max(1u, halfTileW * halfTileH);
    const uint32_t fullTileW = (width + 7u) / 8u;
    const uint32_t fullTileH = (height + 7u) / 8u;
    const uint32_t fullTileCount = std::max(1u, fullTileW * fullTileH);
    for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        halfCausticsTextures[f] = CreateRgba16fTarget(
            device, grid.halfWidth, grid.halfHeight,
            "RhiWaterCausticsPass half irradiance " + std::to_string(f));
        causticsTextures[f] = CreateRgba16fTarget(
            device, width, height,
            "RhiWaterCausticsPass irradiance " + std::to_string(f));
        tileMaskTextures[f][0] = CreateR8UintTarget(
            device, halfTileW, halfTileH,
            "RhiWaterCausticsPass tile mask A " + std::to_string(f));
        tileMaskTextures[f][1] = CreateR8UintTarget(
            device, halfTileW, halfTileH,
            "RhiWaterCausticsPass tile mask B " + std::to_string(f));
        activeTraceTilesBuffers[f] = CreateUintUavBuffer(
            device, halfTileCount, "RhiWaterCausticsPass active trace tiles " + std::to_string(f));
        activeUpsampleTilesBuffers[f] = CreateUintUavBuffer(
            device, fullTileCount, "RhiWaterCausticsPass active upsample tiles " + std::to_string(f));
        upsampleSeenBuffers[f] = CreateUintUavBuffer(
            device, fullTileCount, "RhiWaterCausticsPass upsample seen " + std::to_string(f));
        if (halfCausticsTextures[f] == nullptr || causticsTextures[f] == nullptr ||
            tileMaskTextures[f][0] == nullptr || tileMaskTextures[f][1] == nullptr ||
            activeTraceTilesBuffers[f] == nullptr || activeUpsampleTilesBuffers[f] == nullptr ||
            upsampleSeenBuffers[f] == nullptr)
        {
            RetireFrameTexturesAndSets();
            return false;
        }

        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, causticsTextures[f]));
        composeBindingSets[f] = device->createBindingSet(setDesc, composeLayout);
        if (composeBindingSets[f] == nullptr)
        {
            RetireFrameTexturesAndSets();
            return false;
        }

        tileMaskParity[f] = 0u;
        upsampleFrameTag[f] = 0u;
        textureClearPending[f] = true;
        frameActive[f] = false;
    }

    targetWidth = width;
    targetHeight = height;
    return true;
}

void RhiWaterCausticsPass::ClearPendingResources(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    if (pCommandList == nullptr)
    {
        return;
    }

    const nvrhi::Color zero(0.0f, 0.0f, 0.0f, 0.0f);
    if (fallbackClearPending && fallbackBlackTex != nullptr)
    {
        pCommandList->clearTextureFloat(fallbackBlackTex, nvrhi::AllSubresources, zero);
        fallbackClearPending = false;
    }

    if (frameIndex < MAX_FRAMES_IN_FLIGHT && textureClearPending[frameIndex])
    {
        if (halfCausticsTextures[frameIndex] != nullptr)
        {
            pCommandList->clearTextureFloat(halfCausticsTextures[frameIndex], nvrhi::AllSubresources, zero);
        }
        if (causticsTextures[frameIndex] != nullptr)
        {
            pCommandList->clearTextureFloat(causticsTextures[frameIndex], nvrhi::AllSubresources, zero);
        }
        for (uint32_t p = 0u; p < 2u; p++)
        {
            if (tileMaskTextures[frameIndex][p] != nullptr)
            {
                pCommandList->clearTextureUInt(tileMaskTextures[frameIndex][p], nvrhi::AllSubresources, 0u);
            }
        }
        if (upsampleSeenBuffers[frameIndex] != nullptr)
        {
            pCommandList->clearBufferUInt(upsampleSeenBuffers[frameIndex], 0u);
        }
        static constexpr uint32_t kInitArgs[4] = { 0u, 1u, 1u, 0u };
        if (traceIndirectArgsBuffers[frameIndex] != nullptr)
        {
            rhi::writeBuffer(pCommandList, traceIndirectArgsBuffers[frameIndex], kInitArgs, sizeof(kInitArgs));
        }
        if (upsampleIndirectArgsBuffers[frameIndex] != nullptr)
        {
            rhi::writeBuffer(pCommandList, upsampleIndirectArgsBuffers[frameIndex], kInitArgs, sizeof(kInitArgs));
        }
        textureClearPending[frameIndex] = false;
    }
}

void RhiWaterCausticsPass::SkipFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    ClearPendingResources(pCommandList, MAX_FRAMES_IN_FLIGHT);
    frameActive[frameIndex] = false;
}

bool RhiWaterCausticsPass::CollectCausticsFramebufferChanges(const FrameTarget &target,
                                                           uint32_t frameIndex,
                                                           const RenderInputs &inputs,
                                                           CausticsFbCapture &outCapture) const
{
    const ResolutionState resState = { inputs.width, inputs.height, inputs.width, inputs.height };
    outCapture.changed = (target.width != inputs.width || target.height != inputs.height);

    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        const auto [img, view, fmt, ext] =
            inputs.framebuffers->GetImageHandles(CAUSTICS_FB_IMAGES[i], frameIndex, resState);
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

void RhiWaterCausticsPass::RetireFramebufferResources(FrameTarget &target)
{
    RetireCausticsTargetSets(frameContext, target);
}

bool RhiWaterCausticsPass::WrapCausticsFramebufferImages(FrameTarget &target,
                                                         const CausticsFbCapture &capture)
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
            CAUSTICS_FB_NAMES[i]);
        if (target.fbTextures[i] == nullptr)
        {
            return false;
        }
        target.fbImages[i] = capture.images[i];
        target.fbViews[i] = capture.views[i];
    }
    return true;
}

bool RhiWaterCausticsPass::EnsureFramebufferWraps(FrameTarget &target,
                                                  uint32_t frameIndex,
                                                  const RenderInputs &inputs)
{
    CausticsFbCapture capture = {};
    if (!CollectCausticsFramebufferChanges(target, frameIndex, inputs, capture))
    {
        return false;
    }
    if (!capture.changed)
    {
        return true;
    }

    RetireFramebufferResources(target);
    if (!WrapCausticsFramebufferImages(target, capture))
    {
        return false;
    }

    target.fbExtent = capture.extent;
    target.width = inputs.width;
    target.height = inputs.height;
    return true;
}

bool RhiWaterCausticsPass::EnsureTlasSet(FrameTarget &target, nvrhi::rt::IAccelStruct *topLevel)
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

bool RhiWaterCausticsPass::EnsureUniformSet(FrameTarget &target, nvrhi::IBuffer *uniformBuffer)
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

bool RhiWaterCausticsPass::EnsureVertexDataSet(
    FrameTarget &target,
    const std::array<nvrhi::IBuffer *, VERTEX_DATA_BUFFER_COUNT> &vBuffers)
{
    if (target.vertexDataSet != nullptr && target.vertexBuffers == vBuffers)
    {
        return true;
    }
    if (target.vertexDataSet != nullptr)
    {
        frameContext->Retire(target.vertexDataSet);
    }
    nvrhi::BindingSetDesc d;
    for (uint32_t i = 0u; i < VERTEX_DATA_BUFFER_COUNT; i++)
    {
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(CAUSTICS_VERTEX_BINDINGS[i], vBuffers[i]));
    }
    target.vertexDataSet = device->createBindingSet(d, primaryPass->GetVertexDataLayout());
    if (target.vertexDataSet == nullptr)
    {
        return false;
    }
    target.vertexBuffers = vBuffers;
    return true;
}

bool RhiWaterCausticsPass::PrepareSharedSets(FrameTarget &target, const RenderInputs &inputs)
{
    if (inputs.topLevel == nullptr || inputs.uniformBuffer == nullptr)
    {
        return false;
    }

    if (!inputs.uniformBuffer->getDesc().isConstantBuffer || inputs.uniformBuffer->getDesc().isVolatile)
    {
        return false;
    }

    std::array<nvrhi::IBuffer *, VERTEX_DATA_BUFFER_COUNT> vBuffers = {};
    if (!ValidateVertexBuffers(inputs.vertexData, vBuffers))
    {
        return false;
    }

    return EnsureTlasSet(target, inputs.topLevel) &&
           EnsureUniformSet(target, inputs.uniformBuffer) &&
           EnsureVertexDataSet(target, vBuffers);
}

bool RhiWaterCausticsPass::PrepareCausticsSets(FrameTarget &target, uint32_t frameIndex)
{
    nvrhi::IBuffer *const cb = paramsBuffers[frameIndex].Get();
    nvrhi::IBuffer *const traceTiles = activeTraceTilesBuffers[frameIndex].Get();
    nvrhi::IBuffer *const traceArgs = traceIndirectArgsBuffers[frameIndex].Get();
    nvrhi::IBuffer *const upsampleTiles = activeUpsampleTilesBuffers[frameIndex].Get();
    nvrhi::IBuffer *const upsampleArgs = upsampleIndirectArgsBuffers[frameIndex].Get();
    nvrhi::IBuffer *const upsampleSeen = upsampleSeenBuffers[frameIndex].Get();
    nvrhi::ITexture *const halfTex = halfCausticsTextures[frameIndex].Get();
    nvrhi::ITexture *const outTex = causticsTextures[frameIndex].Get();
    nvrhi::ITexture *const mask0 = tileMaskTextures[frameIndex][0].Get();
    nvrhi::ITexture *const mask1 = tileMaskTextures[frameIndex][1].Get();
    if (cb == nullptr || traceTiles == nullptr || traceArgs == nullptr ||
        upsampleTiles == nullptr || upsampleArgs == nullptr || upsampleSeen == nullptr ||
        poolBuffer == nullptr || halfTex == nullptr || outTex == nullptr ||
        mask0 == nullptr || mask1 == nullptr)
    {
        return false;
    }

    if (target.classifySets[0] != nullptr && target.causticsSets[0] != nullptr &&
        target.upsampleSets[0] != nullptr &&
        target.causticsUniformRef == cb && target.causticsPoolRef == poolBuffer.Get() &&
        target.activeTraceTilesRef == traceTiles && target.traceArgsRef == traceArgs &&
        target.activeUpsampleTilesRef == upsampleTiles && target.upsampleArgsRef == upsampleArgs &&
        target.upsampleSeenRef == upsampleSeen && target.causticsHalfRef == halfTex &&
        target.causticsOutRef == outTex &&
        target.tileMaskRefs[0] == mask0 && target.tileMaskRefs[1] == mask1)
    {
        return true;
    }

    RetireCausticsTargetSets(frameContext, target);

    for (uint32_t p = 0u; p < 2u; p++)
    {
        nvrhi::ITexture *const maskWrite = (p == 0u) ? mask0 : mask1;
        nvrhi::ITexture *const maskRead = (p == 0u) ? mask1 : mask0;

        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1u, poolBuffer));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[0]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[2]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[3]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[4]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, maskRead));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(7u, halfTex));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(8u, maskWrite));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(9u, traceTiles));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(10u, traceArgs));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(11u, upsampleTiles));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(12u, upsampleArgs));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(13u, upsampleSeen));
            target.classifySets[p] = device->createBindingSet(d, classifyLayout);
        }

        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1u, poolBuffer));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[0]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[1]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[2]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[3]));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(6u, halfTex));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(7u, maskWrite));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(8u, traceTiles));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, target.fbTextures[4]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(10u, maskRead));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(11u, upsampleTiles));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(12u, upsampleArgs));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(13u, upsampleSeen));
            target.causticsSets[p] = device->createBindingSet(d, causticsLayout);
        }

        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0u, cb));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, halfTex));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[0]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[2]));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[3]));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(5u, outTex));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, maskWrite));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(7u, upsampleTiles));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, target.fbTextures[4]));
            target.upsampleSets[p] = device->createBindingSet(d, upsampleLayout);
        }

        if (target.classifySets[p] == nullptr || target.causticsSets[p] == nullptr ||
            target.upsampleSets[p] == nullptr)
        {
            return false;
        }
    }

    target.causticsUniformRef = cb;
    target.causticsPoolRef = poolBuffer.Get();
    target.activeTraceTilesRef = traceTiles;
    target.traceArgsRef = traceArgs;
    target.activeUpsampleTilesRef = upsampleTiles;
    target.upsampleArgsRef = upsampleArgs;
    target.upsampleSeenRef = upsampleSeen;
    target.causticsHalfRef = halfTex;
    target.causticsOutRef = outTex;
    target.tileMaskRefs[0] = mask0;
    target.tileMaskRefs[1] = mask1;
    return true;
}

bool RhiWaterCausticsPass::UploadPoolsIfNeeded(nvrhi::ICommandList *pCommandList,
                                               const LiquidWaveBuildResult *pWaveBuild,
                                               uint64_t staticGeneration)
{
    if (!poolsUploaded || uploadedStaticGeneration != staticGeneration)
    {
        cachedAllPools = BuildWaterCausticsPools(pWaveBuild, WATER_CAUSTICS_MAX_POOLS);
        uploadedPoolCount = static_cast<uint32_t>(cachedAllPools.size());
        uploadedStaticGeneration = staticGeneration;
        poolsUploaded = true;

        if (!cachedAllPools.empty())
        {
            rhi::writeBuffer(pCommandList, poolBuffer, cachedAllPools.data(),
                             cachedAllPools.size() * sizeof(ShWaterCausticsPool));
            pCommandList->setBufferState(poolBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
            pCommandList->commitBarriers();
            poolBufferCleared = true;
        }
        else if (!poolBufferCleared)
        {
            const ShWaterCausticsPool emptyPool = {};
            rhi::writeBuffer(pCommandList, poolBuffer, &emptyPool, sizeof(emptyPool));
            pCommandList->setBufferState(poolBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
            pCommandList->commitBarriers();
            poolBufferCleared = true;
        }
    }

    return uploadedPoolCount > 0u;
}

static bool IsAnyPoolReachableInFrustum(const std::vector<ShWaterCausticsPool> &pools,
                                        const RhiWaterCausticsPass::RenderInputs &inputs)
{
    if (inputs.viewProj == nullptr)
    {
        return !pools.empty();
    }

    float axisX[3] = {};
    float axisY[3] = {};
    BuildLiquidWaveBasis(inputs.settings.sceneUp, axisX, axisY);
    float up[3] = { inputs.settings.sceneUp[0], inputs.settings.sceneUp[1], inputs.settings.sceneUp[2] };
    const float upLenSq = up[0] * up[0] + up[1] * up[1] + up[2] * up[2];
    if (!std::isfinite(upLenSq) || upLenSq <= 1e-8f)
    {
        up[0] = 0.0f;
        up[1] = 0.0f;
        up[2] = 1.0f;
    }
    else
    {
        const float inv = 1.0f / std::sqrt(upLenSq);
        up[0] *= inv;
        up[1] *= inv;
        up[2] *= inv;
    }

    const float unitScale = std::max(inputs.settings.unitScale, 1e-4f);
    const float maxDist = std::max(inputs.settings.maxDistance, 0.0f) * unitScale;
    const float horizReach = std::min(maxDist, 7.5f * unitScale) + 0.5f * unitScale;

    for (const ShWaterCausticsPool &pool : pools)
    {
        const float xs[2] = { pool.minMaxXY[0], pool.minMaxXY[2] };
        const float ys[2] = { pool.minMaxXY[1], pool.minMaxXY[3] };
        const float zs[2] = { pool.planeAndMeta[0] - maxDist, pool.planeAndMeta[0] + horizReach };

        float aabbMin[3] = {
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
            std::numeric_limits<float>::max(),
        };
        float aabbMax[3] = {
            -std::numeric_limits<float>::max(),
            -std::numeric_limits<float>::max(),
            -std::numeric_limits<float>::max(),
        };

        for (int ix = 0; ix < 2; ix++)
        {
            for (int iy = 0; iy < 2; iy++)
            {
                for (int iz = 0; iz < 2; iz++)
                {
                    const float px = axisX[0] * xs[ix] + axisY[0] * ys[iy] + up[0] * zs[iz];
                    const float py = axisX[1] * xs[ix] + axisY[1] * ys[iy] + up[1] * zs[iz];
                    const float pz = axisX[2] * xs[ix] + axisY[2] * ys[iy] + up[2] * zs[iz];
                    aabbMin[0] = std::min(aabbMin[0], px);
                    aabbMin[1] = std::min(aabbMin[1], py);
                    aabbMin[2] = std::min(aabbMin[2], pz);
                    aabbMax[0] = std::max(aabbMax[0], px);
                    aabbMax[1] = std::max(aabbMax[1], py);
                    aabbMax[2] = std::max(aabbMax[2], pz);
                }
            }
        }

        for (int k = 0; k < 3; k++)
        {
            aabbMin[k] -= horizReach;
            aabbMax[k] += horizReach;
        }

        if (rhi::RhiAccelStructs::IsWorldAabbInFrustum(inputs.viewProj, aabbMin, aabbMax))
        {
            return true;
        }
    }
    return false;
}

bool RhiWaterCausticsPass::UpdateLiquidWaveBinding(nvrhi::ICommandList *pCommandList,
                                                   RhiLiquidWavePass *pLiquidWavePass,
                                                   uint32_t &outActiveAtlas)
{
    liquidWaveBinding.EnsureFallbackInitialized(pCommandList);

    if (pLiquidWavePass != nullptr && pLiquidWavePass->IsCreated())
    {
        outActiveAtlas = pLiquidWavePass->GetActiveAtlasIndex() & 1u;
        return liquidWaveBinding.SetResources(
            pLiquidWavePass->GetCountersBuffer(),
            pLiquidWavePass->GetHashTableBuffer(),
            pLiquidWavePass->GetTileMetaBuffer(),
            pLiquidWavePass->GetAtlasTexture(0u),
            pLiquidWavePass->GetAtlasTexture(1u),
            pLiquidWavePass->GetSampler());
    }

    outActiveAtlas = 0u;
    return liquidWaveBinding.GetSet(0u) != nullptr;
}

WaterCausticsHalfGrid RhiWaterCausticsPass::WriteParams(nvrhi::ICommandList *pCommandList,
                                                        uint32_t frameIndex,
                                                        const RenderInputs &inputs) const
{
    float axisX[3] = {};
    float axisY[3] = {};
    BuildLiquidWaveBasis(inputs.settings.sceneUp, axisX, axisY);
    const WaterCausticsHalfGrid grid = ComputeWaterCausticsHalfGrid(inputs.width, inputs.height);

    WaterCausticsParams params;
    params.worldUpAndTime[0] = inputs.settings.sceneUp[0];
    params.worldUpAndTime[1] = inputs.settings.sceneUp[1];
    params.worldUpAndTime[2] = inputs.settings.sceneUp[2];
    params.worldUpAndTime[3] = inputs.settings.timeSec;

    params.axisXAndIntensity[0] = axisX[0];
    params.axisXAndIntensity[1] = axisX[1];
    params.axisXAndIntensity[2] = axisX[2];
    params.axisXAndIntensity[3] = inputs.settings.intensity;

    params.axisYAndReflected[0] = axisY[0];
    params.axisYAndReflected[1] = axisY[1];
    params.axisYAndReflected[2] = axisY[2];
    params.axisYAndReflected[3] = inputs.settings.reflectedIntensity;

    params.tuning[0] = inputs.settings.scale;
    params.tuning[1] = inputs.settings.dispersion;
    params.tuning[2] = inputs.settings.maxDistance;
    params.tuning[3] = inputs.settings.unitScale;

    params.countsAndSize[0] = uploadedPoolCount;
    params.countsAndSize[1] = grid.fullWidth;
    params.countsAndSize[2] = grid.fullHeight;
    params.countsAndSize[3] = upsampleFrameTag[frameIndex];

    params.halfAndSepSize[0] = grid.halfWidth;
    params.halfAndSepSize[1] = grid.halfHeight;
    params.halfAndSepSize[2] = grid.halfSep;
    params.halfAndSepSize[3] = grid.sep;

    rhi::writeBuffer(pCommandList, paramsBuffers[frameIndex], &params, sizeof(params));
    return grid;
}

bool RhiWaterCausticsPass::PrepareRenderBindings(nvrhi::ICommandList *pCommandList,
                                                 uint32_t frameIndex,
                                                 const RenderInputs &inputs,
                                                 nvrhi::BindingSetHandle &outLightSet,
                                                 uint32_t &outActiveAtlas)
{
    if (!UploadPoolsIfNeeded(pCommandList, inputs.pWaveBuild, inputs.staticGeneration) ||
        !IsAnyPoolReachableInFrustum(cachedAllPools, inputs))
    {
        return false;
    }

    outLightSet = directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::WaterCaustics);
    if (outLightSet == nullptr)
    {
        if (!warnedMissingLightSet)
        {
            warnedMissingLightSet = true;
            LogMessage(print, "Warning: RHI: RhiWaterCausticsPass skipped due to missing light set");
        }
        return false;
    }

    if (!EnsureRenderTargets(inputs.width, inputs.height))
    {
        return false;
    }

    ClearPendingResources(pCommandList, frameIndex);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) ||
        !PrepareSharedSets(target, inputs) ||
        !PrepareCausticsSets(target, frameIndex))
    {
        return false;
    }

    return UpdateLiquidWaveBinding(pCommandList, inputs.pLiquidWavePass, outActiveAtlas);
}

void RhiWaterCausticsPass::DispatchCausticsPasses(nvrhi::ICommandList *pCommandList,
                                                  uint32_t frameIndex,
                                                  const RenderInputs &inputs,
                                                  nvrhi::IBindingSet *lightSet,
                                                  uint32_t activeAtlas)
{
    FrameTarget &target = targets[frameIndex];
    for (uint32_t i = 0u; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    textureTable->TrackPendingTextures(pCommandList);

    upsampleFrameTag[frameIndex]++;
    if (upsampleFrameTag[frameIndex] == 0u)
    {
        pCommandList->clearBufferUInt(upsampleSeenBuffers[frameIndex], 0u);
        upsampleFrameTag[frameIndex] = 1u;
    }

    static constexpr uint32_t kInitArgs[4] = { 0u, 1u, 1u, 0u };
    rhi::writeBuffer(pCommandList, traceIndirectArgsBuffers[frameIndex], kInitArgs, sizeof(kInitArgs));
    rhi::writeBuffer(pCommandList, upsampleIndirectArgsBuffers[frameIndex], kInitArgs, sizeof(kInitArgs));

    const uint32_t maskWrite = tileMaskParity[frameIndex] & 1u;
    tileMaskParity[frameIndex] ^= 1u;
    const WaterCausticsHalfGrid grid = WriteParams(pCommandList, frameIndex, inputs);

    {
        nvrhi::ComputeState clsState;
        clsState.pipeline = classifyPipeline;
        clsState.addBindingSet(target.classifySets[maskWrite]);
        pCommandList->setComputeState(clsState);
        pCommandList->dispatch((grid.halfWidth + 7u) / 8u, (grid.halfHeight + 7u) / 8u, 1u);
    }

    {
        nvrhi::ComputeState state;
        state.pipeline = pipeline;
        state.setIndirectParams(traceIndirectArgsBuffers[frameIndex]);
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(target.causticsSets[maskWrite]);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(lightSet);
        state.addBindingSet(liquidWaveBinding.GetSet(activeAtlas));
        state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex));
        pCommandList->setComputeState(state);
        pCommandList->dispatchIndirect(0u);
    }

    {
        nvrhi::ComputeState upState;
        upState.pipeline = upsamplePipeline;
        upState.setIndirectParams(upsampleIndirectArgsBuffers[frameIndex]);
        upState.addBindingSet(target.upsampleSets[maskWrite]);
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

void RhiWaterCausticsPass::Render(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    ClearPendingResources(pCommandList, MAX_FRAMES_IN_FLIGHT);

    if (!inputs.settings.IsActive() || inputs.framebuffers == nullptr ||
        inputs.width == 0u || inputs.height == 0u)
    {
        frameActive[frameIndex] = false;
        return;
    }

    nvrhi::BindingSetHandle lightSet;
    uint32_t activeAtlas = 0u;
    if (!PrepareRenderBindings(pCommandList, frameIndex, inputs, lightSet, activeAtlas))
    {
        frameActive[frameIndex] = false;
        return;
    }

    DispatchCausticsPasses(pCommandList, frameIndex, inputs, lightSet.Get(), activeAtlas);
    frameActive[frameIndex] = true;
}

nvrhi::BindingSetHandle RhiWaterCausticsPass::GetComposeBindingSet(uint32_t frameIndex) const
{
    if (created && frameIndex < MAX_FRAMES_IN_FLIGHT && frameActive[frameIndex] &&
        composeBindingSets[frameIndex] != nullptr)
    {
        return composeBindingSets[frameIndex];
    }
    return fallbackComposeSet;
}

} // namespace qray
