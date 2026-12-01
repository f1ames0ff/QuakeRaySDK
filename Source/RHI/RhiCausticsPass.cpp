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

#include "RhiCausticsPass.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../Generated/ShaderCommonCFramebuf.h"
#include "../Shaders/CausticsConstants.h"
#include "../Utils.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

using namespace qray;

namespace
{
constexpr uint32_t CAUSTICS_GROUP_SIZE = 8;
constexpr uint32_t CAUSTICS_MAX_RESOLUTION = 1024;
constexpr uint32_t CAUSTICS_CELL_STRIDE = 80;
constexpr uint32_t CAUSTICS_PARAMS_STRIDE = 96;

constexpr uint32_t CAUSTICS_FLAG_REFL_VALID = 2;

static_assert(sizeof(RhiCausticsPass::Params) == CAUSTICS_PARAMS_STRIDE,
              "RhiCausticsPass::Params must match CausticsParams_BT");
static_assert(offsetof(RhiCausticsPass::Params, sourceMinAndStep) == 80);
static_assert(sizeof(RhiCausticsPass::MapParams) == CAUSTICS_MAP_PARAMS_STRIDE,
              "RhiCausticsPass::MapParams must match CausticsMapParams_BT");
constexpr uint32_t CAUSTICS_FRAMEBUFFER_SRV_OFFSET = ShFramebuffers_Count;
constexpr uint32_t CAUSTICS_VERTEX_DATA_BINDING_COUNT = 7;

const uint32_t CAUSTICS_VERTEX_DATA_BINDINGS[CAUSTICS_VERTEX_DATA_BINDING_COUNT] =
{
    BINDING_VERTEX_BUFFER_STATIC,
    BINDING_VERTEX_BUFFER_DYNAMIC,
    BINDING_INDEX_BUFFER_STATIC,
    BINDING_INDEX_BUFFER_DYNAMIC,
    BINDING_GEOMETRY_INSTANCES,
    BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
    BINDING_PREV_INDEX_BUFFER_DYNAMIC,
};

void LogMessage(const qray::RhiCausticsPass::PrintFunction &print, const std::string &message)
{
    if (print != nullptr)
    {
        print(message.c_str());
    }
}

bool LoadShader(nvrhi::IDevice *device,
                const std::string &folder,
                const char *name,
                nvrhi::ShaderHandle &shader,
                const qray::RhiCausticsPass::PrintFunction &print)
{
    if (device == nullptr)
    {
        return false;
    }

    const std::string path = folder + name;
    shader = qray::rhi::loadShader(device, path, nvrhi::ShaderType::Compute, path);

    if (shader == nullptr)
    {
        LogMessage(print, std::string("Warning: RHI: failed to load ") + path + ", the caustics pass is skipped");
        return false;
    }

    return true;
}
}

namespace qray
{

RhiCausticsPass::RhiCausticsPass() = default;

RhiCausticsPass::~RhiCausticsPass()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (Target &target : targets)
    {
        target.framebufferSet = nullptr;
        target.uniformSet = nullptr;
        target.vertexDataSet = nullptr;

        for (nvrhi::TextureHandle &texture : target.engineTextures)
        {
            texture = nullptr;
        }
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        paramsSets[i] = nullptr;
        compositeSets[i] = nullptr;
        binSets[i] = nullptr;
        reflBinSets[i] = nullptr;
        paramsBuffers[i] = nullptr;
        cellBuffers[i] = nullptr;
        reflCellBuffers[i] = nullptr;
        indexBuffers[i] = nullptr;
        reflIndexBuffers[i] = nullptr;
        mapParamsBuffers[i] = nullptr;
        mapEnergyBuffers[i] = nullptr;
        mapDepthBuffers[i] = nullptr;
        mapHistoryBuffers[i] = nullptr;
        mapFilteredBuffers[i] = nullptr;
        mapTemporalSets[i] = nullptr;
        mapFilterSets[i] = nullptr;
    }

    traceShader = nullptr;
    compositeShader = nullptr;
    binShader = nullptr;
    mapTemporalShader = nullptr;
    mapFilterShader = nullptr;
    tracePipeline = nullptr;
    compositePipeline = nullptr;
    binPipeline = nullptr;
    mapTemporalPipeline = nullptr;
    mapFilterPipeline = nullptr;
    tlasLayout = nullptr;
    uniformLayout = nullptr;
    vertexDataLayout = nullptr;
    traceParamsLayout = nullptr;
    compositeParamsLayout = nullptr;
    binLayout = nullptr;
    framebufferLayout = nullptr;
    mapTemporalLayout = nullptr;
    mapFilterLayout = nullptr;
    mapBuffersInitialized = false;
}

