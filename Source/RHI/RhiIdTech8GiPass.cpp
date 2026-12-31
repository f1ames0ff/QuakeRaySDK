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

#include "RhiIdTech8GiPass.h"

#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"
#include "RhiRtDirectPass.h"
#include "RhiRtIndirectPass.h"
#include "RhiTextureSource.h"
#include "RhiTextureTable.h"

#include "../Generated/ShaderCommonC.h"

#include <algorithm>
#include <bit>
#include <cstring>
#include <initializer_list>

namespace qray
{

namespace
{

constexpr const char *FINAL_GATHER_SHADER_FILE = "CmFinalGather.comp.spv";
constexpr const char *WRC_WARMUP_PREP_SHADER_FILE = "CmPrepareWrcWarmupIndirect.comp.spv";
constexpr const char *WRC_WARMUP_SHADER_FILE = "CmWrcWarmupShade.comp.spv";
constexpr const char *GI_DENOISE_SHADER_FILE = "CmGiDenoiseSeparable.comp.spv";
constexpr const char *GI_UPSCALE_SHADER_FILE = "CmGiUpscaleTemporal.comp.spv";
constexpr const char *SSDO_TRACE_SHADER_FILE = "CmSsdoTrace.comp.spv";
constexpr const char *SSDO_DENOISE_SHADER_FILE = "CmSsdoDenoiseTemporal.comp.spv";

constexpr FramebufferImageIndex kGiInputImages[RhiIdTech8GiPass::FB_INPUT_COUNT] = {
    FB_IMAGE_INDEX_NORMAL,                // 0
    FB_IMAGE_INDEX_NORMAL_GEOMETRY,       // 1
    FB_IMAGE_INDEX_METALLIC_ROUGHNESS,    // 2
    FB_IMAGE_INDEX_SURFACE_POSITION,      // 3
    FB_IMAGE_INDEX_VIEW_DIRECTION,        // 4
    FB_IMAGE_INDEX_THROUGHPUT,            // 5
    FB_IMAGE_INDEX_ALBEDO,                // 6
    FB_IMAGE_INDEX_Q2_CLUSTER,            // 7
    FB_IMAGE_INDEX_MOTION,                // 8
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH,         // 9
    FB_IMAGE_INDEX_Q2_VIEW_DEPTH_PREV,    // 10
    FB_IMAGE_INDEX_SURFACE_POSITION_PREV, // 11
    FB_IMAGE_INDEX_NORMAL_GEOMETRY_PREV,  // 12
    FB_IMAGE_INDEX_IS_SKY,                // 13
    FB_IMAGE_INDEX_SCREEN_EMIS_R_T,       // 14
};

constexpr uint32_t kSsdoSrvSlots[] = { 0u, 1u, 3u, 5u, 8u, 9u, 10u, 11u, 12u, 13u, 14u };
constexpr uint32_t kSsdoExclusiveSrvSlots[] = { 10u, 14u };

void LogMessage(const RhiIdTech8GiPass::PrintFunction &print, const char *pMessage)
{
    if (print)
    {
        print(pMessage);
    }
}

bool ValidateUniformWrap(nvrhi::IBuffer *pUniformBuffer)
{
    return pUniformBuffer != nullptr && pUniformBuffer->getDesc().isConstantBuffer &&
           !pUniformBuffer->getDesc().isVolatile;
}

constexpr uint32_t kVertexDataBindings[RhiIdTech8GiPass::VERTEX_DATA_BUFFER_COUNT] = {
    BINDING_VERTEX_BUFFER_STATIC,
    BINDING_VERTEX_BUFFER_DYNAMIC,
    BINDING_INDEX_BUFFER_STATIC,
    BINDING_INDEX_BUFFER_DYNAMIC,
    BINDING_GEOMETRY_INSTANCES,
    BINDING_PREV_POSITIONS_BUFFER_DYNAMIC,
    BINDING_PREV_INDEX_BUFFER_DYNAMIC,
};

void FillVertexDataBufferArray(const RhiRtPrimaryPass::VertexData &vd,
                               nvrhi::IBuffer *(&outBuffers)[RhiIdTech8GiPass::VERTEX_DATA_BUFFER_COUNT])
{
    outBuffers[0] = vd.staticVertices;
    outBuffers[1] = vd.dynamicVertices;
    outBuffers[2] = vd.staticIndices;
    outBuffers[3] = vd.dynamicIndices;
    outBuffers[4] = vd.geometryInstances;
    outBuffers[5] = vd.dynamicVerticesPrev;
    outBuffers[6] = vd.prevDynamicIndices;
}

bool ValidateVertexBuffers(const RhiRtPrimaryPass::VertexData &vd)
{
    nvrhi::IBuffer *buffers[RhiIdTech8GiPass::VERTEX_DATA_BUFFER_COUNT] = {};
    FillVertexDataBufferArray(vd, buffers);
    for (nvrhi::IBuffer *pBuffer : buffers)
    {
        if (pBuffer == nullptr || pBuffer->getDesc().structStride == 0)
        {
            return false;
        }
    }
    return true;
}

nvrhi::VulkanBindingOffsets DirectRawOffsets()
{
    return nvrhi::VulkanBindingOffsets()
        .setShaderResourceOffset(0)
        .setUnorderedAccessViewOffset(0)
        .setConstantBufferOffset(0)
        .setSamplerOffset(0);
}

} // namespace

RhiIdTech8GiPass::RhiIdTech8GiPass() = default;

RhiIdTech8GiPass::~RhiIdTech8GiPass()
{
    Destroy();
}

static bool HasValidDependencyLayouts(const RhiRtDirectPass *directPass,
                                    const RhiRtIndirectPass *indirectPass)
{
    return directPass != nullptr && directPass->IsCreated() &&
           directPass->GetCloudShadowLayout() != nullptr &&
           indirectPass != nullptr && indirectPass->IsCreated() &&
           indirectPass->GetBlueNoiseLayout() != nullptr &&
           indirectPass->GetCubemapLayout() != nullptr &&
           indirectPass->GetRenderCubemapLayout() != nullptr;
}

bool RhiIdTech8GiPass::ValidateCreateDependencies() const
{
    const bool hasCoreDeps =
        device != nullptr && frameContext != nullptr && frameContext->IsCreated() &&
        textureTable != nullptr && textureTable->IsCreated() &&
        primaryPass != nullptr && primaryPass->IsCreated();
    if (!hasCoreDeps || !HasValidDependencyLayouts(directPass, indirectPass))
    {
        LogMessage(print, "Warning: RHI: idTech8 GI pass missing required RHI dependencies");
        return false;
    }
    return true;
}

bool RhiIdTech8GiPass::Create(const CreateDesc &desc)
{
    if (created)
    {
        return true;
    }

    device = desc.device;
    frameContext = desc.frameContext;
    textureTable = desc.textureTable;
    primaryPass = desc.primaryPass;
    directPass = desc.directPass;
    indirectPass = desc.indirectPass;
    print = desc.print;
    shaderFolderPath = desc.shaderFolderPath != nullptr ? desc.shaderFolderPath : "";

    if (!ValidateCreateDependencies())
    {
        return false;
    }

    if constexpr (nvrhi::c_MaxBindingLayouts < 13)
    {
        LogMessage(print, "Warning: RHI: idTech8 GI pass requires c_MaxBindingLayouts >= 13");
        return false;
    }

    if (!CreateLayouts() || !CreateFallbackTextures() || !CreateWrcWarmupResources() || !LoadAndCreatePipelines())
    {
        Destroy();
        return false;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        RefreshComposeSets(i, false, false);
    }

    created = true;
    return true;
}

nvrhi::TextureHandle RhiIdTech8GiPass::CreateOwnedTexture(uint32_t width,
                                                          uint32_t height,
                                                          uint32_t mipLevels,
                                                          nvrhi::Format format,
                                                          const char *debugName) const
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.width = std::max(width, 1u);
    desc.height = std::max(height, 1u);
    desc.mipLevels = std::max(mipLevels, 1u);
    desc.format = format;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = debugName;
    return rhi::createTexture(device, desc, desc.debugName);
}

nvrhi::BindingLayoutHandle RhiIdTech8GiPass::CreateSrvUavLayout(uint32_t srvCount,
                                                                uint32_t uavStart,
                                                                uint32_t uavCount) const
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(DirectRawOffsets());
    for (uint32_t b = 0; b < srvCount; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
    }
    for (uint32_t b = 0; b < uavCount; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(uavStart + b));
    }
    return device->createBindingLayout(desc);
}

static nvrhi::BindingLayoutHandle CreateFinalGatherLayout(nvrhi::IDevice *device)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(DirectRawOffsets());
    for (uint32_t b = 0; b < 10u; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
    }
    for (uint32_t b = 16u; b < 20u; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(b));
    }
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(20u));
    desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(21u));
    return device->createBindingLayout(desc);
}

static nvrhi::BindingLayoutHandle CreateSsdoDenoiseLayout(nvrhi::IDevice *device)
{
    nvrhi::BindingLayoutDesc desc;
    desc.visibility = nvrhi::ShaderType::Compute;
    desc.setBindingOffsets(DirectRawOffsets());
    for (uint32_t b = 0; b < 12u; b++)
    {
        desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
    }
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(16u));
    desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(17u));
    desc.addItem(nvrhi::BindingLayoutItem::Sampler(18u));
    return device->createBindingLayout(desc);
}

