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

#ifdef QR_USE_SURFACE_XLIB
#include <X11/Xlib.h>
#ifdef None
#undef None
#endif
#ifdef Status
#undef Status
#endif
#ifdef Bool
#undef Bool
#endif
#ifdef Success
#undef Success
#endif
#ifdef Always
#undef Always
#endif
#ifdef Complex
#undef Complex
#endif
#ifdef TileShape
#undef TileShape
#endif
#endif

#include "VulkanDevice.h"

#include <algorithm>
#include <cstdlib>
#include <cstring>
#include <stdexcept>
#include <string_view>

#include "QrException.h"
#include "Const.h"
#include "GpuContextInternal.h"
#include "Generated/ShaderCommonC.h"
#include "LibraryConfig.h"
#include "MlDeviceFeatures.h"
#include "SamplerFilterPolicy.h"
#include "SwapchainPolicy.h"
#include "RHI/NvrhiContext.h"
#include "RHI/NvrhiFrameSkeleton.h"
#include "RHI/NvrhiRequirements.h"
#include "RHI/RhiAccelStructs.h"
#include "RHI/RhiBloomPass.h"
#include "RHI/RhiDecalPass.h"
#include "RHI/RhiDistortionPass.h"
#include "RHI/RhiFsrPass.h"
#include "RHI/RhiMotionBlurPass.h"
#include "RHI/RhiPostEffectPass.h"
#include "RHI/RhiProceduralSkyPass.h"
#include "RHI/RhiCloudsPass.h"
#include "RHI/RhiRasterOverlayPass.h"
#include "RHI/RhiRasterSkyPass.h"
#include "RHI/RhiRtComposePass.h"
#include "RHI/RhiPipeline.h"
#include "RHI/RhiRtDirectPass.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiLiquidWavePass.h"
#include "RHI/RhiLightShaftVolumePass.h"
#include "RHI/RhiVolumetricSmokePass.h"
#include "RHI/RhiRtGodRaysPass.h"
#include "RHI/RhiRtIndirectPass.h"
#include "RHI/RhiIdTech8GiPass.h"
#include "RHI/RhiWaterCausticsPass.h"
#include "RHI/RhiWaterMurkPass.h"
#include "RHI/RhiRtPrimaryPass.h"
#include "RHI/RhiRtReflRefrPass.h"
#include "RHI/RhiShadowMapPass.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiSkyPass.h"
#include "RHI/RhiTextureSource.h"
#include "RHI/RhiTextureTable.h"
#include "RHI/RhiUiPass.h"

using namespace qray;

namespace
{

uint32_t QueryMaxSupportedAnisotropy(const PhysicalDevice &physDevice)
{
    const float raw = physDevice.GetProperties().limits.maxSamplerAnisotropy;
    return raw >= 1.0f ? static_cast<uint32_t>(raw) : 1u;
}

QrSmokeRenderMode ResolveDefaultSmokeRenderMode()
{
    if (const char *envSmokeMode = std::getenv("QRAY_SMOKE_MODE"))
    {
        const std::string_view modeView(envSmokeMode);
        if (modeView == "legacy" || modeView == "0")
        {
            return QR_SMOKE_RENDER_MODE_LEGACY;
        }
        if (modeView == "volumetric" || modeView == "1")
        {
            return QR_SMOKE_RENDER_MODE_VOLUMETRIC;
        }
    }
    return QR_SMOKE_RENDER_MODE_VOLUMETRIC;
}

struct RhiSkyInitContext
{
    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    const char *shaderFolderPath = nullptr;
};

template <typename PrintFn>
void InitRhiSkyPasses(const RhiSkyInitContext &initCtx,
                      std::shared_ptr<RhiCloudsPass> &cloudsPass,
                      std::shared_ptr<RhiProceduralSkyPass> &proceduralSkyPass,
                      std::shared_ptr<RhiRasterSkyPass> &rasterSkyPass,
                      const PrintFn &print)
{
    cloudsPass = std::make_shared<RhiCloudsPass>();
    if (!cloudsPass->Create(initCtx.device, initCtx.frameContext, initCtx.shaderFolderPath, print))
    {
        cloudsPass.reset();
        print("Warning: RHI: the cloud layer pass is unavailable");
    }

    proceduralSkyPass = std::make_shared<RhiProceduralSkyPass>();
    if (!proceduralSkyPass->Create(initCtx.device, initCtx.frameContext, initCtx.shaderFolderPath,
                                     nullptr, nullptr, print))
    {
        proceduralSkyPass.reset();
        print("Warning: RHI: the procedural sky pass is unavailable, the RT passes keep the placeholder cubemaps");
        return;
    }

    rasterSkyPass = std::make_shared<RhiRasterSkyPass>();
    if (!rasterSkyPass->Create(initCtx.device, initCtx.textureTable, initCtx.shaderFolderPath,
                               nullptr, print))
    {
        rasterSkyPass.reset();
        print("Warning: RHI: the raster sky pass is unavailable, the raster sky cube is not written");
    }
    else
    {
        std::weak_ptr<RhiProceduralSkyPass> weakProcSky = proceduralSkyPass;
        rasterSkyPass->SetVisibleCubeProvider([weakProcSky]() -> nvrhi::ITexture * {
            if (auto procSky = weakProcSky.lock())
            {
                if (procSky->EnsureGpuResourcesAllocated())
                {
                    return procSky->GetCubemapTexture();
                }
            }
            return nullptr;
        });
    }
}

}

void VulkanDevice::InitVolumetricSmokePass(
    const QrInstanceCreateInfo *info, nvrhi::ITexture *blueNoiseTexture)
{
    rhiVolumetricSmokePass = std::make_shared<RhiVolumetricSmokePass>();
    RhiVolumetricSmokePass::CreateInfo smokeInfo;
    smokeInfo.device = nvrhi->GetDevice();
    smokeInfo.frameContext = rhiFrameContext.get();
    smokeInfo.textureTable = rhiTextureTable.get();
    smokeInfo.lightLayout = rhiRtDirectPass->GetLightLayout(rhi::LightSetConsumer::VolumetricSmoke);
    smokeInfo.shaderFolderPath = info->pShaderFolderPath;
    smokeInfo.print = [this](const char *pMessage) { Print(pMessage); };
    if (!rhiVolumetricSmokePass->Create(smokeInfo))
    {
        rhiVolumetricSmokePass.reset();
        Print("Warning: RHI: volumetric smoke pass unavailable, using legacy fallback");
        return;
    }
    (void)blueNoiseTexture;
}

void VulkanDevice::ConnectVolumetricSmokeEnvironment()
{
    if (rhiVolumetricSmokePass != nullptr &&
        rhiProceduralSkyPass != nullptr &&
        rhiProceduralSkyPass->IsCreated())
    {
        rhiVolumetricSmokePass->SetEnvironmentCubemap(
            rhiProceduralSkyPass->GetEnvironmentTexture(),
            rhiProceduralSkyPass->GetCubemapSampler());
    }
}

void VulkanDevice::WireSurfaceStainPassToRtPasses()
{
    if (rhiSurfaceStainPass == nullptr || !rhiSurfaceStainPass->IsCreated())
    {
        return;
    }

    nvrhi::IBuffer *pCounters = rhiSurfaceStainPass->GetCountersBuffer();
    nvrhi::IBuffer *pHash = rhiSurfaceStainPass->GetHashTableBuffer();
    nvrhi::ITexture *pAlbedo = rhiSurfaceStainPass->GetAlbedoTexture();
    nvrhi::ITexture *pSurface = rhiSurfaceStainPass->GetSurfaceTexture();
    nvrhi::ISampler *pSampler = rhiSurfaceStainPass->GetSampler();
    nvrhi::IBuffer *pWaterWet = rhiSurfaceStainPass->GetWaterWetVolumesBuffer();
    nvrhi::IBuffer *pTracedDecals = rhiSurfaceStainPass->GetTracedDecalsBuffer();
    if (rhiRtPrimaryPass != nullptr)
    {
        rhiRtPrimaryPass->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
    }
    if (rhiRtIndirectPass != nullptr)
    {
        rhiRtIndirectPass->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
    }
    if (rhiRtReflRefrPass != nullptr)
    {
        rhiRtReflRefrPass->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
    }
}

void VulkanDevice::WireLiquidWavePassToRtPasses()
{
    if (rhiLiquidWavePass == nullptr || !rhiLiquidWavePass->IsCreated())
    {
        return;
    }

    nvrhi::IBuffer *pCounters = rhiLiquidWavePass->GetCountersBuffer();
    nvrhi::IBuffer *pHash = rhiLiquidWavePass->GetHashTableBuffer();
    nvrhi::IBuffer *pTileMeta = rhiLiquidWavePass->GetTileMetaBuffer();
    nvrhi::ITexture *pAtlas0 = rhiLiquidWavePass->GetAtlasTexture(0u);
    nvrhi::ITexture *pAtlas1 = rhiLiquidWavePass->GetAtlasTexture(1u);
    nvrhi::ISampler *pSampler = rhiLiquidWavePass->GetSampler();
    if (rhiRtPrimaryPass != nullptr)
    {
        rhiRtPrimaryPass->SetLiquidWaves(pCounters, pHash, pTileMeta, pAtlas0, pAtlas1, pSampler);
    }
    if (rhiRtReflRefrPass != nullptr)
    {
        rhiRtReflRefrPass->SetLiquidWaves(pCounters, pHash, pTileMeta, pAtlas0, pAtlas1, pSampler);
    }
}

