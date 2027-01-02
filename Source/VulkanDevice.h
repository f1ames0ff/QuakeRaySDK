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

#include <qray/qray.h>
#include <qray/gpu_context.h>

#include <array>
#include <atomic>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <unordered_map>
#include <vector>

#include "Common.h"
#include "DistortionMath.h"

#include "CommandBufferManager.h"
#include "PhysicalDevice.h"
#include "Scene.h"
#include "Swapchain.h"
#include "Queues.h"
#include "GlobalUniform.h"
#include "RasterizedDataCollector.h"
#include "VolumetricSmoke.h"
#include "Framebuffers.h"
#include "MemoryAllocator.h"
#include "TextureManager.h"
#include "UnderwaterLiquidClouds.h"
#include "UnderwaterBubbles.h"
#include "BlueNoise.h"
#include "Tonemapping.h"
#include "CubemapManager.h"
#include "UserFunction.h"
#include "DLSS.h"
#include "RenderResolutionHelper.h"
#include "DecalManager.h"
#include "FSR.h"
#include "FrameGeneration.h"
#include "FrameAcquireGate.h"
#include "FrameState.h"
#include "LibraryConfig.h"
#include "PortalList.h"
#include "SpatialFrame.h"
#include "RayStats.h"
#include "CpuFrameProfiler.h"
#include "ScreenLiquids.h"
#include "SubdivisionCache.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiSurfaceStainPass.h"

namespace qray
{
class NvrhiContext;
class NvrhiFrameSkeleton;
class RhiBloomPass;
class RhiDecalPass;
class RhiDistortionPass;
class RhiFsrPass;
class RhiLiquidWavePass;
class RhiMotionBlurPass;
class RhiPostEffectPass;
class RhiProceduralSkyPass;
class RhiCloudsPass;
class RhiRasterOverlayPass;
class RhiRasterSkyPass;
class RhiRtComposePass;
class RhiRtDirectPass;
class RhiGpuParticlePass;
class RhiLightShaftVolumePass;
class RhiVolumetricSmokePass;
class RhiRtGodRaysPass;
class RhiRtIndirectPass;
class RhiIdTech8GiPass;
class RhiWaterCausticsPass;
class RhiWaterMurkPass;
class RhiRtPrimaryPass;
class RhiRtReflRefrPass;
class RhiShadowMapPass;
class RhiUiPass;
struct NvrhiRequirements;

namespace rhi
{
class RhiAccelStructs;
class RhiFrameContext;
class RhiTextureTable;
}

namespace gpu
{
struct DepthNdcImageInfo;
}

class VulkanDevice
{
public:
    VulkanDevice(const QrInstanceCreateInfo *pInfo,
                 const QrayGpuRequirements *pGpuRequirements = nullptr);
    ~VulkanDevice();

    VulkanDevice(const VulkanDevice& other) = delete;
    VulkanDevice(VulkanDevice&& other) noexcept = delete;
    VulkanDevice& operator=(const VulkanDevice& other) = delete;
    VulkanDevice& operator=(VulkanDevice&& other) noexcept = delete;

    void SetSpatialConvention(const QrSpatialConvention *pConvention);
    void GetSpatialConvention(QrSpatialConvention *pConvention) const;
    void SetSmokeWindDirection(const QrFloat3D *pDirection);
    void GetSmokeWindDirection(QrFloat3D *pDirection) const;
    void SetSmokeRenderMode(QrSmokeRenderMode mode);
    void GetSmokeRenderMode(QrSmokeRenderMode *pMode) const;
    void SetSubdivisionParams(const QrSubdivisionParams *pParams);
    void GetSubdivisionParams(QrSubdivisionParams *pParams) const;

    void UploadGeometry(const QrGeometryUploadInfo *pUploadInfo);
    void UpdateGeometryTransform(const QrUpdateTransformInfo *pUpdateInfo);
    void UpdateGeometryTexCoords(const QrUpdateTexCoordsInfo *pUpdateInfo);
    void UpdateGeometryMaterial(const QrGeometryMaterialUpdateInfo *pUpdateInfo);
    void UpdateGeometryMaterials(uint32_t count, const QrGeometryMaterialUpdateInfo *pUpdateInfos);

    void UploadRasterizedGeometry(const QrRasterizedGeometryUploadInfo *pUploadInfo,
                                  const float *pViewProjection, const QrViewport *pViewport);
    QrResult UploadParticles(const QrParticleUploadInfo *pUploadInfo);
    void UploadDecal(const QrDecalUploadInfo *pUploadInfo);
    void UploadPortal(const QrPortalUploadInfo *pUploadInfo);

