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

#include "VulkanDevice.h"
#include "GpuContextInternal.h"
#include "LightBudget.h"
#include "VisibilityChunkGraph.h"
#include "QrException.h"
#include "LightVolume.h"
#include <qray/gpu_context.h>

#include <atomic>

using namespace qray;

static_assert(sizeof(QrParticlePoint) == 24, "QrParticlePoint must stay 24 bytes");

constexpr uint32_t MAX_DEVICE_COUNT = 8;
static rgl::unordered_map<QrInstance, std::unique_ptr<VulkanDevice>> G_DEVICES;

static std::atomic<uint32_t> G_EntryPointCalls{ 0 };

static QrInstance GetNextID()
{
    static std::atomic<uintptr_t> nextId{ 1024 };

    while (true)
    {
        uintptr_t raw = nextId.fetch_add(1, std::memory_order_relaxed);
        if (raw < 1024)
        {
            raw = 1024;
            nextId.store(1025, std::memory_order_relaxed);
        }

        const QrInstance candidate = reinterpret_cast<QrInstance>(raw);
        if (G_DEVICES.find(candidate) == G_DEVICES.end())
        {
            return candidate;
        }
    }
}

static VulkanDevice &GetDevice(QrInstance qrInstance)
{
    auto it = G_DEVICES.find(qrInstance);

    if (it == G_DEVICES.end())
    {
        throw QrException(QR_WRONG_INSTANCE);
    }

    return *(it->second);
}

static void TryPrintError(QrInstance qrInstance, const char *pMessage)
{
    auto it = G_DEVICES.find(qrInstance);

    if (it != G_DEVICES.end())
    {
        it->second->Print(pMessage);
    }
}

static QrResult CreateInstanceInternal(const QrInstanceCreateInfo *pInfo,
                                       const QrayGpuRequirements *pGpuRequirements,
                                       QrInstance *pResult)
{
    if (pResult == nullptr)
        return QR_WRONG_ARGUMENT;

    *pResult = nullptr;

    if (pInfo == nullptr)
        return QR_WRONG_ARGUMENT;

    const QrResult requirementsResult = qray::qrayValidateGpuRequirements(pGpuRequirements);
    if (requirementsResult != QR_SUCCESS)
        return requirementsResult;

    if (G_DEVICES.size() >= MAX_DEVICE_COUNT)
    {
        return QR_TOO_MANY_INSTANCES;
    }

    const QrInstance qrInstance = GetNextID();
    assert(G_DEVICES.find(qrInstance) == G_DEVICES.end());

    try
    {
        G_DEVICES[qrInstance] = std::make_unique<VulkanDevice>(pInfo, pGpuRequirements);
        *pResult = qrInstance;
    }
    catch (QrException &e)
    {
        if (pInfo != nullptr && pInfo->pfnPrint != nullptr)
        {
            pInfo->pfnPrint(e.what(), pInfo->pUserPrintData);
        }

        return e.GetErrorCode();
    }
    return QR_SUCCESS;
}

QrResult qrCreateInstance(const QrInstanceCreateInfo *pInfo, QrInstance *pResult)
{
    return CreateInstanceInternal(pInfo, nullptr, pResult);
}

QrResult qray::qrCreateInstanceWithGpuRequirements(
    const QrInstanceCreateInfo *pInfo,
    const QrayGpuRequirements *pGpuRequirements,
    QrInstance *pResult)
{
    return CreateInstanceInternal(pInfo, pGpuRequirements, pResult);
}

