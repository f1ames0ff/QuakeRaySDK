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
#include <cstring>

namespace qray
{

namespace
{

constexpr const char *FINAL_GATHER_SHADER_FILE = "CmFinalGather.comp.spv";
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

void LogMessage(const RhiIdTech8GiPass::PrintFunction &print, const char *pMessage)
{
    if (print)
    {
        print(pMessage);
    }
}

nvrhi::TextureHandle CreateOwnedTexture(nvrhi::IDevice *pDevice,
                                        uint32_t width,
                                        uint32_t height,
                                        nvrhi::Format format,
                                        const char *debugName)
{
    nvrhi::TextureDesc desc;
    desc.dimension = nvrhi::TextureDimension::Texture2D;
    desc.width = std::max(width, 1u);
    desc.height = std::max(height, 1u);
    desc.format = format;
    desc.isShaderResource = true;
    desc.isUAV = true;
    desc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    desc.keepInitialState = true;
    desc.debugName = debugName;
    return rhi::createTexture(pDevice, desc, desc.debugName);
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

    if (device == nullptr || frameContext == nullptr || !frameContext->IsCreated() ||
        textureTable == nullptr || !textureTable->IsCreated() ||
        primaryPass == nullptr || !primaryPass->IsCreated() ||
        directPass == nullptr || !directPass->IsCreated() ||
        indirectPass == nullptr || !indirectPass->IsCreated() ||
        indirectPass->GetBlueNoiseLayout() == nullptr ||
        indirectPass->GetCubemapLayout() == nullptr ||
        indirectPass->GetRenderCubemapLayout() == nullptr)
    {
        LogMessage(print, "Warning: RHI: idTech8 GI pass missing required RHI dependencies");
        return false;
    }

    if constexpr (nvrhi::c_MaxBindingLayouts < 12)
    {
        LogMessage(print, "Warning: RHI: idTech8 GI pass requires c_MaxBindingLayouts >= 12");
        return false;
    }

    if (!CreateLayouts() || !CreateFallbackTextures() || !LoadAndCreatePipelines())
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

bool RhiIdTech8GiPass::CreateLayouts()
{
    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        for (uint32_t b = 0; b <= 15; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        for (uint32_t b = 16; b <= 18; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(b));
        }
        finalGatherLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        for (uint32_t b = 0; b <= 7; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        for (uint32_t b = 16; b <= 18; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(b));
        }
        denoiseLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        for (uint32_t b = 0; b <= 17; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        for (uint32_t b = 18; b <= 20; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(b));
        }
        upscaleLayout = device->createBindingLayout(desc);
    }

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
        for (uint32_t b = 0; b <= 7; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(16));
        ssdoTraceLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        for (uint32_t b = 0; b <= 11; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(16));
        desc.addItem(nvrhi::BindingLayoutItem::Texture_UAV(17));
        ssdoDenoiseLayout = device->createBindingLayout(desc);
    }

    {
        nvrhi::BindingLayoutDesc desc;
        desc.visibility = nvrhi::ShaderType::Compute;
        desc.setBindingOffsets(DirectRawOffsets());
        for (uint32_t b = 0; b < 3; b++)
        {
            desc.addItem(nvrhi::BindingLayoutItem::Texture_SRV(b));
        }
        composeBindingLayout = device->createBindingLayout(desc);
    }