bool RhiIdTech8GiPass::CreateLayouts()
{
    finalGatherLayout = CreateFinalGatherLayout(device);
    denoiseLayout = CreateSrvUavLayout(8u, 16u, 4u);
    upscaleLayout = CreateSrvUavLayout(17u, 20u, 2u);
    ssdoTraceLayout = CreateSrvUavLayout(6u, 16u, 1u);
    ssdoDenoiseLayout = CreateSsdoDenoiseLayout(device);
    composeBindingLayout = CreateSrvUavLayout(3u, 0u, 0u);

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.addItem(nvrhi::BindingLayoutItem::PushConstants(0, sizeof(uint32_t)));
        pushConstantLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(0u));
        wrcWarmupPrepLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0u));
        desc.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1u));
        wrcWarmupShadeLayout = device->createBindingLayout(desc);
    }

    if (finalGatherLayout == nullptr || denoiseLayout == nullptr ||
        upscaleLayout == nullptr || pushConstantLayout == nullptr ||
        wrcWarmupPrepLayout == nullptr || wrcWarmupShadeLayout == nullptr ||
        ssdoTraceLayout == nullptr || ssdoDenoiseLayout == nullptr ||
        composeBindingLayout == nullptr || !CreateSpecularLayouts())
    {
        LogMessage(print, "Warning: RHI: failed to create idTech8 GI binding layouts");
        return false;
    }
    return true;
}

bool RhiIdTech8GiPass::CreateFallbackTextures()
{
    fallbackBlackTex = CreateOwnedTexture(1, 1, 1, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fallback black");
    fallbackBlackUIntTex = CreateOwnedTexture(1, 1, 1, nvrhi::Format::R32_UINT, "IdTech8 fallback black uint");
    fallbackHiZTex = CreateOwnedTexture(1, 1, 1, nvrhi::Format::RG16_FLOAT, "IdTech8 fallback HiZ");
    fallbackSsdoTex = CreateOwnedTexture(1, 1, 1, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fallback SSDO");
    fallbackZeroRgTex = CreateOwnedTexture(1, 1, 1, nvrhi::Format::RG16_FLOAT, "IdTech8 fallback RG");
    if (fallbackBlackTex == nullptr || fallbackBlackUIntTex == nullptr ||
        fallbackHiZTex == nullptr || fallbackSsdoTex == nullptr || fallbackZeroRgTex == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create idTech8 GI fallback textures");
        return false;
    }
    const nvrhi::SamplerDesc ssdoSamplerDesc = nvrhi::SamplerDesc()
        .setMinFilter(true)
        .setMagFilter(true)
        .setMipFilter(false)
        .setAllAddressModes(nvrhi::SamplerAddressMode::ClampToEdge);
    ssdoLinearSampler = rhi::createSampler(device, ssdoSamplerDesc, "IdTech8 SSDO linear sampler");
    if (ssdoLinearSampler == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create idTech8 SSDO linear sampler");
        return false;
    }
    fallbackClearPending = true;
    return true;
}

bool RhiIdTech8GiPass::CreateWrcWarmupResources()
{
    nvrhi::BufferDesc cellsDesc;
    cellsDesc.byteSize = uint64_t(MAX_WRC_WARMUP_CELLS) * WRC_WARMUP_CELL_STRIDE;
    cellsDesc.structStride = WRC_WARMUP_CELL_STRIDE;
    cellsDesc.canHaveUAVs = true;
    cellsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    cellsDesc.keepInitialState = true;
    cellsDesc.debugName = "IdTech8 WRC warmup cells";
    wrcWarmupCells = rhi::createBuffer(device, cellsDesc, cellsDesc.debugName);

    nvrhi::BufferDesc argsDesc;
    argsDesc.byteSize = 256u;
    argsDesc.structStride = 4u;
    argsDesc.canHaveUAVs = true;
    argsDesc.isDrawIndirectArgs = true;
    argsDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    argsDesc.keepInitialState = true;
    argsDesc.debugName = "IdTech8 WRC warmup indirect args";
    wrcWarmupIndirectArgs = rhi::createBuffer(device, argsDesc, argsDesc.debugName);

    if (wrcWarmupCells == nullptr || wrcWarmupIndirectArgs == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create WRC warmup buffers");
        return false;
    }

    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(0u, wrcWarmupIndirectArgs));
        wrcWarmupPrepSet = device->createBindingSet(setDesc, wrcWarmupPrepLayout);
    }

    {
        nvrhi::BindingSetDesc setDesc;
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0u, wrcWarmupCells));
        setDesc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1u, wrcWarmupIndirectArgs));
        wrcWarmupShadeSet = device->createBindingSet(setDesc, wrcWarmupShadeLayout);
    }

    return wrcWarmupPrepSet != nullptr && wrcWarmupShadeSet != nullptr;
}

bool RhiIdTech8GiPass::CreateGiPipeline()
{
    finalGatherShader = rhi::loadShader(device, shaderFolderPath + FINAL_GATHER_SHADER_FILE,
                                        nvrhi::ShaderType::Compute, "CmFinalGather");
    if (finalGatherShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load CmFinalGather.comp.spv");
        return false;
    }

    nvrhi::ComputePipelineDesc desc;
    desc.CS = finalGatherShader;
    desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());           // 0
    desc.bindingLayouts.push_back(finalGatherLayout);                      // 1
    desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());        // 2
    desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout());     // 3
    desc.bindingLayouts.push_back(textureTable->GetLayout());              // 4
    desc.bindingLayouts.push_back(indirectPass->GetBlueNoiseLayout());     // 5
    desc.bindingLayouts.push_back(directPass->GetLightLayout(rhi::LightSetConsumer::FinalGather)); // 6
    desc.bindingLayouts.push_back(indirectPass->GetCubemapLayout());       // 7
    desc.bindingLayouts.push_back(indirectPass->GetRenderCubemapLayout()); // 8
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 9
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 10
    desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());       // 11
    desc.bindingLayouts.push_back(pushConstantLayout);
    finalGatherPipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass final gather");
    return finalGatherPipeline != nullptr;
}

bool RhiIdTech8GiPass::CreateWrcWarmupPipelines()
{
    wrcWarmupPrepShader = rhi::loadShader(device, shaderFolderPath + WRC_WARMUP_PREP_SHADER_FILE,
                                          nvrhi::ShaderType::Compute, "CmPrepareWrcWarmupIndirect");
    wrcWarmupShadeShader = rhi::loadShader(device, shaderFolderPath + WRC_WARMUP_SHADER_FILE,
                                           nvrhi::ShaderType::Compute, "CmWrcWarmupShade");
    if (wrcWarmupPrepShader == nullptr || wrcWarmupShadeShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load WRC warmup compute shaders");
        return false;
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = wrcWarmupPrepShader;
        desc.bindingLayouts.push_back(wrcWarmupPrepLayout);
        wrcWarmupPrepPipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass WRC warmup prep");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = wrcWarmupShadeShader;
        desc.bindingLayouts.push_back(primaryPass->GetTlasLayout());       // 0
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 1
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());    // 2
        desc.bindingLayouts.push_back(primaryPass->GetVertexDataLayout()); // 3
        desc.bindingLayouts.push_back(textureTable->GetLayout());          // 4
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 5
        desc.bindingLayouts.push_back(directPass->GetLightLayout(rhi::LightSetConsumer::WrcWarmupShade)); // 6
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 7
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 8
        desc.bindingLayouts.push_back(wrcWarmupShadeLayout);               // 9
        desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());       // 10
        desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());   // 11
        desc.bindingLayouts.push_back(directPass->GetCloudShadowLayout()); // 12
        wrcWarmupShadePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass WRC warmup shade");
    }

    return wrcWarmupPrepPipeline != nullptr && wrcWarmupShadePipeline != nullptr;
}