bool RhiCausticsPass::Create(nvrhi::IDevice *pDevice,
                             rhi::RhiFrameContext *pFrameContext,
                             rhi::RhiTextureTable *table,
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
    frameContext = pFrameContext;
    textureTable = table;

    if (device == nullptr || frameContext == nullptr || !frameContext->IsCreated())
    {
        LogMessage(print, "Warning: RHI: the caustics pass needs an RHI device and frame context");
        return false;
    }

    if (textureTable == nullptr || textureTable->GetLayout() == nullptr || textureTable->GetTable() == nullptr)
    {
        LogMessage(print, "Warning: RHI: the caustics pass needs the bindless texture table");
        return false;
    }

    if (!LoadShaders() || !CreateBindingLayouts() || !CreateComputePipelines() || !CreateFrameResources())
    {
        return false;
    }

    created = true;
    return true;
}

bool RhiCausticsPass::LoadShaders()
{
    return LoadShader(device, shaderFolderPath, "CmCaustics.comp.spv", traceShader, print) &&
           LoadShader(device, shaderFolderPath, "CmCausticsComposite.comp.spv", compositeShader, print) &&
           LoadShader(device, shaderFolderPath, "CmCausticsBin.comp.spv", binShader, print) &&
           LoadShader(device, shaderFolderPath, "CmCausticsMapTemporal.comp.spv", mapTemporalShader, print) &&
           LoadShader(device, shaderFolderPath, "CmCausticsMapFilter.comp.spv", mapFilterShader, print);
}

bool RhiCausticsPass::CreateBindingLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::All;
        desc.addItem(nvrhi::BindingLayoutItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN));
        tlasLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setConstantBufferOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM));
        uniformLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        for (uint32_t i = 0; i < CAUSTICS_VERTEX_DATA_BINDING_COUNT; i++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(CAUSTICS_VERTEX_DATA_BINDINGS[i]));
        }
        vertexDataLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(4));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(5));
        traceParamsLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0));
        for (uint32_t slot = 0; slot < 5; slot++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(slot));
        }
        compositeParamsLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        binLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets()
                                   .setShaderResourceOffset(CAUSTICS_FRAMEBUFFER_SRV_OFFSET)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(FB_IMAGE_INDEX_FINAL));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_SURFACE_POSITION));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_METALLIC_ROUGHNESS));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(FB_IMAGE_INDEX_NORMAL_GEOMETRY));
        framebufferLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4));
        mapTemporalLayout = device->createBindingLayout(desc);
    }
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(nvrhi::VulkanBindingOffsets().setShaderResourceOffset(0)
                                   .setUnorderedAccessViewOffset(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(3));
        mapFilterLayout = device->createBindingLayout(desc);
    }

    const bool ok = tlasLayout != nullptr && uniformLayout != nullptr && vertexDataLayout != nullptr &&
                    traceParamsLayout != nullptr && compositeParamsLayout != nullptr &&
                    binLayout != nullptr && framebufferLayout != nullptr &&
                    mapTemporalLayout != nullptr && mapFilterLayout != nullptr;
    if (!ok)
    {
        LogMessage(print, "Warning: RHI: failed to create a caustics pass binding layout");
    }
    return ok;
}

bool RhiCausticsPass::CreateComputePipelines()
{
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(traceShader);
        desc.addBindingLayout(tlasLayout);
        desc.addBindingLayout(uniformLayout);
        desc.addBindingLayout(vertexDataLayout);
        desc.addBindingLayout(textureTable->GetLayout());
        desc.addBindingLayout(traceParamsLayout);
        tracePipeline = rhi::createComputePipeline(device, desc, "RhiCausticsPass trace");
    }
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(binShader);
        desc.addBindingLayout(binLayout);
        binPipeline = rhi::createComputePipeline(device, desc, "RhiCausticsPass bin");
    }
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(mapTemporalShader);
        desc.addBindingLayout(mapTemporalLayout);
        mapTemporalPipeline = rhi::createComputePipeline(device, desc, "RhiCausticsPass map temporal");
    }
    {
        nvrhi::ComputePipelineDesc desc;
        desc.setComputeShader(mapFilterShader);
        desc.addBindingLayout(mapFilterLayout);
        mapFilterPipeline = rhi::createComputePipeline(device, desc, "RhiCausticsPass map filter");
    }

    const bool ok = tracePipeline != nullptr && binPipeline != nullptr &&
                    mapTemporalPipeline != nullptr && mapFilterPipeline != nullptr;
    if (!ok)
    {
        LogMessage(print, "Warning: RHI: failed to create a caustics pass compute pipeline");
    }
    return ok;
}