QrResult qray::qrGetGpuContext(QrInstance qrInstance, QrayGpuContext *pContext)
{
    try
    {
        return GetDevice(qrInstance).GetGpuContext(pContext);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
}

QrResult qray::qrSetGpuFrameHooks(QrInstance qrInstance,
                                  const QrayGpuFrameHooks *pHooks)
{
    try
    {
        return GetDevice(qrInstance).SetGpuFrameHooks(pHooks);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
}

bool qray::gpu::GetInstanceDepthNdcImage(
    QrInstance qrInstance, uint32_t frameIndex, DepthNdcImageInfo &outInfo)
{
    outInfo = {};

    try
    {
        return GetDevice(qrInstance).GetDepthNdcImageHandles(frameIndex, outInfo);
    }
    catch (...)
    {
        return false;
    }
}

bool qray::gpu::GetInstanceMotionImages(
    QrInstance qrInstance,
    uint32_t frameIndex,
    DepthNdcImageInfo &outMotion,
    DepthNdcImageInfo &outMotionDlss)
{
    outMotion = {};
    outMotionDlss = {};

    try
    {
        return GetDevice(qrInstance).GetMotionImageHandles(frameIndex, outMotion, outMotionDlss);
    }
    catch (...)
    {
        outMotion = {};
        outMotionDlss = {};
        return false;
    }
}

QrResult qrDestroyInstance(QrInstance qrInstance)
{
    if (G_DEVICES.find(qrInstance) == G_DEVICES.end())
    {
        return QR_WRONG_INSTANCE;
    }

    try
    {
        G_DEVICES.erase(qrInstance);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
    return QR_SUCCESS;
}

template<typename Func, typename... Args> requires (
    std::is_same_v< std::invoke_result_t<Func, VulkanDevice, Args...>, void>
    )
static auto Call(QrInstance qrInstance, Func f, Args&&... args)
{
    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);

        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);

        if (dev.IsSuspended())
        {
            return QR_SUCCESS;
        }

        (dev.*f)(std::forward<Args>(args)...);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
    return QR_SUCCESS;
}

template<typename Func, typename... Args> requires (
    !std::is_same_v< std::invoke_result_t<Func, VulkanDevice, Args...>, void> &&
    std::is_default_constructible_v< std::invoke_result_t<Func, VulkanDevice, Args...> >
    )
static auto Call(QrInstance qrInstance, Func f, Args&&... args)
{
    using ReturnType = std::invoke_result_t<Func, VulkanDevice, Args...>;

    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);

        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);

        if (!dev.IsSuspended())
        {
            return (dev.*f)(std::forward<Args>(args)...);
        }
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        if constexpr (std::is_same_v<ReturnType, QrResult>)
        {
            return e.GetErrorCode();
        }
    }
    return ReturnType{};
}

template<typename Func, typename... Args> requires (
    std::is_same_v< std::invoke_result_t<Func, VulkanDevice, Args...>, void>
    )
static QrResult CallAlways(QrInstance qrInstance, Func f, Args&&... args)
{
    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);

        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);
        (dev.*f)(std::forward<Args>(args)...);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
    return QR_SUCCESS;
}

template<typename Func, typename... Args> requires (
    std::is_same_v< std::invoke_result_t<Func, VulkanDevice, Args...>, QrResult>
    )
static QrResult CallAlways(QrInstance qrInstance, Func f, Args&&... args)
{
    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);

        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);
        return (dev.*f)(std::forward<Args>(args)...);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
}

QrResult qrSetSpatialConvention(QrInstance qrInstance, const QrSpatialConvention *pConvention)
{
    return CallAlways(qrInstance, &VulkanDevice::SetSpatialConvention, pConvention);
}

QrResult qrGetSpatialConvention(QrInstance qrInstance, QrSpatialConvention *pConvention)
{
    return CallAlways(qrInstance, &VulkanDevice::GetSpatialConvention, pConvention);
}

QrResult qrSetSmokeWindDirection(QrInstance qrInstance, const QrFloat3D *pDirection)
{
    return CallAlways(qrInstance, &VulkanDevice::SetSmokeWindDirection, pDirection);
}

QrResult qrGetSmokeWindDirection(QrInstance qrInstance, QrFloat3D *pDirection)
{
    return CallAlways(qrInstance, &VulkanDevice::GetSmokeWindDirection, pDirection);
}