bool RhiIdTech8GiPass::CreateDenoiseAndUpscalePipelines()
{
    giDenoiseShader = rhi::loadShader(device, shaderFolderPath + GI_DENOISE_SHADER_FILE,
                                      nvrhi::ShaderType::Compute, "CmGiDenoiseSeparable");
    giUpscaleShader = rhi::loadShader(device, shaderFolderPath + GI_UPSCALE_SHADER_FILE,
                                      nvrhi::ShaderType::Compute, "CmGiUpscaleTemporal");
    if (giDenoiseShader == nullptr || giUpscaleShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load GI denoise/upscale shaders");
        return false;
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = giDenoiseShader;
        desc.bindingLayouts.push_back(denoiseLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        desc.bindingLayouts.push_back(pushConstantLayout);
        giDenoisePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass gi denoise");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = giUpscaleShader;
        desc.bindingLayouts.push_back(upscaleLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        desc.bindingLayouts.push_back(directPass->GetLightLayout(rhi::LightSetConsumer::GiUpscale));
        desc.bindingLayouts.push_back(pushConstantLayout);
        giUpscalePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass gi upscale");
    }

    return giDenoisePipeline != nullptr && giUpscalePipeline != nullptr;
}

bool RhiIdTech8GiPass::CreateSsdoPipelines()
{
    ssdoTraceShader = rhi::loadShader(device, shaderFolderPath + SSDO_TRACE_SHADER_FILE,
                                      nvrhi::ShaderType::Compute, "CmSsdoTrace");
    ssdoDenoiseShader = rhi::loadShader(device, shaderFolderPath + SSDO_DENOISE_SHADER_FILE,
                                        nvrhi::ShaderType::Compute, "CmSsdoDenoiseTemporal");
    if (ssdoTraceShader == nullptr || ssdoDenoiseShader == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to load SSDO compute shaders");
        return false;
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = ssdoTraceShader;
        desc.bindingLayouts.push_back(ssdoTraceLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        ssdoTracePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass ssdo trace");
    }

    {
        nvrhi::ComputePipelineDesc desc;
        desc.CS = ssdoDenoiseShader;
        desc.bindingLayouts.push_back(ssdoDenoiseLayout);
        desc.bindingLayouts.push_back(primaryPass->GetUniformLayout());
        desc.bindingLayouts.push_back(pushConstantLayout);
        ssdoDenoisePipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass ssdo denoise");
    }

    return ssdoTracePipeline != nullptr && ssdoDenoisePipeline != nullptr;
}

bool RhiIdTech8GiPass::LoadAndCreatePipelines()
{
    return CreateGiPipeline() && CreateWrcWarmupPipelines() &&
           CreateDenoiseAndUpscalePipelines() && CreateSpecularPipelines() &&
           CreateSsdoPipelines();
}

void RhiIdTech8GiPass::RetireBindingSet(nvrhi::BindingSetHandle &set)
{
    if (set != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(set);
    }
    set = nullptr;
}

void RhiIdTech8GiPass::RetireTexture(nvrhi::TextureHandle &tex)
{
    if (tex != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(tex);
    }
    tex = nullptr;
}

void RhiIdTech8GiPass::RetireBuffer(nvrhi::BufferHandle &buf)
{
    if (buf != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(buf);
    }
    buf = nullptr;
}

void RhiIdTech8GiPass::RetireFgTextures()
{
    RetireTexture(fgDiffuseShR);
    RetireTexture(fgDiffuseShG);
    RetireTexture(fgDiffuseShB);
    RetireTexture(fgDiffuseMeta);
    RetireTexture(fgDiffuseShRH);
    RetireTexture(fgDiffuseShGH);
    RetireTexture(fgDiffuseShBH);
    RetireTexture(fgDiffuseMetaH);
    RetireTexture(fgDiffuseShRDenoised);
    RetireTexture(fgDiffuseShGDenoised);
    RetireTexture(fgDiffuseShBDenoised);
    RetireTexture(fgDiffuseMetaDenoised);
}

void RhiIdTech8GiPass::InvalidateFgSets()
{
    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        RetireBindingSet(targets[f].finalGatherSet);
        targets[f].boundScreenPrev = nullptr;
        RetireBindingSet(denoiseSetH[f]);
        RetireBindingSet(denoiseSetH2[f]);
        RetireBindingSet(denoiseSetV[f]);
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(upscaleSet[f][p]);
            upscaleSsdoKey[f][p] = nullptr;
        }
        RetireBindingSet(composeCache[f].set);
        composeCache[f].diffuse = nullptr;
        composeCache[f].specular = nullptr;
        composeCache[f].ssdo = nullptr;
    }
    InvalidateSpecularSets();
}

void RhiIdTech8GiPass::RetireAndClearOwnedTextures()
{
    InvalidateFgSets();
    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(ssdoDenoiseSet[f][p]);
        }
        RetireBindingSet(ssdoTraceSet[f]);
    }

    InvalidateScreenRadianceMipSets();
    for (auto &t : screenRadianceHistory)
    {
        RetireTexture(t);
    }
    screenHistMipCount = 0u;
    RetireFgTextures();
    RetireSpecularTextures();
    for (uint32_t p = 0; p < 2; p++)
    {
        RetireTexture(giUpscaledDiffuse[p]);
        RetireTexture(giPrevMoments[p]);
        RetireTexture(ssdoHistory[p]);
        RetireTexture(ssdoMeta[p]);
    }
    RetireTexture(ssdoRaw);

    targetRenderW = 0;
    targetRenderH = 0;
    targetFgW = 0;
    targetFgH = 0;
    screenHistW = 0;
    screenHistH = 0;
    hasFgTargets = false;
    hasSsdoTargets = false;
    screenCaptureCount = 0;
    fgHistoryResetPending = true;
    ssdoHistoryResetPending = true;
}

void RhiIdTech8GiPass::ReleaseTargets()
{
    for (FrameTarget &target : targets)
    {
        RetireBindingSet(target.finalGatherSet);
        target.boundScreenPrev = nullptr;
        RetireBindingSet(target.tlasSet);
        target.topLevel = nullptr;
        RetireBindingSet(target.uniformSet);
        target.uniformBuffer = nullptr;
        RetireBindingSet(target.vertexDataSet);
        std::fill_n(target.vertexBuffers, VERTEX_DATA_BUFFER_COUNT, nullptr);
        for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
        {
            if (target.fbTextures[i] != nullptr && frameContext != nullptr)
            {
                frameContext->Retire(target.fbTextures[i]);
            }
            target.fbTextures[i] = nullptr;
            target.fbHandles[i] = 0;
        }
        target.width = 0;
        target.height = 0;
    }

    RetireAndClearOwnedTextures();
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        if (created && fallbackBlackTex != nullptr)
        {
            RefreshComposeSets(i, false, false);
        }
    }
}

void RhiIdTech8GiPass::InvalidateHistory()
{
    screenCaptureCount = 0;
    fgHistoryResetPending = true;
    ssdoHistoryResetPending = true;
    fgTexturesClearPending = hasFgTargets;
    specularTexturesClearPending = hasSpecularTargets;
    ssdoTexturesClearPending = hasSsdoTargets;
}

void RhiIdTech8GiPass::Destroy()
{
    ReleaseTargets();
    DestroySpecularResources();
    RetireBindingSet(wrcWarmupPrepSet);
    RetireBindingSet(wrcWarmupShadeSet);
    RetireBuffer(wrcWarmupCells);
    RetireBuffer(wrcWarmupIndirectArgs);
    RetireTexture(fallbackBlackTex);
    RetireTexture(fallbackBlackUIntTex);
    RetireTexture(fallbackHiZTex);
    RetireTexture(fallbackSsdoTex);
    RetireTexture(fallbackZeroRgTex);
    ssdoLinearSampler = nullptr;

    finalGatherPipeline = nullptr;
    wrcWarmupPrepPipeline = nullptr;
    wrcWarmupShadePipeline = nullptr;
    giDenoisePipeline = nullptr;
    giUpscalePipeline = nullptr;
    ssdoTracePipeline = nullptr;
    ssdoDenoisePipeline = nullptr;

    finalGatherShader = nullptr;
    wrcWarmupPrepShader = nullptr;
    wrcWarmupShadeShader = nullptr;
    giDenoiseShader = nullptr;
    giUpscaleShader = nullptr;
    ssdoTraceShader = nullptr;
    ssdoDenoiseShader = nullptr;

    finalGatherLayout = nullptr;
    wrcWarmupPrepLayout = nullptr;
    wrcWarmupShadeLayout = nullptr;
    denoiseLayout = nullptr;
    upscaleLayout = nullptr;
    pushConstantLayout = nullptr;
    ssdoTraceLayout = nullptr;
    ssdoDenoiseLayout = nullptr;
    composeBindingLayout = nullptr;

    device = nullptr;
    frameContext = nullptr;
    textureTable = nullptr;
    primaryPass = nullptr;
    directPass = nullptr;
    indirectPass = nullptr;
    created = false;
}

nvrhi::BindingSetHandle RhiIdTech8GiPass::GetComposeBindingSet(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }
    return composeCache[frameIndex].set;
}

nvrhi::ITexture *RhiIdTech8GiPass::GetCurrentDiffuseTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }
    return composeCache[frameIndex].diffuse;
}

nvrhi::ITexture *RhiIdTech8GiPass::GetCurrentSsdoTexture(uint32_t frameIndex) const
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return nullptr;
    }
    return composeCache[frameIndex].ssdo;
}

void RhiIdTech8GiPass::EnsureComposeReady(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            bool finalGatherEnabled,
                                            bool ssdoEnabled)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (!finalGatherEnabled)
    {
        prevFinalGatherEnabled = false;
    }
    if (!ssdoEnabled)
    {
        prevSsdoEnabled = false;
    }

    if (pCommandList != nullptr && fallbackClearPending)
    {
        pCommandList->clearTextureFloat(fallbackBlackTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->clearTextureUInt(fallbackBlackUIntTex, nvrhi::AllSubresources, 0u);
        pCommandList->clearTextureFloat(fallbackHiZTex, nvrhi::AllSubresources, nvrhi::Color(1e30f, 0.f, 0.f, 0.f));
        pCommandList->clearTextureFloat(fallbackSsdoTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 1.f, 1.f));
        pCommandList->clearTextureFloat(fallbackZeroRgTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        fallbackClearPending = false;
    }

    RefreshComposeSets(frameIndex, finalGatherEnabled, ssdoEnabled);
}