bool RhiCausticsPass::CreateFrameResources()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (!CreateFrameBuffers(i))
        {
            return false;
        }
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (!CreateFrameBindingSets(i))
        {
            return false;
        }
    }
    return true;
}

bool RhiCausticsPass::CreateFrameBuffers(uint32_t i)
{
    nvrhi::BufferDesc indexDesc;
    indexDesc.byteSize = (uint64_t(CAUSTICS_MAX_RESOLUTION) * CAUSTICS_MAX_RESOLUTION * 2 +
                          CAUSTICS_INDEX_HEADER_WORDS) * sizeof(uint32_t);
    indexDesc.structStride = sizeof(uint32_t);
    indexDesc.canHaveUAVs = true;
    indexDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    indexDesc.keepInitialState = true;
    indexBuffers[i] = rhi::createBuffer(device, indexDesc, "RhiCausticsPass indices " + std::to_string(i));
    reflIndexBuffers[i] = rhi::createBuffer(device, indexDesc, "RhiCausticsPass reflected indices " + std::to_string(i));

    nvrhi::BufferDesc paramsDesc;
    paramsDesc.byteSize = CAUSTICS_PARAMS_STRIDE;
    paramsDesc.structStride = CAUSTICS_PARAMS_STRIDE;
    paramsDesc.initialState = nvrhi::ResourceStates::CopyDest;
    paramsDesc.keepInitialState = true;
    paramsBuffers[i] = rhi::createBuffer(device, paramsDesc, "RhiCausticsPass params " + std::to_string(i));

    nvrhi::BufferDesc cellDesc;
    cellDesc.byteSize = uint64_t(CAUSTICS_MAX_RESOLUTION) * CAUSTICS_MAX_RESOLUTION * CAUSTICS_CELL_STRIDE;
    cellDesc.structStride = CAUSTICS_CELL_STRIDE;
    cellDesc.canHaveUAVs = true;
    cellDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    cellDesc.keepInitialState = true;
    cellBuffers[i] = rhi::createBuffer(device, cellDesc, "RhiCausticsPass cells " + std::to_string(i));
    reflCellBuffers[i] = rhi::createBuffer(device, cellDesc, "RhiCausticsPass reflected cells " + std::to_string(i));

    nvrhi::BufferDesc mapParamsDesc;
    mapParamsDesc.byteSize = CAUSTICS_MAP_PARAMS_STRIDE;
    mapParamsDesc.structStride = CAUSTICS_MAP_PARAMS_STRIDE;
    mapParamsDesc.initialState = nvrhi::ResourceStates::CopyDest;
    mapParamsDesc.keepInitialState = true;
    mapParamsBuffers[i] = rhi::createBuffer(device, mapParamsDesc, "RhiCausticsPass map params " + std::to_string(i));

    nvrhi::BufferDesc mapDesc;
    mapDesc.byteSize = uint64_t(CAUSTICS_MAP_MAX_RESOLUTION) * CAUSTICS_MAP_MAX_RESOLUTION * sizeof(uint32_t);
    mapDesc.structStride = sizeof(uint32_t);
    mapDesc.canHaveUAVs = true;
    mapDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    mapDesc.keepInitialState = true;
    mapEnergyBuffers[i] = rhi::createBuffer(device, mapDesc, "RhiCausticsPass map energy " + std::to_string(i));
    mapDepthBuffers[i] = rhi::createBuffer(device, mapDesc, "RhiCausticsPass map depth " + std::to_string(i));
    mapHistoryBuffers[i] = rhi::createBuffer(device, mapDesc, "RhiCausticsPass map history " + std::to_string(i));
    mapFilteredBuffers[i] = rhi::createBuffer(device, mapDesc, "RhiCausticsPass map filtered " + std::to_string(i));

    const bool ok = indexBuffers[i] != nullptr && reflIndexBuffers[i] != nullptr &&
                    paramsBuffers[i] != nullptr && cellBuffers[i] != nullptr && reflCellBuffers[i] != nullptr &&
                    mapParamsBuffers[i] != nullptr && mapEnergyBuffers[i] != nullptr &&
                    mapDepthBuffers[i] != nullptr && mapHistoryBuffers[i] != nullptr &&
                    mapFilteredBuffers[i] != nullptr;
    if (!ok)
    {
        LogMessage(print, "Warning: RHI: failed to create a caustics pass buffer");
    }
    return ok;
}