QrResult qrSetSmokeRenderMode(QrInstance qrInstance, QrSmokeRenderMode mode)
{
    return CallAlways(qrInstance, &VulkanDevice::SetSmokeRenderMode, mode);
}

QrResult qrGetSmokeRenderMode(QrInstance qrInstance, QrSmokeRenderMode *pMode)
{
    return CallAlways(qrInstance, &VulkanDevice::GetSmokeRenderMode, pMode);
}

QrResult qrUploadGeometry(QrInstance qrInstance, const QrGeometryUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadGeometry, pUploadInfo );
}

QrResult qrUpdateGeometryTransform(QrInstance qrInstance, const QrUpdateTransformInfo* pUpdateInfo)
{
    return Call(qrInstance, &VulkanDevice::UpdateGeometryTransform, pUpdateInfo);
}

QrResult qrUpdateGeometryTexCoords(QrInstance qrInstance, const QrUpdateTexCoordsInfo *pUpdateInfo)
{
    return Call(qrInstance, &VulkanDevice::UpdateGeometryTexCoords, pUpdateInfo);
}

QrResult qrUploadRasterizedGeometry(QrInstance qrInstance, const QrRasterizedGeometryUploadInfo *pUploadInfo,
                                    const float *pViewProjection, const QrViewport *pViewport)
{
    return Call(qrInstance, &VulkanDevice::UploadRasterizedGeometry, pUploadInfo, pViewProjection, pViewport);
}

QrResult qrUploadLanePush(QrInstance qrInstance, uint32_t lane)
{
    return Call(qrInstance, &VulkanDevice::UploadLanePush, lane);
}

QrResult qrUploadLanePop(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::UploadLanePop);
}

QrResult qrSetUploadLockTracing(QrInstance qrInstance, QrBool32 enable)
{
    return Call(qrInstance, &VulkanDevice::SetUploadLockTracing, enable != 0);
}

QrResult qrSetDynamicShapeSortedReuse(QrInstance qrInstance, QrBool32 enable)
{
    return Call(qrInstance, &VulkanDevice::SetDynamicShapeSortedReuse, enable != 0);
}

QrResult qrSetDynamicShapeHeadroom(QrInstance qrInstance, uint32_t percent)
{
    return Call(qrInstance, &VulkanDevice::SetDynamicShapeHeadroom, percent);
}

QrResult qrSetDynamicShapeRefit(QrInstance qrInstance, QrBool32 enable)
{
    return Call(qrInstance, &VulkanDevice::SetDynamicShapeRefit, enable != 0);
}

QrResult qrSetMovableBlasRefit(QrInstance qrInstance, QrBool32 enable)
{
    return Call(qrInstance, &VulkanDevice::SetMovableBlasRefit, enable != 0);
}

QrResult qrResetInstancedMeshes(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::ResetInstancedMeshes);
}

QrResult qrUploadLockStatsReset(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::ResetUploadLockStats);
}

QrResult qrGetUploadLockStats(QrInstance qrInstance, QrUploadLockStats *pStats)
{
    return Call(qrInstance, &VulkanDevice::GetUploadLockStats, pStats);
}

QrResult qrUploadParticles(QrInstance qrInstance, const QrParticleUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadParticles, pUploadInfo);
}

QrResult qrUploadDecal(QrInstance qrInstance, const QrDecalUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadDecal, pUploadInfo);
}

QrResult qrUploadPortal(QrInstance qrInstance, const QrPortalUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadPortal, pUploadInfo);
}

QrResult qrBeginStaticGeometries(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::StartNewStaticScene);
}

QrResult qrSubmitStaticGeometries(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::SubmitStaticGeometries);
}

QrResult qrUploadDirectionalLight(QrInstance qrInstance, const QrDirectionalLightUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadDirectionalLight, pUploadInfo);
}

QrResult qrUploadSphericalLight(QrInstance qrInstance, const QrSphericalLightUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadSphericalLight, pUploadInfo);
}

