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

#include "NvrhiFrameSkeleton.h"

#include "../LiquidSplash.h"
#include "../Matrix.h"
#include "RhiAccelStructs.h"
#include "RhiBloomPass.h"
#include "RhiDecalPass.h"
#include "RhiDistortionPass.h"
#include "RhiFsrPass.h"
#include "RhiMotionBlurPass.h"
#include "RhiPostEffectPass.h"
#include "RhiRtComposePass.h"
#include "RhiRtDirectPass.h"
#include "RhiLightShaftVolumePass.h"
#include "RhiVolumetricSmokePass.h"
#include "RhiRtGodRaysPass.h"
#include "RhiRtIndirectPass.h"
#include "RhiIdTech8GiPass.h"
#include "RhiWaterCausticsPass.h"
#include "RhiWaterMurkPass.h"
#include "RhiRtPrimaryPass.h"
#include "RhiRtReflRefrPass.h"
#include "RhiShadowMapPass.h"
#include "RhiTextureSource.h"
#include "RhiUiPass.h"
#include "RhiDescriptors.h"
#include "RhiFrameContext.h"
#include "RhiPipeline.h"
#include "RhiProceduralSkyPass.h"
#include "RhiRasterOverlayPass.h"
#include "RhiRasterSkyPass.h"
#include "RhiResources.h"
#include "RhiSkyPass.h"
#include "RhiLiquidWavePass.h"
#include "RhiSurfaceStainPass.h"
#include "RhiTextureTable.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>
#include <fstream>

#include "../ASManager.h"
#include "../Const.h"
#include "../DistortionMath.h"
#include "../Framebuffers.h"
#include "../Generated/ShaderCommonC.h"
#include "../GlobalUniform.h"
#include "../RenderResolutionHelper.h"
#include "../Swapchain.h"
#include "../FrameGeneration.h"
#include "../Tonemapping.h"

using namespace qray;

namespace
{

// The fullscreen triangle keeps its blob name and its source; only the fragment half changes from
// the A1 checkerboard (RhiSkeleton.frag) to the present of the rasterized sky (RhiPresent.frag).
const char *const VERTEX_SHADER_FILE_NAME = "RhiSkeleton.vert.spv";
const char *const PIXEL_SHADER_FILE_NAME = "RhiPresent.frag.spv";

void InvalidateTracedCachesIfNeeded(bool resetHistory, bool resetWorldCaches,
                                    RhiRtDirectPass *rtDirectPass, RhiRtIndirectPass *rtIndirectPass,
                                    RhiIdTech8GiPass *idTech8GiPass = nullptr)
{
    if (!resetHistory && !resetWorldCaches)
    {
        return;
    }
    if (rtDirectPass != nullptr)
    {
        if (resetWorldCaches)
        {
            rtDirectPass->InvalidateWorldCaches();
        }
        else
        {
            rtDirectPass->InvalidateScreenHistory();
        }
    }
    if (resetHistory && idTech8GiPass != nullptr)
    {
        idTech8GiPass->InvalidateHistory();
    }
    if (rtIndirectPass != nullptr)
    {
        rtIndirectPass->InvalidateHistory();
    }
}

const ShGlobalUniform *PrepareTracedFrameUniform(const GlobalUniform *globalUniform,
                                                 RhiRtDirectPass *rtDirectPass,
                                                 RhiRtIndirectPass *rtIndirectPass,
                                                 uint32_t width, uint32_t height)
{
    const ShGlobalUniform *uniform = globalUniform != nullptr ? globalUniform->GetData() : nullptr;

    if (rtDirectPass != nullptr && uniform != nullptr)
    {
        rtDirectPass->ConfigureRestir(width, height, uniform->restirParams[0] != 0u);
        const uint32_t localVolumeCount =
            static_cast<uint32_t>(std::lround(std::clamp(uniform->lightVolumeParams[3], 0.0f, 100.0f)));
        const uint32_t volumeRays =
            static_cast<uint32_t>(std::lround(std::clamp(uniform->lightVolumeParams[2], 16.0f, 64.0f)));
        rtDirectPass->ConfigureLightVolume(uniform->lightVolumeParams[0] != 0.0f,
                                           uniform->cameraPosition,
                                           localVolumeCount,
                                           rtDirectPass->HasStagedLocalLightVolumes() ? nullptr : uniform->lightVolumeLocalParams,
                                           volumeRays,
                                           uniform->radianceSplitParams[0] != 0u);
        rtDirectPass->ConfigureRadianceCache(uniform->radianceCacheParams[0] != 0.0f,
                                             uniform->radianceCacheParams[1],
                                             uniform->radianceCacheParams[2]);
        const uint32_t froxelProbes = uniform->transparencyFroxelParams[1] *
                                      uniform->transparencyFroxelParams[2] *
                                      uniform->transparencyFroxelParams[3];
        rtDirectPass->ConfigureTransparencyFroxels(uniform->transparencyFroxelParams[0] != 0u,
                                                   froxelProbes);
    }

    if (rtIndirectPass != nullptr && uniform != nullptr)
    {
        const bool halfResGi = uniform->giBounceRays[0] >= 0.25f && uniform->giBounceRays[0] < 0.75f;
        rtIndirectPass->ConfigureGiReservoirs(width, height, halfResGi,
                                              uniform->giReservoirParams[0] != 0u);
    }

    return uniform;
}

void PatchUniformBeforeUpload(ShGlobalUniform *data, const rhi::RhiAccelStructs *accelStructs,
                              RhiRtDirectPass *rtDirectPass,
                              uint32_t frameIndex, bool tracedFrame, bool resetHistory)
{
    data->restirParams[2] = resetHistory ? 1u : 0u;
    if (data->radianceSplitParams[0] != 0u &&
        (rtDirectPass == nullptr || !rtDirectPass->IsVolumeSplitReady()))
    {
        data->radianceSplitParams[0] = 0u;
    }
    if (rtDirectPass != nullptr)
    {
        rtDirectPass->GetLightVolumeAtlasParams(data->lightVolumeAtlasParams);
    }
    if (!tracedFrame || accelStructs == nullptr)
    {
        data->finalGatherParams[2] = 0u;
        data->sceneFeatureParams[2] = 0u;
        return;
    }

    const bool farChunkSplit = accelStructs->IsSecondaryFarChunkSplitActive(frameIndex);
    data->sceneFeatureParams[2] = farChunkSplit ? 1u : 0u;
    if (farChunkSplit)
    {
        data->rayCullMaskWorld |= INSTANCE_MASK_WORLD_1;
        data->rayCullMaskWorld_Shadow |= INSTANCE_MASK_WORLD_1;
    }

    rhi::RhiAccelStructs::DirtyDynamicAabb dirtyAabbs[rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs] = {};
    const uint32_t dirtyCount = accelStructs->GetDirtyDynamicAabbs(
        dirtyAabbs, rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs);
    data->finalGatherParams[2] = (rtDirectPass != nullptr)
        ? rtDirectPass->SetDirtyDynamicAabbs(dirtyAabbs, dirtyCount)
        : dirtyCount;

    int32_t instanceGeomInfoOffset[MAX_TOP_LEVEL_INSTANCE_COUNT] = {};
    int32_t instanceGeomInfoCount[MAX_TOP_LEVEL_INSTANCE_COUNT] = {};
    const uint32_t instanceCount = accelStructs->GetInstanceGeometryInfo(
        instanceGeomInfoOffset, instanceGeomInfoCount);

    if (instanceCount > 0)
    {
        std::copy_n(instanceGeomInfoOffset, instanceCount, data->instanceGeomInfoOffset);
        std::copy_n(instanceGeomInfoCount, instanceCount, data->instanceGeomCount);
    }

    // The traced particle half is effective only while this frame's TLAS really carries the
    // proxy instance: the raster particle discard reads the same flag, and without the
    // traced stand-ins it would leave holes where the sprites are.
    data->glassParticles =
        (data->glassParticles != 0u && accelStructs->GetParticleProxyBuffer(frameIndex) != nullptr) ? 1u : 0u;
}

// The present's constant buffer: exposure.x scales the linear source before the shader's
// x / (1 + x) curve, exposure.y selects the vertical mirror of the sample coordinate (the traced
// modes' images follow the engine's convention and the raster modes NVRHI's), exposure.z enables
// the diagnostic direct term and exposure.w marks a display-referred source (the composed FINAL,
// which already carries the tone curve) - one present serves every mode
// (RhiPresent.frag.hlsl:64-100). The engine's own exposure control (Tonemapping) is not applied by
// the present; the composed chain bakes it into FINAL. The members stay a float4 to keep the
// shader's block shape.
struct RhiPresentParams
{
    float exposure[4];
};

const RhiPresentParams PRESENT_PARAMS =
{
    { 1.0f, 0.0f, 0.0f, 0.0f },
};

// The constant buffer is written every frame, and up to two frames (the engine's pacing) plus the
// swapchain's images can be in flight, so NVRHI keeps this many versions of it.
const uint32_t PRESENT_PARAMS_VERSIONS = 8;

constexpr uint32_t kLightShaftVolumeSizes[3][3] = {
    {  96u,  54u, 48u },
    { 128u,  72u, 64u },
    { 192u, 108u, 96u },
};

constexpr float kLightShaftTeleportDistMeters = 6.4f;

bool IsSubmergedLiquidMurkActive(const ShGlobalUniform *pUniform)
{
    if (pUniform == nullptr || pUniform->debugShowFlags != 0u)
    {
        return false;
    }
    const bool submerged =
        pUniform->cameraMediaType == MEDIA_TYPE_WATER ||
        pUniform->cameraMediaType == MEDIA_TYPE_ACID;
    if (!submerged)
    {
        return false;
    }
    const float intensity = pUniform->transparencyFroxelBlendParams[1];
    const float density = pUniform->transparencyFroxelBlendParams[2];
    const float ignore = pUniform->transparencyFroxelBlendParams[3];
    return std::isfinite(intensity) && intensity > 1e-4f &&
           std::isfinite(density) && density > 1e-4f &&
           !(std::isfinite(ignore) && ignore > 0.5f);
}

struct GodRaysFrameModes
{
    bool froxelSunActive = false;
    bool sunShadowMapNeeded = false;
    bool lightShaftsActive = false;
    bool froxelSmokeActive = false;
    bool submergedMurkActive = false;
    uint32_t smokePuffCount = 0;
    bool traceReflections = false;
};

GodRaysFrameModes EvaluateGodRaysFrameModes(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                                            const ShGlobalUniform *pUniform,
                                            uint32_t activeSmokeCount)
{
    const bool debugGodRays =
        pUniform != nullptr && (pUniform->debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0u;
    const bool hasSunColor = (godRays.sunColor[0] + godRays.sunColor[1] + godRays.sunColor[2]) > 0.0f;

    GodRaysFrameModes modes;
    modes.froxelSmokeActive = activeSmokeCount > 0u;
    modes.submergedMurkActive = IsSubmergedLiquidMurkActive(pUniform);
    modes.smokePuffCount = activeSmokeCount;
    if (!godRays.enabled)
    {
        return modes;
    }

    const bool volumetricMediumActive = (godRays.lightShaftCount > 0u) || godRays.levelFogActive;
    const bool autoFroxelSun = godRays.levelFogActive && !debugGodRays;
    modes.froxelSunActive = hasSunColor && (godRays.lightShaftSun || autoFroxelSun);
    modes.sunShadowMapNeeded = hasSunColor && (!modes.froxelSunActive || debugGodRays);
    modes.lightShaftsActive = volumetricMediumActive || modes.froxelSunActive;
    modes.traceReflections =
        pUniform != nullptr && pUniform->reflectRefractMaxDepth > 0u && modes.sunShadowMapNeeded;
    return modes;
}

bool ComputeGlassBlurEnabled(const ShGlobalUniform *pUniform,
                             bool filterEnabled,
                             const rhi::RhiAccelStructs *pAccelStructs)
{
    if (pUniform == nullptr || pAccelStructs == nullptr || !pAccelStructs->HasGlassInstances())
    {
        return false;
    }

    const bool denoisedGlass =
        filterEnabled && pUniform->glassDenoise != 0u && pUniform->reflectRefractMaxDepth > 0u;
    return pUniform->glassBlur != 0u || denoisedGlass;
}

bool ShouldResetFsrHistory(const ShGlobalUniform *pUniform, bool resetHistory)
{
    if (resetHistory)
    {
        return true;
    }

    const float *cur = pUniform->cameraPosition;
    const float *prev = pUniform->cameraPositionPrev;
    const float dx = cur[0] - prev[0];
    const float dy = cur[1] - prev[1];
    const float dz = cur[2] - prev[2];
    constexpr float kTeleportDistSq = 2.5f * 2.5f;
    return (dx * dx + dy * dy + dz * dz) > kTeleportDistSq;
}

RhiMotionBlurPass::Settings BuildMotionBlurSettings(const QrPostEffectsMotionBlurParams *pMotionBlur)
{
    RhiMotionBlurPass::Settings settings;
    if (pMotionBlur == nullptr)
    {
        return settings;
    }

    settings.isActive = pMotionBlur->isActive != 0;
    settings.intensity = pMotionBlur->intensity;
    settings.cameraMotionScale = pMotionBlur->cameraMotionScale;
    settings.maxBlurRadiusPx = pMotionBlur->maxBlurRadiusPx;
    settings.sampleCount = pMotionBlur->sampleCount;
    settings.blurFirstPersonWeapon = pMotionBlur->blurFirstPersonWeapon != 0;
    return settings;
}

template <typename ParamsT>
void ZeroGodRaysParamsHeaders(ParamsT &params)
{
    std::memset(&params, 0, offsetof(ParamsT, lightShafts));
    constexpr size_t tailOff = offsetof(ParamsT, lightShafts) + sizeof(params.lightShafts);
    if constexpr (tailOff < sizeof(ParamsT))
    {
        std::memset(reinterpret_cast<uint8_t *>(&params) + tailOff, 0, sizeof(ParamsT) - tailOff);
    }
}

template <typename DstShaft>
void CopySkyLightShafts(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &src, DstShaft *dst)
{
    if (src.lightShafts == nullptr || src.lightShaftCount == 0u)
    {
        return;
    }
    const uint32_t count = std::min(src.lightShaftCount, RhiRtGodRaysPass::MAX_LIGHT_SHAFTS);
    for (uint32_t i = 0; i < count; i++)
    {
        memcpy(dst[i].position, src.lightShafts[i].position, sizeof(dst[i].position));
        memcpy(dst[i].direction, src.lightShafts[i].direction, sizeof(dst[i].direction));
        memcpy(dst[i].color, src.lightShafts[i].color, sizeof(dst[i].color));
        memcpy(dst[i].cone, src.lightShafts[i].cone, sizeof(dst[i].cone));
        memcpy(dst[i].tangentU, src.lightShafts[i].tangentU, sizeof(dst[i].tangentU));
        memcpy(dst[i].tangentV, src.lightShafts[i].tangentV, sizeof(dst[i].tangentV));
        memcpy(dst[i].surface, src.lightShafts[i].surface, sizeof(dst[i].surface));
        memcpy(dst[i].emission, src.lightShafts[i].emission, sizeof(dst[i].emission));
        memcpy(dst[i].source, src.lightShafts[i].source, sizeof(dst[i].source));
    }
}

void CopyVec3ToVec4(float (&dst)[4], const float (&src)[3])
{
    dst[0] = src[0];
    dst[1] = src[1];
    dst[2] = src[2];
    dst[3] = 0.0f;
}

void PopulateSmokeAccumParams(const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                              uint32_t activeSmokeCount,
                              RhiRtGodRaysPass::Params &dst)
{
    dst.smokeCurlStrength = 0.0f;
    dst.smokeDetailScale = 0.0f;
    dst.smokeWindSpeed = 0.0f;
    dst.accumPad0 = 0u;
    dst.accumPad1 = 0u;
    dst.accumPad2 = 0u;
    if (activeSmokeCount == 0u || sky.volumetricSmokePuffs == nullptr ||
        sky.volumetricSmokePuffCount == 0u)
    {
        return;
    }

    const uint32_t sampleCount = std::min(sky.volumetricSmokePuffCount, 16u);
    float sumDisplace = 0.0f;
    float sumDetail = 0.0f;
    float sumWind = 0.0f;
    for (uint32_t i = 0u; i < sampleCount; i++)
    {
        const VolumetricSmokePuff &p = sky.volumetricSmokePuffs[i];
        sumDisplace += p.lookParams[0];
        sumDetail += (p.noiseParams[2] > 1e-4f) ? p.noiseParams[2] : p.noiseParams[1];
        sumWind += p.noiseParams[3];
    }

    const float invCount = 1.0f / static_cast<float>(sampleCount);
    dst.smokeCurlStrength = std::clamp(sumDisplace * invCount, 0.0f, 3.0f);
    dst.smokeDetailScale = std::clamp(sumDetail * invCount, 0.0f, 160.0f);
    dst.smokeWindSpeed = std::clamp(sumWind * invCount, -25.0f, 25.0f);
}

void PopulateGodRaysParams(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &src,
                           const float shadowMapVP[16],
                           float shadowMapDepthScale,
                           const GodRaysFrameModes &modes,
                           RhiRtGodRaysPass::Params &dst)
{
    memcpy(dst.sunDirection, src.sunDirection, sizeof(dst.sunDirection));
    memcpy(dst.sunColor, src.sunColor, sizeof(dst.sunColor));
    CopyVec3ToVec4(dst.worldCenter, src.worldCenter);
    CopyVec3ToVec4(dst.worldHalfSizeInv, src.worldHalfSizeInv);
    memcpy(dst.shadowMapVP, shadowMapVP, sizeof(dst.shadowMapVP));
    dst.shadowMapDepthScale = shadowMapDepthScale;
    dst.godRaysIntensity = (src.enabled && modes.sunShadowMapNeeded) ? src.intensity : 0.0f;
    dst.godRaysEccentricity = src.eccentricity;
    dst.sunStepScale = src.sunStepScale;
    dst.godRaysEnabled = src.enabled ? 1u : 0u;
    dst.lightShaftCount = modes.lightShaftsActive ? src.lightShaftCount : 0u;
    dst.lightShaftIntensity =
        (src.levelFogActive && src.lightShaftCount == 0u && src.lightShaftIntensity <= 0.0f)
            ? 1.0f
            : src.lightShaftIntensity;
    dst.lightShaftSteps = src.lightShaftSteps;

    const uint32_t baseQuality = std::max(1u, std::min(src.lightShaftSamples, 3u)) - 1u;
    const uint32_t quality = modes.submergedMurkActive
        ? 2u
        : (modes.froxelSmokeActive ? std::max(baseQuality, 1u) : baseQuality);
    dst.accumVolumeSizeX = kLightShaftVolumeSizes[quality][0];
    dst.accumVolumeSizeY = kLightShaftVolumeSizes[quality][1];
    dst.accumVolumeSizeZ = kLightShaftVolumeSizes[quality][2];
    dst.accumDebugMode = src.lightShaftDebug;
    dst.volumeActive =
        (modes.lightShaftsActive || modes.froxelSmokeActive || modes.submergedMurkActive) ? 1u : 0u;
    dst.smokePuffCount = modes.smokePuffCount;
    dst.smokeCurlStrength = 0.0f;
    dst.smokeDetailScale = 0.0f;
    dst.smokeWindSpeed = 0.0f;
    dst.accumPad0 = 0u;
    dst.accumPad1 = 0u;
    dst.accumPad2 = 0u;

    CopySkyLightShafts(src, dst.lightShafts);
}

void ConfigureLightShaftVolumeMedium(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                                     const GodRaysFrameModes &modes,
                                     RhiLightShaftVolumePass::Params &volumeParams)
{
    if (modes.submergedMurkActive)
    {
        volumeParams.mediumHistoryWeight = std::max(volumeParams.mediumHistoryWeight, 0.80f);
    }
    if (!modes.lightShaftsActive)
    {
        if (modes.froxelSmokeActive && !modes.submergedMurkActive)
        {
            volumeParams.mediumHistoryWeight = 0.0f;
        }
        return;
    }

    volumeParams.lightShaftCount = godRays.lightShaftCount;
    volumeParams.mediumSigma = godRays.levelFogActive ? std::max(godRays.levelFogDensity, 0.0f) : 0.0f;
    volumeParams.mediumLocalScale = godRays.lightShaftLocalFogScale;
    const bool useFogDefaults = godRays.levelFogActive && godRays.lightShaftCount == 0u;
    volumeParams.lightShaftIntensity =
        (useFogDefaults && godRays.lightShaftIntensity <= 0.0f) ? 1.0f : godRays.lightShaftIntensity;
    if (useFogDefaults && godRays.lightShaftAlbedo <= 0.0f)
    {
        volumeParams.mediumAlbedo = 1.0f;
    }
}

void ConfigureLightShaftVolumeSun(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                                  bool lightShaftsActive,
                                  bool froxelSunActive,
                                  RhiLightShaftVolumePass::Params &volumeParams)
{
    const bool enableSun = lightShaftsActive && froxelSunActive;
    if (enableSun && godRays.lightShaftSun)
    {
        volumeParams.sunEnabled = 1u;
        memcpy(volumeParams.sunColor, godRays.sunColor, sizeof(volumeParams.sunColor));
        return;
    }
    if (enableSun)
    {
        volumeParams.sunEnabled = 2u;
        const float autoSunScale = std::max(godRays.intensity, 0.0f) * 0.0001f;
        volumeParams.sunColor[0] = godRays.sunColor[0] * autoSunScale;
        volumeParams.sunColor[1] = godRays.sunColor[1] * autoSunScale;
        volumeParams.sunColor[2] = godRays.sunColor[2] * autoSunScale;
        volumeParams.sunColor[3] = godRays.eccentricity;
        return;
    }
    volumeParams.sunEnabled = 0u;
    memcpy(volumeParams.sunColor, godRays.sunColor, sizeof(volumeParams.sunColor));
}

RhiLightShaftVolumePass::Params BuildLightShaftVolumeParams(
    const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
    const float prevCamera[4],
    const GodRaysFrameModes &modes,
    bool temporalOn,
    bool historyValid)
{
    const uint32_t baseQuality = std::max(1u, std::min(godRays.lightShaftSamples, 3u)) - 1u;
    const uint32_t quality = modes.submergedMurkActive
        ? 2u
        : (modes.froxelSmokeActive ? std::max(baseQuality, 1u) : baseQuality);

    RhiLightShaftVolumePass::Params volumeParams;
    ZeroGodRaysParamsHeaders(volumeParams);
    volumeParams.lightShaftSamples = godRays.lightShaftSamples;
    volumeParams.volumeSizeX = kLightShaftVolumeSizes[quality][0];
    volumeParams.volumeSizeY = kLightShaftVolumeSizes[quality][1];
    volumeParams.volumeSizeZ = kLightShaftVolumeSizes[quality][2];
    volumeParams.debugMode = godRays.lightShaftDebug;
    volumeParams.rayBudget = godRays.lightShaftRayBudget;
    volumeParams.lightListCapacity = RhiLightShaftVolumePass::LIGHT_LIST_CAPACITY;
    volumeParams.tilesX =
        (volumeParams.volumeSizeX + RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
        RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    volumeParams.tilesY =
        (volumeParams.volumeSizeY + RhiLightShaftVolumePass::LIGHT_LIST_TILE - 1u) /
        RhiLightShaftVolumePass::LIGHT_LIST_TILE;
    volumeParams.zBins = RhiLightShaftVolumePass::LIGHT_LIST_Z_BINS;
    volumeParams.lightListClusterCount = volumeParams.tilesX * volumeParams.tilesY * volumeParams.zBins;
    volumeParams.mediumAlbedo = godRays.lightShaftAlbedo;
    volumeParams.mediumHistoryWeight = godRays.lightShaftHistoryWeight;
    volumeParams.temporalEnabled = temporalOn ? 1u : 0u;
    volumeParams.historyValid = historyValid ? 1u : 0u;

    ConfigureLightShaftVolumeMedium(godRays, modes, volumeParams);

    CopyVec3ToVec4(volumeParams.worldCenter, godRays.worldCenter);
    CopyVec3ToVec4(volumeParams.worldHalfSizeInv, godRays.worldHalfSizeInv);
    volumeParams.worldHalfSizeInv[3] = 1.0f + std::clamp(godRays.murkSoftness, 0.0f, 2.0f);
    memcpy(volumeParams.sunDirection, godRays.sunDirection, sizeof(volumeParams.sunDirection));
    ConfigureLightShaftVolumeSun(godRays, modes.lightShaftsActive, modes.froxelSunActive, volumeParams);
    CopyVec3ToVec4(volumeParams.mediumEmissive, godRays.lightShaftEmissive);
    volumeParams.mediumEmissive[3] =
        modes.lightShaftsActive ? std::max(godRays.lightShaftDensity, 0.0f) : 0.0f;
    memcpy(volumeParams.prevCameraPosition, prevCamera, sizeof(volumeParams.prevCameraPosition));
    CopySkyLightShafts(godRays, volumeParams.lightShafts);
    return volumeParams;
}

void ResetGodRaysClearParams(RhiRtGodRaysPass::Params &godRaysParams,
                             float eccentricity)
{
    godRaysParams.godRaysIntensity = 0.0f;
    godRaysParams.godRaysEccentricity = eccentricity;
    godRaysParams.godRaysEnabled = 0;
    godRaysParams.lightShaftCount = 0u;
    godRaysParams.volumeActive = 0u;
    godRaysParams.smokePuffCount = 0u;
    godRaysParams.smokeCurlStrength = 0.0f;
    godRaysParams.smokeDetailScale = 0.0f;
    godRaysParams.smokeWindSpeed = 0.0f;
    godRaysParams.accumPad0 = 0u;
    godRaysParams.accumPad1 = 0u;
    godRaysParams.accumPad2 = 0u;
}

bool ShouldRenderGodRaysShadow(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                               bool sunShadowMapNeeded)
{
    return godRays.enabled && godRays.hasAabb && sunShadowMapNeeded;
}

void EnsureDirectLightSetForVolume(RhiRtDirectPass *rtDirectPass,
                                   nvrhi::ICommandList *pCommandList,
                                   uint32_t frameIndex,
                                   const ShGlobalUniform *pUniform,
                                   nvrhi::IBuffer *pUniformBuffer,
                                   bool needed)
{
    if (needed && rtDirectPass != nullptr && pUniform != nullptr)
    {
        rtDirectPass->EnsureLightSet(pCommandList, frameIndex, pUniform->frameId, pUniformBuffer);
    }
}

struct CloudShadowTargets
{
    RhiRtDirectPass *direct = nullptr;
    RhiRtIndirectPass *indirect = nullptr;
    RhiRtGodRaysPass *godRays = nullptr;
    RhiLightShaftVolumePass *lightShaftVolume = nullptr;
    RhiWaterMurkPass *waterMurk = nullptr;
};

void BindCloudShadowTargets(const CloudShadowTargets &targets,
                            nvrhi::ITexture *shadowTexture,
                            nvrhi::ISampler *shadowSampler)
{
    if (targets.direct != nullptr)
    {
        targets.direct->SetCloudShadow(shadowTexture, shadowSampler);
    }
    if (targets.indirect != nullptr)
    {
        targets.indirect->SetCloudShadow(shadowTexture, shadowSampler);
    }
    if (targets.godRays != nullptr)
    {
        targets.godRays->SetCloudShadow(shadowTexture, shadowSampler);
    }
    if (targets.lightShaftVolume != nullptr)
    {
        targets.lightShaftVolume->SetCloudShadow(shadowTexture, shadowSampler);
    }
    if (targets.waterMurk != nullptr)
    {
        targets.waterMurk->SetCloudShadow(shadowTexture, shadowSampler);
    }
}

bool HasRequiredTracedPasses(const RhiRtPrimaryPass *pPrimary,
                             const RhiRtDirectPass *pDirect,
                             const RhiRtIndirectPass *pIndirect)
{
    return pPrimary != nullptr && pPrimary->IsCreated() &&
           pDirect != nullptr && pDirect->IsCreated() &&
           pIndirect != nullptr && pIndirect->IsCreated();
}

bool CanFinalizeGpuParticleAccelStruct(nvrhi::ICommandList *pCommandList,
                                       const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                                       bool hostWantsGlassParticles,
                                       const rhi::RhiAccelStructs *pAccelStructs,
                                       const RhiGpuParticlePass *pGpuParticlePass)
{
    return pCommandList != nullptr && !sky.disableRayTracedGeometry && hostWantsGlassParticles &&
           pAccelStructs != nullptr && pGpuParticlePass != nullptr && pGpuParticlePass->IsCreated();
}

bool AreProceduralAndCloudPassesReady(const RhiProceduralSkyPass *pSkyPass,
                                      const RhiCloudsPass *pCloudsPass,
                                      const NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    if (pSkyPass != nullptr && pSkyPass->IsCreated() && !pSkyPass->IsReadyForParallel())
    {
        return false;
    }
    return !(sky.cloudsLayer && pCloudsPass != nullptr && pCloudsPass->IsCreated() &&
             !pCloudsPass->IsReadyForParallel(sky.cloudsQuality));
}

bool IsLiquidWavePassReady(const RhiLiquidWavePass *pLiquidWavePass,
                           const rhi::RhiAccelStructs *pAccelStructs)
{
    if (pLiquidWavePass == nullptr || !pLiquidWavePass->IsCreated())
    {
        return true;
    }
    bool hasPools = false;
    if (pAccelStructs != nullptr && pAccelStructs->GetASManager() != nullptr &&
        pAccelStructs->GetASManager()->GetStaticCollector() != nullptr)
    {
        hasPools = !pAccelStructs->GetASManager()->GetStaticCollector()->GetLiquidWaveBuildResult().pools.empty();
    }
    return pLiquidWavePass->IsReadyForParallel(hasPools);
}

bool IsGodRaysPassActiveForParallel(const GodRaysFrameModes &modes,
                                    const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                                    const ShGlobalUniform *rawUniform,
                                    uint32_t smokePuffs)
{
    const bool debugGodRays =
        rawUniform != nullptr && (rawUniform->debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0u;
    const bool godRaysActive = debugGodRays || modes.sunShadowMapNeeded ||
                               modes.lightShaftsActive || modes.froxelSmokeActive ||
                               modes.submergedMurkActive;
    return godRaysActive && (godRays.hasAabb || smokePuffs > 0u || modes.submergedMurkActive);
}

bool IsShadowMapReadyForParallel(const NvrhiFrameSkeleton::SkyFrameInputs::GodRays &godRays,
                                 const RhiShadowMapPass *pShadowMapPass)
{
    if (!godRays.enabled || !godRays.hasAabb || pShadowMapPass == nullptr || !pShadowMapPass->IsCreated())
    {
        return true;
    }
    return pShadowMapPass->IsReadyForParallel();
}

RhiRtPrimaryPass::VertexData BuildPrimaryVertexData(
    const rhi::RhiAccelStructs::VertexDataBuffers &vertexData)
{
    RhiRtPrimaryPass::VertexData passVertexData;
    passVertexData.staticVertices = vertexData.staticVertices;
    passVertexData.dynamicVertices = vertexData.dynamicVertices;
    passVertexData.staticIndices = vertexData.staticIndices;
    passVertexData.dynamicIndices = vertexData.dynamicIndices;
    passVertexData.geometryInstances = vertexData.geometryInstances;
    passVertexData.dynamicVerticesPrev = vertexData.previousDynamicVertices;
    passVertexData.prevDynamicIndices = vertexData.previousDynamicIndices;
    return passVertexData;
}

bool ComputeComposeSssBlurEnabled(const rhi::RhiAccelStructs *pAccelStructs,
                                  const RhiSurfaceStainPass *pStainPass,
                                  uint32_t frameIndex,
                                  uint32_t cpuStainCount)
{
    const bool stainsMayHaveSss =
        pStainPass != nullptr && pStainPass->IsCreated() &&
        (pStainPass->GetStats().activeTiles > 0u ||
         pStainPass->DidLastFrameDispatchWork() ||
         cpuStainCount > 0u);
    return (pAccelStructs == nullptr) || pAccelStructs->HasSubsurfaceInstances(frameIndex) || stainsMayHaveSss;
}

float ComputeHdrDisplayPeakRatio(const NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    return (sky.hdrDisplayMode == QR_HDR_DISPLAY_MODE_HDR10_PQ ||
            sky.hdrDisplayMode == QR_HDR_DISPLAY_MODE_SCRGB)
        ? std::max(sky.hdrPeakBrightnessNits / std::max(sky.hdrPaperWhiteNits, 80.0f), 1.0f)
        : 1.0f;
}

void FillComposeUniformTimingAndCamera(RhiRtComposePass::RenderInputs &composeInputs,
                                       const ShGlobalUniform *uniform,
                                       const NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    composeInputs.currentTime = uniform != nullptr ? uniform->time : sky.currentTime;
    composeInputs.pInvView = uniform != nullptr ? uniform->invView : nullptr;
    composeInputs.pProjection = uniform != nullptr ? uniform->projection : sky.projection;
    composeInputs.pWorldUp = uniform != nullptr ? uniform->worldUpVector : nullptr;
    composeInputs.cameraNear = sky.cameraNear;
    composeInputs.cameraFar = sky.cameraFar;
}

bool HasCpuParticleOrSmokeDraws(const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                                bool hasLegacySmoke,
                                bool useVolumetricSmoke)
{
    if ((sky.particleDraws != nullptr && sky.particleDrawCount > 0u) ||
        (sky.particlePointDraws != nullptr && sky.particlePointDrawCount > 0u) ||
        (sky.particleProxies != nullptr && sky.particleProxyCount > 0u))
    {
        return true;
    }
    return hasLegacySmoke || (useVolumetricSmoke && sky.volumetricSmokePuffCount > 0u);
}

bool HasGpuParticlesOrRefractiveGeometry(uint32_t frameIndex,
                                         const RhiGpuParticlePass *pGpuPass,
                                         uint32_t spawnCount,
                                         const rhi::RhiAccelStructs *pAccelStructs,
                                         const float *viewProj)
{
    if (pGpuPass != nullptr && pGpuPass->IsCreated() &&
        (pGpuPass->GetLastSimulatedAabbCount() > 0u ||
         pGpuPass->GetActiveSlotLimit() > 0u ||
         spawnCount > 0u))
    {
        return true;
    }
    return pAccelStructs == nullptr ||
           pAccelStructs->HasGlassGeometry(frameIndex) ||
           pAccelStructs->HasVisibleLiquidInFrustum(viewProj);
}

}

bool NvrhiFrameSkeleton::ValidateCoreDependencies()
{
    if (device == nullptr)
    {
        print("Warning: RHI: the frame skeleton needs the Vulkan backend of the RHI layer");
        return false;
    }
    if (textureTable == nullptr)
    {
        print("Warning: RHI: the frame skeleton needs the shared texture table of the RHI layer");
        return false;
    }
    if (frameContext == nullptr)
    {
        print("Warning: RHI: the frame skeleton needs the frame context of the RHI layer");
        return false;
    }
    // The acceleration-structure stream is recorded every frame, in every mode, so it is a hard
    // dependency of the skeleton: a frame that cannot build its structures falls back to the legacy
    // renderer instead of recording a half-wired one.
    if (accelStructs == nullptr || !accelStructs->IsCreated())
    {
        print("Warning: RHI: the frame skeleton needs the acceleration structures of the RHI layer");
        return false;
    }
    return true;
}


NvrhiFrameSkeleton::NvrhiFrameSkeleton(nvrhi::IDevice *pDevice,
                                       const Swapchain *pSwapchain,
                                       const char *pShaderFolderPath,
                                       rhi::RhiTextureTable *pTextureTable,
                                       rhi::RhiFrameContext *pFrameContext,
                                       rhi::RhiAccelStructs *pAccelStructs,
                                       RhiRtPrimaryPass *pRtPrimaryPass,
                                       RhiRtDirectPass *pRtDirectPass,
                                       RhiRtIndirectPass *pRtIndirectPass,
                                       RhiRtComposePass *pRtComposePass,
                                       RhiRtReflRefrPass *pReflRefrPass,
                                       RhiProceduralSkyPass *pProceduralSkyPass,
                                       RhiCloudsPass *pCloudsPass,
                                       RhiRasterSkyPass *pRasterSkyPass,
                                       RhiRasterOverlayPass *pRasterOverlayPass,
                                       RhiDecalPass *pDecalPass,
                                       RhiFsrPass *pFsrPass,
                                       RhiPostEffectPass *pPostEffectPass,
                                       RhiBloomPass *pBloomPass,
                                       RhiShadowMapPass *pShadowMapPass,
                                       RhiRtGodRaysPass *pGodRaysPass,
                                       RhiUiPass *pUiPass,
                                       FrameMode mode,
                                       PrintFunction pfnPrint)
    : device(dynamic_cast<nvrhi::vulkan::IDevice *>(pDevice))
    , print(std::move(pfnPrint))
    , shaderFolderPath(pShaderFolderPath != nullptr ? pShaderFolderPath : "")
    , accelStructs(pAccelStructs)
    , rtPrimaryPass(pRtPrimaryPass)
    , rtDirectPass(pRtDirectPass)
    , rtIndirectPass(pRtIndirectPass)
    , rtComposePass(pRtComposePass)
    , reflRefrPass(pReflRefrPass)
    , proceduralSkyPass(pProceduralSkyPass)
    , cloudsPass(pCloudsPass)
    , rasterSkyPass(pRasterSkyPass)
    , rasterOverlayPass(pRasterOverlayPass)
    , decalPass(pDecalPass)
    , fsrPass(pFsrPass)
    , postEffectPass(pPostEffectPass)
    , bloomPass(pBloomPass)
    , shadowMapPass(pShadowMapPass)
    , godRaysPass(pGodRaysPass)
    , uiPass(pUiPass)
    , frameMode(mode)
    , textureTable(pTextureTable)
    , frameContext(pFrameContext)
    , unavailable(false)
{
    assert(device != nullptr);
    assert(pSwapchain != nullptr);

    if (!ValidateCoreDependencies())
    {
        unavailable = true;
        return;
    }

    // The engine's vertex-preprocessing pass, RHI side (RhiAccelStructs::RecordVertexPreprocessing):
    // the game uploads the dynamic geometry with zero normals plus the generate-normals flag
    // (Quake/r_brush.c), and the module's per-slot copies - not the engine's own dynamic buffers -
    // are what the traced passes read. The module loads the same blob the legacy pass uses from this
    // folder. An unavailable or rejected blob is only a loss of the generated normals, so it is not
    // a reason to take the frame apart: the module prints one warning and the pass stays silent.
    accelStructs->CreateVertexPreprocessing(shaderFolderPath.c_str());

    // The ray-tracing passes are hard dependencies only of their own modes; a pass whose flag is
    // off is not created by the host at all. The traced chain needs both of its passes: they share
    // the pipeline layouts and the per-slot sets, and one without the other is a half-wired frame.
    if (frameMode == FrameMode::Traced &&
        !HasRequiredTracedPasses(rtPrimaryPass, rtDirectPass, rtIndirectPass))
    {
        print("Warning: RHI: the traced frame needs the primary, direct and indirect ray-tracing passes of the RHI layer");
        unavailable = true;
        return;
    }

    if (frameMode == FrameMode::Traced)
    {
        accelStructs->CreateVisibilityProbe(shaderFolderPath.c_str(),
                                            rtPrimaryPass->GetRayStatsLayout().Get());
    }

    if (!LoadShader(VERTEX_SHADER_FILE_NAME, nvrhi::ShaderType::Vertex, vertexShader) ||
        !LoadShader(PIXEL_SHADER_FILE_NAME, nvrhi::ShaderType::Pixel, pixelShader))
    {
        unavailable = true;
        return;
    }

    // The rasterized sky pass: the engine's first real pass on the RHI path. It is created here
    // because this class already owns every input its Create needs (the device, the table, the
    // frame context and the shader folder). A failure makes this skeleton unavailable, and the
    // frame dispatch then reports the frame as fatal - there is no fallback renderer any more.
    skyPass = std::make_unique<RhiSkyPass>();
    if (!skyPass->Create(device, textureTable, frameContext, shaderFolderPath.c_str(), print))
    {
        skyPass.reset();
        print("Warning: RHI: the rasterized sky pass is unavailable, the frame skeleton will be unavailable");
        unavailable = true;
        return;
    }

    if (!CreatePassResources())
    {
        unavailable = true;
        return;
    }

    OnSwapchainCreate(pSwapchain);
    parallelWarmFramesRemaining = MAX_FRAMES_IN_FLIGHT;
}

NvrhiFrameSkeleton::~NvrhiFrameSkeleton()
{
    if (device != nullptr)
    {
        // The textures wrap images that the swapchain owns.
        device->waitForIdle();
    }

    ReleaseFramebufferTargets();
    commandRecorder.Shutdown();
    DestroySwapchainResources();

    // The pass wraps engine images and owns the pipelines and the target of the sky; it goes after
    // the swapchain resources that dropped its presented wraps above.
    skyPass.reset();

    pipeline = nullptr;
    vertexShader = nullptr;
    pixelShader = nullptr;

    rasterVertexDeviceWrap = nullptr;
    rasterIndexDeviceWrap = nullptr;
    rasterParticlePointDeviceWrap = nullptr;
    rasterVertexDeviceHandle = 0;
    rasterIndexDeviceHandle = 0;
    rasterParticlePointDeviceHandle = 0;

    bindingLayout = nullptr;
    presentParamsBuffer = nullptr;
    presentSampler = nullptr;
    presentDirectDummyTexture = nullptr;
    presentDirectDummyCleared = false;
}

void NvrhiFrameSkeleton::OnSwapchainCreate(const Swapchain *pSwapchain)
{
    if (unavailable)
    {
        return;
    }

    DestroySwapchainResources();

    const nvrhi::Format colorFormat = ConvertSurfaceFormat(pSwapchain->GetSurfaceFormat());
    if (colorFormat == nvrhi::Format::UNKNOWN)
    {
        print("Warning: RHI: the frame skeleton does not support the swapchain format");
        unavailable = true;
        return;
    }

    if (pipeline == nullptr || pipelineColorFormat != colorFormat)
    {
        if (!CreatePipeline(colorFormat))
        {
            unavailable = true;
            return;
        }
    }

    if (!CreateSwapchainResources(pSwapchain))
    {
        unavailable = true;
        return;
    }

    parallelWarmFramesRemaining = MAX_FRAMES_IN_FLIGHT;
}

void NvrhiFrameSkeleton::OnSwapchainDestroy()
{
    DestroySwapchainResources();
}

bool NvrhiFrameSkeleton::IsUnavailable() const
{
    return unavailable;
}

bool NvrhiFrameSkeleton::HasPendingScreenshot() const
{
    std::lock_guard<std::mutex> lock(readbackMutex);
    return screenshotPending || !screenshotPath.empty();
}

void NvrhiFrameSkeleton::RequestScreenshot(const std::string &path)
{
    if (!path.empty())
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        screenshotPath = path;
    }
}

static bool IsReadbackSourceFormat(nvrhi::Format format)
{
    return format == nvrhi::Format::BGRA8_UNORM ||
           format == nvrhi::Format::RGBA8_UNORM ||
           format == nvrhi::Format::SBGRA8_UNORM ||
           format == nvrhi::Format::SRGBA8_UNORM ||
           format == nvrhi::Format::R10G10B10A2_UNORM ||
           format == nvrhi::Format::RGBA16_FLOAT;
}

static uint32_t ReadbackSourceBytesPerPixel(nvrhi::Format format)
{
    return format == nvrhi::Format::RGBA16_FLOAT ? 8u : 4u;
}

static float DecodeHalfFloat(uint16_t h)
{
    const uint32_t exp = (h >> 10) & 0x1Fu;
    const uint32_t mant = h & 0x03FFu;
    const float signScale = (h & 0x8000u) != 0 ? -1.0f : 1.0f;
    if (exp == 0u)
    {
        return mant == 0u ? 0.0f : signScale * std::ldexp(float(mant), -24);
    }
    if (exp == 31u)
    {
        return 0.0f;
    }
    return signScale * std::ldexp(float(mant | 0x0400u), int(exp) - 25);
}

static float PqToLinearNits(float v)
{
    constexpr float kM1 = 2610.0f / 16384.0f;
    constexpr float kM2 = 2523.0f / 32.0f;
    constexpr float kC1 = 3424.0f / 4096.0f;
    constexpr float kC2 = 2413.0f / 128.0f;
    constexpr float kC3 = 2392.0f / 128.0f;
    const float p = std::pow(std::clamp(v, 0.0f, 1.0f), 1.0f / kM2);
    const float num = std::max(p - kC1, 0.0f);
    const float den = std::max(kC2 - kC3 * p, 1e-6f);
    return 10000.0f * std::pow(num / den, 1.0f / kM1);
}

static uint8_t LinearToSrgbByte(float c)
{
    const float x = std::clamp(c, 0.0f, 1.0f);
    const float s = (x <= 0.0031308f) ? (x * 12.92f) : (1.055f * std::pow(x, 1.0f / 2.4f) - 0.055f);
    return static_cast<uint8_t>(std::clamp(s * 255.0f + 0.5f, 0.0f, 255.0f));
}

static void StoreCompressedHdrPixelSrgb8(float r, float g, float b, float a, bool swapRb, uint8_t *dst)
{
    r = (std::isfinite(r) && r > 0.0f) ? r : 0.0f;
    g = (std::isfinite(g) && g > 0.0f) ? g : 0.0f;
    b = (std::isfinite(b) && b > 0.0f) ? b : 0.0f;
    const float peak = std::max({r, g, b});
    const float scale = peak > 0.8f ? (0.8f + (peak - 0.8f) / (1.0f + (peak - 0.8f))) / peak : 1.0f;
    const uint8_t rByte = LinearToSrgbByte(r * scale);
    const uint8_t gByte = LinearToSrgbByte(g * scale);
    const uint8_t bByte = LinearToSrgbByte(b * scale);
    dst[0] = swapRb ? bByte : rByte;
    dst[1] = gByte;
    dst[2] = swapRb ? rByte : bByte;
    dst[3] = static_cast<uint8_t>(std::clamp((std::isfinite(a) ? a : 1.0f) * 255.0f + 0.5f, 0.0f, 255.0f));
}

static void ConvertSwapchainRowToSdr8(nvrhi::Format format, uint32_t width, float paperWhiteNits,
                                        bool targetBgra, const uint8_t *src, uint8_t *dst)
{
    const float safeWhite = std::max(paperWhiteNits, 80.0f);
    if (format == nvrhi::Format::R10G10B10A2_UNORM)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            uint32_t px = 0;
            memcpy(&px, src + size_t(x) * 4u, sizeof(px));
            const float nitsR = PqToLinearNits(float(px & 0x3FFu) / 1023.0f);
            const float nitsG = PqToLinearNits(float((px >> 10) & 0x3FFu) / 1023.0f);
            const float nitsB = PqToLinearNits(float((px >> 20) & 0x3FFu) / 1023.0f);
            const float r = (1.6605f * nitsR - 0.5876f * nitsG - 0.0728f * nitsB) / safeWhite;
            const float g = (-0.1246f * nitsR + 1.1329f * nitsG - 0.0083f * nitsB) / safeWhite;
            const float b = (-0.0182f * nitsR - 0.1006f * nitsG + 1.1187f * nitsB) / safeWhite;
            const float a = float((px >> 30) & 0x3u) / 3.0f;
            StoreCompressedHdrPixelSrgb8(r, g, b, a, targetBgra, dst + size_t(x) * 4u);
        }
        return;
    }