void VulkanDevice::InitOverlayLayoutsAndGpuParticles(const QrInstanceCreateInfo *info)
{
    if (rhiRasterOverlayPass != nullptr && rhiRtPrimaryPass != nullptr)
    {
        rhiRasterOverlayPass->SetRayStatsLayout(rhiRtPrimaryPass->GetRayStatsLayout());
    }

    if (rhiRasterOverlayPass != nullptr && rhiRtDirectPass != nullptr)
    {
        rhiRasterOverlayPass->SetSmokeLightLayout(
            rhiRtDirectPass->GetLightLayout(rhi::LightSetConsumer::RasterOverlay));
    }

    rhiGpuParticlePass = std::make_shared<RhiGpuParticlePass>();
    RhiGpuParticlePass::CreateInfo particleCreateInfo = {};
    particleCreateInfo.pDevice = nvrhi->GetDevice();
    particleCreateInfo.pFrameContext = rhiFrameContext.get();
    particleCreateInfo.pTextureTable = rhiTextureTable.get();
    particleCreateInfo.pShaderFolderPath = info->pShaderFolderPath;
    particleCreateInfo.maxParticles = maxGpuParticleCount;
    particleCreateInfo.pfnPrint = [this](const char *pMessage) { Print(pMessage); };
    if (!rhiGpuParticlePass->Create(particleCreateInfo))
    {
        rhiGpuParticlePass.reset();
        Print("Warning: RHI: the GPU particle pass is unavailable, GPU particle effects are skipped");
    }
    else if (rhiRtDirectPass != nullptr && rhiRtPrimaryPass != nullptr)
    {
        rhiGpuParticlePass->SetBorrowedLayouts(
            rhiRtDirectPass->GetLightLayout(rhi::LightSetConsumer::GpuParticles),
            rhiRtPrimaryPass->GetRayStatsLayout());
    }

    rhiSurfaceStainPass = std::make_shared<RhiSurfaceStainPass>();
    RhiSurfaceStainPass::CreateInfo stainCreateInfo = {};
    stainCreateInfo.pDevice = nvrhi->GetDevice();
    stainCreateInfo.pFrameContext = rhiFrameContext.get();
    stainCreateInfo.pShaderFolderPath = info->pShaderFolderPath;
    stainCreateInfo.pfnPrint = [this](const char *pMessage) { Print(pMessage); };
    if (!rhiSurfaceStainPass->Create(stainCreateInfo))
    {
        rhiSurfaceStainPass.reset();
        Print("Warning: RHI: the surface stain pass is unavailable, persistent surface stains are skipped");
    }

    rhiLiquidWavePass = std::make_shared<RhiLiquidWavePass>();
    RhiLiquidWavePass::CreateInfo waveCreateInfo = {};
    waveCreateInfo.pDevice = nvrhi->GetDevice();
    waveCreateInfo.pFrameContext = rhiFrameContext.get();
    waveCreateInfo.pShaderFolderPath = info->pShaderFolderPath;
    waveCreateInfo.pfnPrint = [this](const char *pMessage) { Print(pMessage); };
    if (!rhiLiquidWavePass->Create(waveCreateInfo))
    {
        rhiLiquidWavePass.reset();
        Print("Warning: RHI: the liquid wave pass is unavailable, volumetric liquid waves are skipped");
    }
}

void VulkanDevice::InitGodRaysAndLightShaftPasses(const QrInstanceCreateInfo *info)
{
    rhiRtGodRaysPass = std::make_shared<RhiRtGodRaysPass>();
    if (!rhiRtGodRaysPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                  info->pShaderFolderPath,
                                  [this](const char *pMessage) { Print(pMessage); }))
    {
        rhiRtGodRaysPass.reset();
        Print("Warning: RHI: the god-rays pass is unavailable, the frame is drawn without shafts");
        return;
    }

    if (rhiShadowMapPass != nullptr && rhiShadowMapPass->IsCreated())
    {
        rhiRtGodRaysPass->SetShadowMap(rhiShadowMapPass->GetTexture(),
                                       rhiShadowMapPass->GetSampler());
    }

    rhiLightShaftVolumePass = std::make_shared<RhiLightShaftVolumePass>();
    if (!rhiLightShaftVolumePass->Create(
            nvrhi->GetDevice(), rhiFrameContext.get(), rhiTextureTable.get(),
            rhiRtDirectPass != nullptr
                ? rhiRtDirectPass->GetLightLayout(rhi::LightSetConsumer::LightShaftVolume)
                : nullptr,
            info->pShaderFolderPath,
            [this](const char *pMessage) { Print(pMessage); }))
    {
        rhiLightShaftVolumePass.reset();
        Print("Warning: RHI: the light-shaft volume pass is unavailable, the frame is drawn without light shafts");
    }
}

void VulkanDevice::InitIdTech8GiAndComposePasses(const QrInstanceCreateInfo *info)
{
    if (rhiRtDirectPass != nullptr && rhiRtIndirectPass != nullptr)
    {
        rhiRtDirectPass->SetCubemapSource(rhiRtIndirectPass.get());
    }

    if (rhiRtIndirectPass != nullptr && rhiRtDirectPass != nullptr &&
        rhiRtPrimaryPass != nullptr && rhiTextureTable != nullptr)
    {
        rhiIdTech8GiPass = std::make_shared<RhiIdTech8GiPass>();
        RhiIdTech8GiPass::CreateDesc giDesc;
        giDesc.device = nvrhi->GetDevice();
        giDesc.frameContext = rhiFrameContext.get();
        giDesc.textureTable = rhiTextureTable.get();
        giDesc.primaryPass = rhiRtPrimaryPass.get();
        giDesc.directPass = rhiRtDirectPass.get();
        giDesc.indirectPass = rhiRtIndirectPass.get();
        giDesc.shaderFolderPath = info->pShaderFolderPath;
        giDesc.print = [this](const char *pMessage) { Print(pMessage); };
        if (!rhiIdTech8GiPass->Create(giDesc))
        {
            rhiIdTech8GiPass.reset();
            Print("Warning: RHI: the idTech8 GI pass is unavailable");
        }
    }

    if (rhiRtDirectPass != nullptr && rhiRtPrimaryPass != nullptr && rhiTextureTable != nullptr)
    {
        rhiWaterCausticsPass = std::make_shared<RhiWaterCausticsPass>();
        RhiWaterCausticsPass::CreateDesc causticsDesc;
        causticsDesc.device = nvrhi->GetDevice();
        causticsDesc.frameContext = rhiFrameContext.get();
        causticsDesc.textureTable = rhiTextureTable.get();
        causticsDesc.primaryPass = rhiRtPrimaryPass.get();
        causticsDesc.directPass = rhiRtDirectPass.get();
        causticsDesc.shaderFolderPath = info->pShaderFolderPath;
        causticsDesc.print = [this](const char *pMessage) { Print(pMessage); };
        if (!rhiWaterCausticsPass->Create(causticsDesc))
        {
            rhiWaterCausticsPass.reset();
            Print("Warning: RHI: the water caustics pass is unavailable");
        }

        rhiWaterMurkPass = std::make_shared<RhiWaterMurkPass>();
        RhiWaterMurkPass::CreateDesc murkDesc;
        murkDesc.device = nvrhi->GetDevice();
        murkDesc.frameContext = rhiFrameContext.get();
        murkDesc.textureTable = rhiTextureTable.get();
        murkDesc.primaryPass = rhiRtPrimaryPass.get();
        murkDesc.directPass = rhiRtDirectPass.get();
        murkDesc.shaderFolderPath = info->pShaderFolderPath;
        murkDesc.print = [this](const char *pMessage) { Print(pMessage); };
        if (!rhiWaterMurkPass->Create(murkDesc))
        {
            rhiWaterMurkPass.reset();
            Print("Warning: RHI: the water murk pass is unavailable");
        }
    }

    rhiRtComposePass = std::make_shared<RhiRtComposePass>();
    rhiRtComposePass->SetIdTech8GiPass(rhiIdTech8GiPass.get());
    rhiRtComposePass->SetWaterCausticsPass(rhiWaterCausticsPass.get());
    if (!rhiRtComposePass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                  tonemapping.get(),
                                  info->pShaderFolderPath,
                                  [this](const char *pMessage) { Print(pMessage); }))
    {
        rhiRtComposePass.reset();
        Print("Warning: RHI: the compose pass is unavailable, the diagnostic present is kept");
    }
}

void VulkanDevice::InitOpticalAndPostPasses(const QrInstanceCreateInfo *info)
{
    const auto printFn = [this](const char *pMessage) { Print(pMessage); };

    rhiBloomPass = std::make_shared<RhiBloomPass>();
    if (!rhiBloomPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                              tonemapping.get(), info->pShaderFolderPath, printFn))
    {
        rhiBloomPass.reset();
        Print("Warning: RHI: the bloom pass is unavailable, the frame is drawn without bloom");
    }

    rhiDistortionPass = std::make_shared<RhiDistortionPass>();
    if (!rhiDistortionPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                   info->pShaderFolderPath, printFn))
    {
        rhiDistortionPass.reset();
        Print("Warning: RHI: the distortion pass is unavailable, the frame is drawn without distortion");
    }

    rhiMotionBlurPass = std::make_shared<RhiMotionBlurPass>();
    if (!rhiMotionBlurPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                   info->pShaderFolderPath, printFn))
    {
        rhiMotionBlurPass.reset();
        Print("Warning: RHI: the motion blur pass is unavailable, the frame is drawn without motion blur");
    }

    if (rhiRtComposePass != nullptr)
    {
        rhiRtComposePass->SetBloomPass(rhiBloomPass.get());
        rhiRtComposePass->SetDistortionPass(rhiDistortionPass.get());
    }
}

void VulkanDevice::WireOpticalPassesToSkeleton()
{
    nvrhiFrameSkeleton->SetLightShaftVolumePass(rhiLightShaftVolumePass.get());
    nvrhiFrameSkeleton->SetDistortionPass(rhiDistortionPass.get());
    nvrhiFrameSkeleton->SetMotionBlurPass(rhiMotionBlurPass.get());
}

void VulkanDevice::InitUpscalersAndFrameGeneration(const QrInstanceCreateInfo *info)
{
    amdFsr = std::make_shared<FidelityFX::FSR>(device, physDevice->Get(), userPrint.get());
    amdFrameGeneration = std::make_shared<FidelityFX::FrameGeneration>(
        device, physDevice->Get(), queues, userPrint.get());
    swapchain->SetFrameGeneration(amdFrameGeneration);
    nvDlss = std::make_shared<DLSS>(
        instance, device, physDevice->Get(), info->pAppGUID, libconfig.dlssValidation);
}