QrResult qrUploadSpotLight(QrInstance qrInstance, const QrSpotLightUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadSpotlight, pUploadInfo);
}

QrResult qrBeginDeferredLightUploads(QrInstance qrInstance, uint32_t slot)
{
    return Call(qrInstance, &VulkanDevice::BeginDeferredLightUploads, slot);
}

QrResult qrEndDeferredLightUploads(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::EndDeferredLightUploads);
}

QrResult qrFlushDeferredLightUploads(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::FlushDeferredLightUploads);
}

QrResult qrSetParticleProxyGate(QrInstance qrInstance, uint32_t gate, uint32_t glassParticles)
{
    return Call(qrInstance, &VulkanDevice::SetParticleProxyGate, gate, glassParticles);
}

QrResult qrUploadPolygonalLight(QrInstance qrInstance, const QrPolygonalLightUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadPolygonalLight, pUploadInfo);
}

QrResult qrUploadTexturedAreaLight(QrInstance qrInstance, const QrTexturedAreaLightUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadTexturedAreaLight, pUploadInfo);
}

QrResult qrUploadTexturedAreaLights(QrInstance qrInstance, const QrTexturedAreaLightUploadInfo *pUploadInfos,
                                    uint32_t count)
{
    return Call(qrInstance, &VulkanDevice::UploadTexturedAreaLights, pUploadInfos, count);
}

QrResult qrUploadDtalGroups(QrInstance qrInstance, const QrDtalGroupUploadBatch *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadDtalGroups, pUploadInfo);
}

QrResult qrGetLightGridStats(QrInstance qrInstance, QrLightGridStats *pStats)
{
    return Call(qrInstance, &VulkanDevice::GetLightGridStats, pStats);
}

QrResult qrGetIdTech8GpuTimings(QrInstance qrInstance, QrIdTech8GpuTimings *pTimings)
{
    return Call(qrInstance, &VulkanDevice::GetIdTech8GpuTimings, pTimings);
}

QrResult qrGetComposePostGpuTimings(QrInstance qrInstance, QrComposePostGpuTimings *pTimings)
{
    return Call(qrInstance, &VulkanDevice::GetComposePostGpuTimings, pTimings);
}

QrResult qrGetWaterGpuTimings(QrInstance qrInstance, QrWaterGpuTimings *pTimings)
{
    return Call(qrInstance, &VulkanDevice::GetWaterGpuTimings, pTimings);
}

QrResult qrGetLightGridList(QrInstance qrInstance, uint32_t cell, uint64_t *pLightUniqueIds, uint32_t maxCount,
                            uint32_t *pCount)
{
    return Call(qrInstance, &VulkanDevice::GetLightGridList, cell, pLightUniqueIds, maxCount, pCount);
}

QrResult qrGetLightGridTail(QrInstance qrInstance, uint32_t cell, QrLightGridTailEntry *pEntries,
                            float *pBeta, uint32_t maxCount, uint32_t *pCount)
{
    return Call(qrInstance, &VulkanDevice::GetLightGridTail, cell, pEntries, pBeta, maxCount, pCount);
}

QrResult qrSetLightGridReachOverrides(QrInstance qrInstance, const uint64_t *pLightUniqueIds,
                                      const float *pReaches, uint32_t count)
{
    return Call(qrInstance, &VulkanDevice::SetLightGridReachOverrides, pLightUniqueIds, pReaches, count);
}

QrResult qrUploadClusterSkyVisibility(QrInstance qrInstance, const QrClusterSkyVisibilityUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadClusterSkyVisibility, pUploadInfo);
}

QrResult qrUploadVisibilityTopology(QrInstance qrInstance, const QrVisibilityTopologyUploadInfo *pUploadInfo)
{
    return Call(qrInstance, &VulkanDevice::UploadVisibilityTopology, pUploadInfo);
}