    if (format == nvrhi::Format::RGBA16_FLOAT)
    {
        const float scrgbScale = 80.0f / safeWhite;
        for (uint32_t x = 0; x < width; x++)
        {
            uint16_t h[4] = {};
            memcpy(h, src + size_t(x) * 8u, sizeof(h));
            StoreCompressedHdrPixelSrgb8(
                DecodeHalfFloat(h[0]) * scrgbScale,
                DecodeHalfFloat(h[1]) * scrgbScale,
                DecodeHalfFloat(h[2]) * scrgbScale,
                DecodeHalfFloat(h[3]),
                targetBgra, dst + size_t(x) * 4u);
        }
        return;
    }

    const bool sourceBgra = format == nvrhi::Format::BGRA8_UNORM ||
                            format == nvrhi::Format::SBGRA8_UNORM;
    if (sourceBgra == targetBgra)
    {
        memcpy(dst, src, size_t(width) * 4u);
        return;
    }

    for (uint32_t x = 0; x < width; x++)
    {
        const uint8_t *s = src + size_t(x) * 4u;
        uint8_t *d = dst + size_t(x) * 4u;
        d[0] = s[2];
        d[1] = s[1];
        d[2] = s[0];
        d[3] = s[3];
    }
}

static bool IsReadbackFormatSupported(QrFrameReadbackFormat format)
{
    return format == QR_FRAME_READBACK_FORMAT_RGBA8_UNORM ||
           format == QR_FRAME_READBACK_FORMAT_BGRA8_UNORM;
}

static float FillPresentHdrParams(nvrhi::Format pipelineColorFormat, bool traced,
                                  bool needsDirectTexture, bool compose,
                                  float hdrPaperWhiteNits, RhiPresentParams &presentParams)
{
    const bool isPq = pipelineColorFormat == nvrhi::Format::R10G10B10A2_UNORM;
    const bool isScrgb = pipelineColorFormat == nvrhi::Format::RGBA16_FLOAT;
    const bool isUnormSdr = pipelineColorFormat == nvrhi::Format::RGBA8_UNORM ||
                            pipelineColorFormat == nvrhi::Format::BGRA8_UNORM;
    const float paperWhite = std::max(hdrPaperWhiteNits, 80.0f);
    presentParams.exposure[0] = (isPq || isScrgb) ? paperWhite : PRESENT_PARAMS.exposure[0];
    presentParams.exposure[1] = traced ? 1.0f : 0.0f;
    presentParams.exposure[2] = needsDirectTexture ? 1.0f : 0.0f;
    if (compose)
    {
        presentParams.exposure[3] = isUnormSdr ? 4.0f : (isScrgb ? 3.0f : (isPq ? 2.0f : 1.0f));
    }
    else
    {
        presentParams.exposure[3] = isUnormSdr ? -4.0f : (isScrgb ? -3.0f : (isPq ? -2.0f : 0.0f));
    }
    return paperWhite;
}

static nvrhi::ResourceStates ResolveSwapchainIdleState(const Swapchain *pSwapchain)
{
    return (pSwapchain != nullptr && pSwapchain->IsFrameGenerationActive())
        ? nvrhi::ResourceStates::ShaderResource
        : nvrhi::ResourceStates::Present;
}

QrResult NvrhiFrameSkeleton::GetFrameReadbackRequirements(QrFrameReadbackFormat format,
                                                           QrBool32 includeUi, uint32_t &width,
                                                           uint32_t &height, uint32_t &rowPitch,
                                                           uint64_t &bufferSize) const
{
    if (!IsReadbackFormatSupported(format) || includeUi == QR_FALSE)
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    nvrhi::TextureDesc desc;
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        if (swapchainTextures.empty())
        {
            return QR_FRAME_NOT_READY;
        }
        desc = swapchainTextures.front()->getDesc();
    }

    if (desc.width == 0 || desc.height == 0 || !IsReadbackSourceFormat(desc.format))
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    width = desc.width;
    height = desc.height;
    rowPitch = width * 4u;
    bufferSize = uint64_t(rowPitch) * height;
    return QR_SUCCESS;
}

namespace
{
QrResult ValidateReadbackSourceDesc(const QrFrameReadbackInfo &info, const nvrhi::TextureDesc &desc)
{
    if (desc.width == 0 || desc.height == 0 || info.width != desc.width || info.height != desc.height)
    {
        return QR_FRAME_NOT_READY;
    }

    if (!IsReadbackSourceFormat(desc.format))
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    const uint64_t requiredRowPitch = uint64_t(desc.width) * 4u;
    const uint64_t requiredSize = requiredRowPitch * desc.height;
    if (info.rowPitch < requiredRowPitch || info.bufferSize < requiredSize)
    {
        return QR_WRONG_ARGUMENT;
    }
    return QR_SUCCESS;
}
} // namespace

QrResult NvrhiFrameSkeleton::RequestFrameReadback(uint32_t frameIndex,
                                                   const QrFrameReadbackInfo &info,
                                                   uint64_t &requestId)
{
    if (info.pDst == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (info.frameId != QR_FRAME_ID_LATEST || info.includeUi != QR_TRUE ||
        !IsReadbackFormatSupported(info.format))
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    std::lock_guard<std::mutex> lock(readbackMutex);
    if (frameIndex >= readbackSlots.size())
    {
        return QR_WRONG_ARGUMENT;
    }

    ReadbackSlot &slot = readbackSlots[frameIndex];
    if (slot.queued || slot.pending)
    {
        return QR_READBACK_BUSY;
    }

    if (swapchainTextures.empty())
    {
        return QR_FRAME_NOT_READY;
    }

    const nvrhi::TextureDesc &desc = swapchainTextures.front()->getDesc();
    const QrResult validateResult = ValidateReadbackSourceDesc(info, desc);
    if (validateResult != QR_SUCCESS)
    {
        return validateResult;
    }

    slot.info = info;
    slot.sourceFormat = desc.format;
    slot.requestId = nextReadbackRequestId++;
    slot.ready = false;
    slot.failed = false;
    slot.queued = true;
    requestId = slot.requestId;
    return QR_SUCCESS;
}

QrResult NvrhiFrameSkeleton::GetFrameReadbackStatus(uint64_t requestId, QrBool32 &done) const
{
    done = QR_FALSE;

    if (requestId == 0)
    {
        return QR_READBACK_INVALID;
    }

    std::lock_guard<std::mutex> lock(readbackMutex);
    for (const ReadbackSlot &slot : readbackSlots)
    {
        if (slot.requestId != requestId)
        {
            continue;
        }

        if (slot.failed)
        {
            return QR_READBACK_FAILED;
        }

        done = slot.ready ? QR_TRUE : QR_FALSE;
        return QR_SUCCESS;
    }

    return QR_READBACK_INVALID;
}

void NvrhiFrameSkeleton::CompleteFrameReadback(uint32_t frameIndex)
{
    nvrhi::StagingTextureHandle localStaging;
    QrFrameReadbackInfo localInfo = {};
    uint64_t localRequestId = 0;
    float paperWhiteNits = 200.0f;
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        if (frameIndex >= readbackSlots.size())
        {
            return;
        }

        ReadbackSlot &slot = readbackSlots[frameIndex];

        if (!slot.pending)
        {
            return;
        }

        slot.pending = false;
        localStaging = slot.staging;
        localInfo = slot.info;
        localRequestId = slot.requestId;
        paperWhiteNits = lastHdrPaperWhiteNits;

        if (localStaging == nullptr || localInfo.pDst == nullptr)
        {
            slot.failed = true;
            return;
        }
    }

    size_t sourceRowPitch = 0;
    void *data = device->mapStagingTexture(localStaging, nvrhi::TextureSlice(),
                                           nvrhi::CpuAccessMode::Read, &sourceRowPitch);
    bool ok = false;
    if (data != nullptr)
    {
        const nvrhi::TextureDesc &desc = localStaging->getDesc();
        const bool targetBgra = localInfo.format == QR_FRAME_READBACK_FORMAT_BGRA8_UNORM;
        const uint32_t bpp = ReadbackSourceBytesPerPixel(desc.format);

        if (sourceRowPitch >= size_t(desc.width) * bpp &&
            localInfo.bufferSize >= uint64_t(localInfo.rowPitch) * desc.height)
        {
            for (uint32_t y = 0; y < desc.height; y++)
            {
                const uint8_t *src = static_cast<const uint8_t *>(data) + size_t(y) * sourceRowPitch;
                uint8_t *dst = static_cast<uint8_t *>(localInfo.pDst) + size_t(y) * localInfo.rowPitch;
                ConvertSwapchainRowToSdr8(desc.format, desc.width, paperWhiteNits, targetBgra, src, dst);
            }
            ok = true;
        }

        device->unmapStagingTexture(localStaging);
    }

    std::lock_guard<std::mutex> lock(readbackMutex);
    ReadbackSlot &slot = readbackSlots[frameIndex];
    if (slot.requestId == localRequestId && !slot.failed)
    {
        slot.ready = ok;
        slot.failed = !ok;
    }
}

void NvrhiFrameSkeleton::DestroyFrameReadback()
{
    std::lock_guard<std::mutex> lock(readbackMutex);
    for (ReadbackSlot &slot : readbackSlots)
    {
        if (slot.queued || slot.pending || slot.ready)
        {
            slot.failed = true;
        }

        slot.queued = false;
        slot.pending = false;
        slot.ready = false;
        slot.staging = nullptr;
    }
}

static uint32_t PngCrc32(const uint8_t *data, size_t size)
{
    uint32_t crc = 0xFFFFFFFFu;

    for (size_t i = 0; i < size; i++)
    {
        crc ^= data[i];

        for (int bit = 0; bit < 8; bit++)
        {
            crc = (crc >> 1) ^ (0xEDB88320u & (0u - (crc & 1u)));
        }
    }

    return crc ^ 0xFFFFFFFFu;
}

static uint32_t PngAdler32(const uint8_t *data, size_t size)
{
    uint32_t a = 1;
    uint32_t b = 0;

    for (size_t i = 0; i < size; i++)
    {
        a = (a + data[i]) % 65521u;
        b = (b + a) % 65521u;
    }

    return (b << 16) | a;
}

static void PngAppendU32(std::vector<uint8_t> &out, uint32_t value)
{
    out.push_back(uint8_t(value >> 24));
    out.push_back(uint8_t(value >> 16));
    out.push_back(uint8_t(value >> 8));
    out.push_back(uint8_t(value));
}

static void PngAppendChunk(std::vector<uint8_t> &out, const char *type, const std::vector<uint8_t> &data)
{
    PngAppendU32(out, uint32_t(data.size()));

    std::vector<uint8_t> crcInput;
    crcInput.reserve(4 + data.size());
    crcInput.insert(crcInput.end(), type, type + 4);
    crcInput.insert(crcInput.end(), data.begin(), data.end());

    out.insert(out.end(), type, type + 4);
    out.insert(out.end(), data.begin(), data.end());

    PngAppendU32(out, PngCrc32(crcInput.data(), crcInput.size()));
}

static bool WriteScreenshotPng(const std::string &path, const nvrhi::TextureDesc &desc,
                               const void *data, size_t rowPitch, float paperWhiteNits)
{
    if (data == nullptr || desc.width == 0 || desc.height == 0 || !IsReadbackSourceFormat(desc.format))
    {
        return false;
    }

    const uint32_t bpp = ReadbackSourceBytesPerPixel(desc.format);
    if (rowPitch < size_t(desc.width) * bpp)
    {
        return false;
    }

    std::vector<uint8_t> rgba(size_t(desc.width) * desc.height * 4);

    for (uint32_t y = 0; y < desc.height; y++)
    {
        const uint8_t *src = static_cast<const uint8_t *>(data) + size_t(y) * rowPitch;
        uint8_t *dst = rgba.data() + size_t(y) * desc.width * 4;
        ConvertSwapchainRowToSdr8(desc.format, desc.width, paperWhiteNits, false, src, dst);
    }

    std::vector<uint8_t> raw;
    raw.reserve(size_t(desc.height) * (1 + size_t(desc.width) * 4));

    for (uint32_t y = 0; y < desc.height; y++)
    {
        raw.push_back(0);
        const uint8_t *row = rgba.data() + size_t(y) * desc.width * 4;
        raw.insert(raw.end(), row, row + size_t(desc.width) * 4);
    }

    std::vector<uint8_t> idat;
    idat.reserve(raw.size() + (raw.size() / 65535 + 1) * 5 + 8);
    idat.push_back(0x78);
    idat.push_back(0x01);

    size_t offset = 0;
    while (offset < raw.size())
    {
        size_t block = raw.size() - offset;
        if (block > 65535)
        {
            block = 65535;
        }

        const uint16_t length = uint16_t(block);
        const uint16_t inverse = uint16_t(~length);

        idat.push_back(offset + block >= raw.size() ? 1 : 0);
        idat.push_back(uint8_t(length & 0xFF));
        idat.push_back(uint8_t((length >> 8) & 0xFF));
        idat.push_back(uint8_t(inverse & 0xFF));
        idat.push_back(uint8_t((inverse >> 8) & 0xFF));
        idat.insert(idat.end(), raw.begin() + offset, raw.begin() + offset + block);

        offset += block;
    }

    PngAppendU32(idat, PngAdler32(raw.data(), raw.size()));

    std::vector<uint8_t> png;
    png.reserve(8 + 25 + idat.size() + 12 + 12);

    const uint8_t signature[8] = { 137, 80, 78, 71, 13, 10, 26, 10 };
    png.insert(png.end(), signature, signature + 8);

    std::vector<uint8_t> ihdr;
    PngAppendU32(ihdr, desc.width);
    PngAppendU32(ihdr, desc.height);
    ihdr.push_back(8);
    ihdr.push_back(6);
    ihdr.push_back(0);
    ihdr.push_back(0);
    ihdr.push_back(0);

    PngAppendChunk(png, "IHDR", ihdr);
    PngAppendChunk(png, "IDAT", idat);
    PngAppendChunk(png, "IEND", std::vector<uint8_t>());

    std::ofstream file(path, std::ios::binary);
    if (!file)
    {
        return false;
    }

    file.write(reinterpret_cast<const char *>(png.data()), std::streamsize(png.size()));
    return file.good();
}

void NvrhiFrameSkeleton::CreateInternalGpuTimers(bool &ready)
{
    for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT && ready; slot++)
    {
        for (uint32_t pass = 0; pass < INTERNAL_GPU_PASS_COUNT && ready; pass++)
        {
            internalGpuPassQueries[slot][pass] = device->createTimerQuery();
            ready = internalGpuPassQueries[slot][pass] != nullptr;
        }
    }
}

void NvrhiFrameSkeleton::CreateGpuTimers()
{
    static_assert(GPU_PASS_COUNT == QR_GPU_PASS_COUNT, "the GPU pass list and the public pass count disagree");

    if (gpuTimersCreated)
    {
        return;
    }

    gpuTimersCreated = true;

    bool ready = true;

    for (uint32_t slot = 0; slot < MAX_FRAMES_IN_FLIGHT && ready; slot++)
    {
        gpuFrameQueries[slot] = device->createTimerQuery();
        ready = gpuFrameQueries[slot] != nullptr;

        for (uint32_t pass = 0; pass < GPU_PASS_COUNT && ready; pass++)
        {
            gpuPassQueries[slot][pass] = device->createTimerQuery();
            ready = gpuPassQueries[slot][pass] != nullptr;
        }
    }

    CreateInternalGpuTimers(ready);
    gpuTimersReady = ready;

    if (!ready)
    {
        print("Warning: RHI: the GPU timer queries could not be created; the pass timings stay empty");
    }
}

bool NvrhiFrameSkeleton::PollInternalGpuTimers(uint32_t frameIndex) const
{
    const uint32_t recordedInternal = internalGpuPassMasks[frameIndex];
    for (uint32_t pass = 0; pass < INTERNAL_GPU_PASS_COUNT; pass++)
    {
        if ((recordedInternal & (1u << pass)) != 0u)
        {
            nvrhi::ITimerQuery *query = internalGpuPassQueries[frameIndex][pass].Get();
            if (query == nullptr || !device->pollTimerQuery(query))
            {
                return false;
            }
        }
    }
    return true;
}

void NvrhiFrameSkeleton::ReadAndResetInternalGpuTimers(uint32_t frameIndex, bool complete)
{
    const uint32_t recordedInternal = internalGpuPassMasks[frameIndex];
    for (uint32_t pass = 0; pass < INTERNAL_GPU_PASS_COUNT; pass++)
    {
        if ((recordedInternal & (1u << pass)) == 0u)
        {
            continue;
        }

        nvrhi::ITimerQuery *query = internalGpuPassQueries[frameIndex][pass].Get();
        if (query != nullptr)
        {
            if (complete)
            {
                internalGpuPassMs[pass] = device->getTimerQueryTime(query) * 1000.0f;
            }
            device->resetTimerQuery(query);
        }
    }
    internalGpuPassMasks[frameIndex] = 0;
}

void NvrhiFrameSkeleton::ResetPublicGpuTimers(uint32_t frameIndex,
                                              nvrhi::ITimerQuery *frameQuery,
                                              uint32_t recordedPasses)
{
    if (frameQuery != nullptr)
    {
        device->resetTimerQuery(frameQuery);
    }
    for (uint32_t pass = 0; pass < GPU_PASS_COUNT; pass++)
    {
        if ((recordedPasses & (1u << pass)) != 0 && gpuPassQueries[frameIndex][pass] != nullptr)
        {
            device->resetTimerQuery(gpuPassQueries[frameIndex][pass].Get());
        }
    }
    gpuPassMasks[frameIndex] = 0;
}

void NvrhiFrameSkeleton::ReadGpuTimings(uint32_t frameIndex)
{
    gpuTimingValid = false;
    gpuFrameMs = 0.0f;
    std::fill_n(gpuPassMs, GPU_PASS_COUNT, 0.0f);
    std::fill_n(internalGpuPassMs, INTERNAL_GPU_PASS_COUNT, 0.0f);

    if (!gpuTimersReady || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return;
    }

    nvrhi::ITimerQuery *frameQuery = gpuFrameQueries[frameIndex].Get();
    bool complete = frameQuery != nullptr && device->pollTimerQuery(frameQuery);
    const uint32_t recordedPasses = gpuPassMasks[frameIndex];
    for (uint32_t pass = 0; pass < GPU_PASS_COUNT && complete; pass++)
    {
        if ((recordedPasses & (1u << pass)) != 0)
        {
            nvrhi::ITimerQuery *query = gpuPassQueries[frameIndex][pass].Get();
            complete = query != nullptr && device->pollTimerQuery(query);
        }
    }
    complete = complete && PollInternalGpuTimers(frameIndex);

    if (complete)
    {
        gpuFrameMs = device->getTimerQueryTime(frameQuery) * 1000.0f;
        for (uint32_t pass = 0; pass < GPU_PASS_COUNT; pass++)
        {
            if ((recordedPasses & (1u << pass)) != 0)
            {
                gpuPassMs[pass] = device->getTimerQueryTime(gpuPassQueries[frameIndex][pass].Get()) * 1000.0f;
            }
        }
        gpuTimingValid = true;
        lastFrameUsedAsyncCompute = slotUsedAsyncCompute[frameIndex];
    }

    slotUsedAsyncCompute[frameIndex] = false;
    ResetPublicGpuTimers(frameIndex, frameQuery, recordedPasses);
    ReadAndResetInternalGpuTimers(frameIndex, complete);
}

QrCpuPassIndex NvrhiFrameSkeleton::CpuPassForGpuPass(uint32_t pass)
{
    switch (pass)
    {
        case GPU_PASS_SETUP: return QR_CPU_PASS_RHI_SETUP;
        case GPU_PASS_COMPOSE: return QR_CPU_PASS_COMPOSE;
        case GPU_PASS_UPSCALE: return QR_CPU_PASS_UPSCALE;
        case GPU_PASS_POST: return QR_CPU_PASS_POST;
        case GPU_PASS_UI: return QR_CPU_PASS_UI;
        case GPU_PASS_POSTUI: return QR_CPU_PASS_POSTUI;
        case GPU_PASS_PRESENT: return QR_CPU_PASS_PRESENT_RECORD;
        default: return QR_CPU_PASS_COUNT;
    }
}

void NvrhiFrameSkeleton::BeginGpuPass(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t pass)
{
    if (cpuProfiler != nullptr)
    {
        cpuProfiler->Begin(CpuPassForGpuPass(pass));
    }
    if (!gpuTimersReady || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT || pass >= GPU_PASS_COUNT)
    {
        return;
    }

    nvrhi::ITimerQuery *query = gpuPassQueries[frameIndex][pass].Get();

    if (query != nullptr)
    {
        pCommandList->beginTimerQuery(query);
    }
}

void NvrhiFrameSkeleton::EndGpuPass(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t pass)
{
    if (cpuProfiler != nullptr)
    {
        cpuProfiler->End(CpuPassForGpuPass(pass));
    }
    if (!gpuTimersReady || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT || pass >= GPU_PASS_COUNT)
    {
        return;
    }

    nvrhi::ITimerQuery *query = gpuPassQueries[frameIndex][pass].Get();

    if (query != nullptr)
    {
        pCommandList->endTimerQuery(query);
        gpuPassMasks[frameIndex] |= 1u << pass;
    }
}

void NvrhiFrameSkeleton::BeginInternalGpuPass(nvrhi::ICommandList *pCommandList,
                                              uint32_t frameIndex, uint32_t pass)
{
    if (!gpuTimersReady || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        pass >= INTERNAL_GPU_PASS_COUNT)
    {
        return;
    }

    nvrhi::ITimerQuery *query = internalGpuPassQueries[frameIndex][pass].Get();
    if (query != nullptr)
    {
        pCommandList->beginTimerQuery(query);
    }
}

void NvrhiFrameSkeleton::EndInternalGpuPass(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex, uint32_t pass)
{
    if (!gpuTimersReady || pCommandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        pass >= INTERNAL_GPU_PASS_COUNT)
    {
        return;
    }

    nvrhi::ITimerQuery *query = internalGpuPassQueries[frameIndex][pass].Get();
    if (query != nullptr)
    {
        pCommandList->endTimerQuery(query);
        internalGpuPassMasks[frameIndex] |= 1u << pass;
    }
}

bool NvrhiFrameSkeleton::GetGpuTimings(float *pFrameMs, float *pPassMs) const
{
    if (!gpuTimingValid)
    {
        return false;
    }

    if (pFrameMs != nullptr)
    {
        *pFrameMs = gpuFrameMs;
    }

    if (pPassMs != nullptr)
    {
        for (uint32_t pass = 0; pass < GPU_PASS_COUNT; pass++)
        {
            pPassMs[pass] = gpuPassMs[pass];
        }
    }

    return true;
}

rhi::SubpassTimerSink NvrhiFrameSkeleton::MakeSubpassTimerSink(uint32_t frameIndex, bool isComputeQueue)
{
    rhi::SubpassTimerSink sink;
    if (!gpuTimersReady || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return sink;
    }
    if (isComputeQueue && (frameContext == nullptr || !frameContext->AreComputeTimestampsSupported()))
    {
        return sink;
    }
    sink.queries = internalGpuPassQueries[frameIndex];
    sink.recordedMask = &internalGpuPassMasks[frameIndex];
    sink.enabled = true;
    return sink;
}

bool NvrhiFrameSkeleton::GetInternalIdTech8GpuTimings(float *pLightGridMs,
                                                      float *pLightVolumeMs,
                                                      float *pFroxelsMs) const
{
    if (!gpuTimingValid)
    {
        return false;
    }

    if (pLightGridMs != nullptr)
    {
        *pLightGridMs = internalGpuPassMs[INTERNAL_GPU_PASS_LIGHT_GRID];
    }
    if (pLightVolumeMs != nullptr)
    {
        *pLightVolumeMs = internalGpuPassMs[INTERNAL_GPU_PASS_LV_TRACE] +
                          internalGpuPassMs[INTERNAL_GPU_PASS_LV_SHADE] +
                          internalGpuPassMs[INTERNAL_GPU_PASS_LV_INTEGRATE];
    }
    if (pFroxelsMs != nullptr)
    {
        *pFroxelsMs = internalGpuPassMs[INTERNAL_GPU_PASS_FROXELS];
    }
    return true;
}

void NvrhiFrameSkeleton::FillIdTech8GpuTimings(QrIdTech8GpuTimings &outTimings) const
{
    outTimings.valid = gpuTimingValid ? QR_TRUE : QR_FALSE;
    outTimings.asyncComputeActive = lastFrameUsedAsyncCompute ? QR_TRUE : QR_FALSE;
    if (!gpuTimingValid)
    {
        return;
    }

    outTimings.frameTotalMs = gpuFrameMs;
    outTimings.lightGridMs = internalGpuPassMs[INTERNAL_GPU_PASS_LIGHT_GRID];
    outTimings.lightVolumeTraceMs = internalGpuPassMs[INTERNAL_GPU_PASS_LV_TRACE];
    outTimings.lightVolumeShadeMs = internalGpuPassMs[INTERNAL_GPU_PASS_LV_SHADE];
    outTimings.lightVolumeIntegrateMs = internalGpuPassMs[INTERNAL_GPU_PASS_LV_INTEGRATE];
    outTimings.wrcWarmupMs = internalGpuPassMs[INTERNAL_GPU_PASS_WRC_WARMUP];
    outTimings.finalGatherMs = internalGpuPassMs[INTERNAL_GPU_PASS_FINAL_GATHER];
    outTimings.giDenoiseMs = internalGpuPassMs[INTERNAL_GPU_PASS_GI_DENOISE];
    outTimings.giUpscaleMs = internalGpuPassMs[INTERNAL_GPU_PASS_GI_UPSCALE];
    outTimings.indSpecHiZMs = internalGpuPassMs[INTERNAL_GPU_PASS_INDSPEC_HIZ];
    outTimings.indSpecTraceMs = internalGpuPassMs[INTERNAL_GPU_PASS_INDSPEC_TRACE];
    outTimings.indSpecUpscaleMs = internalGpuPassMs[INTERNAL_GPU_PASS_INDSPEC_UPSCALE];
    outTimings.ssdoTraceMs = internalGpuPassMs[INTERNAL_GPU_PASS_SSDO_TRACE];
    outTimings.ssdoDenoiseMs = internalGpuPassMs[INTERNAL_GPU_PASS_SSDO_DENOISE];
    outTimings.froxelsMs = internalGpuPassMs[INTERNAL_GPU_PASS_FROXELS];
    outTimings.directRestirMs = gpuPassMs[GPU_PASS_DIRECT];
    outTimings.streamlinedComposeMs = gpuPassMs[GPU_PASS_COMPOSE];
}

void NvrhiFrameSkeleton::FillComposePostGpuTimings(QrComposePostGpuTimings &outTimings) const
{
    outTimings.valid = gpuTimingValid ? QR_TRUE : QR_FALSE;
    if (!gpuTimingValid)
    {
        return;
    }

    outTimings.composeTemporalMs = internalGpuPassMs[INTERNAL_GPU_PASS_COMPOSE_TEMPORAL];
    outTimings.composeAtrousMs = internalGpuPassMs[INTERNAL_GPU_PASS_COMPOSE_ATROUS];
    outTimings.composeOverlayMs = internalGpuPassMs[INTERNAL_GPU_PASS_COMPOSE_OVERLAY];
    outTimings.composeOpticalMs = internalGpuPassMs[INTERNAL_GPU_PASS_COMPOSE_OPTICAL];
    outTimings.postFinishMs = internalGpuPassMs[INTERNAL_GPU_PASS_POST_FINISH];
    outTimings.postCopyMs = internalGpuPassMs[INTERNAL_GPU_PASS_POST_COPY];
}

void NvrhiFrameSkeleton::FillWaterGpuTimings(QrWaterGpuTimings &outTimings) const
{
    outTimings.valid = gpuTimingValid ? QR_TRUE : QR_FALSE;
    if (!gpuTimingValid)
    {
        return;
    }

    outTimings.waterCausticsMs = internalGpuPassMs[INTERNAL_GPU_PASS_WATER_CAUSTICS];
    outTimings.waterMurkMs = internalGpuPassMs[INTERNAL_GPU_PASS_WATER_MURK];
    outTimings.liquidWavesMs = internalGpuPassMs[INTERNAL_GPU_PASS_LIQUID_WAVES];
}

bool NvrhiFrameSkeleton::PrepareIdTech8LightSet(nvrhi::ICommandList *pCommandList,
                                                uint32_t frameIndex,
                                                const ShGlobalUniform *pUniform)
{
    if (rtDirectPass == nullptr || pUniform == nullptr || pCommandList == nullptr)
    {
        return false;
    }

    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
    const bool lightReady = rtDirectPass->EnsureLightSet(
        pCommandList, frameIndex, pUniform->frameId, worldUniformBuffer.Get());

    if (lightReady && rtIndirectPass != nullptr)
    {
        rtIndirectPass->PrepareCubemapSets(pCommandList);
    }

    return lightReady;
}