bool RhiIdTech8GiPass::EnsureScreenHistoryTargets(uint32_t width, uint32_t height)
{
    const uint32_t maxDim = std::max({ width, height, 1u });
    const uint32_t newMips =
        std::clamp<uint32_t>(static_cast<uint32_t>(std::bit_width(maxDim)), 1u, MAX_SCREEN_RADIANCE_MIPS);
    if (screenHistW == width && screenHistH == height && screenHistMipCount == newMips &&
        screenRadianceHistory[0] != nullptr && screenRadianceHistory[1] != nullptr)
    {
        return true;
    }

    InvalidateScreenRadianceMipSets();
    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        RetireBindingSet(targets[f].finalGatherSet);
        targets[f].boundScreenPrev = nullptr;
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(indSpecSets[f][p]);
            indSpecScreenPrevKey[f][p] = nullptr;
        }
    }
    for (auto &t : screenRadianceHistory)
    {
        RetireTexture(t);
    }
    screenRadianceHistory[0] = CreateOwnedTexture(
        width, height, newMips, nvrhi::Format::RGBA16_FLOAT, "IdTech8 screen radiance hist 0");
    screenRadianceHistory[1] = CreateOwnedTexture(
        width, height, newMips, nvrhi::Format::RGBA16_FLOAT, "IdTech8 screen radiance hist 1");
    if (screenRadianceHistory[0] == nullptr || screenRadianceHistory[1] == nullptr)
    {
        for (auto &t : screenRadianceHistory)
        {
            RetireTexture(t);
        }
        screenHistW = 0;
        screenHistH = 0;
        screenHistMipCount = 0u;
        screenCaptureCount = 0;
        return false;
    }
    screenHistW = width;
    screenHistH = height;
    screenHistMipCount = newMips;
    screenCaptureCount = 0;
    return true;
}

namespace
{

bool AllTexturesValid(std::initializer_list<const nvrhi::ITexture *> textures)
{
    for (const nvrhi::ITexture *tex : textures)
    {
        if (tex == nullptr)
        {
            return false;
        }
    }
    return true;
}

} // namespace

bool RhiIdTech8GiPass::EnsureFgTargets(uint32_t width, uint32_t height, uint32_t fgW, uint32_t fgH)
{
    if (!EnsureScreenHistoryTargets(width, height))
    {
        return false;
    }

    InvalidateFgSets();
    RetireFgTextures();

    fgDiffuseShR = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg diffuse SHR");
    fgDiffuseShG = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg diffuse SHG");
    fgDiffuseShB = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg diffuse SHB");
    fgDiffuseMeta = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RG16_FLOAT, "IdTech8 fg diffuse meta");
    fgDiffuseShRH = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHR H");
    fgDiffuseShGH = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHG H");
    fgDiffuseShBH = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHB H");
    fgDiffuseMetaH = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RG16_FLOAT, "IdTech8 fg meta H");
    fgDiffuseShRDenoised = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHR den");
    fgDiffuseShGDenoised = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHG den");
    fgDiffuseShBDenoised = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHB den");
    fgDiffuseMetaDenoised = CreateOwnedTexture(fgW, fgH, 1u, nvrhi::Format::RG16_FLOAT, "IdTech8 fg meta den");

    for (uint32_t p = 0; p < 2; p++)
    {
        if (giUpscaledDiffuse[p] == nullptr)
        {
            giUpscaledDiffuse[p] = CreateOwnedTexture(
                width, height, 1u, nvrhi::Format::R32_UINT, "IdTech8 gi upscaled diff");
            giPrevMoments[p] = CreateOwnedTexture(
                width, height, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 gi moments");
        }
    }

    targetFgW = fgW;
    targetFgH = fgH;
    hasFgTargets = AllTexturesValid({
        fgDiffuseShR.Get(), fgDiffuseShG.Get(), fgDiffuseShB.Get(), fgDiffuseMeta.Get(),
        fgDiffuseShRH.Get(), fgDiffuseShGH.Get(), fgDiffuseShBH.Get(), fgDiffuseMetaH.Get(),
        fgDiffuseShRDenoised.Get(), fgDiffuseShGDenoised.Get(),
        fgDiffuseShBDenoised.Get(), fgDiffuseMetaDenoised.Get(),
        giUpscaledDiffuse[0].Get(), giUpscaledDiffuse[1].Get(),
        giPrevMoments[0].Get(), giPrevMoments[1].Get(),
    });
    fgTexturesClearPending = hasFgTargets;
    if (hasFgTargets)
    {
        fgHistoryResetPending = true;
        screenCaptureCount = 0;
    }
    return hasFgTargets && EnsureSpecularTargets(width, height, fgW, fgH);
}

bool RhiIdTech8GiPass::EnsureSsdoTargets(uint32_t width, uint32_t height)
{
    if (hasSsdoTargets)
    {
        return true;
    }

    const uint32_t ssdoRawW = std::max((width + 1u) / 2u, 1u);
    ssdoRaw = CreateOwnedTexture(ssdoRawW, height, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 ssdo raw");
    for (uint32_t p = 0; p < 2; p++)
    {
        ssdoHistory[p] = CreateOwnedTexture(
            width, height, 1u, nvrhi::Format::RGBA16_FLOAT, "IdTech8 ssdo history");
        ssdoMeta[p] = CreateOwnedTexture(
            width, height, 1u, nvrhi::Format::RG16_FLOAT, "IdTech8 ssdo meta");
    }
    hasSsdoTargets = AllTexturesValid({
        ssdoRaw.Get(), ssdoHistory[0].Get(), ssdoHistory[1].Get(), ssdoMeta[0].Get(), ssdoMeta[1].Get(),
    });
    ssdoTexturesClearPending = hasSsdoTargets;
    return hasSsdoTargets;
}

bool RhiIdTech8GiPass::EnsureRenderTargets(uint32_t width, uint32_t height, uint32_t fgStep,
                                           bool needFg, bool needSsdo)
{
    if (targetRenderW != width || targetRenderH != height)
    {
        RetireAndClearOwnedTextures();
        targetRenderW = width;
        targetRenderH = height;
    }

    const uint32_t fgW = (width + fgStep - 1u) / fgStep;
    const uint32_t fgH = (height + fgStep - 1u) / fgStep;
    const bool fgSizeMismatch = !hasFgTargets || !hasSpecularTargets || targetFgW != fgW || targetFgH != fgH;
    if (needFg && fgSizeMismatch && !EnsureFgTargets(width, height, fgW, fgH))
    {
        return false;
    }

    if (needSsdo && !EnsureSsdoTargets(width, height))
    {
        return false;
    }

    return true;
}

void RhiIdTech8GiPass::ClearPendingTextures(nvrhi::ICommandList *pCommandList)
{
    if (fallbackClearPending)
    {
        pCommandList->clearTextureFloat(fallbackBlackTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->clearTextureUInt(fallbackBlackUIntTex, nvrhi::AllSubresources, 0u);
        pCommandList->clearTextureFloat(fallbackHiZTex, nvrhi::AllSubresources, nvrhi::Color(1e30f, 0.f, 0.f, 0.f));
        pCommandList->clearTextureFloat(fallbackSsdoTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 1.f, 1.f));
        pCommandList->clearTextureFloat(fallbackZeroRgTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        fallbackClearPending = false;
    }

    if (fgTexturesClearPending && hasFgTargets)
    {
        const nvrhi::Color zero(0.f, 0.f, 0.f, 0.f);
        for (uint32_t p = 0; p < 2; p++)
        {
            if (screenRadianceHistory[p] != nullptr)
            {
                pCommandList->clearTextureFloat(screenRadianceHistory[p], nvrhi::AllSubresources, zero);
            }
            pCommandList->clearTextureUInt(giUpscaledDiffuse[p], nvrhi::AllSubresources, 0u);
            pCommandList->clearTextureFloat(giPrevMoments[p], nvrhi::AllSubresources, zero);
        }
        fgTexturesClearPending = false;
        screenCaptureCount = 0;
        InvalidateFgSets();
    }
    ClearPendingSpecularTargets(pCommandList);

    if (ssdoTexturesClearPending && hasSsdoTargets)
    {
        const nvrhi::Color neutralSsdo(0.f, 0.f, 1.f, 1.f);
        const nvrhi::Color zero(0.f, 0.f, 0.f, 0.f);
        pCommandList->clearTextureFloat(ssdoRaw, nvrhi::AllSubresources, neutralSsdo);
        for (uint32_t p = 0; p < 2; p++)
        {
            pCommandList->clearTextureFloat(ssdoHistory[p], nvrhi::AllSubresources, neutralSsdo);
            pCommandList->clearTextureFloat(ssdoMeta[p], nvrhi::AllSubresources, zero);
        }
        ssdoTexturesClearPending = false;
    }
}

bool RhiIdTech8GiPass::EnsureFramebufferWraps(FrameTarget &target, uint32_t frameIndex, const RenderInputs &inputs)
{
    const ResolutionState resState = { inputs.width, inputs.height, inputs.width, inputs.height };
    uint64_t handles[FB_INPUT_COUNT] = {};
    uint64_t views[FB_INPUT_COUNT] = {};
    VkFormat formats[FB_INPUT_COUNT] = {};
    VkExtent2D extents[FB_INPUT_COUNT] = {};

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        const auto [img, view, fmt, ext] = inputs.framebuffers->GetImageHandles(kGiInputImages[i], frameIndex, resState);
        handles[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(img));
        views[i] = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view));
        formats[i] = fmt;
        extents[i] = ext;
        if (handles[i] == 0)
        {
            return false;
        }
    }

    const bool resized = target.width != inputs.width || target.height != inputs.height;
    bool anyChanged = resized;
    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        if (target.fbTextures[i] == nullptr || target.fbHandles[i] != handles[i] || resized)
        {
            if (target.fbTextures[i] != nullptr)
            {
                frameContext->Retire(target.fbTextures[i]);
            }
            target.fbTextures[i] = rhi::wrapEngineStorageImage(
                device, handles[i], views[i], formats[i], extents[i].width, extents[i].height, "IdTech8 GI fb");
            if (target.fbTextures[i] == nullptr)
            {
                return false;
            }
            target.fbHandles[i] = handles[i];
            anyChanged = true;
        }
    }

    if (anyChanged)
    {
        RetireBindingSet(target.finalGatherSet);
        target.boundScreenPrev = nullptr;
        RetireBindingSet(denoiseSetH[frameIndex]);
        RetireBindingSet(denoiseSetH2[frameIndex]);
        RetireBindingSet(denoiseSetV[frameIndex]);
        RetireBindingSet(ssdoTraceSet[frameIndex]);
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(upscaleSet[frameIndex][p]);
            upscaleSsdoKey[frameIndex][p] = nullptr;
            RetireBindingSet(ssdoDenoiseSet[frameIndex][p]);
        }
        InvalidateSpecularSets();
        target.width = inputs.width;
        target.height = inputs.height;
    }
    return true;
}

