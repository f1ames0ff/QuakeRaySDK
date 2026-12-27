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

#include "RhiLiquidWavePass.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#include "../Generated/ShaderCommonC.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiResources.h"

namespace qray
{

namespace
{

constexpr const char *ALLOC_SHADER_NAME = "CmLiquidWaveAlloc.comp.spv";
constexpr const char *SIM_SHADER_NAME = "CmLiquidWaveSim.comp.spv";
constexpr const char *MIPGEN_SHADER_NAME = "CmLiquidWaveMipGen.comp.spv";
constexpr const char *DISPLACE_SHADER_NAME = "CmLiquidWaveDisplace.comp.spv";

void LogWaveMsg(const RhiLiquidWavePass::PrintFunction &print, const char *pMsg)
{
    if (print)
    {
        print(pMsg);
    }
}

nvrhi::BufferHandle CreateWaveBuffer(nvrhi::IDevice *pDevice,
                                     uint64_t byteSize,
                                     uint32_t stride,
                                     bool canHaveUAVs,
                                     nvrhi::ResourceStates initialState,
                                     const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = std::max<uint64_t>(byteSize, 16u);
    desc.structStride = stride;
    desc.canHaveUAVs = canHaveUAVs;
    desc.initialState = initialState;
    desc.keepInitialState = true;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, desc.debugName);
}

nvrhi::BufferHandle CreateWaveConstantBuffer(nvrhi::IDevice *pDevice,
                                             uint32_t byteSize,
                                             const std::string &name)
{
    nvrhi::BufferDesc desc;
    desc.byteSize = byteSize;
    desc.isConstantBuffer = true;
    desc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    desc.keepInitialState = true;
    desc.debugName = name;
    return rhi::createBuffer(pDevice, desc, desc.debugName);
}

void NormalizeWaveUp(const float *upSrc, float outUp[3])
{
    outUp[0] = 0.0f;
    outUp[1] = 0.0f;
    outUp[2] = 1.0f;
    const float upLen = std::sqrt(upSrc[0] * upSrc[0] + upSrc[1] * upSrc[1] + upSrc[2] * upSrc[2]);
    if (std::isfinite(upLen) && upLen > 1e-6f)
    {
        outUp[0] = upSrc[0] / upLen;
        outUp[1] = upSrc[1] / upLen;
        outUp[2] = upSrc[2] / upLen;
    }
}

void ResetGpuImpulseCounter(nvrhi::ICommandList *pCommandList, nvrhi::IBuffer *pCounterBuffer)
{
    const uint32_t zeroGpuCount[4] = {};
    rhi::writeBuffer(pCommandList, pCounterBuffer, zeroGpuCount, sizeof(zeroGpuCount));
    pCommandList->setBufferState(pCounterBuffer, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();
}

bool HasActiveWaveWork(const LiquidWaveBuildResult *pWaveBuild,
                       uint32_t uploadedRestVertexCount,
                       uint32_t cpuImpulseCount)
{
    const bool hasPools = (pWaveBuild != nullptr && !pWaveBuild->pools.empty());
    return hasPools || uploadedRestVertexCount > 0u || cpuImpulseCount > 0u;
}

QrParticleMediumKind ResolveImpulseMedium(const QrLiquidWaveImpulseInfo &imp,
                                          const LiquidWaveBuildResult *pBuild)
{
    if (imp.medium == QR_PARTICLE_MEDIUM_WATER ||
        imp.medium == QR_PARTICLE_MEDIUM_SLIME ||
        imp.medium == QR_PARTICLE_MEDIUM_LAVA)
    {
        return imp.medium;
    }
    if (pBuild == nullptr || pBuild->pools.empty())
    {
        return QR_PARTICLE_MEDIUM_AIR;
    }

    float ax[3] = {};
    float ay[3] = {};
    BuildLiquidWaveBasis(pBuild->sceneUp, ax, ay);
    const float px = imp.position.data[0] * ax[0] + imp.position.data[1] * ax[1] + imp.position.data[2] * ax[2];
    const float py = imp.position.data[0] * ay[0] + imp.position.data[1] * ay[1] + imp.position.data[2] * ay[2];
    const float pz = imp.position.data[0] * pBuild->sceneUp[0] +
                     imp.position.data[1] * pBuild->sceneUp[1] +
                     imp.position.data[2] * pBuild->sceneUp[2];

    float bestDz = 1.5f;
    QrParticleMediumKind bestMed = QR_PARTICLE_MEDIUM_AIR;
    const float pad = std::max(imp.radius, 0.5f);
    for (const LiquidPoolSurface &pool : pBuild->pools)
    {
        if (px >= pool.minXY[0] - pad && px <= pool.maxXY[0] + pad &&
            py >= pool.minXY[1] - pad && py <= pool.maxXY[1] + pad)
        {
            const float dz = std::abs(pz - pool.planeHeight);
            if (dz < bestDz)
            {
                bestDz = dz;
                bestMed = pool.medium;
            }
        }
    }
    return bestMed;
}

} // namespace

RhiLiquidWavePass::RhiLiquidWavePass() = default;
RhiLiquidWavePass::~RhiLiquidWavePass()
{
    ReleaseTargets();
}

bool RhiLiquidWavePass::Create(const CreateInfo &info)
{
    ReleaseTargets();
    device = info.pDevice;
    frameContext = info.pFrameContext;
    shaderFolderPath = info.pShaderFolderPath != nullptr ? info.pShaderFolderPath : "";
    print = info.pfnPrint;

    if (device == nullptr || frameContext == nullptr || shaderFolderPath.empty())
    {
        return false;
    }

    if (!LoadShaders() || !CreateLayouts() || !CreatePlaceholderResources() ||
        !CreatePipelines())
    {
        ReleaseTargets();
        return false;
    }

    fullResourcesAllocated = false;
    placeholderNeedGpuInit = true;
    needGpuInit = true;
    pendingClear = false;
    pingPongIndex = 0u;
    simStepSeq = 0u;
    ResetSplashDedupState();
    created = true;
    return true;
}

void RhiLiquidWavePass::SetOnResourcesAllocated(std::function<void()> callback)
{
    onResourcesAllocated = std::move(callback);
}

void RhiLiquidWavePass::RequestClear()
{
    pendingClear = true;
    cameraState = {};
    ResetSplashDedupState();
}

void RhiLiquidWavePass::ResetSplashDedupState()
{
    recentSplashSpots.fill(RecentSplashSpot{});
    recentSplashCursor = 0u;
    lastSplashSimTime = -1e9f;
    rawAutoSplashesScratch.clear();
    pendingAutoSplashEvents.clear();
    std::lock_guard<std::mutex> lock(hostSplashMutex);
    pendingHostAutoSplashes.clear();
}

void RhiLiquidWavePass::RecordRecentSplashSpot(const float pos[3],
                                               float simTime,
                                               bool explicitHost,
                                               float sizeScale)
{
    if (pos == nullptr)
    {
        return;
    }
    RecentSplashSpot &spot = recentSplashSpots[recentSplashCursor];
    spot.pos[0] = pos[0];
    spot.pos[1] = pos[1];
    spot.pos[2] = pos[2];
    spot.time = simTime;
    spot.sizeScale = std::max(sizeScale, 0.25f);
    spot.explicitHost = explicitHost;
    recentSplashCursor = (recentSplashCursor + 1u) % MAX_RECENT_SPLASH_SPOTS;
}

bool RhiLiquidWavePass::ShouldSuppressAutoSplash(const LiquidAutoSplashEvent &ev, float simTime) const
{
    for (const RecentSplashSpot &spot : recentSplashSpots)
    {
        const float age = simTime - spot.time;
        if (age < 0.0f || age > 0.25f)
        {
            continue;
        }
        const float dx = ev.position[0] - spot.pos[0];
        const float dy = ev.position[1] - spot.pos[1];
        const float dz = ev.position[2] - spot.pos[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        const float radius = spot.explicitHost ? 0.95f : 0.55f;
        const float sizeAllowance = spot.explicitHost ? 1.75f : 1.35f;
        if (distSq < radius * radius && ev.sizeScale <= spot.sizeScale * sizeAllowance)
        {
            return true;
        }
    }
    return false;
}

void RhiLiquidWavePass::ConsumeAutoSplashEvents(std::vector<LiquidAutoSplashEvent> &outEvents)
{
    outEvents.swap(pendingAutoSplashEvents);
    pendingAutoSplashEvents.clear();
}

void RhiLiquidWavePass::ConsumeHostAutoSplashEvents(std::vector<LiquidAutoSplashEvent> &outEvents)
{
    outEvents.clear();
    std::lock_guard<std::mutex> lock(hostSplashMutex);
    outEvents.swap(pendingHostAutoSplashes);
}

bool RhiLiquidWavePass::LoadShaders()
{
    allocShader = rhi::loadShader(device, shaderFolderPath + ALLOC_SHADER_NAME,
                                  nvrhi::ShaderType::Compute, "RhiLiquidWave alloc");
    simShader = rhi::loadShader(device, shaderFolderPath + SIM_SHADER_NAME,
                                nvrhi::ShaderType::Compute, "RhiLiquidWave sim");
    mipGenShader = rhi::loadShader(device, shaderFolderPath + MIPGEN_SHADER_NAME,
                                   nvrhi::ShaderType::Compute, "RhiLiquidWave mipgen");
    displaceShader = rhi::loadShader(device, shaderFolderPath + DISPLACE_SHADER_NAME,
                                     nvrhi::ShaderType::Compute, "RhiLiquidWave displace");
    if (allocShader == nullptr || simShader == nullptr ||
        mipGenShader == nullptr || displaceShader == nullptr)
    {
        LogWaveMsg(print, "Warning: RHI: failed to load liquid wave compute shaders");
        return false;
    }
    return true;
}

bool RhiLiquidWavePass::CreateLayouts()
{
    const auto zeroOffsets = nvrhi::VulkanBindingOffsets()
        .setConstantBufferOffset(0)
        .setShaderResourceOffset(0)
        .setSamplerOffset(0)
        .setUnorderedAccessViewOffset(0);

    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(2));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(3));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(4));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
        allocLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(4));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(7));
        simLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(0));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(1));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(2));
        d.addItem(nvrhi::BindingLayoutItem::Texture_UAV(3));
        mipGenLayout = device->createBindingLayout(d);
    }
    {
        nvrhi::BindingLayoutDesc d;
        d.visibility = nvrhi::ShaderType::Compute;
        d.setBindingOffsets(zeroOffsets);
        d.addItem(nvrhi::BindingLayoutItem::ConstantBuffer(0));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(1));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(2));
        d.addItem(nvrhi::BindingLayoutItem::Texture_SRV(3));
        d.addItem(nvrhi::BindingLayoutItem::Sampler(4));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(5));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_SRV(6));
        d.addItem(nvrhi::BindingLayoutItem::StructuredBuffer_UAV(7));
        displaceLayout = device->createBindingLayout(d);
    }

    return allocLayout != nullptr && simLayout != nullptr &&
           mipGenLayout != nullptr && displaceLayout != nullptr;
}