    void SubmitStaticGeometries();
    void StartNewStaticScene();

    void UploadDirectionalLight(const QrDirectionalLightUploadInfo *pLightInfo);
    void UploadSphericalLight(const QrSphericalLightUploadInfo *pLightInfo);
    void BeginDeferredLightUploads(uint32_t slot);
    void EndDeferredLightUploads();
    void FlushDeferredLightUploads();
    void SetParticleProxyGate(uint32_t gate, uint32_t glassParticles);
    void UploadSpotlight(const QrSpotLightUploadInfo *pLightInfo);
    void UploadPolygonalLight(const QrPolygonalLightUploadInfo *pLightInfo);
    void UploadTexturedAreaLight(const QrTexturedAreaLightUploadInfo *pLightInfo);

    void UploadTexturedAreaLights(const QrTexturedAreaLightUploadInfo *pLightInfos, uint32_t count);

    void UploadDtalGroups(const QrDtalGroupUploadBatch *pUploadInfo);

    void GetLightGridStats(QrLightGridStats *pStats);
    void GetLightGridList(uint32_t cell, uint64_t *pLightUniqueIds, uint32_t maxCount, uint32_t *pCount);
    void GetLightGridTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                          uint32_t maxCount, uint32_t *pCount);
    void SetLightGridReachOverrides(const uint64_t *pLightUniqueIds, const float *pReaches, uint32_t count);

    void UploadClusterSkyVisibility(const QrClusterSkyVisibilityUploadInfo *pInfo);

    void SetFogVolumes(uint32_t count, const QrFogVolume *pVolumes);
    void UploadDistortions(uint32_t count, const QrDistortionPrimitive *pPrimitives);
    QrResult AddScreenLiquidSplash(const QrScreenLiquidSplashInfo *pSplashInfo);
    QrResult TriggerScreenLiquidEmerge(QrScreenLiquidEmergeKind kind);
    QrResult ResetScreenLiquids();
    QrResult GetScreenLiquidsStatus(QrScreenLiquidsStatus *pOutStatus) const;

    QrResult SpawnParticleBurst(const QrParticleBurstInfo *pBurstInfo);
    QrResult SpawnLiquidSplash(const QrLiquidSplashInfo *pSplashInfo);
    QrResult AddLiquidWaveImpulse(const QrLiquidWaveImpulseInfo *pImpulseInfo);
    uint32_t ConsumeAutoLiquidSplashes(uint32_t maxEvents, QrAutoLiquidSplashEvent *pOutEvents);
    QrResult UploadParticleEmitters(uint32_t count, const QrParticleEmitterInfo *pEmitters);
    QrResult ResetGpuParticles();
    QrResult ConsumeGpuParticleScreenHits(QrGpuParticleScreenHits *pOutHits);
    QrResult CreateVectorField(const QrVectorFieldCreateInfo *pCreateInfo, QrVectorField *pResult);
    QrResult DestroyVectorField(QrVectorField vectorField);
    QrResult SetVectorFieldVolumes(uint32_t count, const QrVectorFieldVolume *pVolumes);
    QrResult StampSurfaceStain(const QrSurfaceStainInfo *pStainInfo);
    QrResult ClearSurfaceStains();
    QrResult GetSurfaceStainStats(QrSurfaceStainStats *pStats);
    QrResult SetMediumVolumes(uint32_t count, const QrMediumVolume *pVolumes);

    void CreateMaterial(const QrMaterialCreateInfo *pCreateInfo, QrMaterial *pResult);
    void CreateAnimatedMaterial(const QrAnimatedMaterialCreateInfo *pCreateInfo, QrMaterial *pResult);
    void ChangeAnimatedMaterialFrame(QrMaterial animatedMaterial, uint32_t frameIndex);
    void UpdateMaterial(const QrMaterialUpdateInfo *pUpdateInfo);
    void ReplaceMaterialContents(QrMaterial targetMaterial, const QrMaterialCreateInfo *pCreateInfo);
    bool CanUpdateMaterialContents(QrMaterial material, QrExtent2D size) const;
    void DestroyMaterial(QrMaterial material);

    void CreateSkyboxCubemap(const QrCubemapCreateInfo *pCreateInfo, QrCubemap *pResult);
    void DestroyCubemap(QrCubemap cubemap);