    if (finalGatherLayout == nullptr || denoiseLayout == nullptr ||
        upscaleLayout == nullptr || pushConstantLayout == nullptr ||
        ssdoTraceLayout == nullptr || ssdoDenoiseLayout == nullptr ||
        composeBindingLayout == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create idTech8 GI binding layouts");
        return false;
    }
    return true;
}

bool RhiIdTech8GiPass::CreateFallbackTextures()
{
    fallbackBlackTex = CreateOwnedTexture(device, 1, 1, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fallback black");
    fallbackSsdoTex = CreateOwnedTexture(device, 1, 1, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fallback SSDO");
    fallbackZeroRgTex = CreateOwnedTexture(device, 1, 1, nvrhi::Format::RG16_FLOAT, "IdTech8 fallback RG");
    if (fallbackBlackTex == nullptr || fallbackSsdoTex == nullptr || fallbackZeroRgTex == nullptr)
    {
        LogMessage(print, "Warning: RHI: failed to create idTech8 GI fallback textures");
        return false;
    }
    fallbackClearPending = true;
    return true;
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
    desc.bindingLayouts.push_back(directPass->GetLightLayout());           // 6
    desc.bindingLayouts.push_back(indirectPass->GetCubemapLayout());       // 7
    desc.bindingLayouts.push_back(indirectPass->GetRenderCubemapLayout()); // 8
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 9
    desc.bindingLayouts.push_back(primaryPass->GetHoleLayout());           // 10
    desc.bindingLayouts.push_back(primaryPass->GetRayStatsLayout());       // 11
    finalGatherPipeline = rhi::createComputePipeline(device, desc, "RhiIdTech8GiPass final gather");
    return finalGatherPipeline != nullptr;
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
        desc.bindingLayouts.push_back(directPass->GetLightLayout());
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
    return CreateGiPipeline() && CreateDenoiseAndUpscalePipelines() && CreateSsdoPipelines();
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

void RhiIdTech8GiPass::InvalidateFgSets()
{
    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        RetireBindingSet(targets[f].finalGatherSet);
        targets[f].boundScreenPrev = nullptr;
        RetireBindingSet(denoiseSetH[f]);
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

    for (auto &t : screenRadianceHistory)
    {
        RetireTexture(t);
    }
    RetireTexture(fgDiffuseShY);
    RetireTexture(fgDiffuseCoCg);
    RetireTexture(fgSpecularRaw);
    RetireTexture(fgDiffuseShYH);
    RetireTexture(fgDiffuseCoCgH);
    RetireTexture(fgSpecularH);
    RetireTexture(fgDiffuseShYDenoised);
    RetireTexture(fgDiffuseCoCgDenoised);
    RetireTexture(fgSpecularDenoised);
    for (uint32_t p = 0; p < 2; p++)
    {
        RetireTexture(giUpscaledDiffuse[p]);
        RetireTexture(giUpscaledSpecular[p]);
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
        std::memset(target.vertexBuffers, 0, sizeof(target.vertexBuffers));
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
    ssdoTexturesClearPending = hasSsdoTargets;
}

void RhiIdTech8GiPass::Destroy()
{
    ReleaseTargets();
    RetireTexture(fallbackBlackTex);
    RetireTexture(fallbackSsdoTex);
    RetireTexture(fallbackZeroRgTex);

    finalGatherPipeline = nullptr;
    giDenoisePipeline = nullptr;
    giUpscalePipeline = nullptr;
    ssdoTracePipeline = nullptr;
    ssdoDenoisePipeline = nullptr;

    finalGatherShader = nullptr;
    giDenoiseShader = nullptr;
    giUpscaleShader = nullptr;
    ssdoTraceShader = nullptr;
    ssdoDenoiseShader = nullptr;

    finalGatherLayout = nullptr;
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

void RhiIdTech8GiPass::EnsureComposeReady(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            bool finalGatherEnabled,
                                            bool ssdoEnabled)
{
    if (!created || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (pCommandList != nullptr && fallbackClearPending)
    {
        pCommandList->clearTextureFloat(fallbackBlackTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        pCommandList->clearTextureFloat(fallbackSsdoTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 1.f, 1.f));
        pCommandList->clearTextureFloat(fallbackZeroRgTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
        fallbackClearPending = false;
    }

    RefreshComposeSets(frameIndex, finalGatherEnabled, ssdoEnabled);
}

bool RhiIdTech8GiPass::EnsureScreenHistoryTargets(uint32_t width, uint32_t height)
{
    if (screenHistW == width && screenHistH == height &&
        screenRadianceHistory[0] != nullptr && screenRadianceHistory[1] != nullptr)
    {
        return true;
    }

    for (auto &t : screenRadianceHistory)
    {
        RetireTexture(t);
    }
    screenRadianceHistory[0] = CreateOwnedTexture(
        device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 screen radiance hist 0");
    screenRadianceHistory[1] = CreateOwnedTexture(
        device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 screen radiance hist 1");
    if (screenRadianceHistory[0] == nullptr || screenRadianceHistory[1] == nullptr)
    {
        return false;
    }
    screenHistW = width;
    screenHistH = height;
    screenCaptureCount = 0;
    return true;
}

bool RhiIdTech8GiPass::EnsureFgTargets(uint32_t width, uint32_t height, uint32_t fgW, uint32_t fgH)
{
    if (!EnsureScreenHistoryTargets(width, height))
    {
        return false;
    }

    InvalidateFgSets();
    RetireTexture(fgDiffuseShY);
    RetireTexture(fgDiffuseCoCg);
    RetireTexture(fgSpecularRaw);
    RetireTexture(fgDiffuseShYH);
    RetireTexture(fgDiffuseCoCgH);
    RetireTexture(fgSpecularH);
    RetireTexture(fgDiffuseShYDenoised);
    RetireTexture(fgDiffuseCoCgDenoised);
    RetireTexture(fgSpecularDenoised);

    fgDiffuseShY = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg diffuse SHY");
    fgDiffuseCoCg = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg diffuse CoCg");
    fgSpecularRaw = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg specular raw");
    fgDiffuseShYH = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHY H");
    fgDiffuseCoCgH = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg CoCg H");
    fgSpecularH = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg Spec H");
    fgDiffuseShYDenoised = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg SHY den");
    fgDiffuseCoCgDenoised = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg CoCg den");
    fgSpecularDenoised = CreateOwnedTexture(device, fgW, fgH, nvrhi::Format::RGBA16_FLOAT, "IdTech8 fg Spec den");

    for (uint32_t p = 0; p < 2; p++)
    {
        if (giUpscaledDiffuse[p] == nullptr)
        {
            giUpscaledDiffuse[p] = CreateOwnedTexture(
                device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 gi upscaled diff");
            giUpscaledSpecular[p] = CreateOwnedTexture(
                device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 gi upscaled spec");
            giPrevMoments[p] = CreateOwnedTexture(
                device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 gi moments");
        }
    }

    targetFgW = fgW;
    targetFgH = fgH;
    hasFgTargets = fgDiffuseShY != nullptr && fgDiffuseCoCg != nullptr && fgSpecularRaw != nullptr &&
                   fgDiffuseShYDenoised != nullptr && giUpscaledDiffuse[0] != nullptr;
    fgTexturesClearPending = hasFgTargets;
    return hasFgTargets;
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
    if (needFg && (!hasFgTargets || targetFgW != fgW || targetFgH != fgH) &&
        !EnsureFgTargets(width, height, fgW, fgH))
    {
        return false;
    }

    if (needSsdo && !hasSsdoTargets)
    {
        ssdoRaw = CreateOwnedTexture(device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 ssdo raw");
        for (uint32_t p = 0; p < 2; p++)
        {
            ssdoHistory[p] = CreateOwnedTexture(
                device, width, height, nvrhi::Format::RGBA16_FLOAT, "IdTech8 ssdo history");
            ssdoMeta[p] = CreateOwnedTexture(
                device, width, height, nvrhi::Format::RG16_FLOAT, "IdTech8 ssdo meta");
        }
        hasSsdoTargets = ssdoRaw != nullptr && ssdoHistory[0] != nullptr && ssdoMeta[0] != nullptr;
        ssdoTexturesClearPending = hasSsdoTargets;
        if (!hasSsdoTargets)
        {
            return false;
        }
    }

    return true;
}

void RhiIdTech8GiPass::ClearPendingTextures(nvrhi::ICommandList *pCommandList)
{
    if (fallbackClearPending)
    {
        pCommandList->clearTextureFloat(fallbackBlackTex, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 0.f));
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
            pCommandList->clearTextureFloat(giUpscaledDiffuse[p], nvrhi::AllSubresources, zero);
            pCommandList->clearTextureFloat(giUpscaledSpecular[p], nvrhi::AllSubresources, zero);
            pCommandList->clearTextureFloat(giPrevMoments[p], nvrhi::AllSubresources, zero);
        }
        fgTexturesClearPending = false;
    }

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
        RetireBindingSet(denoiseSetV[frameIndex]);
        RetireBindingSet(ssdoTraceSet[frameIndex]);
        for (uint32_t p = 0; p < 2; p++)
        {
            RetireBindingSet(upscaleSet[frameIndex][p]);
            upscaleSsdoKey[frameIndex][p] = nullptr;
            RetireBindingSet(ssdoDenoiseSet[frameIndex][p]);
        }
        target.width = inputs.width;
        target.height = inputs.height;
    }
    return true;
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

    if (target.uniformSet == nullptr || target.uniformBuffer != inputs.uniformBuffer)
    {
        RetireBindingSet(target.uniformSet);
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::ConstantBuffer(BINDING_GLOBAL_UNIFORM, inputs.uniformBuffer));
        target.uniformSet = device->createBindingSet(desc, primaryPass->GetUniformLayout());
        target.uniformBuffer = inputs.uniformBuffer;
    }

    nvrhi::IBuffer *buffers[VERTEX_DATA_BUFFER_COUNT] = {};
    FillVertexDataBufferArray(inputs.vertexData, buffers);
    const bool vdChanged = target.vertexDataSet == nullptr ||
        std::memcmp(target.vertexBuffers, buffers, sizeof(target.vertexBuffers)) != 0;
    if (vdChanged)
    {
        RetireBindingSet(target.vertexDataSet);
        nvrhi::BindingSetDesc desc;
        for (uint32_t i = 0; i < VERTEX_DATA_BUFFER_COUNT; i++)
        {
            desc.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(kVertexDataBindings[i], buffers[i]));
        }
        target.vertexDataSet = device->createBindingSet(desc, primaryPass->GetVertexDataLayout());
        std::memcpy(target.vertexBuffers, buffers, sizeof(target.vertexBuffers));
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
    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(i, target.fbTextures[i]));
    }
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(15, pScreenPrev));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16, fgDiffuseShY));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(17, fgDiffuseCoCg));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(18, fgSpecularRaw));

    target.finalGatherSet = device->createBindingSet(desc, finalGatherLayout);
    target.boundScreenPrev = pScreenPrev;
    return target.finalGatherSet != nullptr;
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

    nvrhi::BindingSetHandle lightSet = directPass->GetLightSet(frameIndex);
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

    const uint32_t fgW = (width + fgStep - 1u) / fgStep;
    const uint32_t fgH = (height + fgStep - 1u) / fgStep;
    pCommandList->dispatch((fgW + 7u) / 8u, (fgH + 7u) / 8u, 1u);
}

bool RhiIdTech8GiPass::EnsureDenoiseSets(uint32_t frameIndex, const FrameTarget &target)
{
    if (denoiseSetH[frameIndex] == nullptr)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, fgDiffuseShY));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, fgDiffuseCoCg));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, fgSpecularRaw));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[0])); // Normal
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[1])); // NormalGeometry
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[2])); // MetallicRoughness
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.fbTextures[9])); // ViewDepth
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, target.fbTextures[4])); // ViewDirection
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16, fgDiffuseShYH));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(17, fgDiffuseCoCgH));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(18, fgSpecularH));
        denoiseSetH[frameIndex] = device->createBindingSet(desc, denoiseLayout);
    }

    if (denoiseSetV[frameIndex] == nullptr)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, fgDiffuseShYH));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, fgDiffuseCoCgH));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, fgSpecularH));
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[0])); // Normal
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[1])); // NormalGeometry
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[2])); // MetallicRoughness
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.fbTextures[9])); // ViewDepth
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, target.fbTextures[4])); // ViewDirection
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(16, fgDiffuseShYDenoised));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(17, fgDiffuseCoCgDenoised));
        desc.addItem(nvrhi::BindingSetItem::Texture_UAV(18, fgSpecularDenoised));
        denoiseSetV[frameIndex] = device->createBindingSet(desc, denoiseLayout);
    }

    return denoiseSetH[frameIndex] != nullptr && denoiseSetV[frameIndex] != nullptr;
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
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, fgDiffuseShYDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, fgDiffuseCoCgDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, fgSpecularDenoised));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[0]));  // Normal
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[1]));  // NormalGeometry
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[2]));  // MetallicRoughness
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.fbTextures[3]));  // SurfacePosition
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, target.fbTextures[4]));  // ViewDirection
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(8, target.fbTextures[8]));  // Motion
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(9, target.fbTextures[9]));  // ViewDepth
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(10, target.fbTextures[10])); // ViewDepthPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(11, target.fbTextures[12])); // NormalGeometryPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(12, target.fbTextures[11])); // SurfacePositionPrev
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(13, pSsdo));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(14, giUpscaledDiffuse[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(15, giUpscaledSpecular[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(16, giPrevMoments[prevSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_SRV(17, target.fbTextures[13])); // IsSky
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(18, giUpscaledDiffuse[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(19, giUpscaledSpecular[curSlot]));
    desc.addItem(nvrhi::BindingSetItem::Texture_UAV(20, giPrevMoments[curSlot]));
    upscaleSet[frameIndex][curSlot] = device->createBindingSet(desc, upscaleLayout);
    upscaleSsdoKey[frameIndex][curSlot] = pSsdo;
    return upscaleSet[frameIndex][curSlot] != nullptr;
}

void RhiIdTech8GiPass::DispatchGiDenoiseAndUpscale(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                                   FrameTarget &target, uint32_t width, uint32_t height,
                                                   uint32_t fgStep, bool ssdoEnabled)
{
    if (!EnsureDenoiseSets(frameIndex, target))
    {
        return;
    }

    const uint32_t fgW = (width + fgStep - 1u) / fgStep;
    const uint32_t fgH = (height + fgStep - 1u) / fgStep;

    {
        const uint32_t axisH = 0u;
        nvrhi::ComputeState state;
        state.pipeline = giDenoisePipeline;
        state.addBindingSet(denoiseSetH[frameIndex]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&axisH, sizeof(axisH));
        pCommandList->dispatch((fgW + 63u) / 64u, fgH, 1u);
    }

    {
        const uint32_t axisV = 1u;
        nvrhi::ComputeState state;
        state.pipeline = giDenoisePipeline;
        state.addBindingSet(denoiseSetV[frameIndex]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&axisV, sizeof(axisV));
        pCommandList->dispatch((fgH + 63u) / 64u, fgW, 1u);
    }

    nvrhi::BindingSetHandle lightSet = directPass->GetLightSet(frameIndex);
    if (lightSet == nullptr)
    {
        return;
    }

    const uint32_t curSlot = giTemporalSeq & 1u;
    if (!EnsureUpscaleSet(frameIndex, target, curSlot, ssdoEnabled))
    {
        return;
    }

    {
        const uint32_t resetFlag = fgHistoryResetPending ? 1u : 0u;
        nvrhi::ComputeState state;
        state.pipeline = giUpscalePipeline;
        state.addBindingSet(upscaleSet[frameIndex][curSlot]);
        state.addBindingSet(target.uniformSet);
        state.addBindingSet(lightSet);
        pCommandList->setComputeState(state);
        pCommandList->setPushConstants(&resetFlag, sizeof(resetFlag));
        pCommandList->dispatch((width + 7u) / 8u, (height + 7u) / 8u, 1u);
    }

    fgHistoryResetPending = false;
    giTemporalSeq++;
}

bool RhiIdTech8GiPass::EnsureSsdoSets(uint32_t frameIndex, const FrameTarget &target, uint32_t curSlot)
{
    if (ssdoTraceSet[frameIndex] == nullptr)
    {
        nvrhi::BindingSetDesc desc;
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, target.fbTextures[0]));  // Normal
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(1, target.fbTextures[1]));  // NormalGeometry
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(2, target.fbTextures[3]));  // SurfacePosition
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(3, target.fbTextures[4]));  // ViewDirection
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(4, target.fbTextures[5]));  // Throughput
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(5, target.fbTextures[9]));  // ViewDepth
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(6, target.fbTextures[13])); // IsSky
        desc.addItem(nvrhi::BindingSetItem::Texture_SRV(7, target.fbTextures[14])); // ScreenEmisRT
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
        ssdoDenoiseSet[frameIndex][curSlot] = device->createBindingSet(desc, ssdoDenoiseLayout);
    }

    return ssdoTraceSet[frameIndex] != nullptr && ssdoDenoiseSet[frameIndex][curSlot] != nullptr;
}