bool RhiLiquidWavePass::CreatePlaceholderBuffers()
{
    countersBuffer = CreateWaveBuffer(
        device, COUNTER_UINTS * sizeof(uint32_t), sizeof(uint32_t), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave placeholder counters");
    hashTableBuffer = CreateWaveBuffer(
        device, sizeof(ShLiquidWaveHashEntry), sizeof(ShLiquidWaveHashEntry), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave placeholder hash");
    tileMetaBuffer = CreateWaveBuffer(
        device, sizeof(ShLiquidWaveTileMeta), sizeof(ShLiquidWaveTileMeta), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave placeholder tileMeta");
    gpuImpulseCounterBuffer = CreateWaveBuffer(
        device, 16u, sizeof(uint32_t), true,
        nvrhi::ResourceStates::UnorderedAccess, "Liquid wave placeholder gpuImpulseCounter");
    gpuImpulseBuffer = CreateWaveBuffer(
        device, sizeof(ShLiquidWaveImpulse), sizeof(ShLiquidWaveImpulse), true,
        nvrhi::ResourceStates::UnorderedAccess, "Liquid wave placeholder gpuImpulses");

    fallbackRestVertexBuffer = CreateWaveBuffer(
        device, sizeof(ShLiquidWaveRestVertex), sizeof(ShLiquidWaveRestVertex), false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave fallback restVerts");
    fallbackTransformBuffer = CreateWaveBuffer(
        device, sizeof(ShLiquidWaveGeomTransform), sizeof(ShLiquidWaveGeomTransform), false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave fallback transforms");

    return countersBuffer != nullptr && hashTableBuffer != nullptr && tileMetaBuffer != nullptr &&
           gpuImpulseCounterBuffer != nullptr && gpuImpulseBuffer != nullptr &&
           fallbackRestVertexBuffer != nullptr && fallbackTransformBuffer != nullptr;
}

bool RhiLiquidWavePass::CreatePlaceholderPerFrameResources()
{
    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        const std::string tag = " frame " + std::to_string(slot);
        allocParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(AllocSimParams),
                                                            "Liquid wave allocParams" + tag);
        simParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(AllocSimParams),
                                                          "Liquid wave simParams" + tag);
        displaceParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(DisplaceParams),
                                                               "Liquid wave displaceParams" + tag);
        cpuImpulseBuffers[slot] = CreateWaveBuffer(
            device, sizeof(ShLiquidWaveImpulse), sizeof(ShLiquidWaveImpulse), false,
            nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave placeholder cpuImpulses" + tag);
        if (allocParamsBuffers[slot] == nullptr || simParamsBuffers[slot] == nullptr ||
            displaceParamsBuffers[slot] == nullptr || cpuImpulseBuffers[slot] == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool RhiLiquidWavePass::CreatePlaceholderResources()
{
    nvrhi::TextureDesc atlasDesc;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    atlasDesc.width = 1u;
    atlasDesc.height = 1u;
    atlasDesc.arraySize = 1u;
    atlasDesc.mipLevels = 1u;
    atlasDesc.format = nvrhi::Format::RGBA16_FLOAT;
    atlasDesc.isUAV = true;
    atlasDesc.isShaderResource = true;
    atlasDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    atlasDesc.keepInitialState = true;

    waveAtlas[0] = rhi::createTexture(device, atlasDesc, "Liquid wave placeholder atlas 0");
    waveAtlas[1] = rhi::createTexture(device, atlasDesc, "Liquid wave placeholder atlas 1");

    waveSampler = rhi::createSampler(
        device,
        nvrhi::SamplerDesc()
            .setMinFilter(true)
            .setMagFilter(true)
            .setMipFilter(true)
            .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
        "Liquid wave sampler");

    if (waveAtlas[0] == nullptr || waveAtlas[1] == nullptr || waveSampler == nullptr)
    {
        return false;
    }

    return CreatePlaceholderBuffers() && CreatePlaceholderPerFrameResources();
}

bool RhiLiquidWavePass::EnsureFullResourcesAllocated()
{
    if (!created)
    {
        return false;
    }
    if (fullResourcesAllocated)
    {
        return true;
    }

    auto retireTex = [this](nvrhi::TextureHandle &h) {
        if (h != nullptr)
        {
            if (frameContext != nullptr)
            {
                frameContext->Retire(h);
            }
            h = nullptr;
        }
    };
    auto retireBuf = [this](nvrhi::BufferHandle &h) {
        if (h != nullptr)
        {
            if (frameContext != nullptr)
            {
                frameContext->Retire(h);
            }
            h = nullptr;
        }
    };

    for (uint32_t s = 0u; s < MAX_FRAMES_IN_FLIGHT; s++)
    {
        for (uint32_t a = 0u; a < 2u; a++)
        {
            if (displaceSets[s][a] != nullptr)
            {
                if (frameContext != nullptr)
                {
                    frameContext->Retire(displaceSets[s][a]);
                }
                displaceSets[s][a] = nullptr;
            }
            displaceVertexRef[s][a] = nullptr;
            displaceRestRef[s][a] = nullptr;
            displaceTransformRef[s][a] = nullptr;
        }
        retireBuf(cpuImpulseBuffers[s]);
    }
    retireTex(waveAtlas[0]);
    retireTex(waveAtlas[1]);
    retireBuf(countersBuffer);
    retireBuf(hashTableBuffer);
    retireBuf(tileMetaBuffer);
    retireBuf(gpuImpulseCounterBuffer);
    retireBuf(gpuImpulseBuffer);

    if (!CreateResources() || !CreateStaticBindingSets())
    {
        ReleaseTargets();
        return false;
    }

    fullResourcesAllocated = true;
    needGpuInit = true;
    if (onResourcesAllocated)
    {
        onResourcesAllocated();
    }
    return true;
}

bool RhiLiquidWavePass::CreateResources()
{
    nvrhi::TextureDesc atlasDesc;
    atlasDesc.dimension = nvrhi::TextureDimension::Texture2DArray;
    atlasDesc.width = TILE_RES;
    atlasDesc.height = TILE_RES;
    atlasDesc.arraySize = MAX_TILES;
    atlasDesc.mipLevels = MIP_COUNT;
    atlasDesc.format = nvrhi::Format::RGBA16_FLOAT;
    atlasDesc.isUAV = true;
    atlasDesc.isShaderResource = true;
    atlasDesc.initialState = nvrhi::ResourceStates::NonPixelShaderResource;
    atlasDesc.keepInitialState = true;

    waveAtlas[0] = rhi::createTexture(device, atlasDesc, "Liquid wave atlas 0");
    waveAtlas[1] = rhi::createTexture(device, atlasDesc, "Liquid wave atlas 1");

    if (waveSampler == nullptr)
    {
        waveSampler = rhi::createSampler(
            device,
            nvrhi::SamplerDesc()
                .setMinFilter(true)
                .setMagFilter(true)
                .setMipFilter(true)
                .setAllAddressModes(nvrhi::SamplerAddressMode::Clamp),
            "Liquid wave sampler");
    }

    countersBuffer = CreateWaveBuffer(
        device, COUNTER_UINTS * sizeof(uint32_t), sizeof(uint32_t), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave counters");
    hashTableBuffer = CreateWaveBuffer(
        device, uint64_t(HASH_CAPACITY) * sizeof(ShLiquidWaveHashEntry), sizeof(ShLiquidWaveHashEntry), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave hash");
    tileMetaBuffer = CreateWaveBuffer(
        device, uint64_t(MAX_TILES) * sizeof(ShLiquidWaveTileMeta), sizeof(ShLiquidWaveTileMeta), true,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave tileMeta");
    gpuImpulseCounterBuffer = CreateWaveBuffer(
        device, 16u, sizeof(uint32_t), true,
        nvrhi::ResourceStates::UnorderedAccess, "Liquid wave gpuImpulseCounter");
    gpuImpulseBuffer = CreateWaveBuffer(
        device, uint64_t(MAX_GPU_IMPULSES) * sizeof(ShLiquidWaveImpulse), sizeof(ShLiquidWaveImpulse), true,
        nvrhi::ResourceStates::UnorderedAccess, "Liquid wave gpuImpulses");

    if (fallbackRestVertexBuffer == nullptr)
    {
        fallbackRestVertexBuffer = CreateWaveBuffer(
            device, sizeof(ShLiquidWaveRestVertex), sizeof(ShLiquidWaveRestVertex), false,
            nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave fallback restVerts");
    }
    if (fallbackTransformBuffer == nullptr)
    {
        fallbackTransformBuffer = CreateWaveBuffer(
            device, sizeof(ShLiquidWaveGeomTransform), sizeof(ShLiquidWaveGeomTransform), false,
            nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave fallback transforms");
    }

    if (waveAtlas[0] == nullptr || waveAtlas[1] == nullptr || waveSampler == nullptr ||
        countersBuffer == nullptr || hashTableBuffer == nullptr || tileMetaBuffer == nullptr ||
        gpuImpulseCounterBuffer == nullptr || gpuImpulseBuffer == nullptr ||
        fallbackRestVertexBuffer == nullptr || fallbackTransformBuffer == nullptr)
    {
        return false;
    }

    return CreatePerFrameResources();
}

bool RhiLiquidWavePass::CreatePerFrameResources()
{
    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        const std::string tag = " frame " + std::to_string(slot);
        if (allocParamsBuffers[slot] == nullptr)
        {
            allocParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(AllocSimParams),
                                                                "Liquid wave allocParams" + tag);
        }
        if (simParamsBuffers[slot] == nullptr)
        {
            simParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(AllocSimParams),
                                                              "Liquid wave simParams" + tag);
        }
        if (displaceParamsBuffers[slot] == nullptr)
        {
            displaceParamsBuffers[slot] = CreateWaveConstantBuffer(device, sizeof(DisplaceParams),
                                                                   "Liquid wave displaceParams" + tag);
        }
        cpuImpulseBuffers[slot] = CreateWaveBuffer(
            device, uint64_t(MAX_CPU_IMPULSES) * sizeof(ShLiquidWaveImpulse), sizeof(ShLiquidWaveImpulse), false,
            nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave cpuImpulses" + tag);
        if (allocParamsBuffers[slot] == nullptr || simParamsBuffers[slot] == nullptr ||
            displaceParamsBuffers[slot] == nullptr || cpuImpulseBuffers[slot] == nullptr)
        {
            return false;
        }
    }

    return true;
}

bool RhiLiquidWavePass::CreatePipelines()
{
    auto makeCompute = [&](nvrhi::IShader *cs, nvrhi::IBindingLayout *layout, const char *name) {
        nvrhi::ComputePipelineDesc d;
        d.CS = cs;
        d.bindingLayouts.push_back(layout);
        return rhi::createComputePipeline(device, d, name);
    };

    allocPipeline = makeCompute(allocShader, allocLayout, "RhiLiquidWaveAlloc");
    simPipeline = makeCompute(simShader, simLayout, "RhiLiquidWaveSim");
    mipGenPipeline = makeCompute(mipGenShader, mipGenLayout, "RhiLiquidWaveMipGen");
    displacePipeline = makeCompute(displaceShader, displaceLayout, "RhiLiquidWaveDisplace");
    return allocPipeline != nullptr && simPipeline != nullptr &&
           mipGenPipeline != nullptr && displacePipeline != nullptr;
}

bool RhiLiquidWavePass::CreateStaticBindingSets()
{
    const auto mipSub = [](uint32_t mip) {
        return nvrhi::TextureSubresourceSet(
            nvrhi::MipLevel(mip), nvrhi::MipLevel(1),
            nvrhi::ArraySlice(0), nvrhi::TextureSubresourceSet::AllArraySlices);
    };

    for (uint32_t a = 0u; a < 2u; a++)
    {
        nvrhi::BindingSetDesc d;
        d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(0, tileMetaBuffer));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            1, waveAtlas[a], nvrhi::Format::RGBA16_FLOAT, mipSub(0u), nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            2, waveAtlas[a], nvrhi::Format::RGBA16_FLOAT, mipSub(1u), nvrhi::TextureDimension::Texture2DArray));
        d.addItem(nvrhi::BindingSetItem::Texture_UAV(
            3, waveAtlas[a], nvrhi::Format::RGBA16_FLOAT, mipSub(2u), nvrhi::TextureDimension::Texture2DArray));
        mipGenSets[a] = device->createBindingSet(d, mipGenLayout);
        if (mipGenSets[a] == nullptr)
        {
            return false;
        }
    }

    for (uint32_t slot = 0u; slot < MAX_FRAMES_IN_FLIGHT; slot++)
    {
        {
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, allocParamsBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(1, countersBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(2, hashTableBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(3, tileMetaBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(4, cpuImpulseBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, gpuImpulseCounterBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, gpuImpulseBuffer));
            allocSets[slot] = device->createBindingSet(d, allocLayout);
            if (allocSets[slot] == nullptr)
            {
                return false;
            }
        }

        for (uint32_t readIdx = 0u; readIdx < 2u; readIdx++)
        {
            const uint32_t writeIdx = 1u - readIdx;
            nvrhi::BindingSetDesc d;
            d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, simParamsBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, hashTableBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, tileMetaBuffer));
            d.addItem(nvrhi::BindingSetItem::Texture_SRV(
                3, waveAtlas[readIdx], nvrhi::Format::RGBA16_FLOAT, nvrhi::AllSubresources,
                nvrhi::TextureDimension::Texture2DArray));
            d.addItem(nvrhi::BindingSetItem::Texture_UAV(
                4, waveAtlas[writeIdx], nvrhi::Format::RGBA16_FLOAT, mipSub(0u),
                nvrhi::TextureDimension::Texture2DArray));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, cpuImpulseBuffers[slot]));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, gpuImpulseCounterBuffer));
            d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(7, gpuImpulseBuffer));
            simSets[slot][readIdx] = device->createBindingSet(d, simLayout);
            if (simSets[slot][readIdx] == nullptr)
            {
                return false;
            }
        }
    }

    return true;
}