void NvrhiFrameSkeleton::RecordIdTech8VolumeAndFroxels(nvrhi::ICommandList *pCommandList,
                                                       uint32_t frameIndex,
                                                       const ShGlobalUniform *pUniform)
{
    if (rtDirectPass == nullptr || pUniform == nullptr || pCommandList == nullptr)
    {
        return;
    }

    RhiRtPrimaryPass::VertexData passVertexData;
    nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
    if (accelStructs != nullptr)
    {
        const rhi::RhiAccelStructs::VertexDataBuffers vertexData = accelStructs->GetVertexDataBuffers(frameIndex);
        passVertexData.staticVertices = vertexData.staticVertices;
        passVertexData.dynamicVertices = vertexData.dynamicVertices;
        passVertexData.staticIndices = vertexData.staticIndices;
        passVertexData.dynamicIndices = vertexData.dynamicIndices;
        passVertexData.geometryInstances = vertexData.geometryInstances;
        passVertexData.dynamicVerticesPrev = vertexData.previousDynamicVertices;
        passVertexData.prevDynamicIndices = vertexData.previousDynamicIndices;
        pTopLevel = accelStructs->GetTopLevel(frameIndex);
    }

    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
    rtDirectPass->DispatchLightVolume(
        pCommandList, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
}

void NvrhiFrameSkeleton::RecordIdTech8LightingPrepass(nvrhi::ICommandList *pCommandList,
                                                      uint32_t frameIndex,
                                                      const ShGlobalUniform *pUniform)
{
    if (!PrepareIdTech8LightSet(pCommandList, frameIndex, pUniform))
    {
        return;
    }

    RecordIdTech8VolumeAndFroxels(pCommandList, frameIndex, pUniform);
}

NvrhiFrameSkeleton::AsyncPrepassState NvrhiFrameSkeleton::StartAsyncIdTech8Phase1a(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    const ShGlobalUniform *pUniform,
    const RhiRtPrimaryPass::VertexData &passVertexData)
{
    AsyncPrepassState state;
    const bool useAsyncCompute =
        pUniform != nullptr && pUniform->finalGatherParams[3] != 0u &&
        frameContext != nullptr && frameContext->HasAsyncCompute() &&
        rtDirectPass != nullptr && pCommandList != nullptr;
    if (!useAsyncCompute ||
        !rtDirectPass->PrepareLightBuffersForFrame(
            pCommandList, frameIndex, pUniform->frameId, worldUniformBuffer.Get()))
    {
        return state;
    }

    state.lightBuffersPrepared = true;
    const uint64_t setupInstance = frameContext->SubmitAndReopenGraphics(frameIndex);
    nvrhi::ICommandList *computeCmd = frameContext->BeginAsyncCompute(frameIndex, setupInstance);
    if (computeCmd == nullptr)
    {
        return state;
    }

    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, true));
    rtDirectPass->DispatchLightGridIfDirty(computeCmd, frameIndex, pUniform->frameId);
    state.lightGridDispatched = true;

    nvrhi::rt::IAccelStruct *pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    if (pUniform->lightVolumeParams[0] != 0.0f)
    {
        state.volumeTraceDispatched = rtDirectPass->DispatchLightVolumeTrace(
            computeCmd, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
    }

    state.asyncInstance = frameContext->EndAsyncCompute(frameIndex);
    if (state.asyncInstance != 0)
    {
        slotUsedAsyncCompute[frameIndex] = true;
    }
    return state;
}

void NvrhiFrameSkeleton::PrepareTracedRasterSkyPass(nvrhi::ICommandList *pCommandList,
                                                    uint32_t frameIndex,
                                                    const SkyFrameInputs &sky)
{
    if (rasterVertexDeviceWrap != nullptr && rasterIndexDeviceWrap != nullptr)
    {
        skyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(), rasterIndexDeviceWrap.Get());
        if (rasterSkyPass != nullptr)
        {
            rasterSkyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(), rasterIndexDeviceWrap.Get());
        }
    }

    skyPass->SetSkyCamera(sky.view, sky.projection, sky.jitter, sky.skyViewerPos);

    nvrhi::ITexture *albedo = skyPass->GetAlbedoTexture(frameIndex);
    if (albedo != nullptr &&
        pCommandList->getTextureSubresourceState(albedo, 0, 0) == nvrhi::ResourceStates::Unknown)
    {
        pCommandList->beginTrackingTextureState(albedo, nvrhi::AllSubresources,
                                                nvrhi::ResourceStates::UnorderedAccess);
    }
}

void NvrhiFrameSkeleton::RecordTracedRasterSky(nvrhi::ICommandList *pCommandList,
                                               uint32_t frameIndex,
                                               const SkyFrameInputs &sky,
                                               const ShGlobalUniform *pUniform)
{
    if (skyPass == nullptr || sky.framebuffers == nullptr || sky.disableRasterization ||
        pUniform == nullptr || pUniform->skyType != SKY_TYPE_RASTERIZED_GEOMETRY)
    {
        return;
    }

    PrepareTracedRasterSkyPass(pCommandList, frameIndex, sky);
    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_SKY);

    if (rasterSkyPass != nullptr && rasterSkyPass->IsCreated())
    {
        rasterSkyPass->Render(pCommandList, sky.draws, sky.drawCount, sky.skyFaceViewProj,
                              sky.applyVertexColorGamma);

        if (proceduralSkyPass != nullptr && proceduralSkyPass->IsCreated())
        {
            proceduralSkyPass->Invalidate();
        }
    }

    skyPass->Render(pCommandList, sky.draws, sky.drawCount, sky.applyVertexColorGamma,
                    /* legacyViewport = */ true);

    EndGpuPass(pCommandList, frameIndex, GPU_PASS_SKY);

    nvrhi::ITexture *albedo = skyPass->GetAlbedoTexture(frameIndex);
    if (albedo != nullptr)
    {
        pCommandList->setTextureState(albedo, nvrhi::AllSubresources,
                                      nvrhi::ResourceStates::UnorderedAccess);
    }
}

void NvrhiFrameSkeleton::StartAsyncIdTech8Phase1b(nvrhi::ICommandList *pCommandList,
                                                  uint32_t frameIndex,
                                                  const RhiRtPrimaryPass::VertexData &passVertexData,
                                                  AsyncPrepassState &ioState)
{
    if (rtIndirectPass != nullptr && pCommandList != nullptr)
    {
        rtIndirectPass->PrepareCubemapSets(pCommandList);
    }

    if (!ioState.volumeTraceDispatched || ioState.asyncInstance == 0 ||
        frameContext == nullptr || rtDirectPass == nullptr || pCommandList == nullptr)
    {
        return;
    }

    const uint64_t skyDoneInstance = frameContext->SubmitAndReopenGraphics(frameIndex);
    nvrhi::ICommandList *computeCmd = frameContext->BeginAsyncCompute(frameIndex, skyDoneInstance);
    nvrhi::rt::IAccelStruct *pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    if (computeCmd == nullptr)
    {
        frameContext->WaitGraphicsOnAsyncCompute(frameIndex, ioState.asyncInstance);
        ioState.asyncInstance = 0;
        rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
        rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
            pCommandList, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
        return;
    }

    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, true));
    rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
        computeCmd, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
    const uint64_t phase1bInstance = frameContext->EndAsyncCompute(frameIndex);
    if (phase1bInstance != 0)
    {
        ioState.asyncInstance = phase1bInstance;
        slotUsedAsyncCompute[frameIndex] = true;
    }
    else
    {
        frameContext->WaitGraphicsOnAsyncCompute(frameIndex, ioState.asyncInstance);
        ioState.asyncInstance = 0;
        rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
        rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
            pCommandList, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
    }
}

void NvrhiFrameSkeleton::FinishIdTech8Prepass(nvrhi::ICommandList *pCommandList,
                                              uint32_t frameIndex,
                                              const ShGlobalUniform *pUniform,
                                              const RhiRtPrimaryPass::VertexData &passVertexData,
                                              const AsyncPrepassState &state)
{
    if (state.asyncInstance != 0 && frameContext != nullptr)
    {
        frameContext->WaitGraphicsOnAsyncCompute(frameIndex, state.asyncInstance);
        return;
    }

    if (state.lightBuffersPrepared && rtDirectPass != nullptr && pUniform != nullptr && pCommandList != nullptr)
    {
        rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
        if (!state.lightGridDispatched)
        {
            rtDirectPass->DispatchLightGridIfDirty(pCommandList, frameIndex, pUniform->frameId);
        }
        nvrhi::rt::IAccelStruct *pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
        if (state.volumeTraceDispatched)
        {
            rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
                pCommandList, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
        }
        else if (pUniform->lightVolumeParams[0] != 0.0f)
        {
            rtDirectPass->DispatchLightVolume(
                pCommandList, frameIndex, pTopLevel, worldUniformBuffer.Get(), passVertexData);
        }
        return;
    }

    RecordIdTech8LightingPrepass(pCommandList, frameIndex, pUniform);
}

void NvrhiFrameSkeleton::RecordDirectPass(nvrhi::ICommandList *pCommandList,
                                          uint32_t frameIndex,
                                          const SkyFrameInputs &sky,
                                          const ShGlobalUniform *pUniform,
                                          const RhiRtPrimaryPass::VertexData &passVertexData)
{
    if (rtDirectPass == nullptr || pUniform == nullptr)
    {
        return;
    }
    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_DIRECT);
    RhiRtDirectPass::RenderInputs directInputs;
    directInputs.pCommandList = pCommandList;
    directInputs.frameIndex = frameIndex;
    directInputs.frameId = pUniform->frameId;
    directInputs.pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    directInputs.pUniformBuffer = worldUniformBuffer.Get();
    directInputs.pVertexData = &passVertexData;
    directInputs.pFramebuffers = sky.framebuffers;
    directInputs.width = sky.width;
    directInputs.height = sky.height;
    directInputs.restirMode = pUniform->restirParams[0];
    directInputs.sceneFeatureFlags = pUniform->sceneFeatureParams[0];
    rtDirectPass->Render(directInputs);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_DIRECT);
}

bool NvrhiFrameSkeleton::TryRecordAsyncSsdoAndDirectPasses(nvrhi::ICommandList *pCommandList,
                                                           uint32_t frameIndex,
                                                           const SkyFrameInputs &sky,
                                                           const ShGlobalUniform *pUniform,
                                                           const RhiRtPrimaryPass::VertexData &passVertexData)
{
    RhiIdTech8GiPass::RenderInputs giInputs;
    giInputs.topLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    giInputs.uniformBuffer = worldUniformBuffer.Get();
    giInputs.vertexData = passVertexData;
    giInputs.framebuffers = sky.framebuffers;
    giInputs.width = sky.width;
    giInputs.height = sky.height;
    giInputs.finalGatherEnabled = true;
    giInputs.finalGatherQuality = pUniform->finalGatherParams[1];
    giInputs.ssdoEnabled = true;

    if (!idTech8GiPass->PrepareForAsyncSsdo(pCommandList, frameIndex, giInputs) ||
        !rtDirectPass->PreTransitionGbuffersForAsyncOverlap(
            pCommandList, frameIndex, sky.framebuffers, sky.width, sky.height))
    {
        return false;
    }

    const uint64_t setupInstance = frameContext->SubmitAndReopenGraphics(frameIndex);
    nvrhi::ICommandList *computeCmd = frameContext->BeginAsyncCompute(frameIndex, setupInstance);
    if (computeCmd == nullptr)
    {
        idTech8GiPass->RestoreAfterAsyncSsdo(pCommandList, frameIndex);
        rtDirectPass->RestoreGbuffersAfterAsyncOverlap(pCommandList, frameIndex);
        pCommandList->commitBarriers();
        return false;
    }

    idTech8GiPass->DispatchSsdoAsync(
        computeCmd, frameIndex, giInputs, MakeSubpassTimerSink(frameIndex, true));
    const uint64_t ssdoAsyncInst = frameContext->EndAsyncCompute(frameIndex);
    if (ssdoAsyncInst != 0)
    {
        slotUsedAsyncCompute[frameIndex] = true;
    }

    RecordDirectPass(pCommandList, frameIndex, sky, pUniform, passVertexData);

    if (ssdoAsyncInst != 0)
    {
        frameContext->WaitGraphicsOnAsyncCompute(frameIndex, ssdoAsyncInst);
    }
    idTech8GiPass->RestoreAfterAsyncSsdo(pCommandList, frameIndex);
    rtDirectPass->RestoreGbuffersAfterAsyncOverlap(pCommandList, frameIndex);
    pCommandList->commitBarriers();

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_INDIRECT);
    if (rtIndirectPass != nullptr)
    {
        rtIndirectPass->PrepareCubemapSets(pCommandList);
        rtIndirectPass->EnsureBlueNoiseSet(pCommandList);
    }
    idTech8GiPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
    idTech8GiPass->DispatchFinalGatherAndUpscale(pCommandList, frameIndex, giInputs);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_INDIRECT);
    return true;
}

void NvrhiFrameSkeleton::RecordDirectAndIndirectPasses(nvrhi::ICommandList *pCommandList,
                                                       uint32_t frameIndex,
                                                       const SkyFrameInputs &sky,
                                                       const ShGlobalUniform *pUniform,
                                                       const RhiRtPrimaryPass::VertexData &passVertexData,
                                                       bool filterEnabled)
{
    (void)filterEnabled;
    const bool giPassReady = idTech8GiPass != nullptr && idTech8GiPass->IsCreated();
    const bool canAsyncSsdo =
        pUniform != nullptr && pUniform->finalGatherParams[0] != 0u &&
        pUniform->ssdoParams[0] > 0.5f && pUniform->finalGatherParams[3] != 0u &&
        giPassReady && frameContext != nullptr && frameContext->HasAsyncCompute() &&
        rtDirectPass != nullptr && pCommandList != nullptr;

    if (canAsyncSsdo && TryRecordAsyncSsdoAndDirectPasses(pCommandList, frameIndex, sky, pUniform, passVertexData))
    {
        return;
    }

    RecordDirectPass(pCommandList, frameIndex, sky, pUniform, passVertexData);
    RecordIndirectOrIdTech8GiPass(pCommandList, frameIndex, sky, pUniform, passVertexData);
}

void NvrhiFrameSkeleton::RecordIndirectOrIdTech8GiPass(nvrhi::ICommandList *pCommandList,
                                                       uint32_t frameIndex,
                                                       const SkyFrameInputs &sky,
                                                       const ShGlobalUniform *pUniform,
                                                       const RhiRtPrimaryPass::VertexData &passVertexData)
{
    if (rtIndirectPass == nullptr || pUniform == nullptr)
    {
        return;
    }

    const bool finalGatherActive =
        pUniform->finalGatherParams[0] != 0u &&
        idTech8GiPass != nullptr && idTech8GiPass->IsCreated();
    const bool ssdoActive =
        pUniform->ssdoParams[0] > 0.5f &&
        idTech8GiPass != nullptr && idTech8GiPass->IsCreated();

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_INDIRECT);
    if (finalGatherActive)
    {
        rtIndirectPass->PrepareCubemapSets(pCommandList);
        rtIndirectPass->EnsureBlueNoiseSet(pCommandList);
    }
    else
    {
        rtIndirectPass->Render(
            pCommandList, frameIndex,
            pUniform->giBounceRays[0],
            accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr,
            worldUniformBuffer.Get(),
            passVertexData,
            sky.framebuffers,
            sky.width, sky.height);
    }

    if (finalGatherActive || ssdoActive)
    {
        idTech8GiPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
        RhiIdTech8GiPass::RenderInputs giInputs;
        giInputs.topLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
        giInputs.uniformBuffer = worldUniformBuffer.Get();
        giInputs.vertexData = passVertexData;
        giInputs.framebuffers = sky.framebuffers;
        giInputs.width = sky.width;
        giInputs.height = sky.height;
        giInputs.finalGatherEnabled = finalGatherActive;
        giInputs.finalGatherQuality = pUniform->finalGatherParams[1];
        giInputs.ssdoEnabled = ssdoActive;
        idTech8GiPass->Render(pCommandList, frameIndex, giInputs);
    }
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_INDIRECT);
}

void NvrhiFrameSkeleton::PrepareComposeIdTech8Gi(nvrhi::ICommandList *pCommandList,
                                                 uint32_t frameIndex,
                                                 const ShGlobalUniform *pUniform)
{
    const bool finalGatherActive =
        pUniform != nullptr && pUniform->finalGatherParams[0] != 0u &&
        idTech8GiPass != nullptr && idTech8GiPass->IsCreated();
    const bool ssdoActive =
        pUniform != nullptr && pUniform->ssdoParams[0] > 0.5f &&
        idTech8GiPass != nullptr && idTech8GiPass->IsCreated();
    if (idTech8GiPass != nullptr)
    {
        idTech8GiPass->EnsureComposeReady(pCommandList, frameIndex, finalGatherActive, ssdoActive);
    }
    if (rtComposePass != nullptr)
    {
        rtComposePass->SetFinalGatherActive(finalGatherActive);
        rtComposePass->SetVarianceAntilagActive(pUniform != nullptr && pUniform->fltEnable[1] >= 0.5f);
    }
}

void NvrhiFrameSkeleton::RecordGradientReprojectIfEnabled(nvrhi::ICommandList *pCommandList,
                                                          uint32_t frameIndex,
                                                          const SkyFrameInputs &sky,
                                                          const ShGlobalUniform *pUniform,
                                                          bool filterEnabled)
{
    if (rtComposePass == nullptr || !filterEnabled ||
        (pUniform != nullptr && pUniform->fltEnable[1] >= 0.5f))
    {
        return;
    }
    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_GRADIENT);
    rtComposePass->RenderGradientReproject(
        pCommandList, frameIndex, sky.framebuffers, sky.width, sky.height,
        sky.upscaledWidth, sky.upscaledHeight, worldUniformBuffer.Get());
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_GRADIENT);
}

void NvrhiFrameSkeleton::ReleaseLightShaftTargetsIfIdle(bool active, bool forceRelease)
{
    if (lightShaftVolumePass == nullptr)
    {
        return;
    }

    if (active)
    {
        lightShaftIdleFrames = 0;
        return;
    }

    if (!lightShaftVolumePass->HasAllocatedTargets())
    {
        lightShaftIdleFrames = 0;
        return;
    }

    constexpr uint32_t kLightShaftIdleReleaseFrames = 60u;
    lightShaftIdleFrames++;
    if (forceRelease || lightShaftIdleFrames >= kLightShaftIdleReleaseFrames)
    {
        lightShaftVolumePass->ReleaseTargets();
        lightShaftIdleFrames = 0;
    }
}

static bool DidCameraJumpBeyond(const NvrhiFrameSkeleton::SkyFrameInputs &sky, float maxDistMeters)
{
    if (sky.uniform == nullptr || sky.uniform->GetData() == nullptr)
    {
        return false;
    }

    const float *cur = sky.uniform->GetData()->cameraPosition;
    const float *prev = sky.uniform->GetData()->cameraPositionPrev;
    const float dx = cur[0] - prev[0];
    const float dy = cur[1] - prev[1];
    const float dz = cur[2] - prev[2];
    return (dx * dx + dy * dy + dz * dz) > (maxDistMeters * maxDistMeters);
}

static bool DidCameraTeleport(const NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    constexpr float kTeleportDistMeters = 2.5f;
    return DidCameraJumpBeyond(sky, kTeleportDistMeters);
}

bool NvrhiFrameSkeleton::ShouldResetHistory(const SkyFrameInputs &sky,
                                            bool &outFilterEnabled,
                                            bool &outResetWorldCaches) const
{
    const ShGlobalUniform *uniformData =
        (sky.uniform != nullptr) ? sky.uniform->GetData() : nullptr;
    outFilterEnabled = (uniformData != nullptr) && (uniformData->fltEnable[0] >= 0.5f);
    outResetWorldCaches = false;
    if (sky.renderUiOnly)
    {
        return false;
    }
    const bool sdrLightingActive = (uniformData != nullptr) && (uniformData->sdrLightingParams[0] > 0.0f);
    const bool sdrLightingChanged = hasTrackedSdrLighting && (sdrLightingActive != previousSdrLightingActive);
    constexpr float kWorldTeleportDistMeters = 128.0f;
    outResetWorldCaches = sky.preprocessStatic || sdrLightingChanged ||
                          DidCameraJumpBeyond(sky, kWorldTeleportDistMeters);
    return outResetWorldCaches || previousFrameUiOnly || pendingHistoryReset ||
           DidCameraTeleport(sky) || (!previousFilterEnabled && outFilterEnabled);
}

void NvrhiFrameSkeleton::UpdateHistoryTracking(const SkyFrameInputs &sky, bool filterEnabledNow)
{
    previousFrameUiOnly = sky.renderUiOnly;
    if (!sky.renderUiOnly)
    {
        pendingHistoryReset = false;
        previousFilterEnabled = filterEnabledNow;
        const ShGlobalUniform *uniformData =
            (sky.uniform != nullptr) ? sky.uniform->GetData() : nullptr;
        previousSdrLightingActive =
            (uniformData != nullptr) && (uniformData->sdrLightingParams[0] > 0.0f);
        hasTrackedSdrLighting = true;
    }
}

void NvrhiFrameSkeleton::MaybeInvalidateProceduralSkyForSdrChange(const ShGlobalUniform *pUniform)
{
    if (pUniform == nullptr || !hasTrackedSdrLighting ||
        proceduralSkyPass == nullptr || !proceduralSkyPass->IsCreated())
    {
        return;
    }
    const bool sdrLightingNow = pUniform->sdrLightingParams[0] > 0.0f;
    if (sdrLightingNow != previousSdrLightingActive)
    {
        proceduralSkyPass->Invalidate();
    }
}

static void ResolveLinearMediumTintFromUniform(const float srgb[3],
                                             QrBool32 &outUseCustom,
                                             QrFloat3D &outColor)
{
    float maxChan = 0.0f;
    for (int i = 0; i < 3; i++)
    {
        if (!std::isfinite(srgb[i]))
        {
            outUseCustom = QR_FALSE;
            outColor = {};
            return;
        }
        maxChan = std::max(maxChan, srgb[i]);
    }
    if (maxChan <= 1e-4f)
    {
        outUseCustom = QR_FALSE;
        outColor = {};
        return;
    }
    for (int i = 0; i < 3; i++)
    {
        const float c = std::clamp(srgb[i], 0.01f, 1.0f);
        outColor.data[i] = c * c;
    }
    outUseCustom = QR_TRUE;
}

static void AppendAutoLiquidSplashSpawns(const std::vector<LiquidAutoSplashEvent> &events,
                                         const ShGlobalUniform *uniform,
                                         const float worldUp[3],
                                         std::vector<RhiGpuParticlePass::SpawnSubmission> &outSpawns)
{
    std::vector<QrParticleBurstInfo> bursts;
    for (const LiquidAutoSplashEvent &ev : events)
    {
        QrLiquidSplashInfo splash = {};
        splash.medium = ev.medium;
        std::memcpy(splash.origin.data, ev.position, sizeof(ev.position));
        std::memcpy(splash.normal.data, ev.normal, sizeof(ev.normal));
        std::memcpy(splash.velocity.data, ev.velocity, sizeof(ev.velocity));
        splash.cluster = 0u;
        splash.sizeScale = ev.sizeScale;
        splash.impactEnergy = ev.impactEnergy;
        splash.emissionScale = 1.0f;
        splash.flags = QR_LIQUID_SPLASH_DISABLE_WAVES_BIT;

        if (uniform != nullptr)
        {
            if (ev.medium == QR_PARTICLE_MEDIUM_WATER)
            {
                ResolveLinearMediumTintFromUniform(
                    uniform->waterColorAndDensity, splash.useCustomColor, splash.customColor);
            }
            else if (ev.medium == QR_PARTICLE_MEDIUM_SLIME)
            {
                ResolveLinearMediumTintFromUniform(
                    uniform->acidColorAndDensity, splash.useCustomColor, splash.customColor);
            }
        }

        bursts.clear();
        BuildLiquidSplashBurstsMeters(splash, worldUp, bursts);
        for (const QrParticleBurstInfo &b : bursts)
        {
            outSpawns.push_back({ b, 0u });
        }
    }
}

static void GatherMoverBubbleBursts(const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                                    const std::vector<LiquidWakeMoverBounds> &movers,
                                    UnderwaterBubbleEmitter &emitter,
                                    std::vector<QrParticleBurstInfo> &outBursts)
{
    outBursts.clear();
    if (sky.gpuParticles.dt <= 0.0f ||
        sky.gpuParticles.pMediumVolumes == nullptr ||
        sky.gpuParticles.mediumVolumeCount == 0u ||
        movers.empty())
    {
        return;
    }

    UnderwaterBubbleFrameContext bubbleCtx;
    bubbleCtx.dt = sky.gpuParticles.dt;
    bubbleCtx.simTime = sky.gpuParticles.time;
    std::memcpy(bubbleCtx.worldUp, sky.gpuParticles.worldUp, sizeof(bubbleCtx.worldUp));
    bubbleCtx.pMediumVolumes = sky.gpuParticles.pMediumVolumes;
    bubbleCtx.mediumVolumeCount = sky.gpuParticles.mediumVolumeCount;
    emitter.EmitFromSubmergedMovers(bubbleCtx, movers, outBursts);
}

static void BindParticleSimAuxBuffers(RhiSurfaceStainPass *stainPass,
                                      RhiLiquidWavePass *wavePass,
                                      RhiGpuParticlePass::SimInputs &sim)
{
    if (stainPass != nullptr && stainPass->IsCreated())
    {
        sim.pStainCountersBuffer = stainPass->GetCountersBuffer();
        sim.pStainEventBuffer = stainPass->GetGpuEventBuffer();
    }
    if (wavePass != nullptr && wavePass->IsCreated())
    {
        sim.pWaveImpulseCounterBuffer = wavePass->GetGpuImpulseCounterBuffer();
        sim.pWaveImpulseBuffer = wavePass->GetGpuImpulseBuffer();
    }
}

static void MergeParticleSpawnsForSim(const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                                      const std::vector<LiquidAutoSplashEvent> &autoSplashes,
                                      const std::vector<QrParticleBurstInfo> &moverBubbles,
                                      std::vector<RhiGpuParticlePass::SpawnSubmission> &scratch,
                                      RhiGpuParticlePass::SimInputs &sim)
{
    if ((autoSplashes.empty() && moverBubbles.empty()) || sim.dt <= 0.0f)
    {
        return;
    }

    scratch.clear();
    if (sky.gpuParticles.pSpawns != nullptr && sky.gpuParticles.spawnCount > 0u)
    {
        scratch.assign(
            sky.gpuParticles.pSpawns,
            sky.gpuParticles.pSpawns + sky.gpuParticles.spawnCount);
    }
    if (!autoSplashes.empty())
    {
        AppendAutoLiquidSplashSpawns(
            autoSplashes,
            sky.uniform != nullptr ? sky.uniform->GetData() : nullptr,
            sim.worldUp,
            scratch);
    }
    for (const QrParticleBurstInfo &b : moverBubbles)
    {
        scratch.push_back({ b, 0u });
    }
    sim.pSpawns = scratch.data();
    sim.spawnCount = static_cast<uint32_t>(scratch.size());
}

static void ResetMoverBubbleEmitterIfRewound(float simTime,
                                             float &prevSimTime,
                                             UnderwaterBubbleEmitter &emitter)
{
    if (simTime < prevSimTime)
    {
        emitter.Clear();
    }
    prevSimTime = simTime;
}

static void CopySimCameraPos(const NvrhiFrameSkeleton::SkyFrameInputs &sky, float outCameraPos[3])
{
    if (sky.uniform != nullptr)
    {
        std::memcpy(outCameraPos, sky.uniform->GetData()->cameraPosition, sizeof(float) * 3u);
    }
}

void NvrhiFrameSkeleton::RecordGpuParticleSimulation(nvrhi::ICommandList *commandList,
                                                     uint32_t frameIndex,
                                                     const SkyFrameInputs &sky,
                                                     bool tracedFrame)
{
    if (!tracedFrame || gpuParticlePass == nullptr || !gpuParticlePass->IsCreated() ||
        accelStructs == nullptr || worldUniformBuffer == nullptr)
    {
        return;
    }

    ResetMoverBubbleEmitterIfRewound(
        sky.gpuParticles.time, prevMoverBubbleSimTime, moverBubbleEmitter);

    autoSplashScratch.clear();
    if (liquidWavePass != nullptr && liquidWavePass->IsCreated())
    {
        liquidWavePass->ConsumeAutoSplashEvents(autoSplashScratch);
    }
    else if (sky.gpuParticles.dt > 0.0f && sky.gpuParticles.mediumVolumeCount > 0u)
    {
        accelStructs->CollectDynamicLiquidWakeMovers(frameIndex, wakeMoversScratch);
    }

    GatherMoverBubbleBursts(sky, wakeMoversScratch, moverBubbleEmitter, moverBubbleBurstsScratch);

    RhiGpuParticlePass::SimInputs sim = {};
    sim.frameIndex = frameIndex;
    sim.pUniformBuffer = worldUniformBuffer.Get();
    sim.pTopLevel = accelStructs->GetTopLevel(frameIndex);
    sim.vertexData = accelStructs->GetVertexDataBuffers(frameIndex);
    sim.pSpawns = sky.gpuParticles.pSpawns;
    sim.spawnCount = sky.gpuParticles.spawnCount;
    sim.pVolumes = sky.gpuParticles.pVolumes;
    sim.volumeCount = sky.gpuParticles.volumeCount;
    sim.pMediumVolumes = sky.gpuParticles.pMediumVolumes;
    sim.mediumVolumeCount = sky.gpuParticles.mediumVolumeCount;
    BindParticleSimAuxBuffers(surfaceStainPass, liquidWavePass, sim);
    sim.dt = sky.gpuParticles.dt;
    sim.time = sky.gpuParticles.time;
    sim.worldUp[0] = sky.gpuParticles.worldUp[0];
    sim.worldUp[1] = sky.gpuParticles.worldUp[1];
    sim.worldUp[2] = sky.gpuParticles.worldUp[2];
    MergeParticleSpawnsForSim(
        sky, autoSplashScratch, moverBubbleBurstsScratch, combinedParticleSpawnsScratch, sim);
    CopySimCameraPos(sky, sim.cameraPos);
    sim.enableCollision = sky.gpuParticles.enableCollision;
    gpuParticlePass->Simulate(commandList, sim);
}

void NvrhiFrameSkeleton::AssignPendingGpuParticlesToAccelStructs(const SkyFrameInputs &sky)
{
    if (accelStructs == nullptr)
    {
        return;
    }

    const bool hostWantsGlassParticles =
        (sky.uniform != nullptr && sky.uniform->GetData()->glassParticles != 0u);
    if (!sky.disableRayTracedGeometry && hostWantsGlassParticles &&
        gpuParticlePass != nullptr && gpuParticlePass->IsCreated())
    {
        const uint32_t prevAabbCount = gpuParticlePass->GetLastSimulatedAabbCount();
        nvrhi::IBuffer *pAabbBuffer = gpuParticlePass->GetAabbBuffer();
        if (prevAabbCount > 0u && pAabbBuffer != nullptr)
        {
            accelStructs->SetPendingGpuParticleAabbs(pAabbBuffer, prevAabbCount);
            return;
        }
    }

    accelStructs->SetPendingGpuParticleAabbs(nullptr, 0u);
}

void NvrhiFrameSkeleton::RecordGpuParticleAccelStructFinalization(nvrhi::ICommandList *commandList,
                                                                  uint32_t frameIndex,
                                                                  const SkyFrameInputs &sky,
                                                                  bool hostWantsGlassParticles)
{
    if (reflRefrPass != nullptr)
    {
        reflRefrPass->SetGpuParticlePool(
            (gpuParticlePass != nullptr && gpuParticlePass->IsCreated())
                ? gpuParticlePass->GetParticlePoolBuffer()
                : nullptr);
    }

    if (!CanFinalizeGpuParticleAccelStruct(
            commandList, sky, hostWantsGlassParticles, accelStructs, gpuParticlePass))
    {
        return;
    }

    const uint32_t aabbCount = gpuParticlePass->GetLastSimulatedAabbCount();
    nvrhi::IBuffer *pAabbBuffer = gpuParticlePass->GetAabbBuffer();
    if (aabbCount == 0u || pAabbBuffer == nullptr)
    {
        return;
    }

    // Fast path: steady-state frames already built gpuParticleBlas inside the single TLAS build.
    // Only fall back to the 2nd TLAS rebuild on cold frame 0 or when newly spawned particles grew
    // past the included count.
    bool appended = accelStructs->IsGpuParticleProxyActive(frameIndex) &&
                    aabbCount <= accelStructs->GetIncludedGpuParticleAabbCount(frameIndex);
    if (!appended)
    {
        appended = accelStructs->AppendAndRebuildGpuParticleAccelStruct(
            commandList, frameIndex, pAabbBuffer, aabbCount);
    }
    if (appended && sky.uniform != nullptr && worldUniformBuffer != nullptr)
    {
        sky.uniform->GetData()->glassParticles |= 2u;
        rhi::writeBuffer(commandList, worldUniformBuffer,
                         &sky.uniform->GetData()->glassParticles,
                         sizeof(uint32_t),
                         offsetof(ShGlobalUniform, glassParticles));
    }
}

void NvrhiFrameSkeleton::UploadUniformAndRecordPreprocess(nvrhi::ICommandList *commandList,
                                                          uint32_t frameIndex,
                                                          const SkyFrameInputs &sky,
                                                          bool tracedFrame,
                                                          bool resetHistory)
{
    if (sky.uniform == nullptr || worldUniformBuffer == nullptr)
    {
        return;
    }

    const bool hostWantsGlassParticles = sky.uniform->GetData()->glassParticles != 0u;
    PatchUniformBeforeUpload(sky.uniform->GetData(), accelStructs, rtDirectPass,
                             frameIndex, tracedFrame, resetHistory);
    rhi::writeBuffer(commandList, worldUniformBuffer, sky.uniform->GetData(), sizeof(ShGlobalUniform));
    RecordTracedPreprocessAndStains(commandList, frameIndex, sky, tracedFrame);
    if (tracedFrame)
    {
        RecordGpuParticleAccelStructFinalization(
            commandList, frameIndex, sky, hostWantsGlassParticles);
    }
}

namespace
{

struct GpuParticleOverlayBindings
{
    uint32_t frameIndex = 0u;
    RhiIdTech8GiPass *pGiPass = nullptr;
    RhiProceduralSkyPass *pSkyPass = nullptr;
    nvrhi::IBuffer *pUniform = nullptr;
    nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
    nvrhi::IBindingSet *pLightSet = nullptr;
    nvrhi::IBindingSet *pRayStatsSet = nullptr;
};

RhiGpuParticlePass::RenderInputs BuildGpuParticleOverlayInputs(
    const RhiRasterOverlayPass::CustomOverlayDrawContext &ctx,
    const GpuParticleOverlayBindings &b)
{
    RhiGpuParticlePass::RenderInputs ri = {};
    ri.frameIndex = b.frameIndex;
    ri.pFramebuffer = ctx.pFramebuffer;
    ri.pDepthTexture = ctx.pDepthTexture;
    ri.pDepthWorldTexture = ctx.pDepthWorldTexture;
    ri.pPreFinalTexture = ctx.pPreFinalTexture;
    ri.pPingLfShTexture = ctx.pPingLfShTexture;
    ri.pPingLfCocgTexture = ctx.pPingLfCocgTexture;
    ri.pPongHfTexture = ctx.pPongHfTexture;
    ri.pQ2GlassFilterTexture = ctx.pQ2GlassFilterTexture;
    ri.pGiDiffuseTexture = b.pGiPass != nullptr ? b.pGiPass->GetCurrentDiffuseTexture(b.frameIndex) : nullptr;
    ri.pSsdoTexture = b.pGiPass != nullptr ? b.pGiPass->GetCurrentSsdoTexture(b.frameIndex) : nullptr;
    const bool skyReady = b.pSkyPass != nullptr && b.pSkyPass->IsCreated();
    ri.pSkyCubemapTexture = skyReady ? b.pSkyPass->GetCubemapTexture() : nullptr;
    ri.pSkyCubemapSampler = skyReady ? b.pSkyPass->GetCubemapSampler() : nullptr;
    ri.pUniformBuffer = b.pUniform;
    ri.pTonemappingBuffer = ctx.pTonemappingBuffer;
    ri.pTopLevel = b.pTopLevel;
    ri.pLightSet = b.pLightSet;
    ri.pRayStatsSet = b.pRayStatsSet;
    ri.pViewProj = ctx.pDefaultViewProj;
    ri.width = ctx.width;
    ri.height = ctx.height;
    ri.color0Format = ctx.color0Format;
    ri.color1Format = ctx.color1Format;
    return ri;
}

} // namespace

void NvrhiFrameSkeleton::RecordLiquidWaveUpdate(nvrhi::ICommandList *commandList,
                                                  uint32_t frameIndex,
                                                  const SkyFrameInputs &sky,
                                                  bool tracedFrame)
{
    if (!tracedFrame || accelStructs == nullptr || liquidWavePass == nullptr || !liquidWavePass->IsCreated())
    {
        return;
    }

    const ASManager *asMgr = accelStructs->GetASManager();
    const LiquidWaveBuildResult *waveBuild = nullptr;
    if (asMgr != nullptr && asMgr->GetStaticCollector() != nullptr)
    {
        waveBuild = &asMgr->GetStaticCollector()->GetLiquidWaveBuildResult();
    }

    const uint32_t activeRing = accelStructs->HasLiquidWaveBlases()
                                    ? ((accelStructs->GetActiveLiquidWaveRing() + 1u) % 3u)
                                    : 0u;

    accelStructs->CollectDynamicLiquidWakeMovers(frameIndex, wakeMoversScratch);

    RhiLiquidWavePass::UpdateInputs liq = {};
    liq.frameIndex = frameIndex;
    liq.staticGeneration = accelStructs->GetStaticGeneration();
    liq.pWaveBuild = waveBuild;
    liq.pMovers = &wakeMoversScratch;
    liq.pCpuImpulses = sky.liquidWaves.pCpuImpulses;
    liq.cpuImpulseCount = sky.liquidWaves.cpuImpulseCount;
    std::memcpy(liq.sceneUp, sky.liquidWaves.sceneUp, sizeof(liq.sceneUp));
    std::memcpy(liq.cameraPos, sky.liquidWaves.cameraPos, sizeof(liq.cameraPos));
    liq.hasCameraPos = sky.liquidWaves.hasCameraPos;
    liq.dt = sky.liquidWaves.dt;
    liq.simTime = sky.liquidWaves.simTime;
    liq.pStaticVertexDataBuffer = accelStructs->GetStaticVertexDataBuffer();
    liq.activeRing = activeRing;
    liq.hasActiveGpuParticleImpulses =
        gpuParticlePass != nullptr && gpuParticlePass->IsCreated() &&
        (gpuParticlePass->GetActiveSlotLimit() > 0u || sky.gpuParticles.spawnCount > 0u);

    BeginInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_LIQUID_WAVES);
    liquidWavePass->Update(commandList, liq);

    if (liquidWavePass->DidUpdateLastFrame() && accelStructs->HasLiquidWaveBlases())
    {
        const uint32_t advancedRing = accelStructs->AdvanceLiquidWaveRing();
        accelStructs->RefitLiquidBlases(commandList, advancedRing);
    }
    EndInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_LIQUID_WAVES);

    const uint32_t activeAtlas = liquidWavePass->GetActiveAtlasIndex();
    if (rtPrimaryPass != nullptr)
    {
        rtPrimaryPass->SetLiquidWaveActiveAtlas(activeAtlas);
    }
    if (reflRefrPass != nullptr)
    {
        reflRefrPass->SetLiquidWaveActiveAtlas(activeAtlas);
    }
}