bool RhiCausticsPass::CreateFrameBindingSets(uint32_t i)
{
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, paramsBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, cellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, reflCellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, mapParamsBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(4, mapEnergyBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(5, mapDepthBuffers[i]));
        paramsSets[i] = device->createBindingSet(setDesc, traceParamsLayout);
    }
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, paramsBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, cellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, indexBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, reflCellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, reflIndexBuffers[i]));
        compositeSets[i] = device->createBindingSet(setDesc, compositeParamsLayout);
    }
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, paramsBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, cellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, indexBuffers[i]));
        binSets[i] = device->createBindingSet(setDesc, binLayout);
    }
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, paramsBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, reflCellBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, reflIndexBuffers[i]));
        reflBinSets[i] = device->createBindingSet(setDesc, binLayout);
    }
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, mapEnergyBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
            1, mapHistoryBuffers[(i + MAX_FRAMES_IN_FLIGHT - 1) % MAX_FRAMES_IN_FLIGHT]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, mapDepthBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, mapHistoryBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, mapParamsBuffers[i]));
        mapTemporalSets[i] = device->createBindingSet(setDesc, mapTemporalLayout);
    }
    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, mapHistoryBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, mapDepthBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, mapFilteredBuffers[i]));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(3, mapParamsBuffers[i]));
        mapFilterSets[i] = device->createBindingSet(setDesc, mapFilterLayout);
    }

    const bool ok = paramsSets[i] != nullptr && compositeSets[i] != nullptr && binSets[i] != nullptr &&
                    reflBinSets[i] != nullptr && mapTemporalSets[i] != nullptr && mapFilterSets[i] != nullptr;
    if (!ok)
    {
        LogMessage(print, "Warning: RHI: failed to create a caustics pass binding set");
    }
    return ok;
}

void RhiCausticsPass::ReleaseFramebufferTarget(Target &target)
{
    for (nvrhi::TextureHandle &texture : target.engineTextures)
    {
        if (texture != nullptr)
        {
            frameContext->Retire(texture);
            texture = nullptr;
        }
    }

    if (target.framebufferSet != nullptr)
    {
        frameContext->Retire(target.framebufferSet);
        target.framebufferSet = nullptr;
    }

    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
        target.uniformSet = nullptr;
    }

    target.uniformBuffer = nullptr;

    if (target.vertexDataSet != nullptr)
    {
        frameContext->Retire(target.vertexDataSet);
        target.vertexDataSet = nullptr;
    }

    if (target.tlasSet != nullptr)
    {
        frameContext->Retire(target.tlasSet);
        target.tlasSet = nullptr;
    }

    target.topLevel = nullptr;
    target.width = 0;
    target.height = 0;
    std::memset(target.imageHandles, 0, sizeof(target.imageHandles));
}