    void StartFrame(const QrStartFrameInfo *pStartInfo);
    void AcquireFrame();
    void DrawFrame(const QrDrawFrameInfo *pFrameInfo);

    bool IsSuspended() const;
    bool IsSurfaceUnavailable() const;
    bool IsRenderUpscaleTechniqueAvailable(QrRenderUpscaleTechnique technique) const;
    bool IsFrameGenerationAvailable(QrFrameGenerationMode mode) const;
    QrResult SetFrameGeneration(const QrFrameGenerationInfo *pInfo);
    QrResult GetFrameGenerationStatus(QrFrameGenerationStatus *pStatus) const;

    void GetFrameStats(uint32_t *pRays, uint32_t *pFpsX10) const;

    void GetFrameStatsEx(QrFrameStats *pStats) const;

    void GetIdTech8GpuTimings(QrIdTech8GpuTimings *pTimings) const;
    void GetComposePostGpuTimings(QrComposePostGpuTimings *pTimings) const;
    void GetWaterGpuTimings(QrWaterGpuTimings *pTimings) const;
    void GetLightMemoryDiagnostics(struct LightMemoryDiagnostics &outDiagnostics) const;
    void GetHybridCullingDiagnostics(struct HybridCullingDiagnostics &outDiagnostics) const;
    static uint32_t GetLastCulledDynamicGeomCount() noexcept;

    void UploadLanePush(uint32_t lane);
    void UploadLanePop();
    void SetUploadLockTracing(bool enable);
    void SetDynamicShapeSortedReuse(bool enable);
    void SetDynamicShapeHeadroom(uint32_t percent);
    void SetDynamicShapeRefit(bool enable);
    void SetMovableBlasRefit(bool enable);
    void ResetInstancedMeshes();
    void ResetUploadLockStats();
    void GetUploadLockStats(QrUploadLockStats *pStats) const;

    class UploadLockScope
    {
    public:
        UploadLockScope(VulkanDevice &device, std::mutex &mutex, uint32_t lane);
        ~UploadLockScope();
        UploadLockScope(const UploadLockScope &) = delete;
        UploadLockScope &operator=(const UploadLockScope &) = delete;

    private:
        VulkanDevice &device;
        uint32_t     lane;
        bool         enabled;
        uint64_t     waitNs;
        std::unique_lock<std::mutex> lock;
        uint64_t     holdStartNs;
    };

    void GetAdapterInfo(QrAdapterInfo *pInfo) const;
    QrResult GetGpuContext(QrayGpuContext *pContext) const;
    QrResult SetGpuFrameHooks(const QrayGpuFrameHooks *pHooks);
    bool GetDepthNdcImageHandles(uint32_t frameIndex,
                                 gpu::DepthNdcImageInfo &outInfo) const;
    bool GetMotionImageHandles(uint32_t frameIndex,
                               gpu::DepthNdcImageInfo &outMotion,
                               gpu::DepthNdcImageInfo &outMotionDlss) const;

    void RequestScreenshot(const char *pFilePath);

    QrResult GetFrameReadbackRequirements(QrFrameReadbackFormat format, QrBool32 includeUi,
                                          uint32_t *pWidth, uint32_t *pHeight, uint32_t *pRowPitch,
                                          uint64_t *pBufferSize) const;
    QrResult RequestFrameReadback(const QrFrameReadbackInfo *pInfo, uint64_t *pRequestId);
    QrResult GetFrameReadbackStatus(uint64_t requestId, QrBool32 *pDone) const;
    QrResult SetHdrDisplay(const QrHdrDisplayInfo *pInfo);
    QrResult GetHdrDisplayStatus(QrHdrDisplayStatus *pStatus) const;

    void Print(const char *pMessage) const;

private:
    struct BeginFrameCpuTimings
    {
        float frameFenceWaitMs = 0.0f;
        float presentWaitMs = 0.0f;
        float imageAcquireMs = 0.0f;
        float beginOtherMs = 0.0f;
    };