VulkanDevice::VulkanDevice( const QrInstanceCreateInfo* info,
                            const QrayGpuRequirements* pGpuRequirements )
    : instance( VK_NULL_HANDLE )
    , device( VK_NULL_HANDLE )
    , surface( VK_NULL_HANDLE )
    , currentFrameState()
    , frameId( 1 )
    , waitForOutOfFrameFence{}
    , libconfig( LibraryConfig::Read( info->pConfigPath ) )
    , debugMessenger( VK_NULL_HANDLE )
    , userPrint{ std::make_unique< UserPrint >( info->pfnPrint, info->pUserPrintData ) }
    , userFileLoad{ std::make_shared< UserFileLoad >(
          info->pfnOpenFile, info->pfnCloseFile, info->pUserLoadFileData ) }
    , rayCullBackFacingTriangles( info->rayCullBackFacingTriangles )
    , allowGeometryWithSkyFlag( info->allowGeometryWithSkyFlag )
    , rasterizedVertexColorGamma( info->rasterizedVertexColorGamma != 0 )
    , smokeRenderMode( ResolveDefaultSmokeRenderMode() )
    , previousFrameTime( -1.0 / 60.0 )
    , currentFrameTime( 0 )
{
    try
    {
    ValidateCreateInfo( info );
    maxGpuParticleCount = info->maxGpuParticleCount;
    const QrayGpuRequirements defaultGpuRequirements = {};
    gpuRequirements = pGpuRequirements != nullptr ? *pGpuRequirements : defaultGpuRequirements;
    gpuRequirementsProvided = pGpuRequirements != nullptr;
    const QrResult gpuRequirementsResult =
        gpu::ValidateRequirements(gpuRequirementsProvided ? &gpuRequirements : nullptr, nullptr);
    if (gpuRequirementsResult != QR_SUCCESS)
        throw QrException(gpuRequirementsResult, "Invalid host GPU requirements");

    rhi::setShaderFileLoader( userFileLoad );

    CreateInstance( *info, gpuRequirements );

    surface = GetSurfaceFromUser( instance, *info );

#ifdef QR_USE_SURFACE_WIN32
    win32Hwnd = info->pWin32SurfaceInfo != nullptr ? info->pWin32SurfaceInfo->hwnd : nullptr;
#endif

    physDevice = std::make_shared< PhysicalDevice >( instance, surface,
        gpuRequirementsProvided ? &gpuRequirements : nullptr );
    queues     = std::make_shared< Queues >( physDevice->Get(), surface,
        gpuRequirementsProvided ? &gpuRequirements : nullptr );

    CreateDevice( gpuRequirements );

    CreateSyncPrimitives();

    queues->SetDevice( device );

    CreateNvrhiDevice( gpuRequirements );

    {
        const uint32_t maxTextureCount =
            std::clamp(info->maxTextureCount, TEXTURE_COUNT_MIN, TEXTURE_COUNT_MAX);

        rhiFrameContext = std::make_shared<rhi::RhiFrameContext>();

        if (!rhiFrameContext->Create(nvrhi->GetDevice(), MAX_FRAMES_IN_FLIGHT))
        {
            rhiFrameContext.reset();
            Print("Warning: RHI: failed to create the frame context, the RHI renderer is unavailable");
        }
        else
        {
            rhiFrameContext->SetComputeTimestampsSupported(queues->GetComputeTimestampValidBits() > 0u);
            rhiTextureTable = std::make_shared<rhi::RhiTextureTable>();

            if (!rhiTextureTable->Create(nvrhi->GetDevice(), maxTextureCount, rhiFrameContext.get()))
            {
                rhiTextureTable.reset();
                Print("Warning: RHI: failed to create the texture table, the RHI renderer will not see engine textures");
            }
        }
    }

    memAllocator        = std::make_shared<MemoryAllocator>(instance, device, physDevice);
    memAllocator->SetSharedQueueFamilies(queues->GetIndexGraphics(), queues->GetIndexCompute());

    cmdManager          = std::make_shared<CommandBufferManager>(device, queues);

    uniform             = std::make_shared<GlobalUniform>(device, memAllocator);

    swapchain           = std::make_shared<Swapchain>(device, surface, physDevice->Get(), cmdManager, presentWait2Enabled,
                                                       swapchainMaintenance1Enabled, fullScreenExclusiveSupported, win32Hwnd,
                                                       acquireFullScreenExclusiveMode, releaseFullScreenExclusiveMode);
    swapchain->SetPrintFunction([this](const char *message) { Print(message); });
    swapchain->SetHdrMetadataFunction(setHdrMetadata);

    const uint32_t maxSupportedAnisotropy = QueryMaxSupportedAnisotropy(*physDevice);
    worldSamplerManager     = std::make_shared<SamplerManager>(device, kDefaultWorldAnisotropy,
                                                               info->textureSamplerForceMinificationFilterLinear,
                                                               rhiTextureTable.get(), maxSupportedAnisotropy);
    genericSamplerManager   = std::make_shared<SamplerManager>(device, 1u, info->textureSamplerForceMinificationFilterLinear,
                                                               nullptr, 1u);

    framebuffers        = std::make_shared<Framebuffers>(
        device,
        memAllocator,
        cmdManager,
        *info );

    blueNoise           = std::make_shared<BlueNoise>(
        device,
        info->pBlueNoiseFilePath,
        memAllocator,
        cmdManager,
        userFileLoad);

    textureManager      = std::make_shared<TextureManager>(
        device,
        memAllocator,
        worldSamplerManager,
        cmdManager,
        userFileLoad,
        *info,
        libconfig);

    textureManager->SetRhiTextureTable(rhiTextureTable.get());

    cubemapManager      = std::make_shared<CubemapManager>(
        device,
        memAllocator,
        genericSamplerManager,
        cmdManager,
        userFileLoad,
        *info,
        libconfig);

    shaderManager       = std::make_shared<ShaderManager>(
        device,
        info->pShaderFolderPath,
        userFileLoad);

    scene               = std::make_shared<Scene>(
        device,
        physDevice,
        memAllocator,
        cmdManager,
        textureManager,
        uniform,
        shaderManager);

    tonemapping         = std::make_shared<Tonemapping>(
        device,
        framebuffers,
        shaderManager,
        uniform,
        memAllocator);

    rasterizedDataCollector   = std::make_shared<RasterizedDataCollector>(
        device,
        memAllocator,
        textureManager,
        info->rasterizedMaxVertexCount,
        info->rasterizedMaxIndexCount);

    decalManager        = std::make_shared<DecalManager>(
        device,
        memAllocator,
        shaderManager,
        uniform,
        framebuffers,
        textureManager);

    portalList          = std::make_shared<PortalList>(
        device,
        memAllocator);

    rayStats            = std::make_shared<RayStats>(device, memAllocator);

    InitUpscalersAndFrameGeneration(info);

    shaderManager->Subscribe(decalManager);
    shaderManager->Subscribe(tonemapping);
    shaderManager->Subscribe(scene->GetVertexPreprocessing());

    framebuffers->Subscribe(decalManager);
    framebuffers->Subscribe(amdFsr);

    {
        if (nvrhi != nullptr)
        {
            rhiAccelStructs = std::make_shared<rhi::RhiAccelStructs>();
            if (!rhiAccelStructs->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                         scene->GetASManager().get(),
                                         [this](const char *pMessage) { Print(pMessage); }))
            {
                rhiAccelStructs.reset();
                Print("Warning: RHI: the acceleration structures are unavailable, the frame skeleton will be unavailable");
            }

            {
                const RhiSkyInitContext skyInitCtx{
                    nvrhi->GetDevice(),
                    rhiFrameContext.get(),
                    rhiTextureTable.get(),
                    info->pShaderFolderPath,
                };
                InitRhiSkyPasses(skyInitCtx, rhiCloudsPass, rhiProceduralSkyPass, rhiRasterSkyPass,
                                 [this](const char *pMessage) { Print(pMessage); });

                rhiFsrPass = std::make_shared<RhiFsrPass>();
                if (!rhiFsrPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(), amdFsr.get(),
                                        [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiFsrPass.reset();
                    Print("Warning: RHI: the FSR pass is unavailable, the TAAU upscaler is kept");
                }

                rhiPostEffectPass = std::make_shared<RhiPostEffectPass>();
                if (!rhiPostEffectPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                               info->pShaderFolderPath,
                                               info->effectWipeIsUsed != 0,
                                               [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiPostEffectPass.reset();
                    Print("Warning: RHI: the post-effect pass is unavailable, the frame is drawn without the post-upscale effects");
                }

                rhiDecalPass = std::make_shared<RhiDecalPass>();
                if (!rhiDecalPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                          rhiTextureTable.get(), info->pShaderFolderPath,
                                          [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiDecalPass.reset();
                    Print("Warning: RHI: the decal pass is unavailable, decals are skipped");
                }

                rhiRasterOverlayPass = std::make_shared<RhiRasterOverlayPass>();
                if (!rhiRasterOverlayPass->Create(nvrhi->GetDevice(), rhiTextureTable.get(),
                                                  rhiFrameContext.get(), info->pShaderFolderPath,
                                                  [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiRasterOverlayPass.reset();
                    Print("Warning: RHI: the raster overlay pass is unavailable, the frame is drawn without it");
                }
                else
                {
                    rhiRasterOverlayPass->SetCullBackFaces(rayCullBackFacingTriangles);
                }

                rhiRtPrimaryPass = std::make_shared<RhiRtPrimaryPass>();
                if (!rhiRtPrimaryPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                              rhiTextureTable.get(), rayStats.get(), info->pShaderFolderPath,
                                              [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiRtPrimaryPass.reset();
                    Print("Warning: RHI: the primary ray-tracing pass is unavailable, the frame skeleton will be unavailable");
                }

                if (rhiRtPrimaryPass != nullptr)
                {
                    rhiRtDirectPass = std::make_shared<RhiRtDirectPass>();
                    if (!rhiRtDirectPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                                 rhiTextureTable.get(), scene->GetLightManager().get(),
                                                 rhiRtPrimaryPass.get(), info->pShaderFolderPath,
                                                 [this](const char *pMessage) { Print(pMessage); }))
                    {
                        rhiRtDirectPass.reset();
                        Print("Warning: RHI: the direct ray-tracing pass is unavailable, the frame skeleton will be unavailable");
                    }
                }

                InitOverlayLayoutsAndGpuParticles(info);

                rhiShadowMapPass = std::make_shared<RhiShadowMapPass>();
                if (!rhiShadowMapPass->Create(nvrhi->GetDevice(), info->pShaderFolderPath,
                                              [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiShadowMapPass.reset();
                    Print("Warning: RHI: the shadow-map pass is unavailable, the god rays will be skipped");
                }

                if (rhiRtDirectPass != nullptr)
                {
                    const nvrhi::TextureHandle blueNoiseTexture = rhi::wrapEngineTextureArray(
                        nvrhi->GetDevice(),
                        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(blueNoise->GetImage())),
                        static_cast<uint64_t>(reinterpret_cast<uintptr_t>(blueNoise->GetImageView())),
                        static_cast<uint32_t>(blueNoise->GetFormat()),
                        blueNoise->GetExtent().width, blueNoise->GetExtent().height,
                        blueNoise->GetLayerCount(), 1,
                        "RHI blue noise (indirect set 5)");

                    if (blueNoiseTexture == nullptr)
                    {
                        Print("Warning: RHI: failed to wrap the blue-noise texture, the indirect ray-tracing pass is unavailable");
                    }
                    else
                    {
                        rhiRtIndirectPass = std::make_shared<RhiRtIndirectPass>();
                        if (!rhiRtIndirectPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                                       rhiTextureTable.get(), rhiRtPrimaryPass.get(),
                                                       rhiRtDirectPass.get(), info->pShaderFolderPath,
                                                       [this](const char *pMessage) { Print(pMessage); }))
                        {
                            rhiRtIndirectPass.reset();
                            Print("Warning: RHI: the indirect ray-tracing pass is unavailable, the frame skeleton will be unavailable");
                        }
                        else
                        {
                            rhiRtIndirectPass->SetBlueNoiseTexture(blueNoiseTexture);
                            InitGodRaysAndLightShaftPasses(info);
                            if (rhiRtGodRaysPass != nullptr)
                            {
                                rhiRtGodRaysPass->SetBlueNoiseTexture(blueNoiseTexture);
                            }
                            InitVolumetricSmokePass(info, blueNoiseTexture);
                        }
                    }
                }

                if (rhiRtPrimaryPass != nullptr)
                {
                    rhiRtReflRefrPass = std::make_shared<RhiRtReflRefrPass>();
                    if (!rhiRtReflRefrPass->Create(nvrhi->GetDevice(), rhiFrameContext.get(),
                                                   rhiTextureTable.get(), rhiRtPrimaryPass.get(),
                                                   rhiRtDirectPass.get(),
                                                   info->pShaderFolderPath,
                                                   [this](const char *pMessage) { Print(pMessage); }))
                    {
                        rhiRtReflRefrPass.reset();
                        Print("Warning: RHI: the reflect/refract pass is unavailable, the frame is drawn without reflections");
                    }
                }

                if (rhiProceduralSkyPass != nullptr && rhiProceduralSkyPass->IsCreated())
                {
                    std::weak_ptr<RhiProceduralSkyPass> weakSky = rhiProceduralSkyPass;
                    std::weak_ptr<RhiRtPrimaryPass> weakPrimary = rhiRtPrimaryPass;
                    std::weak_ptr<RhiRtIndirectPass> weakIndirect = rhiRtIndirectPass;
                    std::weak_ptr<RhiRtReflRefrPass> weakRefl = rhiRtReflRefrPass;
                    std::weak_ptr<RhiVolumetricSmokePass> weakSmoke = rhiVolumetricSmokePass;
                    rhiProceduralSkyPass->SetOnResourcesAllocated(
                        [weakSky, weakPrimary, weakIndirect, weakRefl, weakSmoke]() {
                            auto sky = weakSky.lock();
                            if (sky == nullptr)
                            {
                                return;
                            }
                            nvrhi::ITexture *cube = sky->GetCubemapTexture();
                            nvrhi::ITexture *env = sky->GetEnvironmentTexture();
                            nvrhi::ISampler *samp = sky->GetCubemapSampler();
                            if (auto p = weakPrimary.lock())
                            {
                                p->SetRenderCubemaps(cube, env, samp);
                            }
                            if (auto p = weakIndirect.lock())
                            {
                                p->SetRenderCubemaps(cube, env, samp);
                            }
                            if (auto p = weakRefl.lock())
                            {
                                p->SetRenderCubemaps(cube, env, samp);
                            }
                            if (auto p = weakSmoke.lock())
                            {
                                p->SetEnvironmentCubemap(env, samp);
                            }
                        });
                }

                WireSurfaceStainPassToRtPasses();
                if (rhiSurfaceStainPass != nullptr && rhiSurfaceStainPass->IsCreated())
                {
                    std::weak_ptr<RhiSurfaceStainPass> weakStain = rhiSurfaceStainPass;
                    std::weak_ptr<RhiRtPrimaryPass> weakPrimary = rhiRtPrimaryPass;
                    std::weak_ptr<RhiRtIndirectPass> weakIndirect = rhiRtIndirectPass;
                    std::weak_ptr<RhiRtReflRefrPass> weakRefl = rhiRtReflRefrPass;
                    rhiSurfaceStainPass->SetOnResourcesAllocated(
                        [weakStain, weakPrimary, weakIndirect, weakRefl]() {
                            auto stain = weakStain.lock();
                            if (stain == nullptr)
                            {
                                return;
                            }
                            nvrhi::IBuffer *pCounters = stain->GetCountersBuffer();
                            nvrhi::IBuffer *pHash = stain->GetHashTableBuffer();
                            nvrhi::ITexture *pAlbedo = stain->GetAlbedoTexture();
                            nvrhi::ITexture *pSurface = stain->GetSurfaceTexture();
                            nvrhi::ISampler *pSampler = stain->GetSampler();
                            nvrhi::IBuffer *pWaterWet = stain->GetWaterWetVolumesBuffer();
                            nvrhi::IBuffer *pTracedDecals = stain->GetTracedDecalsBuffer();
                            if (auto p = weakPrimary.lock())
                            {
                                p->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
                            }
                            if (auto p = weakIndirect.lock())
                            {
                                p->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
                            }
                            if (auto p = weakRefl.lock())
                            {
                                p->SetSurfaceStains(pCounters, pHash, pAlbedo, pSurface, pSampler, pWaterWet, pTracedDecals);
                            }
                        });
                }

                WireLiquidWavePassToRtPasses();
                if (rhiLiquidWavePass != nullptr && rhiLiquidWavePass->IsCreated())
                {
                    std::weak_ptr<RhiLiquidWavePass> weakWave = rhiLiquidWavePass;
                    std::weak_ptr<RhiRtPrimaryPass> weakPrimary = rhiRtPrimaryPass;
                    std::weak_ptr<RhiRtReflRefrPass> weakRefl = rhiRtReflRefrPass;
                    rhiLiquidWavePass->SetOnResourcesAllocated(
                        [weakWave, weakPrimary, weakRefl]() {
                            auto wave = weakWave.lock();
                            if (wave == nullptr)
                            {
                                return;
                            }
                            nvrhi::IBuffer *pCounters = wave->GetCountersBuffer();
                            nvrhi::IBuffer *pHash = wave->GetHashTableBuffer();
                            nvrhi::IBuffer *pTileMeta = wave->GetTileMetaBuffer();
                            nvrhi::ITexture *pAtlas0 = wave->GetAtlasTexture(0u);
                            nvrhi::ITexture *pAtlas1 = wave->GetAtlasTexture(1u);
                            nvrhi::ISampler *pSampler = wave->GetSampler();
                            if (auto p = weakPrimary.lock())
                            {
                                p->SetLiquidWaves(pCounters, pHash, pTileMeta, pAtlas0, pAtlas1, pSampler);
                            }
                            if (auto p = weakRefl.lock())
                            {
                                p->SetLiquidWaves(pCounters, pHash, pTileMeta, pAtlas0, pAtlas1, pSampler);
                            }
                        });
                }

                InitIdTech8GiAndComposePasses(info);

                if (rhiCloudsPass != nullptr && rhiCloudsPass->IsCreated())
                {
                    std::weak_ptr<RhiCloudsPass> weakClouds = rhiCloudsPass;
                    std::weak_ptr<RhiProceduralSkyPass> weakSky = rhiProceduralSkyPass;
                    std::weak_ptr<RhiRtDirectPass> weakDirect = rhiRtDirectPass;
                    std::weak_ptr<RhiRtIndirectPass> weakIndirect = rhiRtIndirectPass;
                    std::weak_ptr<RhiRtGodRaysPass> weakGodRays = rhiRtGodRaysPass;
                    std::weak_ptr<RhiLightShaftVolumePass> weakLightShaft = rhiLightShaftVolumePass;
                    std::weak_ptr<RhiWaterMurkPass> weakWaterMurk = rhiWaterMurkPass;
                    rhiCloudsPass->SetOnResourcesAllocated(
                        [weakClouds, weakSky, weakDirect, weakIndirect,
                         weakGodRays, weakLightShaft, weakWaterMurk]() {
                            auto clouds = weakClouds.lock();
                            if (clouds == nullptr)
                            {
                                return;
                            }
                            if (auto sky = weakSky.lock())
                            {
                                sky->SetCloudNoise(clouds->GetShapeNoiseTexture(),
                                                   clouds->GetDetailNoiseTexture(),
                                                   clouds->GetNoiseSampler(),
                                                   clouds->GetWeatherTexture());
                                sky->SetCloudLayer(clouds->GetLayerTexture(), clouds->GetLayerSampler());
                            }
                            nvrhi::ITexture *shadowTex = clouds->GetShadowTexture();
                            nvrhi::ISampler *shadowSamp = clouds->GetShadowSampler();
                            if (auto p = weakDirect.lock())
                            {
                                p->SetCloudShadow(shadowTex, shadowSamp);
                            }
                            if (auto p = weakIndirect.lock())
                            {
                                p->SetCloudShadow(shadowTex, shadowSamp);
                            }
                            if (auto p = weakGodRays.lock())
                            {
                                p->SetCloudShadow(shadowTex, shadowSamp);
                            }
                            if (auto p = weakLightShaft.lock())
                            {
                                p->SetCloudShadow(shadowTex, shadowSamp);
                            }
                            if (auto p = weakWaterMurk.lock())
                            {
                                p->SetCloudShadow(shadowTex, shadowSamp);
                            }
                        });
                }

                InitOpticalAndPostPasses(info);

                rhiUiPass = std::make_shared<RhiUiPass>();
                if (!rhiUiPass->Create(nvrhi->GetDevice(), rhiTextureTable.get(),
                                       rhiFrameContext.get(), info->pShaderFolderPath,
                                       [this](const char *pMessage) { Print(pMessage); }))
                {
                    rhiUiPass.reset();
                    Print("Warning: RHI: the 2D UI pass is unavailable, the frame is drawn without the UI");
                }
            }

            const NvrhiFrameSkeleton::FrameMode frameMode = NvrhiFrameSkeleton::FrameMode::Traced;

            nvrhiFrameSkeleton = std::make_shared<NvrhiFrameSkeleton>(
                nvrhi->GetDevice(),
                swapchain.get(),
                info->pShaderFolderPath,
                rhiTextureTable.get(),
                rhiFrameContext.get(),
                rhiAccelStructs.get(),
                rhiRtPrimaryPass.get(),
                rhiRtDirectPass.get(),
                rhiRtIndirectPass.get(),
                rhiRtComposePass.get(),
                rhiRtReflRefrPass.get(),
                rhiProceduralSkyPass.get(),
                rhiCloudsPass.get(),
                rhiRasterSkyPass.get(),
                rhiRasterOverlayPass.get(),
                rhiDecalPass.get(),
                rhiFsrPass.get(),
                rhiPostEffectPass.get(),
                rhiBloomPass.get(),
                rhiShadowMapPass.get(),
                rhiRtGodRaysPass.get(),
                rhiUiPass.get(),
                frameMode,
                [this](const char *pMessage) { Print(pMessage); });

            nvrhiFrameSkeleton->SetLightShaftVolumePass(rhiLightShaftVolumePass.get());
            nvrhiFrameSkeleton->SetIdTech8GiPass(rhiIdTech8GiPass.get());
            nvrhiFrameSkeleton->SetWaterCausticsPass(rhiWaterCausticsPass.get());
            nvrhiFrameSkeleton->SetWaterMurkPass(rhiWaterMurkPass.get());
            nvrhiFrameSkeleton->SetVolumetricSmokePass(rhiVolumetricSmokePass.get());
            WireOpticalPassesToSkeleton();
            nvrhiFrameSkeleton->SetGpuParticlePass(rhiGpuParticlePass.get());
            nvrhiFrameSkeleton->SetSurfaceStainPass(rhiSurfaceStainPass.get());
            nvrhiFrameSkeleton->SetLiquidWavePass(rhiLiquidWavePass.get());
            nvrhiFrameSkeleton->SetFrameGeneration(amdFrameGeneration.get());
            swapchain->Subscribe(nvrhiFrameSkeleton);

            if (RhiSkyPass *skyPass = nvrhiFrameSkeleton->GetSkyPass())
            {
                const RasterizedDataCollector &collector = *rasterizedDataCollector;

                nvrhi::BufferDesc vertexBufferDesc;
                vertexBufferDesc.byteSize =
                    static_cast<uint64_t>(std::max(info->rasterizedMaxVertexCount, 64u)) * sizeof(QrVertex);
                vertexBufferDesc.isVertexBuffer = true;
                vertexBufferDesc.initialState = nvrhi::ResourceStates::VertexBuffer;
                vertexBufferDesc.keepInitialState = true;
                vertexBufferDesc.debugName = "Rasterizer vertex buffer (RHI)";

                nvrhi::BufferDesc indexBufferDesc;
                indexBufferDesc.byteSize =
                    static_cast<uint64_t>(std::max(info->rasterizedMaxIndexCount, 64u)) * sizeof(uint32_t);
                indexBufferDesc.isIndexBuffer = true;
                indexBufferDesc.initialState = nvrhi::ResourceStates::IndexBuffer;
                indexBufferDesc.keepInitialState = true;
                indexBufferDesc.debugName = "Rasterizer index buffer (RHI)";

                nvrhi::BufferHandle vertexBuffer = nvrhi->GetDevice()->createHandleForNativeBuffer(
                    nvrhi::ObjectTypes::VK_Buffer,
                    nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(collector.GetVertexBuffer()))),
                    vertexBufferDesc);
                nvrhi::BufferHandle indexBuffer = nvrhi->GetDevice()->createHandleForNativeBuffer(
                    nvrhi::ObjectTypes::VK_Buffer,
                    nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(collector.GetIndexBuffer()))),
                    indexBufferDesc);

                if (vertexBuffer == nullptr || indexBuffer == nullptr)
                {
                    Print("Warning: RHI: failed to wrap the rasterized geometry buffers, the sky is skipped");
                }
                else
                {
                    skyPass->SetGeometryBuffers(vertexBuffer, indexBuffer);

                    if (rhiRasterSkyPass != nullptr && rhiRasterSkyPass->IsCreated())
                    {
                        rhiRasterSkyPass->SetGeometryBuffers(vertexBuffer, indexBuffer);
                    }
                }
            }
        }
    }
    }
    catch (...)
    {
        Destroy();
        throw;
    }
}