void NvrhiFrameSkeleton::RecordSurfaceStainUpdate(nvrhi::ICommandList *commandList,
                                                  uint32_t frameIndex,
                                                  const SkyFrameInputs &sky,
                                                  bool tracedFrame)
{
    if (!tracedFrame || surfaceStainPass == nullptr || !surfaceStainPass->IsCreated())
    {
        return;
    }

    RhiSurfaceStainPass::UpdateInputs upd = {};
    upd.frameIndex = frameIndex;
    upd.dt = sky.surfaceStains.dt;
    upd.hasGpuStainCandidates = (gpuParticlePass != nullptr && gpuParticlePass->IsCreated() &&
                                 gpuParticlePass->HasStainCapableParticles());
    upd.pCpuStains = sky.surfaceStains.pCpuStains;
    upd.cpuStainCount = sky.surfaceStains.cpuStainCount;
    surfaceStainPass->Update(commandList, upd);
    surfaceStainPass->UpdateWaterWetVolumes(commandList,
                                            sky.gpuParticles.pMediumVolumes,
                                            sky.gpuParticles.mediumVolumeCount,
                                            sky.gpuParticles.worldUp,
                                            sky.surfaceStains.mediumVolumesVersion);
    surfaceStainPass->UpdateTracedDecals(commandList,
                                         sky.surfaceStains.pTracedDecals,
                                         sky.surfaceStains.tracedDecalCount);
}

void NvrhiFrameSkeleton::RecordWaterCaustics(nvrhi::ICommandList *commandList,
                                             uint32_t frameIndex,
                                             const SkyFrameInputs &sky,
                                             const RhiRtPrimaryPass::VertexData &passVertexData)
{
    if (waterCausticsPass == nullptr || !waterCausticsPass->IsCreated())
    {
        return;
    }

    if (sky.disableRayTracedGeometry || accelStructs == nullptr || worldUniformBuffer == nullptr ||
        sky.framebuffers == nullptr || sky.width == 0u || sky.height == 0u)
    {
        waterCausticsPass->SkipFrame(commandList, frameIndex);
        return;
    }

    const ASManager *asMgr = accelStructs->GetASManager();
    const LiquidWaveBuildResult *waveBuild = nullptr;
    if (asMgr != nullptr && asMgr->GetStaticCollector() != nullptr)
    {
        waveBuild = &asMgr->GetStaticCollector()->GetLiquidWaveBuildResult();
    }

    float viewProj[16] = {};
    Matrix::Multiply(viewProj, sky.view, sky.projection);

    RhiWaterCausticsPass::RenderInputs inputs;
    inputs.topLevel = accelStructs->GetTopLevel(frameIndex);
    inputs.uniformBuffer = worldUniformBuffer.Get();
    inputs.vertexData = passVertexData;
    inputs.framebuffers = sky.framebuffers;
    inputs.pWaveBuild = waveBuild;
    inputs.staticGeneration = accelStructs->GetStaticGeneration();
    inputs.pLiquidWavePass = liquidWavePass;
    inputs.settings = sky.waterCaustics;
    inputs.viewProj = viewProj;
    inputs.width = sky.width;
    inputs.height = sky.height;

    BeginInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_WATER_CAUSTICS);
    waterCausticsPass->Render(commandList, frameIndex, inputs);
    EndInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_WATER_CAUSTICS);
}

void NvrhiFrameSkeleton::RecordWaterMurk(nvrhi::ICommandList *commandList,
                                         uint32_t frameIndex,
                                         const SkyFrameInputs &sky,
                                         const ShGlobalUniform *pUniform,
                                         bool resetHistory)
{
    if (waterMurkPass == nullptr || !waterMurkPass->IsCreated())
    {
        return;
    }

    if (sky.disableRayTracedGeometry || accelStructs == nullptr || worldUniformBuffer == nullptr ||
        sky.framebuffers == nullptr || sky.width == 0u || sky.height == 0u || pUniform == nullptr)
    {
        waterMurkPass->SkipFrame(commandList, frameIndex);
        return;
    }

    RhiWaterMurkPass::RenderInputs inputs;
    inputs.topLevel = accelStructs->GetTopLevel(frameIndex);
    inputs.uniformBuffer = worldUniformBuffer.Get();
    inputs.framebuffers = sky.framebuffers;
    inputs.uniform = pUniform;
    inputs.width = sky.width;
    inputs.height = sky.height;
    inputs.resetHistory = resetHistory;
    inputs.murkSoftness = sky.godRays.murkSoftness;
    const bool cameraSubmerged =
        pUniform->cameraMediaType == MEDIA_TYPE_WATER ||
        pUniform->cameraMediaType == MEDIA_TYPE_ACID;
    float viewProj[16] = {};
    Matrix::Multiply(viewProj, pUniform->view, pUniform->projection);
    inputs.hasLiquidGeometry =
        cameraSubmerged || (accelStructs == nullptr) ||
        accelStructs->HasVisibleLiquidInFrustum(viewProj);

    BeginInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_WATER_MURK);
    waterMurkPass->Render(commandList, frameIndex, inputs);
    EndInternalGpuPass(commandList, frameIndex, INTERNAL_GPU_PASS_WATER_MURK);
}

void NvrhiFrameSkeleton::RecordTracedPreprocessAndStains(nvrhi::ICommandList *commandList,
                                                         uint32_t frameIndex,
                                                         const SkyFrameInputs &sky,
                                                         bool tracedFrame)
{
    if (!tracedFrame || accelStructs == nullptr)
    {
        return;
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_SETUP_PREPROC);
    accelStructs->RecordVertexPreprocessing(commandList, frameIndex,
                                            worldUniformBuffer.Get(),
                                            sky.preprocessStatic);
    EndGpuPass(commandList, frameIndex, GPU_PASS_SETUP_PREPROC);
    if (surfaceStainPass != nullptr && surfaceStainPass->IsCreated())
    {
        surfaceStainPass->PrepareForFrame(commandList);
    }
    RecordGpuParticleSimulation(commandList, frameIndex, sky, true);
    RecordSurfaceStainUpdate(commandList, frameIndex, sky, true);
}

void NvrhiFrameSkeleton::RenderRasterSkyAndWorld(nvrhi::ICommandList *commandList,
                                                 uint32_t frameIndex,
                                                 const SkyFrameInputs &sky)
{
    if (skyPass != nullptr && sky.framebuffers != nullptr)
    {
        skyPass->SetSkyCamera(sky.view, sky.projection, sky.jitter, sky.skyViewerPos);
        skyPass->Render(commandList, sky.draws, sky.drawCount, sky.applyVertexColorGamma);
    }

    if (skyPass != nullptr && !skyPass->IsWorldCreated() && !worldCreationFailed)
    {
        PrepareWorld(frameIndex, sky);
    }

    if (skyPass != nullptr && skyPass->IsWorldCreated() &&
        sky.uniform != nullptr && sky.tonemapping != nullptr)
    {
        sky.tonemapping->SetAvgLuminance(frameIndex, 1.0f / 9.6f);
        skyPass->RenderWorld(commandList, sky.worldDraws, sky.worldDrawCount, sky.applyVertexColorGamma);
    }
}

void NvrhiFrameSkeleton::ConfigureGpuParticleOverlay(uint32_t frameIndex,
                                                     const SkyFrameInputs &sky,
                                                     bool enabled)
{
    if (rasterOverlayPass == nullptr)
    {
        return;
    }

    if (!enabled || sky.disableRasterization || gpuParticlePass == nullptr ||
        !gpuParticlePass->IsCreated() || accelStructs == nullptr ||
        worldUniformBuffer == nullptr || rtDirectPass == nullptr || rtPrimaryPass == nullptr)
    {
        rasterOverlayPass->SetCustomOverlayCallback({});
        return;
    }

    GpuParticleOverlayBindings bindings = {};
    bindings.frameIndex = frameIndex;
    bindings.pGiPass = idTech8GiPass;
    bindings.pSkyPass = proceduralSkyPass;
    bindings.pUniform = worldUniformBuffer.Get();
    bindings.pTopLevel = accelStructs->GetTopLevel(frameIndex);
    bindings.pLightSet =
        rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::GpuParticles).Get();
    bindings.pRayStatsSet = rtPrimaryPass->GetRayStatsSet(frameIndex).Get();
    RhiGpuParticlePass *pPass = gpuParticlePass;

    rasterOverlayPass->SetCustomOverlayCallback(
        [pPass, bindings](const RhiRasterOverlayPass::CustomOverlayDrawContext &ctx) {
            const RhiGpuParticlePass::RenderInputs ri = BuildGpuParticleOverlayInputs(ctx, bindings);
            pPass->Render(ctx.pCommandList, ri);
        });
}

bool NvrhiFrameSkeleton::HasActiveGpuParticles(const SkyFrameInputs &sky) const
{
    return !sky.disableRasterization &&
           gpuParticlePass != nullptr &&
           gpuParticlePass->IsCreated() &&
           (gpuParticlePass->GetActiveSlotLimit() > 0u || sky.gpuParticles.spawnCount > 0u);
}

nvrhi::ITexture *NvrhiFrameSkeleton::GetPrimaryOccluderDepth(uint32_t frameIndex) const
{
    return rtPrimaryPass != nullptr ? rtPrimaryPass->GetOccluderDepthTexture(frameIndex) : nullptr;
}

void NvrhiFrameSkeleton::RecordGodRaysReflectionsIfPending(nvrhi::ICommandList *pCommandList,
                                                           uint32_t frameIndex,
                                                           const SkyFrameInputs &sky,
                                                           const RhiRtGodRaysPass::Params &godRaysParams,
                                                           bool pending)
{
    if (!pending || godRaysPass == nullptr || !godRaysPass->IsCreated())
    {
        return;
    }
    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_REFLGODR);
    godRaysPass->SetOccluderDepthTexture(frameIndex, GetPrimaryOccluderDepth(frameIndex));
    godRaysPass->RenderReflections(pCommandList, frameIndex, sky.framebuffers, sky.width, sky.height,
                                   worldUniformBuffer.Get(), godRaysParams);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_REFLGODR);
}

void NvrhiFrameSkeleton::InvokeComposeRasterOverlay(nvrhi::ICommandList *pOverlayList, uint32_t frameIndex,
                                                    const SkyFrameInputs &sky, bool hasLegacySmoke)
{
    rasterOverlayPass->SetParticleTimer(
        gpuTimersReady ? gpuPassQueries[frameIndex][GPU_PASS_PARTICLES].Get() : nullptr);
    rasterOverlayPass->SetOccluderDepthTexture(frameIndex, GetPrimaryOccluderDepth(frameIndex));

    const RasterizedDataCollector::DrawInfo *worldDraws = sky.worldDraws;
    uint32_t worldDrawCount = sky.worldDrawCount;
    if (!hasLegacySmoke && sky.worldDraws != nullptr && sky.worldDrawCount > 0u)
    {
        filteredWorldDrawsScratch.clear();
        filteredWorldDrawsScratch.reserve(sky.worldDrawCount);
        for (uint32_t i = 0; i < sky.worldDrawCount; ++i)
        {
            const RasterizedDataCollector::DrawInfo &draw = sky.worldDraws[i];
            if ((draw.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0)
            {
                continue;
            }
            filteredWorldDrawsScratch.push_back(draw);
        }
        worldDraws = filteredWorldDrawsScratch.empty() ? nullptr : filteredWorldDrawsScratch.data();
        worldDrawCount = static_cast<uint32_t>(filteredWorldDrawsScratch.size());
    }

    rasterOverlayPass->Render(
        pOverlayList, frameIndex, sky.framebuffers,
        sky.width, sky.height, sky.jitter,
        worldUniformBuffer.Get(),
        worldDraws, worldDrawCount,
        sky.view, sky.projection, sky.applyVertexColorGamma,
        hasLegacySmoke ? sky.smokeDraws : nullptr,
        hasLegacySmoke ? sky.smokeDrawCount : 0u,
        sky.particleDraws, sky.particleDrawCount,
        sky.particlePointDraws, sky.particlePointDrawCount,
        accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr,
        rtDirectPass != nullptr
            ? rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::RasterOverlay).Get()
            : nullptr,
        rtPrimaryPass != nullptr ? rtPrimaryPass->GetRayStatsSet(frameIndex).Get() : nullptr);

    if (gpuTimersReady)
    {
        gpuPassMasks[frameIndex] |= 1u << GPU_PASS_PARTICLES;
    }
}

static void ResetPostEffectLastOutput(RhiPostEffectPass *postEffectPass, uint32_t frameIndex)
{
    if (postEffectPass != nullptr)
    {
        postEffectPass->ResetLastOutput(frameIndex);
    }
}

static nvrhi::ITexture *ResolvePostOrComposeTexture(const RhiPostEffectPass *postEffectPass,
                                                    const RhiRtComposePass *rtComposePass,
                                                    uint32_t frameIndex)
{
    nvrhi::ITexture *const postOutput =
        postEffectPass != nullptr ? postEffectPass->GetLastOutputTexture(frameIndex) : nullptr;
    if (postOutput != nullptr)
    {
        return postOutput;
    }
    return rtComposePass != nullptr ? rtComposePass->GetUpscaledTexture(frameIndex) : nullptr;
}

bool NvrhiFrameSkeleton::EnsureWorldTonemappingBuffers(const SkyFrameInputs &sky)
{
    if (sky.tonemapping == nullptr)
    {
        return false;
    }
    if (worldTonemappingBuffers[0] != nullptr)
    {
        return true;
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        nvrhi::BufferDesc tonemappingDesc;
        tonemappingDesc.byteSize = sky.tonemapping->GetElementSize();
        tonemappingDesc.structStride = sky.tonemapping->GetElementSize();
        tonemappingDesc.initialState = nvrhi::ResourceStates::ShaderResource;
        tonemappingDesc.keepInitialState = true;
        tonemappingDesc.debugName = "RHI world tonemapping wrap " + std::to_string(i);

        worldTonemappingBuffers[i] = device->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
                sky.tonemapping->GetBuffer(i)))),
            tonemappingDesc);
    }

    return worldTonemappingBuffers[0] != nullptr;
}

namespace
{
bool EnsureNativeBufferWrap(nvrhi::IDevice *device,
                            rhi::RhiFrameContext *frameContext,
                            uint64_t nativeHandle,
                            const nvrhi::BufferDesc &desc,
                            nvrhi::BufferHandle &wrap,
                            uint64_t &trackedHandle)
{
    if (wrap != nullptr && trackedHandle == nativeHandle)
    {
        return false;
    }
    if (wrap != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(wrap);
    }
    wrap = device->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer, nvrhi::Object(nativeHandle), desc);
    trackedHandle = wrap != nullptr ? nativeHandle : 0;
    return true;
}
} // namespace

bool NvrhiFrameSkeleton::EnsureDecalBuffers(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            const SkyFrameInputs &sky,
                                            bool recordCopy)
{
    if (decalPass == nullptr || !decalPass->IsCreated() || sky.decalCount == 0 ||
        sky.decalStaging == 0 || sky.decalDevice == 0 || sky.decalBufferSize == 0)
    {
        return false;
    }

    nvrhi::BufferDesc stagingDesc;
    stagingDesc.byteSize = sky.decalBufferSize;
    stagingDesc.initialState = nvrhi::ResourceStates::CopySource;
    stagingDesc.keepInitialState = true;
    stagingDesc.debugName = "RHI decal staging (copy source)";
    EnsureNativeBufferWrap(device, frameContext, sky.decalStaging, stagingDesc,
                           decalStagingWraps[frameIndex], decalStagingHandles[frameIndex]);

    nvrhi::BufferDesc deviceDesc;
    deviceDesc.byteSize = sky.decalBufferSize;
    deviceDesc.structStride = sizeof(ShDecalInstance);
    deviceDesc.canHaveUAVs = true;
    deviceDesc.initialState = nvrhi::ResourceStates::CopyDest;
    deviceDesc.keepInitialState = true;
    deviceDesc.debugName = "RHI decal instances (set 3)";
    if (EnsureNativeBufferWrap(device, frameContext, sky.decalDevice, deviceDesc,
                               decalDeviceWrap, decalDeviceHandle))
    {
        decalPass->SetInstanceBuffer(decalDeviceWrap.Get());
    }

    if (recordCopy && pCommandList != nullptr &&
        decalStagingWraps[frameIndex] != nullptr && decalDeviceWrap != nullptr &&
        sky.decalCopySize > 0)
    {
        pCommandList->copyBuffer(decalDeviceWrap.Get(), 0,
                                 decalStagingWraps[frameIndex].Get(), 0, sky.decalCopySize);
    }

    return decalStagingWraps[frameIndex] != nullptr && decalDeviceWrap != nullptr;
}

void NvrhiFrameSkeleton::RecordDecalPass(nvrhi::ICommandList *pCommandList,
                                         uint32_t frameIndex,
                                         const SkyFrameInputs &sky)
{
    if (!EnsureDecalBuffers(pCommandList, frameIndex, sky, true))
    {
        return;
    }

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_DECALS);
    decalPass->Render(pCommandList, frameIndex, sky.framebuffers, sky.width, sky.height,
                      worldUniformBuffer.Get(), sky.decalCount);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_DECALS);
}

bool NvrhiFrameSkeleton::EnsurePortalBuffers(nvrhi::ICommandList *pCommandList,
                                             uint32_t frameIndex,
                                             const SkyFrameInputs &sky,
                                             bool recordCopy)
{
    if (reflRefrPass == nullptr || !reflRefrPass->IsCreated() ||
        sky.portalStaging == 0 || sky.portalDevice == 0 || sky.portalSize == 0)
    {
        return false;
    }

    nvrhi::BufferDesc stagingDesc;
    stagingDesc.byteSize = sky.portalSize;
    stagingDesc.initialState = nvrhi::ResourceStates::CopySource;
    stagingDesc.keepInitialState = true;
    stagingDesc.debugName = "RHI portal staging (copy source)";
    EnsureNativeBufferWrap(device, frameContext, sky.portalStaging, stagingDesc,
                           portalStagingWraps[frameIndex], portalStagingHandles[frameIndex]);

    nvrhi::BufferDesc deviceDesc;
    deviceDesc.byteSize = sky.portalSize;
    deviceDesc.isConstantBuffer = true;
    deviceDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    deviceDesc.keepInitialState = true;
    deviceDesc.debugName = "RHI portal device-local (set 9)";
    if (EnsureNativeBufferWrap(device, frameContext, sky.portalDevice, deviceDesc,
                               portalDeviceWrap, portalDeviceHandle))
    {
        reflRefrPass->SetPortalBuffer(portalDeviceWrap.Get());
    }

    if (recordCopy && pCommandList != nullptr &&
        portalStagingWraps[frameIndex] != nullptr && portalDeviceWrap != nullptr)
    {
        pCommandList->copyBuffer(portalDeviceWrap.Get(), 0,
                                 portalStagingWraps[frameIndex].Get(), 0, sky.portalSize);
    }

    return true;
}

void NvrhiFrameSkeleton::RecordReflRefrPass(nvrhi::ICommandList *pCommandList,
                                            uint32_t frameIndex,
                                            const SkyFrameInputs &sky,
                                            const ShGlobalUniform *pUniform,
                                            const RhiRtPrimaryPass::VertexData &passVertexData)
{
    if (reflRefrPass == nullptr || !reflRefrPass->IsCreated())
    {
        return;
    }

    if (pUniform == nullptr || pUniform->reflectRefractMaxDepth <= 0)
    {
        EnsurePortalBuffers(pCommandList, frameIndex, sky, true);
        return;
    }

    // Skip dispatching RtQ2ReflectRefract when no reflective/refractive/portal/glass/water/acid
    // geometry exists in this frame's TLAS; clear Q2_PARTICLE_LAYER once per idle streak.
    const bool hasReflRefr = accelStructs == nullptr || accelStructs->HasReflRefrGeometry(frameIndex);
    if (!hasReflRefr)
    {
        reflRefrPass->ClearParticleLayerIfNeeded(
            pCommandList, frameIndex, sky.framebuffers, sky.width, sky.height);
        return;
    }

    EnsurePortalBuffers(pCommandList, frameIndex, sky, true);

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_REFLREFR);
    const nvrhi::BindingSetHandle lightSet =
        rtDirectPass != nullptr
            ? rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::ReflRefr)
            : nullptr;

    EnsureWorldTonemappingBuffers(sky);

    reflRefrPass->SetParticlesAndSmokeActive((pUniform->glassParticles != 0u) ||
                                             (sky.volumetricSmokePuffCount > 0u));
    reflRefrPass->SetSceneFeatureFlags(
        accelStructs == nullptr || accelStructs->HasWaterOrAcidGeometry(frameIndex),
        accelStructs == nullptr || accelStructs->HasGlassGeometry(frameIndex),
        accelStructs == nullptr || accelStructs->HasPortalGeometry(frameIndex));

    reflRefrPass->Render(pCommandList, frameIndex,
                         accelStructs != nullptr
                             ? accelStructs->GetParticleProxyBuffer(frameIndex)
                             : nullptr,
                         worldTonemappingBuffers[frameIndex].Get(),
                         lightSet,
                         accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr,
                         worldUniformBuffer.Get(), passVertexData, sky.framebuffers,
                         sky.width, sky.height);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_REFLREFR);
}

void NvrhiFrameSkeleton::ConfigureRasterOverlayBuffers(const SkyFrameInputs &sky)
{
    if (rasterOverlayPass == nullptr || !rasterOverlayPass->IsCreated() ||
        sky.tonemapping == nullptr || sky.disableRasterization ||
        sky.swapchainVertexStaging == 0 || sky.swapchainIndexStaging == 0)
    {
        return;
    }

    EnsureWorldTonemappingBuffers(sky);

    nvrhi::IBuffer *tonemappingBuffers[MAX_FRAMES_IN_FLIGHT];
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        tonemappingBuffers[i] = worldTonemappingBuffers[i].Get();
    }
    rasterOverlayPass->SetTonemappingBuffers(tonemappingBuffers);

    if (rasterVertexDeviceWrap != nullptr && rasterIndexDeviceWrap != nullptr)
    {
        rasterOverlayPass->SetGeometryBuffers(rasterVertexDeviceWrap, rasterIndexDeviceWrap);
    }

    if (rasterParticlePointDeviceWrap != nullptr)
    {
        rasterOverlayPass->SetParticlePointBuffer(rasterParticlePointDeviceWrap);
    }
}

namespace
{
bool AreLightShaftsReadyForParallel(const RhiLightShaftVolumePass *lightShaftVolumePass,
                                    const RhiRtGodRaysPass *godRaysPass,
                                    uint32_t frameIndex,
                                    const NvrhiFrameSkeleton::SkyFrameInputs &sky,
                                    const ShGlobalUniform *rawUniform,
                                    bool smokeActive)
{
    if (lightShaftVolumePass == nullptr || !lightShaftVolumePass->IsCreated())
    {
        return true;
    }

    const GodRaysFrameModes modes =
        EvaluateGodRaysFrameModes(sky.godRays, rawUniform, smokeActive ? sky.volumetricSmokePuffCount : 0u);
    const bool wetVolumeWanted =
        godRaysPass != nullptr && godRaysPass->IsCreated() &&
        (sky.godRays.hasAabb || modes.froxelSmokeActive || modes.submergedMurkActive) &&
        (modes.lightShaftsActive || modes.froxelSmokeActive || modes.submergedMurkActive);
    if (wetVolumeWanted)
    {
        const uint32_t baseQuality = std::max(1u, std::min(sky.godRays.lightShaftSamples, 3u)) - 1u;
        const uint32_t quality = modes.submergedMurkActive
            ? 2u
            : (smokeActive ? std::max(baseQuality, 1u) : baseQuality);
        const uint32_t (&dims)[3] = kLightShaftVolumeSizes[quality];
        return lightShaftVolumePass->IsReadyForParallel(
            frameIndex, dims[0], dims[1], dims[2], sky.width, sky.height);
    }

    return rawUniform->transparencyFroxelParams[0] == 0u ||
           lightShaftVolumePass->IsDryReadyForParallel();
}
} // namespace

bool NvrhiFrameSkeleton::AreDecalAndSmokeReadyForParallel(uint32_t frameIndex,
                                                         const SkyFrameInputs &sky,
                                                         bool smokeActive) const
{
    if (sky.decalCount > 0u && decalPass != nullptr && decalPass->IsCreated() &&
        !decalPass->IsReadyForParallel(frameIndex, sky.width, sky.height))
    {
        return false;
    }

    return !(smokeActive && !volumetricSmokePass->IsReadyForParallel(frameIndex));
}

bool NvrhiFrameSkeleton::AreSkyPassesReadyForParallel(const SkyFrameInputs &sky,
                                                      const ShGlobalUniform *rawUniform) const
{
    if (rawUniform->skyType == SKY_TYPE_PROCEDURAL &&
        !AreProceduralAndCloudPassesReady(proceduralSkyPass, cloudsPass, sky))
    {
        return false;
    }

    if (!IsLiquidWavePassReady(liquidWavePass, accelStructs))
    {
        return false;
    }

    return !(!sky.disableRasterization && rawUniform->skyType == SKY_TYPE_RASTERIZED_GEOMETRY &&
             sky.drawCount > 0u && rasterSkyPass != nullptr && rasterSkyPass->IsCreated() &&
             !rasterSkyPass->IsReadyForParallel(sky.draws, sky.drawCount, sky.applyVertexColorGamma));
}

bool NvrhiFrameSkeleton::AreGodRaysOptionalPassesReadyForParallel(uint32_t frameIndex,
                                                                  const SkyFrameInputs &sky,
                                                                  const ShGlobalUniform *rawUniform,
                                                                  bool smokeActive) const
{
    const uint32_t smokePuffs = smokeActive ? sky.volumetricSmokePuffCount : 0u;
    const GodRaysFrameModes godRaysModes =
        EvaluateGodRaysFrameModes(sky.godRays, rawUniform, smokePuffs);
    if (godRaysPass != nullptr && godRaysPass->IsCreated() &&
        IsGodRaysPassActiveForParallel(godRaysModes, sky.godRays, rawUniform, smokePuffs) &&
        !godRaysPass->IsReadyForParallel(frameIndex, sky.width, sky.height,
                                         GetPrimaryOccluderDepth(frameIndex)))
    {
        return false;
    }

    if (!AreLightShaftsReadyForParallel(
            lightShaftVolumePass, godRaysPass, frameIndex, sky, rawUniform, smokeActive))
    {
        return false;
    }

    return IsShadowMapReadyForParallel(sky.godRays, shadowMapPass);
}

bool NvrhiFrameSkeleton::AreOptionalPassesReadyForParallel(uint32_t frameIndex,
                                                           const SkyFrameInputs &sky,
                                                           const ShGlobalUniform *rawUniform) const
{
    const bool smokeActive = UseVolumetricSmoke(sky) &&
                             sky.volumetricSmokePuffs != nullptr &&
                             sky.volumetricSmokePuffCount > 0u;
    return AreDecalAndSmokeReadyForParallel(frameIndex, sky, smokeActive) &&
           AreSkyPassesReadyForParallel(sky, rawUniform) &&
           AreGodRaysOptionalPassesReadyForParallel(frameIndex, sky, rawUniform, smokeActive);
}

bool NvrhiFrameSkeleton::AreCoreParallelDependenciesReady(const SkyFrameInputs &sky) const
{
    return commandRecorder.IsEnabled() && frameContext != nullptr &&
           accelStructs != nullptr && accelStructs->IsStaticBuiltAndGenerationCurrent() &&
           rtPrimaryPass != nullptr && rtDirectPass != nullptr &&
           rtIndirectPass != nullptr && rtComposePass != nullptr &&
           sky.framebuffers != nullptr && sky.uniform != nullptr &&
           worldUniformBuffer != nullptr;
}

bool NvrhiFrameSkeleton::CanRecordTracedFrameParallel(uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      bool tracedFrame,
                                                      bool resetHistory,
                                                      bool resetWorldCaches) const
{
    if (!tracedFrame || frameMode != FrameMode::Traced || sky.renderUiOnly ||
        sky.gpuFrameCallback || resetHistory || resetWorldCaches ||
        parallelWarmFramesRemaining > 0u || HasPendingScreenshot() ||
        !AreCoreParallelDependenciesReady(sky) || !AreParallelAuxListsReady(frameIndex))
    {
        return false;
    }

    const ShGlobalUniform *rawUniform = sky.uniform->GetData();
    if (rawUniform == nullptr)
    {
        return false;
    }

    return AreOptionalPassesReadyForParallel(frameIndex, sky, rawUniform);
}

void NvrhiFrameSkeleton::EnsureParallelSharedWraps(uint32_t frameIndex, const SkyFrameInputs &sky)
{
    EnsureWorldTonemappingBuffers(sky);
    EnsureDecalBuffers(nullptr, frameIndex, sky, false);
    EnsurePortalBuffers(nullptr, frameIndex, sky, false);
}

bool NvrhiFrameSkeleton::AcquireParallelSetupCommandLists(uint32_t frameIndex,
                                                        const ShGlobalUniform *rawUniform,
                                                        ParallelFrameState &state,
                                                        nvrhi::ICommandList *(&outLists)[5]) const
{
    outLists[0] = frameContext->GetAuxGraphicsCommandList(frameIndex, 0u);
    outLists[1] = frameContext->GetAuxGraphicsCommandList(frameIndex, 1u);
    outLists[2] = frameContext->GetAuxGraphicsCommandList(frameIndex, 2u);
    outLists[3] = frameContext->GetAuxGraphicsCommandList(frameIndex, 3u);
    state.proceduralSkyInWave1 =
        proceduralSkyPass != nullptr && proceduralSkyPass->IsCreated() &&
        rawUniform != nullptr && rawUniform->skyType == SKY_TYPE_PROCEDURAL;
    outLists[4] =
        state.proceduralSkyInWave1 ? frameContext->GetAuxGraphicsCommandList(frameIndex, 4u) : nullptr;
    return outLists[0] != nullptr && outLists[1] != nullptr &&
           outLists[2] != nullptr && outLists[3] != nullptr &&
           (!state.proceduralSkyInWave1 || outLists[4] != nullptr);
}

void NvrhiFrameSkeleton::RecordParallelSetupPrefix(nvrhi::ICommandList *cmdPrefix,
                                                   uint32_t frameIndex,
                                                   const SkyFrameInputs &sky,
                                                   bool &gpuFrameTimerStarted,
                                                   nvrhi::ITimerQuery *&outFrameQuery)
{
    cmdPrefix->open();
    if (gpuTimersReady)
    {
        outFrameQuery = gpuFrameQueries[frameIndex].Get();
        cmdPrefix->beginTimerQuery(outFrameQuery);
        gpuFrameTimerStarted = true;
    }
    BeginGpuPass(cmdPrefix, frameIndex, GPU_PASS_SETUP);
    textureTable->TrackPendingTextures(cmdPrefix);

    if (PrepareAndCopyRasterGeometry(cmdPrefix, frameIndex, sky))
    {
        if (skyPass != nullptr)
        {
            skyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(), rasterIndexDeviceWrap.Get());
        }
        if (rasterSkyPass != nullptr)
        {
            rasterSkyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(), rasterIndexDeviceWrap.Get());
        }
    }

    if (skyPass != nullptr && sky.framebuffers != nullptr)
    {
        skyPass->Prepare(cmdPrefix, frameIndex, *sky.framebuffers, sky.width, sky.height);
    }

    EnsureParallelSharedWraps(frameIndex, sky);
}

namespace
{

constexpr uint32_t kMaxDynamicBlasWaveShards = 4u;
constexpr uint32_t kDynamicBlasShardAuxBase = 15u;

struct DynamicShardTaskCtx
{
    rhi::RhiAccelStructs *accelStructs = nullptr;
    nvrhi::ICommandList *cmd = nullptr;
    const rhi::RhiAccelStructs::PreparedDynamicBatch *batch = nullptr;
    const rhi::RhiAccelStructs::TopLevelDynamicInputs *dynInputs = nullptr;
    uint32_t begin = 0u;
    uint32_t end = 0u;
    bool includeProxies = false;
};

struct DynamicShardSetupArgs
{
    uint32_t frameIndex = 0u;
    rhi::RhiFrameContext *frameContext = nullptr;
    nvrhi::ICommandList *cmdDynamic = nullptr;
    rhi::RhiAccelStructs *accelStructs = nullptr;
    const rhi::RhiAccelStructs::PreparedDynamicBatch *batch = nullptr;
    const rhi::RhiAccelStructs::TopLevelDynamicInputs *dynInputs = nullptr;
};

struct Wave1PendingBatch
{
    nvrhi::ICommandList *cmdStatic = nullptr;
    const DynamicShardTaskCtx *dynShards = nullptr;
    uint32_t dynShardCount = 0u;
    nvrhi::ICommandList *cmdLiquid = nullptr;
    nvrhi::ICommandList *cmdProcSky = nullptr;
};

rhi::RhiAccelStructs::TopLevelDynamicInputs BuildWave1DynamicInputs(
    uint32_t frameIndex,
    const NvrhiFrameSkeleton::SkyFrameInputs &sky,
    bool smokePuffsActive)
{
    rhi::RhiAccelStructs::TopLevelDynamicInputs dynInputs = {};
    dynInputs.frameIndex = frameIndex;
    dynInputs.rayCullMaskWorld = sky.rayCullMaskWorld;
    dynInputs.allowGeometryWithSkyFlag = sky.allowGeometryWithSkyFlag;
    dynInputs.disableRayTracedGeometry = sky.disableRayTracedGeometry;
    dynInputs.disableDynCollector = false;
    dynInputs.pParticleProxies = sky.particleProxies;
    dynInputs.particleProxyCount = sky.particleProxyCount;
    dynInputs.pSmokePuffs = smokePuffsActive ? sky.volumetricSmokePuffs : nullptr;
    dynInputs.smokePuffCount = smokePuffsActive ? sky.volumetricSmokePuffCount : 0u;
    return dynInputs;
}

void RunDynamicShardTask(void *userData)
{
    const auto *ctx = static_cast<const DynamicShardTaskCtx *>(userData);
    if (ctx == nullptr || ctx->cmd == nullptr || ctx->accelStructs == nullptr)
    {
        return;
    }
    ctx->cmd->open();
    if (ctx->includeProxies && ctx->dynInputs != nullptr)
    {
        ctx->accelStructs->RecordDynamicTopLevelProxies(ctx->cmd, *ctx->dynInputs);
    }
    if (ctx->batch != nullptr && ctx->end > ctx->begin)
    {
        ctx->accelStructs->RecordDynamicBlasShard(ctx->cmd, *ctx->batch, ctx->begin, ctx->end);
    }
    ctx->cmd->close();
}

uint32_t ResolveDynamicShardCount(const rhi::RhiAccelStructs::PreparedDynamicBatch &batch,
                                  uint32_t maxShards)
{
    if (batch.count <= 1u)
    {
        return 1u;
    }
    return std::min(batch.count, maxShards);
}

uint32_t SetupDynamicShardContexts(
    const DynamicShardSetupArgs &args,
    std::array<DynamicShardTaskCtx, kMaxDynamicBlasWaveShards> &outCtxs)
{
    uint32_t shardCount = ResolveDynamicShardCount(*args.batch, kMaxDynamicBlasWaveShards);
    std::array<nvrhi::ICommandList *, kMaxDynamicBlasWaveShards> shardLists = {};
    shardLists[0] = args.cmdDynamic;
    for (uint32_t s = 1u; s < shardCount; ++s)
    {
        shardLists[s] = args.frameContext->GetAuxGraphicsCommandList(
            args.frameIndex, kDynamicBlasShardAuxBase + (s - 1u));
        if (shardLists[s] == nullptr)
        {
            shardCount = 1u;
            break;
        }
    }

    const uint32_t count = args.batch->count;
    const uint32_t base = count / shardCount;
    const uint32_t rem = count % shardCount;
    uint32_t cursor = 0u;
    for (uint32_t s = 0u; s < shardCount; ++s)
    {
        const uint32_t span = base + (s < rem ? 1u : 0u);
        outCtxs[s] = {
            args.accelStructs, shardLists[s], args.batch, args.dynInputs,
            cursor, cursor + span, s == 0u
        };
        cursor += span;
    }
    return shardCount;
}

void AppendWave1PendingLists(nvrhi::ICommandList **pendingLists,
                             uint32_t &pendingCount,
                             uint32_t capacity,
                             const Wave1PendingBatch &batch)
{
    if (pendingCount < capacity)
    {
        pendingLists[pendingCount++] = batch.cmdStatic;
    }
    for (uint32_t s = 0u; s < batch.dynShardCount && pendingCount < capacity; ++s)
    {
        pendingLists[pendingCount++] = batch.dynShards[s].cmd;
    }
    if (pendingCount < capacity)
    {
        pendingLists[pendingCount++] = batch.cmdLiquid;
    }
    if (batch.cmdProcSky != nullptr && pendingCount < capacity)
    {
        pendingLists[pendingCount++] = batch.cmdProcSky;
    }
}

} // namespace