    void CreateInstance(const QrInstanceCreateInfo &info,
                        const QrayGpuRequirements &gpuRequirements);
    void CreateDevice(const QrayGpuRequirements &gpuRequirements);
    void CreateNvrhiDevice(const QrayGpuRequirements &gpuRequirements);
    void InitRhiFrameContextAndTextureTable(const QrInstanceCreateInfo *info);
    void InitOverlayLayoutsAndGpuParticles(const QrInstanceCreateInfo *info);
    void WireSurfaceStainPassToRtPasses();
    void WireLiquidWavePassToRtPasses();
    void BindProceduralSkyResourceCallbacks();
    void BindSurfaceStainResourceCallbacks();
    void BindLiquidWaveResourceCallbacks();
    void BindCloudsResourceCallbacks();
    void InitGodRaysAndLightShaftPasses(const QrInstanceCreateInfo *info);
    void InitIdTech8GiAndComposePasses(const QrInstanceCreateInfo *info);
    void InitVolumetricSmokePass(const QrInstanceCreateInfo *info, nvrhi::ITexture *blueNoiseTexture);
    void ConnectVolumetricSmokeEnvironment();
    void InitOpticalAndPostPasses(const QrInstanceCreateInfo *info);
    void WireOpticalPassesToSkeleton();
    void InitUpscalersAndFrameGeneration(const QrInstanceCreateInfo *info);
    void CreateSyncPrimitives();
    static VkSurfaceKHR GetSurfaceFromUser(VkInstance instance, const QrInstanceCreateInfo &info);
    void ValidateCreateInfo(const QrInstanceCreateInfo *pInfo);

    void DestroyInstance();
    void DestroyDevice();
    void DestroySyncPrimitives();
    void Destroy() noexcept;

    void LockSpatialFrame();
    void RecordHostWorldUp(const QrFloat3D &worldUp);
    struct InstancedMissScratch;
    void UpdateSubdCameraAndPrune(const float view[16]);
    bool TryUploadDynamicSubdividedCpuFallback(const QrGeometryUploadInfo &info);
    std::shared_ptr<const SubdStencilTable> SelectDynamicSubdTable(
        uint32_t frameIndex,
        const QrGeometryUploadInfo &info,
        const QrVertex *coarseQrPtr,
        SubdBuildConfig &buildCfg);
    bool TryReserveInstancedCacheMiss(uint32_t frameIndex,
                                      const QrGeometryUploadInfo &uploadInfo,
                                      uint64_t effectiveMeshKey,
                                      bool wantsSubd,
                                      InstancedMissScratch &scratch);
    void UploadDynamicGeometryPath(const QrGeometryUploadInfo *uploadInfo,
                                   QrGeometryUploadInfo &converted,
                                   std::vector<QrVertex> &convertedVertices,
                                   const struct DynamicGeometryBounds &dynBounds);
    void TrySubdivideRasterizedUpload(const QrRasterizedGeometryUploadInfo *&pUploadInfo,
                                      QrRasterizedGeometryUploadInfo &converted,
                                      std::vector<QrVertex> &coarseScratch,
                                      std::vector<QrVertex> &subdVerts,
                                      std::shared_ptr<const SubdStencilTable> &outTable);
    bool TryUploadInstancedGeometry(const QrGeometryUploadInfo &uploadInfo, bool reversesWinding);
    void UploadDynamicGeometryPrepared(const QrGeometryUploadInfo &info,
                                       const struct DynamicGeometryBounds &bounds,
                                       bool waterNormalsPreSmoothed);
    bool TryUploadDynamicSubdivided(const QrGeometryUploadInfo &info,
                                    const struct DynamicGeometryBounds &dynBounds);
    bool PrepareCpuSubdividedGeometry(const QrGeometryUploadInfo &info,
                                      QrGeometryUploadInfo &outInfo,
                                      std::vector<QrVertex> &outVertices,
                                      std::vector<uint32_t> &outIndices);
    bool ResolveSubdUploadSettings(const QrGeometryUploadInfo &info,
                                   const float localMin[3],
                                   const float localMax[3],
                                   bool localInit,
                                   SubdBuildConfig &outBuildCfg,
                                   SubdEvalOptions &outEvalOpts);
    QrSubdivisionParams GetSubdivisionParamsSnapshot() const;
    void NotifyGpuParticlesStaticSceneChanged();
    QrSmokeRenderMode CopyFogAndSmokeSnapshot(ShGlobalUniform *gu,
                                              std::array<QrFogVolume, QR_MAX_FOG_VOLUMES> &outFogVolumes,
                                              uint32_t &outFogVolumeCount) const;
    struct FrameParticleFeatureFlags;
    bool HasVolumetricSmokeFeature(const FrameParticleFeatureFlags &flags) const;
    bool HasActiveStainFeatureState(uint32_t frameIndex,
                                    const FrameParticleFeatureFlags &flags) const;
    void FillUniformSceneFeatureFlags(ShGlobalUniform *gu,
                                      const QrDrawFrameInfo &drawInfo,
                                      const FrameParticleFeatureFlags &flags) const;
    void FillUniform(ShGlobalUniform *gu, const QrDrawFrameInfo &drawInfo) const;
    void PrepareLightGridForFrame(const QrDrawFrameInfo &drawInfo, uint32_t frameIndex);
    void UpdateFrameStatsAndResolution(const QrDrawFrameInfo &drawInfo, uint32_t frameIndex);
    bool UpdateWorldSamplers(uint32_t frameIndex, const QrDrawFrameTexturesParams *pTexturesParams);