QrResult qrSetVisibilityPortalStates(QrInstance qrInstance, const uint32_t *pPortalIndices,
                                     const QrVisibilityPortalFlags *pFlags, uint32_t count)
{
    return Call(qrInstance, &VulkanDevice::SetVisibilityPortalStates, pPortalIndices, pFlags, count);
}

QrResult qrSetVisibilityCameraZone(QrInstance qrInstance, uint32_t zoneIndex)
{
    return Call(qrInstance, &VulkanDevice::SetVisibilityCameraZone, zoneIndex);
}

QrResult qrSetLightVisibilityZones(QrInstance qrInstance, const uint64_t *pLightUniqueIds,
                                   const uint32_t *pZoneIds, uint32_t count)
{
    return Call(qrInstance, &VulkanDevice::SetLightVisibilityZones, pLightUniqueIds, pZoneIds, count);
}

QrResult qrGetVisibilityCullingStats(QrInstance qrInstance, QrVisibilityCullingStats *pOutStats)
{
    if (pOutStats == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    return Call(qrInstance, &VulkanDevice::GetVisibilityCullingStats, pOutStats);
}

QrResult qrCreateMaterial(QrInstance qrInstance, const QrMaterialCreateInfo *pCreateInfo, QrMaterial *pResult)
{
    if (pResult == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    *pResult = QR_NO_MATERIAL;
    return Call(qrInstance, &VulkanDevice::CreateMaterial, pCreateInfo, pResult);
}

QrResult qrCreateAnimatedMaterial(QrInstance qrInstance, const QrAnimatedMaterialCreateInfo *pCreateInfo, QrMaterial *pResult)
{
    if (pResult == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    *pResult = QR_NO_MATERIAL;
    return Call(qrInstance, &VulkanDevice::CreateAnimatedMaterial, pCreateInfo, pResult);
}

QrResult qrChangeAnimatedMaterialFrame(QrInstance qrInstance, QrMaterial animatedMaterial, uint32_t frameIndex)
{
    return Call(qrInstance, &VulkanDevice::ChangeAnimatedMaterialFrame, animatedMaterial, frameIndex);
}

QrResult qrUpdateMaterialContents(QrInstance qrInstance, const QrMaterialUpdateInfo *pUpdateInfo)
{
    return Call(qrInstance, &VulkanDevice::UpdateMaterial, pUpdateInfo);
}

QrResult qrCanUpdateMaterialContents(QrInstance qrInstance, QrMaterial material, QrExtent2D size)
{
    if (material == QR_NO_MATERIAL)
    {
        return QR_WRONG_ARGUMENT;
    }

    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);
        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);

        if (dev.IsSuspended())
        {
            return QR_CANT_UPDATE_MATERIAL;
        }

        return dev.CanUpdateMaterialContents(material, size) ? QR_SUCCESS : QR_CANT_UPDATE_MATERIAL;
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
}

QrResult qrDestroyMaterial(QrInstance qrInstance, QrMaterial material)
{
    return Call(qrInstance, &VulkanDevice::DestroyMaterial, material);
}

QrResult qrCreateCubemap(QrInstance qrInstance, const QrCubemapCreateInfo *pCreateInfo, QrCubemap *pResult)
{
    if (pResult == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    *pResult = QR_EMPTY_CUBEMAP;
    return Call(qrInstance, &VulkanDevice::CreateSkyboxCubemap, pCreateInfo, pResult);
}

QrResult qrDestroyCubemap(QrInstance qrInstance, QrCubemap cubemap)
{
    return Call(qrInstance, &VulkanDevice::DestroyCubemap, cubemap);
}

QrResult qrStartFrame(QrInstance qrInstance, const QrStartFrameInfo *pStartInfo)
{
    G_EntryPointCalls.store(0, std::memory_order_relaxed);

    return Call(qrInstance, &VulkanDevice::StartFrame, pStartInfo);
}

QrResult qrAcquireFrame(QrInstance qrInstance)
{
    return Call(qrInstance, &VulkanDevice::AcquireFrame);
}

QrResult qrDrawFrame(QrInstance qrInstance, const QrDrawFrameInfo *pDrawInfo)
{
    return Call(qrInstance, &VulkanDevice::DrawFrame, pDrawInfo);
}

QrResult qrSetFogVolumes(QrInstance qrInstance, uint32_t count, const QrFogVolume *pVolumes)
{
    return Call(qrInstance, &VulkanDevice::SetFogVolumes, count, pVolumes);
}

template<typename Func, typename... Args>
static QrResult CallDirectResult(QrInstance qrInstance, Func f, Args&&... args)
{
    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);
        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);
        return (dev.*f)(std::forward<Args>(args)...);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return e.GetErrorCode();
    }
}