bool NvrhiFrameSkeleton::RecordParallelSetupWave(uint32_t frameIndex,
                                                 const SkyFrameInputs &sky,
                                                 ParallelFrameState &state,
                                                 bool &gpuFrameTimerStarted,
                                                 nvrhi::ITimerQuery *&outFrameQuery)
{
    const ShGlobalUniform *rawUniform = sky.uniform != nullptr ? sky.uniform->GetData() : nullptr;
    nvrhi::ICommandList *waveLists[5] = {};
    if (!AcquireParallelSetupCommandLists(frameIndex, rawUniform, state, waveLists))
    {
        return false;
    }

    nvrhi::ICommandList *cmdPrefix = waveLists[0];
    nvrhi::ICommandList *cmdStatic = waveLists[1];
    nvrhi::ICommandList *cmdDynamic = waveLists[2];
    nvrhi::ICommandList *cmdLiquid = waveLists[3];
    nvrhi::ICommandList *cmdProcSky = waveLists[4];

    state.smokePuffsActive = UseVolumetricSmoke(sky) &&
                             sky.volumetricSmokePuffs != nullptr &&
                             sky.volumetricSmokePuffCount > 0u;
    const rhi::RhiAccelStructs::TopLevelDynamicInputs dynInputs =
        BuildWave1DynamicInputs(frameIndex, sky, state.smokePuffsActive);

    RecordParallelSetupPrefix(cmdPrefix, frameIndex, sky, gpuFrameTimerStarted, outFrameQuery);
    rhi::RhiAccelStructs::PreparedDynamicBatch dynBatch;
    if (!accelStructs->PrepareDynamicBlasParallel(cmdPrefix, dynInputs, &commandRecorder, dynBatch))
    {
        dynBatch = {};
    }
    cmdPrefix->close();
    state.pendingLists[state.pendingCount++] = cmdPrefix;

    std::array<DynamicShardTaskCtx, kMaxDynamicBlasWaveShards> shardCtxs = {};
    const DynamicShardSetupArgs shardArgs{
        frameIndex, frameContext, cmdDynamic, accelStructs, &dynBatch, &dynInputs
    };
    const uint32_t dynShardCount = SetupDynamicShardContexts(shardArgs, shardCtxs);

    auto taskStatic = [&]()
    {
        cmdStatic->open();
        BeginGpuPass(cmdStatic, frameIndex, GPU_PASS_SETUP_BLAS);
        accelStructs->BuildStatic(cmdStatic, frameIndex);
        EndGpuPass(cmdStatic, frameIndex, GPU_PASS_SETUP_BLAS);
        cmdStatic->close();
    };
    auto taskLiquid = [&]()
    {
        cmdLiquid->open();
        RecordLiquidWaveUpdate(cmdLiquid, frameIndex, sky, true);
        cmdLiquid->close();
    };
    auto taskProcSky = [&]()
    {
        cmdProcSky->open();
        RecordProceduralSkyPasses(cmdProcSky, frameIndex, rawUniform, sky);
        cmdProcSky->close();
    };

    std::array<rhi::RhiCommandRecorder::Task, 7> wave1Tasks = {};
    uint32_t taskCount = 0u;
    wave1Tasks[taskCount++] = rhi::RhiCommandRecorder::MakeTask(taskStatic);
    for (uint32_t s = 0u; s < dynShardCount; ++s)
    {
        wave1Tasks[taskCount++] = { RunDynamicShardTask, &shardCtxs[s] };
    }
    wave1Tasks[taskCount++] = rhi::RhiCommandRecorder::MakeTask(taskLiquid);
    if (state.proceduralSkyInWave1)
    {
        wave1Tasks[taskCount++] = rhi::RhiCommandRecorder::MakeTask(taskProcSky);
    }
    commandRecorder.Dispatch(wave1Tasks.data(), taskCount);

    const Wave1PendingBatch batch{ cmdStatic, shardCtxs.data(), dynShardCount, cmdLiquid, cmdProcSky };
    AppendWave1PendingLists(state.pendingLists.data(), state.pendingCount,
                            static_cast<uint32_t>(state.pendingLists.size()), batch);
    return true;
}

void NvrhiFrameSkeleton::PrepareParallelGiAndShadowState(nvrhi::ICommandList *cmdBridge,
                                                           uint32_t frameIndex,
                                                           const SkyFrameInputs &sky,
                                                           ParallelFrameState &state)
{
    rtPrimaryPass->PrepareRayStatsSet(frameIndex);
    rtPrimaryPass->PrepareAsyncRayStatsSet(frameIndex);

    rtComposePass->PrepareTargetsForFrame({
        cmdBridge,
        frameIndex,
        sky.framebuffers,
        sky.width,
        sky.height,
        sky.upscaledWidth,
        sky.upscaledHeight,
        worldUniformBuffer.Get(),
    });

    if (idTech8GiPass != nullptr && idTech8GiPass->IsCreated() && state.pUniform != nullptr)
    {
        const bool fgOn = state.pUniform->finalGatherParams[0] != 0u;
        const bool ssdoOn = state.pUniform->ssdoParams[0] > 0.5f;
        if (fgOn || ssdoOn)
        {
            RhiIdTech8GiPass::RenderInputs giInputs;
            giInputs.topLevel = accelStructs->GetTopLevel(frameIndex);
            giInputs.uniformBuffer = worldUniformBuffer.Get();
            giInputs.vertexData = state.passVertexData;
            giInputs.framebuffers = sky.framebuffers;
            giInputs.width = sky.width;
            giInputs.height = sky.height;
            giInputs.finalGatherEnabled = fgOn;
            giInputs.finalGatherQuality = state.pUniform->finalGatherParams[1];
            giInputs.ssdoEnabled = ssdoOn;
            idTech8GiPass->BeginParallelFrame(cmdBridge, frameIndex, giInputs);
        }
    }

    if (rtIndirectPass != nullptr)
    {
        rtIndirectPass->PrepareCubemapSets(cmdBridge);
        rtIndirectPass->EnsureBlueNoiseSet(cmdBridge);
    }

    state.shadowOverride.usePrecomputed = true;
    const uint32_t activeSmokeCount = state.smokePuffsActive ? sky.volumetricSmokePuffCount : 0u;
    const GodRaysFrameModes godRaysModes =
        EvaluateGodRaysFrameModes(sky.godRays, state.pUniform, activeSmokeCount);
    state.shadowOverride.shadowRendered =
        ShouldRenderGodRaysShadow(sky.godRays, godRaysModes.sunShadowMapNeeded) &&
        WillRenderGodRaysShadow(frameIndex, sky.godRays);
    if (state.shadowOverride.shadowRendered && shadowMapPass != nullptr && shadowMapPass->IsCreated())
    {
        RhiShadowMapPass::ComputeShadowViewProjection(
            sky.godRays.shadowLightDirection, sky.godRays.aabbMin, sky.godRays.aabbMax,
            state.shadowOverride.viewProjection, &state.shadowOverride.depthScale);
    }
}

void NvrhiFrameSkeleton::LaunchParallelAsyncPhase1(uint32_t frameIndex,
                                                   const SkyFrameInputs &sky,
                                                   ParallelFrameState &state,
                                                   uint64_t setupInst)
{
    nvrhi::ICommandList *computeCmd = frameContext->BeginAsyncCompute(frameIndex, setupInst);
    if (computeCmd != nullptr)
    {
        rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, true));
        rtDirectPass->DispatchLightGridIfDirty(computeCmd, frameIndex, state.pUniform->frameId);
        state.asyncPrepass.lightGridDispatched = true;

        nvrhi::rt::IAccelStruct *pTopLevel = accelStructs->GetTopLevel(frameIndex);
        if (state.pUniform->lightVolumeParams[0] != 0.0f)
        {
            state.asyncPrepass.volumeTraceDispatched = rtDirectPass->DispatchLightVolumeTrace(
                computeCmd, frameIndex, pTopLevel, worldUniformBuffer.Get(), state.passVertexData);
            if (state.asyncPrepass.volumeTraceDispatched &&
                state.pUniform->skyType != SKY_TYPE_RASTERIZED_GEOMETRY)
            {
                rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
                    computeCmd, frameIndex, pTopLevel, worldUniformBuffer.Get(), state.passVertexData);
                state.asyncPrepass.volumeTraceDispatched = false;
            }
        }
        state.asyncPrepass.asyncInstance = frameContext->EndAsyncCompute(frameIndex);
        if (state.asyncPrepass.asyncInstance != 0)
        {
            slotUsedAsyncCompute[frameIndex] = true;
            state.asyncComputeWaitPending = true;
        }
        rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
        return;
    }

    state.useAsyncCompute = false;
    nvrhi::ICommandList *cmdFallbackPrepass = frameContext->GetAuxGraphicsCommandList(frameIndex, 11u);
    if (cmdFallbackPrepass != nullptr)
    {
        cmdFallbackPrepass->open();
        FinishIdTech8Prepass(cmdFallbackPrepass, frameIndex, state.pUniform, state.passVertexData, state.asyncPrepass);
        if (state.smokePuffsActive)
        {
            PrepareVolumetricSmokeForFrame(cmdFallbackPrepass, frameIndex, sky, state.pUniform);
        }
        cmdFallbackPrepass->close();
        state.pendingLists[state.pendingCount++] = cmdFallbackPrepass;
    }
}

bool NvrhiFrameSkeleton::FinalizeParallelBridgeAndAsyncLaunch(nvrhi::ICommandList *cmdBridge,
                                                              uint32_t frameIndex,
                                                              const SkyFrameInputs &sky,
                                                              ParallelFrameState &state)
{
    state.useAsyncCompute =
        state.pUniform != nullptr && state.pUniform->finalGatherParams[3] != 0u &&
        frameContext->HasAsyncCompute() && rtDirectPass != nullptr &&
        rtDirectPass->PrepareLightBuffersForFrame(
            cmdBridge, frameIndex, state.pUniform->frameId, worldUniformBuffer.Get());

    if (!state.useAsyncCompute)
    {
        state.lightSetReady = PrepareIdTech8LightSet(cmdBridge, frameIndex, state.pUniform);
        if (state.lightSetReady)
        {
            RecordIdTech8VolumeAndFroxels(cmdBridge, frameIndex, state.pUniform);
        }
        PrepareVolumetricSmokeForFrame(cmdBridge, frameIndex, sky, state.pUniform);
        cmdBridge->close();
        state.pendingLists[state.pendingCount++] = cmdBridge;
        return true;
    }

    state.lightSetReady = true;
    state.asyncPrepass.lightBuffersPrepared = true;
    if (!state.smokePuffsActive)
    {
        PrepareVolumetricSmokeForFrame(cmdBridge, frameIndex, sky, state.pUniform);
    }
    cmdBridge->close();
    state.pendingLists[state.pendingCount++] = cmdBridge;

    const uint64_t setupInst =
        frameContext->SubmitGraphicsBatch(frameIndex, state.pendingLists.data(), state.pendingCount);
    state.pendingCount = 0u;
    LaunchParallelAsyncPhase1(frameIndex, sky, state, setupInst);
    return true;
}

bool NvrhiFrameSkeleton::RecordParallelBridgeAndPrepass(uint32_t frameIndex,
                                                        const SkyFrameInputs &sky,
                                                        ParallelFrameState &state)
{
    nvrhi::ICommandList *cmdBridge = frameContext->GetAuxGraphicsCommandList(frameIndex, 5u);
    if (cmdBridge == nullptr)
    {
        return false;
    }

    rhi::RhiAccelStructs::TopLevelDynamicInputs dynInputs = {};
    dynInputs.frameIndex = frameIndex;
    dynInputs.rayCullMaskWorld = sky.rayCullMaskWorld;
    dynInputs.allowGeometryWithSkyFlag = sky.allowGeometryWithSkyFlag;
    dynInputs.disableRayTracedGeometry = sky.disableRayTracedGeometry;
    dynInputs.disableDynCollector = false;
    dynInputs.pParticleProxies = sky.particleProxies;
    dynInputs.particleProxyCount = sky.particleProxyCount;
    dynInputs.pSmokePuffs = state.smokePuffsActive ? sky.volumetricSmokePuffs : nullptr;
    dynInputs.smokePuffCount = state.smokePuffsActive ? sky.volumetricSmokePuffCount : 0u;

    cmdBridge->open();
    BeginGpuPass(cmdBridge, frameIndex, GPU_PASS_SETUP_TLAS);
    AssignPendingGpuParticlesToAccelStructs(sky);
    if (sky.uniform != nullptr)
    {
        accelStructs->SetPerformanceTier(sky.uniform->GetData()->sceneFeatureParams[1]);
    }
    accelStructs->BuildTopLevelFromPreparedDynamic(cmdBridge, dynInputs, worldUniformBuffer.Get());
    EndGpuPass(cmdBridge, frameIndex, GPU_PASS_SETUP_TLAS);

    const bool hostWantsGlassParticles =
        (sky.uniform != nullptr && sky.uniform->GetData()->glassParticles != 0u);
    PatchUniformBeforeUpload(sky.uniform->GetData(), accelStructs, rtDirectPass, frameIndex, true, false);
    rhi::writeBuffer(cmdBridge, worldUniformBuffer, sky.uniform->GetData(), sizeof(ShGlobalUniform));
    RecordTracedPreprocessAndStains(cmdBridge, frameIndex, sky, true);
    RecordGpuParticleAccelStructFinalization(cmdBridge, frameIndex, sky, hostWantsGlassParticles);
    EndGpuPass(cmdBridge, frameIndex, GPU_PASS_SETUP);

    const rhi::RhiAccelStructs::VertexDataBuffers vertexData = accelStructs->GetVertexDataBuffers(frameIndex);
    state.passVertexData.staticVertices = vertexData.staticVertices;
    state.passVertexData.dynamicVertices = vertexData.dynamicVertices;
    state.passVertexData.staticIndices = vertexData.staticIndices;
    state.passVertexData.dynamicIndices = vertexData.dynamicIndices;
    state.passVertexData.geometryInstances = vertexData.geometryInstances;
    state.passVertexData.dynamicVerticesPrev = vertexData.previousDynamicVertices;
    state.passVertexData.prevDynamicIndices = vertexData.previousDynamicIndices;

    state.shadowGeometry.staticVertices = vertexData.staticVertices;
    state.shadowGeometry.staticIndices = vertexData.staticIndices;
    state.shadowGeometry.dynamicVertices = vertexData.dynamicVertices;
    state.shadowGeometry.dynamicIndices = vertexData.dynamicIndices;

    state.pUniform =
        PrepareTracedFrameUniform(sky.uniform.get(), rtDirectPass, rtIndirectPass, sky.width, sky.height);
    state.filterEnabled = state.pUniform != nullptr && state.pUniform->fltEnable[0] >= 0.5f;

    PrepareParallelGiAndShadowState(cmdBridge, frameIndex, sky, state);
    if (rtPrimaryPass != nullptr && rtPrimaryPass->IsCreated())
    {
        rtPrimaryPass->PrepareOccluderDepthTarget(frameIndex, sky.width, sky.height, cmdBridge);
    }

    return FinalizeParallelBridgeAndAsyncLaunch(cmdBridge, frameIndex, sky, state);
}

void NvrhiFrameSkeleton::RecordParallelSceneWaveSync(uint32_t frameIndex,
                                                     const SkyFrameInputs &sky,
                                                     ParallelFrameState &state)
{
    static_assert(std::tuple_size_v<decltype(ParallelFrameState::pendingLists)> >=
                      rhi::RhiFrameContext::kMaxAuxGraphicsLists + 4u,
                  "pendingLists must hold all aux graphics lists plus main/slack lists");

    nvrhi::ICommandList *cmdPrimary = frameContext->GetAuxGraphicsCommandList(frameIndex, 6u);
    nvrhi::ICommandList *cmdShadow = frameContext->GetAuxGraphicsCommandList(frameIndex, 7u);
    nvrhi::ICommandList *cmdVolumes = frameContext->GetAuxGraphicsCommandList(frameIndex, 8u);
    nvrhi::ICommandList *cmdRefl = frameContext->GetAuxGraphicsCommandList(frameIndex, 9u);
    nvrhi::ICommandList *cmdDirect = frameContext->GetAuxGraphicsCommandList(frameIndex, 10u);
    nvrhi::ICommandList *cmdIndirect = frameContext->GetAuxGraphicsCommandList(frameIndex, 12u);

    auto taskPrimary = [&]()
    {
        cmdPrimary->open();
        RecordTracedRasterSky(cmdPrimary, frameIndex, sky, state.pUniform);
        BeginGpuPass(cmdPrimary, frameIndex, GPU_PASS_PRIMARY);
        const bool primaryGlassBlur =
            state.pUniform != nullptr && state.pUniform->glassBlur != 0u &&
            accelStructs != nullptr && accelStructs->HasGlassInstances();
        RhiRtPrimaryPass::RenderParams primaryParams;
        primaryParams.pCommandList = cmdPrimary;
        primaryParams.frameIndex = frameIndex;
        primaryParams.pTopLevel = accelStructs->GetTopLevel(frameIndex);
        primaryParams.pUniformBuffer = worldUniformBuffer.Get();
        primaryParams.vertexData = state.passVertexData;
        primaryParams.pFramebuffers = sky.framebuffers;
        primaryParams.width = sky.width;
        primaryParams.height = sky.height;
        primaryParams.glassBlurEnabled = primaryGlassBlur;
        rtPrimaryPass->Render(primaryParams);
        EndGpuPass(cmdPrimary, frameIndex, GPU_PASS_PRIMARY);
        accelStructs->RecordVisibilityProbe(
            cmdPrimary, frameIndex, worldUniformBuffer.Get(), rtPrimaryPass->GetRayStatsSet(frameIndex).Get());
        RecordDecalPass(cmdPrimary, frameIndex, sky);
        cmdPrimary->close();
    };
    auto taskShadow = [&]()
    {
        cmdShadow->open();
        if (state.shadowOverride.shadowRendered)
        {
            float vp[16] = {};
            float depthScale = 0.0f;
            TryRenderGodRaysShadowMap(cmdShadow, frameIndex, sky.godRays, state.shadowGeometry, vp, depthScale);
        }
        cmdShadow->close();
    };
    auto taskVolumes = [&]()
    {
        cmdVolumes->open();
        state.godRaysReflectionsPending = RecordGodRaysAndLightShaftsWithOverride(
            cmdVolumes, frameIndex, sky, state.pUniform, state.godRaysParams,
            state.froxelsDispatched, state.shadowOverride);
        if (!state.froxelsDispatched && state.lightSetReady &&
            ShouldRunDryTransparencyFroxels(frameIndex, sky, state.pUniform))
        {
            RecordDryTransparencyFroxels(cmdVolumes, frameIndex, sky, state.pUniform);
        }
        cmdVolumes->close();
    };
    auto taskRefl = [&]()
    {
        cmdRefl->open();
        RecordReflRefrPass(cmdRefl, frameIndex, sky, state.pUniform, state.passVertexData);
        cmdRefl->close();
    };
    auto taskDirect = [&]()
    {
        cmdDirect->open();
        RecordGradientReprojectIfEnabled(cmdDirect, frameIndex, sky, state.pUniform, state.filterEnabled);
        if (state.lightSetReady)
        {
            RecordDirectPass(cmdDirect, frameIndex, sky, state.pUniform, state.passVertexData);
        }
        cmdDirect->close();
    };
    auto taskIndirect = [&]()
    {
        cmdIndirect->open();
        if (state.lightSetReady)
        {
            RecordIndirectOrIdTech8GiPass(cmdIndirect, frameIndex, sky, state.pUniform, state.passVertexData);
        }
        cmdIndirect->close();
    };

    std::array<rhi::RhiCommandRecorder::Task, 6> wave2Tasks = {
        rhi::RhiCommandRecorder::MakeTask(taskPrimary),
        rhi::RhiCommandRecorder::MakeTask(taskShadow),
        rhi::RhiCommandRecorder::MakeTask(taskVolumes),
        rhi::RhiCommandRecorder::MakeTask(taskRefl),
        rhi::RhiCommandRecorder::MakeTask(taskDirect),
        rhi::RhiCommandRecorder::MakeTask(taskIndirect),
    };
    commandRecorder.Dispatch(wave2Tasks.data(), 6u);

    state.pendingLists[state.pendingCount++] = cmdShadow;
    state.pendingLists[state.pendingCount++] = cmdPrimary;
    state.pendingLists[state.pendingCount++] = cmdVolumes;
    state.pendingLists[state.pendingCount++] = cmdRefl;
    state.pendingLists[state.pendingCount++] = cmdDirect;
    state.pendingLists[state.pendingCount++] = cmdIndirect;
}

void NvrhiFrameSkeleton::LaunchParallelAsyncPhase1b(uint32_t frameIndex,
                                                    ParallelFrameState &state,
                                                    uint64_t wave2aInst)
{
    if (state.pUniform == nullptr ||
        state.pUniform->skyType != SKY_TYPE_RASTERIZED_GEOMETRY ||
        !state.asyncPrepass.volumeTraceDispatched)
    {
        return;
    }

    nvrhi::ICommandList *computeCmd = frameContext->BeginAsyncCompute(frameIndex, wave2aInst);
    if (computeCmd == nullptr)
    {
        return;
    }

    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, true));
    rtDirectPass->DispatchLightVolumeShadeAndIntegrate(
        computeCmd, frameIndex, accelStructs->GetTopLevel(frameIndex),
        worldUniformBuffer.Get(), state.passVertexData);
    const uint64_t phase1bInst = frameContext->EndAsyncCompute(frameIndex);
    if (phase1bInst != 0)
    {
        state.asyncPrepass.asyncInstance = phase1bInst;
        state.asyncComputeWaitPending = true;
    }
    rtDirectPass->SetSubpassTimerSink(MakeSubpassTimerSink(frameIndex, false));
}

void NvrhiFrameSkeleton::RecordParallelSceneWaveAsync(uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      ParallelFrameState &state)
{
    nvrhi::ICommandList *cmdPrimary = frameContext->GetAuxGraphicsCommandList(frameIndex, 6u);
    nvrhi::ICommandList *cmdShadow = frameContext->GetAuxGraphicsCommandList(frameIndex, 7u);
    nvrhi::ICommandList *cmdVolumes = frameContext->GetAuxGraphicsCommandList(frameIndex, 8u);
    nvrhi::ICommandList *cmdRefl = frameContext->GetAuxGraphicsCommandList(frameIndex, 9u);
    nvrhi::ICommandList *cmdDirect = frameContext->GetAuxGraphicsCommandList(frameIndex, 10u);
    nvrhi::ICommandList *cmdIndirect = frameContext->GetAuxGraphicsCommandList(frameIndex, 12u);

    auto taskPrimary = [&]()
    {
        cmdPrimary->open();
        RecordTracedRasterSky(cmdPrimary, frameIndex, sky, state.pUniform);
        BeginGpuPass(cmdPrimary, frameIndex, GPU_PASS_PRIMARY);
        const bool primaryGlassBlur =
            state.pUniform != nullptr && state.pUniform->glassBlur != 0u &&
            accelStructs != nullptr && accelStructs->HasGlassInstances();
        RhiRtPrimaryPass::RenderParams primaryParams;
        primaryParams.pCommandList = cmdPrimary;
        primaryParams.frameIndex = frameIndex;
        primaryParams.pTopLevel = accelStructs->GetTopLevel(frameIndex);
        primaryParams.pUniformBuffer = worldUniformBuffer.Get();
        primaryParams.vertexData = state.passVertexData;
        primaryParams.pFramebuffers = sky.framebuffers;
        primaryParams.width = sky.width;
        primaryParams.height = sky.height;
        primaryParams.glassBlurEnabled = primaryGlassBlur;
        rtPrimaryPass->Render(primaryParams);
        EndGpuPass(cmdPrimary, frameIndex, GPU_PASS_PRIMARY);
        accelStructs->RecordVisibilityProbe(
            cmdPrimary, frameIndex, worldUniformBuffer.Get(), rtPrimaryPass->GetRayStatsSet(frameIndex).Get());
        RecordDecalPass(cmdPrimary, frameIndex, sky);
        cmdPrimary->close();
    };
    auto taskShadow = [&]()
    {
        cmdShadow->open();
        if (state.shadowOverride.shadowRendered)
        {
            float vp[16] = {};
            float depthScale = 0.0f;
            TryRenderGodRaysShadowMap(cmdShadow, frameIndex, sky.godRays, state.shadowGeometry, vp, depthScale);
        }
        cmdShadow->close();
    };
    std::array<rhi::RhiCommandRecorder::Task, 2> wave2aTasks = {
        rhi::RhiCommandRecorder::MakeTask(taskShadow),
        rhi::RhiCommandRecorder::MakeTask(taskPrimary),
    };
    commandRecorder.Dispatch(wave2aTasks.data(), 2u);

    std::array<nvrhi::ICommandList *, 2> wave2aBatch = { cmdShadow, cmdPrimary };
    const uint64_t wave2aInst =
        frameContext->SubmitGraphicsBatch(frameIndex, wave2aBatch.data(), 2u);
    LaunchParallelAsyncPhase1b(frameIndex, state, wave2aInst);

    if (state.smokePuffsActive)
    {
        nvrhi::ICommandList *cmdSmoke = frameContext->GetAuxGraphicsCommandList(frameIndex, 11u);
        cmdSmoke->open();
        PrepareVolumetricSmokeForFrame(cmdSmoke, frameIndex, sky, state.pUniform);
        cmdSmoke->close();
        state.pendingLists[state.pendingCount++] = cmdSmoke;
    }

    auto taskVolumes = [&]()
    {
        cmdVolumes->open();
        state.godRaysReflectionsPending = RecordGodRaysAndLightShaftsWithOverride(
            cmdVolumes, frameIndex, sky, state.pUniform, state.godRaysParams,
            state.froxelsDispatched, state.shadowOverride);
        if (!state.froxelsDispatched && state.lightSetReady &&
            ShouldRunDryTransparencyFroxels(frameIndex, sky, state.pUniform))
        {
            RecordDryTransparencyFroxels(cmdVolumes, frameIndex, sky, state.pUniform);
        }
        cmdVolumes->close();
    };
    auto taskRefl = [&]()
    {
        cmdRefl->open();
        RecordReflRefrPass(cmdRefl, frameIndex, sky, state.pUniform, state.passVertexData);
        cmdRefl->close();
    };
    auto taskDirect = [&]()
    {
        cmdDirect->open();
        RecordGradientReprojectIfEnabled(cmdDirect, frameIndex, sky, state.pUniform, state.filterEnabled);
        if (state.lightSetReady)
        {
            RecordDirectPass(cmdDirect, frameIndex, sky, state.pUniform, state.passVertexData);
        }
        cmdDirect->close();
    };
    auto taskIndirect = [&]()
    {
        cmdIndirect->open();
        if (state.lightSetReady)
        {
            RecordIndirectOrIdTech8GiPass(cmdIndirect, frameIndex, sky, state.pUniform, state.passVertexData);
        }
        cmdIndirect->close();
    };

    std::array<rhi::RhiCommandRecorder::Task, 4> wave2bTasks = {
        rhi::RhiCommandRecorder::MakeTask(taskVolumes),
        rhi::RhiCommandRecorder::MakeTask(taskRefl),
        rhi::RhiCommandRecorder::MakeTask(taskDirect),
        rhi::RhiCommandRecorder::MakeTask(taskIndirect),
    };
    commandRecorder.Dispatch(wave2bTasks.data(), 4u);

    state.pendingLists[state.pendingCount++] = cmdVolumes;
    state.pendingLists[state.pendingCount++] = cmdRefl;
    state.pendingLists[state.pendingCount++] = cmdDirect;
    state.pendingLists[state.pendingCount++] = cmdIndirect;
}

bool NvrhiFrameSkeleton::IsWaterPassActiveForParallel(const SkyFrameInputs &sky,
                                                      const ShGlobalUniform *pUniform) const
{
    if (sky.disableRayTracedGeometry)
    {
        return false;
    }
    if (waterCausticsPass != nullptr && waterCausticsPass->IsCreated() && sky.waterCaustics.IsActive())
    {
        return true;
    }
    if (waterMurkPass == nullptr || !waterMurkPass->IsCreated() || pUniform == nullptr)
    {
        return false;
    }
    if (pUniform->debugShowFlags != 0u || pUniform->reflectRefractMaxDepth == 0u ||
        pUniform->cameraMediaType == MEDIA_TYPE_WATER || pUniform->cameraMediaType == MEDIA_TYPE_ACID)
    {
        return false;
    }
    const float intensity = pUniform->transparencyFroxelBlendParams[1];
    const float density = pUniform->transparencyFroxelBlendParams[2];
    return std::isfinite(intensity) && intensity > 1e-4f &&
           std::isfinite(density) && density > 1e-4f;
}

void NvrhiFrameSkeleton::RecordParallelPostWave2Passes(nvrhi::ICommandList *commandList,
                                                       uint32_t frameIndex,
                                                       const SkyFrameInputs &sky,
                                                       ParallelFrameState &state,
                                                       bool resetHistory)
{
    const bool godRaysReflReady =
        state.godRaysReflectionsPending &&
        godRaysPass != nullptr && godRaysPass->IsCreated() &&
        godRaysPass->IsReadyForParallel(frameIndex, sky.width, sky.height,
                                        GetPrimaryOccluderDepth(frameIndex));
    const bool canOverlap = godRaysReflReady && IsWaterPassActiveForParallel(sky, state.pUniform);
    nvrhi::ICommandList *cmdGodRaysRefl =
        canOverlap ? frameContext->GetAuxGraphicsCommandList(frameIndex, 13u) : nullptr;
    nvrhi::ICommandList *cmdWater =
        canOverlap ? frameContext->GetAuxGraphicsCommandList(frameIndex, 14u) : nullptr;

    if (cmdGodRaysRefl == nullptr || cmdWater == nullptr)
    {
        RecordGodRaysReflectionsIfPending(
            commandList, frameIndex, sky, state.godRaysParams, state.godRaysReflectionsPending);
        RecordWaterCaustics(commandList, frameIndex, sky, state.passVertexData);
        RecordWaterMurk(commandList, frameIndex, sky, state.pUniform, resetHistory);
        return;
    }

    auto taskGodRaysRefl = [&]()
    {
        cmdGodRaysRefl->open();
        RecordGodRaysReflectionsIfPending(
            cmdGodRaysRefl, frameIndex, sky, state.godRaysParams, state.godRaysReflectionsPending);
        cmdGodRaysRefl->close();
    };
    auto taskWater = [&]()
    {
        cmdWater->open();
        RecordWaterCaustics(cmdWater, frameIndex, sky, state.passVertexData);
        RecordWaterMurk(cmdWater, frameIndex, sky, state.pUniform, resetHistory);
        cmdWater->close();
    };

    std::array<rhi::RhiCommandRecorder::Task, 2> postWave2Tasks = {
        rhi::RhiCommandRecorder::MakeTask(taskGodRaysRefl),
        rhi::RhiCommandRecorder::MakeTask(taskWater),
    };
    commandRecorder.Dispatch(postWave2Tasks.data(), 2u);

    state.pendingLists[state.pendingCount++] = cmdGodRaysRefl;
    state.pendingLists[state.pendingCount++] = cmdWater;
}

bool NvrhiFrameSkeleton::AreParallelAuxListsReady(uint32_t frameIndex) const
{
    if (frameContext == nullptr)
    {
        return false;
    }
    for (uint32_t i = 0u; i < rhi::RhiFrameContext::kMaxAuxGraphicsLists; ++i)
    {
        if (frameContext->GetAuxGraphicsCommandList(frameIndex, i) == nullptr)
        {
            return false;
        }
    }
    return true;
}

bool NvrhiFrameSkeleton::RecordParallelTracedFrame(const Swapchain *pSwapchain,
                                                   nvrhi::ICommandList *commandList,
                                                   uint32_t frameIndex,
                                                   const SkyFrameInputs &sky,
                                                   FrameSubmissionSynchronization &submission,
                                                   ParallelPresentContext &presentCtx)
{
    if (!AreParallelAuxListsReady(frameIndex))
    {
        return false;
    }

    ParallelFrameState state;
    nvrhi::ITimerQuery *frameQuery = nullptr;
    if (!RecordParallelSetupWave(frameIndex, sky, state, presentCtx.gpuFrameTimerStarted, frameQuery))
    {
        return false;
    }

    if (!RecordParallelBridgeAndPrepass(frameIndex, sky, state))
    {
        if (state.pendingCount > 0u || state.asyncComputeWaitPending || presentCtx.gpuFrameTimerStarted)
        {
            return HandleParallelAcquireFailure(commandList, frameIndex, state, presentCtx);
        }
        return false;
    }

    ResetPostEffectLastOutput(postEffectPass, frameIndex);

    CpuProfileScope sceneRecording(cpuProfiler, QR_CPU_PASS_SCENE);
    if (state.useAsyncCompute)
    {
        RecordParallelSceneWaveAsync(frameIndex, sky, state);
    }
    else
    {
        RecordParallelSceneWaveSync(frameIndex, sky, state);
    }

    RecordParallelPostWave2Passes(commandList, frameIndex, sky, state, presentCtx.resetHistory);

    if (rtComposePass != nullptr && sky.tonemapping != nullptr && sky.uniform != nullptr)
    {
        sky.tonemapping->PrepareExposureParams(frameIndex, sky.uniform, sky.exposureBias, sky.tonemapPower,
                                               sky.tonemapType, sky.exposureParams, sky.disableEyeAdaptation);
    }

    ConfigureRasterOverlayBuffers(sky);
    sceneRecording.Finish();

    if (rtComposePass != nullptr)
    {
        RecordComposeAndPost(
            commandList, pSwapchain, frameIndex, sky, presentCtx.filterEnabledNow, presentCtx.resetHistory);
    }

    return RecordParallelComposeAndPresent(
        pSwapchain, commandList, frameIndex, sky, state, submission, presentCtx);
}

bool NvrhiFrameSkeleton::HandleParallelAcquireFailure(nvrhi::ICommandList *commandList,
                                                      uint32_t frameIndex,
                                                      ParallelFrameState &state,
                                                      ParallelPresentContext &presentCtx)
{
    if (state.asyncComputeWaitPending)
    {
        frameContext->QueueGraphicsWaitOnAsyncCompute(frameIndex);
        state.asyncComputeWaitPending = false;
    }
    if (gpuTimersReady && presentCtx.gpuFrameTimerStarted)
    {
        commandList->endTimerQuery(gpuFrameQueries[frameIndex].Get());
        presentCtx.gpuFrameTimerStarted = false;
    }
    if (frameIndex < readbackSlots.size())
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        if (readbackSlots[frameIndex].queued)
        {
            readbackSlots[frameIndex].failed = true;
            readbackSlots[frameIndex].queued = false;
        }
    }
    state.pendingLists[state.pendingCount++] = commandList;
    presentCtx.slotCommitted = true;
    frameContext->EndSlotBatch(
        frameIndex, state.pendingLists.data(), state.pendingCount, VK_NULL_HANDLE, VK_NULL_HANDLE);
    return false;
}

static bool CopyBackBufferToStaging(nvrhi::IDevice *device,
                                    nvrhi::ICommandList *commandList,
                                    nvrhi::ITexture *backBuffer,
                                    nvrhi::StagingTextureHandle &staging,
                                    const char *debugName)
{
    const nvrhi::TextureDesc &backBufferDesc = backBuffer->getDesc();
    if (staging == nullptr ||
        staging->getDesc().width != backBufferDesc.width ||
        staging->getDesc().height != backBufferDesc.height ||
        staging->getDesc().format != backBufferDesc.format)
    {
        nvrhi::TextureDesc stagingDesc = backBufferDesc;
        stagingDesc.debugName = debugName;
        stagingDesc.isRenderTarget = false;
        stagingDesc.isUAV = false;
        staging = device->createStagingTexture(stagingDesc, nvrhi::CpuAccessMode::Read);
    }
    if (staging == nullptr)
    {
        return false;
    }
    commandList->copyTexture(staging, nvrhi::TextureSlice(), backBuffer, nvrhi::TextureSlice());
    return true;
}

void NvrhiFrameSkeleton::FailQueuedReadback(uint32_t frameIndex)
{
    std::lock_guard<std::mutex> lock(readbackMutex);
    ReadbackSlot &readback = readbackSlots[frameIndex];
    if (readback.queued)
    {
        readback.failed = true;
        readback.queued = false;
    }
}

void NvrhiFrameSkeleton::ProcessPresentReadbackAndScreenshot(nvrhi::ICommandList *commandList,
                                                               uint32_t frameIndex,
                                                               nvrhi::ITexture *backBuffer,
                                                               float framePaperWhiteNits,
                                                               bool allowScreenshot)
{
    bool warnScreenshotStaging = false;
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        lastHdrPaperWhiteNits = framePaperWhiteNits;
        ReadbackSlot &readback = readbackSlots[frameIndex];
        if (readback.queued)
        {
            const bool copied = CopyBackBufferToStaging(
                device, commandList, backBuffer, readback.staging, "Frame readback staging");
            readback.pending = copied;
            readback.failed = !copied;
            readback.queued = false;
        }

        if (allowScreenshot && !screenshotPath.empty())
        {
            if (CopyBackBufferToStaging(
                    device, commandList, backBuffer, screenshotStaging, "Screenshot staging"))
            {
                screenshotPending = true;
            }
            else
            {
                warnScreenshotStaging = true;
                screenshotPath.clear();
            }
        }
    }
    if (warnScreenshotStaging)
    {
        print("Warning: RHI: failed to create the screenshot staging texture");
    }
}