bool RhiIdTech8GiPass::PrepareUniformSet(FrameTarget &target, nvrhi::IBuffer *pUniformBuffer)
{
    if (target.uniformSet == nullptr || target.uniformBuffer != pUniformBuffer)
    {
        RetireBindingSet(target.uniformSet);
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, pUniformBuffer));
        target.uniformSet = device->createBindingSet(desc, primaryPass->GetUniformLayout());
        target.uniformBuffer = pUniformBuffer;
    }
    return target.uniformSet != nullptr;
}

bool RhiIdTech8GiPass::PrepareSharedSets(FrameTarget &target, const RenderInputs &inputs)
{
    if (target.tlasSet == nullptr || target.topLevel != inputs.topLevel)
    {
        RetireBindingSet(target.tlasSet);
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::RayTracingAccelStruct(BINDING_ACCELERATION_STRUCTURE_MAIN, inputs.topLevel));
        target.tlasSet = device->createBindingSet(desc, primaryPass->GetTlasLayout());
        target.topLevel = inputs.topLevel;
    }

    if (!PrepareUniformSet(target, inputs.uniformBuffer))
    {
        return false;
    }

    nvrhi::IBuffer *buffers[VERTEX_DATA_BUFFER_COUNT] = {};
    FillVertexDataBufferArray(inputs.vertexData, buffers);
    const bool vdChanged = target.vertexDataSet == nullptr ||
        !std::equal(target.vertexBuffers, target.vertexBuffers + VERTEX_DATA_BUFFER_COUNT, buffers);
    if (vdChanged)
    {
        RetireBindingSet(target.vertexDataSet);
        nvrhi::BindingSetDesc desc;
        for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
        {
            desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(kVertexDataBindings[i], buffers[i]));
        }
        target.vertexDataSet = device->createBindingSet(desc, primaryPass->GetVertexDataLayout());
        std::copy_n(buffers, VERTEX_DATA_BUFFER_COUNT, target.vertexBuffers);
    }

    return target.tlasSet != nullptr && target.uniformSet != nullptr && target.vertexDataSet != nullptr;
}

bool RhiIdTech8GiPass::EnsureFinalGatherSet(FrameTarget &target, nvrhi::ITexture *pScreenPrev)
{
    if (target.finalGatherSet != nullptr && target.boundScreenPrev == pScreenPrev)
    {
        return true;
    }

    RetireBindingSet(target.finalGatherSet);
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, target.fbTextures[0]));   // Normal
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, target.fbTextures[1]));   // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, target.fbTextures[3]));   // SurfacePosition
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, target.fbTextures[7]));   // Cluster
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[9]));   // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[10]));  // ViewDepthPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, target.fbTextures[11]));  // SurfacePositionPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, target.fbTextures[12]));  // NormalGeometryPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, target.fbTextures[13]));  // IsSky
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, pScreenPrev));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16u, fgDiffuseShR));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(17u, fgDiffuseShG));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(18u, fgDiffuseShB));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(19u, fgDiffuseMeta));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(20u, wrcWarmupCells));
    desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(21u, wrcWarmupIndirectArgs));

    target.finalGatherSet = device->createBindingSet(desc, finalGatherLayout);
    target.boundScreenPrev = pScreenPrev;
    return target.finalGatherSet != nullptr;
}

void RhiIdTech8GiPass::BarrierWrcWarmupBuffers(nvrhi::ICommandList *pCommandList)
{
    if (pCommandList == nullptr || wrcWarmupCells == nullptr || wrcWarmupIndirectArgs == nullptr)
    {
        return;
    }
    pCommandList->setBufferState(wrcWarmupCells, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setBufferState(wrcWarmupIndirectArgs, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

void RhiIdTech8GiPass::DispatchWrcWarmup(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                         FrameTarget &target)
{
    if (wrcWarmupPrepPipeline == nullptr || wrcWarmupShadePipeline == nullptr ||
        wrcWarmupPrepSet == nullptr || wrcWarmupShadeSet == nullptr ||
        directPass->GetCloudShadowSet() == nullptr)
    {
        return;
    }

    nvrhi::BindingSetHandle lightSet =
        directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::WrcWarmupShade);
    if (lightSet == nullptr)
    {
        return;
    }

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_WRC_WARMUP);
    BarrierWrcWarmupBuffers(pCommandList);
    directPass->BarrierRadianceCache(pCommandList);

    {
        nvrhi::ComputeState state;
        state.pipeline = wrcWarmupPrepPipeline;
        state.addBindingSet(wrcWarmupPrepSet);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(1u, 1u, 1u);
    }

    BarrierWrcWarmupBuffers(pCommandList);
    pCommandList->setBufferState(wrcWarmupIndirectArgs, nvrhi::ResourceStates::IndirectArgument);
    pCommandList->commitBarriers();

    {
        nvrhi::ComputeState state;
        state.pipeline = wrcWarmupShadePipeline;
        state.setIndirectParams(wrcWarmupIndirectArgs);
        state.addBindingSet(target.tlasSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(target.vertexDataSet);
        state.addBindingSet(textureTable->GetTable());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(lightSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(wrcWarmupShadeSet);
        state.addBindingSet(primaryPass->GetHoleSet());
        state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex));
        state.addBindingSet(directPass->GetCloudShadowSet());
        pCommandList->setComputeState(state);
        pCommandList->dispatchIndirect(0u);
    }

    directPass->BarrierRadianceCache(pCommandList);
    BarrierWrcWarmupBuffers(pCommandList);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_WRC_WARMUP);
}

void RhiIdTech8GiPass::DispatchFinalGather(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                           FrameTarget &target, uint32_t width, uint32_t height,
                                           uint32_t fgStep)
{
    nvrhi::ITexture *const pScreenPrev = (screenCaptureCount > 0)
        ? screenRadianceHistory[(screenCaptureCount - 1u) & 1u].Get()
        : fallbackBlackTex.Get();

    if (!EnsureFinalGatherSet(target, pScreenPrev))
    {
        return;
    }

    nvrhi::BindingSetHandle lightSet =
        directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::FinalGather);
    nvrhi::BindingSetHandle blueNoiseSet = indirectPass->GetBlueNoiseSet();
    nvrhi::BindingSetHandle cubemapTable = indirectPass->GetCubemapTable();
    nvrhi::BindingSetHandle renderCubemapSet = indirectPass->GetRenderCubemapSet();
    if (lightSet == nullptr || blueNoiseSet == nullptr || cubemapTable == nullptr || renderCubemapSet == nullptr)
    {
        if (!warnedMissingSet)
        {
            warnedMissingSet = true;
            LogMessage(print, "Warning: RHI: CmFinalGather skipped due to missing light/cubemap/blue-noise set");
        }
        return;
    }

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_FINAL_GATHER);
    pCommandList->clearBufferUInt(wrcWarmupIndirectArgs, 0u);
    BarrierWrcWarmupBuffers(pCommandList);

    const uint32_t warmupFlags = fgHistoryResetPending ? 1u : 0u;
    nvrhi::ComputeState state;
    state.pipeline = finalGatherPipeline;
    state.addBindingSet(target.tlasSet);
    state.addBindingSet(target.finalGatherSet);
    state.addBindingSet(target.uniformSet);
    state.addBindingSet(target.vertexDataSet);
    state.addBindingSet(textureTable->GetTable());
    state.addBindingSet(blueNoiseSet);
    state.addBindingSet(lightSet);
    state.addBindingSet(cubemapTable);
    state.addBindingSet(renderCubemapSet);
    state.addBindingSet(primaryPass->GetHoleSet());
    state.addBindingSet(primaryPass->GetHoleSet());
    state.addBindingSet(primaryPass->GetRayStatsSet(frameIndex));
    pCommandList->setComputeState(state);
    pCommandList->setPushConstants(&warmupFlags, sizeof(warmupFlags));

    const uint32_t fgW = (width + fgStep - 1u) / fgStep;
    const uint32_t fgH = (height + fgStep - 1u) / fgStep;
    pCommandList->dispatch((fgW + 7u) / 8u, (fgH + 7u) / 8u, 1u);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_FINAL_GATHER);
}