void RhiLiquidWavePass::RecordPlaceholderInit(nvrhi::ICommandList *pCommandList)
{
    const uint32_t zeroCounters[COUNTER_UINTS] = {};
    rhi::writeBuffer(pCommandList, countersBuffer, zeroCounters, sizeof(zeroCounters));
    const ShLiquidWaveHashEntry zeroHash = {};
    rhi::writeBuffer(pCommandList, hashTableBuffer, &zeroHash, sizeof(zeroHash));
    const ShLiquidWaveTileMeta zeroMeta = {};
    rhi::writeBuffer(pCommandList, tileMetaBuffer, &zeroMeta, sizeof(zeroMeta));
    const uint32_t zeroGpuCount[4] = {};
    rhi::writeBuffer(pCommandList, gpuImpulseCounterBuffer, zeroGpuCount, sizeof(zeroGpuCount));
    const ShLiquidWaveImpulse zeroImp = {};
    rhi::writeBuffer(pCommandList, gpuImpulseBuffer, &zeroImp, sizeof(zeroImp));
    const ShLiquidWaveRestVertex dummyRv = {};
    rhi::writeBuffer(pCommandList, fallbackRestVertexBuffer, &dummyRv, sizeof(dummyRv));
    const ShLiquidWaveGeomTransform dummyTr = {};
    rhi::writeBuffer(pCommandList, fallbackTransformBuffer, &dummyTr, sizeof(dummyTr));

    pCommandList->clearTextureFloat(waveAtlas[0], nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(waveAtlas[1], nvrhi::AllSubresources, nvrhi::Color(0.0f));

    pCommandList->setTextureState(waveAtlas[0], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(waveAtlas[1], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(tileMetaBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(gpuImpulseCounterBuffer, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->setBufferState(gpuImpulseBuffer, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    placeholderNeedGpuInit = false;
}

void RhiLiquidWavePass::RecordClearState(nvrhi::ICommandList *pCommandList)
{
    const uint32_t zeroCounters[COUNTER_UINTS] = {};
    rhi::writeBuffer(pCommandList, countersBuffer, zeroCounters, sizeof(zeroCounters));

    std::vector<uint32_t> zeroHash(size_t(HASH_CAPACITY) * 4u, 0u);
    rhi::writeBuffer(pCommandList, hashTableBuffer, zeroHash.data(), zeroHash.size() * sizeof(uint32_t));

    std::vector<uint32_t> zeroMeta(size_t(MAX_TILES) * 12u, 0u);
    rhi::writeBuffer(pCommandList, tileMetaBuffer, zeroMeta.data(), zeroMeta.size() * sizeof(uint32_t));

    const uint32_t zeroGpuCount[4] = {};
    rhi::writeBuffer(pCommandList, gpuImpulseCounterBuffer, zeroGpuCount, sizeof(zeroGpuCount));

    const ShLiquidWaveRestVertex dummyRv = {};
    rhi::writeBuffer(pCommandList, fallbackRestVertexBuffer, &dummyRv, sizeof(dummyRv));
    const ShLiquidWaveGeomTransform dummyTr = {};
    rhi::writeBuffer(pCommandList, fallbackTransformBuffer, &dummyTr, sizeof(dummyTr));

    pCommandList->clearTextureFloat(waveAtlas[0], nvrhi::AllSubresources, nvrhi::Color(0.0f));
    pCommandList->clearTextureFloat(waveAtlas[1], nvrhi::AllSubresources, nvrhi::Color(0.0f));

    pCommandList->setTextureState(waveAtlas[0], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setTextureState(waveAtlas[1], nvrhi::AllSubresources, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(tileMetaBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(gpuImpulseCounterBuffer, nvrhi::ResourceStates::UnorderedAccess);
    pCommandList->commitBarriers();

    pingPongIndex = 0u;
    needGpuInit = false;
    pendingClear = false;
}

bool RhiLiquidWavePass::UploadStaticMeshDataIfChanged(nvrhi::ICommandList *pCommandList,
                                                     uint32_t staticGeneration,
                                                     const LiquidWaveBuildResult *pWaveBuild)
{
    if (!needGpuInit && staticGeneration == lastUploadedStaticGeneration)
    {
        return true;
    }

    lastUploadedStaticGeneration = staticGeneration;
    uploadedRestVertexCount = 0u;
    if (restVertexBuffer != nullptr)
    {
        frameContext->Retire(std::move(restVertexBuffer));
    }
    if (transformBuffer != nullptr)
    {
        frameContext->Retire(std::move(transformBuffer));
    }

    if (pWaveBuild == nullptr || pWaveBuild->restVertices.empty() || pWaveBuild->transforms.empty())
    {
        return true;
    }

    const size_t restBytes = pWaveBuild->restVertices.size() * sizeof(ShLiquidWaveRestVertex);
    const size_t trBytes = pWaveBuild->transforms.size() * sizeof(ShLiquidWaveGeomTransform);
    restVertexBuffer = CreateWaveBuffer(
        device, restBytes, sizeof(ShLiquidWaveRestVertex), false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave restVertices");
    transformBuffer = CreateWaveBuffer(
        device, trBytes, sizeof(ShLiquidWaveGeomTransform), false,
        nvrhi::ResourceStates::NonPixelShaderResource, "Liquid wave transforms");
    if (restVertexBuffer == nullptr || transformBuffer == nullptr)
    {
        return false;
    }

    rhi::writeBuffer(pCommandList, restVertexBuffer, pWaveBuild->restVertices.data(), restBytes);
    rhi::writeBuffer(pCommandList, transformBuffer, pWaveBuild->transforms.data(), trBytes);
    pCommandList->setBufferState(restVertexBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(transformBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();
    uploadedRestVertexCount = static_cast<uint32_t>(pWaveBuild->restVertices.size());
    return true;
}

bool RhiLiquidWavePass::EnsureDisplaceSet(uint32_t slot, uint32_t atlasIdx, nvrhi::IBuffer *pStaticVertexDataBuffer)
{
    nvrhi::IBuffer *rv = restVertexBuffer != nullptr ? restVertexBuffer.Get() : fallbackRestVertexBuffer.Get();
    nvrhi::IBuffer *tr = transformBuffer != nullptr ? transformBuffer.Get() : fallbackTransformBuffer.Get();
    if (displaceSets[slot][atlasIdx] != nullptr &&
        displaceVertexRef[slot][atlasIdx] == pStaticVertexDataBuffer &&
        displaceRestRef[slot][atlasIdx] == rv &&
        displaceTransformRef[slot][atlasIdx] == tr)
    {
        return true;
    }

    if (displaceSets[slot][atlasIdx] != nullptr)
    {
        frameContext->Retire(displaceSets[slot][atlasIdx]);
    }

    nvrhi::BindingSetDesc d;
    d.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, displaceParamsBuffers[slot]));
    d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(1, hashTableBuffer));
    d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(2, tileMetaBuffer));
    d.addItem(nvrhi::BindingSetItem::Texture_SRV(
        3, waveAtlas[atlasIdx], nvrhi::Format::RGBA16_FLOAT, nvrhi::AllSubresources,
        nvrhi::TextureDimension::Texture2DArray));
    d.addItem(nvrhi::BindingSetItem::Sampler(4, waveSampler));
    d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(5, rv));
    d.addItem(nvrhi::BindingSetItem::StructuredBuffer_SRV(6, tr));
    d.addItem(nvrhi::BindingSetItem::StructuredBuffer_UAV(7, pStaticVertexDataBuffer));

    displaceSets[slot][atlasIdx] = device->createBindingSet(d, displaceLayout);
    if (displaceSets[slot][atlasIdx] == nullptr)
    {
        return false;
    }

    displaceVertexRef[slot][atlasIdx] = pStaticVertexDataBuffer;
    displaceRestRef[slot][atlasIdx] = rv;
    displaceTransformRef[slot][atlasIdx] = tr;
    return true;
}

static void PackGpuWaveImpulses(const std::vector<QrLiquidWaveImpulseInfo> &srcList,
                                std::vector<RhiLiquidWavePass::ShLiquidWaveImpulse> &outImpulses)
{
    outImpulses.clear();
    outImpulses.reserve(srcList.size());
    for (const QrLiquidWaveImpulseInfo &src : srcList)
    {
        RhiLiquidWavePass::ShLiquidWaveImpulse dst = {};
        dst.posAndRadius[0] = src.position.data[0];
        dst.posAndRadius[1] = src.position.data[1];
        dst.posAndRadius[2] = src.position.data[2];
        dst.posAndRadius[3] = std::max(src.radius, 0.15f);
        dst.velAndStrength[0] = src.velocity.data[0];
        dst.velAndStrength[1] = src.velocity.data[1];
        dst.velAndStrength[2] = src.velocity.data[2];
        dst.velAndStrength[3] = std::clamp(src.strength, 0.0f, 3.0f);
        dst.mediumFlagsAndPad[0] = static_cast<uint32_t>(src.medium);
        dst.mediumFlagsAndPad[1] = src.flags;
        outImpulses.push_back(dst);
    }
}

static void EnqueueHostAutoSplashes(std::mutex &mutex,
                                    const std::vector<LiquidAutoSplashEvent> &events,
                                    std::vector<LiquidAutoSplashEvent> &hostQueue,
                                    size_t maxHostSplashes)
{
    if (events.empty())
    {
        return;
    }
    std::lock_guard<std::mutex> lock(mutex);
    for (const LiquidAutoSplashEvent &ev : events)
    {
        if (hostQueue.size() >= maxHostSplashes)
        {
            hostQueue.erase(hostQueue.begin());
        }
        hostQueue.push_back(ev);
    }
}

static void SortAutoSplashesBySize(std::vector<LiquidAutoSplashEvent> &splashes)
{
    std::stable_sort(splashes.begin(), splashes.end(),
                     [](const LiquidAutoSplashEvent &a, const LiquidAutoSplashEvent &b)
                     {
                         return a.sizeScale > b.sizeScale;
                     });
}

static void RunAutoWakeGeneration(const RhiLiquidWavePass::UpdateInputs &inputs,
                                  const LiquidWaveBuildResult *pBuild,
                                  LiquidWakeCameraState &cameraState,
                                  std::vector<QrLiquidWaveImpulseInfo> &mergedImpulses,
                                  std::vector<LiquidAutoSplashEvent> &rawAutoSplashes)
{
    if (pBuild == nullptr || pBuild->pools.empty() ||
        mergedImpulses.size() >= RhiLiquidWavePass::MAX_CPU_IMPULSES)
    {
        return;
    }
    static const std::vector<LiquidWakeMoverBounds> kEmptyMovers;
    const std::vector<LiquidWakeMoverBounds> &movers =
        inputs.pMovers != nullptr ? *inputs.pMovers : kEmptyMovers;
    const LiquidWakeGenerateInput wakeIn = {
        &pBuild->pools, pBuild->sceneUp, inputs.cameraPos, inputs.hasCameraPos, &movers, inputs.dt,
    };
    LiquidWakeGenerateOutput wakeOut = {};
    wakeOut.cameraState = &cameraState;
    wakeOut.impulses = &mergedImpulses;
    wakeOut.autoSplashes = &rawAutoSplashes;
    wakeOut.maxImpulses = RhiLiquidWavePass::MAX_CPU_IMPULSES;
    wakeOut.maxAutoSplashes = 32u;
    GenerateAutomaticLiquidWake(wakeIn, wakeOut);
}

static float ComputeHostSplashSizeScale(const QrLiquidWaveImpulseInfo &imp)
{
    return (imp.medium == QR_PARTICLE_MEDIUM_LAVA)
        ? (imp.radius / 0.65f)
        : (imp.radius / 0.36f);
}

void RhiLiquidWavePass::BuildGpuImpulseList(const UpdateInputs &inputs,
                                            const LiquidWaveBuildResult *pBuild,
                                            std::vector<ShLiquidWaveImpulse> &outImpulses)
{
    mergedImpulsesScratch.clear();
    rawAutoSplashesScratch.clear();
    pendingAutoSplashEvents.clear();

    if (inputs.simTime < lastSplashSimTime - 0.1f)
    {
        ResetSplashDedupState();
    }
    lastSplashSimTime = inputs.simTime;

    const uint32_t explicitCount = inputs.pCpuImpulses != nullptr
        ? std::min(inputs.cpuImpulseCount, MAX_CPU_IMPULSES)
        : 0u;
    for (uint32_t i = 0u; i < explicitCount; i++)
    {
        QrLiquidWaveImpulseInfo imp = inputs.pCpuImpulses[i];
        if (imp.medium == QR_PARTICLE_MEDIUM_AIR)
        {
            const QrParticleMediumKind resolved = ResolveImpulseMedium(imp, pBuild);
            if (resolved != QR_PARTICLE_MEDIUM_AIR)
            {
                imp.medium = resolved;
            }
        }
        if ((imp.flags & QR_LIQUID_WAVE_IMPULSE_RING_BIT) != 0u)
        {
            RecordRecentSplashSpot(
                imp.position.data, inputs.simTime, true, ComputeHostSplashSizeScale(imp));
        }
        mergedImpulsesScratch.push_back(imp);
    }

    RunAutoWakeGeneration(inputs, pBuild, cameraState, mergedImpulsesScratch, rawAutoSplashesScratch);

    SortAutoSplashesBySize(rawAutoSplashesScratch);

    for (const LiquidAutoSplashEvent &ev : rawAutoSplashesScratch)
    {
        if (pendingAutoSplashEvents.size() >= MAX_AUTO_SPLASHES_PER_FRAME)
        {
            break;
        }
        if (ShouldSuppressAutoSplash(ev, inputs.simTime))
        {
            continue;
        }
        pendingAutoSplashEvents.push_back(ev);
        RecordRecentSplashSpot(ev.position, inputs.simTime, false, ev.sizeScale);
    }

    EnqueueHostAutoSplashes(
        hostSplashMutex, pendingAutoSplashEvents, pendingHostAutoSplashes, MAX_HOST_AUTO_SPLASHES);

    PackGpuWaveImpulses(mergedImpulsesScratch, outImpulses);
}

void RhiLiquidWavePass::DispatchWaveSimulation(nvrhi::ICommandList *pCommandList,
                                                 uint32_t slot,
                                                 bool hasPoolsOrImpulses)
{
    if (!hasPoolsOrImpulses)
    {
        ResetGpuImpulseCounter(pCommandList, gpuImpulseCounterBuffer.Get());
        return;
    }

    {
        nvrhi::ComputeState cs;
        cs.pipeline = allocPipeline;
        cs.addBindingSet(allocSets[slot]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch(1u, 1u, 1u);
    }

    const uint32_t readIdx = pingPongIndex;
    const uint32_t writeIdx = 1u - readIdx;
    {
        nvrhi::ComputeState cs;
        cs.pipeline = simPipeline;
        cs.addBindingSet(simSets[slot][readIdx]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch(8u, 8u, MAX_TILES);
    }

    pingPongIndex = writeIdx;
    {
        nvrhi::ComputeState cs;
        cs.pipeline = mipGenPipeline;
        cs.addBindingSet(mipGenSets[pingPongIndex]);
        pCommandList->setComputeState(cs);
        pCommandList->dispatch(4u, 4u, MAX_TILES);
    }

    pCommandList->setTextureState(waveAtlas[pingPongIndex], nvrhi::AllSubresources,
                                  nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(countersBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(hashTableBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->setBufferState(tileMetaBuffer, nvrhi::ResourceStates::NonPixelShaderResource);
    pCommandList->commitBarriers();

    ResetGpuImpulseCounter(pCommandList, gpuImpulseCounterBuffer.Get());
}

void RhiLiquidWavePass::DispatchVertexDisplacement(nvrhi::ICommandList *pCommandList,
                                                     uint32_t slot,
                                                     const UpdateInputs &inputs,
                                                     const AllocSimParams &ap)
{
    if (uploadedRestVertexCount == 0u || inputs.pStaticVertexDataBuffer == nullptr ||
        !EnsureDisplaceSet(slot, pingPongIndex, inputs.pStaticVertexDataBuffer))
    {
        return;
    }

    DisplaceParams dp = {};
    dp.worldUpAndRing[0] = ap.worldUpAndScalar[0];
    dp.worldUpAndRing[1] = ap.worldUpAndScalar[1];
    dp.worldUpAndRing[2] = ap.worldUpAndScalar[2];
    const uint32_t activeRing = inputs.activeRing % 3u;
    std::memcpy(&dp.worldUpAndRing[3], &activeRing, sizeof(uint32_t));
    dp.axisXAndRestCount[0] = ap.axisXAndTime[0];
    dp.axisXAndRestCount[1] = ap.axisXAndTime[1];
    dp.axisXAndRestCount[2] = ap.axisXAndTime[2];
    std::memcpy(&dp.axisXAndRestCount[3], &uploadedRestVertexCount, sizeof(uint32_t));
    dp.axisYAndTime[0] = ap.axisYAndCpuCount[0];
    dp.axisYAndTime[1] = ap.axisYAndCpuCount[1];
    dp.axisYAndTime[2] = ap.axisYAndCpuCount[2];
    dp.axisYAndTime[3] = inputs.simTime;
    rhi::writeBuffer(pCommandList, displaceParamsBuffers[slot], &dp, sizeof(dp));

    nvrhi::ComputeState cs;
    cs.pipeline = displacePipeline;
    cs.addBindingSet(displaceSets[slot][pingPongIndex]);
    pCommandList->setComputeState(cs);
    pCommandList->dispatch((uploadedRestVertexCount + 63u) / 64u, 1u, 1u);
}

bool RhiLiquidWavePass::EnsureReadyForUpdate(nvrhi::ICommandList *pCommandList,
                                             const UpdateInputs &inputs)
{
    if (fullResourcesAllocated)
    {
        return true;
    }
    const bool hasPools = (inputs.pWaveBuild != nullptr && !inputs.pWaveBuild->pools.empty());
    if (!hasPools)
    {
        if (placeholderNeedGpuInit)
        {
            RecordPlaceholderInit(pCommandList);
        }
        updatedLastFrame = false;
        return false;
    }
    if (!EnsureFullResourcesAllocated())
    {
        updatedLastFrame = false;
        return false;
    }
    return true;
}

bool RhiLiquidWavePass::PrepareWaveImpulsesForUpdate(nvrhi::ICommandList *pCommandList,
                                                     const UpdateInputs &inputs,
                                                     bool clearedOrRebuilt,
                                                     uint32_t &outCpuImpulseCount)
{
    BuildGpuImpulseList(inputs, inputs.pWaveBuild, gpuImpulsesScratch);
    outCpuImpulseCount = static_cast<uint32_t>(gpuImpulsesScratch.size());
    if (clearedOrRebuilt || outCpuImpulseCount > 0u || inputs.hasActiveGpuParticleImpulses)
    {
        activeWaveFramesRemaining = kActiveWaveFramesOnImpulse;
    }
    if (activeWaveFramesRemaining == 0u)
    {
        updatedLastFrame = false;
        return false;
    }
    if (!gpuImpulsesScratch.empty())
    {
        rhi::writeBuffer(pCommandList, cpuImpulseBuffers[inputs.frameIndex],
                         gpuImpulsesScratch.data(), gpuImpulsesScratch.size() * sizeof(ShLiquidWaveImpulse));
    }
    return true;
}

RhiLiquidWavePass::AllocSimParams RhiLiquidWavePass::BuildWaveAllocSimParams(
    const UpdateInputs &inputs,
    uint32_t cpuImpulseCount)
{
    const float *upSrc = (inputs.pWaveBuild != nullptr) ? inputs.pWaveBuild->sceneUp : inputs.sceneUp;
    float up[3] = {};
    NormalizeWaveUp(upSrc, up);

    float axisX[3] = {};
    float axisY[3] = {};
    BuildLiquidWaveBasis(up, axisX, axisY);

    if (inputs.dt > 0.0f || cpuImpulseCount > 0u || simStepSeq == 0u)
    {
        simStepSeq++;
    }
    const float simDt = (inputs.dt > 0.0f) ? std::clamp(inputs.dt, 0.001f, 0.020f) : 0.0f;

    AllocSimParams ap = {};
    ap.worldUpAndScalar[0] = up[0];
    ap.worldUpAndScalar[1] = up[1];
    ap.worldUpAndScalar[2] = up[2];
    ap.worldUpAndScalar[3] = simDt;
    ap.axisXAndTime[0] = axisX[0];
    ap.axisXAndTime[1] = axisX[1];
    ap.axisXAndTime[2] = axisX[2];
    ap.axisXAndTime[3] = inputs.simTime;
    ap.axisYAndCpuCount[0] = axisY[0];
    ap.axisYAndCpuCount[1] = axisY[1];
    ap.axisYAndCpuCount[2] = axisY[2];
    std::memcpy(&ap.axisYAndCpuCount[3], &cpuImpulseCount, sizeof(uint32_t));
    ap.stepAndLimits[0] = simStepSeq;
    ap.stepAndLimits[1] = MAX_GPU_IMPULSES;
    return ap;
}

void RhiLiquidWavePass::DispatchWaveStep(nvrhi::ICommandList *pCommandList,
                                         const UpdateInputs &inputs,
                                         uint32_t cpuImpulseCount)
{
    const uint32_t slot = inputs.frameIndex;
    const AllocSimParams ap = BuildWaveAllocSimParams(inputs, cpuImpulseCount);
    rhi::writeBuffer(pCommandList, allocParamsBuffers[slot], &ap, sizeof(ap));
    rhi::writeBuffer(pCommandList, simParamsBuffers[slot], &ap, sizeof(ap));

    const bool hasPoolsOrImpulses =
        HasActiveWaveWork(inputs.pWaveBuild, uploadedRestVertexCount, cpuImpulseCount);
    DispatchWaveSimulation(pCommandList, slot, hasPoolsOrImpulses);
    DispatchVertexDisplacement(pCommandList, slot, inputs, ap);
    updatedLastFrame = hasPoolsOrImpulses || (uploadedRestVertexCount > 0u && inputs.pStaticVertexDataBuffer != nullptr);
    if (inputs.dt > 0.0f && cpuImpulseCount == 0u && !inputs.hasActiveGpuParticleImpulses &&
        activeWaveFramesRemaining > 0u)
    {
        activeWaveFramesRemaining--;
    }
}

void RhiLiquidWavePass::Update(nvrhi::ICommandList *pCommandList, const UpdateInputs &inputs)
{
    if (!created || pCommandList == nullptr || inputs.frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    if (!EnsureReadyForUpdate(pCommandList, inputs))
    {
        return;
    }

    const bool needClear = needGpuInit || pendingClear;
    const bool clearedOrRebuilt = needClear ||
                                  (inputs.staticGeneration != lastUploadedStaticGeneration);
    if (needClear)
    {
        RecordClearState(pCommandList);
    }
    if (!UploadStaticMeshDataIfChanged(pCommandList, inputs.staticGeneration, inputs.pWaveBuild))
    {
        updatedLastFrame = false;
        return;
    }

    uint32_t cpuImpulseCount = 0u;
    if (!PrepareWaveImpulsesForUpdate(pCommandList, inputs, clearedOrRebuilt, cpuImpulseCount))
    {
        return;
    }

    DispatchWaveStep(pCommandList, inputs, cpuImpulseCount);
}

void RhiLiquidWavePass::ReleaseTargets()
{
    if (device != nullptr)
    {
        device->waitForIdle();
    }

    for (uint32_t s = 0u; s < MAX_FRAMES_IN_FLIGHT; s++)
    {
        allocSets[s] = nullptr;
        simSets[s][0] = nullptr;
        simSets[s][1] = nullptr;
        displaceSets[s][0] = nullptr;
        displaceSets[s][1] = nullptr;
        displaceVertexRef[s][0] = nullptr;
        displaceVertexRef[s][1] = nullptr;
        displaceRestRef[s][0] = nullptr;
        displaceRestRef[s][1] = nullptr;
        displaceTransformRef[s][0] = nullptr;
        displaceTransformRef[s][1] = nullptr;
        allocParamsBuffers[s] = nullptr;
        simParamsBuffers[s] = nullptr;
        displaceParamsBuffers[s] = nullptr;
        cpuImpulseBuffers[s] = nullptr;
    }

    mipGenSets[0] = nullptr;
    mipGenSets[1] = nullptr;

    allocPipeline = nullptr;
    simPipeline = nullptr;
    mipGenPipeline = nullptr;
    displacePipeline = nullptr;

    allocLayout = nullptr;
    simLayout = nullptr;
    mipGenLayout = nullptr;
    displaceLayout = nullptr;

    allocShader = nullptr;
    simShader = nullptr;
    mipGenShader = nullptr;
    displaceShader = nullptr;

    waveAtlas[0] = nullptr;
    waveAtlas[1] = nullptr;
    waveSampler = nullptr;
    countersBuffer = nullptr;
    hashTableBuffer = nullptr;
    tileMetaBuffer = nullptr;
    gpuImpulseCounterBuffer = nullptr;
    gpuImpulseBuffer = nullptr;
    restVertexBuffer = nullptr;
    transformBuffer = nullptr;
    fallbackRestVertexBuffer = nullptr;
    fallbackTransformBuffer = nullptr;

    uploadedRestVertexCount = 0u;
    lastUploadedStaticGeneration = 0u;
    activeWaveFramesRemaining = 0u;
    updatedLastFrame = false;
    fullResourcesAllocated = false;
    placeholderNeedGpuInit = true;
    needGpuInit = true;
    pendingClear = false;
    pingPongIndex = 0u;
    simStepSeq = 0u;
    cameraState = {};
    ResetSplashDedupState();
    created = false;
}

} // namespace qray