VulkanDevice::~VulkanDevice()
{
    Destroy();
}

void VulkanDevice::DestroySwapchainAndFrameGeneration() noexcept
{
    if (amdFrameGeneration != nullptr)
    {
        amdFrameGeneration->DestroyFrameGenerationContext(false);
    }
    swapchain.reset();
    amdFrameGeneration.reset();
}

void VulkanDevice::Destroy() noexcept
{
    if (amdFrameGeneration != nullptr)
    {
        amdFrameGeneration->WaitForPresents();
    }

    if (device != VK_NULL_HANDLE)
        vkDeviceWaitIdle(device);

    {
        std::lock_guard<std::mutex> materialLock(materialUploadMutex);
        pendingPreFrameCmd = VK_NULL_HANDLE;
        currentFrameState.ResetForDestroy();
        if (cmdManager != nullptr)
        {
            cmdManager->DiscardPendingCommands();
        }
    }

    rhi::setShaderFileLoader( nullptr );

    nvrhiFrameSkeleton.reset();

    rhiRtComposePass.reset();
    rhiWaterMurkPass.reset();
    rhiWaterCausticsPass.reset();
    rhiIdTech8GiPass.reset();
    rhiMotionBlurPass.reset();
    rhiDistortionPass.reset();
    rhiBloomPass.reset();
    rhiRtGodRaysPass.reset();
    rhiLightShaftVolumePass.reset();
    rhiVolumetricSmokePass.reset();
    rhiGpuParticlePass.reset();
    rhiShadowMapPass.reset();
    rhiUiPass.reset();
    rhiRtIndirectPass.reset();
    rhiRtDirectPass.reset();
    rhiRtReflRefrPass.reset();
    rhiRtPrimaryPass.reset();
    rhiRasterOverlayPass.reset();
    rhiDecalPass.reset();
    rhiFsrPass.reset();
    rhiPostEffectPass.reset();
    rhiRasterSkyPass.reset();
    rhiProceduralSkyPass.reset();
    rhiCloudsPass.reset();
    rhiSurfaceStainPass.reset();
    rhiLiquidWavePass.reset();
    rhiAccelStructs.reset();

    rhiTextureTable.reset();

    rhiFrameContext.reset();

    nvrhi.reset();

    DestroySwapchainAndFrameGeneration();
    physDevice.reset();
    queues.reset();
    cmdManager.reset();
    framebuffers.reset();
    tonemapping.reset();
    amdFsr.reset();
    nvDlss.reset();
    uniform.reset();
    scene.reset();
    shaderManager.reset();
    rasterizedDataCollector.reset();
    decalManager.reset();
    portalList.reset();
    worldSamplerManager.reset();
    genericSamplerManager.reset();
    blueNoise.reset();
    textureManager.reset();
    cubemapManager.reset();

    rayStats.reset();

    memAllocator.reset();

    if (instance != VK_NULL_HANDLE && surface != VK_NULL_HANDLE)
        vkDestroySurfaceKHR(instance, surface, nullptr);
    surface = VK_NULL_HANDLE;

    if (device != VK_NULL_HANDLE)
    {
        DestroySyncPrimitives();
        DestroyDevice();
        device = VK_NULL_HANDLE;
    }
    if (instance != VK_NULL_HANDLE)
    {
        DestroyInstance();
        instance = VK_NULL_HANDLE;
    }
}