template<typename Func, typename... Args>
static QrResult CallParticleApi(QrInstance qrInstance, Func f, Args&&... args)
{
    return CallDirectResult(qrInstance, f, std::forward<Args>(args)...);
}

QrResult qrSpawnParticleBurst(QrInstance qrInstance, const QrParticleBurstInfo *pBurstInfo)
{
    return CallParticleApi(qrInstance, &VulkanDevice::SpawnParticleBurst, pBurstInfo);
}

QrResult qrUploadParticleEmitters(QrInstance qrInstance, uint32_t count, const QrParticleEmitterInfo *pEmitters)
{
    return CallParticleApi(qrInstance, &VulkanDevice::UploadParticleEmitters, count, pEmitters);
}

QrResult qrResetGpuParticles(QrInstance qrInstance)
{
    return CallParticleApi(qrInstance, &VulkanDevice::ResetGpuParticles);
}

QrResult qrConsumeGpuParticleScreenHits(QrInstance qrInstance, QrGpuParticleScreenHits *pOutHits)
{
    return CallParticleApi(qrInstance, &VulkanDevice::ConsumeGpuParticleScreenHits, pOutHits);
}

QrResult qrCreateVectorField(QrInstance qrInstance, const QrVectorFieldCreateInfo *pCreateInfo, QrVectorField *pResult)
{
    return CallParticleApi(qrInstance, &VulkanDevice::CreateVectorField, pCreateInfo, pResult);
}

QrResult qrDestroyVectorField(QrInstance qrInstance, QrVectorField vectorField)
{
    return CallParticleApi(qrInstance, &VulkanDevice::DestroyVectorField, vectorField);
}

QrResult qrSetVectorFieldVolumes(QrInstance qrInstance, uint32_t count, const QrVectorFieldVolume *pVolumes)
{
    return CallParticleApi(qrInstance, &VulkanDevice::SetVectorFieldVolumes, count, pVolumes);
}

QrResult qrStampSurfaceStain(QrInstance qrInstance, const QrSurfaceStainInfo *pStainInfo)
{
    return CallParticleApi(qrInstance, &VulkanDevice::StampSurfaceStain, pStainInfo);
}

QrResult qrClearSurfaceStains(QrInstance qrInstance)
{
    return CallParticleApi(qrInstance, &VulkanDevice::ClearSurfaceStains);
}

QrResult qrGetSurfaceStainStats(QrInstance qrInstance, QrSurfaceStainStats *pOutStats)
{
    return CallParticleApi(qrInstance, &VulkanDevice::GetSurfaceStainStats, pOutStats);
}

QrResult qrSetMediumVolumes(QrInstance qrInstance, uint32_t count, const QrMediumVolume *pVolumes)
{
    return CallParticleApi(qrInstance, &VulkanDevice::SetMediumVolumes, count, pVolumes);
}

QrResult qrSpawnLiquidSplash(QrInstance qrInstance, const QrLiquidSplashInfo *pSplashInfo)
{
    return CallParticleApi(qrInstance, &VulkanDevice::SpawnLiquidSplash, pSplashInfo);
}

QrResult qrAddLiquidWaveImpulse(QrInstance qrInstance, const QrLiquidWaveImpulseInfo *pImpulseInfo)
{
    return CallParticleApi(qrInstance, &VulkanDevice::AddLiquidWaveImpulse, pImpulseInfo);
}