void NvrhiFrameSkeleton::RecordPresentPassAndReadback(nvrhi::ICommandList *commandList,
                                                      uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      const PresentPassInputs &inputs)
{
    const bool needsDirectTexture = inputs.traced && !inputs.compose;
    if (inputs.albedo == nullptr)
    {
        if (!warnedMissingAlbedo)
        {
            warnedMissingAlbedo = true;
            print("Warning: RHI: the present has no ALBEDO target, the swapchain image is left untouched");
        }
        FailQueuedReadback(frameIndex);
        return;
    }

    nvrhi::ITexture *directTexture = needsDirectTexture ? ResolvePresentDirectTexture(frameIndex, sky)
                                                        : presentDirectDummyTexture.Get();
    if (directTexture == nullptr || !PreparePresentBindingSet(frameIndex, inputs.albedo, directTexture))
    {
        FailQueuedReadback(frameIndex);
        return;
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_PRESENT);
    RhiPresentParams presentParams = PRESENT_PARAMS;
    const float framePaperWhiteNits = FillPresentHdrParams(
        pipelineColorFormat, inputs.traced, needsDirectTexture, inputs.compose,
        sky.hdrPaperWhiteNits, presentParams);
    rhi::writeBuffer(commandList, presentParamsBuffer, &presentParams, sizeof(presentParams));

    if (commandList->getTextureSubresourceState(inputs.albedo, 0, 0) == nvrhi::ResourceStates::Unknown)
    {
        commandList->beginTrackingTextureState(inputs.albedo, nvrhi::AllSubresources,
                                               nvrhi::ResourceStates::UnorderedAccess);
    }
    if (needsDirectTexture)
    {
        commandList->beginTrackingTextureState(directTexture, nvrhi::AllSubresources,
                                               nvrhi::ResourceStates::UnorderedAccess);
    }
    else if (!presentDirectDummyCleared)
    {
        commandList->clearTextureUInt(presentDirectDummyTexture, nvrhi::AllSubresources, 0u);
        commandList->setTextureState(presentDirectDummyTexture, nvrhi::AllSubresources,
                                     nvrhi::ResourceStates::UnorderedAccess);
        presentDirectDummyCleared = true;
    }

    commandList->beginTrackingTextureState(inputs.backBuffer, nvrhi::AllSubresources,
                                           inputs.swapchainIdleState);
    commandList->setTextureState(inputs.backBuffer, nvrhi::AllSubresources,
                                 nvrhi::ResourceStates::RenderTarget);

    nvrhi::GraphicsState gfxState;
    gfxState.pipeline = pipeline;
    gfxState.framebuffer = inputs.framebuffer;
    gfxState.viewport.addViewportAndScissorRect(nvrhi::Viewport(
        float(inputs.backBuffer->getDesc().width), float(inputs.backBuffer->getDesc().height)));
    gfxState.addBindingSet(presentBindingSets[frameIndex]);
    commandList->setGraphicsState(gfxState);

    nvrhi::DrawArguments args;
    args.vertexCount = 3;
    commandList->draw(args);

    ProcessPresentReadbackAndScreenshot(
        commandList, frameIndex, inputs.backBuffer, framePaperWhiteNits, inputs.allowScreenshot);

    if (needsDirectTexture)
    {
        commandList->setTextureState(directTexture, nvrhi::AllSubresources,
                                     nvrhi::ResourceStates::UnorderedAccess);
    }
    commandList->setTextureState(inputs.albedo, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
    commandList->setTextureState(inputs.backBuffer, nvrhi::AllSubresources, inputs.swapchainIdleState);
    EndGpuPass(commandList, frameIndex, GPU_PASS_PRESENT);
}

bool NvrhiFrameSkeleton::RecordParallelComposeAndPresent(const Swapchain *pSwapchain,
                                                         nvrhi::ICommandList *commandList,
                                                         uint32_t frameIndex,
                                                         const SkyFrameInputs &sky,
                                                         ParallelFrameState &state,
                                                         FrameSubmissionSynchronization &submission,
                                                         ParallelPresentContext &presentCtx)
{
    if (!presentCtx.swapchainReady)
    {
        if (!sky.acquireSwapchainForPresent())
        {
            return HandleParallelAcquireFailure(commandList, frameIndex, state, presentCtx);
        }

        const uint32_t imageIndex = pSwapchain->GetCurrentImageIndex();
        if (imageIndex >= swapchainFramebuffers.size())
        {
            return HandleParallelAcquireFailure(commandList, frameIndex, state, presentCtx);
        }

        presentCtx.backBuffer = swapchainTextures[imageIndex];
        presentCtx.framebuffer = swapchainFramebuffers[imageIndex];
        presentCtx.swapchainReady = true;
    }

    PresentPassInputs presentInputs;
    if (rtComposePass != nullptr)
    {
        presentInputs.albedo = ResolvePostOrComposeTexture(postEffectPass, rtComposePass, frameIndex);
    }
    else if (skyPass != nullptr)
    {
        presentInputs.albedo = skyPass->GetAlbedoTexture(frameIndex);
    }
    presentInputs.backBuffer = presentCtx.backBuffer;
    presentInputs.framebuffer = presentCtx.framebuffer;
    presentInputs.swapchainIdleState = ResolveSwapchainIdleState(pSwapchain);
    presentInputs.traced = true;
    presentInputs.compose = (rtComposePass != nullptr);
    presentInputs.allowScreenshot = false;
    RecordPresentPassAndReadback(commandList, frameIndex, sky, presentInputs);

    if (gpuTimersReady && presentCtx.gpuFrameTimerStarted)
    {
        commandList->endTimerQuery(gpuFrameQueries[frameIndex].Get());
        presentCtx.gpuFrameTimerStarted = false;
    }

    {
        CpuProfileScope submit(cpuProfiler, QR_CPU_PASS_RHI_SUBMIT);
        assert(submission.semaphoreToWait != VK_NULL_HANDLE);
        assert(submission.semaphoreToSignal != VK_NULL_HANDLE);
        if (state.asyncComputeWaitPending)
        {
            frameContext->QueueGraphicsWaitOnAsyncCompute(frameIndex);
            state.asyncComputeWaitPending = false;
        }
        state.pendingLists[state.pendingCount++] = commandList;
        presentCtx.slotCommitted = true;
        EnsureFrameGenerationConfiguredForFrame(pSwapchain);
        frameContext->EndSlotBatch(
            frameIndex, state.pendingLists.data(), state.pendingCount,
            submission.semaphoreToWait, submission.semaphoreToSignal);
    }

    UpdateHistoryTracking(sky, presentCtx.filterEnabledNow);
    LogFallbackSlotsIfNeeded();
    return true;
}

void NvrhiFrameSkeleton::CopyRasterGeometryAndBindSky(nvrhi::ICommandList *commandList,
                                                      uint32_t frameIndex,
                                                      const SkyFrameInputs &sky)
{
    if (!PrepareAndCopyRasterGeometry(commandList, frameIndex, sky))
    {
        return;
    }
    if (skyPass != nullptr)
    {
        skyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(),
                                    rasterIndexDeviceWrap.Get());
    }
    if (rasterSkyPass != nullptr)
    {
        rasterSkyPass->SetGeometryBuffers(rasterVertexDeviceWrap.Get(),
                                          rasterIndexDeviceWrap.Get());
    }
}

void NvrhiFrameSkeleton::EnsureWorldUniformBuffer(const SkyFrameInputs &sky)
{
    if (worldUniformBuffer != nullptr || sky.uniform == nullptr)
    {
        return;
    }
    nvrhi::BufferDesc uniformDesc;
    uniformDesc.byteSize = sizeof(ShGlobalUniform);
    uniformDesc.isConstantBuffer = true;
    uniformDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
    uniformDesc.keepInitialState = true;
    uniformDesc.debugName = "RHI world uniform (GlobalUniform wrap)";

    worldUniformBuffer = device->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer,
        nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sky.uniform->GetBuffer()))),
        uniformDesc);
}

void NvrhiFrameSkeleton::RecordSetupAccelStructs(nvrhi::ICommandList *commandList,
                                                 uint32_t frameIndex,
                                                 const SkyFrameInputs &sky,
                                                 bool tracedFrame)
{
    if (sky.renderUiOnly || accelStructs == nullptr)
    {
        return;
    }
    BeginGpuPass(commandList, frameIndex, GPU_PASS_SETUP_BLAS);
    accelStructs->BuildStatic(commandList, frameIndex);
    EndGpuPass(commandList, frameIndex, GPU_PASS_SETUP_BLAS);

    if (!tracedFrame)
    {
        return;
    }
    RecordLiquidWaveUpdate(commandList, frameIndex, sky, true);
    BeginGpuPass(commandList, frameIndex, GPU_PASS_SETUP_TLAS);
    AssignSmokeToAccelStructs(sky);
    AssignPendingGpuParticlesToAccelStructs(sky);
    if (sky.uniform != nullptr)
    {
        accelStructs->SetPerformanceTier(sky.uniform->GetData()->sceneFeatureParams[1]);
    }
    accelStructs->BuildTopLevel(commandList, frameIndex, sky.rayCullMaskWorld,
                                sky.allowGeometryWithSkyFlag, sky.disableRayTracedGeometry,
                                sky.particleProxies, sky.particleProxyCount);
    EndGpuPass(commandList, frameIndex, GPU_PASS_SETUP_TLAS);
}

void NvrhiFrameSkeleton::RecordTracedPrimaryPass(nvrhi::ICommandList *commandList,
                                                 uint32_t frameIndex,
                                                 const SkyFrameInputs &sky,
                                                 const ShGlobalUniform *uniform,
                                                 const RhiRtPrimaryPass::VertexData &passVertexData)
{
    BeginGpuPass(commandList, frameIndex, GPU_PASS_PRIMARY);
    const bool primaryGlassBlur =
        uniform != nullptr && uniform->glassBlur != 0u &&
        accelStructs != nullptr && accelStructs->HasGlassInstances();
    RhiRtPrimaryPass::RenderParams primaryParams;
    primaryParams.pCommandList = commandList;
    primaryParams.frameIndex = frameIndex;
    primaryParams.pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    primaryParams.pUniformBuffer = worldUniformBuffer.Get();
    primaryParams.vertexData = passVertexData;
    primaryParams.pFramebuffers = sky.framebuffers;
    primaryParams.width = sky.width;
    primaryParams.height = sky.height;
    primaryParams.glassBlurEnabled = primaryGlassBlur;
    rtPrimaryPass->Render(primaryParams);
    EndGpuPass(commandList, frameIndex, GPU_PASS_PRIMARY);
    if (accelStructs != nullptr)
    {
        accelStructs->RecordVisibilityProbe(
            commandList, frameIndex, worldUniformBuffer.Get(), rtPrimaryPass->GetRayStatsSet(frameIndex).Get());
    }

    // The decals (A5.6): the ported DecalManager::Draw into ALBEDO right after the primary and
    // before the god-rays block - the legacy order (VulkanDevice.cpp:901 -> :904 -> :909) - so
    // the direct and indirect passes read the decal-modified G-buffer. The instance buffers are
    // wrapped here (the device-local once, the staging per slot) and the frame's live range is
    // copied on this list; the engine uploads no decals in this game, so the count is zero and
    // both the copy and the draw are skipped, exactly like the legacy early-outs.
    RecordDecalPass(commandList, frameIndex, sky);
}

bool NvrhiFrameSkeleton::Render(const Swapchain *pSwapchain, uint32_t frameIndex, const SkyFrameInputs &sky,
                                FrameSubmissionSynchronization &submission)
{
    if (unavailable || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    // A minimized window gives the swapchain a zero extent, and the renderer
    // skips such frames too instead of creating an empty target.
    if (pSwapchain->GetWidth() == 0 || pSwapchain->GetHeight() == 0)
    {
        return false;
    }

    bool swapchainReady = !sky.acquireSwapchainForPresent;
    uint32_t imageIndex = 0;
    nvrhi::ITexture *backBuffer = nullptr;
    nvrhi::IFramebuffer *framebuffer = nullptr;

    if (swapchainReady)
    {
        imageIndex = pSwapchain->GetCurrentImageIndex();
        if (imageIndex >= swapchainFramebuffers.size())
        {
            return false;
        }

        backBuffer = swapchainTextures[imageIndex];
        framebuffer = swapchainFramebuffers[imageIndex];
    }

    // The frame context owns the frame model: BeginSlot waits for the slot's previous submission,
    // drains the slot's retire queue and opens its list, so no long-lived list is opened here.
    cpuProfiler = sky.cpuProfiler;
    bool filterEnabledNow = false;
    bool resetWorldCaches = false;
    const bool resetHistory = ShouldResetHistory(sky, filterEnabledNow, resetWorldCaches);
    frameContext->BeginSlot(frameIndex, cpuProfiler);
    BeginFrameGenerationFrame();

    nvrhi::ICommandList *commandList = frameContext->GetCommandList(frameIndex);
    assert(commandList != nullptr);

    bool gpuFrameTimerStarted = false;
    bool slotCommitted = false;
    struct SlotAbortGuard
    {
        rhi::RhiFrameContext *context;
        nvrhi::ICommandList *cmd;
        nvrhi::ITimerQuery *frameQuery;
        uint32_t slot;
        bool *timerStarted;
        bool *committed;
        bool timerOnMainCommandList;

        ~SlotAbortGuard()
        {
            if (*committed || context == nullptr)
            {
                return;
            }
            try
            {
                if (*timerStarted && timerOnMainCommandList && cmd != nullptr && frameQuery != nullptr)
                {
                    cmd->endTimerQuery(frameQuery);
                    *timerStarted = false;
                }
                context->AbortSlot(slot);
            }
            catch (...)
            {
                // Destructor cleanup must stay noexcept; swallow teardown failures after disarming timer state.
                *timerStarted = false;
            }
        }
    } slotAbortGuard{
        frameContext,
        commandList,
        nullptr,
        frameIndex,
        &gpuFrameTimerStarted,
        &slotCommitted,
        false
    };

    CompleteFrameReadback(frameIndex);

    if (sky.gpuFrameCallback)
    {
        assert(swapchainReady);
        sky.gpuFrameCallback(QrayGpuFramePhase::BeforeRenderer, commandList, nullptr, backBuffer, frameIndex);
    }

    {
        CpuProfileScope queries(cpuProfiler, QR_CPU_PASS_GPU_TIMINGS);
        CreateGpuTimers();
        ReadGpuTimings(frameIndex);
    }

    if (gpuTimersReady)
    {
        slotAbortGuard.frameQuery = gpuFrameQueries[frameIndex].Get();
    }

    const bool tracedFrame = !sky.renderUiOnly && frameMode != FrameMode::Rasterized;

    if (!sky.gpuFrameCallback &&
        CanRecordTracedFrameParallel(frameIndex, sky, tracedFrame, resetHistory, resetWorldCaches))
    {
        ParallelPresentContext presentCtx;
        presentCtx.filterEnabledNow = filterEnabledNow;
        presentCtx.resetHistory = resetHistory;
        presentCtx.swapchainReady = swapchainReady;
        presentCtx.backBuffer = backBuffer;
        presentCtx.framebuffer = framebuffer;
        presentCtx.gpuFrameTimerStarted = gpuFrameTimerStarted;
        presentCtx.slotCommitted = slotCommitted;
        const bool ok = RecordParallelTracedFrame(
            pSwapchain, commandList, frameIndex, sky, submission, presentCtx);
        gpuFrameTimerStarted = presentCtx.gpuFrameTimerStarted;
        slotCommitted = presentCtx.slotCommitted;
        return ok;
    }

    if (gpuTimersReady)
    {
        commandList->beginTimerQuery(slotAbortGuard.frameQuery);
        gpuFrameTimerStarted = true;
        slotAbortGuard.timerOnMainCommandList = true;
    }
    BeginGpuPass(commandList, frameIndex, GPU_PASS_SETUP);

    // Newly wrapped engine textures are foreign to NVRHI and need their first-use state declared in
    // the first command list that samples them (RhiTextureSource.h); the shared table hands over
    // what was wrapped since the last frame.
    textureTable->TrackPendingTextures(commandList);

    // Copy per-frame raster/UI/particle staging buffers to device-local buffers on the RHI
    // command list (replacing the legacy VulkanDevice::DrawFrame CopyFromStaging path).
    CopyRasterGeometryAndBindSky(commandList, frameIndex, sky);

    // The sky pass's Prepare runs in both modes: it selects the slot's ALBEDO target, wraps it and
    // announces the state the engine leaves it in (UnorderedAccess, i.e. GENERAL) - the wrap the
    // present samples below and, in the traced mode, the announcement the primary trace's UAV write
    // relies on (the trace is then the image's first use of the list, so no transition precedes it).
    if (!sky.renderUiOnly && skyPass != nullptr && sky.framebuffers != nullptr)
    {
        skyPass->Prepare(commandList, frameIndex, *sky.framebuffers, sky.width, sky.height);
    }

    // The frame's uniform wrap (created lazily for both modes).
    EnsureWorldUniformBuffer(sky);

    // The acceleration-structure stream of the frame, recorded in every mode and before anything
    // reads it: BuildStatic keeps the static BLAS in sync with the engine's components (it rebuilds
    // them when the engine's static generation changes) and BuildTopLevel records the slot's TLAS -
    // the module synthesises the instance list itself, from the engine's components and filters with
    // our own BLAS handles, so nothing here depends on the engine's instance buffer any more. Only
    // the traced modes need the TLAS, so the rasterized frame records no top-level build.
    RecordSetupAccelStructs(commandList, frameIndex, sky, tracedFrame);

    // The engine's device-local uniform (see the wrap above). The write follows the
    // acceleration-structure stream because the traced modes build their instance list in
    // RhiAccelStructs, and the per-instance geometry offsets the shaders read
    // (globalUniform.instanceGeomInfoOffset/Count) must describe that list: the module fills them
    // in its own TLAS order right after the build, and they are patched into the CPU copy here,
    // before it is uploaded - the host's PrepareForBuildingTLAS fills only the static prefix of the
    // engine's own list. A frame whose build produced no instance list leaves the CPU copy alone.
    // A4.5 / dynamic preprocessing: patch the per-frame instance ranges, upload the uniform,
    // preprocess dynamic shading normals/stains, and finalize GPU-particle BLAS/TLAS for traced modes.
    UploadUniformAndRecordPreprocess(commandList, frameIndex, sky, tracedFrame, resetHistory);

    nvrhi::ITexture *uiTarget = sky.renderUiOnly ? PrepareUiTarget(frameIndex, sky) : nullptr;
    EndGpuPass(commandList, frameIndex, GPU_PASS_SETUP);

    CpuProfileScope sceneRecording(sky.renderUiOnly ? nullptr : cpuProfiler, QR_CPU_PASS_SCENE);

    ResetPostEffectLastOutput(postEffectPass, frameIndex);

    if (sky.renderUiOnly)
    {
        RenderUi(commandList, frameIndex, sky, uiTarget, true);
    }
    else if (!tracedFrame)
    {
        RenderRasterSkyAndWorld(commandList, frameIndex, sky);
    }
    else if (frameMode == FrameMode::Traced && rtPrimaryPass != nullptr && sky.framebuffers != nullptr)
    {
        // The real ray-tracing first cut: the engine's primary-visibility raygen fills the slot's
        // checkerboard G-buffer images (ALBEDO included) over the TLAS the stream above built. The
        // set 3 vertex-data buffers are the module's per-frame answer (RhiAccelStructs: the static
        // collector's buffers wrapped, the dynamic data as the per-slot copies the BLAS builds from
        // - the same bytes both consumers describe), in the engine's raw binding order. The pass
        // resolves the 26 framebuffer image handles and wraps them itself, so only the Framebuffers
        // object is passed on. The image is expected to look flat and unlit: the light-source set
        // stays empty until A4.2. The present shows the raygen's ALBEDO, which - unlike the rest of
        // the checkerboard G-buffer - the raygen writes in regular space (it maps the packed pixel
        // back with getRegularPixFromCheckerboardPix, RaygenPrimary.hlsli:469), so the flat albedo
        // image is artifact-free while the other G-buffer images stay packed for A4.2-A4.4.
        const rhi::RhiAccelStructs::VertexDataBuffers vertexData = accelStructs->GetVertexDataBuffers(frameIndex);
        const RhiRtPrimaryPass::VertexData passVertexData = BuildPrimaryVertexData(vertexData);

        InvalidateTracedCachesIfNeeded(resetHistory, resetWorldCaches, rtDirectPass, rtIndirectPass, idTech8GiPass);

        // The uniform bytes the traced raygens read; the passes below take their per-frame inputs
        // from the same CPU copy the write above uploaded.
        const ShGlobalUniform *uniform =
            PrepareTracedFrameUniform(sky.uniform.get(), rtDirectPass, rtIndirectPass, sky.width, sky.height);

        AsyncPrepassState asyncPrepass =
            StartAsyncIdTech8Phase1a(commandList, frameIndex, uniform, passVertexData);

        // The procedural sky (A5.4): the default frame's cube content, the same RenderCubemap ->
        // DrawProcedural call the legacy frame records before the trace (VulkanDevice.cpp:862), so
        // the primary, indirect and reflect/refract passes sample a written cube on the same list.
        // Only when the uniform selects SKY_TYPE_PROCEDURAL; the module early-outs by its params
        // when nothing changed (clouds off), like the legacy.
        RecordProceduralSkyPasses(commandList, frameIndex, uniform, sky);

        // The raster sky (RHI/RhiRasterSkyPass.h): the legacy frame's `DrawSkyToCubemap` ->
        // `DrawSkyToAlbedo` pair (VulkanDevice.cpp:748-753), recorded before primary.
        RecordTracedRasterSky(commandList, frameIndex, sky, uniform);

        StartAsyncIdTech8Phase1b(commandList, frameIndex, passVertexData, asyncPrepass);

        RecordTracedPrimaryPass(commandList, frameIndex, sky, uniform, passVertexData);

        // Hoisted id Tech 8 prepass: prepare Set 6 + GPU Light Grid, update Irradiance Volumes
        // (+ commit pass), and fill Transparency Froxels BEFORE LightShaftVolumePass and
        // RhiRtReflRefrPass (GlassPaint / ParticleProxies) so every consumer reads fresh
        // current-frame volumes and froxels without polluting REFLREFR or DIRECT timers.
        FinishIdTech8Prepass(commandList, frameIndex, uniform, passVertexData, asyncPrepass);
        PrepareVolumetricSmokeForFrame(commandList, frameIndex, sky, uniform);

        // A4.5's gradient reproject runs before the direct pass: with the denoiser enabled the two
        // raygens read the gradient-sample-position image 115 it writes, so the host orders
        // primary -> reproject -> direct -> indirect -> compose -> TAAU (RhiRtComposePass.h
        // documents the entry point). `filterEnabled` is the same fltEnable the raygens are
        // dispatched with, i.e. the value of the uniform bytes just uploaded.
        const bool filterEnabled = uniform != nullptr && uniform->fltEnable[0] >= 0.5f;

        // The god rays' input half (A5.8), on the same list right after the primary and before the
        // reproject - the legacy order (VulkanDevice.cpp:901 -> :908-1006 -> :1011-1014 ->
        // :1022-1028 -> :1032). The shape mirrors the legacy host block exactly, corners included:
        // everything runs only when the scene has an AABB (:954); with god rays disabled (or
        // sunless) the module records the clear path - trace(0) + filter - so image 64 is never
        // stale (:964-969); and a shadow render that draws nothing skips the dispatches (:970-1006).
        // The shadow map's view-projection goes into the params in the same call (the shadow render
        // writes it even when it returns false). The call reports whether trace(1) + filter must
        // follow after the reflect/refract block (the `godRaysActive` half of the legacy frame);
        // with the raygen gate off it already filtered, so the second call is not due then.
        bool godRaysReflectionsPending = false;
        bool froxelsDispatched = false;
        RhiRtGodRaysPass::Params godRaysParams;
        RhiShadowMapPass::GeometryBuffers shadowGeometry;
        shadowGeometry.staticVertices = vertexData.staticVertices;
        shadowGeometry.staticIndices = vertexData.staticIndices;
        shadowGeometry.dynamicVertices = vertexData.dynamicVertices;
        shadowGeometry.dynamicIndices = vertexData.dynamicIndices;
        godRaysReflectionsPending = RecordGodRaysAndLightShafts(
            commandList, frameIndex, sky, uniform, shadowGeometry, godRaysParams, froxelsDispatched);
        if (!froxelsDispatched && ShouldRunDryTransparencyFroxels(frameIndex, sky, uniform))
        {
            RecordDryTransparencyFroxels(commandList, frameIndex, sky, uniform);
        }

        // The Q2 reflect/refract pass (A5.3)
        RecordReflRefrPass(commandList, frameIndex, sky, uniform, passVertexData);

        // The god rays' reflected half (A5.8): trace(1) + filter right after the reflect/refract
        // block, so the reflected segments' negative view depths are this frame's - the legacy order
        // (VulkanDevice.cpp:1022-1028). The call is due whenever the input half reported it: the
        // reflrefr may have been gated off, and image 64 must still be refreshed, exactly as the
        // legacy records trace(1) + filter on the godRaysActive path.
        RecordGodRaysReflectionsIfPending(commandList, frameIndex, sky, godRaysParams,
                                          godRaysReflectionsPending);

        RecordGradientReprojectIfEnabled(commandList, frameIndex, sky, uniform, filterEnabled);
        RecordDirectAndIndirectPasses(commandList, frameIndex, sky, uniform, passVertexData, filterEnabled);

        RecordWaterCaustics(commandList, frameIndex, sky, passVertexData);
        RecordWaterMurk(commandList, frameIndex, sky, uniform, resetHistory);

        // The host-only exposure parameters of the traced frame: the compose chain's histogram and
        // average passes write the curve the prepare-final consumes in the same frame, and their
        // inputs come from this CPU write (the legacy CalculateExposure writes the same prefix and
        // now delegates to the same method; Tonemapping.h documents the split).
        if (rtComposePass != nullptr && sky.tonemapping != nullptr && sky.uniform != nullptr)
        {
            sky.tonemapping->PrepareExposureParams(frameIndex, sky.uniform, sky.exposureBias, sky.tonemapPower,
                                                   sky.tonemapType, sky.exposureParams, sky.disableEyeAdaptation);
        }

        ConfigureRasterOverlayBuffers(sky);

        // The compose pass: the real chain over the G-buffer and the direct and indirect buffers,
        // ending in the display-referred FINAL. With `filterEnabled` its internal order is the
        // engine's denoiser chain (the reproject recorded earlier, then adapter -> GradientImg -> 7x
        // GradientAtrous -> Temporal -> 4x AtrousLF -> 4x Atrous -> interleave), otherwise the A4.4
        // unfiltered shape; the exposure's histogram and average, the checkerboard and the
        // prepare-final follow unchanged. The TAAU pass then writes the upscaled output the present
        // samples (RhiRtComposePass.h documents both entry points and the sizes they take).
        if (rtComposePass != nullptr)
        {
            sceneRecording.Finish();
            RecordComposeAndPost(commandList, pSwapchain, frameIndex, sky, filterEnabled, resetHistory);
        }
    }

    sceneRecording.Finish();
    if (sky.renderUiOnly)
    {
        RenderPostUi(commandList, frameIndex, sky);
    }

    if (!swapchainReady)
    {
        if (!sky.acquireSwapchainForPresent())
        {
            return false;
        }

        imageIndex = pSwapchain->GetCurrentImageIndex();
        if (imageIndex >= swapchainFramebuffers.size())
        {
            return false;
        }

        backBuffer = swapchainTextures[imageIndex];
        framebuffer = swapchainFramebuffers[imageIndex];
        swapchainReady = true;
    }

    // The present samples the source of this slot: the ALBEDO wrap of the raster and diagnostic
    // modes (the sky pass is the only owner of that wrap), or the compose pass's TAAU output when
    // it ran - both are borrowed and only valid until their pass re-wraps the slot. The TAAU
    // output is display-referred and rests in GENERAL, so the flags below keep the raw sample and
    // the UnorderedAccess announcement.
    // The direct term's image is the skeleton's own wrap (ResolvePresentDirectTexture): every mode
    // resolves it, because the layout's unordered-access item is always filled, but the shader
    // reads it only in the diagnostic mode (the params flag below).
    nvrhi::ITexture *albedo = nullptr;
    if (sky.renderUiOnly)
    {
        albedo = uiTarget;
    }
    else if (rtComposePass != nullptr)
    {
        albedo = ResolvePostOrComposeTexture(postEffectPass, rtComposePass, frameIndex);
    }
    else if (skyPass != nullptr)
    {
        albedo = skyPass->GetAlbedoTexture(frameIndex);
    }

    const bool traced = frameMode == FrameMode::Traced;
    const bool compose = sky.renderUiOnly || rtComposePass != nullptr;

    if (sky.gpuFrameCallback)
        sky.gpuFrameCallback(QrayGpuFramePhase::BeforePresent, commandList, albedo, backBuffer, frameIndex);

    PresentPassInputs presentInputs;
    presentInputs.albedo = albedo;
    presentInputs.backBuffer = backBuffer;
    presentInputs.framebuffer = framebuffer;
    presentInputs.swapchainIdleState = ResolveSwapchainIdleState(pSwapchain);
    presentInputs.traced = traced;
    presentInputs.compose = compose;
    presentInputs.allowScreenshot = true;
    RecordPresentPassAndReadback(commandList, frameIndex, sky, presentInputs);

    if (gpuTimersReady)
    {
        commandList->endTimerQuery(gpuFrameQueries[frameIndex].Get());
        gpuFrameTimerStarted = false;
    }

    // The context closes the slot's list and submits it: the image is not available until the
    // acquire semaphore is signaled, and the presentation engine cannot start before the pass is
    // done, so EndSlot waits on 'semaphoreToWait' and signals 'semaphoreToSignal' where the manual
    // queue state and the execute used to be.
    {
        CpuProfileScope submit(cpuProfiler, QR_CPU_PASS_RHI_SUBMIT);
        assert(submission.semaphoreToWait != VK_NULL_HANDLE);
        assert(submission.semaphoreToSignal != VK_NULL_HANDLE);
        slotCommitted = true;
        EnsureFrameGenerationConfiguredForFrame(pSwapchain);
        frameContext->EndSlot(frameIndex, submission.semaphoreToWait, submission.semaphoreToSignal);
    }
    UpdateHistoryTracking(sky, filterEnabledNow);
    if (tracedFrame && !sky.renderUiOnly && parallelWarmFramesRemaining > 0u)
    {
        parallelWarmFramesRemaining--;
    }

    std::string localScreenshotPath;
    nvrhi::StagingTextureHandle localScreenshotStaging;
    float paperWhiteNits = 200.0f;
    bool takeScreenshot = false;
    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        if (screenshotPending)
        {
            screenshotPending = false;
            localScreenshotPath = std::move(screenshotPath);
            screenshotPath.clear();
            localScreenshotStaging = screenshotStaging;
            paperWhiteNits = lastHdrPaperWhiteNits;
            takeScreenshot = !localScreenshotPath.empty() && localScreenshotStaging != nullptr;
        }
    }

    if (takeScreenshot)
    {
        if (device->waitForIdle())
        {
            size_t rowPitch = 0;
            void *data = device->mapStagingTexture(localScreenshotStaging, nvrhi::TextureSlice(),
                                                   nvrhi::CpuAccessMode::Read, &rowPitch);

            if (data != nullptr)
            {
                const bool written = WriteScreenshotPng(localScreenshotPath, localScreenshotStaging->getDesc(),
                                                        data, rowPitch, paperWhiteNits);
                device->unmapStagingTexture(localScreenshotStaging);

                const std::string message = written
                    ? ("RHI: screenshot saved: " + localScreenshotPath)
                    : ("Warning: RHI: failed to write the screenshot " + localScreenshotPath);
                print(message.c_str());
            }
            else
            {
                print("Warning: RHI: failed to map the screenshot staging texture");
            }
        }
    }

    // The fidelity gap (unwrappable formats or swizzles fall back to the white texture) is reported
    // once, after the engine has had a few frames to fill the table; the counter then stops.
    LogFallbackSlotsIfNeeded();

    return true;
}

void NvrhiFrameSkeleton::LogFallbackSlotsIfNeeded()
{
    if (framesUntilFallbackLog == 0)
    {
        return;
    }

    --framesUntilFallbackLog;
    if (framesUntilFallbackLog != 0)
    {
        return;
    }

    const auto fallbackSlots = textureTable->GetFallbackSlotCount();
    if (fallbackSlots > 0)
    {
        print(("RHI: the texture table holds " + std::to_string(fallbackSlots) +
               " fallback slot(s) (unwrapable format/swizzle)").c_str());
    }
}

nvrhi::ITexture *NvrhiFrameSkeleton::PrepareUiTarget(uint32_t frameIndex, const SkyFrameInputs &sky)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        sky.framebuffers == nullptr || sky.upscaledWidth == 0 || sky.upscaledHeight == 0)
    {
        return nullptr;
    }

    const auto [image, view, format] = sky.framebuffers->GetImageHandles(FB_IMAGE_INDEX_UPSCALED_PING, frameIndex);
    const uint64_t handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));
    auto &texture = uiFrameTextures[frameIndex];
    if (texture == nullptr || uiFrameImageHandles[frameIndex] != handle ||
        texture->getDesc().width != sky.upscaledWidth || texture->getDesc().height != sky.upscaledHeight)
    {
        if (texture != nullptr)
        {
            frameContext->Retire(texture);
        }
        texture = rhi::wrapEngineRenderTarget(device, handle,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view)), format,
            sky.upscaledWidth, sky.upscaledHeight, "RHI UI-only target " + std::to_string(frameIndex));
        uiFrameImageHandles[frameIndex] = texture != nullptr ? handle : 0;
    }
    return texture.Get();
}

namespace
{
struct NativeBufferWrapSpec
{
    uint64_t handle = 0;
    uint64_t byteSize = 0;
    bool isVertexBuffer = false;
    bool isIndexBuffer = false;
    nvrhi::ResourceStates initialState = nvrhi::ResourceStates::Common;
    const char *debugName = nullptr;
};

void EnsureNativeBufferWrap(nvrhi::IDevice *device,
                            rhi::RhiFrameContext *frameContext,
                            nvrhi::BufferHandle &wrap,
                            uint64_t &cachedHandle,
                            const NativeBufferWrapSpec &spec)
{
    if (spec.handle == 0 || spec.byteSize == 0)
    {
        return;
    }
    if (wrap != nullptr && cachedHandle == spec.handle && wrap->getDesc().byteSize == spec.byteSize)
    {
        return;
    }
    if (wrap != nullptr && frameContext != nullptr)
    {
        frameContext->Retire(wrap);
    }

    nvrhi::BufferDesc desc;
    desc.byteSize = spec.byteSize;
    desc.isVertexBuffer = spec.isVertexBuffer;
    desc.isIndexBuffer = spec.isIndexBuffer;
    desc.initialState = spec.initialState;
    desc.keepInitialState = true;
    desc.debugName = spec.debugName;

    wrap = device->createHandleForNativeBuffer(
        nvrhi::ObjectTypes::VK_Buffer, nvrhi::Object(spec.handle), desc);
    cachedHandle = wrap != nullptr ? spec.handle : 0;
}
} // namespace

bool NvrhiFrameSkeleton::PrepareAndCopyRasterGeometry(
    nvrhi::ICommandList *commandList, uint32_t frameIndex, const SkyFrameInputs &sky)
{
    if (device == nullptr || commandList == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    EnsureNativeBufferWrap(device, frameContext, rasterVertexDeviceWrap, rasterVertexDeviceHandle,
                           { sky.rasterVertexDevice, sky.swapchainVertexStagingSize,
                             true, false, nvrhi::ResourceStates::VertexBuffer,
                             "RHI raster vertex device" });
    EnsureNativeBufferWrap(device, frameContext, rasterIndexDeviceWrap, rasterIndexDeviceHandle,
                           { sky.rasterIndexDevice, sky.swapchainIndexStagingSize,
                             false, true, nvrhi::ResourceStates::IndexBuffer,
                             "RHI raster index device" });
    EnsureNativeBufferWrap(device, frameContext, rasterParticlePointDeviceWrap, rasterParticlePointDeviceHandle,
                           { sky.rasterParticlePointDevice, sky.particlePointStagingSize,
                             true, false, nvrhi::ResourceStates::VertexBuffer,
                             "RHI raster particle point device" });

    EnsureNativeBufferWrap(device, frameContext, uiVertexStagingWraps[frameIndex], uiVertexStagingHandles[frameIndex],
                           { sky.swapchainVertexStaging, sky.swapchainVertexStagingSize,
                             false, false, nvrhi::ResourceStates::CopySource,
                             "RHI raster vertex staging" });
    EnsureNativeBufferWrap(device, frameContext, uiIndexStagingWraps[frameIndex], uiIndexStagingHandles[frameIndex],
                           { sky.swapchainIndexStaging, sky.swapchainIndexStagingSize,
                             false, false, nvrhi::ResourceStates::CopySource,
                             "RHI raster index staging" });
    EnsureNativeBufferWrap(device, frameContext, particlePointStagingWraps[frameIndex], particlePointStagingHandles[frameIndex],
                           { sky.particlePointGeometry, sky.particlePointStagingSize,
                             false, false, nvrhi::ResourceStates::CopySource,
                             "RHI particle point staging" });

    struct CopyEntry
    {
        nvrhi::IBuffer *dst;
        nvrhi::IBuffer *src;
        uint64_t copyBytes;
        uint64_t bufferSize;
        nvrhi::ResourceStates targetState;
    };

    const CopyEntry entries[3] = {
        { rasterVertexDeviceWrap.Get(), uiVertexStagingWraps[frameIndex].Get(),
          sky.rasterVertexCopyBytes, sky.swapchainVertexStagingSize,
          nvrhi::ResourceStates::VertexBuffer },
        { rasterIndexDeviceWrap.Get(), uiIndexStagingWraps[frameIndex].Get(),
          sky.rasterIndexCopyBytes, sky.swapchainIndexStagingSize,
          nvrhi::ResourceStates::IndexBuffer },
        { rasterParticlePointDeviceWrap.Get(), particlePointStagingWraps[frameIndex].Get(),
          sky.rasterParticlePointCopyBytes, sky.particlePointStagingSize,
          nvrhi::ResourceStates::VertexBuffer },
    };

    bool copied[3] = {};
    bool anyCopied = false;
    for (int i = 0; i < 3; i++)
    {
        const CopyEntry &e = entries[i];
        if (e.dst != nullptr && e.src != nullptr && e.copyBytes > 0 && e.bufferSize > 0)
        {
            const uint64_t bytes = std::min(e.copyBytes, e.bufferSize);
            commandList->copyBuffer(e.dst, 0, e.src, 0, bytes);
            copied[i] = true;
            anyCopied = true;
        }
    }

    if (anyCopied)
    {
        for (int i = 0; i < 3; i++)
        {
            if (copied[i])
            {
                commandList->setBufferState(entries[i].dst, entries[i].targetState);
            }
        }
        commandList->commitBarriers();
    }

    return rasterVertexDeviceWrap != nullptr && rasterIndexDeviceWrap != nullptr;
}

bool NvrhiFrameSkeleton::PrepareUiGeometry(uint32_t frameIndex, const SkyFrameInputs &sky)
{
    (void)sky;
    return frameIndex < MAX_FRAMES_IN_FLIGHT &&
           rasterVertexDeviceWrap != nullptr && rasterIndexDeviceWrap != nullptr;
}

void NvrhiFrameSkeleton::RenderUi(nvrhi::ICommandList *commandList, uint32_t frameIndex,
                                 const SkyFrameInputs &sky, nvrhi::ITexture *target, bool clearTarget)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT || target == nullptr)
    {
        return;
    }
    const bool drawUi = uiPass != nullptr && uiPass->IsCreated() && sky.uniform != nullptr &&
                        !sky.disableRasterization && sky.swapchainDrawCount > 0;
    if (!clearTarget && !drawUi)
    {
        return;
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_UI);
    if (clearTarget)
    {
        commandList->beginTrackingTextureState(target, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        commandList->clearTextureFloat(target, nvrhi::AllSubresources, nvrhi::Color(0.f, 0.f, 0.f, 1.f));
        commandList->setTextureState(target, nvrhi::AllSubresources, nvrhi::ResourceStates::UnorderedAccess);
        commandList->commitBarriers();
    }
    if (drawUi && PrepareUiGeometry(frameIndex, sky))
    {
        const ShGlobalUniform *uniform = sky.uniform->GetData();
        uiPass->SetGeometryBuffers(rasterVertexDeviceWrap, rasterIndexDeviceWrap);
        uiPass->Render(commandList, frameIndex, target, sky.upscaledWidth, sky.upscaledHeight,
                       sky.swapchainDraws, sky.swapchainDrawCount,
                       uniform->view, uniform->projection, sky.applyVertexColorGamma);
    }
    EndGpuPass(commandList, frameIndex, GPU_PASS_UI);
}