VKAPI_ATTR VkBool32 VKAPI_CALL DebugMessengerCallback(
    VkDebugUtilsMessageSeverityFlagBitsEXT messageSeverity,
    VkDebugUtilsMessageTypeFlagsEXT messageType,
    const VkDebugUtilsMessengerCallbackDataEXT *pCallbackData,
    void *pUserData)
{
    if (pUserData == nullptr)
    {
        return VK_FALSE;
    }

    if (pCallbackData->messageIdNumber == 2044605652)
    {
        return VK_FALSE;
    }

    const char *msg;

    if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_VERBOSE_BIT_EXT)
    {
        msg = "Vulkan::VERBOSE::[%d][%s]\n%s\n\n";
    }
    else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_INFO_BIT_EXT)
    {
        msg = "Vulkan::INFO::[%d][%s]\n%s\n\n";
    }
    else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT)
    {
        msg = "Vulkan::WARNING::[%d][%s]\n%s\n\n";
    }
    else if (messageSeverity & VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT)
    {
        msg = "Vulkan::ERROR::[%d][%s]\n%s\n\n";
    }
    else
    {
        msg = "Vulkan::[%d][%s]\n%s\n\n";
    }

    char buf[1024];
    snprintf(buf, sizeof(buf) / sizeof(buf[0]), msg, pCallbackData->messageIdNumber, pCallbackData->pMessageIdName, pCallbackData->pMessage);

    auto *userPrint = static_cast<UserPrint*>(pUserData);
    userPrint->Print(buf);

    return VK_FALSE;
}

static void AppendExtensionIfSupported(std::vector<const char *> &extensions,
                                       const std::vector<VkExtensionProperties> &supported,
                                       const char *name)
{
    const bool found = std::any_of(supported.cbegin(), supported.cend(),
        [name](const VkExtensionProperties &ext)
        {
            return !std::strcmp(ext.extensionName, name);
        });
    if (found)
    {
        extensions.push_back(name);
    }
}