    VkCommandBuffer BeginFrame(const QrStartFrameInfo &startInfo);
    void FlushPendingPreFrameCmdLocked(uint32_t targetSlot);
    void SubmitInFrameMaterialCmdLocked(uint32_t frameIndex);
    void FinishFrameAndEndState(uint32_t frameIndex);
    void AcquireFrameImage(bool allowRecreate);
    void CompleteAcquireForPresent();
    bool TryAcquireFrameForSubmission(struct FrameSubmissionSynchronization &submission,
                                      class CpuFrameProfiler *cpuProfiler);
    void InvokeGpuFrameCallback(QrayGpuFramePhase phase,
                                nvrhi::ICommandList *pCommandList,
                                nvrhi::ITexture *pOutputColor,
                                nvrhi::ITexture *pBackBuffer,
                                uint32_t frameIndex);
    void RunDrawFrameHotReload(uint32_t frameIndex, class CpuFrameProfiler *cpuProfiler);
    void PrepareDrawFrameRenderInputs(const QrDrawFrameInfo &drawInfo,
                                      uint32_t frameIndex,
                                      class CpuFrameProfiler *cpuProfiler,
                                      VkCommandBuffer cmd,
                                      bool rhiActive);
    void RecordDrawFrameCpuStats();
    void RecordDrawFrameGpuStats();
    bool RenderThroughRhi(const QrDrawFrameInfo &drawInfo);
    void EndFrame(VkCommandBuffer cmd);

private:
    VkInstance          instance;
    VkDevice            device;
    VkSurfaceKHR        surface;

    FrameState          currentFrameState;

    SpatialFrame        spatialFrame;
    QrSpatialConvention spatialConvention = {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        QR_AXIS_POSITIVE_X,
        QR_AXIS_POSITIVE_Y,
        QR_AXIS_POSITIVE_Z,
        QR_TRUE,
        0,
        {},
    };
    std::atomic<bool>   spatialFrameLocked{ false };
    bool                smokeWindDirectionSet = false;
    QrFloat3D           smokeWindDirection = { { 0.45f, 0.20f, 0.87f } };
    QrSmokeRenderMode   smokeRenderMode = QR_SMOKE_RENDER_MODE_VOLUMETRIC;
    std::unordered_map<uint64_t, bool> geometryWindingFlips;

    uint32_t            frameId;

    VkFence             frameFences[MAX_FRAMES_IN_FLIGHT] = {};
    VkSemaphore         imageAvailableSemaphores[MAX_FRAMES_IN_FLIGHT] = {};
    VkSemaphore         inFrameSemaphores[MAX_FRAMES_IN_FLIGHT] = {};

    bool                frameFenceSubmitted[MAX_FRAMES_IN_FLIGHT] = {};
    bool                waitForOutOfFrameFence[MAX_FRAMES_IN_FLIGHT] = {};
    VkFence             outOfFrameFences[MAX_FRAMES_IN_FLIGHT] = {};

    std::shared_ptr<PhysicalDevice>         physDevice;
    std::shared_ptr<Queues>                 queues;
    std::shared_ptr<Swapchain>              swapchain;
    bool                                    presentWait2Enabled = false;
    bool                                    swapchainMaintenance1Enabled = false;
    bool                                    fullScreenExclusiveSupported = false;
    void                                   *win32Hwnd = nullptr;
    PFN_vkAcquireFullScreenExclusiveModeEXT acquireFullScreenExclusiveMode = nullptr;
    PFN_vkReleaseFullScreenExclusiveModeEXT releaseFullScreenExclusiveMode = nullptr;
    PFN_vkSetHdrMetadataEXT                 setHdrMetadata = nullptr;
    const char                             *printedPresentModeName = nullptr;
    uint32_t                                printedPresentImageCount = 0;
    bool                                    printedPresentWaitActive = false;
    bool                                    hasPrintedPresentMode = false;
    bool                                    printedRasterUploadWithoutFrame = false;
    bool                                    printedRasterOverflow = false;
    bool                                    printedParticlePointOverflow = false;
    uint32_t                                lastParticlePointOverflowWarnFrameId = 0;
    std::mutex                              screenshotMutex;
    std::string                             pendingScreenshotPath;