uint32_t qrConsumeAutoLiquidSplashes(QrInstance qrInstance,
                                     uint32_t maxEvents,
                                     QrAutoLiquidSplashEvent *pOutEvents)
{
    if (pOutEvents == nullptr || maxEvents == 0u)
    {
        return 0u;
    }
    try
    {
        VulkanDevice &dev = GetDevice(qrInstance);
        G_EntryPointCalls.fetch_add(1, std::memory_order_relaxed);
        return dev.ConsumeAutoLiquidSplashes(maxEvents, pOutEvents);
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
        return 0u;
    }
}

QrResult qrUploadDistortions(QrInstance qrInstance, uint32_t count, const QrDistortionPrimitive *pPrimitives)
{
    return Call(qrInstance, &VulkanDevice::UploadDistortions, count, pPrimitives);
}

QrResult qrAddScreenLiquidSplash(QrInstance qrInstance, const QrScreenLiquidSplashInfo *pSplashInfo)
{
    return CallDirectResult(qrInstance, &VulkanDevice::AddScreenLiquidSplash, pSplashInfo);
}

QrResult qrTriggerScreenLiquidEmerge(QrInstance qrInstance, QrScreenLiquidEmergeKind kind)
{
    return CallDirectResult(qrInstance, &VulkanDevice::TriggerScreenLiquidEmerge, kind);
}

QrResult qrResetScreenLiquids(QrInstance qrInstance)
{
    return CallDirectResult(qrInstance, &VulkanDevice::ResetScreenLiquids);
}

QrResult qrGetScreenLiquidsStatus(QrInstance qrInstance, QrScreenLiquidsStatus *pOutStatus)
{
    return CallDirectResult(qrInstance, &VulkanDevice::GetScreenLiquidsStatus, pOutStatus);
}

QrBool32 qrIsRenderUpscaleTechniqueAvailable(QrInstance qrInstance, QrRenderUpscaleTechnique technique)
{
    return Call(qrInstance, &VulkanDevice::IsRenderUpscaleTechniqueAvailable, technique);
}

QrBool32 qrIsFrameGenerationAvailable(QrInstance qrInstance, QrFrameGenerationMode mode)
{
    return Call(qrInstance, &VulkanDevice::IsFrameGenerationAvailable, mode);
}

QrResult qrSetFrameGeneration(QrInstance qrInstance, const QrFrameGenerationInfo *pInfo)
{
    return Call(qrInstance, &VulkanDevice::SetFrameGeneration, pInfo);
}

QrResult qrGetFrameGenerationStatus(QrInstance qrInstance, QrFrameGenerationStatus *pStatus)
{
    return Call(qrInstance, &VulkanDevice::GetFrameGenerationStatus, pStatus);
}

QrBool32 qrIsSuspended(QrInstance qrInstance)
{
    try
    {
        return GetDevice(qrInstance).IsSurfaceUnavailable() ? QR_TRUE : QR_FALSE;
    }
    catch (QrException &e)
    {
        TryPrintError(qrInstance, e.what());
    }

    return QR_TRUE;
}

QrResult qrGetFrameStats(QrInstance qrInstance, uint32_t *pRays, uint32_t *pFpsX10)
{
    return Call(qrInstance, &VulkanDevice::GetFrameStats, pRays, pFpsX10);
}

QrResult qrGetFrameStatsEx(QrInstance qrInstance, QrFrameStats *pStats)
{
    QrResult r = Call(qrInstance, &VulkanDevice::GetFrameStatsEx, pStats);

    if (r == QR_SUCCESS && pStats != nullptr)
    {
        pStats->apiCalls = G_EntryPointCalls.load(std::memory_order_relaxed);
    }

    return r;
}

QrResult qrGetAdapterInfo(QrInstance qrInstance, QrAdapterInfo *pInfo)
{
    return Call(qrInstance, &VulkanDevice::GetAdapterInfo, pInfo);
}