void RhiIdTech8GiPass::DispatchSsdoPasses(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                          FrameTarget &target, uint32_t width, uint32_t height)
{
    const uint32_t curSlot = ssdoTemporalSeq & 1u;
    if (!EnsureSsdoSets(frameIndex, target, curSlot))
    {
        return;
    }

    const uint32_t gx = (width + 7u) / 8u;
    const uint32_t gy = (height + 7u) / 8u;

    {
        nvrhi::ComputeState state;
        state.pipeline = ssdoTracePipeline;
        state.addBindingSet(ssdoTraceSet[frameIndex]);
        state.addBindingSet(target.uniformSet);
        pCommandList->setComputeState(state);
        pCommandList->dispatch(gx, gy, 1u);
    }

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

    ssdoHistoryResetPending = false;
    ssdoTemporalSeq++;
}

void RhiIdTech8GiPass::RefreshComposeSets(uint32_t frameIndex, bool finalGatherEnabled, bool ssdoEnabled)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || composeBindingLayout == nullptr)
    {
        return;
    }

    nvrhi::ITexture *pDiff = fallbackBlackTex.Get();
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

void RhiIdTech8GiPass::Render(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, const RenderInputs &inputs)
{
    if (!created || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (!inputs.finalGatherEnabled && !inputs.ssdoEnabled)
    {
        prevFinalGatherEnabled = false;
        prevSsdoEnabled = false;
        RefreshComposeSets(frameIndex, false, false);
        return;
    }

    if (inputs.width == 0 || inputs.height == 0 || inputs.topLevel == nullptr ||
        inputs.framebuffers == nullptr || !ValidateUniformWrap(inputs.uniformBuffer) ||
        !ValidateVertexBuffers(inputs.vertexData))
    {
        RefreshComposeSets(frameIndex, false, false);
        return;
    }

    if (inputs.finalGatherEnabled && !prevFinalGatherEnabled)
    {
        fgHistoryResetPending = true;
        fgTexturesClearPending = fgTexturesClearPending || hasFgTargets;
    }
    if (inputs.ssdoEnabled && !prevSsdoEnabled)
    {
        ssdoHistoryResetPending = true;
        ssdoTexturesClearPending = ssdoTexturesClearPending || hasSsdoTargets;
    }

    const uint32_t fgStep = (inputs.finalGatherQuality != 0u) ? 4u : 2u;
    if (!EnsureRenderTargets(inputs.width, inputs.height, fgStep, inputs.finalGatherEnabled, inputs.ssdoEnabled))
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

    if (inputs.ssdoEnabled)
    {
        DispatchSsdoPasses(pCommandList, frameIndex, target, inputs.width, inputs.height);
    }

    if (inputs.finalGatherEnabled)
    {
        DispatchFinalGather(pCommandList, frameIndex, target, inputs.width, inputs.height, fgStep);
        DispatchGiDenoiseAndUpscale(pCommandList, frameIndex, target, inputs.width, inputs.height,
                                    fgStep, inputs.ssdoEnabled);
    }

    prevFinalGatherEnabled = inputs.finalGatherEnabled;
    prevSsdoEnabled = inputs.ssdoEnabled;
    RefreshComposeSets(frameIndex, inputs.finalGatherEnabled, inputs.ssdoEnabled);

    for (uint32_t i = 0; i < FB_INPUT_COUNT; i++)
    {
        pCommandList->setTextureState(
            target.fbTextures[i], nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    }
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
    screenCaptureCount++;
}

} // namespace qray