    std::shared_ptr<MemoryAllocator>        memAllocator;

    std::shared_ptr<CommandBufferManager>   cmdManager;

    std::shared_ptr<Framebuffers>           framebuffers;

    std::shared_ptr<GlobalUniform>          uniform;
    std::shared_ptr<Scene>                  scene;

    std::shared_ptr<ShaderManager>          shaderManager;
    std::shared_ptr<RasterizedDataCollector> rasterizedDataCollector;
    bool particleProxyGateOpen = true;
    bool lastReflRefrTraced = false;
    std::shared_ptr<DecalManager>           decalManager;
    std::shared_ptr<PortalList>             portalList;
    std::shared_ptr<Tonemapping>            tonemapping;
    std::shared_ptr<RayStats>               rayStats;
    std::shared_ptr<FidelityFX::FSR>             amdFsr;
    std::shared_ptr<FidelityFX::FrameGeneration> amdFrameGeneration;
    std::shared_ptr<DLSS>                   nvDlss;

    std::shared_ptr<SamplerManager>         worldSamplerManager;
    std::shared_ptr<SamplerManager>         genericSamplerManager;
    std::shared_ptr<BlueNoise>              blueNoise;
    std::shared_ptr<TextureManager>         textureManager;
    std::shared_ptr<CubemapManager>         cubemapManager;

    std::shared_ptr<rhi::RhiFrameContext>   rhiFrameContext;

    std::shared_ptr<rhi::RhiTextureTable>   rhiTextureTable;

    LibraryConfig::Config                   libconfig;
    VkDebugUtilsMessengerEXT                debugMessenger;
    std::unique_ptr<UserPrint>              userPrint;
    std::shared_ptr<UserFileLoad>           userFileLoad;

    std::vector<std::string>                enabledInstanceExtensions;
    std::vector<std::string>                enabledDeviceExtensions;
    QrayGpuRequirements                     gpuRequirements = {};
    bool                                    gpuRequirementsProvided = false;
    bool                                    timelineSemaphoreEnabled = false;
    bool                                    nvrhiUniformBufferUpdateAfterBind = false;
    QrayGpuFrameHooks                       gpuFrameHooks = {};
    bool                                    inGpuFrameCallback = false;

    std::unique_ptr<NvrhiContext>           nvrhi;
    std::shared_ptr<rhi::RhiAccelStructs>   rhiAccelStructs;
    std::shared_ptr<RhiRtPrimaryPass>       rhiRtPrimaryPass;
    std::shared_ptr<RhiRtDirectPass>        rhiRtDirectPass;
    std::shared_ptr<RhiRtIndirectPass>      rhiRtIndirectPass;
    std::shared_ptr<RhiIdTech8GiPass>       rhiIdTech8GiPass;
    std::shared_ptr<RhiWaterCausticsPass>   rhiWaterCausticsPass;
    std::shared_ptr<RhiWaterMurkPass>       rhiWaterMurkPass;
    std::shared_ptr<RhiRtComposePass>       rhiRtComposePass;
    std::shared_ptr<RhiBloomPass>           rhiBloomPass;
    std::shared_ptr<RhiDistortionPass>      rhiDistortionPass;
    std::shared_ptr<RhiMotionBlurPass>      rhiMotionBlurPass;
    std::shared_ptr<RhiShadowMapPass>       rhiShadowMapPass;
    std::shared_ptr<RhiRtGodRaysPass>       rhiRtGodRaysPass;
    std::shared_ptr<RhiLightShaftVolumePass> rhiLightShaftVolumePass;
    std::shared_ptr<RhiVolumetricSmokePass> rhiVolumetricSmokePass;
    void ResolveSceneUp(float outUp[3]);

    std::shared_ptr<RhiGpuParticlePass>     rhiGpuParticlePass;
    std::shared_ptr<RhiSurfaceStainPass>    rhiSurfaceStainPass;
    std::shared_ptr<RhiLiquidWavePass>      rhiLiquidWavePass;