static PFN_vkSetHdrMetadataEXT LoadHdrMetadataProcIfEnabled(VkDevice dev,
                                                            const std::vector<const char *> &enabled)
{
    const bool hasExt = std::any_of(enabled.cbegin(), enabled.cend(),
        [](const char *name)
        {
            return !std::strcmp(name, VK_EXT_HDR_METADATA_EXTENSION_NAME);
        });
    if (!hasExt)
    {
        return nullptr;
    }
    return reinterpret_cast<PFN_vkSetHdrMetadataEXT>(vkGetDeviceProcAddr(dev, "vkSetHdrMetadataEXT"));
}

void VulkanDevice::CreateInstance(const QrInstanceCreateInfo &info,
                                  const QrayGpuRequirements &gpuRequirements)
{
    std::vector<const char *> layerNames;

    if (libconfig.vulkanValidation)
    {
        layerNames.push_back("VK_LAYER_KHRONOS_validation");
    }

    if (libconfig.fpsMonitor)
    {
        layerNames.push_back("VK_LAYER_LUNARG_monitor");
    }

    std::vector<VkExtensionProperties> supportedInstanceExtensions;
    uint32_t supportedExtensionsCount;

    if (vkEnumerateInstanceExtensionProperties(nullptr, &supportedExtensionsCount, nullptr) == VK_SUCCESS)
    {
        supportedInstanceExtensions.resize(supportedExtensionsCount);
        vkEnumerateInstanceExtensionProperties(nullptr, &supportedExtensionsCount, supportedInstanceExtensions.data());
    }

    const bool surfaceCapabilities2Supported = std::any_of(supportedInstanceExtensions.cbegin(), supportedInstanceExtensions.cend(),
        [](const VkExtensionProperties& ext)
        {
            return !std::strcmp(ext.extensionName, VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
        });

    std::vector<const char *> extensions =
    {
        VK_KHR_GET_PHYSICAL_DEVICE_PROPERTIES_2_EXTENSION_NAME,
        VK_KHR_SURFACE_EXTENSION_NAME,
#ifdef QR_USE_SURFACE_WIN32
        VK_KHR_WIN32_SURFACE_EXTENSION_NAME,
#endif
#ifdef QR_USE_SURFACE_XLIB
        VK_KHR_XLIB_SURFACE_EXTENSION_NAME,
#endif
    };

    if (surfaceCapabilities2Supported)
    {
        extensions.push_back(VK_KHR_GET_SURFACE_CAPABILITIES_2_EXTENSION_NAME);
    }

    AppendExtensionIfSupported(extensions, supportedInstanceExtensions,
                               VK_EXT_SWAPCHAIN_COLOR_SPACE_EXTENSION_NAME);

    AppendSurfaceMaintenanceExtensions(extensions, supportedInstanceExtensions, surfaceCapabilities2Supported);

    if (libconfig.vulkanValidation)
    {
        extensions.push_back(VK_EXT_DEBUG_UTILS_EXTENSION_NAME);
        extensions.push_back(VK_EXT_DEBUG_REPORT_EXTENSION_NAME);
    }

    std::string requirementError;
    if (!gpu::HasRequiredInstanceExtensions(gpuRequirements, &requirementError))
    {
        throw QrException(QR_GRAPHICS_API_ERROR, requirementError);
    }

    for (uint32_t i = 0; i < gpuRequirements.requiredInstanceExtensions.count; ++i)
    {
        const char *required = gpuRequirements.requiredInstanceExtensions.pData[i];
        if (std::find_if(extensions.begin(), extensions.end(), [required](const char *extension) {
                return std::strcmp(extension, required) == 0;
            }) == extensions.end())
        {
            extensions.push_back(required);
        }
    }

    for (const char *n : DLSS::GetDlssVulkanInstanceExtensions())
    {
        const bool isSupported = std::any_of(supportedInstanceExtensions.cbegin(), supportedInstanceExtensions.cend(),
            [&](const VkExtensionProperties& ext)
            {
                return !std::strcmp(ext.extensionName, n);
            }
        );

        if (!isSupported)
        {
            continue;
        }

        extensions.push_back(n);
    }

    enabledInstanceExtensions.clear();
    for (const char *n : extensions)
    {
        enabledInstanceExtensions.push_back(n);
    }

    VkApplicationInfo appInfo = {};
    appInfo.apiVersion = std::max(VK_API_VERSION_1_3, gpuRequirements.minVulkanApiVersion);
    appInfo.pApplicationName = info.pAppName;

    VkInstanceCreateInfo instanceInfo = {};
    instanceInfo.sType = VK_STRUCTURE_TYPE_INSTANCE_CREATE_INFO;
    instanceInfo.pApplicationInfo = &appInfo;
    instanceInfo.ppEnabledLayerNames = layerNames.data();
    instanceInfo.enabledLayerCount = layerNames.size();
    instanceInfo.ppEnabledExtensionNames = extensions.data();
    instanceInfo.enabledExtensionCount = extensions.size();

    VkResult r = vkCreateInstance(&instanceInfo, nullptr, &instance);
    VK_CHECKERROR(r);

    if (surfaceCapabilities2Supported)
    {
        InitInstanceExtensionFunctions_SurfaceCapabilities2(instance);
    }

    if (libconfig.vulkanValidation)
    {
        InitInstanceExtensionFunctions_DebugUtils(instance);

        if (userPrint)
        {
            VkDebugUtilsMessengerCreateInfoEXT debugMessengerInfo = {};
            debugMessengerInfo.sType = VK_STRUCTURE_TYPE_DEBUG_UTILS_MESSENGER_CREATE_INFO_EXT;
            debugMessengerInfo.messageSeverity = VK_DEBUG_UTILS_MESSAGE_SEVERITY_WARNING_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_SEVERITY_ERROR_BIT_EXT;
            debugMessengerInfo.messageType = VK_DEBUG_UTILS_MESSAGE_TYPE_GENERAL_BIT_EXT | VK_DEBUG_UTILS_MESSAGE_TYPE_VALIDATION_BIT_EXT;
            debugMessengerInfo.pfnUserCallback = DebugMessengerCallback;
            debugMessengerInfo.pUserData = static_cast<void *>(userPrint.get());

            r = svkCreateDebugUtilsMessengerEXT(instance, &debugMessengerInfo, nullptr, &debugMessenger);
            VK_CHECKERROR(r);
        }
    }
}

void VulkanDevice::CreateDevice(const QrayGpuRequirements &gpuRequirements)
{
    VkPhysicalDeviceFeatures features = {};
    features.robustBufferAccess = 1;
    features.fullDrawIndexUint32 = 1;
    features.imageCubeArray = 1;
    features.independentBlend = 1;
    features.geometryShader = 0;
    features.tessellationShader = 0;
    features.sampleRateShading = 0;
    features.dualSrcBlend = 0;
    features.logicOp = 1;
    features.multiDrawIndirect = 1;
    features.drawIndirectFirstInstance = 1;
    features.depthClamp = 1;
    features.depthBiasClamp = 1;
    features.fillModeNonSolid = 0;
    features.depthBounds = 1;
    features.wideLines = 0;
    features.largePoints = 0;
    features.alphaToOne = 0;
    features.multiViewport = 1;
    features.samplerAnisotropy = 1;
    features.textureCompressionETC2 = 0;
    features.textureCompressionASTC_LDR = 0;
    features.textureCompressionBC = 0;
    features.occlusionQueryPrecise = 0;
    features.pipelineStatisticsQuery = 1;
    features.vertexPipelineStoresAndAtomics = 1;
    features.fragmentStoresAndAtomics = 1;
    features.shaderTessellationAndGeometryPointSize = 1;
    features.shaderImageGatherExtended = 1;
    features.shaderStorageImageExtendedFormats = 1;
    features.shaderStorageImageMultisample = 1;
    features.shaderStorageImageReadWithoutFormat = 1;
    features.shaderStorageImageWriteWithoutFormat = 1;
    features.shaderUniformBufferArrayDynamicIndexing = 1;
    features.shaderSampledImageArrayDynamicIndexing = 1;
    features.shaderStorageBufferArrayDynamicIndexing = 1;
    features.shaderStorageImageArrayDynamicIndexing = 1;
    features.shaderClipDistance = 1;
    features.shaderCullDistance = 1;
    features.shaderFloat64 = 1;
    features.shaderInt64 = 1;
    features.shaderInt16 = 1;
    features.shaderResourceResidency = 1;
    features.shaderResourceMinLod = 1;
    features.sparseBinding = 0;
    features.sparseResidencyBuffer = 0;
    features.sparseResidencyImage2D = 0;
    features.sparseResidencyImage3D = 0;
    features.sparseResidency2Samples = 0;
    features.sparseResidency4Samples = 0;
    features.sparseResidency8Samples = 0;
    features.sparseResidency16Samples = 0;
    features.sparseResidencyAliased = 0;
    features.variableMultisampleRate = 0;
    features.inheritedQueries = 1;

    VkPhysicalDeviceVulkan12Features vulkan12Features = {};
    vulkan12Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_2_FEATURES;
    vulkan12Features.samplerMirrorClampToEdge = 1;
    vulkan12Features.runtimeDescriptorArray = 1;
    vulkan12Features.shaderSampledImageArrayNonUniformIndexing = 1;
    vulkan12Features.shaderStorageBufferArrayNonUniformIndexing = 1;
    vulkan12Features.bufferDeviceAddress = 1;
    vulkan12Features.shaderFloat16 = 1;
    vulkan12Features.drawIndirectCount = 1;

    const NvrhiRequirements nvrhiRequirements = QueryNvrhiRequirements(physDevice->Get());
    const std::vector<std::string> unsupportedNvrhiFeatures = nvrhiRequirements.GetUnsupported();

    if (!nvrhiRequirements.IsCriticalSupported())
    {
        std::string message = "RHI: the device does not support the required features:";
        for (const std::string &name : unsupportedNvrhiFeatures)
        {
            message += " ";
            message += name;
        }

        throw QrException(QR_GRAPHICS_API_ERROR, message);
    }

    ApplyNvrhiRequirements(nvrhiRequirements, vulkan12Features);
    timelineSemaphoreEnabled = nvrhiRequirements.timelineSemaphore;
    nvrhiUniformBufferUpdateAfterBind = nvrhiRequirements.descriptorBindingUniformBufferUpdateAfterBind;

    if (!unsupportedNvrhiFeatures.empty())
    {
        std::string message = "RHI: features not supported by the device:";
        for (const std::string &name : unsupportedNvrhiFeatures)
        {
            message += " ";
            message += name;
        }
        message += "\n";

        Print(message.c_str());
    }

    VkPhysicalDeviceVulkan13Features vulkan13Features = {};
    vulkan13Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_VULKAN_1_3_FEATURES;
    vulkan13Features.pNext = nullptr;
    vulkan13Features.computeFullSubgroups = 1;
    vulkan13Features.subgroupSizeControl = 1;
    vulkan13Features.dynamicRendering = 1;
    vulkan13Features.synchronization2 = 1;

    vulkan12Features.pNext = &vulkan13Features;

    VkPhysicalDeviceMultiviewFeatures multiviewFeatures = {};
    multiviewFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_MULTIVIEW_FEATURES;
    multiviewFeatures.pNext = &vulkan12Features;
    multiviewFeatures.multiview = 1;

    VkPhysicalDevice16BitStorageFeatures storage16 = {};
    storage16.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_16BIT_STORAGE_FEATURES;
    storage16.pNext = &multiviewFeatures;
    storage16.storageBuffer16BitAccess = 1;

    std::vector<VkExtensionProperties> supportedDeviceExtensions;
    uint32_t supportedExtensionsCount;

    if (vkEnumerateDeviceExtensionProperties(physDevice->Get(), nullptr, &supportedExtensionsCount, nullptr) == VK_SUCCESS)
    {
        supportedDeviceExtensions.resize(supportedExtensionsCount);
        vkEnumerateDeviceExtensionProperties(physDevice->Get(), nullptr, &supportedExtensionsCount, supportedDeviceExtensions.data());
    }

    const bool rayQuerySupported = std::any_of(supportedDeviceExtensions.cbegin(), supportedDeviceExtensions.cend(),
        [](const VkExtensionProperties& ext)
        {
            return !std::strcmp(ext.extensionName, VK_KHR_RAY_QUERY_EXTENSION_NAME);
        });

    const bool presentId2ExtensionSupported = std::any_of(supportedDeviceExtensions.cbegin(), supportedDeviceExtensions.cend(),
        [](const VkExtensionProperties& ext)
        {
            return !std::strcmp(ext.extensionName, VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
        });

    const bool presentWait2ExtensionSupported = std::any_of(supportedDeviceExtensions.cbegin(), supportedDeviceExtensions.cend(),
        [](const VkExtensionProperties& ext)
        {
            return !std::strcmp(ext.extensionName, VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
        });

#ifdef _WIN32
    const bool fullScreenExclusiveExtensionSupported = std::any_of(supportedDeviceExtensions.cbegin(), supportedDeviceExtensions.cend(),
        [](const VkExtensionProperties& ext)
        {
            return !std::strcmp(ext.extensionName, VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
        });
#else
    const bool fullScreenExclusiveExtensionSupported = false;
#endif

    VkPhysicalDevicePresentId2FeaturesKHR presentId2Features = {};
    presentId2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_ID_2_FEATURES_KHR;

    VkPhysicalDevicePresentWait2FeaturesKHR presentWait2Features = {};
    presentWait2Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_PRESENT_WAIT_2_FEATURES_KHR;
    presentWait2Features.pNext = &presentId2Features;

    bool presentWait2Supported = false;
    if (presentId2ExtensionSupported && presentWait2ExtensionSupported)
    {
        VkPhysicalDeviceFeatures2 presentWaitFeatures2 = {};
        presentWaitFeatures2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        presentWaitFeatures2.pNext = &presentWait2Features;
        vkGetPhysicalDeviceFeatures2(physDevice->Get(), &presentWaitFeatures2);

        presentWait2Supported = presentId2Features.presentId2 && presentWait2Features.presentWait2 &&
                                sVkGetPhysicalDeviceSurfaceCapabilities2KHR != nullptr;
    }

    const char *swapchainMaintenance1ExtensionName =
        SelectSwapchainMaintenanceExtension(supportedDeviceExtensions, enabledInstanceExtensions);

    VkPhysicalDeviceSwapchainMaintenance1FeaturesKHR swapchainMaintenance1Features = {};
    swapchainMaintenance1Features.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_SWAPCHAIN_MAINTENANCE_1_FEATURES_KHR;

    bool swapchainMaintenance1Supported = false;
    if (swapchainMaintenance1ExtensionName != nullptr)
    {
        VkPhysicalDeviceFeatures2 swapchainMaintenanceFeatures2 = {};
        swapchainMaintenanceFeatures2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
        swapchainMaintenanceFeatures2.pNext = &swapchainMaintenance1Features;
        vkGetPhysicalDeviceFeatures2(physDevice->Get(), &swapchainMaintenanceFeatures2);

        swapchainMaintenance1Supported = swapchainMaintenance1Features.swapchainMaintenance1 == VK_TRUE;
    }

    VkPhysicalDeviceRayQueryFeaturesKHR rayQueryFeatures = {};
    rayQueryFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_QUERY_FEATURES_KHR;
    rayQueryFeatures.pNext = &storage16;
    rayQueryFeatures.rayQuery = rayQuerySupported ? 1 : 0;

    VkPhysicalDeviceRayTracingPipelineFeaturesKHR rtPipelineFeatures = {};
    rtPipelineFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_RAY_TRACING_PIPELINE_FEATURES_KHR;
    rtPipelineFeatures.pNext = rayQuerySupported ? static_cast<void *>(&rayQueryFeatures) : static_cast<void *>(&storage16);
    rtPipelineFeatures.rayTracingPipeline = 1;

    VkPhysicalDeviceAccelerationStructureFeaturesKHR asFeatures = {};
    asFeatures.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_ACCELERATION_STRUCTURE_FEATURES_KHR;
    asFeatures.pNext = &rtPipelineFeatures;
    asFeatures.accelerationStructure = 1;

    VkPhysicalDeviceFeatures2 physicalDeviceFeatures2 = {};
    physicalDeviceFeatures2.sType = VK_STRUCTURE_TYPE_PHYSICAL_DEVICE_FEATURES_2;
    physicalDeviceFeatures2.pNext = &asFeatures;
    physicalDeviceFeatures2.features = features;

    if (presentWait2Supported)
    {
        presentId2Features.pNext = physicalDeviceFeatures2.pNext;
        presentWait2Features.pNext = &presentId2Features;
        physicalDeviceFeatures2.pNext = &presentWait2Features;
    }

    if (swapchainMaintenance1Supported)
    {
        swapchainMaintenance1Features.pNext = physicalDeviceFeatures2.pNext;
        physicalDeviceFeatures2.pNext = &swapchainMaintenance1Features;
    }

    std::vector<const char *> deviceExtensions = {
        VK_KHR_SWAPCHAIN_EXTENSION_NAME,
        VK_KHR_DEFERRED_HOST_OPERATIONS_EXTENSION_NAME,
        VK_KHR_PIPELINE_LIBRARY_EXTENSION_NAME,
        VK_KHR_RAY_TRACING_PIPELINE_EXTENSION_NAME,
        VK_KHR_ACCELERATION_STRUCTURE_EXTENSION_NAME,
        VK_KHR_SYNCHRONIZATION_2_EXTENSION_NAME,
        VK_KHR_SHADER_FLOAT16_INT8_EXTENSION_NAME,
        VK_KHR_GET_MEMORY_REQUIREMENTS_2_EXTENSION_NAME,
        VK_EXT_SUBGROUP_SIZE_CONTROL_EXTENSION_NAME,
        VK_KHR_SHADER_FLOAT_CONTROLS_EXTENSION_NAME,
    };

    for (const char *n : DLSS::GetDlssVulkanDeviceExtensions())
    {
        const bool isSupported = std::any_of(supportedDeviceExtensions.cbegin(), supportedDeviceExtensions.cend(),
            [&](const VkExtensionProperties& ext)
            {
                return !std::strcmp(ext.extensionName, n);
            }
        );

        if (!isSupported)
        {
            continue;
        }

        deviceExtensions.push_back(n);
    }

    if (rayQuerySupported)
    {
        deviceExtensions.push_back(VK_KHR_RAY_QUERY_EXTENSION_NAME);
    }

    if (presentWait2Supported)
    {
        deviceExtensions.push_back(VK_KHR_PRESENT_ID_2_EXTENSION_NAME);
        deviceExtensions.push_back(VK_KHR_PRESENT_WAIT_2_EXTENSION_NAME);
    }

    if (swapchainMaintenance1Supported)
    {
        deviceExtensions.push_back(swapchainMaintenance1ExtensionName);
    }

    AppendExtensionIfSupported(deviceExtensions, supportedDeviceExtensions,
                               VK_EXT_HDR_METADATA_EXTENSION_NAME);

#ifdef _WIN32
    if (fullScreenExclusiveExtensionSupported)
    {
        deviceExtensions.push_back(VK_EXT_FULL_SCREEN_EXCLUSIVE_EXTENSION_NAME);
    }
#endif

    for (uint32_t i = 0; i < gpuRequirements.requiredDeviceExtensions.count; ++i)
    {
        const char *required = gpuRequirements.requiredDeviceExtensions.pData[i];
        if (std::find_if(deviceExtensions.begin(), deviceExtensions.end(), [required](const char *extension) {
                return std::strcmp(extension, required) == 0;
            }) == deviceExtensions.end())
        {
            deviceExtensions.push_back(required);
        }
    }

    // FSR 4 / FG 4 (ML) optional features: enabled whenever supported, the FFX providers can only
    // use what the VkDevice was created with.
    MlDeviceFeatures mlFeatures;
    EnableMlDeviceFeatures(physDevice->Get(), supportedDeviceExtensions, vulkan12Features, vulkan13Features,
                           &physicalDeviceFeatures2.pNext, deviceExtensions, mlFeatures);
    Print(DescribeMlDeviceFeatures(mlFeatures).c_str());

    enabledDeviceExtensions.clear();
    for (const char *n : deviceExtensions)
    {
        enabledDeviceExtensions.push_back(n);
    }

    std::vector<VkDeviceQueueCreateInfo> queueCreateInfos;
    queues->GetDeviceQueueCreateInfos(queueCreateInfos);

    VkDeviceCreateInfo deviceCreateInfo = {};
    deviceCreateInfo.sType = VK_STRUCTURE_TYPE_DEVICE_CREATE_INFO;
    deviceCreateInfo.queueCreateInfoCount = static_cast<uint32_t>(queueCreateInfos.size());;
    deviceCreateInfo.pQueueCreateInfos = queueCreateInfos.data();
    deviceCreateInfo.pEnabledFeatures = nullptr;
    deviceCreateInfo.pNext = &physicalDeviceFeatures2;
    deviceCreateInfo.enabledExtensionCount = (uint32_t) deviceExtensions.size();
    deviceCreateInfo.ppEnabledExtensionNames = deviceExtensions.data();

    std::string featureChainError;
    const QrResult featureChainResult = gpu::AppendVulkanFeatureChain(
        physDevice->Get(), &physicalDeviceFeatures2, gpuRequirements, &featureChainError);
    if (featureChainResult != QR_SUCCESS)
    {
        throw QrException(featureChainResult, featureChainError);
    }

    VkResult r = vkCreateDevice(physDevice->Get(), &deviceCreateInfo, nullptr, &device);
    VK_CHECKERROR(r);

    InitDeviceExtensionFunctions(device);

    presentWait2Enabled = presentWait2Supported && InitDeviceExtensionFunctions_PresentWait2(device);
    swapchainMaintenance1Enabled = swapchainMaintenance1Supported;

    fullScreenExclusiveSupported = fullScreenExclusiveExtensionSupported;
#ifdef _WIN32
    if (fullScreenExclusiveSupported)
    {
        acquireFullScreenExclusiveMode = reinterpret_cast<PFN_vkAcquireFullScreenExclusiveModeEXT>(
            vkGetDeviceProcAddr(device, "vkAcquireFullScreenExclusiveModeEXT"));
        releaseFullScreenExclusiveMode = reinterpret_cast<PFN_vkReleaseFullScreenExclusiveModeEXT>(
            vkGetDeviceProcAddr(device, "vkReleaseFullScreenExclusiveModeEXT"));

        fullScreenExclusiveSupported = acquireFullScreenExclusiveMode != nullptr && releaseFullScreenExclusiveMode != nullptr;
    }
#endif

    if (libconfig.vulkanValidation)
    {
        InitDeviceExtensionFunctions_DebugUtils(device);
    }

    setHdrMetadata = LoadHdrMetadataProcIfEnabled(device, deviceExtensions);
}

void VulkanDevice::CreateNvrhiDevice(const QrayGpuRequirements &gpuRequirements)
{
    std::vector<const char *> instanceExtensions;
    instanceExtensions.reserve(enabledInstanceExtensions.size());
    for (const std::string &name : enabledInstanceExtensions)
    {
        instanceExtensions.push_back(name.c_str());
    }

    std::vector<const char *> deviceExtensions;
    deviceExtensions.reserve(enabledDeviceExtensions.size());
    for (const std::string &name : enabledDeviceExtensions)
    {
        deviceExtensions.push_back(name.c_str());
    }

    NvrhiDeviceInfo info = {};
    info.instance = instance;
    info.physicalDevice = physDevice->Get();
    info.device = device;

    info.graphicsQueue = queues->GetGraphics();
    info.graphicsQueueIndex = queues->GetIndexGraphics();
    info.computeQueue = queues->GetCompute();
    info.computeQueueIndex = queues->GetIndexCompute();
    info.transferQueue = queues->GetTransfer();
    info.transferQueueIndex = queues->GetIndexTransfer();

    info.instanceExtensions = instanceExtensions.data();
    info.instanceExtensionCount = instanceExtensions.size();
    info.deviceExtensions = deviceExtensions.data();
    info.deviceExtensionCount = deviceExtensions.size();

    info.bufferDeviceAddressSupported = true;
    info.uniformBufferUpdateAfterBindSupported = nvrhiUniformBufferUpdateAfterBind;

    nvrhi = std::make_unique<NvrhiContext>();

    std::string errorMessage;
    if (!nvrhi->Init(info, [this](const char *pMessage) { Print(pMessage); }, errorMessage))
    {
        nvrhi.reset();
        throw QrException(QR_GRAPHICS_API_ERROR, errorMessage);
    }

    std::string featureError;
    const QrResult featureResult =
        gpu::CheckNvrhiFeatures(nvrhi->GetDevice(), gpuRequirements, &featureError);
    if (featureResult != QR_SUCCESS)
    {
        nvrhi.reset();
        throw QrException(featureResult, featureError);
    }

    nvrhi->LogCapabilities();
}

void VulkanDevice::CreateSyncPrimitives()
{
    VkResult r;

    VkSemaphoreCreateInfo semaphoreInfo = {};
    semaphoreInfo.sType = VK_STRUCTURE_TYPE_SEMAPHORE_CREATE_INFO;

    VkFenceCreateInfo nonSignaledFenceInfo = {};
    nonSignaledFenceInfo.sType = VK_STRUCTURE_TYPE_FENCE_CREATE_INFO;

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        r = vkCreateSemaphore(device, &semaphoreInfo, nullptr, &imageAvailableSemaphores[i]);
        VK_CHECKERROR(r);
        r = vkCreateSemaphore(device, &semaphoreInfo, nullptr, &inFrameSemaphores[i]);
        VK_CHECKERROR(r);

        r = vkCreateFence(device, &nonSignaledFenceInfo, nullptr, &frameFences[i]);
        VK_CHECKERROR(r);
        r = vkCreateFence(device, &nonSignaledFenceInfo, nullptr, &outOfFrameFences[i]);
        VK_CHECKERROR(r);

        SET_DEBUG_NAME(device, imageAvailableSemaphores[i], VK_OBJECT_TYPE_SEMAPHORE, "Image available semaphore");
        SET_DEBUG_NAME(device, inFrameSemaphores[i], VK_OBJECT_TYPE_SEMAPHORE, "In-frame semaphore");
        SET_DEBUG_NAME(device, frameFences[i], VK_OBJECT_TYPE_FENCE, "Frame fence");
        SET_DEBUG_NAME(device, outOfFrameFences[i], VK_OBJECT_TYPE_FENCE, "Out of frame fence");
    }
}

VkSurfaceKHR VulkanDevice::GetSurfaceFromUser(VkInstance instance, const QrInstanceCreateInfo &info)
{
    VkSurfaceKHR surface;
    VkResult r;

#ifdef QR_USE_SURFACE_WIN32
    if (info.pWin32SurfaceInfo != nullptr)
    {
        VkWin32SurfaceCreateInfoKHR win32Info = {};
        win32Info.sType = VK_STRUCTURE_TYPE_WIN32_SURFACE_CREATE_INFO_KHR;
        win32Info.hinstance = info.pWin32SurfaceInfo->hinstance;
        win32Info.hwnd = info.pWin32SurfaceInfo->hwnd;

        r = vkCreateWin32SurfaceKHR(instance, &win32Info, nullptr, &surface);
        VK_CHECKERROR(r);

        return surface;
    }
#else
    if (info.pWin32SurfaceInfo != nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "pWin32SurfaceInfo is specified, but the library wasn't built with QR_USE_SURFACE_WIN32");
    }
#endif

#ifdef QR_USE_SURFACE_XLIB
    if (info.pXlibSurfaceCreateInfo != nullptr)
    {
        VkXlibSurfaceCreateInfoKHR xlibInfo = {};
        xlibInfo.sType = VK_STRUCTURE_TYPE_XLIB_SURFACE_CREATE_INFO_KHR;
        xlibInfo.dpy = (Display *)info.pXlibSurfaceCreateInfo->dpy;
        xlibInfo.window = (Window)info.pXlibSurfaceCreateInfo->window;

        r = vkCreateXlibSurfaceKHR(instance, &xlibInfo, nullptr, &surface);
        VK_CHECKERROR(r);

        return surface;
    }
#else
    if (info.pXlibSurfaceCreateInfo != nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "pXlibSurfaceCreateInfo is specified, but the library wasn't built with QR_USE_SURFACE_XLIB");
    }
#endif

    throw QrException(QR_WRONG_ARGUMENT, "Surface info wasn't specified");
}

void VulkanDevice::DestroyInstance()
{
    if (debugMessenger != VK_NULL_HANDLE)
    {
        svkDestroyDebugUtilsMessengerEXT(instance, debugMessenger, nullptr);
    }

    vkDestroyInstance(instance, nullptr);
}

void VulkanDevice::DestroyDevice()
{
    vkDestroyDevice(device, nullptr);
}

void VulkanDevice::DestroySyncPrimitives()
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        vkDestroySemaphore(device, imageAvailableSemaphores[i], nullptr);
        vkDestroySemaphore(device, inFrameSemaphores[i], nullptr);

        vkDestroyFence(device, frameFences[i], nullptr);
        vkDestroyFence(device, outOfFrameFences[i], nullptr);
    }
}