struct DenoiseIoTextures
{
    nvrhi::ITexture *in[4];
    nvrhi::ITexture *out[4];
};

static nvrhi::BindingSetHandle BuildDenoiseBindingSet(
    nvrhi::IDevice *device,
    nvrhi::IBindingLayout *denoiseLayout,
    const nvrhi::TextureHandle *fbTextures,
    const DenoiseIoTextures &io)
{
    nvrhi::BindingSetDesc desc;
    for (uint32_t i = 0; i < 4u; i++)
    {
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(i, io.in[i]));
    }
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, fbTextures[1])); // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, fbTextures[9])); // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, fbTextures[4])); // ViewDirection
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, fbTextures[3])); // SurfacePosition
    for (uint32_t i = 0; i < 4u; i++)
    {
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16u + i, io.out[i]));
    }
    return device->createBindingSet(desc, denoiseLayout);
}

bool RhiIdTech8GiPass::EnsureDenoiseSets(uint32_t frameIndex, const FrameTarget &target)
{
    if (denoiseSetH[frameIndex] == nullptr)
    {
        const DenoiseIoTextures io = {
            { fgDiffuseShR.Get(), fgDiffuseShG.Get(), fgDiffuseShB.Get(), fgDiffuseMeta.Get() },
            { fgDiffuseShRH.Get(), fgDiffuseShGH.Get(), fgDiffuseShBH.Get(), fgDiffuseMetaH.Get() },
        };
        denoiseSetH[frameIndex] = BuildDenoiseBindingSet(device, denoiseLayout, target.fbTextures, io);
    }

    if (denoiseSetV[frameIndex] == nullptr)
    {
        const DenoiseIoTextures io = {
            { fgDiffuseShRH.Get(), fgDiffuseShGH.Get(), fgDiffuseShBH.Get(), fgDiffuseMetaH.Get() },
            { fgDiffuseShRDenoised.Get(), fgDiffuseShGDenoised.Get(), fgDiffuseShBDenoised.Get(), fgDiffuseMetaDenoised.Get() },
        };
        denoiseSetV[frameIndex] = BuildDenoiseBindingSet(device, denoiseLayout, target.fbTextures, io);
    }

    if (denoiseSetH2[frameIndex] == nullptr)
    {
        const DenoiseIoTextures io = {
            { fgDiffuseShRDenoised.Get(), fgDiffuseShGDenoised.Get(), fgDiffuseShBDenoised.Get(), fgDiffuseMetaDenoised.Get() },
            { fgDiffuseShRH.Get(), fgDiffuseShGH.Get(), fgDiffuseShBH.Get(), fgDiffuseMetaH.Get() },
        };
        denoiseSetH2[frameIndex] = BuildDenoiseBindingSet(device, denoiseLayout, target.fbTextures, io);
    }

    return denoiseSetH[frameIndex] != nullptr &&
           denoiseSetV[frameIndex] != nullptr &&
           denoiseSetH2[frameIndex] != nullptr;
}

bool RhiIdTech8GiPass::EnsureUpscaleSet(uint32_t frameIndex, const FrameTarget &target,
                                        uint32_t curSlot, bool ssdoEnabled)
{
    nvrhi::ITexture *const pSsdo = (ssdoEnabled && ssdoHistory[0] != nullptr)
        ? ssdoHistory[(ssdoTemporalSeq > 0) ? ((ssdoTemporalSeq - 1u) & 1u) : 0u].Get()
        : fallbackSsdoTex.Get();

    if (upscaleSet[frameIndex][curSlot] != nullptr && upscaleSsdoKey[frameIndex][curSlot] == pSsdo)
    {
        return true;
    }

    const uint32_t prevSlot = curSlot ^ 1u;
    RetireBindingSet(upscaleSet[frameIndex][curSlot]);
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0u, fgDiffuseShRDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1u, fgDiffuseShGDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2u, fgDiffuseShBDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3u, fgDiffuseMetaDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4u, target.fbTextures[0]));   // Normal
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5u, target.fbTextures[1]));   // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6u, target.fbTextures[3]));   // SurfacePosition
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7u, target.fbTextures[4]));   // ViewDirection
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8u, target.fbTextures[8]));   // Motion
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9u, target.fbTextures[9]));   // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(10u, target.fbTextures[10])); // ViewDepthPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(11u, target.fbTextures[12])); // NormalGeometryPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(12u, target.fbTextures[11])); // SurfacePositionPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(13u, pSsdo));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(14u, giUpscaledDiffuse[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(15u, giPrevMoments[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(16u, target.fbTextures[13])); // IsSky
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(20u, giUpscaledDiffuse[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(21u, giPrevMoments[curSlot]));
    upscaleSet[frameIndex][curSlot] = device->createBindingSet(desc, upscaleLayout);
    upscaleSsdoKey[frameIndex][curSlot] = pSsdo;
    return upscaleSet[frameIndex][curSlot] != nullptr;
}

void RhiIdTech8GiPass::DispatchSeparableDenoisePair(nvrhi::ICommandList *pCommandList,
                                                    uint32_t frameIndex,
                                                    const FrameTarget &target,
                                                    nvrhi::IBindingSet *setH,
                                                    const uint32_t fgDims[2],
                                                    uint32_t stride)
{
    const uint32_t fgW = fgDims[0];
    const uint32_t fgH = fgDims[1];
    const uint32_t groupsH = (((fgW + stride - 1u) / stride + 7u) / 8u) * stride;
    const uint32_t groupsHY = (fgH + 7u) / 8u;
    const uint32_t groupsV = (((fgH + stride - 1u) / stride + 7u) / 8u) * stride;
    const uint32_t groupsVX = (fgW + 7u) / 8u;
    const uint32_t pushH = stride << 1u;
    const uint32_t pushV = (stride << 1u) | 1u;

    {
        nvrhi::ComputeState state;
        state.pipeline = giDenoisePipeline;
        state.addBindingSet(setH);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&pushH, sizeof(pushH));
        pCommandList->dispatch(groupsH, groupsHY, 1u);
    }

    {
        nvrhi::ComputeState state;
        state.pipeline = giDenoisePipeline;
        state.addBindingSet(denoiseSetV[frameIndex]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&pushV, sizeof(pushV));
        pCommandList->dispatch(groupsV, groupsVX, 1u);
    }
}

void RhiIdTech8GiPass::DispatchGiDenoiseAndUpscale(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                                   FrameTarget &target, uint32_t fgStep, uint32_t curSlot,
                                                   bool ssdoEnabled, bool resetHistory)
{
    if (!EnsureDenoiseSets(frameIndex, target))
    {
        return;
    }

    const uint32_t fgDims[2] = { (target.width + fgStep - 1u) / fgStep, (target.height + fgStep - 1u) / fgStep };

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_GI_DENOISE);
    DispatchSeparableDenoisePair(pCommandList, frameIndex, target, denoiseSetH[frameIndex].Get(), fgDims, 1u);
    DispatchSeparableDenoisePair(pCommandList, frameIndex, target, denoiseSetH2[frameIndex].Get(), fgDims, 3u);
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_GI_DENOISE);

    nvrhi::BindingSetHandle lightSet =
        directPass->GetLightSet(frameIndex, rhi::LightSetConsumer::GiUpscale);
    if (lightSet == nullptr)
    {
        return;
    }

    if (!EnsureUpscaleSet(frameIndex, target, curSlot, ssdoEnabled))
    {
        return;
    }

    subpassTimers.Begin(pCommandList, rhi::IDTECH8_TIMER_GI_UPSCALE);
    {
        const uint32_t resetFlag = resetHistory ? 1u : 0u;
        nvrhi::ComputeState state;
        state.pipeline = giUpscalePipeline;
        state.addBindingSet(upscaleSet[frameIndex][curSlot]);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(lightSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&resetFlag, sizeof(resetFlag));
        pCommandList->dispatch((target.width + 7u) / 8u, (target.height + 7u) / 8u, 1u);
    }
    subpassTimers.End(pCommandList, rhi::IDTECH8_TIMER_GI_UPSCALE);
}