    friend struct GpuParticleFrameBuilder;
    friend struct RhiFrameInputBuilder;
    uint32_t ResolveParticleMaterialTexture(QrMaterial material) const;

    uint32_t                                maxGpuParticleCount = 0u;
    mutable std::mutex                      gpuParticleMutex;
    uint32_t                                nextVectorFieldHandle = 1u;
    std::unordered_map<QrVectorField, uint32_t> vectorFieldSlots;
    std::vector<QrVectorFieldVolume>                      activeVectorFieldVolumes;
    std::vector<uint32_t>                                 activeVectorFieldAtlasSlots;
    std::vector<QrMediumVolume>                           activeMediumVolumes;
    uint64_t                                              mediumVolumesVersion = 0u;
    std::vector<QrParticleEmitterInfo>                    activeParticleEmitters;
    std::vector<RhiGpuParticlePass::EmitterRuntimeState>  activeEmitterStates;
    std::vector<uint32_t>                                 activeEmitterTextureIndices;
    std::vector<QrParticleBurstInfo>        pendingParticleBursts;
    std::vector<uint32_t>                   pendingParticleBurstTextureIndices;
    std::vector<QrSurfaceStainInfo>         pendingSurfaceStains;
    std::vector<QrLiquidWaveImpulseInfo>    pendingLiquidWaveImpulses;
    std::vector<RhiGpuParticlePass::SpawnSubmission>  frameParticleSpawnsScratch;
    std::vector<RhiGpuParticlePass::VolumeSubmission> frameParticleVolumesScratch;
    std::vector<QrMediumVolume>                       frameMediumVolumesScratch;
    std::vector<QrSurfaceStainInfo>                   frameSurfaceStainsScratch;
    std::vector<QrLiquidWaveImpulseInfo>              frameLiquidWaveImpulsesScratch;
    std::vector<VolumetricSmokePuff>                  frameUnderwaterCloudPuffsScratch;
    std::array<LightManager::LightShaft, LightManager::MAX_LIGHT_SHAFTS> godRaysLightShaftsScratch;
    float                                   lastHostWorldUp[3] = { 0.0f, 1.0f, 0.0f };
    bool                                    hasHostWorldUp = false;
    float                                   gpuParticleSimTime = 0.0f;
    UnderwaterLiquidClouds                  underwaterLiquidClouds;
    std::atomic<uint32_t>                   waterSlimeMediumVolumeCount{ 0u };
    std::vector<UnderwaterSmokeEvent>       pendingUnderwaterSmokeEvents;
    UnderwaterBubbleEmitter                 underwaterSmokeBubbleEmitter;
    std::vector<VolumetricSmokePuff>        combinedVolumetricSmokePuffs;

    std::shared_ptr<RhiRtReflRefrPass>      rhiRtReflRefrPass;

    std::shared_ptr<RhiProceduralSkyPass>   rhiProceduralSkyPass;
    std::shared_ptr<RhiCloudsPass>          rhiCloudsPass;

    std::shared_ptr<RhiRasterSkyPass>       rhiRasterSkyPass;

    std::shared_ptr<RhiRasterOverlayPass>   rhiRasterOverlayPass;

    std::vector<RasterizedDataCollector::DrawInfo> smokeDraws;
    std::vector<VolumetricSmokePuff>             compactedVolumetricSmokePuffs;
    std::vector<RasterizedDataCollector::DrawInfo> particleDraws;

    std::shared_ptr<RhiDecalPass>           rhiDecalPass;

    std::shared_ptr<RhiFsrPass>             rhiFsrPass;

    std::shared_ptr<RhiPostEffectPass>      rhiPostEffectPass;

    std::shared_ptr<RhiUiPass>              rhiUiPass;
    std::shared_ptr<NvrhiFrameSkeleton>     nvrhiFrameSkeleton;

    bool                                    warnedSkeletonRefusedFrame = false;

    std::array<QrFogVolume, QR_MAX_FOG_VOLUMES> fogVolumes{};
    uint32_t                                    fogVolumeCount = 0;

    static constexpr size_t                     kMaxFrameDistortionPrimitives = 256;
    std::vector<QrDistortionPrimitive>          frameDistortions;
    std::vector<DistortionPrimitive>            convertedDistortions;