RhiCausticsPass::Target *RhiCausticsPass::PrepareFrame(uint32_t frameIndex,
                                                       const Framebuffers *pFramebuffers,
                                                       uint32_t width,
                                                       uint32_t height,
                                                       nvrhi::IBuffer *pUniformBuffer)
{
    if (pFramebuffers == nullptr || pUniformBuffer == nullptr)
    {
        if (!warnedMissingInputs)
        {
            warnedMissingInputs = true;
            LogMessage(print, "Warning: RHI: the caustics pass got no framebuffers or no global uniform, the pass is skipped");
        }
        return nullptr;
    }

    Target &target = targets[frameIndex];

    static const FramebufferImageIndex CAUSTICS_IMAGES[CAUSTICS_IMAGE_COUNT] =
    {
        FB_IMAGE_INDEX_FINAL,
        FB_IMAGE_INDEX_SURFACE_POSITION,
        FB_IMAGE_INDEX_METALLIC_ROUGHNESS,
        FB_IMAGE_INDEX_NORMAL_GEOMETRY,
    };

    const ResolutionState resolutionState = { width, height, 0, 0 };

    uint64_t imageHandles[CAUSTICS_IMAGE_COUNT] = {};
    uint64_t imageViews[CAUSTICS_IMAGE_COUNT] = {};
    VkFormat imageFormats[CAUSTICS_IMAGE_COUNT] = {};
    VkExtent2D imageExtents[CAUSTICS_IMAGE_COUNT] = {};

    for (uint32_t i = 0; i < CAUSTICS_IMAGE_COUNT; i++)
    {
        const auto [image, view, format, extent] =
            pFramebuffers->GetImageHandles(CAUSTICS_IMAGES[i], frameIndex, resolutionState);

        imageHandles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
        imageViews[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        imageFormats[i] = format;
        imageExtents[i] = extent;

        if (imageHandles[i] == 0)
        {
            return nullptr;
        }
    }

    bool framebuffersChanged = target.width != width || target.height != height;

    for (uint32_t i = 0; i < CAUSTICS_IMAGE_COUNT; i++)
    {
        framebuffersChanged = framebuffersChanged || target.imageHandles[i] != imageHandles[i];
    }

    if (framebuffersChanged)
    {
        ReleaseFramebufferTarget(target);

        for (uint32_t i = 0; i < CAUSTICS_IMAGE_COUNT; i++)
        {
            const std::string debugName = std::string("RhiCausticsPass ") +
                                          ShFramebuffers_DebugNames[CAUSTICS_IMAGES[i]] +
                                          " frame " + std::to_string(frameIndex);

            target.engineTextures[i] = rhi::wrapEngineStorageImage(
                device, imageHandles[i], imageViews[i], imageFormats[i],
                imageExtents[i].width, imageExtents[i].height, debugName);

            if (target.engineTextures[i] == nullptr)
            {
                LogMessage(print, "Warning: RHI: failed to wrap a caustics pass framebuffer image");
                ReleaseFramebufferTarget(target);
                return nullptr;
            }
        }

        std::memcpy(target.imageHandles, imageHandles, sizeof(target.imageHandles));
        target.width = width;
        target.height = height;
    }

    if (!PrepareFramebufferSets(target) || !PrepareUniformSet(target, pUniformBuffer))
    {
        return nullptr;
    }

    return &target;
}

bool RhiCausticsPass::PrepareFramebufferSets(Target &target)
{
    if (target.framebufferSet != nullptr)
    {
        return true;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(FB_IMAGE_INDEX_FINAL,
                                                       target.engineTextures[0].Get()));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_SURFACE_POSITION,
                                                       target.engineTextures[1].Get()));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_METALLIC_ROUGHNESS,
                                                       target.engineTextures[2].Get()));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(FB_IMAGE_INDEX_NORMAL_GEOMETRY,
                                                       target.engineTextures[3].Get()));

    target.framebufferSet = device->createBindingSet(setDesc, framebufferLayout);

    if (target.framebufferSet == nullptr)
    {
        if (!warnedBadTable)
        {
            warnedBadTable = true;
            LogMessage(print, "Warning: RHI: failed to create the caustics pass framebuffer set");
        }
        return false;
    }

    return true;
}

bool RhiCausticsPass::PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet != nullptr && target.uniformBuffer == pUniformBuffer)
    {
        return true;
    }

    if (target.uniformSet != nullptr)
    {
        frameContext->Retire(target.uniformSet);
        target.uniformSet = nullptr;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));

    target.uniformSet = device->createBindingSet(setDesc, uniformLayout);

    if (target.uniformSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the caustics pass uniform set");
        return false;
    }

    target.uniformBuffer = pUniformBuffer;
    return true;
}

bool RhiCausticsPass::PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData)
{
    nvrhi::IBuffer *buffers[CAUSTICS_VERTEX_DATA_BINDING_COUNT] =
    {
        vertexData.staticVertices,
        vertexData.dynamicVertices,
        vertexData.staticIndices,
        vertexData.dynamicIndices,
        vertexData.geometryInstances,
        vertexData.dynamicVerticesPrev,
        vertexData.prevDynamicIndices,
    };

    bool changed = target.vertexDataSet == nullptr;

    for (uint32_t i = 0; i < CAUSTICS_VERTEX_DATA_BINDING_COUNT && !changed; i++)
    {
        changed = target.vertexDataBuffers[i] != buffers[i];
    }

    if (!changed)
    {
        return true;
    }

    if (!vertexData.IsComplete())
    {
        return false;
    }

    if (target.vertexDataSet != nullptr)
    {
        frameContext->Retire(target.vertexDataSet);
        target.vertexDataSet = nullptr;
    }

    nvrhi::BindingSetDesc setDesc;

    for (uint32_t i = 0; i < CAUSTICS_VERTEX_DATA_BINDING_COUNT; i++)
    {
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(
            CAUSTICS_VERTEX_DATA_BINDINGS[i], buffers[i]));
    }

    target.vertexDataSet = device->createBindingSet(setDesc, vertexDataLayout);

    if (target.vertexDataSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the caustics pass vertex-data set");
        return false;
    }

    for (uint32_t i = 0; i < CAUSTICS_VERTEX_DATA_BINDING_COUNT; i++)
    {
        target.vertexDataBuffers[i] = buffers[i];
    }

    return true;
}