void NvrhiFrameSkeleton::RenderPostUi(nvrhi::ICommandList *commandList, uint32_t frameIndex, const SkyFrameInputs &sky)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        postEffectPass == nullptr || !postEffectPass->IsCreated() || sky.uniform == nullptr)
    {
        return;
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_POSTUI);
    postEffectPass->RenderPostUi(commandList, frameIndex, sky.framebuffers,
                                 sky.width, sky.height, sky.upscaledWidth, sky.upscaledHeight,
                                 sky.uniform->GetData()->time, worldUniformBuffer.Get(),
                                 sky.postEffectParams, sky.postEffectFrameId);
    EndGpuPass(commandList, frameIndex, GPU_PASS_POSTUI);
}

void NvrhiFrameSkeleton::RecordProceduralSkyPasses(nvrhi::ICommandList *pCommandList,
                                                   uint32_t frameIndex,
                                                   const ShGlobalUniform *pUniform,
                                                   const SkyFrameInputs &sky)
{
    if (proceduralSkyPass == nullptr || !proceduralSkyPass->IsCreated() ||
        pUniform == nullptr || pUniform->skyType != SKY_TYPE_PROCEDURAL)
    {
        return;
    }

    MaybeInvalidateProceduralSkyForSdrChange(pUniform);

    bool cloudsUpdated = false;
    uint32_t cloudFaceOffset = 0;
    uint32_t cloudFaceCount = RhiProceduralSkyPass::CUBEMAP_FACE_COUNT;
    const bool cloudsReady = cloudsPass != nullptr && cloudsPass->IsCreated();
    if (cloudsReady)
    {
        proceduralSkyPass->SetCloudNoise(cloudsPass->GetShapeNoiseTexture(),
                                         cloudsPass->GetDetailNoiseTexture(),
                                         cloudsPass->GetNoiseSampler(),
                                         cloudsPass->GetWeatherTexture());
    }
    if (cloudsReady && sky.cloudsLayer)
    {
        BeginGpuPass(pCommandList, frameIndex, GPU_PASS_CLOUDS);
        cloudsUpdated = cloudsPass->Render(pCommandList, frameIndex, sky.cloudsParams,
                                           sky.cloudsShadowParams, sky.cloudsQuality);
        EndGpuPass(pCommandList, frameIndex, GPU_PASS_CLOUDS);
        cloudFaceOffset = cloudsPass->GetLastUpdatedFaceOffset();
        cloudFaceCount = cloudsPass->GetLastUpdatedFaceCount();
        proceduralSkyPass->SetCloudLayer(cloudsPass->GetLayerTexture(), cloudsPass->GetLayerSampler());
        BindCloudShadowTargets(
            { rtDirectPass, rtIndirectPass, godRaysPass, lightShaftVolumePass, waterMurkPass },
            cloudsPass->GetShadowTexture(), cloudsPass->GetShadowSampler());
    }
    else
    {
        BindCloudShadowTargets(
            { rtDirectPass, rtIndirectPass, godRaysPass, lightShaftVolumePass, waterMurkPass },
            nullptr, nullptr);
    }

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_SKY);
    proceduralSkyPass->SetCosmicParams(sky.proceduralCosmicParams);
    proceduralSkyPass->Render(pCommandList, frameIndex, sky.proceduralSkyParams,
                              cloudsUpdated, cloudFaceOffset, cloudFaceCount);
    EndGpuPass(pCommandList, frameIndex, GPU_PASS_SKY);
}

void NvrhiFrameSkeleton::BeginFrameGenerationFrame()
{
    fgHudlessCapturedThisFrame = false;
    fgConfiguredThisFrame = false;
}

void NvrhiFrameSkeleton::ConfigureFrameGenerationForFrame(const Swapchain *pSwapchain,
                                                          bool interpolate,
                                                          bool resetHistory)
{
    fgConfiguredThisFrame = true;
    if (frameGeneration == nullptr || !frameGeneration->IsActive() ||
        pSwapchain == nullptr || !pSwapchain->IsFrameGenerationActive())
    {
        return;
    }

    const bool willCaptureHudless =
        interpolate && fgHudlessFramebuffers[fgHudlessSlot] != nullptr;
    const QrHdrDisplayStatus hdrStatus = pSwapchain->GetHdrDisplayStatus();
    FidelityFX::FrameGenerationConfigureParams fgCfg;
    fgCfg.swapchain     = pSwapchain->GetHandle();
    fgCfg.hudlessImage  = willCaptureHudless ? GetCurrentFgHudlessImage() : VK_NULL_HANDLE;
    fgCfg.hudlessFormat = GetFgHudlessFormat();
    fgCfg.width         = pSwapchain->GetWidth();
    fgCfg.height        = pSwapchain->GetHeight();
    fgCfg.interpolate   = interpolate;
    fgCfg.reset         = resetHistory;
    fgCfg.hdrActive     = hdrStatus.hdrActive != 0;
    fgCfg.hdrScRgb      = (hdrStatus.activeMode == QR_HDR_DISPLAY_MODE_SCRGB);
    fgCfg.minLuminance  = 0.0f;
    fgCfg.maxLuminance  = hdrStatus.peakBrightnessNits;
    frameGeneration->ConfigureForPresent(fgCfg);
}

void NvrhiFrameSkeleton::EnsureFrameGenerationConfiguredForFrame(const Swapchain *pSwapchain)
{
    if (!fgConfiguredThisFrame)
    {
        ConfigureFrameGenerationForFrame(pSwapchain, false, true);
    }
}

void NvrhiFrameSkeleton::PrepareFrameGenerationInputs(nvrhi::ICommandList *commandList,
                                                      uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      bool resetHistory)
{
    if (frameGeneration == nullptr || !frameGeneration->IsActive() ||
        sky.uniform == nullptr || sky.renderResolution == nullptr)
    {
        return;
    }

    const VkCommandBuffer nativeCmd = static_cast<VkCommandBuffer>(
        commandList->getNativeObject(nvrhi::ObjectTypes::VK_CommandBuffer).pointer);
    if (nativeCmd == VK_NULL_HANDLE)
    {
        return;
    }

    const ShGlobalUniform *uniform = sky.uniform->GetData();
    FidelityFX::FrameGenerationPrepareParams fgPrep;
    fgPrep.cmd = nativeCmd;
    fgPrep.frameIndex = frameIndex;
    fgPrep.pFramebuffers = sky.framebuffers;
    fgPrep.pRenderResolution = sky.renderResolution;
    fgPrep.jitterOffset = QrFloat2D{ sky.jitter[0], sky.jitter[1] };
    fgPrep.timeDelta = uniform->timeDelta;
    fgPrep.nearPlane = sky.cameraNear;
    fgPrep.farPlane = sky.cameraFar;
    fgPrep.fovVerticalRad = sky.fovYRadians;
    fgPrep.resetAccumulation = resetHistory;
    // invView is column-major 4x4: col 0 = right, col 1 = up, col 2 = -forward, col 3 = position
    fgPrep.cameraRight[0]    = uniform->invView[0];
    fgPrep.cameraRight[1]    = uniform->invView[1];
    fgPrep.cameraRight[2]    = uniform->invView[2];
    fgPrep.cameraUp[0]       = uniform->invView[4];
    fgPrep.cameraUp[1]       = uniform->invView[5];
    fgPrep.cameraUp[2]       = uniform->invView[6];
    fgPrep.cameraForward[0]  = -uniform->invView[8];
    fgPrep.cameraForward[1]  = -uniform->invView[9];
    fgPrep.cameraForward[2]  = -uniform->invView[10];
    fgPrep.cameraPosition[0] = uniform->invView[12];
    fgPrep.cameraPosition[1] = uniform->invView[13];
    fgPrep.cameraPosition[2] = uniform->invView[14];
    commandList->commitBarriers();
    frameGeneration->PrepareFrame(fgPrep);
}

void NvrhiFrameSkeleton::CaptureFrameGenerationHudless(nvrhi::ICommandList *commandList,
                                                       uint32_t frameIndex,
                                                       const SkyFrameInputs &sky,
                                                       nvrhi::ITexture *hudlessAlbedo)
{
    if (frameGeneration == nullptr || !frameGeneration->IsActive() || sky.renderUiOnly ||
        sky.disableFrameGeneration || fgHudlessFramebuffers[fgHudlessSlot] == nullptr ||
        hudlessAlbedo == nullptr)
    {
        return;
    }

    nvrhi::ITexture *hudlessTarget = fgHudlessTextures[fgHudlessSlot].Get();
    if (hudlessTarget == nullptr ||
        !PreparePresentBindingSet(frameIndex, hudlessAlbedo, presentDirectDummyTexture.Get()))
    {
        return;
    }

    RhiPresentParams presentParams = PRESENT_PARAMS;
    FillPresentHdrParams(pipelineColorFormat, true, false, true, sky.hdrPaperWhiteNits, presentParams);
    rhi::writeBuffer(commandList, presentParamsBuffer, &presentParams, sizeof(presentParams));
    if (commandList->getTextureSubresourceState(hudlessAlbedo, 0, 0) == nvrhi::ResourceStates::Unknown)
    {
        commandList->beginTrackingTextureState(hudlessAlbedo, nvrhi::AllSubresources,
                                               nvrhi::ResourceStates::UnorderedAccess);
    }
    commandList->setTextureState(hudlessTarget, nvrhi::AllSubresources,
                                 nvrhi::ResourceStates::RenderTarget);
    nvrhi::GraphicsState state;
    state.pipeline = pipeline;
    state.framebuffer = fgHudlessFramebuffers[fgHudlessSlot];
    state.viewport.addViewportAndScissorRect(nvrhi::Viewport(
        float(hudlessTarget->getDesc().width), float(hudlessTarget->getDesc().height)));
    state.addBindingSet(presentBindingSets[frameIndex]);
    commandList->setGraphicsState(state);
    nvrhi::DrawArguments args;
    args.vertexCount = 3;
    commandList->draw(args);
    fgHudlessCapturedThisFrame = true;
    commandList->setTextureState(hudlessTarget, nvrhi::AllSubresources,
                                 nvrhi::ResourceStates::ShaderResource);
    commandList->setTextureState(hudlessAlbedo, nvrhi::AllSubresources,
                                 nvrhi::ResourceStates::UnorderedAccess);
    commandList->commitBarriers();
}

void NvrhiFrameSkeleton::RecordComposeAndPost(nvrhi::ICommandList *commandList,
                                              const Swapchain *pSwapchain,
                                              uint32_t frameIndex,
                                              const SkyFrameInputs &sky,
                                              bool filterEnabled,
                                              bool resetHistory)
{
    RecordComposePass(commandList, frameIndex, sky, filterEnabled);
    RecordUpscale(commandList, frameIndex, sky, resetHistory);
    const bool interpolateFg = !sky.renderUiOnly && !sky.disableFrameGeneration;
    ConfigureFrameGenerationForFrame(pSwapchain, interpolateFg, resetHistory);
    if (interpolateFg)
    {
        PrepareFrameGenerationInputs(commandList, frameIndex, sky, resetHistory);
    }
    ResetPostEffectLastOutput(postEffectPass, frameIndex);
    RecordPostEffects(commandList, frameIndex, sky);
    nvrhi::ITexture *const composeOrPostTexture =
        ResolvePostOrComposeTexture(postEffectPass, rtComposePass, frameIndex);
    if (interpolateFg)
    {
        CaptureFrameGenerationHudless(commandList, frameIndex, sky, composeOrPostTexture);
    }
    RenderUi(commandList, frameIndex, sky, composeOrPostTexture);
    RenderPostUi(commandList, frameIndex, sky);
}

void NvrhiFrameSkeleton::RecordComposePass(nvrhi::ICommandList *commandList,
                                           uint32_t frameIndex,
                                           const SkyFrameInputs &sky,
                                           bool filterEnabled)
{
    const ShGlobalUniform *uniform = sky.uniform != nullptr ? sky.uniform->GetData() : nullptr;
    const bool hasGpuParticles = HasActiveGpuParticles(sky);
    const bool hasLegacySmoke = HasLegacySmokeDraws(frameIndex, sky);
    const bool overlayRuns = (HasAnyRasterOverlayDraws(sky, hasLegacySmoke) || hasGpuParticles) &&
                             rasterOverlayPass != nullptr && rasterOverlayPass->IsCreated() && uniform != nullptr;

    BeginGpuPass(commandList, frameIndex, GPU_PASS_COMPOSE);

    std::function<void(nvrhi::ICommandList *)> overlayCallback;
    if (overlayRuns)
    {
        ConfigureGpuParticleOverlay(frameIndex, sky, hasGpuParticles);
        overlayCallback = [this, frameIndex, &sky, hasLegacySmoke](nvrhi::ICommandList *pOverlayList)
        {
            InvokeComposeRasterOverlay(pOverlayList, frameIndex, sky, hasLegacySmoke);
        };
    }

    RhiRtComposePass::RenderInputs composeInputs;
    composeInputs.pCommandList = commandList;
    composeInputs.frameIndex = frameIndex;
    composeInputs.pFramebuffers = sky.framebuffers;
    composeInputs.pOccluderDepth = GetPrimaryOccluderDepth(frameIndex);
    composeInputs.width = sky.width;
    composeInputs.height = sky.height;
    composeInputs.upscaledWidth = sky.upscaledWidth;
    composeInputs.upscaledHeight = sky.upscaledHeight;
    composeInputs.filterEnabled = filterEnabled;
    composeInputs.sssBlurEnabled = ComputeComposeSssBlurEnabled(
        accelStructs, surfaceStainPass, frameIndex, sky.surfaceStains.cpuStainCount);
    composeInputs.glassBlurEnabled = ComputeGlassBlurEnabled(uniform, filterEnabled, accelStructs);
    composeInputs.skipExposureHistogram = (sky.tonemapType == QR_TONEMAP_MODE_SDR);
    composeInputs.coreQ2Rtx = (uniform != nullptr && uniform->coreQ2RTX != 0u);
    composeInputs.debugShowActive = (uniform != nullptr && uniform->debugShowFlags != 0u);
    if (rtPrimaryPass != nullptr && rtPrimaryPass->IsCreated())
    {
        composeInputs.pReflRefrActiveTiles = rtPrimaryPass->GetReflRefrActiveTilesBuffer(frameIndex);
        composeInputs.pReflRefrIndirectArgs = rtPrimaryPass->GetReflRefrIndirectArgsBuffer(frameIndex);
    }
    composeInputs.pUniformBuffer = worldUniformBuffer.Get();
    composeInputs.postEffectParams = sky.postEffectParams;
    composeInputs.pDistortionPrimitives = sky.distortionPrimitives;
    composeInputs.distortionPrimitiveCount = sky.distortionPrimitiveCount;
    FillComposeUniformTimingAndCamera(composeInputs, uniform, sky);
    composeInputs.hdrDisplayPeakRatio = ComputeHdrDisplayPeakRatio(sky);
    composeInputs.pfnRasterOverlay = overlayCallback;
    composeInputs.timerSink = MakeSubpassTimerSink(frameIndex, false);

    PrepareComposeIdTech8Gi(commandList, frameIndex, uniform);

    rtComposePass->Render(composeInputs);
    if (rasterOverlayPass != nullptr)
    {
        rasterOverlayPass->SetCustomOverlayCallback({});
    }
    EndGpuPass(commandList, frameIndex, GPU_PASS_COMPOSE);
}

nvrhi::ITexture *NvrhiFrameSkeleton::GetReactiveMaskForUpscale(uint32_t frameIndex) const
{
    if (distortionPass != nullptr)
    {
        if (nvrhi::ITexture *pMask = distortionPass->GetReactiveMaskTexture(frameIndex))
        {
            return pMask;
        }
    }
    return rtComposePass != nullptr ? rtComposePass->GetSplitReactiveMaskTexture(frameIndex) : nullptr;
}

void NvrhiFrameSkeleton::RecordUpscale(nvrhi::ICommandList *commandList,
                                       uint32_t frameIndex,
                                       const SkyFrameInputs &sky,
                                       bool resetHistory)
{
    const ShGlobalUniform *uniform = sky.uniform != nullptr ? sky.uniform->GetData() : nullptr;

    if (sky.renderResolution != nullptr && sky.renderResolution->IsNvDlssEnabled() && !warnedDlssFallback)
    {
        warnedDlssFallback = true;
        print("Warning: RHI: DLSS is not implemented on the RHI path yet; a DLSS-selected "
              "frame is upscaled by the TAAU instead (deferred, RhiFsrPass.h)");
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_UPSCALE);

    nvrhi::ITexture *pReactiveMask = GetReactiveMaskForUpscale(frameIndex);
    bool upscaledByFsr = false;

    if (fsrPass != nullptr && fsrPass->IsCreated() && sky.renderResolution != nullptr &&
        uniform != nullptr && sky.renderResolution->IsAmdFsrEnabled())
    {
        RhiFsrPass::RenderParams fsrParams;
        fsrParams.pCommandList = commandList;
        fsrParams.frameIndex = frameIndex;
        fsrParams.pFramebuffers = sky.framebuffers;
        fsrParams.pRenderResolution = sky.renderResolution;
        fsrParams.jitterOffset = QrFloat2D{ sky.jitter[0], sky.jitter[1] };
        fsrParams.timeDelta = uniform->timeDelta;
        fsrParams.nearPlane = sky.cameraNear;
        fsrParams.farPlane = sky.cameraFar;
        fsrParams.fovVerticalRad = sky.fovYRadians;
        fsrParams.resetAccumulation = ShouldResetFsrHistory(uniform, resetHistory);
        fsrParams.pReactiveMask = pReactiveMask;

        upscaledByFsr = fsrPass->Render(fsrParams);

        if (upscaledByFsr)
        {
            if (nvrhi::ITexture *upscaledTarget = rtComposePass->GetUpscaledTexture(frameIndex))
            {
                commandList->beginTrackingTextureState(upscaledTarget, nvrhi::AllSubresources,
                                                       nvrhi::ResourceStates::UnorderedAccess);
            }
        }
    }

    if (!upscaledByFsr)
    {
        RhiRtComposePass::TaauRenderInputs taauInputs;
        taauInputs.pCommandList = commandList;
        taauInputs.frameIndex = frameIndex;
        taauInputs.pFramebuffers = sky.framebuffers;
        taauInputs.width = sky.width;
        taauInputs.height = sky.height;
        taauInputs.upscaledWidth = sky.upscaledWidth;
        taauInputs.upscaledHeight = sky.upscaledHeight;
        taauInputs.pUniformBuffer = worldUniformBuffer.Get();
        taauInputs.pReactiveMask = pReactiveMask;
        rtComposePass->RenderTaaU(taauInputs);
    }

    EndGpuPass(commandList, frameIndex, GPU_PASS_UPSCALE);
}

void NvrhiFrameSkeleton::RecordMotionBlur(nvrhi::ICommandList *commandList,
                                          uint32_t frameIndex,
                                          const SkyFrameInputs &sky)
{
    if (motionBlurPass == nullptr || !motionBlurPass->IsCreated())
    {
        return;
    }

    RhiMotionBlurPass::RenderInputs mbInputs;
    mbInputs.frameIndex = frameIndex;
    mbInputs.pFramebuffers = sky.framebuffers;
    mbInputs.renderWidth = sky.width;
    mbInputs.renderHeight = sky.height;
    mbInputs.upscaledWidth = sky.upscaledWidth;
    mbInputs.upscaledHeight = sky.upscaledHeight;
    mbInputs.pUniformBuffer = worldUniformBuffer.Get();
    mbInputs.settings = BuildMotionBlurSettings(sky.postEffectParams.pMotionBlur);
    motionBlurPass->Render(commandList, mbInputs);
}

void NvrhiFrameSkeleton::RecordPostEffects(nvrhi::ICommandList *commandList,
                                             uint32_t frameIndex,
                                             const SkyFrameInputs &sky)
{
    const ShGlobalUniform *uniform = sky.uniform != nullptr ? sky.uniform->GetData() : nullptr;
    if (uniform == nullptr)
    {
        return;
    }

    const bool motionBlurReady = motionBlurPass != nullptr && motionBlurPass->IsCreated();
    const bool postEffectReady = postEffectPass != nullptr && postEffectPass->IsCreated();
    if (!motionBlurReady && !postEffectReady)
    {
        return;
    }

    BeginGpuPass(commandList, frameIndex, GPU_PASS_POST);
    RecordMotionBlur(commandList, frameIndex, sky);

    if (postEffectReady)
    {
        RhiPostEffectPass::RenderInputs peInputs;
        peInputs.pCommandList = commandList;
        peInputs.frameIndex = frameIndex;
        peInputs.pFramebuffers = sky.framebuffers;
        peInputs.renderWidth = sky.width;
        peInputs.renderHeight = sky.height;
        peInputs.upscaledWidth = sky.upscaledWidth;
        peInputs.upscaledHeight = sky.upscaledHeight;
        peInputs.currentTime = uniform->time;
        peInputs.pUniformBuffer = worldUniformBuffer.Get();
        peInputs.params = sky.postEffectParams;
        peInputs.sharpenTechnique = sky.renderResolution != nullptr
            ? sky.renderResolution->GetSharpeningTechnique()
            : QR_RENDER_SHARPEN_TECHNIQUE_NONE;
        peInputs.cameraMediaType = uniform->cameraMediaType;
        peInputs.timerSink = MakeSubpassTimerSink(frameIndex, false);
        peInputs.allowPongOutput = (sky.postEffectParams.pWipe == nullptr);
        postEffectPass->Render(peInputs);
    }

    EndGpuPass(commandList, frameIndex, GPU_PASS_POST);
}

void NvrhiFrameSkeleton::ReleaseOptionalEffectTargets()
{
    if (bloomPass != nullptr)
    {
        bloomPass->ReleaseTargets();
    }

    if (distortionPass != nullptr)
    {
        distortionPass->ReleaseTargets();
    }

    if (motionBlurPass != nullptr)
    {
        motionBlurPass->ReleaseTargets();
    }

    if (idTech8GiPass != nullptr)
    {
        idTech8GiPass->ReleaseTargets();
    }

    if (waterCausticsPass != nullptr)
    {
        waterCausticsPass->ReleaseTargets();
    }

    if (waterMurkPass != nullptr)
    {
        waterMurkPass->ReleaseTargets();
    }
}

bool NvrhiFrameSkeleton::PrepareWorld(uint32_t frameIndex, const SkyFrameInputs &sky)
{
    // A frame without the engine objects, or a frame whose framebuffers are not there yet, is not
    // a failure: the world simply waits for a later frame to bring them.
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT ||
        skyPass == nullptr || sky.framebuffers == nullptr ||
        sky.uniform == nullptr || sky.tonemapping == nullptr)
    {
        return false;
    }

    if (!worldBuffersWrapped)
    {
        // What the two wraps have to declare, measured in the pinned NVRHI:
        //  - the world shader's set 1 is a BindingLayoutItem::ConstantBuffer, and the validation
        //    device refuses such a binding on a buffer whose desc lacks isConstantBuffer
        //    (validation-device.cpp:1717-1723) and on a volatile one (:1725-1730); a volatile wrap
        //    would also become a dynamic-offset binding (nvrhi.h:2311-2318), which the static
        //    layout item cannot take;
        //  - set 2 is a StructuredBuffer_SRV, and the same validation refuses a wrap with
        //    structStride == 0 (:1693-1699); the backend asserts the same condition when the
        //    binding set is created (vulkan-resource-bindings.cpp:535-536).
        // Both descs declare the state the engine buffer really rests in, so the automatic-barrier
        // pass neither reports an unknown prior state on the first use (state-tracking.cpp:290-297)
        // nor emits a transition on a plain bind: the uniform is read as a uniform buffer, the
        // tonemapping buffer as a storage buffer. keepInitialState makes the claim stand for every
        // command list.
        nvrhi::BufferDesc uniformDesc;
        uniformDesc.byteSize = sizeof(ShGlobalUniform);
        uniformDesc.isConstantBuffer = true;
        uniformDesc.initialState = nvrhi::ResourceStates::ConstantBuffer;
        uniformDesc.keepInitialState = true;
        uniformDesc.debugName = "RHI world uniform (GlobalUniform wrap)";

        worldUniformBuffer = device->createHandleForNativeBuffer(
            nvrhi::ObjectTypes::VK_Buffer,
            nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sky.uniform->GetBuffer()))),
            uniformDesc);

        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
        {
            nvrhi::BufferDesc tonemappingDesc;
            tonemappingDesc.byteSize = sky.tonemapping->GetElementSize();
            tonemappingDesc.structStride = sky.tonemapping->GetElementSize();
            tonemappingDesc.initialState = nvrhi::ResourceStates::ShaderResource;
            tonemappingDesc.keepInitialState = true;
            tonemappingDesc.debugName = "RHI world tonemapping wrap " + std::to_string(i);

            worldTonemappingBuffers[i] = device->createHandleForNativeBuffer(
                nvrhi::ObjectTypes::VK_Buffer,
                nvrhi::Object(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(sky.tonemapping->GetBuffer(i)))),
                tonemappingDesc);
        }

        if (worldUniformBuffer == nullptr ||
            worldTonemappingBuffers[0] == nullptr || worldTonemappingBuffers[1] == nullptr)
        {
            print("Warning: RHI: failed to wrap the world uniform/tonemapping buffers, the rasterized world is skipped");
            worldCreationFailed = true;
            return false;
        }

        worldBuffersWrapped = true;
    }

    // The engine handles of this frame are only the seeds: the pass re-reads the same accessors in
    // every Prepare, so a later engine framebuffer re-create is picked up without a second
    // CreateWorld. The raw pointers the pass's array parameter needs are built from the handles
    // above, which stay the owners.
    nvrhi::IBuffer *tonemappingBuffers[MAX_FRAMES_IN_FLIGHT];
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        tonemappingBuffers[i] = worldTonemappingBuffers[i].Get();
    }

    if (!skyPass->CreateWorld(worldUniformBuffer.Get(), tonemappingBuffers,
                              sky.framebuffers->GetScreenEmissionHandles(frameIndex),
                              sky.framebuffers->GetPrimaryToReflRefrHandles(frameIndex)))
    {
        // CreateWorld logged the reason; every failure it reports is permanent.
        worldCreationFailed = true;
        return false;
    }

    return true;
}

nvrhi::Format NvrhiFrameSkeleton::ConvertSurfaceFormat(VkFormat format)
{
    switch (format)
    {
        case VK_FORMAT_R8G8B8A8_UNORM:
            return nvrhi::Format::RGBA8_UNORM;
        case VK_FORMAT_B8G8R8A8_UNORM:
            return nvrhi::Format::BGRA8_UNORM;
        case VK_FORMAT_R8G8B8A8_SRGB:
            return nvrhi::Format::SRGBA8_UNORM;
        case VK_FORMAT_B8G8R8A8_SRGB:
            return nvrhi::Format::SBGRA8_UNORM;
        case VK_FORMAT_A2B10G10R10_UNORM_PACK32:
            return nvrhi::Format::R10G10B10A2_UNORM;
        case VK_FORMAT_R16G16B16A16_SFLOAT:
            return nvrhi::Format::RGBA16_FLOAT;
        default:
            return nvrhi::Format::UNKNOWN;
    }
}

bool NvrhiFrameSkeleton::LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result)
{
    const std::string path = shaderFolderPath + pFileName;

    // The helper stays silent about a missing or unreadable blob, so that this class keeps its own
    // warning and its 'unavailable' path (RhiPipeline.h).
    result = rhi::loadShader(device, path, type, pFileName);
    if (result == nullptr)
    {
        print(("Warning: RHI: cannot load the frame skeleton shader \"" + path + "\"").c_str());
        return false;
    }

    return true;
}

bool NvrhiFrameSkeleton::CreatePassResources()
{
    // The four bindings of the present, at the NVRHI slots whose Vulkan binding numbers the shader
    // spells [[vk::binding(...)]] for: the constant buffer at 256, the ALBEDO texture at 0 and its
    // sampler at 128, and the storage image of the direct term at 384 - the default offset of an
    // unordered-access view of slot 0 (nvrhi.h:2066-2072; the slot-to-binding rule is documented in
    // RhiPipeline.h). The layout becomes descriptor set 0, the only set RhiPresent.frag declares.
    const nvrhi::BindingLayoutItem layoutItems[] =
    {
        nvrhi::BindingLayoutItem::VolatileConstantBuffer(0),
        nvrhi::BindingLayoutItem::Texture_SRV(0),
        nvrhi::BindingLayoutItem::Sampler(0),
        nvrhi::BindingLayoutItem::Texture_UAV(0),
    };

    bindingLayout = rhi::createBindingLayout(device, layoutItems, "RhiPresent bindings");
    if (bindingLayout == nullptr)
    {
        print("Warning: RHI: failed to create the present binding layout");
        return false;
    }

    // Per-frame contents, so the buffer is volatile: NVRHI allocates PRESENT_PARAMS_VERSIONS copies
    // of it and its state tracker skips volatile buffers entirely, which is the canonical shape of
    // nvrhi::CreateVolatileConstantBufferDesc (third_party/nvrhi/src/common/utils.cpp). A write is
    // only allowed after the command list has been opened, and every presented frame writes one
    // version.
    nvrhi::BufferDesc bufferDesc;
    bufferDesc.byteSize = sizeof(RhiPresentParams);
    bufferDesc.isConstantBuffer = true;
    bufferDesc.isVolatile = true;
    bufferDesc.maxVersions = PRESENT_PARAMS_VERSIONS;

    presentParamsBuffer = rhi::createBuffer(device, bufferDesc, "RhiPresent params");
    if (presentParamsBuffer == nullptr)
    {
        print("Warning: RHI: failed to create the present constant buffer");
        return false;
    }

    // The sampler of the present: the ALBEDO render image can be smaller than the swapchain (the
    // engine's resolution modes render below the window size by default), so the present magnifies
    // it. Linear minification/magnification and clamp on all axes are nvrhi::SamplerDesc's defaults
    // (nvrhi.h:1333-1338) and the shape of the engine's own bilinear sampler
    // (SamplerManager.cpp:89-92). The shader's sample is an explicit LOD 0, so the mip mode only
    // stays consistent with the engine's linear mip mode.
    nvrhi::SamplerDesc samplerDesc;
    samplerDesc.setAllFilters(true);
    samplerDesc.setAllAddressModes(nvrhi::SamplerAddressMode::Clamp);

    presentSampler = rhi::createSampler(device, samplerDesc, "RhiPresent sampler");
    if (presentSampler == nullptr)
    {
        print("Warning: RHI: failed to create the present sampler");
        return false;
    }

    nvrhi::TextureDesc dummyDesc;
    dummyDesc.dimension = nvrhi::TextureDimension::Texture2D;
    dummyDesc.format = nvrhi::Format::R32_UINT;
    dummyDesc.width = 1;
    dummyDesc.height = 1;
    dummyDesc.mipLevels = 1;
    dummyDesc.isShaderResource = false;
    dummyDesc.isUAV = true;
    dummyDesc.initialState = nvrhi::ResourceStates::UnorderedAccess;
    dummyDesc.keepInitialState = true;
    dummyDesc.debugName = "RhiPresent direct dummy";

    presentDirectDummyTexture = rhi::createTexture(device, dummyDesc, dummyDesc.debugName);
    if (presentDirectDummyTexture == nullptr)
    {
        print("Warning: RHI: failed to create the present direct dummy texture");
        return false;
    }
    presentDirectDummyCleared = false;

    return true;
}

nvrhi::ITexture *NvrhiFrameSkeleton::ResolvePresentDirectTexture(uint32_t frameIndex, const SkyFrameInputs &sky)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        assert(false);
        return nullptr;
    }

    if (sky.framebuffers == nullptr || sky.width == 0 || sky.height == 0)
    {
        return nullptr;
    }

    const auto [image, view, format] = sky.framebuffers->GetImageHandles(FB_IMAGE_INDEX_UNFILTERED_DIRECT, frameIndex);
    const uint64_t handle = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image));

    if (handle == 0)
    {
        if (!warnedMissingDirect)
        {
            warnedMissingDirect = true;
            print("Warning: RHI: the present has no direct-lighting image, the frame is left untouched");
        }
        return nullptr;
    }

    if (presentDirectTextures[frameIndex] == nullptr || presentDirectImageHandles[frameIndex] != handle ||
        presentDirectTextures[frameIndex]->getDesc().width != sky.width ||
        presentDirectTextures[frameIndex]->getDesc().height != sky.height)
    {
        // The image is new or the engine re-created its framebuffers (the same point at which the
        // sky pass re-wraps ALBEDO): the previous wrap goes through the retire queue, and the new
        // one is announced to the present's list by Render.
        if (presentDirectTextures[frameIndex] != nullptr && frameContext != nullptr)
        {
            frameContext->Retire(presentDirectTextures[frameIndex]);
        }

        presentDirectTextures[frameIndex] = rhi::wrapEngineStorageImage(
            device, handle,
            static_cast<uint64_t>(reinterpret_cast<uintptr_t>(view)), format,
            sky.width, sky.height,
            "RhiPresent direct image frame " + std::to_string(frameIndex));
        presentDirectImageHandles[frameIndex] = handle;

        if (presentDirectTextures[frameIndex] == nullptr)
        {
            if (!warnedMissingDirect)
            {
                warnedMissingDirect = true;
                print("Warning: RHI: failed to wrap the direct-lighting image, the frame is left untouched");
            }
            return nullptr;
        }
    }

    return presentDirectTextures[frameIndex].Get();
}

bool NvrhiFrameSkeleton::PreparePresentBindingSet(uint32_t frameIndex, nvrhi::ITexture *albedo,
                                                  nvrhi::ITexture *directTexture)
{
    if (frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        assert(false);
        return false;
    }

    // The set references the slot's ALBEDO wrap and its direct-term image, so it follows both: the
    // sky pass replaces the ALBEDO wrap when the engine re-creates its framebuffers, and
    // ResolvePresentDirectTexture replaces the direct wrap at the same point. A set built for a
    // replaced wrap would sample an image that is on its way out.
    if (presentBindingSets[frameIndex] != nullptr &&
        presentAlbedoTextures[frameIndex].Get() == albedo &&
        presentDirectSetTextures[frameIndex].Get() == directTexture)
    {
        return true;
    }

    nvrhi::BindingSetDesc setDesc;
    setDesc.addItem(nvrhi::BindingSetItem::ConstantBuffer(0, presentParamsBuffer));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_SRV(0, albedo));
    setDesc.addItem(nvrhi::BindingSetItem::Sampler(0, presentSampler));
    setDesc.addItem(nvrhi::BindingSetItem::Texture_UAV(0, directTexture));

    nvrhi::BindingSetHandle bindingSet = device->createBindingSet(setDesc, bindingLayout);
    if (bindingSet == nullptr)
    {
        print("Warning: RHI: failed to create the present binding set");
        return false;
    }

    // Anything a recorded list may still reference has to go through the frame context's retire
    // queue (RhiFrameContext.h): the old set and the texture handles it held are released only after
    // the queue finished the submission that could still use them.
    if (frameContext != nullptr)
    {
        if (presentBindingSets[frameIndex] != nullptr)
        {
            frameContext->Retire(presentBindingSets[frameIndex]);
        }

        if (presentAlbedoTextures[frameIndex] != nullptr)
        {
            frameContext->Retire(presentAlbedoTextures[frameIndex]);
        }

        if (presentDirectSetTextures[frameIndex] != nullptr)
        {
            frameContext->Retire(presentDirectSetTextures[frameIndex]);
        }
    }

    presentBindingSets[frameIndex] = std::move(bindingSet);
    presentAlbedoTextures[frameIndex] = albedo;
    presentDirectSetTextures[frameIndex] = directTexture;
    return true;
}

bool NvrhiFrameSkeleton::CreatePipeline(nvrhi::Format colorFormat)
{
    nvrhi::GraphicsPipelineDesc desc;
    desc.setVertexShader(vertexShader);
    desc.setPixelShader(pixelShader);
    desc.primType = nvrhi::PrimitiveType::TriangleList;
    // One layout, the present's own set 0. RhiPresent.frag declares no bindless table, so the
    // pipeline of the checkerboard (which carried the shared table as its second set) is gone.
    desc.addBindingLayout(bindingLayout);

    // The fullscreen triangle is drawn in clip space, without any vertex buffer.
    desc.renderState.rasterState.cullMode = nvrhi::RasterCullMode::None;
    desc.renderState.rasterState.depthClipEnable = true;
    desc.renderState.depthStencilState.disableDepthTest();
    desc.renderState.depthStencilState.disableDepthWrite();

    nvrhi::FramebufferInfo framebufferInfo;
    framebufferInfo.addColorFormat(colorFormat);

    pipeline = rhi::createGraphicsPipeline(device, desc, framebufferInfo, "RhiPresent pipeline");
    if (pipeline == nullptr)
    {
        print("Warning: RHI: failed to create the frame skeleton pipeline");
        return false;
    }

    pipelineColorFormat = colorFormat;
    return true;
}