    void ResolveManagedScreenLiquids(const QrDrawFrameInfo &drawInfo,
                                     const ShGlobalUniform *globalUniform,
                                     uint32_t upscaledWidth,
                                     uint32_t upscaledHeight,
                                     QrDrawFramePostEffectsParams &outPostEffectParams,
                                     ScreenLiquids::FrameOutput &outStorage);
    void SyncFrameGenerationBeforeRender();
    bool PrepareScreenshotAndFgDisableFlag(const QrDrawFrameInfo &drawInfo);
    bool ConfigureSwapchainAcquireForFrame(std::function<bool()> acquireForSubmission,
                                           std::function<bool()> &outDeferredAcquire);
    void FinishFrameGenerationAfterPresent();
    void WaitForFrameGenerationSlotIfNeeded(uint32_t frameIndex, CpuFrameProfiler *cpuProfiler);
    void DestroySwapchainAndFrameGeneration() noexcept;

    mutable std::mutex                      screenLiquidsMutex;
    ScreenLiquids                           screenLiquids;

    mutable std::mutex                      subdParamsMutex;
    QrSubdivisionParams                     subdParams = {
        QR_TRUE,
        QR_SUBDIVISION_SCHEME_LOOP,
        2u,
        45.0f,
        0.25f,
        QR_FALSE,
        8.0f,
        22.0f,
    };
    bool                                    hasPrevCameraPos = false;
    float                                   prevCameraPos[3] = {};
    SubdivisionCache                        subdCache;

    bool                                    rayCullBackFacingTriangles;
    bool                                    allowGeometryWithSkyFlag;

    bool                                    rasterizedVertexColorGamma;

    RenderResolutionHelper                  renderResolution;

    std::optional<QrRenderUpscaleTechnique> lastUpscaleTechnique;

    double                                  previousFrameTime;
    double                                  currentFrameTime;

    mutable std::mutex                      frameStatsMutex;
    uint32_t                                statsRays = 0;
    uint32_t                                statsRaysPerCategory[RAY_STATS_CATEGORY_COUNT] = {};
    uint32_t                                lastGpuChunkVisMask[RAY_STATS_CHUNK_VIS_WORDS] = {};
    uint32_t                                lastUploadedSmokePuffCount = 0;
    bool                                    hasValidGpuChunkFeedback = false;
    uint32_t                                statsFpsX10 = 0;
    float                                   statsSmoothedFps = 0.0f;
    bool                                    statsGpuTimingValid = false;
    float                                   statsGpuFrameMs = 0.0f;
    float                                   statsGpuPassMs[QR_GPU_PASS_COUNT] = {};
    std::array<float, QR_CPU_PASS_COUNT>    statsCpuPassMs{};
    std::mutex                              geometryUploadMutex;
    std::mutex                              rasterUploadMutex;
    std::mutex                              decalUploadMutex;
    std::mutex                              portalUploadMutex;
    std::mutex                              distortionUploadMutex;
    mutable std::mutex                      fogAndSmokeMutex;
    mutable std::mutex                      materialUploadMutex;
    std::atomic<uint64_t>                   uploadLockWaitSumNs[QR_UPLOAD_LANE_COUNT]{};
    std::atomic<uint64_t>                   uploadLockWaitMaxNs[QR_UPLOAD_LANE_COUNT]{};
    std::atomic<uint64_t>                   uploadLockHoldSumNs[QR_UPLOAD_LANE_COUNT]{};
    std::atomic<uint64_t>                   uploadLockHoldMaxNs[QR_UPLOAD_LANE_COUNT]{};
    std::atomic<uint64_t>                   uploadLockCalls[QR_UPLOAD_LANE_COUNT]{};
    std::atomic<bool>                       uploadLockTracing{false};
    CpuFrameProfiler                        cpuFrameProfiler;
    BeginFrameCpuTimings                    pendingBeginFrameCpuTimings;
    FrameAcquireGate                        frameAcquireGate;
    VkCommandBuffer                         pendingPreFrameCmd = VK_NULL_HANDLE;
    uint32_t                                pendingPreFrameCmdFrameIndex = 0;
    bool                                    statsCpuTimingValid = false;
    bool                                    statsRenderedUiOnly = false;
    std::atomic<uint32_t>                   statsApiCallsGeometry{0};
    std::atomic<uint32_t>                   statsApiCallsRasterized{0};
    std::atomic<uint32_t>                   statsApiCallsLights{0};
    uint64_t                                statsRasterUploadBytes = 0;
    uint32_t                                statsRasterUploadDroppedBatches = 0;
};
}