QrResult qrRequestScreenshot(QrInstance qrInstance, const char *pFilePath)
{
    return Call(qrInstance, &VulkanDevice::RequestScreenshot, pFilePath);
}

QrResult qrGetFrameReadbackRequirements(QrInstance qrInstance, QrFrameReadbackFormat format,
                                        QrBool32 includeUi, uint32_t *pWidth, uint32_t *pHeight,
                                        uint32_t *pRowPitch, uint64_t *pBufferSize)
{
    return Call(qrInstance, &VulkanDevice::GetFrameReadbackRequirements, format, includeUi,
                pWidth, pHeight, pRowPitch, pBufferSize);
}

QrResult qrRequestFrameReadback(QrInstance qrInstance, const QrFrameReadbackInfo *pInfo,
                                uint64_t *pRequestId)
{
    return Call(qrInstance, &VulkanDevice::RequestFrameReadback, pInfo, pRequestId);
}

QrResult qrGetFrameReadbackStatus(QrInstance qrInstance, uint64_t requestId, QrBool32 *pDone)
{
    return Call(qrInstance, &VulkanDevice::GetFrameReadbackStatus, requestId, pDone);
}

QrResult qrSetHdrDisplay(QrInstance qrInstance, const QrHdrDisplayInfo *pInfo)
{
    return Call(qrInstance, &VulkanDevice::SetHdrDisplay, pInfo);
}

QrResult qrGetHdrDisplayStatus(QrInstance qrInstance, QrHdrDisplayStatus *pStatus)
{
    return CallAlways(qrInstance, &VulkanDevice::GetHdrDisplayStatus, pStatus);
}

const char *qrGetCpuPassName(uint32_t passIndex)
{
    static const char *const names[QR_CPU_PASS_COUNT] =
    {
        "prepare",
        "hot reload",
        "descriptors",
        "staging",
        "legacy AS",
        "slot wait",
        "slot GC",
        "GPU queries",
        "RHI setup",
        "scene record",
        "compose",
        "upscale",
        "post",
        "UI record",
        "postui",
        "present record",
        "RHI submit",
        "legacy submit",
        "present",
        "frame fence wait",
        "present wait",
        "image acquire",
        "begin other",
        "present fence wait",
    };
    return passIndex < QR_CPU_PASS_COUNT ? names[passIndex] : "";
}

const char *qrGetGpuPassName(uint32_t passIndex)
{
    static const char *const passNames[QR_GPU_PASS_COUNT] =
    {
        "setup",
        "clouds",
        "sky",
        "primary",
        "decals",
        "godrays",
        "reflrefr",
        "reflgodr",
        "gradient",
        "direct",
        "indirect",
        "compose",
        "upscale",
        "post",
        "ui",
        "postui",
        "present",
        "particles",
        "setup_blas",
        "setup_tlas",
        "setup_preproc",
    };

    if (passIndex >= QR_GPU_PASS_COUNT)
    {
        return "";
    }

    return passNames[passIndex];
}

const char *qrGetResultDescription(QrResult result)
{
    return QrException::GetQrResultName(result);
}

bool qray::GetLightMemoryDiagnostics(QrInstance qrInstance, LightMemoryDiagnostics &outDiagnostics)
{
    const auto it = G_DEVICES.find(qrInstance);
    if (it == G_DEVICES.end() || it->second == nullptr)
    {
        return false;
    }

    it->second->GetLightMemoryDiagnostics(outDiagnostics);
    return true;
}

bool qray::GetHybridCullingDiagnostics(void *qrInstance, HybridCullingDiagnostics &outDiagnostics)
{
    const auto it = G_DEVICES.find(static_cast<QrInstance>(qrInstance));
    if (it == G_DEVICES.end() || it->second == nullptr)
    {
        return false;
    }

    it->second->GetHybridCullingDiagnostics(outDiagnostics);
    return true;
}