void VulkanDevice::ValidateCreateInfo(const QrInstanceCreateInfo *pInfo)
{
    using namespace std::string_literals;

    if (pInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    {
        int count = 0;
#ifdef QR_USE_SURFACE_WIN32
        count += pInfo->pWin32SurfaceInfo != nullptr ? 1 : 0;
#endif
#ifdef QR_USE_SURFACE_XLIB
        count += pInfo->pXlibSurfaceCreateInfo != nullptr ? 1 : 0;
#endif

        if (count != 1)
        {
            throw QrException(QR_WRONG_ARGUMENT, "Exactly one of the supported surface infos must be not null");
        }
    }

    if (pInfo->rasterizedSkyCubemapSize == 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "rasterizedSkyCubemapSize must be non-zero");
    }

    if (pInfo->primaryRaysMaxAlbedoLayers > MATERIALS_MAX_LAYER_COUNT)
    {
        throw QrException(QR_WRONG_ARGUMENT, "primaryRaysMaxAlbedoLayers must be <="s + std::to_string(MATERIALS_MAX_LAYER_COUNT));
    }

    if (pInfo->indirectIlluminationMaxAlbedoLayers > MATERIALS_MAX_LAYER_COUNT)
    {
        throw QrException(QR_WRONG_ARGUMENT, "indirectIlluminationMaxAlbedoLayers must be <="s + std::to_string(MATERIALS_MAX_LAYER_COUNT));
    }
}