void NvrhiFrameSkeleton::CreateFrameGenerationHudlessResources(const Swapchain *pSwapchain)
{
    fgHudlessVkFormat = pSwapchain->GetSurfaceFormat();
    if (!pSwapchain->IsFrameGenerationActive())
    {
        return;
    }

    nvrhi::TextureDesc hudlessDesc;
    hudlessDesc.width = pSwapchain->GetWidth();
    hudlessDesc.height = pSwapchain->GetHeight();
    hudlessDesc.format = pipelineColorFormat;
    hudlessDesc.isRenderTarget = true;
    hudlessDesc.isUAV = false;
    hudlessDesc.initialState = nvrhi::ResourceStates::ShaderResource;
    hudlessDesc.keepInitialState = true;
    hudlessDesc.debugName = "FG HUDLessColor";
    for (uint32_t slot = 0; slot < 4; slot++)
    {
        fgHudlessTextures[slot] = device->createTexture(hudlessDesc);
        if (fgHudlessTextures[slot] != nullptr)
        {
            fgHudlessVkImages[slot] = static_cast<VkImage>(
                fgHudlessTextures[slot]->getNativeObject(nvrhi::ObjectTypes::VK_Image).pointer);
            nvrhi::FramebufferDesc fbDesc;
            fbDesc.addColorAttachment(fgHudlessTextures[slot]);
            fgHudlessFramebuffers[slot] = device->createFramebuffer(fbDesc);
        }
    }
    fgHudlessSlot = 0;
}

bool NvrhiFrameSkeleton::CreateSwapchainResources(const Swapchain *pSwapchain)
{
    nvrhi::TextureDesc textureDesc;
    textureDesc.width = pSwapchain->GetWidth();
    textureDesc.height = pSwapchain->GetHeight();
    textureDesc.dimension = nvrhi::TextureDimension::Texture2D;
    textureDesc.format = pipelineColorFormat;
    textureDesc.mipLevels = 1;
    textureDesc.arraySize = 1;
    textureDesc.sampleCount = 1;
    textureDesc.isRenderTarget = true;
    textureDesc.debugName = "Swapchain image (RHI frame skeleton)";

    CreateFrameGenerationHudlessResources(pSwapchain);

    std::vector<nvrhi::TextureHandle> newTextures;
    std::vector<nvrhi::FramebufferHandle> newFramebuffers;
    const uint32_t imageCount = pSwapchain->GetImageCount();
    newTextures.reserve(imageCount);
    newFramebuffers.reserve(imageCount);

    for (uint32_t i = 0; i < imageCount; i++)
    {
        const VkImage image = pSwapchain->GetImage(i);

        const nvrhi::Object nativeImage(static_cast<uint64_t>(reinterpret_cast<uintptr_t>(image)));

        nvrhi::TextureHandle texture =
            device->createHandleForNativeTexture(nvrhi::ObjectTypes::VK_Image, nativeImage, textureDesc);

        if (texture == nullptr)
        {
            print("Warning: RHI: failed to wrap a swapchain image");
            return false;
        }

        nvrhi::FramebufferDesc framebufferDesc;

        framebufferDesc.addColorAttachment(texture);

        nvrhi::FramebufferHandle framebuffer = device->createFramebuffer(framebufferDesc);
        if (framebuffer == nullptr)
        {
            print("Warning: RHI: failed to create a framebuffer for a swapchain image");
            return false;
        }

        newTextures.push_back(std::move(texture));
        newFramebuffers.push_back(std::move(framebuffer));
    }

    {
        std::lock_guard<std::mutex> lock(readbackMutex);
        swapchainTextures = std::move(newTextures);
        swapchainFramebuffers = std::move(newFramebuffers);
    }

    return true;
}

void NvrhiFrameSkeleton::ReleaseFramebufferTargets()
{
    if (device != nullptr)
    {
        // The passes and present sets wrap Framebuffers images; wait before dropping them ahead
        // of Framebuffers::PrepareForSize or destructor teardown.
        device->waitForIdle();
    }
    pendingHistoryReset = true;
    parallelWarmFramesRemaining = MAX_FRAMES_IN_FLIGHT;

    // The sky pass wraps the engine's ALBEDO images and keeps one wrapped target per frame slot.
    // Dropping them here is what lets the engine destroy and re-create its framebuffers, and the
    // next Render re-wraps the new images. The releases go through the frame context's retire queue.
    if (skyPass != nullptr)
    {
        skyPass->ReleaseTargets();
    }

    // The primary ray-tracing pass wraps the engine's 26 checkerboard G-buffer images and keeps its
    // own per-slot wraps and sets over them, so it drops them here for the same reason as the two
    // passes above.
    if (rtPrimaryPass != nullptr)
    {
        rtPrimaryPass->ReleaseTargets();
    }

    // The direct-lighting pass wraps its twelve set-1 images kept alongside their light-buffer
    // wraps, so it drops them here for the same reason. The light buffers themselves outlive a
    // resize; the next Render re-wraps them.
    if (rtDirectPass != nullptr)
    {
        rtDirectPass->ReleaseTargets();
    }

    // The compose pass wraps the framebuffer images it reads and writes (and its composition
    // stand-ins) and keeps the FINAL wrap the present borrows when it ran, so it drops them here as
    // well.
    if (rtComposePass != nullptr)
    {
        rtComposePass->ReleaseTargets();
    }

    ReleaseOptionalEffectTargets();

    // The god-rays pass wraps the eight engine images it reads and writes (63/64 among them) and
    // keeps its per-slot wraps and sets over them, so it drops them here as well; the shadow map and
    // the blue-noise wrap are not framebuffer images and stay.
    if (godRaysPass != nullptr)
    {
        godRaysPass->ReleaseTargets();
    }

    // The UI pass keeps per-slot framebuffers over the compose's upscaled wraps, so it drops them
    // at the same edge.
    if (uiPass != nullptr)
    {
        uiPass->ReleaseTargets();
    }

    // The indirect pass wraps its fourteen set-1 images - the indirect SH images among them - so it
    // drops them here as well; the blue-noise wrap is the host's and outlives the pass.
    if (rtIndirectPass != nullptr)
    {
        rtIndirectPass->ReleaseTargets();
    }

    // The reflect/refract pass wraps its 24 set-1 images, so it drops them here as well; the portal
    // buffer wrap is the host's and outlives the pass.
    if (reflRefrPass != nullptr)
    {
        reflRefrPass->ReleaseTargets();
    }

    // The raster overlay wraps FINAL, SCREEN_EMISSION, DEPTH_NDC and the emissive-blend image and
    // owns its per-slot D32 depth, so it drops them here as well.
    ReleaseOverlayAndParticleTargets();

    ReleaseSmokeTargets();

    // The decal pass wraps ALBEDO and the surface-position image, so it drops them here as well; the
    // instance-buffer wraps are the host's and outlive the pass.
    if (decalPass != nullptr)
    {
        decalPass->ReleaseTargets();
    }

    // The FSR pass wraps the upscaler images (28/12/31/30) it hands to the engine's context, so it
    // drops them here as well.
    if (fsrPass != nullptr)
    {
        fsrPass->ReleaseTargets();
    }

    // The post-effect chain wraps the two upscaled images, the sampled ALBEDO and - when it exists
    // - the wipe source, so it drops them here as well.
    if (postEffectPass != nullptr)
    {
        postEffectPass->ReleaseTargets();
    }

    // A present binding set references the ALBEDO wrap and the direct-term image of one slot, so it
    // goes with them; the next frame builds a set for the new wraps. Every caller runs after a
    // device wait so the handles can be dropped directly instead of through the retire queue.
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        presentBindingSets[i] = nullptr;
        presentAlbedoTextures[i] = nullptr;
        presentDirectSetTextures[i] = nullptr;
        presentDirectTextures[i] = nullptr;
        presentDirectImageHandles[i] = 0;
        uiFrameTextures[i] = nullptr;
        uiFrameImageHandles[i] = 0;
    }
}

void NvrhiFrameSkeleton::ReleaseOverlayAndParticleTargets()
{
    moverBubbleEmitter.Clear();
    prevMoverBubbleSimTime = 0.0f;
    if (rasterOverlayPass != nullptr)
    {
        rasterOverlayPass->ReleaseTargets();
    }
    if (gpuParticlePass != nullptr)
    {
        gpuParticlePass->ReleaseScreenTargets();
    }
}

void NvrhiFrameSkeleton::DestroySwapchainResources()
{
    for (uint32_t slot = 0; slot < 4; slot++)
    {
        fgHudlessFramebuffers[slot] = nullptr;
        fgHudlessTextures[slot] = nullptr;
        fgHudlessVkImages[slot] = VK_NULL_HANDLE;
    }
    fgHudlessVkFormat = VK_FORMAT_UNDEFINED;
    DestroyFrameReadback();

    std::lock_guard<std::mutex> lock(readbackMutex);
    swapchainFramebuffers.clear();
    swapchainTextures.clear();
}

bool NvrhiFrameSkeleton::UpdateLightShaftHistoryValid(const ShGlobalUniform *pUniform,
                                                      bool temporalEnabled,
                                                      float outPrevCamera[4])
{
    memset(outPrevCamera, 0, sizeof(float) * 4);
    const bool passReset =
        lightShaftVolumePass != nullptr && lightShaftVolumePass->ConsumeHistoryReset();
    if (pUniform == nullptr)
    {
        return false;
    }

    const float *previousCamera =
        lightShaftPrevCameraValid ? lightShaftPrevCamera : pUniform->cameraPosition;
    memcpy(outPrevCamera, previousCamera, sizeof(lightShaftPrevCamera));

    const float dx = pUniform->cameraPosition[0] - lightShaftPrevCamera[0];
    const float dy = pUniform->cameraPosition[1] - lightShaftPrevCamera[1];
    const float dz = pUniform->cameraPosition[2] - lightShaftPrevCamera[2];
    const bool withinJumpLimit = (dx * dx + dy * dy + dz * dz) <
                                 (kLightShaftTeleportDistMeters * kLightShaftTeleportDistMeters);
    const bool sameMedia = pUniform->cameraMediaType == lightShaftPrevMediaType;
    const bool valid =
        temporalEnabled && lightShaftPrevCameraValid && !passReset && withinJumpLimit && sameMedia;

    memcpy(lightShaftPrevCamera, pUniform->cameraPosition, sizeof(lightShaftPrevCamera));
    lightShaftPrevCameraValid = true;
    lightShaftPrevMediaType = pUniform->cameraMediaType;
    return valid;
}

bool NvrhiFrameSkeleton::TryRenderGodRaysShadowMap(nvrhi::ICommandList *pCommandList,
                                                   uint32_t frameIndex,
                                                   const SkyFrameInputs::GodRays &godRays,
                                                   const RhiShadowMapPass::GeometryBuffers &shadowGeometry,
                                                   float shadowMapVP[16],
                                                   float &shadowMapDepthScale) const
{
    if (shadowMapPass == nullptr || !shadowMapPass->IsCreated())
    {
        return false;
    }

    std::vector<VertexCollector::GeometryDrawInfo> instancedShadowDraws;
    const ASManager *asMgr = accelStructs != nullptr ? accelStructs->GetASManager() : nullptr;
    if (asMgr != nullptr)
    {
        asMgr->AppendInstancedShadowDrawInfos(frameIndex, instancedShadowDraws);
    }

    RhiShadowMapPass::RenderInputs inputs = {};
    inputs.sunDirection = godRays.shadowLightDirection;
    inputs.aabbMin = godRays.aabbMin;
    inputs.aabbMax = godRays.aabbMax;
    inputs.staticCollector = godRays.staticCollector;
    inputs.dynamicCollector = godRays.dynamicCollector;
    inputs.geometryBuffers = shadowGeometry;
    inputs.instancedDraws = instancedShadowDraws.empty() ? nullptr : &instancedShadowDraws;

    return shadowMapPass->Render(pCommandList, inputs, shadowMapVP, &shadowMapDepthScale);
}

static bool DoFroxelsMatchVolumeSize(const uint32_t *froxelDims,
                                      const RhiLightShaftVolumePass::Params &volumeParams)
{
    return froxelDims != nullptr &&
           froxelDims[0] == volumeParams.volumeSizeX &&
           froxelDims[1] == volumeParams.volumeSizeY &&
           froxelDims[2] == volumeParams.volumeSizeZ;
}

void NvrhiFrameSkeleton::ResetIdleLightShaftVolume(RhiRtGodRaysPass::Params &godRaysParams)
{
    lightShaftPrevCameraValid = false;
    ReleaseLightShaftTargetsIfIdle(false, false);
    godRaysPass->SetLightShaftVolume(nullptr, nullptr, nullptr);
    godRaysParams.lightShaftCount = 0u;
    godRaysParams.volumeActive = 0u;
}

void NvrhiFrameSkeleton::DispatchLightShaftFroxelVolume(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    const ShGlobalUniform *pUniform,
    const RhiLightShaftVolumePass::VolumeRenderInputs &volumeInputs,
    bool froxelsMatchVolume,
    bool &outFroxelsDispatched,
    bool &outRendered)
{
    if (volumeInputs.froxelPrepopulated)
    {
        RecordDryTransparencyFroxelsWithDepth(
            pCommandList, frameIndex, pUniform, volumeInputs.depthBounds);
        outFroxelsDispatched = true;
    }
    if (froxelsMatchVolume)
    {
        BeginInternalGpuPass(pCommandList, frameIndex, INTERNAL_GPU_PASS_FROXELS);
    }
    outRendered = lightShaftVolumePass->RenderVolume(volumeInputs);
    if (froxelsMatchVolume)
    {
        EndInternalGpuPass(pCommandList, frameIndex, INTERNAL_GPU_PASS_FROXELS);
        if (outRendered && rtDirectPass != nullptr)
        {
            rtDirectPass->BarrierTransparencyFroxels(pCommandList);
            outFroxelsDispatched = true;
        }
    }
}

namespace
{
bool HasVisibleMediaOrSubmerged(const ShGlobalUniform *pUniform,
                                const rhi::RhiAccelStructs *accelStructs,
                                bool liquidOnly)
{
    const bool cameraSubmerged =
        pUniform != nullptr &&
        (pUniform->cameraMediaType == MEDIA_TYPE_WATER ||
         pUniform->cameraMediaType == MEDIA_TYPE_ACID);
    if (cameraSubmerged || accelStructs == nullptr)
    {
        return true;
    }
    if (pUniform == nullptr)
    {
        return liquidOnly
            ? accelStructs->HasVisibleLiquidInFrustum(nullptr)
            : accelStructs->HasVisibleRefractInFrustum(nullptr);
    }
    float viewProj[16] = {};
    Matrix::Multiply(viewProj, pUniform->view, pUniform->projection);
    return liquidOnly
        ? accelStructs->HasVisibleLiquidInFrustum(viewProj)
        : accelStructs->HasVisibleRefractInFrustum(viewProj);
}
} // namespace

bool NvrhiFrameSkeleton::PrepareLightShaftVolumeForGodRays(nvrhi::ICommandList *pCommandList,
                                                            uint32_t frameIndex,
                                                            const SkyFrameInputs &sky,
                                                            const ShGlobalUniform *pUniform,
                                                            const LightShaftPrepFlags &flags,
                                                            RhiRtGodRaysPass::Params &godRaysParams,
                                                            bool &outFroxelsDispatched)
{
    outFroxelsDispatched = false;
    const SkyFrameInputs::GodRays &godRays = sky.godRays;
    const bool smokeActive = godRaysParams.smokePuffCount > 0u;
    if ((!flags.lightShaftsActive && !smokeActive && !flags.submergedMurkActive) ||
        lightShaftVolumePass == nullptr || !lightShaftVolumePass->IsCreated())
    {
        ResetIdleLightShaftVolume(godRaysParams);
        return false;
    }

    ReleaseLightShaftTargetsIfIdle(true, false);

    const bool temporalOn =
        (flags.lightShaftsActive && godRays.lightShaftTemporal) || flags.submergedMurkActive;
    float prevCamera[4] = {};
    const bool historyValid = UpdateLightShaftHistoryValid(pUniform, temporalOn, prevCamera);
    GodRaysFrameModes volumeModes;
    volumeModes.froxelSunActive = flags.froxelSunActive;
    volumeModes.lightShaftsActive = flags.lightShaftsActive;
    volumeModes.froxelSmokeActive = smokeActive;
    volumeModes.submergedMurkActive = flags.submergedMurkActive;
    const RhiLightShaftVolumePass::Params volumeParams =
        BuildLightShaftVolumeParams(godRays, prevCamera, volumeModes, temporalOn, historyValid);

    nvrhi::BindingSetHandle volumeLightSet =
        rtDirectPass != nullptr
            ? rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::LightShaftVolume)
            : nullptr;
    const uint32_t *froxelDims =
        (pUniform != nullptr && pUniform->transparencyFroxelParams[0] != 0u)
            ? (pUniform->transparencyFroxelParams + 1)
            : nullptr;
    const bool froxelsMatchVolume = DoFroxelsMatchVolumeSize(froxelDims, volumeParams);

    RhiLightShaftVolumePass::VolumeRenderInputs volumeInputs = {};
    volumeInputs.pCommandList = pCommandList;
    volumeInputs.frameIndex = frameIndex;
    volumeInputs.pUniformBuffer = worldUniformBuffer.Get();
    volumeInputs.pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    volumeInputs.pLightSet = volumeLightSet.Get();
    volumeInputs.pParams = &volumeParams;
    const bool hasLiquidOrSubmerged = HasVisibleMediaOrSubmerged(pUniform, accelStructs, true);
    volumeInputs.depthBounds = {
        sky.framebuffers,
        GetPrimaryOccluderDepth(frameIndex),
        sky.width,
        sky.height,
        hasLiquidOrSubmerged,
    };
    volumeInputs.mediumActive = true;
    volumeInputs.submergedMurkActive = flags.submergedMurkActive;
    volumeInputs.froxelDims = froxelsMatchVolume ? froxelDims : nullptr;
    volumeInputs.froxelPrepopulated = (froxelDims != nullptr && !froxelsMatchVolume);

    bool rendered = false;
    DispatchLightShaftFroxelVolume(pCommandList, frameIndex, pUniform, volumeInputs,
                                   froxelsMatchVolume, outFroxelsDispatched, rendered);
    if (rendered)
    {
        godRaysPass->SetLightShaftVolume(lightShaftVolumePass->GetTexture(frameIndex),
                                         lightShaftVolumePass->GetInjectionTexture(frameIndex),
                                         lightShaftVolumePass->GetSampler(),
                                         lightShaftVolumePass->GetDepthBoundsTexture(frameIndex));
        return true;
    }

    godRaysPass->SetLightShaftVolume(nullptr, nullptr, nullptr);
    godRaysParams.lightShaftCount = 0u;
    godRaysParams.volumeActive = 0u;
    return false;
}

bool NvrhiFrameSkeleton::WillRenderGodRaysShadow(uint32_t frameIndex,
                                                 const SkyFrameInputs::GodRays &godRays) const
{
    if (shadowMapPass == nullptr || !shadowMapPass->IsCreated() ||
        !godRays.enabled || !godRays.hasAabb)
    {
        return false;
    }

    if (godRays.staticCollector != nullptr &&
        !godRays.staticCollector->AreGeometriesEmpty(~static_cast<VertexCollectorFilterTypeFlags>(0)))
    {
        return true;
    }
    if (godRays.dynamicCollector != nullptr &&
        !godRays.dynamicCollector->AreGeometriesEmpty(~static_cast<VertexCollectorFilterTypeFlags>(0)))
    {
        return true;
    }
    const ASManager *asMgr = accelStructs != nullptr ? accelStructs->GetASManager() : nullptr;
    return asMgr != nullptr && !asMgr->GetInstancedFrameDraws(frameIndex).empty();
}

bool NvrhiFrameSkeleton::RecordGodRaysAndLightShafts(nvrhi::ICommandList *pCommandList,
                                                      uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      const ShGlobalUniform *pUniform,
                                                      const RhiShadowMapPass::GeometryBuffers &shadowGeometry,
                                                      RhiRtGodRaysPass::Params &godRaysParams,
                                                      bool &outFroxelsDispatched)
{
    (void)shadowGeometry;
    const GodRaysShadowOverride noOverride = {};
    return RecordGodRaysAndLightShaftsWithOverride(
        pCommandList, frameIndex, sky, pUniform, godRaysParams, outFroxelsDispatched,
        noOverride);
}

NvrhiFrameSkeleton::ResolvedGodRaysShadow NvrhiFrameSkeleton::ResolveGodRaysShadowForFrame(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    const SkyFrameInputs &sky,
    bool sunShadowMapNeeded,
    const GodRaysShadowOverride &shadowOverride)
{
    ResolvedGodRaysShadow shadow;
    if (shadowOverride.usePrecomputed)
    {
        shadow.rendered = ShouldRenderGodRaysShadow(sky.godRays, sunShadowMapNeeded) &&
                          shadowOverride.shadowRendered;
        std::memcpy(shadow.viewProjection, shadowOverride.viewProjection, sizeof(shadow.viewProjection));
        shadow.depthScale = shadowOverride.depthScale;
        return shadow;
    }

    RhiShadowMapPass::GeometryBuffers shadowGeometry = {};
    if (accelStructs != nullptr)
    {
        const rhi::RhiAccelStructs::VertexDataBuffers vd = accelStructs->GetVertexDataBuffers(frameIndex);
        shadowGeometry.staticVertices = vd.staticVertices;
        shadowGeometry.staticIndices = vd.staticIndices;
        shadowGeometry.dynamicVertices = vd.dynamicVertices;
        shadowGeometry.dynamicIndices = vd.dynamicIndices;
    }
    shadow.rendered = ShouldRenderGodRaysShadow(sky.godRays, sunShadowMapNeeded) &&
                      TryRenderGodRaysShadowMap(pCommandList, frameIndex, sky.godRays, shadowGeometry,
                                                shadow.viewProjection, shadow.depthScale);
    return shadow;
}

static bool IsGodRaysPassIdle(const RhiRtGodRaysPass *pass,
                              bool hasAabb,
                              bool froxelSmokeActive,
                              bool submergedMurkActive)
{
    return pass == nullptr || !pass->IsCreated() ||
           (!hasAabb && !froxelSmokeActive && !submergedMurkActive);
}

bool NvrhiFrameSkeleton::RecordGodRaysAndLightShaftsWithOverride(
    nvrhi::ICommandList *pCommandList,
    uint32_t frameIndex,
    const SkyFrameInputs &sky,
    const ShGlobalUniform *pUniform,
    RhiRtGodRaysPass::Params &godRaysParams,
    bool &outFroxelsDispatched,
    const GodRaysShadowOverride &shadowOverride)
{
    outFroxelsDispatched = false;
    uint32_t activeSmokeCount = 0u;
    if (UseVolumetricSmoke(sky))
    {
        activeSmokeCount = volumetricSmokePass->GetActivePuffCount(frameIndex);
    }
    const bool froxelSmokeActive = activeSmokeCount > 0u;
    const bool submergedMurkActive = IsSubmergedLiquidMurkActive(pUniform);
    if (IsGodRaysPassIdle(godRaysPass, sky.godRays.hasAabb, froxelSmokeActive, submergedMurkActive))
    {
        lightShaftPrevCameraValid = false;
        ReleaseLightShaftTargetsIfIdle(false, !sky.godRays.enabled);
        return false;
    }

    const GodRaysFrameModes modes = EvaluateGodRaysFrameModes(sky.godRays, pUniform, activeSmokeCount);
    const bool froxelVolumeNeeded =
        modes.lightShaftsActive || modes.froxelSmokeActive || modes.submergedMurkActive;
    const bool froxelsRequested = pUniform != nullptr && pUniform->transparencyFroxelParams[0] != 0u;
    EnsureDirectLightSetForVolume(rtDirectPass, pCommandList, frameIndex, pUniform,
                                  worldUniformBuffer.Get(), froxelVolumeNeeded || froxelsRequested);

    BeginGpuPass(pCommandList, frameIndex, GPU_PASS_GODRAYS);

    const ResolvedGodRaysShadow shadow = ResolveGodRaysShadowForFrame(
        pCommandList, frameIndex, sky, modes.sunShadowMapNeeded, shadowOverride);

    bool reflectionsPending = false;
    const bool debugGodRays =
        pUniform != nullptr && (pUniform->debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0u;
    RhiRtGodRaysPass::RenderInputs godRaysInputs = {};
    godRaysInputs.pCommandList = pCommandList;
    godRaysInputs.frameIndex = frameIndex;
    godRaysInputs.pFramebuffers = sky.framebuffers;
    godRaysInputs.width = sky.width;
    godRaysInputs.height = sky.height;
    godRaysInputs.pUniformBuffer = worldUniformBuffer.Get();
    godRaysInputs.pParams = &godRaysParams;
    godRaysInputs.debugShowGodRays = debugGodRays;
    godRaysPass->SetOccluderDepthTexture(frameIndex, GetPrimaryOccluderDepth(frameIndex));
    ZeroGodRaysParamsHeaders(godRaysParams);

    if (!shadow.rendered && !froxelVolumeNeeded)
    {
        lightShaftPrevCameraValid = false;
        ReleaseLightShaftTargetsIfIdle(false, false);
        godRaysPass->SetLightShaftVolume(nullptr, nullptr, nullptr);
        ResetGodRaysClearParams(godRaysParams, sky.godRays.eccentricity);
        godRaysInputs.traceReflections = false;
        godRaysPass->RenderInput(godRaysInputs);
    }
    else
    {
        const bool hasRefractOrSubmerged = HasVisibleMediaOrSubmerged(pUniform, accelStructs, false);
        GodRaysFrameModes effectiveModes = modes;
        effectiveModes.sunShadowMapNeeded = shadow.rendered;
        effectiveModes.traceReflections =
            modes.traceReflections && (shadow.rendered || (froxelVolumeNeeded && hasRefractOrSubmerged));
        PopulateGodRaysParams(sky.godRays, shadow.viewProjection, shadow.depthScale, effectiveModes, godRaysParams);
        PopulateSmokeAccumParams(sky, effectiveModes.smokePuffCount, godRaysParams);
        const LightShaftPrepFlags prepFlags{
            effectiveModes.froxelSunActive,
            effectiveModes.lightShaftsActive,
            effectiveModes.submergedMurkActive,
        };
        PrepareLightShaftVolumeForGodRays(pCommandList, frameIndex, sky, pUniform,
                                          prepFlags, godRaysParams, outFroxelsDispatched);
        godRaysInputs.traceReflections = effectiveModes.traceReflections;
        godRaysInputs.hasRefractGeometry = hasRefractOrSubmerged;
        reflectionsPending = godRaysPass->RenderInput(godRaysInputs);
    }

    EndGpuPass(pCommandList, frameIndex, GPU_PASS_GODRAYS);
    return reflectionsPending;
}

bool NvrhiFrameSkeleton::ShouldRunDryTransparencyFroxels(uint32_t frameIndex,
                                                         const SkyFrameInputs &sky,
                                                         const ShGlobalUniform *pUniform) const
{
    if (pUniform == nullptr || pUniform->transparencyFroxelParams[0] == 0u)
    {
        return false;
    }
    if (pUniform->transparencyFroxelParams[0] == 2u || IsSubmergedLiquidMurkActive(pUniform))
    {
        return true;
    }
    if (HasCpuParticleOrSmokeDraws(sky, HasLegacySmokeDraws(frameIndex, sky), UseVolumetricSmoke(sky)))
    {
        return true;
    }
    float viewProj[16] = {};
    Matrix::Multiply(viewProj, pUniform->view, pUniform->projection);
    return HasGpuParticlesOrRefractiveGeometry(
        frameIndex, gpuParticlePass, sky.gpuParticles.spawnCount, accelStructs, viewProj);
}

void NvrhiFrameSkeleton::RecordDryTransparencyFroxels(nvrhi::ICommandList *pCommandList,
                                                      uint32_t frameIndex,
                                                      const SkyFrameInputs &sky,
                                                      const ShGlobalUniform *pUniform)
{
    const DepthBoundsInput depthBounds = {
        sky.framebuffers,
        GetPrimaryOccluderDepth(frameIndex),
        sky.width,
        sky.height,
        HasVisibleMediaOrSubmerged(pUniform, accelStructs, true),
    };
    RecordDryTransparencyFroxelsWithDepth(pCommandList, frameIndex, pUniform, depthBounds);
}

void NvrhiFrameSkeleton::RecordDryTransparencyFroxelsWithDepth(nvrhi::ICommandList *pCommandList,
                                                               uint32_t frameIndex,
                                                               const ShGlobalUniform *pUniform,
                                                               const DepthBoundsInput &depthBounds)
{
    if (pCommandList == nullptr || pUniform == nullptr ||
        pUniform->transparencyFroxelParams[0] == 0u ||
        rtDirectPass == nullptr || lightShaftVolumePass == nullptr ||
        !lightShaftVolumePass->IsCreated())
    {
        return;
    }

    EnsureDirectLightSetForVolume(rtDirectPass, pCommandList, frameIndex, pUniform,
                                  worldUniformBuffer.Get(), true);
    nvrhi::BindingSetHandle volumeLightSet =
        rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::LightShaftVolume);
    if (volumeLightSet == nullptr)
    {
        return;
    }

    static const RhiLightShaftVolumePass::Params kDryParams{};
    BeginInternalGpuPass(pCommandList, frameIndex, INTERNAL_GPU_PASS_FROXELS);
    RhiLightShaftVolumePass::VolumeRenderInputs dryInputs = {};
    dryInputs.pCommandList = pCommandList;
    dryInputs.frameIndex = frameIndex;
    dryInputs.pUniformBuffer = worldUniformBuffer.Get();
    dryInputs.pTopLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    dryInputs.pLightSet = volumeLightSet.Get();
    dryInputs.pParams = &kDryParams;
    dryInputs.depthBounds = depthBounds;
    dryInputs.mediumActive = false;
    dryInputs.froxelDims = pUniform->transparencyFroxelParams + 1;
    const bool rendered = lightShaftVolumePass->RenderVolume(dryInputs);
    EndInternalGpuPass(pCommandList, frameIndex, INTERNAL_GPU_PASS_FROXELS);
    if (rendered)
    {
        rtDirectPass->BarrierTransparencyFroxels(pCommandList);
    }
}

bool NvrhiFrameSkeleton::UseVolumetricSmoke(const SkyFrameInputs &sky) const
{
    return sky.volumetricSmokeEnabled &&
           volumetricSmokePass != nullptr &&
           volumetricSmokePass->IsCreated();
}

void NvrhiFrameSkeleton::AssignSmokeToAccelStructs(const SkyFrameInputs &sky)
{
    const bool active = UseVolumetricSmoke(sky) &&
                        sky.volumetricSmokePuffs != nullptr &&
                        sky.volumetricSmokePuffCount > 0u;
    accelStructs->SetVolumetricSmokePuffs(
        active ? sky.volumetricSmokePuffs : nullptr,
        active ? sky.volumetricSmokePuffCount : 0u);
}

void NvrhiFrameSkeleton::ReleaseSmokeTargets()
{
    if (volumetricSmokePass != nullptr)
    {
        volumetricSmokePass->ReleaseTargets();
    }
}

bool NvrhiFrameSkeleton::HasLegacySmokeDraws(uint32_t frameIndex, const SkyFrameInputs &sky) const
{
    const bool useVolSmoke =
        sky.hostVolumetricSmokeEnabled &&
        UseVolumetricSmoke(sky) && sky.volumetricSmokePuffCount > 0u &&
        volumetricSmokePass->GetActivePuffCount(frameIndex) > 0u;
    return !useVolSmoke && sky.smokeDraws != nullptr && sky.smokeDrawCount > 0;
}

static bool HasVisibleWorldDraws(const RasterizedDataCollector::DrawInfo *pDraws,
                                 uint32_t drawCount,
                                 bool skipVolumetricSmoke)
{
    if (pDraws == nullptr || drawCount == 0)
    {
        return false;
    }

    for (uint32_t i = 0; i < drawCount; i++)
    {
        const RasterizedDataCollector::DrawInfo &draw = pDraws[i];
        if ((draw.vertexCount == 0 && draw.indexCount == 0) ||
            (draw.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY) != 0 ||
            (skipVolumetricSmoke && (draw.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0))
        {
            continue;
        }
        return true;
    }

    return false;
}

bool NvrhiFrameSkeleton::HasAnyRasterOverlayDraws(const SkyFrameInputs &sky, bool hasLegacySmoke) const
{
    if (hasLegacySmoke)
    {
        return true;
    }
    const bool hasParticles = sky.particleDraws != nullptr && sky.particleDrawCount > 0;
    if (HasVisibleWorldDraws(sky.worldDraws, sky.worldDrawCount, !hasLegacySmoke))
    {
        return true;
    }
    if (hasParticles)
    {
        return true;
    }
    return sky.particlePointDraws != nullptr && sky.particlePointDrawCount > 0;
}

void NvrhiFrameSkeleton::SetDownstreamSmokeInputs(uint32_t frameIndex, bool active)
{
    if (!active)
    {
        if (lightShaftVolumePass != nullptr)
        {
            lightShaftVolumePass->SetSmokeInput({});
        }
        if (godRaysPass != nullptr)
        {
            godRaysPass->SetSmokeNoise(nullptr, nullptr);
        }
        if (reflRefrPass != nullptr)
        {
            reflRefrPass->SetVolumetricSmoke({});
        }
        return;
    }

    if (lightShaftVolumePass != nullptr)
    {
        RhiLightShaftVolumePass::SmokeInput froxelInput;
        froxelInput.puffBuffer = volumetricSmokePass->GetPuffBuffer(frameIndex);
        froxelInput.litBuffer = volumetricSmokePass->GetLitBuffer(frameIndex);
        froxelInput.noise3D = volumetricSmokePass->GetNoise3DTexture();
        froxelInput.noiseSampler = volumetricSmokePass->GetNoiseSampler();
        froxelInput.puffCount = volumetricSmokePass->GetActivePuffCount(frameIndex);
        lightShaftVolumePass->SetSmokeInput(froxelInput);
    }

    if (godRaysPass != nullptr)
    {
        godRaysPass->SetSmokeNoise(
            volumetricSmokePass->GetNoise3DTexture(),
            volumetricSmokePass->GetNoiseSampler());
    }

    if (reflRefrPass != nullptr)
    {
        RhiRtReflRefrPass::VolumetricSmokeInput reflInput;
        reflInput.paramsBuffer = volumetricSmokePass->GetParamsBuffer(frameIndex);
        reflInput.puffBuffer = volumetricSmokePass->GetPuffBuffer(frameIndex);
        reflInput.litBuffer = volumetricSmokePass->GetLitBuffer(frameIndex);
        reflInput.noise3D = volumetricSmokePass->GetNoise3DTexture();
        reflInput.noiseSampler = volumetricSmokePass->GetNoiseSampler();
        reflInput.puffCount = volumetricSmokePass->GetActivePuffCount(frameIndex);
        reflRefrPass->SetVolumetricSmoke(reflInput);
    }
}

void NvrhiFrameSkeleton::PrepareVolumetricSmokeForFrame(nvrhi::ICommandList *commandList,
                                                        uint32_t frameIndex,
                                                        const SkyFrameInputs &sky,
                                                        const ShGlobalUniform *pUniform)
{
    const bool active = UseVolumetricSmoke(sky) &&
                        sky.volumetricSmokePuffs != nullptr &&
                        sky.volumetricSmokePuffCount > 0u &&
                        pUniform != nullptr &&
                        rtDirectPass != nullptr;

    if (!active)
    {
        SetDownstreamSmokeInputs(frameIndex, false);
        if (volumetricSmokePass != nullptr && volumetricSmokePass->IsCreated())
        {
            RhiVolumetricSmokePass::PrepareInput emptyInput;
            emptyInput.uniformBuffer = worldUniformBuffer.Get();
            volumetricSmokePass->PrepareAndLight(commandList, frameIndex, emptyInput);
        }
        return;
    }

    rtDirectPass->EnsureLightSet(commandList, frameIndex, pUniform->frameId);
    nvrhi::BindingSetHandle lightSet =
        rtDirectPass->GetLightSet(frameIndex, rhi::LightSetConsumer::VolumetricSmoke);

    RhiVolumetricSmokePass::PrepareInput input;
    input.uniformBuffer = worldUniformBuffer.Get();
    input.topLevel = accelStructs != nullptr ? accelStructs->GetTopLevel(frameIndex) : nullptr;
    input.lightSet = lightSet.Get();
    input.puffs = sky.volumetricSmokePuffs;
    input.puffCount = sky.volumetricSmokePuffCount;
    input.alreadyCompacted = sky.volumetricSmokeCompacted;
    input.params.puffCount = std::min(sky.volumetricSmokePuffCount, MAX_VOLUMETRIC_SMOKE_PUFFS);
    input.params.halfWidth = sky.width;
    input.params.halfHeight = sky.height;
    input.params.fullWidth = sky.width;
    input.params.fullHeight = sky.height;
    input.params.tileCountX = 0u;
    input.params.tileCountY = 0u;
    input.params.frameIndex = pUniform->frameId;
    input.params.time = pUniform->time;
    input.params.windDirX = pUniform->smokeWindX;
    input.params.windDirY = pUniform->smokeWindY;
    input.params.windDirZ = pUniform->smokeWindZ;
    input.params.scatterAlbedo = 0.88f;
    input.params.extinctionScale = 1.35f;
    input.params.anisotropyG = 0.38f;
    input.params.multiScatterAtten = 0.55f;
    input.params.cameraPosX = pUniform->cameraPosition[0];
    input.params.cameraPosY = pUniform->cameraPosition[1];
    input.params.cameraPosZ = pUniform->cameraPosition[2];

    const bool ready = volumetricSmokePass->PrepareAndLight(commandList, frameIndex, input);
    SetDownstreamSmokeInputs(frameIndex, ready);
}