bool RhiIdTech8GiPass::EnsureSsdoSets(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot)
{
    if (ssdoTraceSet[frameIndex] == nullptr)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.fbTextures[0]));  // Normal
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, target.fbTextures[3]));  // SurfacePosition
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, target.fbTextures[5]));  // Throughput
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[9]));  // ViewDepth
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[13])); // IsSky
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[14])); // ScreenEmisRT
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16, ssdoRaw));
        ssdoTraceSet[frameIndex] = device->createBindingSet(desc, ssdoTraceLayout);
    }

    if (ssdoDenoiseSet[frameIndex][curSlot] == nullptr)
    {
        const uint32_t prevSlot = curSlot ^ 1u;
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, ssdoRaw));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, target.fbTextures[0]));  // Normal
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, target.fbTextures[1]));  // NormalGeometry
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[3]));  // SurfacePosition
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[8]));  // Motion
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[9]));  // ViewDepth
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.fbTextures[10])); // ViewDepthPrev
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, target.fbTextures[12])); // NormalGeometryPrev
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8, target.fbTextures[11])); // SurfacePositionPrev
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9, target.fbTextures[13])); // IsSky
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(10, ssdoHistory[prevSlot]));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(11, ssdoMeta[prevSlot]));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16, ssdoHistory[curSlot]));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(17, ssdoMeta[curSlot]));
        desc.addItem(nvrhi::BindingSetItem::Sampler(18, ssdoLinearSampler));
        ssdoDenoiseSet[frameIndex][curSlot] = device->createBindingSet(desc, ssdoDenoiseLayout);
    }

    return ssdoTraceSet[frameIndex] != nullptr && ssdoDenoiseSet[frameIndex][curSlot] != nullptr;
}

void RhiIdTech8GiPass::DispatchSsdoPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                          FrameTarget &target, uint32_t width, uint32_t height,
                                          const rhi::SubpassTimerSink &timers)
{
    const uint32_t curSlot = ssdoTemporalSeq & 1u;
    if (!EnsureSsdoSets(frameIndex, target, curSlot))
    {
        return;
    }

    const uint32_t traceW = (width + 1u) / 2u;
    const uint32_t gxTrace = (traceW + 7u) / 8u;
    const uint32_t gx = (width + 7u) / 8u;
    const uint32_t gy = (height + 7u) / 8u;

    timers.Begin(pCommandList, rhi::IDTECH8_TIMER_SSDO_TRACE);
    {
        nvrhi::ComputeState state;
        state.pipeline = ssdoTracePipeline;
        state.addBindingSet(ssdoTraceSet[frameIndex]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(gxTrace, gy, 1u);
    }
    timers.End(pCommandList, rhi::IDTECH8_TIMER_SSDO_TRACE);

    timers.Begin(pCommandList, rhi::IDTECH8_TIMER_SSDO_DENOISE);
    {
        const uint32_t resetFlag = ssdoHistoryResetPending ? 1u : 0u;
        nvrhi::ComputeState state;
        state.pipeline = ssdoDenoisePipeline;
        state.addBindingSet(ssdoDenoiseSet[frameIndex][curSlot]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&resetFlag, sizeof(resetFlag));
        pCommandList->dispatch(gx, gy, 1u);
    }
    timers.End(pCommandList, rhi::IDTECH8_TIMER_SSDO_DENOISE);

    ssdoHistoryResetPending = false;
    ssdoTemporalSeq++;
}

void RhiIdTech8GiPass::RefreshComposeSets(uint32_t frameIndex, bool finalGatherEnabled, bool ssdoEnabled)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || composeBindingLayout == nullptr)
    {
        return;
    }

    nvrhi::ITexture *pDiff = fallbackBlackUIntTex.Get();
    nvrhi::ITexture *pSpec = fallbackBlackTex.Get();
    if (finalGatherEnabled && giUpscaledDiffuse[0] != nullptr && giUpscaledSpecular[0] != nullptr)
    {
        const uint32_t curSlot = (giTemporalSeq > 0) ? ((giTemporalSeq - 1u) & 1u) : 0u;
        pDiff = giUpscaledDiffuse[curSlot].Get();
        pSpec = giUpscaledSpecular[curSlot].Get();
    }

    nvrhi::ITexture *pSsdo = fallbackSsdoTex.Get();
    if (ssdoEnabled && ssdoHistory[0] != nullptr)
    {
        const uint32_t curSlot = (ssdoTemporalSeq > 0) ? ((ssdoTemporalSeq - 1u) & 1u) : 0u;
        pSsdo = ssdoHistory[curSlot].Get();
    }

    ComposeSetCache &cache = composeCache[frameIndex];
    if (cache.set != nullptr && cache.diffuse == pDiff && cache.specular == pSpec && cache.ssdo == pSsdo)
    {
        return;
    }

    RetireBindingSet(cache.set);
    nvrhi::BindingSetDesc desc;
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, pDiff));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, pSpec));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, pSsdo));
    cache.set = device->createBindingSet(desc, composeBindingLayout);
    cache.diffuse = pDiff;
    cache.specular = pSpec;
    cache.ssdo = pSsdo;
}

bool RhiIdTech8GiPass::ValidateSsdoInputs(uint32_t frameIndex, const RenderInputs &inputs)
{
    if (!inputs.ssdoEnabled)
    {
        prevSsdoEnabled = false;
        RefreshComposeSets(frameIndex, prevFinalGatherEnabled, false);
        return false;
    }

    if (inputs.width == 0 || inputs.height == 0 ||
        inputs.framebuffers == nullptr || !ValidateUniformWrap(inputs.uniformBuffer))
    {
        RefreshComposeSets(frameIndex, prevFinalGatherEnabled, false);
        return false;
    }
    return true;
}

bool RhiIdTech8GiPass::ValidateFinalGatherInputs(uint32_t frameIndex, const RenderInputs &inputs)
{
    if (!inputs.finalGatherEnabled)
    {
        prevFinalGatherEnabled = false;
        RefreshComposeSets(frameIndex, false, prevSsdoEnabled);
        return false;
    }

    if (inputs.width == 0 || inputs.height == 0 || inputs.topLevel == nullptr ||
        inputs.framebuffers == nullptr || !ValidateUniformWrap(inputs.uniformBuffer) ||
        !ValidateVertexBuffers(inputs.vertexData))
    {
        RefreshComposeSets(frameIndex, false, prevSsdoEnabled);
        return false;
    }
    return true;
}

void RhiIdTech8GiPass::UpdateFgEnableTransition(bool finalGatherEnabled)
{
    if (finalGatherEnabled && !prevFinalGatherEnabled)
    {
        fgHistoryResetPending = true;
        fgTexturesClearPending = fgTexturesClearPending || hasFgTargets;
        if (hasFgTargets)
        {
            screenCaptureCount = 0;
            InvalidateFgSets();
        }
    }
}

void RhiIdTech8GiPass::UpdateSsdoEnableTransition(bool ssdoEnabled)
{
    if (ssdoEnabled && !prevSsdoEnabled)
    {
        ssdoHistoryResetPending = true;
        ssdoTexturesClearPending = ssdoTexturesClearPending || hasSsdoTargets;
    }
}

bool RhiIdTech8GiPass::PrepareForAsyncSsdo(nvrhi::ICommandList *pGraphicsCmd,
                                           uint32_t frameIndex,
                                           const RenderInputs &inputs)
{
    if (!created || pGraphicsCmd == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        !ValidateSsdoInputs(frameIndex, inputs))
    {
        return false;
    }

    UpdateSsdoEnableTransition(inputs.ssdoEnabled);
    if (inputs.finalGatherEnabled)
    {
        UpdateFgEnableTransition(true);
    }

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, inputs.finalGatherEnabled, true))
    {
        return false;
    }

    ClearPendingTextures(pGraphicsCmd);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) ||
        !PrepareUniformSet(target, inputs.uniformBuffer) ||
        !EnsureSsdoSets(frameIndex, target, ssdoTemporalSeq & 1u))
    {
        return false;
    }

    for (uint32_t slot : kSsdoExclusiveSrvSlots)
    {
        pGraphicsCmd->beginTrackingTextureState(
            target.fbTextures[slot], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        pGraphicsCmd->setTextureState(
            target.fbTextures[slot], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    }
    return true;
}

void RhiIdTech8GiPass::DispatchSsdoAsync(nvrhi::ICommandList *pComputeCmd,
                                         uint32_t frameIndex,
                                         const RenderInputs &inputs,
                                         const rhi::SubpassTimerSink &asyncTimers)
{
    if (!created || pComputeCmd == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    FrameTarget &target = targets[frameIndex];
    for (uint32_t slot : kSsdoSrvSlots)
    {
        pComputeCmd->beginTrackingTextureState(
            target.fbTextures[slot], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    }

    DispatchSsdoPasses(pComputeCmd, frameIndex, target, inputs.width, inputs.height, asyncTimers);
    prevSsdoEnabled = true;
    RefreshComposeSets(frameIndex, prevFinalGatherEnabled, true);
}

void RhiIdTech8GiPass::RestoreAfterAsyncSsdo(nvrhi::ICommandList *pGraphicsCmd, uint32_t frameIndex)
{
    if (!created || pGraphicsCmd == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    FrameTarget &target = targets[frameIndex];
    for (uint32_t slot : kSsdoExclusiveSrvSlots)
    {
        if (target.fbTextures[slot] != nullptr)
        {
            pGraphicsCmd->beginTrackingTextureState(
                target.fbTextures[slot], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
            pGraphicsCmd->setTextureState(
                target.fbTextures[slot], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        }
    }
}

void RhiIdTech8GiPass::DispatchSsdo(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        !ValidateSsdoInputs(frameIndex, inputs))
    {
        return;
    }

    UpdateSsdoEnableTransition(inputs.ssdoEnabled);

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, false, true))
    {
        return;
    }

    ClearPendingTextures(pCommandList);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) ||
        !PrepareUniformSet(target, inputs.uniformBuffer))
    {
        return;
    }

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }

    DispatchSsdoPasses(pCommandList, frameIndex, target, inputs.width, inputs.height, subpassTimers);

    prevSsdoEnabled = true;
    RefreshComposeSets(frameIndex, prevFinalGatherEnabled, true);

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->setTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiIdTech8GiPass::DispatchFinalGatherAndUpscale(nvrhi::ICommandList *pCommandList,
                                                     uint32_t frameIndex,
                                                     const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        !ValidateFinalGatherInputs(frameIndex, inputs))
    {
        return;
    }

    UpdateFgEnableTransition(inputs.finalGatherEnabled);

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, true, false))
    {
        return;
    }

    ClearPendingTextures(pCommandList);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) || !PrepareSharedSets(target, inputs))
    {
        return;
    }

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    textureTable->TrackPendingTextures(pCommandList);

    const uint32_t curSlot = giTemporalSeq & 1u;
    const bool resetHistory = fgHistoryResetPending;
    nvrhi::ITexture *const pScreenPrev = (screenCaptureCount > 0)
        ? screenRadianceHistory[(screenCaptureCount - 1u) & 1u].Get()
        : fallbackBlackTex.Get();

    DispatchFinalGather(pCommandList, frameIndex, target, inputs.width, inputs.height, fgStep);
    DispatchGiDenoiseAndUpscale(pCommandList, frameIndex, target, fgStep, curSlot, inputs.ssdoEnabled, resetHistory);
    DispatchWrcWarmup(pCommandList, frameIndex, target);

    SpecularDispatchParams specParams;
    specParams.fgStep = fgStep;
    specParams.curSlot = curSlot;
    specParams.resetHistory = resetHistory;
    specParams.pScreenPrev = pScreenPrev;
    specParams.screenPrevValid = screenCaptureCount > 0;
    DispatchHiZAndSpecular(pCommandList, frameIndex, target, specParams);

    fgHistoryResetPending = false;
    giTemporalSeq++;

    prevFinalGatherEnabled = true;
    RefreshComposeSets(frameIndex, true, prevSsdoEnabled);

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->setTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