bool RhiCausticsPass::PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel)
{
    if (target.tlasSet != nullptr && target.topLevel == pTopLevel)
    {
        return true;
    }

    if (target.tlasSet != nullptr)
    {
        frameContext->Retire(target.tlasSet);
        target.tlasSet = nullptr;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN,
                                                                 pTopLevel));

    target.tlasSet = device->createBindingSet(setDesc, tlasLayout);

    if (target.tlasSet == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create the caustics pass TLAS set");
        return false;
    }

    target.topLevel = pTopLevel;
    return true;
}

void RhiCausticsPass::RenderTrace(const TraceInputs &inputs)
{
    if (inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const uint32_t frameIndex = inputs.frameIndex;
    traceValid[frameIndex] = false;

    if (!created || !ValidateTraceInputs(inputs))
    {
        return;
    }

    Target &target = targets[frameIndex];
    if (!PrepareUniformSet(target, inputs.uniformBuffer) || !PrepareTlasSet(target, inputs.topLevel))
    {
        return;
    }

    if (!PrepareVertexDataSet(target, *inputs.vertexData))
    {
        if (!warnedSkip)
        {
            warnedSkip = true;
            LogMessage(print, "RHI: caustics: skipped, the vertex-data buffers are incomplete");
        }
        return;
    }

    const Params &params = *inputs.params;
    const MapParams &mapParams = *inputs.mapParams;

    uint8_t paramsBytes[CAUSTICS_PARAMS_STRIDE] = {};
    std::memcpy(paramsBytes, &params, sizeof(params));
    rhi::writeBuffer(inputs.commandList, paramsBuffers[frameIndex], paramsBytes, sizeof(paramsBytes));

    uint8_t mapParamsBytes[CAUSTICS_MAP_PARAMS_STRIDE] = {};
    std::memcpy(mapParamsBytes, &mapParams, sizeof(mapParams));
    rhi::writeBuffer(inputs.commandList, mapParamsBuffers[frameIndex], mapParamsBytes, sizeof(mapParamsBytes));

    if ((params.gridSize[2] & CAUSTICS_FLAG_PROJECTED) != 0)
    {
        traceValid[frameIndex] = true;
        return;
    }

    const bool mapMode = (params.gridSize[2] & CAUSTICS_FLAG_MAP) != 0;
    const bool reflValid = !mapMode && (params.gridSize[2] & CAUSTICS_FLAG_REFL_VALID) != 0;
    const uint32_t resolution = params.gridSize[0];

    if (mapMode)
    {
        ResetMapBuffers(inputs.commandList, frameIndex, mapParams.historyWeight);
    }
    else
    {
        ResetIndexBuffers(inputs.commandList, frameIndex, reflValid);
    }

    {
        nvrhi::ComputeState state;
        state.setPipeline(tracePipeline);
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(paramsSets[frameIndex]);
        inputs.commandList->setComputeState(state);

        const uint32_t groups = Utils::GetWorkGroupCount(resolution, CAUSTICS_GROUP_SIZE);
        inputs.commandList->dispatch(groups, groups, 1);
    }

    if (mapMode)
    {
        const uint32_t mapResolution = std::min(mapParams.resolution, CAUSTICS_MAP_MAX_RESOLUTION);
        DispatchMapPasses(inputs.commandList, frameIndex, mapResolution);
    }
    else
    {
        DispatchBinPasses(inputs.commandList, frameIndex, resolution, reflValid);
    }

    traceValid[frameIndex] = true;
}

namespace
{

bool AreFloatValuesFinite(const float *values, uint32_t count)
{
    for (uint32_t i = 0; i < count; i++)
    {
        if (!std::isfinite(values[i]))
        {
            return false;
        }
    }
    return true;
}

bool AreCausticsParamsFinite(const RhiCausticsPass::Params &params)
{
    return AreFloatValuesFinite(params.sunDirection, 4) &&
           AreFloatValuesFinite(params.sunColor, 3) &&
           AreFloatValuesFinite(params.gridMinAndTexel, 4) &&
           AreFloatValuesFinite(params.sourceMinAndStep, 4) &&
           AreFloatValuesFinite(params.gatherParams, 4);
}

bool AreCausticsParamRangesValid(const RhiCausticsPass::Params &params)
{
    const uint32_t resolution = params.gridSize[0];
    const float texelSize = params.gridMinAndTexel[2];
    const float extent = texelSize * static_cast<float>(resolution);
    return resolution > 0 && resolution <= CAUSTICS_MAX_RESOLUTION &&
           texelSize > 0.0f && extent > 0.0f && std::isfinite(extent) &&
           params.sunDirection[2] > 0.05f &&
           params.sourceMinAndStep[2] > 0.0f &&
           params.gatherParams[0] > 0.0f;
}

bool HasRequiredTraceInputs(const RhiCausticsPass::TraceInputs &inputs)
{
    return inputs.commandList != nullptr && inputs.params != nullptr &&
           inputs.mapParams != nullptr && inputs.vertexData != nullptr &&
           inputs.width != 0 && inputs.height != 0 &&
           inputs.topLevel != nullptr && inputs.uniformBuffer != nullptr;
}

} // namespace

bool RhiCausticsPass::ValidateTraceInputs(const TraceInputs &inputs)
{
    if (!HasRequiredTraceInputs(inputs))
    {
        return false;
    }

    const Params &params = *inputs.params;
    if (!AreCausticsParamsFinite(params) || !AreCausticsParamRangesValid(params))
    {
        if (!warnedSkip)
        {
            warnedSkip = true;
            LogMessage(print, std::string("RHI: caustics: skipped, resolution ") +
                                  std::to_string(params.gridSize[0]) +
                                  ", texel " + std::to_string(params.gridMinAndTexel[2]) +
                                  ", sunZ " + std::to_string(params.sunDirection[2]));
        }
        return false;
    }

    return true;
}

void RhiCausticsPass::ResetMapBuffers(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, float historyWeight)
{
    pCommandList->clearBufferUInt(mapEnergyBuffers[frameIndex], 0);
    pCommandList->setBufferState(mapEnergyBuffers[frameIndex], nvrhi::ResourceStates::UnorderedAccess);

    if (!mapBuffersInitialized || historyWeight <= 0.0f)
    {
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
        {
            pCommandList->clearBufferUInt(mapHistoryBuffers[i], 0);
            pCommandList->clearBufferUInt(mapFilteredBuffers[i], 0);
            pCommandList->clearBufferUInt(mapDepthBuffers[i], UINT32_MAX);
            pCommandList->setBufferState(mapHistoryBuffers[i], nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->setBufferState(mapFilteredBuffers[i], nvrhi::ResourceStates::UnorderedAccess);
            pCommandList->setBufferState(mapDepthBuffers[i], nvrhi::ResourceStates::UnorderedAccess);
        }
        mapBuffersInitialized = true;
    }
    pCommandList->commitBarriers();
}

void RhiCausticsPass::ResetIndexBuffers(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, bool reflValid)
{
    pCommandList->clearBufferUInt(indexBuffers[frameIndex], UINT32_MAX);
    pCommandList->setBufferState(indexBuffers[frameIndex], nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    uint32_t indexHeader[CAUSTICS_INDEX_HEADER_WORDS] = {};
    for (uint32_t level = 0; level <= CAUSTICS_MAX_BIN_LEVEL; level++)
    {
        const uint32_t base = 1 + level * CAUSTICS_BIN_LEVEL_WORDS;
        indexHeader[base] = UINT32_MAX;
        indexHeader[base + 1] = UINT32_MAX;
        indexHeader[base + 2] = UINT32_MAX;
    }
    rhi::writeBuffer(pCommandList, indexBuffers[frameIndex], indexHeader, sizeof(indexHeader));

    if (reflValid)
    {
        pCommandList->clearBufferUInt(reflIndexBuffers[frameIndex], UINT32_MAX);
        pCommandList->setBufferState(reflIndexBuffers[frameIndex], nvrhi::ResourceStates::UnorderedAccess);
        pCommandList->commitBarriers();
        rhi::writeBuffer(pCommandList, reflIndexBuffers[frameIndex], indexHeader, sizeof(indexHeader));
    }
}

void RhiCausticsPass::DispatchMapPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t mapResolution)
{
    if (mapResolution == 0)
    {
        return;
    }

    const uint32_t mapGroups = Utils::GetWorkGroupCount(mapResolution, CAUSTICS_GROUP_SIZE);
    {
        nvrhi::ComputeState state;
        state.setPipeline(mapTemporalPipeline);
        state.addBindingSet(mapTemporalSets[frameIndex]);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(mapGroups, mapGroups, 1);
    }
    {
        nvrhi::ComputeState state;
        state.setPipeline(mapFilterPipeline);
        state.addBindingSet(mapFilterSets[frameIndex]);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(mapGroups, mapGroups, 1);
    }
}

void RhiCausticsPass::DispatchBinPasses(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        uint32_t resolution,
                                        bool reflValid)
{
    const uint32_t groups = Utils::GetWorkGroupCount(resolution, CAUSTICS_GROUP_SIZE);
    {
        nvrhi::ComputeState state;
        state.setPipeline(binPipeline);
        state.addBindingSet(binSets[frameIndex]);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(groups, groups, 1);
    }
    if (reflValid)
    {
        nvrhi::ComputeState state;
        state.setPipeline(binPipeline);
        state.addBindingSet(reflBinSets[frameIndex]);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(groups, groups, 1);
    }
}

void RhiCausticsPass::RenderDiagnostics(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        const Framebuffers *pFramebuffers,
                                        uint32_t width,
                                        uint32_t height,
                                        nvrhi::IBuffer *pUniformBuffer)
{
    if (!created || compositePipeline == nullptr || pCommandList == nullptr ||
        frameIndex >= MAX_FRAMES_IN_FLIGHT || width == 0 || height == 0 ||
        !HasTraceResult(frameIndex))
    {
        return;
    }

    Target *pTarget = PrepareFrame(frameIndex, pFramebuffers, width, height, pUniformBuffer);
    if (pTarget == nullptr)
    {
        return;
    }

    Target &target = *pTarget;

    for (uint32_t i = 0; i < CAUSTICS_IMAGE_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(target.engineTextures[i], nvrhi::AllSubresources,
                                               nvrhi::ResourceStates::UnorderedAccess);
    }

    {
        nvrhi::ComputeState state;
        state.setPipeline(compositePipeline);
        state.addBindingSet(target.framebufferSet);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(compositeSets[frameIndex]);
        pCommandList->setComputeState(state);

        pCommandList->dispatch(Utils::GetWorkGroupCount(width, CAUSTICS_GROUP_SIZE),
                               Utils::GetWorkGroupCount(height, CAUSTICS_GROUP_SIZE), 1);
    }

    for (uint32_t i = 1; i < CAUSTICS_IMAGE_COUNT; i++)
    {
        pCommandList->setTextureState(target.engineTextures[i], nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }

    pCommandList->setTextureState(target.engineTextures[0], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(target.engineTextures[0], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::UnorderedAccess);
}

nvrhi::IBuffer *RhiCausticsPass::GetCellBuffer(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return cellBuffers[frameIndex].Get();
}

nvrhi::IBuffer *RhiCausticsPass::GetReflCellBuffer(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return reflCellBuffers[frameIndex].Get();
}

nvrhi::IBuffer *RhiCausticsPass::GetIndexBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? indexBuffers[frameIndex].Get() : nullptr;
}

nvrhi::IBuffer *RhiCausticsPass::GetReflIndexBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? reflIndexBuffers[frameIndex].Get() : nullptr;
}

nvrhi::IBuffer *RhiCausticsPass::GetParamsBuffer(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }

    return paramsBuffers[frameIndex].Get();
}

nvrhi::IBuffer *RhiCausticsPass::GetMapFilteredBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? mapFilteredBuffers[frameIndex].Get() : nullptr;
}

nvrhi::IBuffer *RhiCausticsPass::GetMapDepthBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? mapDepthBuffers[frameIndex].Get() : nullptr;
}

nvrhi::IBuffer *RhiCausticsPass::GetMapParamsBuffer(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT ? mapParamsBuffers[frameIndex].Get() : nullptr;
}

bool RhiCausticsPass::HasTraceResult(uint32_t frameIndex) const
{
    return frameIndex < MAX_FRAMES_IN_FLIGHT && traceValid[frameIndex];
}

void RhiCausticsPass::ReleaseTargets()
{
    for (Target &target : targets)
    {
        ReleaseFramebufferTarget(target);
    }
}

}