void RhiIdTech8GiPass::Render(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    const bool runSsdo = ValidateSsdoInputs(frameIndex, inputs);
    const bool runFg = ValidateFinalGatherInputs(frameIndex, inputs);
    if (!runSsdo && !runFg)
    {
        return;
    }
    if (!runSsdo)
    {
        DispatchFinalGatherAndUpscale(pCommandList, frameIndex, inputs);
        return;
    }
    if (!runFg)
    {
        DispatchSsdo(pCommandList, frameIndex, inputs);
        return;
    }

    UpdateSsdoEnableTransition(true);
    UpdateFgEnableTransition(true);

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, true, true))
    {
        return;
    }

    ClearPendingTextures(pCommandList);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) || !PrepareSharedSets(target, inputs))
    {
        return;
    }

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->beginTrackingTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
    textureTable->TrackPendingTextures(pCommandList);

    DispatchSsdoPasses(pCommandList, frameIndex, target, inputs.width, inputs.height, subpassTimers);
    prevSsdoEnabled = true;

    const uint32_t curSlot = giTemporalSeq & 1u;
    const bool resetHistory = fgHistoryResetPending;
    nvrhi::ITexture *const pScreenPrev = (screenCaptureCount > 0)
        ? screenRadianceHistory[(screenCaptureCount - 1u) & 1u].Get()
        : fallbackBlackTex.Get();

    DispatchFinalGather(pCommandList, frameIndex, target, inputs.width, inputs.height, fgStep);
    DispatchGiDenoiseAndUpscale(pCommandList, frameIndex, target, fgStep, curSlot, true, resetHistory);
    DispatchWrcWarmup(pCommandList, frameIndex, target);

    SpecularDispatchParams specParams;
    specParams.fgStep = fgStep;
    specParams.curSlot = curSlot;
    specParams.resetHistory = resetHistory;
    specParams.pScreenPrev = pScreenPrev;
    specParams.screenPrevValid = screenCaptureCount > 0;
    DispatchHiZAndSpecular(pCommandList, frameIndex, target, specParams);

    fgHistoryResetPending = false;
    giTemporalSeq++;

    prevFinalGatherEnabled = true;
    RefreshComposeSets(frameIndex, true, true);

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->setTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
}

bool RhiIdTech8GiPass::ValidateParallelFrameInputs(uint32_t frameIndex, const RenderInputs &inputs)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || inputs.width == 0 || inputs.height == 0 ||
        inputs.framebuffers == nullptr || !ValidateUniformWrap(inputs.uniformBuffer))
    {
        return false;
    }

    if (inputs.finalGatherEnabled &&
        (inputs.topLevel == nullptr || !ValidateVertexBuffers(inputs.vertexData)))
    {
        return false;
    }

    return true;
}

bool RhiIdTech8GiPass::PrepareParallelFinalGatherSets(uint32_t frameIndex,
                                                      FrameTarget &target,
                                                      const RenderInputs &inputs)
{
    const uint32_t giSlot = giTemporalSeq & 1u;
    nvrhi::ITexture *const pScreenPrev = (screenCaptureCount > 0)
        ? screenRadianceHistory[(screenCaptureCount - 1u) & 1u].Get()
        : fallbackBlackTex.Get();
    return PrepareSharedSets(target, inputs) &&
           EnsureFinalGatherSet(target, pScreenPrev) &&
           EnsureDenoiseSets(frameIndex, target) &&
           EnsureUpscaleSet(frameIndex, target, giSlot, inputs.ssdoEnabled);
}

bool RhiIdTech8GiPass::BeginParallelFrame(nvrhi::ICommandList *pSetupCmd,
                                          uint32_t frameIndex,
                                          const RenderInputs &inputs)
{
    if (!created || pSetupCmd == nullptr || !ValidateParallelFrameInputs(frameIndex, inputs))
    {
        return false;
    }

    if (inputs.ssdoEnabled)
    {
        UpdateSsdoEnableTransition(true);
    }
    if (inputs.finalGatherEnabled)
    {
        UpdateFgEnableTransition(true);
    }

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, inputs.finalGatherEnabled, inputs.ssdoEnabled))
    {
        return false;
    }

    ClearPendingTextures(pSetupCmd);

    FrameTarget &target = targets[frameIndex];
    if (!EnsureFramebufferWraps(target, frameIndex, inputs) ||
        !PrepareUniformSet(target, inputs.uniformBuffer))
    {
        return false;
    }

    if (inputs.ssdoEnabled && !EnsureSsdoSets(frameIndex, target, ssdoTemporalSeq & 1u))
    {
        return false;
    }

    if (inputs.finalGatherEnabled && !PrepareParallelFinalGatherSets(frameIndex, target, inputs))
    {
        return false;
    }

    RefreshComposeSets(frameIndex, inputs.finalGatherEnabled, inputs.ssdoEnabled);
    return true;
}

nvrhi::ITexture *RhiIdTech8GiPass::PrepareScreenRadianceMip0Target(uint32_t width, uint32_t height)
{
    if (!created || width == 0 || height == 0 || !EnsureScreenHistoryTargets(width, height))
    {
        return nullptr;
    }
    const uint32_t writeSlot = static_cast<uint32_t>(screenCaptureCount & 1ull);
    return screenRadianceHistory[writeSlot].Get();
}

void RhiIdTech8GiPass::FinalizeScreenRadianceMip0Capture(nvrhi::ICommandList *pCommandList,
                                                         uint32_t width,
                                                         uint32_t height)
{
    if (!created || pCommandList == nullptr || width == 0 || height == 0)
    {
        return;
    }
    const uint32_t writeSlot = static_cast<uint32_t>(screenCaptureCount & 1ull);
    if (screenRadianceHistory[writeSlot] == nullptr)
    {
        return;
    }
    pCommandList->setTextureState(
        screenRadianceHistory[writeSlot],
        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u),
        nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    DispatchScreenRadianceMips(pCommandList, writeSlot, width, height);
    screenCaptureCount++;
}

void RhiIdTech8GiPass::CaptureScreenRadiance(nvrhi::ICommandList *pCommandList,
                                             nvrhi::ITexture *pBloomInputTexture,
                                             uint32_t width,
                                             uint32_t height)
{
    if (!created || pCommandList == nullptr || pBloomInputTexture == nullptr || width == 0 || height == 0)
    {
        return;
    }

    if (!EnsureScreenHistoryTargets(width, height))
    {
        return;
    }

    const uint32_t writeSlot = static_cast<uint32_t>(screenCaptureCount & 1ull);
    pCommandList->copyTexture(
        screenRadianceHistory[writeSlot], nvrhi::TextureSlice(),
        pBloomInputTexture, nvrhi::TextureSlice());
    pCommandList->setTextureState(
        pBloomInputTexture, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setTextureState(
        screenRadianceHistory[writeSlot],
        nvrhi::TextureSubresourceSet(nvrhi::MipLevel(0u), nvrhi::MipLevel(1u), 0u, 1u),
        nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    DispatchScreenRadianceMips(pCommandList, writeSlot, width, height);
    screenCaptureCount++;
}

} // namespace qray
