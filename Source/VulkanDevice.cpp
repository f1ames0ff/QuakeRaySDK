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

#include <qray/effects_policy.h>

#include <algorithm>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <string_view>

#include "HaltonSequence.h"
#include "LightBudget.h"
#include "LightShaftMath.h"
#include "Matrix.h"
#include "ProceduralSkyMath.h"
#include "RenderResolutionHelper.h"
#include "SamplerFilterPolicy.h"
#include "QrException.h"
#include "Utils.h"
#include "WaterSmoothing.h"
#include "Const.h"
#include "Generated/ShaderCommonC.h"
#include "GeometryBounds.h"
#include "LightVolume.h"
#include "TransparencyFroxelVolume.h"
#include "RHI/NvrhiContext.h"
#include "RHI/NvrhiFrameSkeleton.h"
#include "RHI/RhiWaterCausticsPass.h"
#include "RHI/RhiAccelStructs.h"
#include "RHI/RhiFrameContext.h"
#include "RHI/RhiIdTech8GiPass.h"
#include "RHI/RhiRtDirectPass.h"
#include "RHI/RhiGpuParticlePass.h"
#include "RHI/RhiLiquidWavePass.h"

using namespace qray;

namespace
{

std::atomic<uint32_t> g_lastCulledDynamicGeomCount{ 0u };

// Calibrated SDK Native SDR lighting budget constants (applied only when tonemapType == QR_TONEMAP_MODE_SDR).
constexpr float kSdrLightGain = 22.0f;
constexpr float kSdrFalloffCoreSq = 0.90f;
constexpr float kSdrIrradianceCeiling = 6.0f;
constexpr float kSdrAmbientFloor = 0.22f;
constexpr float kSdrSkyColorScale = 1.50f;
constexpr float kSdrSkyLightScale = 4.8f;
constexpr float kSdrEmissionMaxScreenColor = 1.30f;
constexpr float kSdrEmissionMapBoostMax = 8.5f;
constexpr float kSdrSunDiscIntensity = 3.0f;

bool IsSdrLightingActive(const QrDrawFrameInfo &drawInfo)
{
    return qrResolveTonemapMode(drawInfo.pTonemappingParams) == uint32_t(QR_TONEMAP_MODE_SDR);
}

void ApplySdrLightingUniforms(ShGlobalUniform *gu, const QrDrawFrameInfo &drawInfo)
{
    if (IsSdrLightingActive(drawInfo))
    {
        gu->sdrLightingParams[0] = kSdrLightGain;
        gu->sdrLightingParams[1] = kSdrFalloffCoreSq;
        gu->sdrLightingParams[2] = kSdrIrradianceCeiling;
        gu->sdrLightingParams[3] = kSdrAmbientFloor;
        gu->emissionMaxScreenColor = std::min(gu->emissionMaxScreenColor, kSdrEmissionMaxScreenColor);
        gu->emissionMapBoost       = std::min(gu->emissionMapBoost, kSdrEmissionMapBoostMax);
        return;
    }
    std::fill_n(gu->sdrLightingParams, 4, 0.0f);
}

} // namespace

namespace
{

float ElapsedMilliseconds(std::chrono::steady_clock::time_point begin,
                          std::chrono::steady_clock::time_point end)
{
    return std::chrono::duration<float, std::milli>(end - begin).count();
}

bool PreparePreLockWaterSmoothing(const QrGeometryUploadInfo *&uploadInfo,
                                  QrGeometryUploadInfo &converted,
                                  std::vector<QrVertex> &convertedVertices)
{
    if (uploadInfo == nullptr || !ShouldSmoothWaterGeometry(*uploadInfo))
    {
        return false;
    }

    if (uploadInfo->pVertices != convertedVertices.data())
    {
        convertedVertices.assign(uploadInfo->pVertices, uploadInfo->pVertices + uploadInfo->vertexCount);
    }
    if (uploadInfo != &converted)
    {
        converted = *uploadInfo;
    }

    ApplyWaterSmoothNormalsToVertices(*uploadInfo, convertedVertices.data());
    converted.pVertices = convertedVertices.data();
    uploadInfo = &converted;
    return true;
}

QrFloat3D SpatialPoint(const SpatialFrame &frame, const QrFloat3D &value)
{
    return frame.IsIdentity() ? value : frame.Point(value);
}

QrFloat3D SpatialDirection(const SpatialFrame &frame, const QrFloat3D &value)
{
    return frame.IsIdentity() ? value : frame.Direction(value);
}

QrTransform SpatialTransform(const SpatialFrame &frame, const QrTransform &value)
{
    return frame.IsIdentity() ? value : frame.Transform(value);
}

QrDirectionalLightUploadInfo SpatialDirectionalLight(const SpatialFrame &frame, const QrDirectionalLightUploadInfo &source)
{
    QrDirectionalLightUploadInfo result = source;
    result.direction = SpatialDirection(frame, source.direction);
    return result;
}

QrSphericalLightUploadInfo SpatialSphericalLight(const SpatialFrame &frame, const QrSphericalLightUploadInfo &source)
{
    QrSphericalLightUploadInfo result = source;
    const float powerScale = frame.Scale() * frame.Scale();
    result.position = SpatialPoint(frame, source.position);
    result.normal = SpatialDirection(frame, source.normal);
    result.radius = frame.Length(source.radius);
    result.color.data[0] *= powerScale;
    result.color.data[1] *= powerScale;
    result.color.data[2] *= powerScale;
    return result;
}

QrSpotLightUploadInfo SpatialSpotLight(const SpatialFrame &frame, const QrSpotLightUploadInfo &source)
{
    QrSpotLightUploadInfo result = source;
    const float powerScale = frame.Scale() * frame.Scale();
    result.position = SpatialPoint(frame, source.position);
    result.direction = SpatialDirection(frame, source.direction);
    result.radius = frame.Length(source.radius);
    result.color.data[0] *= powerScale;
    result.color.data[1] *= powerScale;
    result.color.data[2] *= powerScale;
    return result;
}

QrPolygonalLightUploadInfo SpatialPolygonalLight(const SpatialFrame &frame, const QrPolygonalLightUploadInfo &source)
{
    QrPolygonalLightUploadInfo result = source;
    const float powerScale = frame.Scale() * frame.Scale();

    for (int i = 0; i < 3; i++)
    {
        result.positions[i] = SpatialPoint(frame, source.positions[i]);
    }

    if (frame.IsMirrored())
    {
        // A polygonal light has no normal field: LightManager derives one from the
        // vertex order, so a mirrored frame has to restore the host's authored side
        // by putting that order back.
        std::swap(result.positions[1], result.positions[2]);
    }

    result.color.data[0] *= powerScale;
    result.color.data[1] *= powerScale;
    result.color.data[2] *= powerScale;
    return result;
}

QrTexturedAreaLightUploadInfo SpatialTexturedAreaLight(const SpatialFrame &frame, const QrTexturedAreaLightUploadInfo &source)
{
    QrTexturedAreaLightUploadInfo result = source;
    result.A = SpatialPoint(frame, source.A);
    result.B = SpatialPoint(frame, source.B);
    result.C = SpatialPoint(frame, source.C);
    result.normal = SpatialDirection(frame, source.normal);
    result.area = frame.Area(source.area);
    return result;
}

QrDtalGroupUploadInfo SpatialDtalGroup(const SpatialFrame &frame, const QrDtalGroupUploadInfo &source)
{
    QrDtalGroupUploadInfo result = source;
    result.center = SpatialPoint(frame, source.center);
    result.normal = SpatialDirection(frame, source.normal);
    frame.Aabb(source.boundsMin, source.boundsMax, result.boundsMin, result.boundsMax);
    result.area = frame.Area(source.area);
    result.reach = frame.Length(source.reach);
    result.boundsRadius = frame.Length(source.boundsRadius);
    return result;
}

QrDtalMemberUpload SpatialDtalMember(const SpatialFrame &frame, const QrDtalMemberUpload &source)
{
    QrDtalMemberUpload result = source;
    result.A = SpatialPoint(frame, source.A);
    result.B = SpatialPoint(frame, source.B);
    result.C = SpatialPoint(frame, source.C);
    result.normal = SpatialDirection(frame, source.normal);
    result.area = frame.Area(source.area);
    return result;
}

QrFogVolume SpatialFogVolume(const SpatialFrame &frame, const QrFogVolume &source)
{
    QrFogVolume result = source;
    result.pointA = SpatialPoint(frame, source.pointA);
    result.pointB = SpatialPoint(frame, source.pointB);
    result.halfExtinctionDistance = frame.Length(source.halfExtinctionDistance);
    result.softface = frame.SoftFace(source.softface);
    return result;
}

QrParticlePoint SpatialParticlePoint(const SpatialFrame &frame, const QrParticlePoint &source)
{
    QrParticlePoint result = source;
    const QrFloat3D position = SpatialPoint(frame, { { source.position[0], source.position[1], source.position[2] } });
    result.position[0] = position.data[0];
    result.position[1] = position.data[1];
    result.position[2] = position.data[2];
    result.size = frame.Length(source.size);
    return result;
}

QrPortalUploadInfo SpatialPortal(const SpatialFrame &frame, const QrPortalUploadInfo &source)
{
    QrPortalUploadInfo result = source;
    result.inPosition = SpatialPoint(frame, source.inPosition);
    result.outPosition = SpatialPoint(frame, source.outPosition);
    result.outDirection = SpatialDirection(frame, source.outDirection);
    result.outUp = SpatialDirection(frame, source.outUp);
    return result;
}

#define QR_SET_VEC3( dst, x, y, z ) \
    ( dst )[ 0 ] = ( x );           \
    ( dst )[ 1 ] = ( y );           \
    ( dst )[ 2 ] = ( z )

#define QR_SET_VEC3_A( dst, xyz )  \
    ( dst )[ 0 ] = ( xyz )[ 0 ]; \
    ( dst )[ 1 ] = ( xyz )[ 1 ]; \
    ( dst )[ 2 ] = ( xyz )[ 2 ]

#define QR_MAX_VEC3( dst, m ) \
    ( dst )[ 0 ] = std::max( ( dst )[ 0 ], ( m ) );  \
    ( dst )[ 1 ] = std::max( ( dst )[ 1 ], ( m ) );  \
    ( dst )[ 2 ] = std::max( ( dst )[ 2 ], ( m ) )

bool IsLevelFogActive(const ShGlobalUniform *gu, const QrDrawFrameInfo &drawInfo)
{
    return gu != nullptr &&
           (gu->coreQ2RTX != 0u) &&
           drawInfo.pLevelFogParams != nullptr &&
           std::isfinite(drawInfo.pLevelFogParams->density) &&
           drawInfo.pLevelFogParams->density > 0.0f;
}

void ApplyVolumetricParams(ShGlobalUniform *gu, const QrDrawFrameVolumetricParams *pParams)
{
    if (pParams == nullptr)
    {
        gu->volumeEnableType = VOLUME_ENABLE_VOLUMETRIC;
        gu->volumeScattering = 0.2f;
        gu->volumeSourceAsymmetry = 0.4f;
        QR_SET_VEC3(gu->volumeAmbient, 0.8f, 0.85f, 1.0f);
        QR_SET_VEC3(gu->volumeSourceColor, 0, 0, 0);
        QR_SET_VEC3(gu->volumeDirToSource, 0, 1, 0);
        return;
    }

    gu->volumeEnableType = (pParams->enable == 0)
        ? VOLUME_ENABLE_NONE
        : (pParams->useSimpleDepthBased ? VOLUME_ENABLE_SIMPLE : VOLUME_ENABLE_VOLUMETRIC);
    gu->volumeScattering = pParams->scaterring;
    gu->volumeSourceAsymmetry = std::clamp(pParams->sourceAssymetry, -1.0f, 1.0f);

    QR_SET_VEC3_A(gu->volumeAmbient, pParams->ambientColor.data);
    QR_MAX_VEC3(gu->volumeAmbient, 0.0f);

    QR_SET_VEC3_A(gu->volumeSourceColor, pParams->sourceColor.data);
    QR_MAX_VEC3(gu->volumeSourceColor, 0.0f);

    QR_SET_VEC3_A(gu->volumeDirToSource, pParams->sourceDirection.data);
    Utils::Negate(gu->volumeDirToSource);
    Utils::Normalize(gu->volumeDirToSource);
}

bool IsSubmergedMurkActive(const ShGlobalUniform *gu)
{
    return (gu->cameraMediaType == MEDIA_TYPE_WATER || gu->cameraMediaType == MEDIA_TYPE_ACID) &&
           (gu->debugShowFlags == 0u) &&
           std::isfinite(gu->transparencyFroxelBlendParams[1]) && (gu->transparencyFroxelBlendParams[1] > 1e-4f) &&
           std::isfinite(gu->transparencyFroxelBlendParams[2]) && (gu->transparencyFroxelBlendParams[2] > 1e-4f) &&
           !(std::isfinite(gu->transparencyFroxelBlendParams[3]) && gu->transparencyFroxelBlendParams[3] > 0.5f);
}

bool IsFroxelsRequested(const QrDrawFrameIlluminationParams *pIlluminationParams)
{
    return pIlluminationParams == nullptr ||
           pIlluminationParams->idTech8Configured == QR_FALSE ||
           pIlluminationParams->transparencyFroxelEnabled != 0u;
}

void FillVolumetricCameraUniform(ShGlobalUniform *gu,
                                 const QrDrawFrameInfo &drawInfo,
                                 float aspect,
                                 bool volumetricSmokeRequested)
{
    const bool levelFogRequested = IsLevelFogActive(gu, drawInfo);
    const bool skyShaftsRequested = drawInfo.pSkyParams != nullptr &&
                                    (drawInfo.pSkyParams->lightShaftsEnabled != 0 ||
                                     drawInfo.pSkyParams->lightShaftsSun != 0);
    const bool submergedMurkRequested = IsSubmergedMurkActive(gu);
    const bool lightShaftsRequested = skyShaftsRequested || levelFogRequested || submergedMurkRequested;
    gu->volumeCameraNear = std::max(drawInfo.cameraNear, 2.5e-5f);

    ApplyVolumetricParams(gu, drawInfo.pVolumetricParams);

    const bool froxelsRequested = IsFroxelsRequested(drawInfo.pIlluminationParams);

    const float volumetricFar =
        drawInfo.pVolumetricParams != nullptr ? drawInfo.pVolumetricParams->volumetricFar : 0.0f;
    const bool legacyVolumeOn =
        gu->coreQ2RTX == 0 && drawInfo.pVolumetricParams != nullptr && drawInfo.pVolumetricParams->enable != 0;
    gu->volumeCameraFar = ResolveVolumetricCameraFar(legacyVolumeOn, volumetricFar, gu->volumeCameraNear,
                                                     drawInfo.cameraFar, lightShaftsRequested,
                                                     volumetricSmokeRequested, froxelsRequested);

    if (gu->volumeEnableType != VOLUME_ENABLE_NONE || lightShaftsRequested ||
        volumetricSmokeRequested || froxelsRequested)
    {
        memcpy(gu->volumeViewProj_Prev, gu->volumeViewProj, 16 * sizeof(float));
        memcpy(gu->volumeViewProjInv_Prev, gu->volumeViewProjInv, 16 * sizeof(float));

        float volumeproj[16];
        Matrix::MakeProjectionMatrix(volumeproj,
                                     aspect,
                                     drawInfo.fovYRadians,
                                     gu->volumeCameraNear,
                                     gu->volumeCameraFar);

        Matrix::Multiply(gu->volumeViewProj, gu->view, volumeproj);
        Matrix::Inverse(gu->volumeViewProjInv, gu->volumeViewProj);
    }
}

void PopulateLightShaftSkySettings(const QrDrawFrameSkyParams *pSkyParams,
                                   NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    out.lightShaftIntensity = 1.0f;
    out.lightShaftSteps = 12u;
    out.lightShaftSamples = 1u;
    out.lightShaftDensity = 0.08f;
    out.lightShaftAlbedo = 1.0f;
    out.lightShaftLocalFogScale = 1.0f;
    out.lightShaftTemporal = false;
    out.lightShaftSun = false;
    out.lightShaftDebug = 0u;
    out.lightShaftRayBudget = 1048576u;
    if (pSkyParams == nullptr)
    {
        return;
    }

    out.lightShaftIntensity = std::max(pSkyParams->lightShaftsIntensity, 0.0f);
    const uint32_t res = std::min(pSkyParams->lightShaftsResolution, 2u);
    out.lightShaftSteps = std::min(16u, 8u + res * 4u);
    out.lightShaftSamples = 1u + res;
    out.lightShaftDensity = std::max(pSkyParams->lightShaftsDensity, 0.0f);
    out.lightShaftAlbedo = std::clamp(pSkyParams->lightShaftsAlbedo, 0.0f, 1.0f);
    out.lightShaftLocalFogScale = std::max(pSkyParams->lightShaftsLocalFogScale, 0.0f);
    out.lightShaftTemporal = pSkyParams->lightShaftsTemporal != 0;
    out.lightShaftSun = pSkyParams->lightShaftsSun != 0;
    out.lightShaftDebug = std::min(pSkyParams->lightShaftsDebug, 5u);
    out.lightShaftRayBudget = pSkyParams->lightShaftsRayBudget;
    for (int k = 0; k < 3; k++)
    {
        out.lightShaftEmissive[k] = pSkyParams->lightShaftsEmissive.data[k];
    }
}

void PopulateGodRaysWorldBounds(Scene &scene,
                                uint32_t frameIndex,
                                NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    out.hasAabb = scene.HasAABB();
    if (!out.hasAabb)
    {
        return;
    }

    float aabbMin[3], aabbMax[3];
    scene.GetAABB(aabbMin, aabbMax);
    for (int k = 0; k < 3; k++)
    {
        const float halfSize = std::max((aabbMax[k] - aabbMin[k]) * 0.5f, 0.025f);
        out.aabbMin[k] = aabbMin[k];
        out.aabbMax[k] = aabbMax[k];
        out.worldCenter[k] = (aabbMin[k] + aabbMax[k]) * 0.5f;
        out.worldHalfSizeInv[k] = 1.0f / halfSize;
    }

    out.staticCollector = scene.GetASManager()->GetStaticCollector().get();
    out.dynamicCollector = scene.GetASManager()->GetDynamicCollector(frameIndex).get();
}

void PopulateGodRaysSunDirections(const QrDrawFrameSkyParams *pSkyParams,
                                  bool sunShaftsOn,
                                  bool useSkyBrightest,
                                  const float sunDir[3],
                                  const float sunColor[3],
                                  NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    if (!sunShaftsOn)
    {
        return;
    }

    for (int k = 0; k < 3; k++)
    {
        if (useSkyBrightest)
        {
            out.shadowLightDirection[k] = -pSkyParams->godRaysSkyDirection.data[k];
            out.sunDirection[k] = pSkyParams->godRaysSkyDirection.data[k];
            out.sunColor[k] = pSkyParams->godRaysSkyColor.data[k];
        }
        else
        {
            out.shadowLightDirection[k] = sunDir[k];
            out.sunDirection[k] = -sunDir[k];
            out.sunColor[k] = sunColor[k];
        }
    }
}

void PopulateFallbackShaftDirection(const LightManager::LightShaft &firstShaft,
                                    NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    const float lenSq = firstShaft.direction[0] * firstShaft.direction[0] +
                        firstShaft.direction[1] * firstShaft.direction[1] +
                        firstShaft.direction[2] * firstShaft.direction[2];
    const bool validDirection = lenSq > 0.0001f;
    for (int k = 0; k < 3; k++)
    {
        out.shadowLightDirection[k] = validDirection ? firstShaft.direction[k] : (k == 2 ? 1.0f : 0.0f);
    }
}

void ApplyLevelFogToGodRays(const ShGlobalUniform *globalUniform,
                            const QrDrawFrameInfo &drawInfo,
                            bool sunShaftsOn,
                            bool lightShaftsOn,
                            NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    const bool levelFogOn = IsLevelFogActive(globalUniform, drawInfo);
    out.enabled = sunShaftsOn || lightShaftsOn || levelFogOn;
    out.levelFogActive = levelFogOn;
    out.levelFogDensity = levelFogOn ? drawInfo.pLevelFogParams->density : 0.0f;
    for (int k = 0; k < 3; k++)
    {
        out.levelFogColor[k] = levelFogOn
            ? std::clamp(drawInfo.pLevelFogParams->color.data[k], 0.0f, 1.0f)
            : 1.0f;
    }
}

void FillLevelFogUniform(ShGlobalUniform *gu, const QrDrawFrameInfo &drawInfo)
{
    if (drawInfo.pLevelFogParams == nullptr)
    {
        QR_SET_VEC3(gu->levelFogColorDensity, 0.0f, 0.0f, 0.0f);
        gu->levelFogColorDensity[3] = 0.0f;
        QR_SET_VEC3(gu->levelFogSkyBlend, 0.0f, 0.0f, 0.0f);
        return;
    }

    QR_SET_VEC3_A(gu->levelFogColorDensity, drawInfo.pLevelFogParams->color.data);
    QR_MAX_VEC3(gu->levelFogColorDensity, 0.0f);
    gu->levelFogColorDensity[3] = (gu->coreQ2RTX != 0u)
        ? 0.0f
        : std::max(drawInfo.pLevelFogParams->density, 0.0f);

    QR_SET_VEC3(gu->levelFogSkyBlend, 0.0f, 0.0f, 0.0f);
    gu->levelFogSkyBlend[0] = std::clamp(drawInfo.pLevelFogParams->skyBlend, 0.0f, 1.0f);
    gu->levelFogSkyBlend[1] = IsLevelFogActive(gu, drawInfo) ? 1.0f : 0.0f;
    gu->levelFogSkyBlend[3] = 0.0f;
}

float ResolveUnderwaterMurkSoftness(const QrPostEffectsUnderwaterParams *uw)
{
    if (uw != nullptr && uw->murkSoftnessConfigured != 0)
    {
        return std::isfinite(uw->murkSoftness)
            ? std::clamp(uw->murkSoftness, 0.0f, 2.0f)
            : QR_DEFAULT_UNDERWATER_MURK_SOFTNESS;
    }
    return QR_DEFAULT_UNDERWATER_MURK_SOFTNESS;
}

void PopulateGodRaysInputs(const QrDrawFrameInfo &drawInfo,
                           uint32_t frameIndex,
                           const ShGlobalUniform *globalUniform,
                           Scene &scene,
                           LightManager::LightShaft *lightShaftScratch,
                           NvrhiFrameSkeleton::SkyFrameInputs::GodRays &out)
{
    static constexpr float kGodRaysRadianceScale = 50.0f;
    static constexpr float kStepScales[5] = { 2.0f, 1.5f, 1.0f, 0.75f, 0.5f };

    const float godRaysIntensity =
        (drawInfo.pSkyParams == nullptr) ? 1.0f : std::max(drawInfo.pSkyParams->godRaysIntensity, 0.0f);
    const bool godRaysEnabled =
        ((drawInfo.pSkyParams == nullptr) || (drawInfo.pSkyParams->godRaysEnabled != 0)) &&
        (godRaysIntensity > 0.0f);

    float sunColor[3] = {}, sunDir[3] = {}, sunAngularRadius = 0.0047f;
    const bool sunExists = scene.GetLightManager()->GetLastDirectionalLight(sunColor, sunDir, &sunAngularRadius);
    const bool useSkyBrightest =
        (drawInfo.pSkyParams != nullptr) &&
        (drawInfo.pSkyParams->skyType == QR_SKY_TYPE_RASTERIZED_GEOMETRY) &&
        (drawInfo.pSkyParams->godRaysFromSkyTexture != 0);
    const bool sunShaftsOn = godRaysEnabled && (sunExists || useSkyBrightest);

    const bool lightShaftsEnabled = drawInfo.pSkyParams != nullptr && drawInfo.pSkyParams->lightShaftsEnabled != 0;
    const uint32_t lightShaftCount = lightShaftsEnabled
        ? scene.GetLightManager()->CollectLightShafts(
              lightShaftScratch, LightManager::MAX_LIGHT_SHAFTS,
              globalUniform->cameraPosition, globalUniform->volumeCameraFar)
        : 0;
    const bool lightShaftsOn = lightShaftCount > 0;

    ApplyLevelFogToGodRays(globalUniform, drawInfo, sunShaftsOn, lightShaftsOn, out);
    out.intensity = kGodRaysRadianceScale * godRaysIntensity;
    out.eccentricity = 0.75f;
    const uint32_t quality = (drawInfo.pSkyParams != nullptr) ? std::min(drawInfo.pSkyParams->godRaysQuality, 4u) : 2u;
    out.sunStepScale = kStepScales[quality];
    out.lightShaftCount = lightShaftCount;
    out.lightShafts = lightShaftsOn ? lightShaftScratch : nullptr;

    PopulateLightShaftSkySettings(drawInfo.pSkyParams, out);
    out.murkSoftness = ResolveUnderwaterMurkSoftness(drawInfo.postEffectParams.pUnderwater);
    PopulateGodRaysSunDirections(drawInfo.pSkyParams, sunShaftsOn, useSkyBrightest, sunDir, sunColor, out);
    if (!sunShaftsOn && lightShaftsOn)
    {
        PopulateFallbackShaftDirection(lightShaftScratch[0], out);
    }
    PopulateGodRaysWorldBounds(scene, frameIndex, out);
}

void NormalizeDirectionOrFallback(const float inVec[3], const float fallback[3], float outVec[3])
{
    const float x = std::isfinite(inVec[0]) ? inVec[0] : 0.0f;
    const float y = std::isfinite(inVec[1]) ? inVec[1] : 0.0f;
    const float z = std::isfinite(inVec[2]) ? inVec[2] : 0.0f;
    const float lenSq = x * x + y * y + z * z;
    if (lenSq > 1e-8f)
    {
        const float invLen = 1.0f / std::sqrt(lenSq);
        outVec[0] = x * invLen;
        outVec[1] = y * invLen;
        outVec[2] = z * invLen;
        return;
    }

    outVec[0] = fallback[0];
    outVec[1] = fallback[1];
    outVec[2] = fallback[2];
}

DistortionPrimitive ConvertQrDistortionPrimitive(const QrDistortionPrimitive &src)
{
    DistortionPrimitive dst;
    dst.type = static_cast<DistortionPrimitiveType>(src.type);
    for (int i = 0; i < 3; ++i)
    {
        dst.position[i] = src.position.data[i];
        dst.axis[i] = src.axis.data[i];
    }
    dst.radius = src.radius;
    dst.height = src.height;
    dst.strength = src.strength;
    dst.frequency = src.frequency;
    dst.speed = src.speed;
    dst.dispersion = src.dispersion;
    dst.rimHighlight = src.rimHighlight;
    dst.fade = src.fade;
    dst.seed = src.seed;
    return dst;
}

void PopulateDistortionAndOpticalInputs(std::mutex &distortionUploadMutex,
                                        const std::vector<QrDistortionPrimitive> &frameDistortions,
                                        std::vector<DistortionPrimitive> &convertedDistortions,
                                        const ShGlobalUniform &globalUniform,
                                        NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    sky.currentTime = globalUniform.time;

    convertedDistortions.clear();
    {
        std::lock_guard<std::mutex> lock(distortionUploadMutex);
        convertedDistortions.reserve(frameDistortions.size());
        for (const QrDistortionPrimitive &prim : frameDistortions)
        {
            convertedDistortions.push_back(ConvertQrDistortionPrimitive(prim));
        }
    }
    sky.distortionPrimitives = convertedDistortions.empty() ? nullptr : convertedDistortions.data();
    sky.distortionPrimitiveCount = static_cast<uint32_t>(convertedDistortions.size());
}

float SanitizeClamped(float value, float lo, float hi, float fallback)
{
    return std::isfinite(value) ? std::clamp(value, lo, hi) : fallback;
}

void PopulateProceduralAtmosphere(const QrDrawFrameSkyParams &skyParams,
                                  float frameTime,
                                  RhiProceduralSkyPass::Params &p)
{
    static constexpr float kDefaultSunFallback[3] = { 0.303f, 0.505f, 0.808f };
    p.sunDirection[3] = skyParams.proceduralSunEnabled ? 1.0f : 0.0f;
    NormalizeDirectionOrFallback(skyParams.proceduralSunDirection.data, kDefaultSunFallback, p.sunDirection);

    p.sunTint[0] = std::max(0.0f, skyParams.proceduralSunTint.data[0]);
    p.sunTint[1] = std::max(0.0f, skyParams.proceduralSunTint.data[1]);
    p.sunTint[2] = std::max(0.0f, skyParams.proceduralSunTint.data[2]);
    p.sunTint[3] = std::isfinite(skyParams.proceduralSunStrength)
        ? std::max(0.0f, skyParams.proceduralSunStrength)
        : 1.0f;

    const float defaultMoonFallback[3] = { -p.sunDirection[0], -p.sunDirection[1], -p.sunDirection[2] };
    NormalizeDirectionOrFallback(skyParams.proceduralMoonDirection.data, defaultMoonFallback, p.moonDirection);
    p.moonDirection[3] = 0.022f * SanitizeClamped(skyParams.proceduralMoonSize, 0.0f, 10.0f, 1.0f);

    p.moonParams[0] = std::max(0.0f, skyParams.proceduralMoonColor.data[0]);
    p.moonParams[1] = std::max(0.0f, skyParams.proceduralMoonColor.data[1]);
    p.moonParams[2] = std::max(0.0f, skyParams.proceduralMoonColor.data[2]);
    p.moonParams[3] = std::isfinite(skyParams.proceduralMoonPhase) ? skyParams.proceduralMoonPhase : -1.0f;

    p.atmosphereParams[0] = SanitizeClamped(skyParams.atmosphereDensity, 0.0f, 4.0f, 1.0f);
    p.atmosphereParams[1] = SanitizeClamped(skyParams.atmosphereMie, 0.0f, 4.0f, 1.0f);
    p.atmosphereParams[2] = SanitizeClamped(skyParams.atmosphereOzone, 0.0f, 4.0f, 1.0f);
    p.atmosphereParams[3] = std::isfinite(skyParams.celestialRotationRadians)
        ? skyParams.celestialRotationRadians
        : 0.0f;

    p.starParams[0] = skyParams.proceduralStarsEnabled ? 1.0f : 0.0f;
    p.starParams[1] = SanitizeClamped(skyParams.proceduralStarDensity, 0.0f, 4.0f, 1.0f);
    p.starParams[2] = SanitizeClamped(skyParams.proceduralStarIntensity, 0.0f, 5.0f, 1.0f);
    p.starParams[3] = frameTime;
}

void PopulateLegacyProceduralSun(const float sunDir[3], bool hasSun, RhiProceduralSkyPass::Params &p)
{
    static constexpr float kDefaultSunFallback[3] = { 0.303f, 0.505f, 0.808f };
    p.sunDirection[3] = hasSun ? 1.0f : 0.0f;
    if (hasSun)
    {
        p.sunDirection[0] = -sunDir[0];
        p.sunDirection[1] = -sunDir[1];
        p.sunDirection[2] = -sunDir[2];
    }
    else
    {
        p.sunDirection[0] = kDefaultSunFallback[0];
        p.sunDirection[1] = kDefaultSunFallback[1];
        p.sunDirection[2] = kDefaultSunFallback[2];
    }
}

struct ProceduralSkySunState
{
    bool applyLegacySunColor = false;
    bool hasActiveDirLight = false;
    float dirLightToSource[3] = {};
};

ProceduralSkySunState ConfigureProceduralSkySunAndTint(const QrDrawFrameSkyParams *pSkyParams,
                                                         const ShGlobalUniform *globalUniform,
                                                         Scene &scene,
                                                         RhiProceduralSkyPass::Params &p,
                                                         float outSunColor[3])
{
    p.skyTint[0] = globalUniform->skyColorDefault[0];
    p.skyTint[1] = globalUniform->skyColorDefault[1];
    p.skyTint[2] = globalUniform->skyColorDefault[2];

    const bool configured =
        pSkyParams != nullptr && pSkyParams->proceduralAtmosphereConfigured != 0;
    p.skyTint[3] = configured ? 1.0f : 0.0f;

    p.sunDiscColor[0] = p.sunDiscColor[1] = p.sunDiscColor[2] = 1.0f;
    if (pSkyParams != nullptr)
    {
        p.sunDiscColor[0] = pSkyParams->sunDiscColor.data[0];
        p.sunDiscColor[1] = pSkyParams->sunDiscColor.data[1];
        p.sunDiscColor[2] = pSkyParams->sunDiscColor.data[2];
    }

    float sunDir[3] = {};
    float sunAngularRadius = 0.0047f;
    const bool hasSun = scene.GetLightManager()->GetLastDirectionalLight(outSunColor, sunDir, &sunAngularRadius);
    if (configured)
    {
        PopulateProceduralAtmosphere(*pSkyParams, globalUniform->time, p);
    }
    else
    {
        PopulateLegacyProceduralSun(sunDir, hasSun, p);
    }

    p.skyParams[0] = globalUniform->skyColorMultiplier;
    p.skyParams[1] = globalUniform->skyColorSaturation;
    p.skyParams[2] = (globalUniform->sdrLightingParams[0] > 0.0f) ? kSdrSunDiscIntensity : 30.0f;
    float sunDiscSize = pSkyParams != nullptr ? pSkyParams->sunDiscSize : 1.0f;
    sunDiscSize = std::isfinite(sunDiscSize) ? std::clamp(sunDiscSize, 0.0f, 10.0f) : 1.0f;
    p.skyParams[3] = 0.025f * sunDiscSize;

    ProceduralSkySunState state;
    state.applyLegacySunColor = !configured && hasSun;
    const float dirLum = outSunColor[0] + outSunColor[1] + outSunColor[2];
    const float rawToSource[3] = { -sunDir[0], -sunDir[1], -sunDir[2] };
    const float lenSq = rawToSource[0] * rawToSource[0] +
                        rawToSource[1] * rawToSource[1] +
                        rawToSource[2] * rawToSource[2];
    if (hasSun && dirLum > 0.0f && lenSq > 1.0e-8f)
    {
        const float invLen = 1.0f / std::sqrt(lenSq);
        state.dirLightToSource[0] = rawToSource[0] * invLen;
        state.dirLightToSource[1] = rawToSource[1] * invLen;
        state.dirLightToSource[2] = rawToSource[2] * invLen;
        state.hasActiveDirLight = true;
    }
    return state;
}

void PopulateCloudShadowCasterDirection(const RhiProceduralSkyPass::Params &p,
                                        const ProceduralSkySunState &sunState,
                                        RhiCloudsPass::ShadowParams &cloudsShadow)
{
    if (sunState.hasActiveDirLight && sunState.dirLightToSource[2] > -0.04f)
    {
        cloudsShadow.sunDirection[0] = sunState.dirLightToSource[0];
        cloudsShadow.sunDirection[1] = sunState.dirLightToSource[1];
        cloudsShadow.sunDirection[2] = sunState.dirLightToSource[2];
        cloudsShadow.cloudMarch[2] = 1.0f;
        return;
    }

    cloudsShadow.sunDirection[0] = p.sunDirection[0];
    cloudsShadow.sunDirection[1] = p.sunDirection[1];
    cloudsShadow.sunDirection[2] = p.sunDirection[2];
    const bool zeroStrengthProceduralSun = p.skyTint[3] > 0.5f && p.sunTint[3] <= 1e-3f;
    cloudsShadow.cloudMarch[2] = (p.sunDirection[3] <= 0.5f || zeroStrengthProceduralSun) ? -1.0f : 0.0f;
}

void AssignCloudShadowPlacement(const RhiCloudsPass *pCloudsPass,
                                const RhiCloudsPass::LayerParams &clouds,
                                const RhiCloudsPass::ShadowParams &shadow,
                                uint32_t cloudsQuality,
                                bool volumeEnabled,
                                ShGlobalUniform *pUniform)
{
    if (pUniform == nullptr)
    {
        return;
    }
    if (!volumeEnabled || pCloudsPass == nullptr)
    {
        std::memset(pUniform->cloudShadowPlacement, 0, sizeof(pUniform->cloudShadowPlacement));
        return;
    }
    const auto placement = pCloudsPass->ResolveShadowPlacement(clouds, shadow, cloudsQuality);
    std::memcpy(pUniform->cloudShadowPlacement, placement.data(), sizeof(pUniform->cloudShadowPlacement));
}

void SyncRenderedCloudShadowPlacement(const RhiCloudsPass *pCloudsPass,
                                      ShGlobalUniform *pUniform,
                                      bool renderUiOnly)
{
    if (renderUiOnly || pUniform == nullptr || pCloudsPass == nullptr || !pCloudsPass->IsCreated())
    {
        return;
    }
    if (pUniform->skyType != SKY_TYPE_PROCEDURAL || pUniform->cloudLayerMotion[1] <= 0.0f)
    {
        return;
    }
    std::memcpy(pUniform->cloudShadowPlacement,
                pCloudsPass->GetShadowPlacement(),
                sizeof(pUniform->cloudShadowPlacement));
}

struct ProceduralSkyWiringContext
{
    const RhiCloudsPass *cloudsPass = nullptr;
    const RhiProceduralSkyPass *skyPass = nullptr;
    ShGlobalUniform *mutableUniform = nullptr;
};

void NormalizeVec3Or(const float src[3], const float fallback[3], float dst[3])
{
    const float lenSq = src[0] * src[0] + src[1] * src[1] + src[2] * src[2];
    if (lenSq > 1.0e-8f)
    {
        const float invLen = 1.0f / std::sqrt(lenSq);
        dst[0] = src[0] * invLen;
        dst[1] = src[1] * invLen;
        dst[2] = src[2] * invLen;
    }
    else
    {
        dst[0] = fallback[0];
        dst[1] = fallback[1];
        dst[2] = fallback[2];
    }
}

bool PopulateSinglePlanetSlot(const QrSkyPlanet &src,
                              uint32_t outSlot,
                              RhiProceduralSkyPass::CosmicParams &cp)
{
    if (src.enabled == QR_FALSE || src.angularRadius <= 1.0e-4f)
    {
        return false;
    }

    const float fallbackDir[3] = { 0.45f, 0.35f, 0.82f };
    const float fallbackRing[3] = { 0.35f, -0.45f, 0.82f };
    NormalizeVec3Or(src.direction.data, fallbackDir, cp.planetDirRadius[outSlot]);
    cp.planetDirRadius[outSlot][3] = std::clamp(src.angularRadius, 0.0f, 0.55f);

    cp.planetAlbedoSeed[outSlot][0] = std::max(src.albedoTint.data[0], 0.0f);
    cp.planetAlbedoSeed[outSlot][1] = std::max(src.albedoTint.data[1], 0.0f);
    cp.planetAlbedoSeed[outSlot][2] = std::max(src.albedoTint.data[2], 0.0f);
    cp.planetAlbedoSeed[outSlot][3] = src.seed;

    cp.planetAtmo[outSlot][0] = std::max(src.atmosphereColor.data[0], 0.0f);
    cp.planetAtmo[outSlot][1] = std::max(src.atmosphereColor.data[1], 0.0f);
    cp.planetAtmo[outSlot][2] = std::max(src.atmosphereColor.data[2], 0.0f);
    cp.planetAtmo[outSlot][3] = std::max(src.atmosphereDensity, 0.0f);

    const bool ringsOn = src.ringsEnabled != QR_FALSE && src.ringOuterRadius > src.ringInnerRadius;
    NormalizeVec3Or(src.ringNormal.data, fallbackRing, cp.planetRingNormalInner[outSlot]);
    cp.planetRingNormalInner[outSlot][3] = ringsOn ? std::max(src.ringInnerRadius, 1.02f) : 0.0f;

    cp.planetRingColorOuter[outSlot][0] = std::max(src.ringColor.data[0], 0.0f);
    cp.planetRingColorOuter[outSlot][1] = std::max(src.ringColor.data[1], 0.0f);
    cp.planetRingColorOuter[outSlot][2] = std::max(src.ringColor.data[2], 0.0f);
    cp.planetRingColorOuter[outSlot][3] = ringsOn ? std::max(src.ringOuterRadius, 1.15f) : 0.0f;

    cp.planetMeta[outSlot][0] = float(uint32_t(src.surfaceType));
    cp.planetMeta[outSlot][1] = ringsOn ? 1.0f : 0.0f;
    return true;
}

void PopulateCosmicAndPlanetParams(const QrDrawFrameSkyParams *pSkyParams,
                                   float timeSeconds,
                                   float baseWind,
                                   RhiProceduralSkyPass::CosmicParams &cp)
{
    cp = {};
    if (pSkyParams == nullptr)
    {
        return;
    }

    cp.cosmicConfig[0] = float(uint32_t(pSkyParams->proceduralCosmicStyle));
    cp.cosmicConfig[1] = std::max(pSkyParams->proceduralCosmicIntensity, 0.0f);
    cp.cosmicConfig[2] = pSkyParams->proceduralCosmicSeed;
    cp.cosmicConfig[3] = pSkyParams->proceduralCosmicScale > 0.0f ? pSkyParams->proceduralCosmicScale : 1.0f;

    cp.cosmicPrimary[0] = std::max(pSkyParams->proceduralCosmicPrimaryColor.data[0], 0.0f);
    cp.cosmicPrimary[1] = std::max(pSkyParams->proceduralCosmicPrimaryColor.data[1], 0.0f);
    cp.cosmicPrimary[2] = std::max(pSkyParams->proceduralCosmicPrimaryColor.data[2], 0.0f);
    cp.cosmicPrimary[3] = std::clamp(pSkyParams->proceduralSpaceFactor, 0.0f, 1.0f);

    cp.cosmicSecondary[0] = std::max(pSkyParams->proceduralCosmicSecondaryColor.data[0], 0.0f);
    cp.cosmicSecondary[1] = std::max(pSkyParams->proceduralCosmicSecondaryColor.data[1], 0.0f);
    cp.cosmicSecondary[2] = std::max(pSkyParams->proceduralCosmicSecondaryColor.data[2], 0.0f);
    cp.cosmicSecondary[3] = 1.0f;

    const bool cirrusOn = pSkyParams->proceduralCirrusEnabled != QR_FALSE &&
                          pSkyParams->proceduralCirrusCoverage < 0.999f &&
                          pSkyParams->proceduralCirrusDensity > 0.0f;
    const float cirrusHeight = pSkyParams->proceduralCirrusHeightMeters > 0.0f
        ? pSkyParams->proceduralCirrusHeightMeters
        : 9500.0f;
    const float cirrusWindScale = pSkyParams->proceduralCirrusWindScale > 0.0f
        ? pSkyParams->proceduralCirrusWindScale
        : 1.0f;
    const float cirrusBaseWind = std::abs(baseWind) > 1.0e-3f ? baseWind : 0.8f;

    cp.cirrusParams[0] = cirrusOn ? 1.0f : 0.0f;
    cp.cirrusParams[1] = std::clamp(pSkyParams->proceduralCirrusCoverage, 0.0f, 0.99f);
    cp.cirrusParams[2] = std::max(pSkyParams->proceduralCirrusDensity, 0.0f);
    cp.cirrusParams[3] = cirrusHeight;
    cp.cirrusMotion[0] = cirrusBaseWind * cirrusWindScale;
    cp.cirrusMotion[1] = timeSeconds;
    cp.cirrusMotion[2] = pSkyParams->celestialRotationRadians;

    uint32_t outCount = 0;
    for (uint32_t i = 0; i < QR_MAX_SKY_PLANETS; ++i)
    {
        if (PopulateSinglePlanetSlot(pSkyParams->proceduralPlanets[i], outCount, cp))
        {
            ++outCount;
        }
    }
    cp.cirrusMotion[3] = float(outCount);
}

void FillProceduralCubemapFaceBasis(float (&faceBasis)[18][4])
{
    constexpr float PI = 3.14159265358979323846f;
    const float faceAngles[6][2] = {
        { 0.0f, PI / 2.0f }, { 0.0f, -PI / 2.0f }, { -PI / 2.0f, 0.0f },
        { PI / 2.0f, 0.0f }, { 0.0f, 0.0f }, { 0.0f, PI },
    };
    float view[16];
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    for (uint32_t face = 0; face < 6; ++face)
    {
        Matrix::GetViewMatrix(view, origin, faceAngles[face][0], faceAngles[face][1], 0.0f);
        faceBasis[face * 3 + 0][0] = view[0]; faceBasis[face * 3 + 0][1] = view[4]; faceBasis[face * 3 + 0][2] = view[8];
        faceBasis[face * 3 + 1][0] = view[1]; faceBasis[face * 3 + 1][1] = view[5]; faceBasis[face * 3 + 1][2] = view[9];
        faceBasis[face * 3 + 2][0] = view[2]; faceBasis[face * 3 + 2][1] = view[6]; faceBasis[face * 3 + 2][2] = view[10];
    }
}

void UpdateCloudMotionUniforms(uint32_t skyType,
                               const ProceduralSkyWiringContext &ctx,
                               const NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    const auto &p = sky.proceduralSkyParams;
    const bool cloudsEnabled = skyType == SKY_TYPE_PROCEDURAL && sky.cloudsLayer;
    const bool volumeEnabled = cloudsEnabled &&
                               ctx.cloudsPass != nullptr && ctx.cloudsPass->IsCreated() &&
                               ctx.skyPass != nullptr && ctx.skyPass->IsCreated();
    ctx.mutableUniform->cloudLayerMotion[0] = cloudsEnabled ? p.cloudParams[2] : 0.0f;
    ctx.mutableUniform->cloudLayerMotion[1] = volumeEnabled ? p.cloudLayer[0] : 0.0f;
    ctx.mutableUniform->cloudLayerMotion[2] = volumeEnabled ? p.cloudLayer[1] : 0.0f;
    ctx.mutableUniform->cloudLayerMotion[3] = cloudsEnabled ? std::clamp(p.skyParams[1], 0.0f, 1.0f) : 0.0f;
    AssignCloudShadowPlacement(ctx.cloudsPass, sky.cloudsParams, sky.cloudsShadowParams,
                               sky.cloudsQuality, volumeEnabled, ctx.mutableUniform);
}

void PopulateProceduralSkyFrameInputs(const QrDrawFrameInfo &drawInfo,
                                      const ShGlobalUniform *globalUniform,
                                      Scene &scene,
                                      const ProceduralSkyWiringContext &ctx,
                                      NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    RhiProceduralSkyPass::Params p = {};
    float sunColor[3] = {};
    const ProceduralSkySunState sunState = ConfigureProceduralSkySunAndTint(
        drawInfo.pSkyParams, globalUniform, scene, p, sunColor);

    const uint32_t cloudsQuality = drawInfo.pSkyParams != nullptr
        ? std::min(drawInfo.pSkyParams->skyCloudsQuality, uint32_t(QR_SKY_CLOUDS_MAX_QUALITY))
        : 2;
    float cloudAltitude = 3500.0f;
    float cloudThickness = 2250.0f;

    p.cloudColor[3] = globalUniform->time;
    if (drawInfo.pSkyParams != nullptr)
    {
        const float *c = &drawInfo.pSkyParams->skyCubemapRotationTransform.matrix[0][0];
        p.cloudColor[0] = c[0];
        p.cloudColor[1] = c[1];
        p.cloudColor[2] = c[2];
        p.cloudParams[0] = c[3];
        p.cloudParams[1] = c[4];
        p.cloudParams[2] = c[5];
        p.cloudParams[3] = c[6];
        cloudAltitude = c[7] > 0.0f ? c[7] : cloudAltitude;
        cloudThickness = c[8] > 0.0f ? c[8] : cloudThickness;
    }

    const bool shapeCfg = drawInfo.pSkyParams != nullptr &&
                          drawInfo.pSkyParams->proceduralCloudsShapeConfigured != 0;
    const float cloudScale = shapeCfg ? std::clamp(drawInfo.pSkyParams->proceduralCloudsScale, 0.20f, 5.0f) : 1.0f;
    const float cloudDetail = shapeCfg ? std::clamp(drawInfo.pSkyParams->proceduralCloudsDetail, 0.0f, 1.0f) : 0.45f;
    const float cloudType = shapeCfg ? std::clamp(drawInfo.pSkyParams->proceduralCloudsType, 0.0f, 1.0f) : 0.55f;
    const float cloudSilverLining =
        shapeCfg ? std::clamp(drawInfo.pSkyParams->proceduralCloudsSilverLining, 0.0f, 2.5f) : 1.0f;
    const float cloudSoftness = shapeCfg ? std::clamp(drawInfo.pSkyParams->proceduralCloudsSoftness, 0.0f, 1.0f) : 0.45f;

    const float wind = RhiCloudsPass::GetWindSpeed(p.cloudParams[2], cloudAltitude);
    p.cloudParams[2] = wind;
    p.cloudLayer[0] = cloudAltitude;
    p.cloudLayer[1] = cloudThickness;
    p.cloudLayer[2] = 1.0f;
    p.cloudLayer[3] = 1.0f;
    p.cloudAnchor[0] = globalUniform->cameraPosition[0];
    p.cloudAnchor[1] = globalUniform->cameraPosition[1];
    p.cloudAnchor[2] = globalUniform->cameraPosition[2];
    p.cloudAnchor[3] = cloudDetail;
    p.cloudShape[0] = cloudScale;
    p.cloudShape[1] = cloudType;
    p.cloudShape[2] = cloudSilverLining;
    p.cloudShape[3] = cloudSoftness;
    FillProceduralCubemapFaceBasis(p.faceBasis);

    RhiCloudsPass::LayerParams clouds = {};
    static_assert(offsetof(RhiCloudsPass::LayerParams, cloudMarch) == sizeof(RhiProceduralSkyPass::Params),
                  "the layer params must start with the procedural sky params");
    std::memcpy(&clouds, &p, sizeof(p));
    if (sunState.applyLegacySunColor)
    {
        clouds.sunDiscColor[0] = sunColor[0];
        clouds.sunDiscColor[1] = sunColor[1];
        clouds.sunDiscColor[2] = sunColor[2];
    }
    clouds.cloudParams[2] = wind;
    clouds.cloudMarch[0] = float(RhiCloudsPass::GetViewSteps(cloudsQuality));
    clouds.cloudMarch[2] = cloudDetail;
    clouds.cloudMarch[3] = 0.72f;
    sky.cloudsParams = clouds;

    RhiCloudsPass::ShadowParams cloudsShadow = {};
    PopulateCloudShadowCasterDirection(p, sunState, cloudsShadow);
    cloudsShadow.sunDirection[3] = cloudAltitude;
    cloudsShadow.cloudLayer[0] = cloudThickness;
    cloudsShadow.cloudLayer[1] = p.cloudParams[0];
    cloudsShadow.cloudLayer[2] = p.cloudParams[1];
    cloudsShadow.cloudLayer[3] = clouds.cloudMarch[2];
    cloudsShadow.cloudMarch[0] = p.cloudColor[3];
    cloudsShadow.cloudMarch[1] = wind;
    std::memcpy(cloudsShadow.cloudShape, p.cloudShape, sizeof(cloudsShadow.cloudShape));
    sky.cloudsShadowParams = cloudsShadow;
    sky.cloudsLayer = p.cloudParams[3] > 0.5f && p.skyParams[1] > 0.0f;
    sky.cloudsQuality = cloudsQuality;
    sky.proceduralSkyParams = p;

    UpdateCloudMotionUniforms(globalUniform->skyType, ctx, sky);
    PopulateCosmicAndPlanetParams(drawInfo.pSkyParams, globalUniform->time, wind, sky.proceduralCosmicParams);
    std::memcpy(sky.proceduralCosmicParams.faceBasis, p.faceBasis, sizeof(p.faceBasis));
    PopulateProceduralSkyCosmicUniform(p, sky.proceduralCosmicParams, globalUniform->skyType, false, ctx.mutableUniform);
}

}

void VulkanDevice::SetSpatialConvention(const QrSpatialConvention *pConvention)
{
    if (pConvention == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (spatialFrameLocked.load(std::memory_order_acquire))
    {
        throw QrException(QR_WRONG_FUNCTION_CALL, "The spatial convention must be set before spatial uploads");
    }

    if (!spatialFrame.Configure(*pConvention))
    {
        throw QrException(QR_WRONG_ARGUMENT, "Invalid spatial convention");
    }

    spatialConvention = *pConvention;
}

void VulkanDevice::GetSpatialConvention(QrSpatialConvention *pConvention) const
{
    if (pConvention == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (pConvention->size < sizeof(QrSpatialConvention))
    {
        throw QrException(QR_WRONG_ARGUMENT, "QrSpatialConvention size is too small");
    }

    *pConvention = spatialConvention;
}

void VulkanDevice::SetSmokeWindDirection(const QrFloat3D *pDirection)
{
    if (pDirection == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    std::lock_guard<std::mutex> lock(fogAndSmokeMutex);
    smokeWindDirection = *pDirection;
    smokeWindDirectionSet = true;
}

void VulkanDevice::GetSmokeWindDirection(QrFloat3D *pDirection) const
{
    if (pDirection == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    std::lock_guard<std::mutex> lock(fogAndSmokeMutex);
    *pDirection = smokeWindDirection;
}

void VulkanDevice::SetSmokeRenderMode(QrSmokeRenderMode mode)
{
    if (mode != QR_SMOKE_RENDER_MODE_VOLUMETRIC &&
        mode != QR_SMOKE_RENDER_MODE_LEGACY)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Invalid QrSmokeRenderMode");
    }

    std::lock_guard<std::mutex> lock(fogAndSmokeMutex);
    smokeRenderMode = mode;
}

namespace
{

void FillVolumetricSmokeInputs(const RasterizedDataCollector *collector,
                               QrSmokeRenderMode smokeRenderMode,
                               std::vector<VolumetricSmokePuff> &compactedOut,
                               const VolumetricSmokeCullParams *pCullParams,
                               NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    compactedOut.clear();
    sky.volumetricSmokePuffs = nullptr;
    sky.volumetricSmokePuffCount = 0u;
    sky.volumetricSmokeEnabled = (smokeRenderMode == QR_SMOKE_RENDER_MODE_VOLUMETRIC);
    sky.hostVolumetricSmokeEnabled = sky.volumetricSmokeEnabled;
    sky.volumetricSmokeCompacted = false;
    if (collector == nullptr || !sky.volumetricSmokeEnabled)
    {
        return;
    }
    const std::vector<VolumetricSmokePuff> &rawPuffs = collector->GetVolumetricSmokePuffs();
    if (rawPuffs.empty())
    {
        return;
    }
    CompactVolumetricSmokePuffs(
        rawPuffs.data(), static_cast<uint32_t>(rawPuffs.size()), compactedOut,
        MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS, pCullParams);
    sky.volumetricSmokePuffs = compactedOut.empty() ? nullptr : compactedOut.data();
    sky.volumetricSmokePuffCount = static_cast<uint32_t>(compactedOut.size());
    sky.volumetricSmokeCompacted = true;
}

}

void VulkanDevice::GetSmokeRenderMode(QrSmokeRenderMode *pMode) const
{
    if (pMode == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    std::lock_guard<std::mutex> lock(fogAndSmokeMutex);
    *pMode = smokeRenderMode;
}

void VulkanDevice::LockSpatialFrame()
{
    if (!spatialFrameLocked.load(std::memory_order_relaxed))
    {
        spatialFrameLocked.store(true, std::memory_order_release);
    }
}

void VulkanDevice::FlushPendingPreFrameCmdLocked(uint32_t targetSlot)
{
    if (pendingPreFrameCmd == VK_NULL_HANDLE)
    {
        return;
    }

    const uint32_t leftoverSlot = pendingPreFrameCmdFrameIndex;
    if (waitForOutOfFrameFence[leftoverSlot])
    {
        Utils::WaitAndResetFence(device, outOfFrameFences[leftoverSlot]);
        waitForOutOfFrameFence[leftoverSlot] = false;
    }
    cmdManager->SubmitForFrame(leftoverSlot,
                               pendingPreFrameCmd,
                               VK_NULL_HANDLE, 0,
                               VK_NULL_HANDLE,
                               outOfFrameFences[leftoverSlot]);
    pendingPreFrameCmd = VK_NULL_HANDLE;
    if (leftoverSlot == targetSlot)
    {
        Utils::WaitAndResetFence(device, outOfFrameFences[leftoverSlot]);
    }
    else
    {
        waitForOutOfFrameFence[leftoverSlot] = true;
    }
}

void VulkanDevice::SubmitInFrameMaterialCmdLocked(uint32_t frameIndex)
{
    VkCommandBuffer materialCmd = currentFrameState.GetInFrameMaterialCmdAndRemove();
    if (materialCmd == VK_NULL_HANDLE)
    {
        return;
    }

    if (waitForOutOfFrameFence[frameIndex])
    {
        Utils::WaitAndResetFence(device, outOfFrameFences[frameIndex]);
        waitForOutOfFrameFence[frameIndex] = false;
    }
    cmdManager->SubmitForFrame(frameIndex,
                               materialCmd,
                               VK_NULL_HANDLE, 0,
                               VK_NULL_HANDLE,
                               outOfFrameFences[frameIndex]);
    waitForOutOfFrameFence[frameIndex] = true;
}

void VulkanDevice::FinishFrameAndEndState(uint32_t frameIndex)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    SubmitInFrameMaterialCmdLocked(frameIndex);
    currentFrameState.OnEndFrame();
}

VkCommandBuffer VulkanDevice::BeginFrame(const QrStartFrameInfo &startInfo)
{
    using Clock = std::chrono::steady_clock;

    const Clock::time_point beginStart = Clock::now();
    const uint32_t previousFrameIndex = currentFrameState.GetFrameIndex();
    const uint32_t nextFrameIndex = currentFrameState.PeekNextFrameIndex();

    const bool rhiActive = nvrhiFrameSkeleton != nullptr && !nvrhiFrameSkeleton->IsUnavailable() &&
                           rhiFrameContext != nullptr && rhiFrameContext->IsCreated();

    const Clock::time_point fenceWaitStart = Clock::now();
    if (rhiActive)
    {
        rhiFrameContext->WaitForSlot(nextFrameIndex);
    }
    if (frameFenceSubmitted[nextFrameIndex])
    {
        Utils::WaitAndResetFence(device, frameFences[nextFrameIndex]);
        frameFenceSubmitted[nextFrameIndex] = false;
    }
    if (waitForOutOfFrameFence[nextFrameIndex])
    {
        Utils::WaitAndResetFence(device, outOfFrameFences[nextFrameIndex]);
        waitForOutOfFrameFence[nextFrameIndex] = false;
    }
    const Clock::time_point fenceWaitEnd = Clock::now();

    swapchain->RequestPresentMode(startInfo.presentMode);
    swapchain->SetMaxFrameLatency(startInfo.maxFrameLatency);
    swapchain->SetFullscreenExclusive(startInfo.wantFullscreenExclusive != 0, startInfo.hasFocus != 0);
    swapchain->PrepareForFrame();

    const uint32_t frameIndex = nextFrameIndex;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    {
        std::lock_guard<std::mutex> materialLock(materialUploadMutex);

        FlushPendingPreFrameCmdLocked(frameIndex);
        pendingPreFrameCmd = currentFrameState.GetPreFrameCmdAndRemove(previousFrameIndex);
        pendingPreFrameCmdFrameIndex = previousFrameIndex;

        const uint32_t incrementedFrameIndex = currentFrameState.IncrementFrameIndexAndGet();
        assert(incrementedFrameIndex == frameIndex);
        (void)incrementedFrameIndex;

        if (VkCommandBuffer stalePreFrame = currentFrameState.GetPreFrameCmdAndRemove(frameIndex);
            stalePreFrame != VK_NULL_HANDLE)
        {
            if (waitForOutOfFrameFence[frameIndex])
            {
                Utils::WaitAndResetFence(device, outOfFrameFences[frameIndex]);
                waitForOutOfFrameFence[frameIndex] = false;
            }
            cmdManager->SubmitForFrame(frameIndex,
                                       stalePreFrame,
                                       VK_NULL_HANDLE, 0,
                                       VK_NULL_HANDLE,
                                       outOfFrameFences[frameIndex]);
            Utils::WaitAndResetFence(device, outOfFrameFences[frameIndex]);
        }

        if (startInfo.requestShaderReload)
        {
            shaderManager->ReloadShaders();
        }

        cmdManager->PrepareForFrame(frameIndex);

        worldSamplerManager->PrepareForFrame(frameIndex);
        genericSamplerManager->PrepareForFrame(frameIndex);
        textureManager->PrepareForFrame(frameIndex);
        cubemapManager->PrepareForFrame(frameIndex);

        if (!rhiActive)
        {
            cmd = cmdManager->StartGraphicsCmd();
            BeginCmdLabel(cmd, "Prepare for frame");
        }

        currentFrameState.OnBeginFrame(cmd);
    }

    rasterizedDataCollector->Clear(frameIndex);
    decalManager->PrepareForFrame(frameIndex);
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->ResetCulledDynamicGeomCount();
    }
    scene->PrepareForFrame(cmd, frameIndex);
    if (rhiAccelStructs != nullptr && rhiAccelStructs->GetSubdPass() != nullptr)
    {
        rhiAccelStructs->GetSubdPass()->BeginSlot(frameIndex);
    }

    const Clock::time_point beginEnd = Clock::now();
    const float beginTotalMs = ElapsedMilliseconds(beginStart, beginEnd);
    const float frameFenceWaitMs = ElapsedMilliseconds(fenceWaitStart, fenceWaitEnd);
    pendingBeginFrameCpuTimings.frameFenceWaitMs = frameFenceWaitMs;
    pendingBeginFrameCpuTimings.presentWaitMs = 0.0f;
    pendingBeginFrameCpuTimings.imageAcquireMs = 0.0f;
    pendingBeginFrameCpuTimings.beginOtherMs = std::max(0.0f, beginTotalMs - frameFenceWaitMs);

    return cmd;
}

void VulkanDevice::AcquireFrame()
{
    if (!currentFrameState.WasFrameStarted())
    {
        throw QrException(QR_FRAME_WASNT_STARTED);
    }

    frameAcquireGate.Acquire([this] {
        AcquireFrameImage(false);
    });
}

void VulkanDevice::AcquireFrameImage(bool allowRecreate)
{
    const uint32_t frameIndex = currentFrameState.GetFrameIndex();
    const SwapchainAcquireTimings acquireTimings =
        swapchain->AcquireImage(imageAvailableSemaphores[frameIndex], allowRecreate);
    pendingBeginFrameCpuTimings.presentWaitMs += acquireTimings.presentWaitMs;
    pendingBeginFrameCpuTimings.imageAcquireMs += acquireTimings.imageAcquireMs;
    if (!acquireTimings.acquired)
    {
        return;
    }

    {
        const char *modeName = swapchain->GetPresentModeName();
        const uint32_t imageCount = swapchain->GetImageCount();
        const bool presentWaitActive = swapchain->IsPresentWaitActive();
        const std::string_view modeView = (modeName != nullptr) ? std::string_view(modeName) : std::string_view{};
        const std::string_view prevView =
            (printedPresentModeName != nullptr) ? std::string_view(printedPresentModeName) : std::string_view{};

        if (!hasPrintedPresentMode || modeView != prevView ||
            imageCount != printedPresentImageCount || presentWaitActive != printedPresentWaitActive)
        {
            hasPrintedPresentMode = true;
            printedPresentModeName = modeName;
            printedPresentImageCount = imageCount;
            printedPresentWaitActive = presentWaitActive;
            Print(("RHI: the swapchain uses " + std::string(modeView) + ", images " +
                   std::to_string(imageCount) +
                   (presentWaitActive ? ", present wait on" : ", present wait off")).c_str());
        }
    }

    VkSemaphore semaphoreToWaitOnSubmit = imageAvailableSemaphores[frameIndex];
    VkPipelineStageFlags semaphoreWaitStage = VK_PIPELINE_STAGE_TRANSFER_BIT;

    {
        std::lock_guard<std::mutex> materialLock(materialUploadMutex);
        if (pendingPreFrameCmd != VK_NULL_HANDLE)
        {
            const uint32_t preFrameSlot = pendingPreFrameCmdFrameIndex;
            if (waitForOutOfFrameFence[preFrameSlot])
            {
                Utils::WaitAndResetFence(device, outOfFrameFences[preFrameSlot]);
                waitForOutOfFrameFence[preFrameSlot] = false;
            }
            cmdManager->SubmitForFrame(preFrameSlot,
                                       pendingPreFrameCmd,
                                       semaphoreToWaitOnSubmit, VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,
                                       inFrameSemaphores[frameIndex],
                                       outOfFrameFences[preFrameSlot]);

            pendingPreFrameCmd = VK_NULL_HANDLE;
            semaphoreToWaitOnSubmit = inFrameSemaphores[frameIndex];
            semaphoreWaitStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
            waitForOutOfFrameFence[preFrameSlot] = true;
        }
    }

    currentFrameState.SetSemaphore(semaphoreToWaitOnSubmit, semaphoreWaitStage);
}

void VulkanDevice::CompleteAcquireForPresent()
{
    if (!swapchain->IsRecreatePending())
    {
        return;
    }

    AcquireFrameImage(true);
}

static QrFloat2D ComputeFrameJitter(const RenderResolutionHelper &renderResolution, uint32_t frameId)
{
    if (renderResolution.IsNvDlssEnabled())
    {
        return HaltonSequence::GetJitter_Halton23(frameId);
    }
    if (renderResolution.IsAmdFsrEnabled())
    {
        return FidelityFX::FSR::GetJitter(renderResolution.GetResolutionState(), frameId);
    }
    return QrFloat2D{ 0.0f, 0.0f };
}

static void PrepareFramebuffersForResolution(const RenderResolutionHelper &renderResolution,
                                             Framebuffers *framebuffers,
                                             qray::NvrhiFrameSkeleton *nvrhiFrameSkeleton)
{
    const ResolutionState resolutionState = renderResolution.GetResolutionState();
    if (!framebuffers->NeedsPrepareForSize(resolutionState))
    {
        return;
    }

    const bool needWait = (nvrhiFrameSkeleton == nullptr);
    if (nvrhiFrameSkeleton != nullptr)
    {
        nvrhiFrameSkeleton->ReleaseFramebufferTargets();
    }
    framebuffers->PrepareForSize(resolutionState, needWait);
}

static void EnsureLegacyFramebuffersForFrame(const RenderResolutionHelper &renderResolution,
                                             Framebuffers *framebuffers,
                                             qray::NvrhiFrameSkeleton *nvrhiFrameSkeleton,
                                             const ShGlobalUniform *globalUniform,
                                             const qray::RhiIdTech8GiPass *idTech8GiPass,
                                             const FidelityFX::FSR *pFsr,
                                             bool renderUiOnly)
{
    PrepareFramebuffersForResolution(renderResolution, framebuffers, nvrhiFrameSkeleton);
    if (renderUiOnly || globalUniform == nullptr)
    {
        return;
    }

    const bool finalGatherActive =
        globalUniform->finalGatherParams[0] != 0u &&
        idTech8GiPass != nullptr && idTech8GiPass->IsCreated();
    LegacyAllocRequest req;
    req.needLegacyGi =
        !finalGatherActive || (globalUniform->debugShowFlags & (1u << 19)) != 0u;
    req.needGradient =
        globalUniform->fltEnable[0] >= 0.5f && globalUniform->fltEnable[1] < 0.5f;
    req.needGlassBlur =
        globalUniform->glassBlur != 0u || globalUniform->glassDenoise != 0u;
    req.needTaau =
        !renderResolution.IsAmdFsrEnabled() ||
        pFsr == nullptr ||
        !pFsr->IsUpscaleVersionAvailable(renderResolution.GetUpscaleTechnique());

    const uint32_t featureFlags = globalUniform->sceneFeatureParams[0];
    req.needReflRefr =
        (featureFlags & SCENE_FEATURE_HAS_REFL_REFR) != 0u || req.needGradient || req.needLegacyGi;
    req.needSss =
        (featureFlags & SCENE_FEATURE_HAS_SUBSURFACE) != 0u;
    req.needFogVolumes =
        (featureFlags & (SCENE_FEATURE_HAS_FOG_VOLUMES | SCENE_FEATURE_HAS_WATER_OR_ACID)) != 0u;
    req.needGodRays =
        (featureFlags & (SCENE_FEATURE_HAS_GOD_RAYS | SCENE_FEATURE_HAS_WATER_OR_ACID |
                         SCENE_FEATURE_HAS_REFL_REFR)) != 0u;

    if (!framebuffers->NeedsLegacyAllocation(req))
    {
        return;
    }

    if (nvrhiFrameSkeleton != nullptr)
    {
        nvrhiFrameSkeleton->ReleaseFramebufferTargets();
    }
    framebuffers->EnsureLegacyAllocated(req, true);
}

static bool HasActiveGodRaysFeature(const ShGlobalUniform *gu,
                                    const QrDrawFrameInfo &drawInfo,
                                    Scene &scene)
{
    if ((gu->debugShowFlags & DEBUG_SHOW_FLAG_GOD_RAYS) != 0u ||
        IsLevelFogActive(gu, drawInfo) ||
        IsSubmergedMurkActive(gu))
    {
        return true;
    }
    const float intensity =
        (drawInfo.pSkyParams == nullptr) ? 1.0f : std::max(drawInfo.pSkyParams->godRaysIntensity, 0.0f);
    const bool godRaysOn =
        ((drawInfo.pSkyParams == nullptr) || (drawInfo.pSkyParams->godRaysEnabled != 0)) &&
        (intensity > 0.0f);
    if (godRaysOn)
    {
        float sunColor[3] = {}, sunDir[3] = {}, sunAngularRadius = 0.0f;
        const bool sunExists = scene.GetLightManager()->GetLastDirectionalLight(
            sunColor, sunDir, &sunAngularRadius);
        const bool useSkyBrightest =
            drawInfo.pSkyParams != nullptr &&
            drawInfo.pSkyParams->skyType == QR_SKY_TYPE_RASTERIZED_GEOMETRY &&
            drawInfo.pSkyParams->godRaysFromSkyTexture != 0;
        if (sunExists || useSkyBrightest)
        {
            return true;
        }
    }
    if (drawInfo.pSkyParams != nullptr && drawInfo.pSkyParams->lightShaftsEnabled != 0)
    {
        LightManager::LightShaft tmpShaft = {};
        if (scene.GetLightManager()->CollectLightShafts(&tmpShaft, 1u, nullptr, 0.0f) > 0u)
        {
            return true;
        }
    }
    return false;
}

static void FillUniformTonemappingAndSky(ShGlobalUniform *gu,
                                         const QrDrawFrameInfo &drawInfo,
                                         CubemapManager *cubemapManager,
                                         const float (&identityMat4x4)[16])
{
    gu->stopEyeAdaptation = drawInfo.disableEyeAdaptation;

    if (drawInfo.pTonemappingParams != nullptr)
    {
        gu->minLogLuminance = drawInfo.pTonemappingParams->minLogLuminance;
        gu->maxLogLuminance = drawInfo.pTonemappingParams->maxLogLuminance;
        gu->luminanceWhitePoint = drawInfo.pTonemappingParams->luminanceWhitePoint;
    }
    else
    {
        gu->minLogLuminance = -3.9f;
        gu->maxLogLuminance = -2.8f;
        gu->luminanceWhitePoint = 10.0f;
    }

    static_assert(sizeof(gu->skyCubemapRotationTransform) == sizeof(identityMat4x4) &&
                  sizeof(identityMat4x4) == 16 * sizeof(float), "Recheck skyCubemapRotationTransform sizes");
    memcpy(gu->skyCubemapRotationTransform, identityMat4x4, 16 * sizeof(float));

    if (drawInfo.pSkyParams != nullptr)
    {
        const auto &sp = *drawInfo.pSkyParams;

        memcpy(gu->skyColorDefault, sp.skyColorDefault.data, sizeof(float) * 3);
        gu->skyColorMultiplier = sp.skyColorMultiplier;
        gu->skyColorSaturation = std::max(sp.skyColorSaturation, 0.0f);
        const float maxSkyLod = static_cast<float>(qray::RhiProceduralSkyPass::CUBEMAP_MIP_LEVELS - 1);
        gu->skyAmbientLod = std::clamp(sp.skyAmbientLod, 0.0f, maxSkyLod);
        gu->skyLightMultiplier = std::max(sp.skyLightMultiplier, 0.0f);
        gu->skyNee = sp.skyNee != 0 ? 1.0f : 0.0f;

        gu->skyType = sp.skyType == QR_SKY_TYPE_CUBEMAP ? SKY_TYPE_CUBEMAP :
                      sp.skyType == QR_SKY_TYPE_RASTERIZED_GEOMETRY ? SKY_TYPE_RASTERIZED_GEOMETRY :
                      sp.skyType == QR_SKY_TYPE_PROCEDURAL ? SKY_TYPE_PROCEDURAL :
                      SKY_TYPE_COLOR;

        gu->skyCubemapIndex = cubemapManager->IsCubemapValid(sp.skyCubemap) ? sp.skyCubemap : QR_EMPTY_CUBEMAP;

        if (!Utils::IsAlmostZero(drawInfo.pSkyParams->skyCubemapRotationTransform))
        {
            Utils::SetMatrix3ToGLSLMat4(gu->skyCubemapRotationTransform, drawInfo.pSkyParams->skyCubemapRotationTransform);
        }
    }
    else
    {
        gu->skyColorDefault[0] = gu->skyColorDefault[1] = gu->skyColorDefault[2] = gu->skyColorDefault[3] = 1.0f;
        gu->skyColorMultiplier = 1.0f;
        gu->skyColorSaturation = 1.0f;
        gu->skyAmbientLod = static_cast<float>(qray::RhiProceduralSkyPass::CUBEMAP_MIP_LEVELS - 1);
        gu->skyLightMultiplier = 1.0f;
        gu->skyNee = 0.0f;
        gu->skyType = SKY_TYPE_COLOR;
        gu->skyCubemapIndex = QR_EMPTY_CUBEMAP;
    }

    if (IsSdrLightingActive(drawInfo))
    {
        gu->skyColorMultiplier *= kSdrSkyColorScale;
        gu->skyLightMultiplier *= kSdrSkyLightScale;
    }

    QrFloat3D skyViewerPosition = drawInfo.pSkyParams ? drawInfo.pSkyParams->skyViewerPosition : QrFloat3D{ 0, 0, 0 };

    for (uint32_t i = 0; i < 6; i++)
    {
        float *viewProjDst = &gu->viewProjCubemap[16 * i];
        Matrix::GetCubemapViewProjMat(viewProjDst, i, skyViewerPosition.data, drawInfo.cameraNear, drawInfo.cameraFar);
    }
}

static uint32_t CompactLocalLightVolumes(const QrDrawFrameIlluminationParams &illum,
                                         QrLightVolumeLocal (&outVolumes)[QR_LIGHT_VOLUME_MAX_LOCAL],
                                         float (&outUniformLocalParams)[32])
{
    const uint32_t requested = std::min<uint32_t>(illum.lightVolumeLocalCount, QR_LIGHT_VOLUME_MAX_LOCAL);
    uint32_t activeCount = 0u;

    std::fill_n(outVolumes, QR_LIGHT_VOLUME_MAX_LOCAL, QrLightVolumeLocal{});
    std::fill_n(outUniformLocalParams, 32u, 0.0f);

    for (uint32_t i = 0; i < requested; i++)
    {
        const QrLightVolumeLocal &src = illum.lightVolumeLocal[i];
        const bool validOrigin = std::isfinite(src.origin.data[0]) &&
                                 std::isfinite(src.origin.data[1]) &&
                                 std::isfinite(src.origin.data[2]);
        if (!validOrigin)
        {
            continue;
        }

        const bool hasHalf = std::isfinite(src.halfExtents.data[0]) && src.halfExtents.data[0] > 0.0f &&
                             std::isfinite(src.halfExtents.data[1]) && src.halfExtents.data[1] > 0.0f &&
                             std::isfinite(src.halfExtents.data[2]) && src.halfExtents.data[2] > 0.0f;
        const bool hasBounds = std::isfinite(src.bounds) && src.bounds > 0.0f;
        if (!hasHalf && !hasBounds)
        {
            continue;
        }

        QrLightVolumeLocal &dst = outVolumes[activeCount];
        dst.origin = src.origin;
        if (hasHalf)
        {
            dst.halfExtents = src.halfExtents;
            dst.bounds = 2.0f * std::max({ dst.halfExtents.data[0], dst.halfExtents.data[1],
                                           dst.halfExtents.data[2] });
        }
        else
        {
            dst.bounds = src.bounds;
            const float half = src.bounds * 0.5f;
            dst.halfExtents = { { half, half, half } };
        }

        if (activeCount < 8u)
        {
            float *uni = &outUniformLocalParams[activeCount * 4u];
            uni[0] = dst.origin.data[0];
            uni[1] = dst.origin.data[1];
            uni[2] = dst.origin.data[2];
            uni[3] = dst.bounds;
        }
        activeCount++;
    }

    return activeCount;
}

static void FillConfiguredWave2Uniforms(ShGlobalUniform *gu,
                                        const QrDrawFrameIlluminationParams &illum)
{
    uint32_t froxelDims[3] = {};
    TransparencyFroxelVolume::GetTierDimensions(illum.transparencyFroxelQuality, froxelDims);
    gu->transparencyFroxelParams[0] = illum.transparencyFroxelEnabled == 2u
        ? 2u
        : (illum.transparencyFroxelEnabled != 0u ? 1u : 0u);
    gu->transparencyFroxelParams[1] = froxelDims[0];
    gu->transparencyFroxelParams[2] = froxelDims[1];
    gu->transparencyFroxelParams[3] = froxelDims[2];
    gu->transparencyFroxelBlendParams[0] = std::clamp(illum.transparencyFroxelBlend, 0.0f, 1.0f);
    gu->transparencyFroxelBlendParams[1] = 0.0f;
    gu->transparencyFroxelBlendParams[2] = 0.0f;
    gu->transparencyFroxelBlendParams[3] = 0.0f;

    gu->finalGatherParams[0] = illum.finalGatherEnabled != 0u ? 1u : 0u;
    gu->finalGatherParams[1] = std::min<uint32_t>(illum.finalGatherQuality, 1u);
    gu->finalGatherParams[2] = 0u;
    gu->finalGatherParams[3] = illum.asyncComputeEnabled != 0u ? 1u : 0u;

    gu->ssdoParams[0] = illum.ssdoEnabled != 0u ? 1.0f : 0.0f;
    gu->ssdoParams[1] = illum.ssdoStrength > 0.0f ? std::clamp(illum.ssdoStrength, 0.0f, 2.0f) : 1.0f;
    gu->ssdoParams[2] = illum.ssdoRadius > 0.0f ? std::clamp(illum.ssdoRadius, 0.05f, 4.0f) : 0.45f;
    gu->ssdoParams[3] = 0.0f;
}

void FillConfiguredIdTech8Uniforms(ShGlobalUniform *gu,
                                   const QrDrawFrameIlluminationParams &illum,
                                   RhiRtDirectPass *rtDirectPass)
{
    const bool volumeSplitReady = rtDirectPass != nullptr && rtDirectPass->IsVolumeSplitReady();
    QrLightVolumeLocal allLocalVolumes[QR_LIGHT_VOLUME_MAX_LOCAL] = {};
    const uint32_t localVolumeCount = CompactLocalLightVolumes(illum, allLocalVolumes, gu->lightVolumeLocalParams);
    if (rtDirectPass != nullptr)
    {
        rtDirectPass->SetLocalLightVolumes(localVolumeCount, allLocalVolumes);
    }

    gu->lightVolumeParams[0] = illum.lightVolumeEnabled != 0 ? 1.0f : 0.0f;
    gu->lightVolumeParams[1] = std::clamp(illum.lightVolumeWeight, 0.0f, 1.0f);
    const uint32_t minLvRays = (illum.enableSecondBounceForIndirect != 0 && illum.lightVolumeRays <= 16u) ? 32u : 16u;
    gu->lightVolumeParams[2] = float(std::clamp(illum.lightVolumeRays, minLvRays, 64u));
    gu->lightVolumeParams[3] = float(localVolumeCount);

    gu->radianceCacheParams[0] = illum.radianceCacheEnabled != 0 ? 1.0f : 0.0f;
    gu->radianceCacheParams[1] = std::max(illum.radianceCacheCellSize, 0.01f);
    gu->radianceCacheParams[2] = std::max(illum.radianceCacheLodDistance, 0.25f);
    gu->radianceCacheParams[3] = std::max(illum.radianceCacheAge, 0.0f);

    gu->radianceSplitParams[0] = (illum.radianceCacheSplitEnabled != 0 && volumeSplitReady) ? 1u : 0u;
    for (uint32_t i = 1; i < 4; i++)
    {
        gu->radianceSplitParams[i] = 0u;
    }
    gu->giReservoirParams[0] = illum.restirGiEnabled != 0 ? 1u : 0u;
    for (uint32_t i = 1; i < 4; i++)
    {
        gu->giReservoirParams[i] = 0u;
    }

    FillConfiguredWave2Uniforms(gu, illum);

    gu->lightVolumeAtlasParams[0] = 0u;
    gu->lightVolumeAtlasParams[1] = 0u;
    gu->lightVolumeAtlasParams[2] = LightVolume::kOctaProbesPerRow;
    gu->lightVolumeAtlasParams[3] = 0u;
}

void FillIdTech8Uniforms(ShGlobalUniform *gu,
                         const QrDrawFrameIlluminationParams *illum,
                         RhiRtDirectPass *rtDirectPass)
{
    const bool volumeSplitReady = rtDirectPass != nullptr && rtDirectPass->IsVolumeSplitReady();
    if (illum != nullptr && illum->idTech8Configured != QR_FALSE)
    {
        FillConfiguredIdTech8Uniforms(gu, *illum, rtDirectPass);
        return;
    }

    if (rtDirectPass != nullptr)
    {
        rtDirectPass->SetLocalLightVolumes(0u, nullptr);
    }

    gu->lightVolumeParams[0] = 1.0f;
    gu->lightVolumeParams[1] = 0.25f;
    gu->lightVolumeParams[2] = 16.0f;
    gu->lightVolumeParams[3] = 0.0f;
    gu->radianceCacheParams[0] = 1.0f;
    gu->radianceCacheParams[1] = 0.25f;
    gu->radianceCacheParams[2] = 25.6f;
    gu->radianceCacheParams[3] = 30.0f;
    gu->radianceSplitParams[0] = volumeSplitReady ? 1u : 0u;
    for (uint32_t i = 1; i < 4; i++)
    {
        gu->radianceSplitParams[i] = 0u;
    }
    for (uint32_t i = 0; i < 4; i++)
    {
        gu->giReservoirParams[i] = 0u;
        gu->transparencyFroxelBlendParams[i] = i == 0 ? 1.0f : 0.0f;
    }
    gu->transparencyFroxelParams[0] = 1u;
    gu->transparencyFroxelParams[1] = TransparencyFroxelVolume::kDimX;
    gu->transparencyFroxelParams[2] = TransparencyFroxelVolume::kDimY;
    gu->transparencyFroxelParams[3] = TransparencyFroxelVolume::kDimZ;
    for (uint32_t i = 0; i < 8 * 4; i++)
    {
        gu->lightVolumeLocalParams[i] = 0.0f;
    }

    gu->finalGatherParams[0] = 1u;
    gu->finalGatherParams[1] = 0u;
    gu->finalGatherParams[2] = 0u;
    gu->finalGatherParams[3] = 1u;
    gu->ssdoParams[0] = 1.0f;
    gu->ssdoParams[1] = 1.0f;
    gu->ssdoParams[2] = 0.45f;
    gu->ssdoParams[3] = 0.0f;
    gu->lightVolumeAtlasParams[0] = 0u;
    gu->lightVolumeAtlasParams[1] = 0u;
    gu->lightVolumeAtlasParams[2] = LightVolume::kOctaProbesPerRow;
    gu->lightVolumeAtlasParams[3] = 0u;
}

static void FillSunBounceCeilingAndGiGuiding(ShGlobalUniform *gu, const LightManager *lightMgr)
{
    gu->sunBounce[2] = 0.0f;
    gu->sunBounce[3] = 0.0f;

    if (gu->directionalLightExists != 0u &&
        gu->lightVolumeParams[0] > 0.0f &&
        gu->finalGatherParams[0] != 0u)
    {
        gu->sunBounce[3] = (gu->indirSecondBounce != 0u) ? 0.50f : 0.25f;
    }

    const float sdrScale = (gu->sdrLightingParams[0] > 0.0f) ? gu->sdrLightingParams[0] : 1.0f;
    float sunLum = 0.0f;
    if (gu->directionalLightExists != 0u && gu->sunBounce[1] > 0.0f && lightMgr != nullptr)
    {
        float sunCol[3] = {};
        float sunDir[3] = {};
        float sunRad = 0.0f;
        if (lightMgr->GetLastDirectionalLight(sunCol, sunDir, &sunRad))
        {
            sunLum =
                std::max(0.0f, 0.2126f * sunCol[0] + 0.7152f * sunCol[1] + 0.0722f * sunCol[2]) *
                sdrScale * gu->sunBounce[1];
        }
    }

    float skyLum = 0.0f;
    if (gu->skyColorMultiplier > 0.0f && gu->skyLightMultiplier > 0.0f)
    {
        const float skyDefLum =
            std::max(0.0f, 0.2126f * gu->skyColorDefault[0] + 0.7152f * gu->skyColorDefault[1] +
                               0.0722f * gu->skyColorDefault[2]);
        const float baseSkyLum = (gu->skyType == SKY_TYPE_COLOR) ? skyDefLum : std::max(skyDefLum, 0.35f);
        const float skyMult = std::max(gu->skyColorMultiplier, 0.0f) * std::max(gu->skyLightMultiplier, 0.0f);
        skyLum = std::min(baseSkyLum * skyMult, 64.0f);
    }

    if (sunLum + skyLum > 0.0f)
    {
        constexpr float kInvPi = 0.318309886f;
        gu->sunBounce[2] = std::clamp((sunLum + skyLum) * kInvPi * 1.35f, 0.0f, 256.0f);
    }
}

static void FillUnderwaterMurkUniforms(ShGlobalUniform *gu,
                                       const QrDrawFramePostEffectsParams &postEffects)
{
    const bool ignoreCameraMedia =
        postEffects.pScreenLiquids != nullptr &&
        (postEffects.pScreenLiquids->flags & QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT) != 0u;

    float murkIntensity = QR_DEFAULT_UNDERWATER_MURK_INTENSITY;
    float murkDensity = QR_DEFAULT_UNDERWATER_MURK_DENSITY;
    if (const QrPostEffectsUnderwaterParams *uw = postEffects.pUnderwater)
    {
        if (uw->isActive == 0)
        {
            murkIntensity = 0.0f;
            murkDensity = 0.0f;
        }
        else
        {
            murkIntensity = std::isfinite(uw->murkIntensity) ? std::clamp(uw->murkIntensity, 0.0f, 2.0f) : 0.0f;
            murkDensity = std::isfinite(uw->murkDensity) ? std::clamp(uw->murkDensity, 0.0f, 3.0f) : 0.0f;
        }
    }

    gu->transparencyFroxelBlendParams[1] = murkIntensity;
    gu->transparencyFroxelBlendParams[2] = murkDensity;
    gu->transparencyFroxelBlendParams[3] = ignoreCameraMedia ? 1.0f : 0.0f;
}

static void FillUniformBaseIllumination(ShGlobalUniform *gu,
                                        const QrDrawFrameIlluminationParams *pIllum,
                                        uint32_t lightIndexIgnoreFpv,
                                        bool externalUpscaler)
{
    gu->restirParams[2] = 0u;
    gu->restirParams[3] = externalUpscaler ? 0u : 1u;
    gu->fltEnable[1] = 1.0f;
    gu->fltEnable[2] = 0.0f;
    gu->fltEnable[3] = 0.0f;

    if (pIllum != nullptr)
    {
        gu->polyLightSpotlightFactor   = std::max(0.0f, pIllum->polygonalLightSpotlightFactor);
        gu->indirSecondBounce          = !!pIllum->enableSecondBounceForIndirect;
        gu->lightIndexIgnoreFPVShadows = lightIndexIgnoreFpv;
        gu->cellWorldSize              = std::max(pIllum->cellWorldSize, 2.5e-5f);
        gu->gradientMultDiffuse        = std::clamp(pIllum->directDiffuseSensitivityToChange, 0.0f, 1.0f);
        gu->gradientMultIndirect       = std::clamp(pIllum->indirectDiffuseSensitivityToChange, 0.0f, 1.0f);
        gu->gradientMultSpecular       = std::clamp(pIllum->specularSensitivityToChange, 0.0f, 1.0f);
        gu->q2DepthGradMode            = pIllum->q2DepthGradMode;
        gu->reflRefrEarlyOut           = pIllum->reflRefrEarlyOut != 0;
        gu->neeLightSamples            = std::clamp(pIllum->neeLightSamples, 1u, 2u);
        uint32_t restirEnabled = 0u;
        ResolveEffectiveRestirParams(pIllum->idTech8Configured != QR_FALSE,
                                     pIllum->restirEnabled,
                                     pIllum->restirCandidates,
                                     restirEnabled,
                                     gu->restirParams[1]);
        gu->restirParams[0]            = ResolveEffectiveRestirMode(pIllum->idTech8Configured != QR_FALSE,
                                                                    restirEnabled,
                                                                    pIllum->restirAdaptive);
        gu->giBounceRays[0]            = std::clamp(pIllum->giBounceRays, 0.0f, 2.0f);
        gu->fltEnable[0]               = pIllum->denoiserEnabled != 0 ? 1.0f : 0.0f;
        gu->fixedAlbedo[0]             = std::max(pIllum->fixedAlbedo, 0.0f);
        gu->sunBounce[0]               = std::max(pIllum->sunBounceRange, 0.0f);
        gu->sunBounce[1]               = std::max(pIllum->sunBounceScale, 0.0f);
        return;
    }

    gu->polyLightSpotlightFactor   = 2.0f;
    gu->indirSecondBounce          = false;
    gu->lightIndexIgnoreFPVShadows = LIGHT_INDEX_NONE;
    gu->cellWorldSize              = 2.0f;
    gu->gradientMultDiffuse        = 0.5f;
    gu->gradientMultIndirect       = 0.2f;
    gu->gradientMultSpecular       = 0.5f;
    gu->q2DepthGradMode            = 1u;
    gu->reflRefrEarlyOut           = 1u;
    gu->neeLightSamples            = 1u;
    gu->restirParams[0]            = 2u;
    gu->restirParams[1]            = 8u;
    gu->giBounceRays[0]            = 1.0f;
    gu->fltEnable[0]               = 1.0f;
    gu->fixedAlbedo[0]             = 0.0f;
    gu->sunBounce[0]               = 50.0f;
    gu->sunBounce[1]               = 1.0f;
}

static void FillUniformTextures(ShGlobalUniform *gu, const QrDrawFrameTexturesParams *texturesParams)
{
    if (texturesParams != nullptr)
    {
        gu->normalMapStrength          = texturesParams->normalMapStrength;
        gu->emissionMapBoost           = std::max(texturesParams->emissionMapBoost, 0.0f);
        gu->emissionMaxScreenColor     = std::max(texturesParams->emissionMaxScreenColor, 0.0f);
        gu->emissionSharpMask          = std::max(texturesParams->emissionSharpMask, 0.0f);
        gu->talSelfLitOffset           = std::max(texturesParams->talSelfLitOffset, 0.0f);
        gu->squareInputRoughness       = !!texturesParams->squareInputRoughness;
        gu->minRoughness               = std::clamp(texturesParams->minRoughness, 0.0f, 1.0f);
        gu->emissionBlendMode          = texturesParams->emissionBlendMode;
        gu->emissionBlendStrength      = std::clamp(texturesParams->emissionBlendStrength, 0.0f, 1.0f);
        gu->surfaceStainWetReflections = (texturesParams->surfaceStainWetReflections != QR_FALSE) ? 1u : 0u;
        for (uint32_t i = 0; i < QR_LIGHT_STYLE_COUNT; i++)
        {
            gu->lightStyleScales[i] = texturesParams->lightStyleScales[i];
        }
        return;
    }

    gu->normalMapStrength          = 1.0f;
    gu->emissionMapBoost           = 100.0f;
    gu->emissionMaxScreenColor     = 1.5f;
    gu->emissionSharpMask          = true;
    gu->talSelfLitOffset           = 0.0f;
    gu->squareInputRoughness       = 1;
    gu->minRoughness               = 0.0f;
    gu->emissionBlendMode          = 0u;
    gu->emissionBlendStrength      = 1.0f;
    gu->surfaceStainWetReflections = 0u;
    for (uint32_t i = 0; i < QR_LIGHT_STYLE_COUNT; i++)
    {
        gu->lightStyleScales[i] = 1.0f;
    }
}

static void FillUniformBloom(ShGlobalUniform *gu, const QrDrawFrameBloomParams *bloomParams)
{
    if (bloomParams != nullptr)
    {
        gu->bloomThreshold          = std::max(bloomParams->inputThreshold, 0.0f);
        gu->bloomIntensity          = std::max(bloomParams->bloomIntensity, 0.0f);
        gu->bloomEmissionMultiplier = std::max(bloomParams->bloomEmissionMultiplier, 0.0f);
    }
    else
    {
        gu->bloomThreshold          = 15.0f;
        gu->bloomIntensity          = 1.0f;
        gu->bloomEmissionMultiplier = 64.0f;
    }
}

static void FillUniformWorldUpVector(ShGlobalUniform *gu, const QrFloat3D &worldUpVector)
{
    if (Utils::IsAlmostZero(worldUpVector))
    {
        gu->worldUpVector[0] = 0.0f;
        gu->worldUpVector[1] = 1.0f;
        gu->worldUpVector[2] = 0.0f;
    }
    else
    {
        gu->worldUpVector[0] = worldUpVector.data[0];
        gu->worldUpVector[1] = worldUpVector.data[1];
        gu->worldUpVector[2] = worldUpVector.data[2];
    }
}

static bool HasWaterMediumVolume(const std::vector<QrMediumVolume> &volumes)
{
    for (const QrMediumVolume &v : volumes)
    {
        if (v.kind == QR_PARTICLE_MEDIUM_WATER)
        {
            return true;
        }
    }
    return false;
}

namespace
{

struct DebugFlagMapping
{
    QrDebugDrawFlags src;
    uint32_t dst;
};

void FillUniformDebugFlags(ShGlobalUniform *gu, const QrDrawFrameDebugParams *pDebugParams)
{
    gu->debugShowFlags = 0;
    if (pDebugParams == nullptr)
    {
        return;
    }

    const QrDebugDrawFlags fs = pDebugParams->drawFlags;
    static constexpr DebugFlagMapping kExclusiveFlags[] = {
        { QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT,        DEBUG_SHOW_FLAG_ONLY_DIRECT_DIFFUSE },
        { QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT,      DEBUG_SHOW_FLAG_ONLY_INDIRECT_DIFFUSE },
        { QR_DEBUG_DRAW_ONLY_SPECULAR_BIT,              DEBUG_SHOW_FLAG_ONLY_SPECULAR },
        { QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT,  DEBUG_SHOW_FLAG_UNFILTERED_DIFFUSE },
        { QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_INDIRECT_BIT, DEBUG_SHOW_FLAG_UNFILTERED_INDIRECT },
        { QR_DEBUG_DRAW_UNFILTERED_SPECULAR_BIT,        DEBUG_SHOW_FLAG_UNFILTERED_SPECULAR },
    };
    for (const DebugFlagMapping &entry : kExclusiveFlags)
    {
        if (fs & entry.src)
        {
            gu->debugShowFlags |= entry.dst;
            break;
        }
    }

    static constexpr DebugFlagMapping kAdditiveFlags[] = {
        { QR_DEBUG_DRAW_ALBEDO_WHITE_BIT,   DEBUG_SHOW_FLAG_ALBEDO_WHITE },
        { QR_DEBUG_DRAW_MOTION_VECTORS_BIT, DEBUG_SHOW_FLAG_MOTION_VECTORS },
        { QR_DEBUG_DRAW_GRADIENTS_BIT,      DEBUG_SHOW_FLAG_GRADIENTS },
        { QR_DEBUG_DRAW_GOD_RAYS_BIT,       DEBUG_SHOW_FLAG_GOD_RAYS },
        { QR_DEBUG_DRAW_STATS_BIT,          DEBUG_SHOW_FLAG_RAY_STATS },
        { QR_DEBUG_DRAW_LUMA_BIT,           DEBUG_SHOW_FLAG_LUMA },
    };
    for (const DebugFlagMapping &entry : kAdditiveFlags)
    {
        if (fs & entry.src)
        {
            gu->debugShowFlags |= entry.dst;
        }
    }

    const uint32_t giProbeBits =
        (1u << 15) | (1u << 16) | (1u << 17) | (1u << 18) | (1u << 19) |
        QR_DEBUG_DRAW_SPEC_HISTORY_LEN_BIT | QR_DEBUG_DRAW_SPEC_GRADIENT_BIT;
    gu->debugShowFlags |= (fs & giProbeBits);
}

void FillSingleFogVolumeUniform(ShGlobalUniform *gu, uint32_t index, const QrFogVolume &v)
{
    const float *pa = v.pointA.data;
    const float *pb = v.pointB.data;
    for (int axis = 0; axis < 3; axis++)
    {
        gu->fogMins[index * 4 + axis] = std::min(pa[axis], pb[axis]);
        gu->fogMaxs[index * 4 + axis] = std::max(pa[axis], pb[axis]);
    }
    gu->fogMins[index * 4 + 3] = 0.0f;
    gu->fogMaxs[index * 4 + 3] = 0.0f;
    gu->fogColor[index * 4 + 0] = v.color.data[0];
    gu->fogColor[index * 4 + 1] = v.color.data[1];
    gu->fogColor[index * 4 + 2] = v.color.data[2];
    gu->fogColor[index * 4 + 3] = 0.0f;

    const float density = 0.69315f / v.halfExtinctionDistance;
    gu->fogDensity[index * 4 + 0] = 0.0f;
    gu->fogDensity[index * 4 + 1] = 0.0f;
    gu->fogDensity[index * 4 + 2] = 0.0f;
    if (1 <= v.softface && v.softface <= 6)
    {
        const int axis = (v.softface - 1) / 2;
        const float pos0 = (v.softface & 1) ? pa[axis] : pb[axis];
        const float pos1 = (v.softface & 1) ? pb[axis] : pa[axis];
        const float a = density / (pos1 - pos0);
        gu->fogDensity[index * 4 + axis] = a;
        gu->fogDensity[index * 4 + 3] = -pos0 * a;
    }
    else
    {
        gu->fogDensity[index * 4 + 3] = density;
    }
    gu->fogIsActive[index * 4] = 1;
}

void FillUniformFogVolumes(ShGlobalUniform *gu,
                           const std::array<QrFogVolume, QR_MAX_FOG_VOLUMES> &volumes,
                           uint32_t count)
{
    for (uint32_t i = 0; i < MAX_FOG_VOLUMES; i++)
    {
        gu->fogIsActive[i * 4] = 0;
    }
    for (uint32_t i = 0; i < count; i++)
    {
        const QrFogVolume &v = volumes[i];
        if (v.halfExtinctionDistance <= 0.0f ||
            v.pointA.data[0] == v.pointB.data[0] ||
            v.pointA.data[1] == v.pointB.data[1] ||
            v.pointA.data[2] == v.pointB.data[2])
        {
            continue;
        }
        FillSingleFogVolumeUniform(gu, i, v);
    }
}

bool HasActiveFogVolumeFlag(const ShGlobalUniform *gu)
{
    for (uint32_t i = 0; i < MAX_FOG_VOLUMES; i++)
    {
        if (gu->fogIsActive[i * 4] != 0u)
        {
            return true;
        }
    }
    return false;
}

} // namespace

struct VulkanDevice::FrameParticleFeatureFlags
{
    bool hasWaterMediaOrClouds = false;
    bool hasWaterSlimeVolumes = false;
    bool hasPendingStains = false;
    QrSmokeRenderMode smokeRenderMode = QR_SMOKE_RENDER_MODE_VOLUMETRIC;
};

bool VulkanDevice::HasVolumetricSmokeFeature(const FrameParticleFeatureFlags &flags) const
{
    if (flags.smokeRenderMode != QR_SMOKE_RENDER_MODE_VOLUMETRIC)
    {
        return false;
    }
    if (flags.hasWaterSlimeVolumes)
    {
        return true;
    }
    return rasterizedDataCollector != nullptr &&
           !rasterizedDataCollector->GetVolumetricSmokePuffs().empty();
}

bool VulkanDevice::HasActiveStainFeatureState(uint32_t frameIndex,
                                              const FrameParticleFeatureFlags &flags) const
{
    if (flags.hasPendingStains || flags.hasWaterSlimeVolumes)
    {
        return true;
    }
    const bool stainPassActive =
        rhiSurfaceStainPass != nullptr && rhiSurfaceStainPass->IsCreated() &&
        (rhiSurfaceStainPass->GetStats().activeTiles > 0u ||
         rhiSurfaceStainPass->DidLastFrameDispatchWork());
    if (stainPassActive)
    {
        return true;
    }
    return decalManager != nullptr &&
           (decalManager->GetDecalCount() > 0u ||
            decalManager->GetTracedDecalCount(frameIndex) > 0u);
}

void VulkanDevice::FillUniformSceneFeatureFlags(ShGlobalUniform *gu,
                                                const QrDrawFrameInfo &drawInfo,
                                                const FrameParticleFeatureFlags &flags) const
{
    const uint32_t frameIndex = currentFrameState.GetFrameIndex();
    const auto &asMgr = scene->GetASManager();
    uint32_t featureFlags = (asMgr != nullptr) ? asMgr->GetSceneFeatureFlags(frameIndex) : 0u;
    if (gu->cameraMediaType == MEDIA_TYPE_WATER || gu->cameraMediaType == MEDIA_TYPE_ACID ||
        flags.hasWaterMediaOrClouds)
    {
        featureFlags |= SCENE_FEATURE_HAS_WATER_OR_ACID;
    }
    if (HasActiveFogVolumeFlag(gu))
    {
        featureFlags |= SCENE_FEATURE_HAS_FOG_VOLUMES;
    }
    if (HasVolumetricSmokeFeature(flags) || HasActiveGodRaysFeature(gu, drawInfo, *scene))
    {
        featureFlags |= SCENE_FEATURE_HAS_GOD_RAYS;
    }
    if (HasActiveStainFeatureState(frameIndex, flags))
    {
        featureFlags |= SCENE_FEATURE_HAS_SURFACE_STAINS;
    }
    if (asMgr != nullptr && !asMgr->GetLiquidWaveBuildResult().pools.empty())
    {
        featureFlags |= SCENE_FEATURE_HAS_LIQUID_WAVES;
    }
    gu->sceneFeatureParams[0] = featureFlags;
    gu->sceneFeatureParams[1] = renderResolution.GetPerformanceTier();
    gu->sceneFeatureParams[2] = 0u;
    gu->sceneFeatureParams[3] = 0u;
}

static void FillUniformReflectRefract(ShGlobalUniform *gu,
                                      const QrDrawFrameReflectRefractParams *pParams,
                                      const SpatialFrame &spatialFrame)
{
    if (pParams != nullptr)
    {
        const auto &rr = *pParams;
        gu->cameraMediaType =
            (rr.typeOfMediaAroundCamera >= 0 && rr.typeOfMediaAroundCamera < MEDIA_TYPE_COUNT)
                ? rr.typeOfMediaAroundCamera
                : MEDIA_TYPE_VACUUM;
        gu->reflectRefractMaxDepth = std::min(8u, rr.maxReflectRefractDepth);
        gu->indexOfRefractionGlass = std::max(0.0f, rr.indexOfRefractionGlass);
        gu->indexOfRefractionWater = std::max(0.0f, rr.indexOfRefractionWater);

        memcpy(gu->waterColorAndDensity, rr.waterColor.data, 3 * sizeof(float));
        gu->waterColorAndDensity[3] = 1.0f;
        memcpy(gu->acidColorAndDensity, rr.acidColor.data, 3 * sizeof(float));
        gu->acidColorAndDensity[3] = rr.acidDensity;

        gu->forceNoWaterRefraction = !!rr.forceNoWaterRefraction;
        gu->waterWaveSpeed = rr.waterWaveSpeed;
        gu->waterWaveStrength = rr.waterWaveNormalStrength;
        gu->turbWarpStrength = std::max(0.0f, rr.turbWarpStrength);
        gu->waterTextureDerivativesMultiplier = std::max(0.0f, rr.waterWaveTextureDerivativesMultiplier);
        gu->waterTextureAreaScale = (rr.waterTextureAreaScale < 0.0001f) ? 1.0f : rr.waterTextureAreaScale;

        gu->noBackfaceReflForNoMediaChange = !!rr.disableBackfaceReflectionsForNoMediaChange;
        // The shader glass-blur mode was removed from the interface: the raygen always runs the
        // normal-map path, and the CmGlassBlur pass only serves the optional denoiser.
        gu->glassBlur = false;
        gu->glassDenoise = !!rr.glassDenoise;

        // The master switch is the cvar alone. Every per-draw decision is the draw's own proxy
        // flag: a draw whose sprites or triangles were captured discards its raster copy behind a
        // pane (and has a traced stand-in), one that was not - an unsupported blend mode, a
        // per-frame cap, any other effect - keeps its raster copy. A frame that trips a cap must
        // not switch the whole feature off, or every effect flickers between the traced and the
        // raster look as the list crosses the bound.
        gu->glassParticles = !!rr.glassParticles;
        gu->twirlPortalNormal = !!rr.portalNormalTwirl;
        return;
    }

    gu->cameraMediaType = MEDIA_TYPE_VACUUM;
    gu->reflectRefractMaxDepth = 2;
    gu->indexOfRefractionGlass = 1.52f;
    gu->indexOfRefractionWater = 1.33f;

    QR_SET_VEC3(gu->waterColorAndDensity, 0.3f, 0.73f, 0.63f);
    gu->waterColorAndDensity[3] = 1.0f;
    QR_SET_VEC3(gu->acidColorAndDensity, 0.0f, 0.66f, 0.55f);
    gu->acidColorAndDensity[3] = 10.0f;

    gu->forceNoWaterRefraction = false;
    gu->waterWaveSpeed = 1.0f;
    gu->waterWaveStrength = 1.0f;
    gu->turbWarpStrength = 1.0f;
    gu->waterTextureDerivativesMultiplier = 1.0f;
    gu->waterTextureAreaScale = 1.0f;

    // The fallbacks stand for the defaults a host would otherwise send, so
    // they are expressed in meters and converted through the frame the
    // same way SpatialFrame::ConvertDrawFrame does for a real draw.
    if (!spatialFrame.IsIdentity())
    {
        for (int channel = 0; channel < 3; channel++)
        {
            gu->waterColorAndDensity[channel] = spatialFrame.Transmittance(gu->waterColorAndDensity[channel]);
            gu->acidColorAndDensity[channel] = spatialFrame.Transmittance(gu->acidColorAndDensity[channel]);
        }
        gu->waterWaveSpeed *= spatialFrame.Scale();
        gu->waterTextureAreaScale *= spatialFrame.Scale();
    }

    gu->noBackfaceReflForNoMediaChange = false;
    gu->glassBlur = false;
    gu->glassDenoise = false;
    gu->glassParticles = false;
    gu->twirlPortalNormal = false;
}

static void ApplyRestirPerfTierCap(ShGlobalUniform *gu, uint32_t perfTier)
{
    if (perfTier == 1u)
    {
        gu->restirParams[1] = std::min<uint32_t>(gu->restirParams[1], 6u);
    }
    else if (perfTier >= 2u)
    {
        gu->restirParams[1] = std::min<uint32_t>(gu->restirParams[1], 4u);
    }
}

void VulkanDevice::FillUniform(ShGlobalUniform *gu, const QrDrawFrameInfo &drawInfo) const
{
    const float IdentityMat4x4[16] =
    {
        1,0,0,0,
        0,1,0,0,
        0,0,1,0,
        0,0,0,1
    };

    const float aspect = static_cast< float >( renderResolution.Width() ) / static_cast< float >( renderResolution.Height() );

    {
        memcpy( gu->viewPrev, gu->view, 16 * sizeof( float ) );
        memcpy( gu->projectionPrev, gu->projection, 16 * sizeof( float ) );

        memcpy( gu->view, drawInfo.view, 16 * sizeof( float ) );

        Matrix::MakeProjectionMatrix( gu->projection,
                                      aspect,
                                      drawInfo.fovYRadians,
                                      drawInfo.cameraNear,
                                      drawInfo.cameraFar );

        Matrix::Inverse( gu->invView, gu->view );
        Matrix::Inverse( gu->invProjection, gu->projection );

        memcpy( gu->cameraPositionPrev, gu->cameraPosition, 3 * sizeof( float ) );
        gu->cameraPosition[ 0 ] = gu->invView[ 12 ];
        gu->cameraPosition[ 1 ] = gu->invView[ 13 ];
        gu->cameraPosition[ 2 ] = gu->invView[ 14 ];
    }

    {
        static_assert( sizeof( gu->instanceGeomInfoOffset ) == sizeof( gu->instanceGeomInfoOffsetPrev ) );
        memcpy( gu->instanceGeomInfoOffsetPrev, gu->instanceGeomInfoOffset, sizeof( gu->instanceGeomInfoOffset ) );
    }

    {
        gu->frameId   = frameId;
        gu->timeDelta = static_cast< float >( std::max< double >( currentFrameTime - previousFrameTime, 0.001 ) );
        gu->time      = static_cast< float >( currentFrameTime );
    }

    {
        gu->renderWidth  = static_cast< float >( renderResolution.Width() );
        gu->renderHeight = static_cast< float >( renderResolution.Height() );
        assert( ( int )gu->renderWidth % 2 == 0 );

        gu->upscaledRenderWidth  = static_cast< float >( renderResolution.UpscaledWidth() );
        gu->upscaledRenderHeight = static_cast< float >( renderResolution.UpscaledHeight() );

        gu->jitterPrevX = gu->jitterX;
        gu->jitterPrevY = gu->jitterY;

        const QrFloat2D jitter = ComputeFrameJitter(renderResolution, frameId);

        gu->jitterX = jitter.data[ 0 ];
        gu->jitterY = jitter.data[ 1 ];
    }

    gu->lightCount     = scene->GetLightManager()->GetLightCount();
    gu->lightCountPrev = scene->GetLightManager()->GetLightCountPrev();
    gu->directionalLightExists = scene->GetLightManager()->DoesDirectionalLightExist();

    FillUniformTonemappingAndSky(gu, drawInfo, cubemapManager.get(), IdentityMat4x4);

    FillUniformDebugFlags(gu, drawInfo.pDebugParams);

    gu->coreQ2RTX = 1u;

    FillUniformTextures(gu, drawInfo.pTexturesParams);

    ApplySdrLightingUniforms(gu, drawInfo);

    const bool externalUpscaler = (nvrhiFrameSkeleton != nullptr)
        ? renderResolution.IsAmdFsrEnabled()
        : renderResolution.IsActiveUpscaleEnabled();
    const uint32_t lightIndexIgnoreFpv = (drawInfo.pIlluminationParams != nullptr)
        ? scene->GetLightManager()->GetLightIndexIgnoreFPVShadows(
              currentFrameState.GetFrameIndex(),
              drawInfo.pIlluminationParams->lightUniqueIdIgnoreFirstPersonViewerShadows)
        : LIGHT_INDEX_NONE;
    FillUniformBaseIllumination(gu, drawInfo.pIlluminationParams, lightIndexIgnoreFpv, externalUpscaler);
    ApplyRestirPerfTierCap(gu, renderResolution.GetPerformanceTier());

    FillIdTech8Uniforms(gu, drawInfo.pIlluminationParams, rhiRtDirectPass.get());
    FillSunBounceCeilingAndGiGuiding(gu, scene->GetLightManager().get());
    FillUnderwaterMurkUniforms(gu, drawInfo.postEffectParams);

    FillUniformBloom(gu, drawInfo.pBloomParams);

    static_assert(
        QR_MEDIA_TYPE_VACUUM == MEDIA_TYPE_VACUUM &&
        QR_MEDIA_TYPE_WATER == MEDIA_TYPE_WATER &&
        QR_MEDIA_TYPE_GLASS == MEDIA_TYPE_GLASS &&
        QR_MEDIA_TYPE_ACID == MEDIA_TYPE_ACID,
        "Interface and GLSL constants must be identical" );

    FillUniformReflectRefract(gu, drawInfo.pReflectRefractParams, spatialFrame);

    gu->rayCullBackFaces  = rayCullBackFacingTriangles ? 1 : 0;
    gu->rayLength         = clamp( drawInfo.rayLength, 0.0025f, ( float )MAX_RAY_LENGTH );
    gu->primaryRayMinDist = clamp( drawInfo.cameraNear, 2.5e-5f, gu->rayLength );

    std::array<QrFogVolume, QR_MAX_FOG_VOLUMES> localFogVolumes{};
    uint32_t localFogVolumeCount = 0;
    const QrSmokeRenderMode localSmokeRenderMode =
        CopyFogAndSmokeSnapshot(gu, localFogVolumes, localFogVolumeCount);

    {
        gu->rayCullMaskWorld = 0;

        if( drawInfo.rayCullMaskWorld & QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT )
        {
            gu->rayCullMaskWorld |= INSTANCE_MASK_WORLD_0;
        }

        if( drawInfo.rayCullMaskWorld & QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT )
        {
            gu->rayCullMaskWorld |= INSTANCE_MASK_WORLD_1;
        }

        if( drawInfo.rayCullMaskWorld & QR_DRAW_FRAME_RAY_CULL_WORLD_2_BIT )
        {
            if( allowGeometryWithSkyFlag )
            {
                throw QrException( QR_WRONG_ARGUMENT, "QR_DRAW_FRAME_RAY_CULL_WORLD_2_BIT cannot be used, as QrInstanceCreateInfo::allowGeometryWithSkyFlag was true" );
            }

            gu->rayCullMaskWorld |= INSTANCE_MASK_WORLD_2;
        }

#if RAYCULLMASK_SKY_IS_WORLD2
        if( drawInfo.rayCullMaskWorld & QR_DRAW_FRAME_RAY_CULL_SKY_BIT )
        {
            if( !allowGeometryWithSkyFlag )
            {
                throw QrException( QR_WRONG_ARGUMENT, "QR_DRAW_FRAME_RAY_CULL_SKY_BIT cannot be used, as QrInstanceCreateInfo::allowGeometryWithSkyFlag was false" );
            }

            gu->rayCullMaskWorld |= INSTANCE_MASK_WORLD_2;
        }
#else
    #error Handle QR_DRAW_FRAME_RAY_CULL_SKY_BIT, if there is no WORLD_2
#endif

        if( allowGeometryWithSkyFlag )
        {
            gu->rayCullMaskWorld_Shadow = ( gu->rayCullMaskWorld & ( ~INSTANCE_MASK_WORLD_2 ) );
        }
        else
        {
            gu->rayCullMaskWorld_Shadow = gu->rayCullMaskWorld;
        }

        // A pane joins shadow rays through its own bit: the light that crosses it
        // is tinted by it and, with depth, leaves its far face bent. Switched off,
        // panes are not on the shadow rays at all and the light passes untinted.
        if( ( drawInfo.pReflectRefractParams == nullptr ) || ( drawInfo.pReflectRefractParams->glassShadows != 0 ) )
        {
            gu->rayCullMaskWorld_Shadow |= INSTANCE_MASK_GLASS;
        }
    }

    gu->waterNormalTextureIndex = textureManager->GetWaterNormalTextureIndex();

    gu->sceneUnitsPerHostUnit = std::max( spatialFrame.Scale(), 1e-6f );

    gu->cameraRayConeSpreadAngle = atanf( ( 2.0f * tanf( drawInfo.fovYRadians * 0.5f ) ) / ( float )renderResolution.Height() );

    FillUniformWorldUpVector(gu, drawInfo.worldUpVector);

    FrameParticleFeatureFlags particleFeatureFlags = {};
    particleFeatureFlags.smokeRenderMode = localSmokeRenderMode;
    {
        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        particleFeatureFlags.hasWaterMediaOrClouds = underwaterLiquidClouds.HasActiveClouds() ||
                                                     HasWaterMediumVolume(activeMediumVolumes);
        particleFeatureFlags.hasWaterSlimeVolumes =
            waterSlimeMediumVolumeCount.load(std::memory_order_acquire) > 0u;
        particleFeatureFlags.hasPendingStains = !pendingSurfaceStains.empty();
    }

    FillVolumetricCameraUniform(
        gu, drawInfo, aspect,
        (localSmokeRenderMode == QR_SMOKE_RENDER_MODE_VOLUMETRIC) ||
            particleFeatureFlags.hasWaterMediaOrClouds);

    gu->antiFireflyEnabled = !!drawInfo.forceAntiFirefly;

    FillLevelFogUniform( gu, drawInfo );

    FillUniformFogVolumes(gu, localFogVolumes, localFogVolumeCount);

    FillUniformSceneFeatureFlags(gu, drawInfo, particleFeatureFlags);
}

QrSmokeRenderMode VulkanDevice::CopyFogAndSmokeSnapshot(
    ShGlobalUniform *gu,
    std::array<QrFogVolume, QR_MAX_FOG_VOLUMES> &outFogVolumes,
    uint32_t &outFogVolumeCount) const
{
    bool localSmokeWindDirectionSet = false;
    QrFloat3D localSmokeWindDirection = {};
    QrSmokeRenderMode localSmokeRenderMode = QR_SMOKE_RENDER_MODE_VOLUMETRIC;
    {
        std::lock_guard<std::mutex> lock(fogAndSmokeMutex);
        localSmokeWindDirectionSet = smokeWindDirectionSet;
        localSmokeWindDirection = smokeWindDirection;
        localSmokeRenderMode = smokeRenderMode;
        outFogVolumes = fogVolumes;
        outFogVolumeCount = fogVolumeCount;
    }

    gu->smokeWindX = 0.45f;
    gu->smokeWindY = 0.20f;
    gu->smokeWindZ = 0.87f;
    if (localSmokeWindDirectionSet)
    {
        const QrFloat3D wind = spatialFrame.Direction(localSmokeWindDirection);
        const float windLength = std::sqrt(wind.data[0] * wind.data[0] +
                                           wind.data[1] * wind.data[1] +
                                           wind.data[2] * wind.data[2]);
        if (windLength > 0.000001f)
        {
            gu->smokeWindX = wind.data[0] / windLength;
            gu->smokeWindY = wind.data[1] / windLength;
            gu->smokeWindZ = wind.data[2] / windLength;
        }
    }
    return localSmokeRenderMode;
}

void VulkanDevice::RequestScreenshot(const char *pFilePath)
{
    if (pFilePath != nullptr && pFilePath[0] != '\0')
    {
        std::lock_guard<std::mutex> lock(screenshotMutex);
        pendingScreenshotPath = pFilePath;
    }
}

QrResult VulkanDevice::GetFrameReadbackRequirements(QrFrameReadbackFormat format, QrBool32 includeUi,
                                                     uint32_t *pWidth, uint32_t *pHeight,
                                                     uint32_t *pRowPitch, uint64_t *pBufferSize) const
{
    if (pWidth == nullptr || pHeight == nullptr || pRowPitch == nullptr || pBufferSize == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (nvrhiFrameSkeleton == nullptr || nvrhiFrameSkeleton->IsUnavailable())
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    return nvrhiFrameSkeleton->GetFrameReadbackRequirements(format, includeUi, *pWidth, *pHeight,
                                                            *pRowPitch, *pBufferSize);
}

QrResult VulkanDevice::RequestFrameReadback(const QrFrameReadbackInfo *pInfo, uint64_t *pRequestId)
{
    if (pInfo == nullptr || pRequestId == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (nvrhiFrameSkeleton == nullptr || nvrhiFrameSkeleton->IsUnavailable())
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    return nvrhiFrameSkeleton->RequestFrameReadback(currentFrameState.GetFrameIndex(), *pInfo,
                                                     *pRequestId);
}

QrResult VulkanDevice::GetFrameReadbackStatus(uint64_t requestId, QrBool32 *pDone) const
{
    if (pDone == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (nvrhiFrameSkeleton == nullptr || nvrhiFrameSkeleton->IsUnavailable())
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    return nvrhiFrameSkeleton->GetFrameReadbackStatus(requestId, *pDone);
}

QrResult VulkanDevice::SetHdrDisplay(const QrHdrDisplayInfo *pInfo)
{
    if (pInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (swapchain == nullptr)
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    swapchain->SetHdrDisplay(*pInfo);
    if (amdFsr != nullptr)
    {
        const QrHdrDisplayStatus effective = swapchain->GetEffectiveHdrStatus();
        amdFsr->SetHdrDisplayActive(effective.hdrActive != 0);
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::GetHdrDisplayStatus(QrHdrDisplayStatus *pStatus) const
{
    if (pStatus == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    *pStatus = {};
    if (swapchain == nullptr)
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    *pStatus = swapchain->GetHdrDisplayStatus();
    return QR_SUCCESS;
}

namespace qray
{

struct GpuParticleFrameBuilder
{
    struct Outputs
    {
        std::vector<RhiGpuParticlePass::SpawnSubmission> &spawns;
        std::vector<RhiGpuParticlePass::VolumeSubmission> &volumes;
        std::vector<QrMediumVolume> &mediumVolumes;
        std::vector<QrSurfaceStainInfo> &cpuStains;
        std::vector<QrLiquidWaveImpulseInfo> &cpuWaveImpulses;
        std::vector<VolumetricSmokePuff> &underwaterCloudPuffs;
        NvrhiFrameSkeleton::SkyFrameInputs::SurfaceStains stains = {};
        NvrhiFrameSkeleton::SkyFrameInputs::LiquidWaves liquidWaves = {};
        NvrhiFrameSkeleton::SkyFrameInputs::GpuParticles inputs = {};

        explicit Outputs(VulkanDevice &dev)
            : spawns(dev.frameParticleSpawnsScratch),
              volumes(dev.frameParticleVolumesScratch),
              mediumVolumes(dev.frameMediumVolumesScratch),
              cpuStains(dev.frameSurfaceStainsScratch),
              cpuWaveImpulses(dev.frameLiquidWaveImpulsesScratch),
              underwaterCloudPuffs(dev.frameUnderwaterCloudPuffsScratch)
        {
        }
    };

    static void EnqueueSpawnLiquidClouds(const QrParticleBurstInfo &b,
                                         const std::vector<QrMediumVolume> &media,
                                         const float worldUp[3],
                                         UnderwaterLiquidClouds &clouds)
    {
        if (b.count == 0u)
        {
            return;
        }
        const bool isBlood =
            (b.stain.kind == QR_SURFACE_STAIN_BLOOD) ||
            ((b.flags & QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT) != 0u);
        const bool isAcid =
            (b.stain.kind == QR_SURFACE_STAIN_ACID) ||
            ((b.flags & QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT) != 0u);
        if (!isBlood && !isAcid)
        {
            return;
        }

        LiquidCloudEvent ev;
        ev.kind = isBlood ? LiquidCloudKind::Blood : LiquidCloudKind::Acid;
        std::memcpy(ev.position, b.origin.data, sizeof(ev.position));
        ev.size = std::max(b.sizeStartMax, 0.02f);
        if (isAcid)
        {
            std::copy_n(b.colorStart.data, 3, ev.tint);
        }
        ev.cluster = b.cluster;
        clouds.AddEvent(ev, media, worldUp);
    }

    static void PopulateSurfaceStainsAndWaves(VulkanDevice &dev,
                                              const ShGlobalUniform *globalUniform,
                                              const float sceneUp[3],
                                              float dt,
                                              Outputs &out)
    {
        out.cpuStains.swap(dev.pendingSurfaceStains);
        out.stains.pCpuStains = out.cpuStains.empty() ? nullptr : out.cpuStains.data();
        out.stains.cpuStainCount = static_cast<uint32_t>(out.cpuStains.size());
        out.stains.dt = dt;
        out.stains.mediumVolumesVersion = dev.mediumVolumesVersion;

        out.cpuWaveImpulses.swap(dev.pendingLiquidWaveImpulses);
        out.liquidWaves.pCpuImpulses = out.cpuWaveImpulses.empty() ? nullptr : out.cpuWaveImpulses.data();
        out.liquidWaves.cpuImpulseCount = static_cast<uint32_t>(out.cpuWaveImpulses.size());
        std::memcpy(out.liquidWaves.sceneUp, sceneUp, sizeof(out.liquidWaves.sceneUp));
        if (globalUniform != nullptr)
        {
            out.liquidWaves.cameraPos[0] = globalUniform->cameraPosition[0];
            out.liquidWaves.cameraPos[1] = globalUniform->cameraPosition[1];
            out.liquidWaves.cameraPos[2] = globalUniform->cameraPosition[2];
            out.liquidWaves.hasCameraPos = true;
        }
        out.liquidWaves.dt = dt;
        out.liquidWaves.simTime = dev.gpuParticleSimTime;
    }

    static void StepLiquidClouds(VulkanDevice &dev, float dt, Outputs &out)
    {
        out.mediumVolumes = dev.activeMediumVolumes;
        if (!out.mediumVolumes.empty())
        {
            if (dev.rhiGpuParticlePass != nullptr)
            {
                std::vector<RhiGpuParticlePass::LiquidWaterEvent> gpuEvents;
                dev.rhiGpuParticlePass->ConsumeLiquidWaterEvents(gpuEvents);
                for (const RhiGpuParticlePass::LiquidWaterEvent &ge : gpuEvents)
                {
                    LiquidCloudEvent ev;
                    ev.kind = (ge.kind == static_cast<uint32_t>(LiquidCloudKind::Acid))
                        ? LiquidCloudKind::Acid
                        : LiquidCloudKind::Blood;
                    std::copy_n(ge.position, 3, ev.position);
                    ev.size = ge.size;
                    std::copy_n(ge.tint, 3, ev.tint);
                    dev.underwaterLiquidClouds.AddEvent(ev, out.mediumVolumes, out.inputs.worldUp);
                }
            }
            for (const RhiGpuParticlePass::SpawnSubmission &sub : out.spawns)
            {
                EnqueueSpawnLiquidClouds(sub.burst, out.mediumVolumes, out.inputs.worldUp,
                                         dev.underwaterLiquidClouds);
            }
        }
        dev.underwaterLiquidClouds.Step(dt, out.mediumVolumes, out.inputs.worldUp,
                                        out.underwaterCloudPuffs);
    }

    static void EmitUnderwaterSmokeBubbles(VulkanDevice &dev, float dt, Outputs &out)
    {
        std::vector<UnderwaterSmokeEvent> smokeEvents;
        smokeEvents.swap(dev.pendingUnderwaterSmokeEvents);
        if (!smokeEvents.empty() && dt > 0.0f)
        {
            UnderwaterBubbleFrameContext bubbleCtx;
            bubbleCtx.dt = dt;
            bubbleCtx.simTime = dev.gpuParticleSimTime;
            std::memcpy(bubbleCtx.worldUp, out.inputs.worldUp, sizeof(bubbleCtx.worldUp));
            bubbleCtx.pMediumVolumes = out.mediumVolumes.empty() ? nullptr : out.mediumVolumes.data();
            bubbleCtx.mediumVolumeCount = static_cast<uint32_t>(out.mediumVolumes.size());
            std::vector<QrParticleBurstInfo> smokeBursts;
            dev.underwaterSmokeBubbleEmitter.EmitFromSmokeEvents(bubbleCtx, smokeEvents, smokeBursts);
            for (const QrParticleBurstInfo &b : smokeBursts)
            {
                out.spawns.push_back({ b, 0u });
            }
        }
    }

    static void Build(VulkanDevice &dev,
                      const ShGlobalUniform *globalUniform,
                      bool renderUiOnly,
                      bool enableCollision,
                      Outputs &out)
    {
        out.spawns.clear();
        out.volumes.clear();
        out.mediumVolumes.clear();
        out.cpuStains.clear();
        out.cpuWaveImpulses.clear();
        out.underwaterCloudPuffs.clear();
        out.stains = {};
        out.liquidWaves = {};
        out.inputs = {};
        if (renderUiOnly)
        {
            std::lock_guard<std::mutex> lock(dev.gpuParticleMutex);
            dev.pendingUnderwaterSmokeEvents.clear();
            return;
        }

        // ResolveSceneUp locks gpuParticleMutex internally, so resolve before acquiring lock.
        float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
        dev.ResolveSceneUp(sceneUp);

        if (globalUniform != nullptr)
        {
            std::memcpy(out.inputs.worldUp, globalUniform->worldUpVector, sizeof(out.inputs.worldUp));
        }

        const float dt = globalUniform != nullptr ? std::clamp(globalUniform->timeDelta, 0.0f, 0.1f) : 0.0f;
        std::lock_guard<std::mutex> lock(dev.gpuParticleMutex);
        dev.gpuParticleSimTime += dt;

        for (size_t i = 0; i < dev.pendingParticleBursts.size(); i++)
        {
            out.spawns.push_back(
                { dev.pendingParticleBursts[i], dev.pendingParticleBurstTextureIndices[i] });
        }
        dev.pendingParticleBursts.clear();
        dev.pendingParticleBurstTextureIndices.clear();

        PopulateSurfaceStainsAndWaves(dev, globalUniform, sceneUp, dt, out);

        if (dt > 0.0f)
        {
            const RhiGpuParticlePass::LightStyleTableView styleView{
                globalUniform != nullptr ? globalUniform->lightStyleScales : nullptr,
                QR_LIGHT_STYLE_COUNT,
            };
            for (size_t i = 0; i < dev.activeParticleEmitters.size(); i++)
            {
                RhiGpuParticlePass::StepEmitterSpawns(dev.activeParticleEmitters[i],
                                                      dev.activeEmitterTextureIndices[i], dt,
                                                      styleView, dev.activeEmitterStates[i],
                                                      out.spawns);
            }
        }

        const size_t volumeCount = std::min(dev.activeVectorFieldVolumes.size(),
                                            dev.activeVectorFieldAtlasSlots.size());
        out.volumes.reserve(volumeCount);
        for (size_t i = 0; i < volumeCount; i++)
        {
            out.volumes.push_back(
                { dev.activeVectorFieldVolumes[i], dev.activeVectorFieldAtlasSlots[i] });
        }

        StepLiquidClouds(dev, dt, out);
        EmitUnderwaterSmokeBubbles(dev, dt, out);

        out.inputs.pSpawns = out.spawns.empty() ? nullptr : out.spawns.data();
        out.inputs.spawnCount = static_cast<uint32_t>(out.spawns.size());
        out.inputs.pVolumes = out.volumes.empty() ? nullptr : out.volumes.data();
        out.inputs.volumeCount = static_cast<uint32_t>(out.volumes.size());
        out.inputs.pMediumVolumes =
            out.mediumVolumes.empty() ? nullptr : out.mediumVolumes.data();
        out.inputs.mediumVolumeCount = static_cast<uint32_t>(out.mediumVolumes.size());
        out.inputs.dt = dt;
        out.inputs.time = dev.gpuParticleSimTime;
        out.inputs.enableCollision = enableCollision;
    }
};

namespace
{
void SyncFrameHdrDisplayState(const Swapchain *pSwapchain,
                              FidelityFX::FSR *pFsr,
                              NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    if (pSwapchain == nullptr)
    {
        return;
    }

    const QrHdrDisplayStatus hdrStatus = pSwapchain->GetEffectiveHdrStatus();
    sky.hdrDisplayMode = hdrStatus.hdrActive != 0 ? hdrStatus.activeMode : QR_HDR_DISPLAY_MODE_OFF;
    sky.hdrPeakBrightnessNits = hdrStatus.peakBrightnessNits;
    sky.hdrPaperWhiteNits = hdrStatus.paperWhiteNits;
    if (pFsr != nullptr)
    {
        pFsr->SetHdrDisplayActive(hdrStatus.hdrActive != 0);
    }
}
} // namespace

} // namespace qray

void VulkanDevice::SyncFrameGenerationBeforeRender()
{
    if (amdFrameGeneration == nullptr || swapchain == nullptr || !swapchain->IsFrameGenerationActive())
    {
        return;
    }

    const QrHdrDisplayStatus hdrStatus = swapchain->GetHdrDisplayStatus();
    FidelityFX::FrameGenerationContextConfig fgConfig;
    fgConfig.displayWidth     = swapchain->GetWidth();
    fgConfig.displayHeight    = swapchain->GetHeight();
    fgConfig.maxRenderWidth   = swapchain->GetWidth();
    fgConfig.maxRenderHeight  = swapchain->GetHeight();
    fgConfig.backBufferFormat = swapchain->GetSurfaceFormat();
    fgConfig.hudlessFormat    = swapchain->GetSurfaceFormat();
    fgConfig.hdrActive        = hdrStatus.hdrActive != 0;
    amdFrameGeneration->EnsureFrameGenerationContext(fgConfig);
}

bool VulkanDevice::PrepareScreenshotAndFgDisableFlag(const QrDrawFrameInfo &drawInfo)
{
    bool hasPendingScreenshot = false;
    {
        std::lock_guard<std::mutex> lock(screenshotMutex);
        hasPendingScreenshot = !pendingScreenshotPath.empty();
        if (hasPendingScreenshot)
        {
            nvrhiFrameSkeleton->RequestScreenshot(pendingScreenshotPath);
            pendingScreenshotPath.clear();
        }
    }
    return (drawInfo.renderUiOnly != 0) || hasPendingScreenshot;
}

bool VulkanDevice::ConfigureSwapchainAcquireForFrame(std::function<bool()> acquireForSubmission,
                                                     std::function<bool()> &outDeferredAcquire)
{
    const bool eagerForFg =
        (swapchain != nullptr && swapchain->IsFrameGenerationActive()) ||
        (amdFrameGeneration != nullptr && amdFrameGeneration->WantsEnabled());
    if (eagerForFg)
    {
        outDeferredAcquire = {};
        return acquireForSubmission();
    }
    outDeferredAcquire = std::move(acquireForSubmission);
    return true;
}

void VulkanDevice::FinishFrameGenerationAfterPresent()
{
    if (amdFrameGeneration == nullptr || swapchain == nullptr || !swapchain->IsFrameGenerationActive())
    {
        return;
    }
    amdFrameGeneration->AdvanceFrameId();
    if (nvrhiFrameSkeleton != nullptr && nvrhiFrameSkeleton->DidCaptureFgHudless())
    {
        nvrhiFrameSkeleton->AdvanceFgHudlessSlot();
    }
}

void VulkanDevice::WaitForFrameGenerationSlotIfNeeded(uint32_t frameIndex,
                                                      CpuFrameProfiler *cpuProfiler)
{
    if (swapchain != nullptr && swapchain->IsFrameGenerationActive() &&
        swapchain->GetMaxFrameLatency() == 1 && rhiFrameContext != nullptr &&
        rhiFrameContext->IsCreated())
    {
        rhiFrameContext->WaitForSlot(frameIndex, cpuProfiler);
    }
}

static void PopulateWaterCausticsFrameInputs(const QrDrawFrameInfo &drawInfo,
                                             const ShGlobalUniform *globalUniform,
                                             NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    const float currentTime = globalUniform != nullptr ? globalUniform->time : drawInfo.currentTime;
    sky.waterCaustics = ResolveWaterCausticsSettings(
        drawInfo.pReflectRefractParams,
        currentTime,
        sky.liquidWaves.sceneUp,
        1.0f);
}

static void PartitionWorldDraws(const std::vector<RasterizedDataCollector::DrawInfo> &worldDraws,
                                std::vector<RasterizedDataCollector::DrawInfo> &smokeDraws,
                                std::vector<RasterizedDataCollector::DrawInfo> &particleDraws)
{
    smokeDraws.clear();
    particleDraws.clear();
    for (const RasterizedDataCollector::DrawInfo &info : worldDraws)
    {
        if ((info.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0)
        {
            smokeDraws.push_back(info);
        }
        if ((info.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_PARTICLE) != 0)
        {
            particleDraws.push_back(info);
        }
    }
}

static void MergeVolumetricSmokePuffs(const std::vector<VolumetricSmokePuff> &underwaterPuffs,
                                      std::vector<VolumetricSmokePuff> &combined,
                                      NvrhiFrameSkeleton::SkyFrameInputs &sky)
{
    combined.clear();
    if (sky.hostVolumetricSmokeEnabled && sky.volumetricSmokePuffs != nullptr &&
        sky.volumetricSmokePuffCount > 0u)
    {
        combined.insert(
            combined.end(),
            sky.volumetricSmokePuffs,
            sky.volumetricSmokePuffs + sky.volumetricSmokePuffCount);
    }
    const size_t remainingCap = combined.size() < MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS
        ? (MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS - combined.size())
        : 0u;
    const size_t copyCount = std::min(remainingCap, underwaterPuffs.size());
    combined.insert(
        combined.end(),
        underwaterPuffs.begin(),
        underwaterPuffs.begin() + static_cast<ptrdiff_t>(copyCount));
    sky.volumetricSmokePuffs = combined.empty() ? nullptr : combined.data();
    sky.volumetricSmokePuffCount = static_cast<uint32_t>(combined.size());
    sky.volumetricSmokeEnabled = !combined.empty();
    sky.volumetricSmokeCompacted = true;
}

namespace qray
{

struct RhiFrameInputBuilder
{
    struct FrameInputPrepContext
    {
        VulkanDevice &dev;
        const QrDrawFrameInfo &drawInfo;
        const ShGlobalUniform *globalUniform = nullptr;
        uint32_t frameIndex = 0u;
        uint32_t upscaledWidth = 0u;
        uint32_t upscaledHeight = 0u;
        bool renderUiOnly = false;
    };

    struct SmokeLaneOut
    {
        const VolumetricSmokePuff *puffs = nullptr;
        uint32_t puffCount = 0u;
        bool enabled = false;
        bool hostEnabled = false;
        bool compacted = false;
    };

    struct ParticleLaneOut
    {
        GpuParticleFrameBuilder::Outputs particleFrame;
        WaterCausticsSettings waterCaustics = {};
        float currentTime = 0.0f;
        const DistortionPrimitive *distortionPrimitives = nullptr;
        uint32_t distortionPrimitiveCount = 0u;

        explicit ParticleLaneOut(VulkanDevice &dev) : particleFrame(dev) {}
    };

    struct SkyLaneOut
    {
        NvrhiFrameSkeleton::SkyFrameInputs::GodRays godRays = {};
        QrDrawFramePostEffectsParams postEffectParams = {};
        ScreenLiquids::FrameOutput managedScreenLiquids = {};
        RhiCloudsPass::LayerParams cloudsParams = {};
        RhiCloudsPass::ShadowParams cloudsShadowParams = {};
        bool cloudsLayer = false;
        uint32_t cloudsQuality = 2u;
        RhiProceduralSkyPass::Params proceduralSkyParams = {};
        RhiProceduralSkyPass::CosmicParams proceduralCosmicParams = {};
    };

    static void PopulateVolumetricSmokeInputs(VulkanDevice &dev,
                                              const ShGlobalUniform *globalUniform,
                                              SmokeLaneOut &out)
    {
        QrSmokeRenderMode localSmokeRenderMode = QR_SMOKE_RENDER_MODE_VOLUMETRIC;
        {
            std::lock_guard<std::mutex> lock(dev.fogAndSmokeMutex);
            localSmokeRenderMode = dev.smokeRenderMode;
        }
        VolumetricSmokeCullParams smokeCull = {};
        const VolumetricSmokeCullParams *pSmokeCull = nullptr;
        if (globalUniform != nullptr && globalUniform->rayLength > 0.0f)
        {
            float viewProj[16] = {};
            Matrix::Multiply(viewProj, globalUniform->view, globalUniform->projection);
            smokeCull = ExtractSmokeCullParams(viewProj, globalUniform->cameraPosition, globalUniform->rayLength);
            pSmokeCull = &smokeCull;
        }
        NvrhiFrameSkeleton::SkyFrameInputs smokeSky = {};
        FillVolumetricSmokeInputs(dev.rasterizedDataCollector.get(), localSmokeRenderMode,
                                  dev.compactedVolumetricSmokePuffs, pSmokeCull, smokeSky);
        dev.lastUploadedSmokePuffCount = smokeSky.volumetricSmokePuffCount;
        out.puffs = smokeSky.volumetricSmokePuffs;
        out.puffCount = smokeSky.volumetricSmokePuffCount;
        out.enabled = smokeSky.volumetricSmokeEnabled;
        out.hostEnabled = smokeSky.hostVolumetricSmokeEnabled;
        out.compacted = smokeSky.volumetricSmokeCompacted;
    }

    static void RunParticleAndOpticalLane(const FrameInputPrepContext &ctx, ParticleLaneOut &out)
    {
        GpuParticleFrameBuilder::Build(ctx.dev, ctx.globalUniform, ctx.renderUiOnly,
                                       !ctx.drawInfo.disableRayTracedGeometry, out.particleFrame);
        NvrhiFrameSkeleton::SkyFrameInputs laneSky = {};
        laneSky.liquidWaves = out.particleFrame.liquidWaves;
        PopulateWaterCausticsFrameInputs(ctx.drawInfo, ctx.globalUniform, laneSky);
        out.waterCaustics = laneSky.waterCaustics;
        if (ctx.globalUniform != nullptr)
        {
            PopulateDistortionAndOpticalInputs(ctx.dev.distortionUploadMutex,
                                               ctx.dev.frameDistortions,
                                               ctx.dev.convertedDistortions,
                                               *ctx.globalUniform, laneSky);
            out.currentTime = laneSky.currentTime;
            out.distortionPrimitives = laneSky.distortionPrimitives;
            out.distortionPrimitiveCount = laneSky.distortionPrimitiveCount;
        }
    }

    static void RunSkyAndGodRaysLane(const FrameInputPrepContext &ctx, SkyLaneOut &out)
    {
        out.postEffectParams = ctx.drawInfo.postEffectParams;
        if (ctx.renderUiOnly)
        {
            PopulateProceduralSkyCosmicUniform({}, {}, SKY_TYPE_COLOR, true, ctx.dev.uniform->GetData());
            return;
        }
        PopulateGodRaysInputs(ctx.drawInfo, ctx.frameIndex, ctx.globalUniform, *ctx.dev.scene,
                              ctx.dev.godRaysLightShaftsScratch.data(), out.godRays);
        ctx.dev.ResolveManagedScreenLiquids(ctx.drawInfo, ctx.globalUniform, ctx.upscaledWidth,
                                            ctx.upscaledHeight, out.postEffectParams,
                                            out.managedScreenLiquids);
        const ProceduralSkyWiringContext skyCtx{
            ctx.dev.rhiCloudsPass.get(), ctx.dev.rhiProceduralSkyPass.get(), ctx.dev.uniform->GetData()
        };
        NvrhiFrameSkeleton::SkyFrameInputs laneSky = {};
        PopulateProceduralSkyFrameInputs(ctx.drawInfo, ctx.globalUniform, *ctx.dev.scene, skyCtx, laneSky);
        out.cloudsParams = laneSky.cloudsParams;
        out.cloudsShadowParams = laneSky.cloudsShadowParams;
        out.cloudsLayer = laneSky.cloudsLayer;
        out.cloudsQuality = laneSky.cloudsQuality;
        out.proceduralSkyParams = laneSky.proceduralSkyParams;
        out.proceduralCosmicParams = laneSky.proceduralCosmicParams;
    }

    static void PopulatePreWaveFrameInputs(const FrameInputPrepContext &ctx,
                                           NvrhiFrameSkeleton::SkyFrameInputs &sky)
    {
        VulkanDevice &dev = ctx.dev;
        if (ctx.drawInfo.pTonemappingParams != nullptr)
        {
            sky.exposureBias = ctx.drawInfo.pTonemappingParams->exposureBias;
            sky.tonemapPower = std::clamp(ctx.drawInfo.pTonemappingParams->tonemapPower, 0.0f, 1.0f);
            sky.tonemapType = qrResolveTonemapMode(ctx.drawInfo.pTonemappingParams);
            sky.exposureParams = *ctx.drawInfo.pTonemappingParams;
        }
        // Keep FSR::SetHdrDisplayActive / EnsureContext on the calling thread before parallel lanes.
        SyncFrameHdrDisplayState(dev.swapchain.get(), dev.amdFsr.get(), sky);
        sky.rayCullMaskWorld = (ctx.globalUniform != nullptr) ? ctx.globalUniform->rayCullMaskWorld : 0u;
        sky.allowGeometryWithSkyFlag = dev.allowGeometryWithSkyFlag;
        sky.disableRayTracedGeometry = ctx.drawInfo.disableRayTracedGeometry;
        sky.preprocessStatic = !ctx.renderUiOnly &&
                               !ctx.drawInfo.disableRayTracedGeometry &&
                               dev.scene->GetVertexPreprocessingMode() == VERT_PREPROC_MODE_ALL;

        sky.portalStaging = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dev.portalList->GetStagingBuffer(ctx.frameIndex)));
        sky.portalDevice = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dev.portalList->GetDeviceLocalBuffer()));
        sky.portalSize = static_cast<uint64_t>(dev.portalList->GetBufferSize());
        dev.portalList->ResetUploads();

        sky.decalStaging = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dev.decalManager->GetStagingBuffer(ctx.frameIndex)));
        sky.decalDevice = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(dev.decalManager->GetDeviceLocalBuffer()));
        sky.decalBufferSize = static_cast<uint64_t>(dev.decalManager->GetBufferSize());
        sky.decalCopySize = static_cast<uint64_t>(dev.decalManager->GetCopySize());
        sky.decalCount = dev.decalManager->GetDecalCount();
        sky.surfaceStains.pTracedDecals = dev.decalManager->GetTracedDecals(ctx.frameIndex);
        sky.surfaceStains.tracedDecalCount = dev.decalManager->GetTracedDecalCount(ctx.frameIndex);

        sky.renderResolution = &dev.renderResolution;
        sky.cameraNear = ctx.drawInfo.cameraNear;
        sky.cameraFar = ctx.drawInfo.cameraFar;
        sky.fovYRadians = ctx.drawInfo.fovYRadians;
        sky.postEffectParams = ctx.drawInfo.postEffectParams;
        sky.postEffectFrameId = dev.frameId;
    }

    static void MergeFrameInputLanes(VulkanDevice &dev,
                                     const SmokeLaneOut &smokeOut,
                                     const ParticleLaneOut &particleOut,
                                     const SkyLaneOut &skyOut,
                                     NvrhiFrameSkeleton::SkyFrameInputs &sky)
    {
        sky.volumetricSmokePuffs = smokeOut.puffs;
        sky.volumetricSmokePuffCount = smokeOut.puffCount;
        sky.volumetricSmokeEnabled = smokeOut.enabled;
        sky.hostVolumetricSmokeEnabled = smokeOut.hostEnabled;
        sky.volumetricSmokeCompacted = smokeOut.compacted;

        const ShTracedDecal *tracedDecals = sky.surfaceStains.pTracedDecals;
        const uint32_t tracedDecalCount = sky.surfaceStains.tracedDecalCount;
        sky.surfaceStains = particleOut.particleFrame.stains;
        sky.surfaceStains.pTracedDecals = tracedDecals;
        sky.surfaceStains.tracedDecalCount = tracedDecalCount;
        sky.liquidWaves = particleOut.particleFrame.liquidWaves;
        sky.gpuParticles = particleOut.particleFrame.inputs;
        sky.waterCaustics = particleOut.waterCaustics;
        sky.currentTime = particleOut.currentTime;
        sky.distortionPrimitives = particleOut.distortionPrimitives;
        sky.distortionPrimitiveCount = particleOut.distortionPrimitiveCount;

        if (!particleOut.particleFrame.underwaterCloudPuffs.empty())
        {
            MergeVolumetricSmokePuffs(particleOut.particleFrame.underwaterCloudPuffs,
                                      dev.combinedVolumetricSmokePuffs, sky);
        }

        sky.godRays = skyOut.godRays;
        sky.postEffectParams = skyOut.postEffectParams;
        sky.cloudsParams = skyOut.cloudsParams;
        sky.cloudsShadowParams = skyOut.cloudsShadowParams;
        sky.cloudsLayer = skyOut.cloudsLayer;
        sky.cloudsQuality = skyOut.cloudsQuality;
        sky.proceduralSkyParams = skyOut.proceduralSkyParams;
        sky.proceduralCosmicParams = skyOut.proceduralCosmicParams;
    }

    static void PrepareFrameInputLanes(const FrameInputPrepContext &ctx,
                                       SkyLaneOut &skyOut,
                                       NvrhiFrameSkeleton::SkyFrameInputs &sky)
    {
        PopulatePreWaveFrameInputs(ctx, sky);

        SmokeLaneOut smokeOut = {};
        ParticleLaneOut particleOut(ctx.dev);
        // Lanes touch disjoint SkyFrameInputs outs, mutexes, and ShGlobalUniform members;
        // Lane 2 (Task 0, calling thread) is the sole writer of dev.uniform->GetData().
        auto runSkyLane = [&ctx, &skyOut]() { RunSkyAndGodRaysLane(ctx, skyOut); };
        auto runSmokeLane = [&ctx, &smokeOut]() {
            PopulateVolumetricSmokeInputs(ctx.dev, ctx.globalUniform, smokeOut);
        };
        auto runParticleLane = [&ctx, &particleOut]() {
            RunParticleAndOpticalLane(ctx, particleOut);
        };

        if (!ctx.renderUiOnly && ctx.dev.nvrhiFrameSkeleton != nullptr)
        {
            const std::array<rhi::RhiCommandRecorder::Task, 3> tasks = {
                rhi::RhiCommandRecorder::MakeTask(runSkyLane),
                rhi::RhiCommandRecorder::MakeTask(runSmokeLane),
                rhi::RhiCommandRecorder::MakeTask(runParticleLane),
            };
            ctx.dev.nvrhiFrameSkeleton->GetCommandRecorder().Dispatch(tasks.data(), 3u);
        }
        else
        {
            runSmokeLane();
            runParticleLane();
            runSkyLane();
        }

        MergeFrameInputLanes(ctx.dev, smokeOut, particleOut, skyOut, sky);
    }

    static bool AcquireFrameForRender(VulkanDevice &dev,
                                      FrameSubmissionSynchronization &submission,
                                      CpuFrameProfiler *cpuProfiler,
                                      NvrhiFrameSkeleton::SkyFrameInputs &sky)
    {
        if (dev.gpuFrameHooks.pfnCallback != nullptr)
        {
            if (!dev.TryAcquireFrameForSubmission(submission, cpuProfiler))
            {
                return false;
            }
            sky.gpuFrameCallback = [&dev](QrayGpuFramePhase phase, nvrhi::ICommandList *pCommandList,
                                          nvrhi::ITexture *pOutputColor, nvrhi::ITexture *pBackBuffer,
                                          uint32_t frameIdx) {
                dev.InvokeGpuFrameCallback(phase, pCommandList, pOutputColor, pBackBuffer, frameIdx);
            };
            return true;
        }
        return dev.ConfigureSwapchainAcquireForFrame(
            [&dev, &submission, cpuProfiler] {
                return dev.TryAcquireFrameForSubmission(submission, cpuProfiler);
            },
            sky.acquireSwapchainForPresent);
    }
};

} // namespace qray

bool VulkanDevice::RenderThroughRhi(const QrDrawFrameInfo &drawInfo)
{
    if (nvrhiFrameSkeleton == nullptr || nvrhiFrameSkeleton->IsUnavailable())
    {
        throw QrException(QR_GRAPHICS_API_ERROR,
                          "RHI: the frame skeleton is unavailable, the frame cannot be drawn");
    }

    const uint32_t frameIndex = currentFrameState.GetFrameIndex();

    CpuFrameProfiler *cpuProfiler = cpuFrameProfiler.IsEnabled() ? &cpuFrameProfiler : nullptr;
    CpuProfileScope prepareInputs(cpuProfiler, QR_CPU_PASS_PREPARE);
    ShGlobalUniform *globalUniform = uniform->GetData();
    if (globalUniform != nullptr && decalManager != nullptr &&
        decalManager->GetTracedDecalCount(frameIndex) > 0u)
    {
        globalUniform->sceneFeatureParams[0] |= SCENE_FEATURE_HAS_SURFACE_STAINS;
    }
    EnsureLegacyFramebuffersForFrame(renderResolution, framebuffers.get(), nvrhiFrameSkeleton.get(),
                                     globalUniform, rhiIdTech8GiPass.get(), amdFsr.get(),
                                     drawInfo.renderUiOnly != 0);
    const QrFloat3D skyViewerPosition =
        drawInfo.pSkyParams ? drawInfo.pSkyParams->skyViewerPosition : QrFloat3D{ 0, 0, 0 };

    const std::vector<RasterizedDataCollector::DrawInfo> &skyDraws =
        rasterizedDataCollector->GetSkyDrawInfos();

    const std::vector<RasterizedDataCollector::DrawInfo> &worldDraws =
        rasterizedDataCollector->GetRasterDrawInfos();

    PartitionWorldDraws(worldDraws, smokeDraws, particleDraws);

    const std::vector<RasterizedDataCollector::ParticlePointDrawInfo> &particlePointDraws =
        rasterizedDataCollector->GetParticlePointDrawInfos();

    const std::vector<RasterizedDataCollector::DrawInfo> &swapchainDraws =
        rasterizedDataCollector->GetSwapchainDrawInfos();

    prepareInputs.Finish();

    CpuProfileScope fillInputs(cpuProfiler, QR_CPU_PASS_PREPARE);

    NvrhiFrameSkeleton::SkyFrameInputs sky = {};
    sky.renderUiOnly = drawInfo.renderUiOnly != 0;
    sky.cpuProfiler = cpuProfiler;
    sky.framebuffers = framebuffers.get();
    sky.draws = skyDraws.data();
    sky.drawCount = static_cast<uint32_t>(skyDraws.size());
    sky.width = renderResolution.Width();
    sky.height = renderResolution.Height();
    sky.upscaledWidth = renderResolution.UpscaledWidth();
    sky.upscaledHeight = renderResolution.UpscaledHeight();
    memcpy(sky.view, globalUniform->view, sizeof(sky.view));
    memcpy(sky.projection, globalUniform->projection, sizeof(sky.projection));
    sky.jitter[0] = globalUniform->jitterX;
    sky.jitter[1] = globalUniform->jitterY;
    memcpy(sky.skyViewerPos, skyViewerPosition.data, sizeof(sky.skyViewerPos));
    sky.applyVertexColorGamma = rasterizedVertexColorGamma;
    memcpy(sky.skyFaceViewProj, globalUniform->viewProjCubemap, sizeof(sky.skyFaceViewProj));
    sky.worldDraws = worldDraws.data();
    sky.worldDrawCount = static_cast<uint32_t>(worldDraws.size());
    sky.smokeDraws = smokeDraws.data();
    sky.smokeDrawCount = static_cast<uint32_t>(smokeDraws.size());
    sky.particleDraws = particleDraws.data();
    sky.particleDrawCount = static_cast<uint32_t>(particleDraws.size());
    sky.particlePointDraws = particlePointDraws.data();
    sky.particlePointDrawCount = static_cast<uint32_t>(particlePointDraws.size());
    sky.particlePointGeometry = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetParticlePointStagingBuffer(frameIndex)));
    sky.particlePointStagingSize = rasterizedDataCollector->GetParticlePointBufferSize();
    sky.rasterParticlePointDevice = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetParticlePointBuffer()));
    sky.rasterParticlePointCopyBytes =
        rasterizedDataCollector->GetCurrentParticlePointCount() * sizeof(QrParticlePoint);

    const std::vector<ParticleProxy> &particleProxies =
        rasterizedDataCollector->GetParticleProxies();
    sky.particleProxies = particleProxies.empty() ? nullptr : particleProxies.data();
    sky.particleProxyCount = static_cast<uint32_t>(particleProxies.size());

    sky.swapchainDraws = swapchainDraws.data();
    sky.swapchainDrawCount = static_cast<uint32_t>(swapchainDraws.size());
    sky.swapchainVertexStaging = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetVertexStagingBuffer(frameIndex)));
    sky.swapchainIndexStaging = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetIndexStagingBuffer(frameIndex)));
    sky.swapchainVertexStagingSize = rasterizedDataCollector->GetVertexBufferSize();
    sky.swapchainIndexStagingSize = rasterizedDataCollector->GetIndexBufferSize();
    sky.rasterVertexDevice = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetVertexBuffer()));
    sky.rasterIndexDevice = static_cast<uint64_t>(reinterpret_cast<uintptr_t>(
        rasterizedDataCollector->GetIndexBuffer()));
    sky.rasterVertexCopyBytes = rasterizedDataCollector->GetCurrentVertexCount() * sizeof(QrVertex);
    sky.rasterIndexCopyBytes = rasterizedDataCollector->GetCurrentIndexCount() * sizeof(uint32_t);
    sky.disableRasterization = drawInfo.disableRasterization;
    sky.uniform = uniform;
    sky.tonemapping = tonemapping.get();
    sky.disableEyeAdaptation = drawInfo.disableEyeAdaptation != 0;

    RhiFrameInputBuilder::SkyLaneOut skyLaneOut = {};
    const RhiFrameInputBuilder::FrameInputPrepContext prepCtx{
        *this, drawInfo, globalUniform, frameIndex,
        sky.upscaledWidth, sky.upscaledHeight, sky.renderUiOnly,
    };
    RhiFrameInputBuilder::PrepareFrameInputLanes(prepCtx, skyLaneOut, sky);

    sky.disableFrameGeneration = PrepareScreenshotAndFgDisableFlag(drawInfo);

    FrameSubmissionSynchronization submission;
    fillInputs.Finish();
    if (!RhiFrameInputBuilder::AcquireFrameForRender(*this, submission, cpuProfiler, sky))
    {
        return false;
    }

    SyncFrameGenerationBeforeRender();

    if (!nvrhiFrameSkeleton->Render(swapchain.get(), frameIndex, sky, submission))
    {
        if (submission.semaphoreToWait != VK_NULL_HANDLE)
        {
            currentFrameState.SetSemaphore(submission.semaphoreToWait, submission.semaphoreWaitStage);
        }
        return false;
    }
    SyncRenderedCloudShadowPlacement(rhiCloudsPass.get(), uniform->GetData(), drawInfo.renderUiOnly != 0);

    if (sky.preprocessStatic)
    {
        scene->ConsumeStaticSubmittedFlag();
    }

    {
        CpuProfileScope present(cpuProfiler, QR_CPU_PASS_PRESENT);
        const SwapchainPresentTimings presentTimings =
            swapchain->Present(queues, submission.semaphoreToSignal);
        if (cpuProfiler != nullptr)
        {
            cpuProfiler->Add(QR_CPU_PASS_PRESENT_FENCE_WAIT, presentTimings.fenceWaitMs);
        }
    }

    FinishFrameGenerationAfterPresent();
    WaitForFrameGenerationSlotIfNeeded(frameIndex, cpuProfiler);
    frameId++;
    return true;
}

bool VulkanDevice::TryAcquireFrameForSubmission(FrameSubmissionSynchronization &submission,
                                                CpuFrameProfiler *cpuProfiler)
{
    try
    {
        AcquireFrame();
        CompleteAcquireForPresent();
    }
    catch (const QrException &ex)
    {
        (void)ex;
        return false;
    }

    submission.semaphoreWaitStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    submission.semaphoreToWait =
        currentFrameState.GetSemaphoreForWaitAndRemove(&submission.semaphoreWaitStage);
    submission.semaphoreToSignal =
        swapchain->GetRenderFinishedSemaphore(swapchain->GetCurrentImageIndex());

    if (submission.semaphoreToWait == VK_NULL_HANDLE ||
        submission.semaphoreToSignal == VK_NULL_HANDLE)
    {
        if (submission.semaphoreToWait != VK_NULL_HANDLE)
        {
            currentFrameState.SetSemaphore(submission.semaphoreToWait, submission.semaphoreWaitStage);
            submission.semaphoreToWait = VK_NULL_HANDLE;
        }
        submission.semaphoreToSignal = VK_NULL_HANDLE;
        return false;
    }

    if (cpuProfiler != nullptr)
    {
        cpuProfiler->Add(QR_CPU_PASS_FRAME_FENCE_WAIT, pendingBeginFrameCpuTimings.frameFenceWaitMs);
        cpuProfiler->Add(QR_CPU_PASS_PRESENT_WAIT, pendingBeginFrameCpuTimings.presentWaitMs);
        cpuProfiler->Add(QR_CPU_PASS_IMAGE_ACQUIRE, pendingBeginFrameCpuTimings.imageAcquireMs);
        cpuProfiler->Add(QR_CPU_PASS_BEGIN_OTHER, pendingBeginFrameCpuTimings.beginOtherMs);
    }
    return true;
}

void VulkanDevice::InvokeGpuFrameCallback(QrayGpuFramePhase phase,
                                          nvrhi::ICommandList *pCommandList,
                                          nvrhi::ITexture *pOutputColor,
                                          nvrhi::ITexture *pBackBuffer,
                                          uint32_t frameIdx)
{
    if (inGpuFrameCallback)
    {
        Print("GPU frame callback re-entry is not allowed\n");
        return;
    }

    QrayGpuFrameCallbackInfo info = {};
    info.header = { sizeof(QrayGpuFrameCallbackInfo), kGpuContextContractVersion };
    info.phase = phase;
    info.frameIndex = frameIdx;
    info.pCommandList = pCommandList;
    info.pOutputColor = pOutputColor;
    info.pBackBuffer = pBackBuffer;

    inGpuFrameCallback = true;
    try
    {
        gpuFrameHooks.pfnCallback(&info, gpuFrameHooks.pUserData);
    }
    catch (...)
    {
        Print("GPU frame callback threw an exception; the frame continues after the recorded host commands\n");
    }
    inGpuFrameCallback = false;
}

void VulkanDevice::EndFrame(VkCommandBuffer cmd)
{
    try
    {
        AcquireFrame();
        CompleteAcquireForPresent();
    }
    catch (const QrException &ex)
    {
        (void)ex;
    }

    CpuFrameProfiler *cpuProfiler = cpuFrameProfiler.IsEnabled() ? &cpuFrameProfiler : nullptr;
    uint32_t frameIndex = currentFrameState.GetFrameIndex();
    VkPipelineStageFlags semaphoreWaitStage = VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT;
    VkSemaphore semaphoreToWait = currentFrameState.GetSemaphoreForWaitAndRemove(&semaphoreWaitStage);

    const VkSemaphore renderFinishedSemaphore =
        swapchain->GetRenderFinishedSemaphore(swapchain->GetCurrentImageIndex());

    const bool hasPresentTarget =
        semaphoreToWait != VK_NULL_HANDLE && renderFinishedSemaphore != VK_NULL_HANDLE;
    if (!hasPresentTarget)
    {
        if (cmd == VK_NULL_HANDLE)
        {
            return;
        }

        std::lock_guard<std::mutex> materialLock(materialUploadMutex);
        CpuProfileScope submit(cpuProfiler, QR_CPU_PASS_LEGACY_SUBMIT);
        cmdManager->Submit(
            cmd,
            VK_NULL_HANDLE,
            0,
            VK_NULL_HANDLE,
            frameFences[frameIndex]);
        frameFenceSubmitted[frameIndex] = true;
        return;
    }

    {
        std::lock_guard<std::mutex> materialLock(materialUploadMutex);
        if (cmd == VK_NULL_HANDLE)
        {
            cmd = cmdManager->StartGraphicsCmd();
        }

        CpuProfileScope submit(cpuProfiler, QR_CPU_PASS_LEGACY_SUBMIT);
        cmdManager->Submit(
            cmd,
            semaphoreToWait,
            semaphoreWaitStage,
            renderFinishedSemaphore,
            frameFences[frameIndex]);
        frameFenceSubmitted[frameIndex] = true;
    }

    {
        CpuProfileScope present(cpuProfiler, QR_CPU_PASS_PRESENT);
        const SwapchainPresentTimings presentTimings = swapchain->Present(queues, renderFinishedSemaphore);
        if (cpuProfiler != nullptr)
        {
            cpuProfiler->Add(QR_CPU_PASS_PRESENT_FENCE_WAIT, presentTimings.fenceWaitMs);
        }
    }

    frameId++;
}

#pragma region qray interface implementation

void VulkanDevice::StartFrame(const QrStartFrameInfo *startInfo)
{
    statsApiCallsGeometry.store(0, std::memory_order_relaxed);
    statsApiCallsRasterized.store(0, std::memory_order_relaxed);
    statsApiCallsLights.store(0, std::memory_order_relaxed);

    if (currentFrameState.WasFrameStarted())
    {
        throw QrException(QR_FRAME_WASNT_ENDED);
    }

    if (startInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    frameAcquireGate.Reset();
    {
        std::lock_guard<std::mutex> distortionLock(distortionUploadMutex);
        frameDistortions.clear();
    }
    (void)BeginFrame(*startInfo);
}

void VulkanDevice::UpdateFrameStatsAndResolution(const QrDrawFrameInfo &drawInfo, uint32_t frameIndex)
{
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->ResetDynamicFrameCounters();
    }

    previousFrameTime = currentFrameTime;
    currentFrameTime = drawInfo.currentTime;

    const bool hasRayStats = rayStats != nullptr;
    uint32_t rays = 0;
    uint32_t raysPerCategory[RAY_STATS_CATEGORY_COUNT] = {};
    if (hasRayStats)
    {
        rays = rayStats->GetRays(frameIndex);
        rayStats->GetRaysPerCategory(frameIndex, raysPerCategory);
        rayStats->GetChunkVisMask(frameIndex, lastGpuChunkVisMask);
        hasValidGpuChunkFeedback = (frameId >= MAX_FRAMES_IN_FLIGHT);
        lastReflRefrTraced = raysPerCategory[RAY_STATS_CATEGORY_REFLECTION_REFRACTION] != 0;
        rayStats->Reset(frameIndex);
    }
    else
    {
        std::fill_n(lastGpuChunkVisMask, RAY_STATS_CHUNK_VIS_WORDS, 0u);
        hasValidGpuChunkFeedback = false;
    }

    const uint64_t rasterUploadBytes = rasterizedDataCollector->GetUploadedBytes();
    const uint32_t rasterUploadDroppedBatches = rasterizedDataCollector->GetDroppedUploadBatches();

    const double dt = std::max(currentFrameTime - previousFrameTime, 0.0001);
    const float fps = static_cast<float>(1.0 / dt);

    {
        std::lock_guard<std::mutex> statsLock(frameStatsMutex);
        statsCpuTimingValid = false;
        statsRenderedUiOnly = drawInfo.renderUiOnly != 0;
        statsGpuTimingValid = false;
        statsGpuFrameMs = 0.0f;
        std::fill_n(statsGpuPassMs, QR_GPU_PASS_COUNT, 0.0f);
        statsCpuPassMs.fill(0.0f);
        if (hasRayStats)
        {
            statsRays = rays;
            std::copy_n(raysPerCategory, RAY_STATS_CATEGORY_COUNT, statsRaysPerCategory);
        }
        statsRasterUploadBytes = rasterUploadBytes;
        statsRasterUploadDroppedBatches = rasterUploadDroppedBatches;
        statsSmoothedFps = statsSmoothedFps <= 0.0f ? fps : statsSmoothedFps * 0.92f + fps * 0.08f;
        statsFpsX10 = static_cast<uint32_t>(std::clamp(statsSmoothedFps * 10.0f, 0.0f, 99999.0f));
    }

    renderResolution.Setup(drawInfo.pRenderResolutionParams,
                           swapchain->GetWidth(), swapchain->GetHeight(), nvDlss);

    if (!lastUpscaleTechnique.has_value() ||
        *lastUpscaleTechnique != renderResolution.GetUpscaleTechnique())
    {
        lastUpscaleTechnique = renderResolution.GetUpscaleTechnique();
        amdFsr->SetUpscaleVersion(*lastUpscaleTechnique);
    }
}

void VulkanDevice::RecordHostWorldUp(const QrFloat3D &worldUp)
{
    if (!Utils::IsAlmostZero(worldUp))
    {
        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        std::copy_n(worldUp.data, 3, lastHostWorldUp);
        hasHostWorldUp = true;
    }
}

void VulkanDevice::DrawFrame(const QrDrawFrameInfo *drawInfo)
{
    if (!currentFrameState.WasFrameStarted())
    {
        throw QrException(QR_FRAME_WASNT_STARTED);
    }

    if (drawInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    RecordHostWorldUp(drawInfo->worldUpVector);

    SpatialFrameDrawStorage storage;

    if (!spatialFrame.IsIdentity())
    {
        ConvertDrawFrame(spatialFrame, *drawInfo, storage);
        drawInfo = &storage.info;
    }

    cpuFrameProfiler.Reset(drawInfo->enableCpuProfiling != 0);
    CpuFrameProfiler *cpuProfiler = cpuFrameProfiler.IsEnabled() ? &cpuFrameProfiler : nullptr;
    CpuProfileScope prepare(cpuProfiler, QR_CPU_PASS_PREPARE);

    VkCommandBuffer cmd = currentFrameState.GetCmdBuffer();
    const uint32_t frameIndex = currentFrameState.GetFrameIndex();

    UpdateFrameStatsAndResolution(*drawInfo, frameIndex);
    UpdateSubdCameraAndPrune(drawInfo->view);
    prepare.Finish();
    RunDrawFrameHotReload(frameIndex, cpuProfiler);

    const bool canRender = renderResolution.Width() > 0 && renderResolution.Height() > 0;
    const bool rhiActive = nvrhiFrameSkeleton != nullptr && !nvrhiFrameSkeleton->IsUnavailable() &&
                           rhiFrameContext != nullptr && rhiFrameContext->IsCreated();

    if (canRender)
    {
        PrepareDrawFrameRenderInputs(*drawInfo, frameIndex, cpuProfiler, cmd, rhiActive);

        if (RenderThroughRhi(*drawInfo))
        {
            RecordDrawFrameGpuStats();
            FinishFrameAndEndState(frameIndex);
            RecordDrawFrameCpuStats();
            return;
        }

        if (!warnedSkeletonRefusedFrame)
        {
            warnedSkeletonRefusedFrame = true;
            Print("Warning: RHI: the frame skeleton refused the frame, the acquired image is presented as-is");
        }
    }

    if (!(rhiActive && !currentFrameState.HasSemaphoreToWait() && cmd == VK_NULL_HANDLE))
    {
        EndFrame(cmd);
    }
    FinishFrameAndEndState(frameIndex);
    RecordDrawFrameCpuStats();
}

void VulkanDevice::PrepareDrawFrameRenderInputs(const QrDrawFrameInfo &drawInfo,
                                                uint32_t frameIndex,
                                                CpuFrameProfiler *cpuProfiler,
                                                VkCommandBuffer cmd,
                                                bool rhiActive)
{
    PrepareFramebuffersForResolution(renderResolution, framebuffers.get(),
                                     nvrhiFrameSkeleton.get());

    {
        CpuProfileScope fillUniform(cpuProfiler, QR_CPU_PASS_PREPARE);
        FillUniform(uniform->GetData(), drawInfo);
        const ShGlobalUniform *gu = uniform->GetData();
        float viewProj[16] = {};
        Matrix::Multiply(viewProj, gu->view, gu->projection);
        if (rhiAccelStructs != nullptr)
        {
            rhiAccelStructs->UpdateFrameChunkVisibility(
                frameIndex, gu->cameraPosition, viewProj, lastGpuChunkVisMask, hasValidGpuChunkFeedback, gu->frameId);
        }
        if (decalManager != nullptr)
        {
            decalManager->FinalizeForFrame(frameIndex, viewProj);
        }
        PrepareLightGridForFrame(drawInfo, frameIndex);
    }

    {
        std::lock_guard<std::mutex> materialLock(materialUploadMutex);
        CpuProfileScope descriptors(cpuProfiler, QR_CPU_PASS_DESCRIPTORS);
        const bool samplersUpdated = UpdateWorldSamplers(frameIndex, drawInfo.pTexturesParams);
        textureManager->SubmitDescriptors(frameIndex, drawInfo.pTexturesParams, samplersUpdated);
    }

    if (!rhiActive && !drawInfo.renderUiOnly && cmd != VK_NULL_HANDLE)
    {
        CpuProfileScope staging(cpuProfiler, QR_CPU_PASS_STAGING);
        rasterizedDataCollector->CopyFromStaging(cmd, frameIndex);
    }
}

void VulkanDevice::RunDrawFrameHotReload(uint32_t frameIndex, CpuFrameProfiler *cpuProfiler)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    {
        CpuProfileScope hotReload(cpuProfiler, QR_CPU_PASS_HOT_RELOAD);
        textureManager->CheckForHotReload(
            [this]() { return currentFrameState.GetCmdBufferForMaterials(cmdManager); },
            frameIndex);
    }
    FlushPendingPreFrameCmdLocked(frameIndex);
    SubmitInFrameMaterialCmdLocked(frameIndex);
}

void VulkanDevice::RecordDrawFrameCpuStats()
{
    std::lock_guard<std::mutex> statsLock(frameStatsMutex);
    statsCpuTimingValid = cpuFrameProfiler.IsEnabled();
    if (statsCpuTimingValid)
    {
        statsCpuPassMs = cpuFrameProfiler.GetMilliseconds();
    }
    else
    {
        statsCpuPassMs.fill(0.0f);
    }
}

void VulkanDevice::RecordDrawFrameGpuStats()
{
    if (nvrhiFrameSkeleton == nullptr)
    {
        return;
    }

    float frameMs = 0.0f;
    float passMs[QR_GPU_PASS_COUNT] = {};
    const bool gpuValid = nvrhiFrameSkeleton->GetGpuTimings(&frameMs, passMs);

    std::lock_guard<std::mutex> statsLock(frameStatsMutex);
    statsGpuTimingValid = gpuValid;
    statsGpuFrameMs = frameMs;
    std::copy_n(passMs, QR_GPU_PASS_COUNT, statsGpuPassMs);
}

bool VulkanDevice::UpdateWorldSamplers(uint32_t frameIndex, const QrDrawFrameTexturesParams *pTexturesParams)
{
    const QrSamplerMipmapMode mipmapMode = pTexturesParams != nullptr
        ? pTexturesParams->samplerMipmapMode
        : QR_SAMPLER_MIPMAP_MODE_LINEAR;
    const uint32_t anisotropy = pTexturesParams != nullptr
        ? ResolveSamplerAnisotropy(pTexturesParams->samplerAnisotropy, kMaxWorldAnisotropy)
        : kDefaultWorldAnisotropy;
    return worldSamplerManager->TryUpdateSamplerState(
        frameIndex, renderResolution.GetMipLodBias(), anisotropy, mipmapMode);
}

bool VulkanDevice::IsSuspended() const
{
    if (!swapchain)
    {
        return false;
    }

    return !swapchain->IsExtentOptimal();
}

bool VulkanDevice::IsSurfaceUnavailable() const
{
    if (!swapchain)
    {
        return false;
    }

    return !swapchain->HasValidExtent();
}

bool VulkanDevice::IsFrameGenerationAvailable(QrFrameGenerationMode mode) const
{
    return amdFrameGeneration != nullptr && amdFrameGeneration->IsAvailable(mode);
}

QrResult VulkanDevice::SetFrameGeneration(const QrFrameGenerationInfo *pInfo)
{
    if (pInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    if (amdFrameGeneration == nullptr)
    {
        return QR_FEATURE_UNAVAILABLE;
    }
    if (pInfo->mode != QR_FRAME_GENERATION_MODE_OFF && !amdFrameGeneration->IsAvailable(pInfo->mode))
    {
        return QR_FEATURE_UNAVAILABLE;
    }
    amdFrameGeneration->SetRequestedConfig(*pInfo);
    if (swapchain != nullptr)
    {
        swapchain->SetFrameGeneration(amdFrameGeneration);
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::GetFrameGenerationStatus(QrFrameGenerationStatus *pStatus) const
{
    if (pStatus == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    *pStatus = {};
    if (amdFrameGeneration != nullptr)
    {
        const QrFrameGenerationInfo &cfg = amdFrameGeneration->GetRequestedConfig();
        pStatus->mode      = cfg.mode;
        pStatus->available =
            (amdFrameGeneration->IsAvailable(QR_FRAME_GENERATION_MODE_FSR4) ||
             amdFrameGeneration->IsAvailable(QR_FRAME_GENERATION_MODE_FSR3))
                ? QR_TRUE
                : QR_FALSE;
        pStatus->active    = amdFrameGeneration->IsActive() ? QR_TRUE : QR_FALSE;
        pStatus->pFrameGenerationProvider = amdFrameGeneration->GetActiveFgProviderName().c_str();
        pStatus->pSwapchainProvider       = amdFrameGeneration->GetActiveSwapchainProviderName().c_str();
    }
    else
    {
        pStatus->pFrameGenerationProvider = "";
        pStatus->pSwapchainProvider       = "";
    }
    pStatus->pUpscaleProvider = amdFsr != nullptr ? amdFsr->GetActiveProviderName().c_str() : "";
    uint32_t fpsX10 = 0;
    if (swapchain != nullptr && swapchain->GetPresentFpsX10(&fpsX10))
    {
        pStatus->presentedFpsX10 = fpsX10;
    }
    return QR_SUCCESS;
}

bool VulkanDevice::IsRenderUpscaleTechniqueAvailable(QrRenderUpscaleTechnique technique) const
{
    switch (technique)
    {
        case QR_RENDER_UPSCALE_TECHNIQUE_NEAREST:
        case QR_RENDER_UPSCALE_TECHNIQUE_LINEAR:
            return true;
        case QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3:
        case QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4:
            return amdFsr != nullptr && amdFsr->IsUpscaleVersionAvailable(technique);
        case QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS:
            return nvDlss->IsDlssAvailable();
        default:
            throw QrException(QR_WRONG_ARGUMENT, "Incorrect technique was passed to qrIsRenderUpscaleTechniqueAvailable");
    }
}

void VulkanDevice::Print(const char *pMessage) const
{
    userPrint->Print(pMessage);
}

void VulkanDevice::GetFrameStats(uint32_t *pRays, uint32_t *pFpsX10) const
{
    uint32_t fpsX10 = 0;
    uint32_t rays = 0;
    {
        std::lock_guard<std::mutex> statsLock(frameStatsMutex);
        fpsX10 = statsFpsX10;
        rays = statsRays;
    }

    uint32_t presentFpsX10 = 0;
    if (swapchain && swapchain->GetPresentFpsX10(&presentFpsX10))
    {
        fpsX10 = presentFpsX10;
    }

    if (pRays != nullptr)
    {
        *pRays = rays;
    }
    if (pFpsX10 != nullptr)
    {
        *pFpsX10 = fpsX10;
    }
}

void VulkanDevice::GetFrameStatsEx(QrFrameStats *pStats) const
{
    static_assert(RAY_STATS_CATEGORY_COUNT == QR_RAY_STATS_CATEGORY_COUNT + 1, "Ray stats category count mismatch");

    if (pStats == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    memset(pStats, 0, sizeof(QrFrameStats));

    {
        std::lock_guard<std::mutex> statsLock(frameStatsMutex);
        pStats->raysTotal = statsRays;
        for (uint32_t i = 0; i < QR_RAY_STATS_CATEGORY_COUNT; i++)
        {
            pStats->raysPerCategory[i] = statsRaysPerCategory[i];
        }
        pStats->raysParticle = statsRaysPerCategory[RAY_STATS_CATEGORY_PARTICLE];
        pStats->fpsX10 = statsFpsX10;

        pStats->gpuTimingValid = statsGpuTimingValid ? 1 : 0;
        pStats->gpuFrameMs = statsGpuFrameMs;
        for (uint32_t i = 0; i < QR_GPU_PASS_COUNT; i++)
        {
            pStats->gpuPassMs[i] = statsGpuPassMs[i];
        }

        pStats->cpuTimingValid = statsCpuTimingValid ? 1 : 0;
        pStats->renderedUiOnly = statsRenderedUiOnly ? 1 : 0;
        std::copy_n(statsCpuPassMs.data(), QR_CPU_PASS_COUNT, pStats->cpuPassMs);

        pStats->rasterUploadBytes = statsRasterUploadBytes;
        pStats->rasterUploadDroppedBatches = statsRasterUploadDroppedBatches;
    }

    uint32_t presentFpsX10 = 0;
    if (swapchain && swapchain->GetPresentFpsX10(&presentFpsX10))
    {
        pStats->fpsX10 = presentFpsX10;
    }

    pStats->apiCallsGeometry = statsApiCallsGeometry.load(std::memory_order_relaxed);
    pStats->apiCallsRasterized = statsApiCallsRasterized.load(std::memory_order_relaxed);
    pStats->apiCallsLights = statsApiCallsLights.load(std::memory_order_relaxed);

    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->GetDynamicFrameCounters(&pStats->dynamicBlasBuilds, &pStats->dynamicBlasRecreations,
                                                 &pStats->dynamicBlasCreateMs);
        rhiAccelStructs->GetStaticFrameCounters(&pStats->staticWorldRebuilds, &pStats->staticMovableRebuilds,
                                                &pStats->staticMovableRefits, &pStats->instancedMeshCount,
                                                &pStats->instancedInstanceCount, &pStats->tlasRecreations);

        uint32_t filterCount = 0;
        const rhi::RhiAccelStructs::DynamicFilterCounters *filters =
            rhiAccelStructs->GetDynamicFilterCounters(&filterCount);

        if (filterCount > QR_DYNAMIC_BLAS_FILTER_MAX)
        {
            filterCount = QR_DYNAMIC_BLAS_FILTER_MAX;
        }

        pStats->dynamicFilterCount = filterCount;
        for (uint32_t i = 0; i < filterCount; i++)
        {
            pStats->dynamicFilters[i].filter = filters[i].filter;
            pStats->dynamicFilters[i].builds = filters[i].builds;
            pStats->dynamicFilters[i].recreates = filters[i].recreates;
            pStats->dynamicFilters[i].positionalFails = filters[i].positionalFails;
            pStats->dynamicFilters[i].sortedPassPositionalFails = filters[i].sortedPassPositionalFails;
            pStats->dynamicFilters[i].sortedFails = filters[i].sortedFails;
            pStats->dynamicFilters[i].sortedCountFails = filters[i].sortedCountFails;
            pStats->dynamicFilters[i].sortedShapeFails = filters[i].sortedShapeFails;
            pStats->dynamicFilters[i].geometryCount = filters[i].geometryCount;
            pStats->dynamicFilters[i].envelopeCount = filters[i].envelopeCount;
            pStats->dynamicFilters[i].envelopePrimitives = filters[i].envelopePrimitives;
            pStats->dynamicFilters[i].listPrimitives = filters[i].listPrimitives;
            pStats->dynamicFilters[i].failDeltaSum = filters[i].failDeltaSum;
            pStats->dynamicFilters[i].failDeltaMin = filters[i].failDeltaMin;
            pStats->dynamicFilters[i].failDeltaMax = filters[i].failDeltaMax;
        }
    }
}

void VulkanDevice::GetAdapterInfo(QrAdapterInfo *pInfo) const
{
    if (pInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    memset(pInfo, 0, sizeof(QrAdapterInfo));

    if (physDevice == nullptr)
    {
        return;
    }

    const VkPhysicalDeviceProperties &properties = physDevice->GetProperties();
    const VkPhysicalDeviceDriverProperties &driverProperties = physDevice->GetDriverProperties();

    std::snprintf(pInfo->name, sizeof(pInfo->name), "%s", properties.deviceName);
    std::snprintf(pInfo->driverName, sizeof(pInfo->driverName), "%s", driverProperties.driverName);
    std::snprintf(pInfo->driverInfo, sizeof(pInfo->driverInfo), "%s", driverProperties.driverInfo);
    pInfo->vendorId = properties.vendorID;
    pInfo->deviceId = properties.deviceID;
    pInfo->driverVersion = properties.driverVersion;
    pInfo->apiVersion = properties.apiVersion;
}

QrResult VulkanDevice::GetGpuContext(QrayGpuContext *pContext) const
{
    if (pContext == nullptr ||
        pContext->header.size < sizeof(QrayGpuContext) ||
        (pContext->header.version >> 16) != kGpuContextContractMajor)
        return QR_WRONG_ARGUMENT;

    if (nvrhi == nullptr || physDevice == nullptr || queues == nullptr)
        return QR_FEATURE_UNAVAILABLE;

    nvrhi::IDevice *pDevice = nvrhi->GetDevice();
    if (pDevice == nullptr)
        return QR_FEATURE_UNAVAILABLE;

    pContext->pDevice = pDevice;
    pContext->pVulkanDevice = dynamic_cast<nvrhi::vulkan::IDevice *>(pDevice);

    QrayGpuCapabilities &capabilities = pContext->capabilities;
    capabilities.header = { sizeof(QrayGpuCapabilities), kGpuContextContractVersion };
    capabilities.flags = QRAY_GPU_CAP_SHARED_NVRHI_DEVICE | QRAY_GPU_CAP_NATIVE_VULKAN;
    if (timelineSemaphoreEnabled)
        capabilities.flags |= QRAY_GPU_CAP_TIMELINE_SEMAPHORE;
    if (queues->GetGraphicsQueueCount() > 1 ||
        queues->GetComputeQueueCount() > 1 ||
        queues->GetTransferQueueCount() > 1)
        capabilities.flags |= QRAY_GPU_CAP_ADDITIONAL_QUEUES;
    capabilities.framesInFlight = MAX_FRAMES_IN_FLIGHT;
    capabilities.vulkanApiVersion = physDevice->GetProperties().apiVersion;
    capabilities.graphicsApi = pDevice->getGraphicsAPI();
    capabilities.graphicsQueueCount = queues->GetGraphicsQueueCount();
    capabilities.computeQueueCount = queues->GetComputeQueueCount();
    capabilities.transferQueueCount = queues->GetTransferQueueCount();

    QrayNativeVulkanInfo &native = pContext->nativeVulkan;
    native.header = { sizeof(QrayNativeVulkanInfo), kGpuContextContractVersion };
    native.instance = instance;
    native.physicalDevice = physDevice->Get();
    native.device = device;
    native.surface = surface;
    native.graphicsQueue = queues->GetGraphics();
    native.graphicsQueueFamily = queues->GetIndexGraphics();
    native.graphicsQueueIndex = 0;
    native.graphicsQueueCount = queues->GetGraphicsQueueCount();
    native.computeQueue = queues->GetCompute();
    native.computeQueueFamily = queues->GetIndexCompute();
    native.computeQueueIndex = 0;
    native.computeQueueCount = queues->GetComputeQueueCount();
    native.transferQueue = queues->GetTransfer();
    native.transferQueueFamily = queues->GetIndexTransfer();
    native.transferQueueIndex = 0;
    native.transferQueueCount = queues->GetTransferQueueCount();
    native.properties = physDevice->GetProperties();
    native.memoryProperties = physDevice->GetMemoryProperties();
    return QR_SUCCESS;
}

QrResult VulkanDevice::SetGpuFrameHooks(const QrayGpuFrameHooks *pHooks)
{
    if (pHooks == nullptr)
    {
        gpuFrameHooks = {};
        return QR_SUCCESS;
    }

    if (pHooks->header.size < sizeof(QrayGpuFrameHooks) ||
        (pHooks->header.version >> 16) != kGpuContextContractMajor ||
        pHooks->reserved != 0)
        return QR_WRONG_ARGUMENT;

    gpuFrameHooks = *pHooks;
    return QR_SUCCESS;
}

static bool FillFramebufferImageInfo(const Framebuffers *pFramebuffers,
                                     FramebufferImageIndex imageIndex,
                                     uint32_t frameIndex,
                                     uint32_t width,
                                     uint32_t height,
                                     gpu::DepthNdcImageInfo &outInfo)
{
    outInfo = {};

    if (pFramebuffers == nullptr || frameIndex >= MAX_FRAMES_IN_FLIGHT)
    {
        return false;
    }

    const std::tuple<VkImage, VkImageView, VkFormat> handles =
        pFramebuffers->GetImageHandles(imageIndex, frameIndex);
    outInfo.image = std::get<0>(handles);
    outInfo.view = std::get<1>(handles);
    outInfo.format = std::get<2>(handles);
    outInfo.width = width;
    outInfo.height = height;
    return outInfo.image != VK_NULL_HANDLE && outInfo.view != VK_NULL_HANDLE &&
           outInfo.format != VK_FORMAT_UNDEFINED && outInfo.width > 0 && outInfo.height > 0;
}

bool VulkanDevice::GetDepthNdcImageHandles(uint32_t frameIndex,
                                           gpu::DepthNdcImageInfo &outInfo) const
{
    return FillFramebufferImageInfo(framebuffers.get(),
                                    FB_IMAGE_INDEX_DEPTH_NDC,
                                    frameIndex,
                                    renderResolution.Width(),
                                    renderResolution.Height(),
                                    outInfo);
}

bool VulkanDevice::GetMotionImageHandles(uint32_t frameIndex,
                                         gpu::DepthNdcImageInfo &outMotion,
                                         gpu::DepthNdcImageInfo &outMotionDlss) const
{
    const bool okMotion = FillFramebufferImageInfo(framebuffers.get(),
                                                   FB_IMAGE_INDEX_MOTION,
                                                   frameIndex,
                                                   renderResolution.Width(),
                                                   renderResolution.Height(),
                                                   outMotion);
    const bool okMotionDlss = FillFramebufferImageInfo(framebuffers.get(),
                                                       FB_IMAGE_INDEX_MOTION_DLSS,
                                                       frameIndex,
                                                       renderResolution.Width(),
                                                       renderResolution.Height(),
                                                       outMotionDlss);
    if (!okMotion || !okMotionDlss)
    {
        outMotion = {};
        outMotionDlss = {};
        return false;
    }
    return true;
}

static uint64_t UploadNowNs()
{
    return static_cast<uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now().time_since_epoch())
            .count());
}

static void UploadAtomicMax(std::atomic<uint64_t> &value, uint64_t candidate)
{
    uint64_t current = value.load(std::memory_order_relaxed);

    while (candidate > current && !value.compare_exchange_weak(current, candidate, std::memory_order_relaxed))
    {
    }
}

static thread_local uint32_t g_uploadLane = QR_UPLOAD_LANE_UNATTRIBUTED;
static thread_local uint32_t g_uploadLaneStack[8];
static thread_local uint32_t g_uploadLaneDepth = 0;

VulkanDevice::UploadLockScope::UploadLockScope(VulkanDevice &device_, std::mutex &mutex_, uint32_t lane_)
    : device(device_)
    , lane(lane_)
    , enabled(device_.uploadLockTracing.load(std::memory_order_relaxed) && lane_ < QR_UPLOAD_LANE_COUNT)
    , waitNs(enabled ? UploadNowNs() : 0)
    , lock(mutex_)
    , holdStartNs(enabled ? UploadNowNs() : 0)
{
    if (enabled)
    {
        waitNs = holdStartNs - waitNs;
    }
}

VulkanDevice::UploadLockScope::~UploadLockScope()
{
    if (enabled)
    {
        const uint64_t holdNs = UploadNowNs() - holdStartNs;

        device.uploadLockWaitSumNs[lane].fetch_add(waitNs, std::memory_order_relaxed);
        UploadAtomicMax(device.uploadLockWaitMaxNs[lane], waitNs);
        device.uploadLockHoldSumNs[lane].fetch_add(holdNs, std::memory_order_relaxed);
        UploadAtomicMax(device.uploadLockHoldMaxNs[lane], holdNs);
        device.uploadLockCalls[lane].fetch_add(1, std::memory_order_relaxed);
    }
}

void VulkanDevice::UploadLanePush(uint32_t lane)
{
    if (g_uploadLaneDepth < 8)
        g_uploadLaneStack[g_uploadLaneDepth++] = g_uploadLane;

    g_uploadLane = lane;
}

void VulkanDevice::UploadLanePop()
{
    if (g_uploadLaneDepth > 0)
        g_uploadLane = g_uploadLaneStack[--g_uploadLaneDepth];
}

void VulkanDevice::SetUploadLockTracing(bool enable)
{
    uploadLockTracing.store(enable, std::memory_order_relaxed);
}

void VulkanDevice::SetDynamicShapeSortedReuse(bool enable)
{
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->SetSortedShapeReuse(enable);
    }
}

void VulkanDevice::SetDynamicShapeHeadroom(uint32_t percent)
{
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->SetDynamicHeadroom(percent);
    }
}

void VulkanDevice::SetDynamicShapeRefit(bool enable)
{
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->SetShapeRefit(enable);
    }
}

void VulkanDevice::SetMovableBlasRefit(bool enable)
{
    if (rhiAccelStructs != nullptr)
    {
        rhiAccelStructs->SetStaticMovableRefit(enable);
    }
}

void VulkanDevice::ResetInstancedMeshes()
{
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    if (scene != nullptr)
    {
        scene->ResetInstancedMeshes();
    }
}

namespace
{
bool IsSubdEligiblePassThrough(QrGeometryPassThroughType pt) noexcept
{
    return pt == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE ||
           pt == QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED ||
           pt == QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR ||
           pt == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
}

bool IsExplicitSubdRequested(const QrGeometryUploadInfo &info, const QrSubdivisionParams &params) noexcept
{
    if (params.enabled == QR_FALSE || params.maxLevel == 0u)
    {
        return false;
    }
    if ((info.flags & QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT) == 0u ||
        (info.flags & QR_GEOMETRY_UPLOAD_NO_SUBDIVIDE_BIT) != 0u ||
        (info.flags & QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT) != 0u)
    {
        return false;
    }
    return IsSubdEligiblePassThrough(info.passThroughType);
}

uint64_t ComputeInstancedSubdMeshKey(const QrGeometryUploadInfo &info,
                                     const QrSubdivisionParams &params) noexcept
{
    uint32_t scheme = static_cast<uint32_t>(params.scheme);
    if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT) != 0u)
    {
        scheme = QR_SUBDIVISION_SCHEME_CATMULL_CLARK;
    }
    else if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT) != 0u)
    {
        scheme = QR_SUBDIVISION_SCHEME_LOOP;
    }

    uint32_t reqLevel = params.maxLevel;
    if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT) != 0u)
    {
        reqLevel = std::min(reqLevel, 1u);
    }
    else if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT) != 0u)
    {
        reqLevel = std::min(reqLevel, 2u);
    }

    const uint32_t creaseQ10 = ResolveSubdEffectiveCreaseQ10(info.subdCreaseAngleDeg, params.creaseAngleDeg);
    const float effPhong = (info.flags & QR_GEOMETRY_UPLOAD_SUBD_CUSTOM_PHONG_BIT) != 0u
                               ? std::clamp(info.subdPhongStrength, 0.0f, 1.0f)
                               : std::clamp(params.phongStrength, 0.0f, 1.0f);
    const uint32_t phongQ1000 = static_cast<uint32_t>(std::lround(effPhong * 1000.0f));
    const uint32_t bakedNormals =
        ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT) != 0u ||
         (params.bakedNormalBasis != QR_FALSE))
            ? 1u
            : 0u;
    const uint32_t genNormals =
        ((info.flags & QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT) != 0u) ? 1u : 0u;

    uint64_t h = 14695981039346656037ull;
    auto mix = [&h](uint64_t v) noexcept {
        h ^= v;
        h *= 1099511628211ull;
    };
    mix(info.instancedMeshKey);
    mix(scheme);
    mix(reqLevel);
    mix(creaseQ10);
    mix(phongQ1000);
    mix(bakedNormals | (genNormals << 1u));
    return (h != 0ull) ? h : 1ull;
}

void TransformAabbForLod(const QrTransform &t,
                         const float localMin[3],
                         const float localMax[3],
                         float worldMin[3],
                         float worldMax[3]) noexcept
{
    for (int a = 0; a < 3; ++a)
    {
        worldMin[a] = t.matrix[a][3];
        worldMax[a] = t.matrix[a][3];
        for (int b = 0; b < 3; ++b)
        {
            const float x0 = t.matrix[a][b] * localMin[b];
            const float x1 = t.matrix[a][b] * localMax[b];
            worldMin[a] += std::min(x0, x1);
            worldMax[a] += std::max(x0, x1);
        }
    }
}

void PrepareSubdCoarseShVertices(const QrGeometryUploadInfo &info,
                                 std::vector<QrVertex> &coarseQrScratch,
                                 std::vector<ShVertex> &outShVerts)
{
    const QrVertex *srcPtr = info.pVertices;
    if ((info.flags & QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT) != 0u)
    {
        const bool inv = (info.flags & QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT) != 0u;
        GenerateCoarseSectorNormals(
            info.pVertices, info.vertexCount, info.pIndices, info.indexCount, inv, coarseQrScratch);
        srcPtr = coarseQrScratch.data();
    }

    outShVerts.resize(info.vertexCount);
    const bool transformUv = (info.flags & QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT) != 0u;
    for (uint32_t i = 0u; i < info.vertexCount; ++i)
    {
        ShVertex v = PackQrVertexToShVertex(srcPtr[i]);
        if (transformUv)
        {
            ApplyShVertexTexCoordTransform(v, info.texCoordScale, info.texCoordOffset);
        }
        outShVerts[i] = v;
    }
}

Scene::DynamicUploadBounds BuildSubdDynamicBounds(const QrGeometryUploadInfo &info,
                                                  const QrGeometryUploadInfo &reserveInfo,
                                                  const DynamicGeometryBounds &srcBounds,
                                                  float pad)
{
    Scene::DynamicUploadBounds dynamicBounds = {};
    if (srcBounds.localInitialized)
    {
        const float paddedMin[3] = {
            srcBounds.rawMin[0] - pad,
            srcBounds.rawMin[1] - pad,
            srcBounds.rawMin[2] - pad,
        };
        const float paddedMax[3] = {
            srcBounds.rawMax[0] + pad,
            srcBounds.rawMax[1] + pad,
            srcBounds.rawMax[2] + pad,
        };
        TransformAabbForLod(info.transform, paddedMin, paddedMax,
                            dynamicBounds.localMin, dynamicBounds.localMax);
        dynamicBounds.localInit = true;

        const VertexCollectorFilterTypeFlags geomFlags = VertexCollectorFilterTypeFlags_GetForGeometry(reserveInfo);
        if (VertexCollector::ShouldTrackLocalBounds(geomFlags))
        {
            std::memcpy(dynamicBounds.localDirtyBounds.min, paddedMin, sizeof(paddedMin));
            std::memcpy(dynamicBounds.localDirtyBounds.max, paddedMax, sizeof(paddedMax));
            std::memcpy(dynamicBounds.localDirtyBounds.centroid, srcBounds.centroid,
                        sizeof(dynamicBounds.localDirtyBounds.centroid));
            dynamicBounds.localDirtyBounds.valid = true;
        }
    }
    return dynamicBounds;
}
} // namespace

QrSubdivisionParams VulkanDevice::GetSubdivisionParamsSnapshot() const
{
    std::lock_guard<std::mutex> lock(subdParamsMutex);
    return subdParams;
}

void VulkanDevice::SetSubdivisionParams(const QrSubdivisionParams *pParams)
{
    if (pParams == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    QrSubdivisionParams next = *pParams;
    next.enabled = (next.enabled != QR_FALSE) ? QR_TRUE : QR_FALSE;
    next.scheme = (next.scheme == QR_SUBDIVISION_SCHEME_CATMULL_CLARK)
                      ? QR_SUBDIVISION_SCHEME_CATMULL_CLARK
                      : QR_SUBDIVISION_SCHEME_LOOP;
    next.maxLevel = std::min(next.maxLevel, 2u);
    next.creaseAngleDeg = std::isfinite(next.creaseAngleDeg)
                              ? std::clamp(next.creaseAngleDeg, 0.0f, 180.0f)
                              : 45.0f;
    next.phongStrength = std::isfinite(next.phongStrength)
                             ? std::clamp(next.phongStrength, 0.0f, 1.0f)
                             : 0.25f;
    next.bakedNormalBasis = (next.bakedNormalBasis != QR_FALSE) ? QR_TRUE : QR_FALSE;
    next.lodLevel2Distance = std::isfinite(next.lodLevel2Distance) ? std::max(0.0f, next.lodLevel2Distance) : 0.0f;
    next.lodLevel1Distance = std::isfinite(next.lodLevel1Distance) ? std::max(0.0f, next.lodLevel1Distance) : 0.0f;

    bool resetInstanced = false;
    {
        std::lock_guard<std::mutex> lock(subdParamsMutex);
        resetInstanced = (next.enabled != subdParams.enabled) ||
                         (next.scheme != subdParams.scheme) ||
                         (next.maxLevel != subdParams.maxLevel) ||
                         (std::fabs(next.creaseAngleDeg - subdParams.creaseAngleDeg) > 1e-3f) ||
                         (std::fabs(next.phongStrength - subdParams.phongStrength) > 1e-3f) ||
                         (next.bakedNormalBasis != subdParams.bakedNormalBasis);
        subdParams = next;
    }
    if (resetInstanced)
    {
        ResetInstancedMeshes();
    }
}

void VulkanDevice::GetSubdivisionParams(QrSubdivisionParams *pParams) const
{
    if (pParams == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }
    *pParams = GetSubdivisionParamsSnapshot();
}

bool VulkanDevice::ResolveSubdUploadSettings(const QrGeometryUploadInfo &info,
                                             const float localMin[3],
                                             const float localMax[3],
                                             bool localInit,
                                             SubdBuildConfig &outBuildCfg,
                                             SubdEvalOptions &outEvalOpts)
{
    QrSubdivisionParams params;
    bool hasCam = false;
    float cam[3] = {};
    {
        std::lock_guard<std::mutex> lock(subdParamsMutex);
        params = subdParams;
        hasCam = hasPrevCameraPos;
        std::copy_n(prevCameraPos, 3, cam);
    }

    if (!IsExplicitSubdRequested(info, params))
    {
        return false;
    }

    outBuildCfg.scheme = params.scheme;
    if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT) != 0u)
    {
        outBuildCfg.scheme = QR_SUBDIVISION_SCHEME_CATMULL_CLARK;
    }
    else if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT) != 0u)
    {
        outBuildCfg.scheme = QR_SUBDIVISION_SCHEME_LOOP;
    }

    uint32_t reqLevel = params.maxLevel;
    if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT) != 0u)
    {
        reqLevel = std::min(reqLevel, 1u);
    }
    else if ((info.flags & QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT) != 0u)
    {
        reqLevel = std::min(reqLevel, 2u);
    }

    SubdLodRequest lodReq = {};
    lodReq.uniqueID = info.uniqueID;
    lodReq.requestedLevel = reqLevel;
    lodReq.isFirstPerson = (info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON ||
                            info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER);
    lodReq.hasCameraPos = hasCam && localInit && info.geomType == QR_GEOMETRY_TYPE_DYNAMIC;
    std::copy_n(cam, 3, lodReq.cameraPos);
    lodReq.lodLevel2Distance = params.lodLevel2Distance;
    lodReq.lodLevel1Distance = params.lodLevel1Distance;
    if (lodReq.hasCameraPos)
    {
        TransformAabbForLod(info.transform, localMin, localMax, lodReq.worldMin, lodReq.worldMax);
    }
    outBuildCfg.level = subdCache.ResolveLodLevel(lodReq);
    if (outBuildCfg.level == 0u)
    {
        return false;
    }

    const uint32_t creaseQ10 = ResolveSubdEffectiveCreaseQ10(info.subdCreaseAngleDeg, params.creaseAngleDeg);
    outBuildCfg.creaseAngleDeg = float(creaseQ10) * 0.1f;
    outBuildCfg.hasAuthoredNormals = (info.flags & QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT) == 0u;

    outEvalOpts.phongStrength = (info.flags & QR_GEOMETRY_UPLOAD_SUBD_CUSTOM_PHONG_BIT) != 0u
                                    ? std::clamp(info.subdPhongStrength, 0.0f, 1.0f)
                                    : params.phongStrength;
    outEvalOpts.bakedNormalBasis = (info.flags & QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT) != 0u ||
                                   (params.bakedNormalBasis != QR_FALSE);
    return true;
}

bool VulkanDevice::PrepareCpuSubdividedGeometry(const QrGeometryUploadInfo &info,
                                                QrGeometryUploadInfo &outInfo,
                                                std::vector<QrVertex> &outVertices,
                                                std::vector<uint32_t> &outIndices)
{
    bool localInit = false;
    float localMin[3] = {};
    float localMax[3] = {};
    AccumulateGeometryBounds(info, localInit, localMin, localMax);

    SubdBuildConfig buildCfg;
    SubdEvalOptions evalOpts;
    if (!ResolveSubdUploadSettings(info, localMin, localMax, localInit, buildCfg, evalOpts))
    {
        return false;
    }

    std::vector<QrVertex> coarseScratch;
    const QrVertex *coarsePtr = info.pVertices;
    if (!buildCfg.hasAuthoredNormals)
    {
        const bool inv = (info.flags & QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT) != 0u;
        GenerateCoarseSectorNormals(
            info.pVertices, info.vertexCount, info.pIndices, info.indexCount, inv, coarseScratch);
        coarsePtr = coarseScratch.data();
    }

    auto table = subdCache.GetOrBuildRaw(
        coarsePtr, info.vertexCount, info.pIndices, info.indexCount, info.subdTopologyKey, buildCfg, frameId);
    if (table == nullptr || table->isPassThrough)
    {
        return false;
    }

    EvaluateSubdivisionCpu(coarsePtr, info.vertexCount, *table, evalOpts, outVertices, nullptr);
    outIndices = table->indices;

    outInfo = info;
    outInfo.pVertices = outVertices.data();
    outInfo.vertexCount = static_cast<uint32_t>(outVertices.size());
    outInfo.pIndices = outIndices.data();
    outInfo.indexCount = static_cast<uint32_t>(outIndices.size());
    outInfo.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    if (evalOpts.bakedNormalBasis)
    {
        outInfo.flags |= QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;
    }
    else
    {
        outInfo.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
    }
    return true;
}

void VulkanDevice::UpdateSubdCameraAndPrune(const float view[16])
{
    float invView[16] = {};
    Matrix::Inverse(invView, view);
    {
        std::lock_guard<std::mutex> lock(subdParamsMutex);
        prevCameraPos[0] = invView[12];
        prevCameraPos[1] = invView[13];
        prevCameraPos[2] = invView[14];
        hasPrevCameraPos = true;
    }
    if ((frameId & 127u) == 0u)
    {
        subdCache.Prune(frameId);
    }
}

bool VulkanDevice::TryUploadDynamicSubdividedCpuFallback(const QrGeometryUploadInfo &info)
{
    QrGeometryUploadInfo cpuInfo = {};
    std::vector<QrVertex> cpuVerts;
    std::vector<uint32_t> cpuIndices;
    if (!PrepareCpuSubdividedGeometry(info, cpuInfo, cpuVerts, cpuIndices))
    {
        return false;
    }
    const DynamicGeometryBounds cpuBounds = ComputeDynamicGeometryBounds(cpuInfo);
    UploadDynamicGeometryPrepared(cpuInfo, cpuBounds, false);
    return true;
}

std::shared_ptr<const SubdStencilTable> VulkanDevice::SelectDynamicSubdTable(
    uint32_t frameIndex,
    const QrGeometryUploadInfo &info,
    const QrVertex *coarseQrPtr,
    SubdBuildConfig &buildCfg)
{
    const auto collector = scene->GetASManager()->GetDynamicCollector(frameIndex);
    const uint32_t usedVerts = collector != nullptr ? collector->GetCurrentVertexCount() : 0u;
    const uint32_t usedIndices = collector != nullptr ? collector->GetCurrentIndexCount() : 0u;
    for (uint32_t lvl = buildCfg.level; lvl >= 1u; --lvl)
    {
        buildCfg.level = lvl;
        auto candidate = subdCache.GetOrBuildRaw(
            coarseQrPtr, info.vertexCount, info.pIndices, info.indexCount, info.subdTopologyKey, buildCfg, frameId);
        if (candidate == nullptr || candidate->isPassThrough)
        {
            return nullptr;
        }
        if (uint64_t(usedVerts) + candidate->subdVertexCount <= MAX_DYNAMIC_VERTEX_COUNT &&
            uint64_t(usedIndices) + candidate->subdIndexCount <= MAX_INDEXED_PRIMITIVE_COUNT * 3u)
        {
            return candidate;
        }
    }
    return nullptr;
}

static void SetSubdBakedNormalsFlag(QrGeometryUploadInfo &info, bool bakedNormalBasis) noexcept
{
    if (bakedNormalBasis)
    {
        info.flags |= QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;
    }
    else
    {
        info.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
    }
}

static void ClearSubdBakedNormalsIfSet(const QrGeometryUploadInfo *&uploadInfo,
                                       QrGeometryUploadInfo &converted) noexcept
{
    if ((uploadInfo->flags & QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT) != 0u)
    {
        if (uploadInfo != &converted)
        {
            converted = *uploadInfo;
        }
        converted.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
        uploadInfo = &converted;
    }
}

bool VulkanDevice::TryUploadDynamicSubdivided(const QrGeometryUploadInfo &info,
                                              const DynamicGeometryBounds &dynBounds)
{
    SubdBuildConfig buildCfg;
    SubdEvalOptions evalOpts;
    if (!ResolveSubdUploadSettings(info, dynBounds.rawMin, dynBounds.rawMax, dynBounds.localInitialized,
                                   buildCfg, evalOpts))
    {
        return false;
    }

    rhi::RhiSubdPass *const subdPass =
        (rhiAccelStructs != nullptr) ? rhiAccelStructs->GetSubdPass() : nullptr;
    if (subdPass == nullptr || !subdPass->IsCreated())
    {
        return TryUploadDynamicSubdividedCpuFallback(info);
    }

    std::vector<QrVertex> coarseQrScratch;
    std::vector<ShVertex> coarseSh;
    PrepareSubdCoarseShVertices(info, coarseQrScratch, coarseSh);
    const QrVertex *coarseQrPtr = coarseQrScratch.empty() ? info.pVertices : coarseQrScratch.data();

    const uint32_t frameIndex = currentFrameState.GetFrameIndex();
    auto table = SelectDynamicSubdTable(frameIndex, info, coarseQrPtr, buildCfg);
    if (table == nullptr)
    {
        return false;
    }

    QrGeometryUploadInfo reserveInfo = info;
    reserveInfo.vertexCount = table->subdVertexCount;
    reserveInfo.indexCount = table->subdIndexCount;
    reserveInfo.pIndices = table->indices.data();
    reserveInfo.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                                   QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT);
    SetSubdBakedNormalsFlag(reserveInfo, evalOpts.bakedNormalBasis);

    const float pad = 0.35f * evalOpts.phongStrength * table->maxEdgeLength;
    const Scene::DynamicUploadBounds dynamicBounds =
        BuildSubdDynamicBounds(info, reserveInfo, dynBounds, pad);
    const std::array<MaterialTextures, 3> layerMaterials =
        scene->GetASManager()->ResolveLayerMaterials(reserveInfo.geomMaterial);

    DynamicGeometryReservation reservation = {};
    {
        UploadLockScope geometryLock(*this, geometryUploadMutex, g_uploadLane);
        if (scene->DoesUniqueIDExist(reserveInfo.uniqueID))
        {
            if (scene->DoesDynamicUniqueIDExist(reserveInfo.uniqueID))
            {
                return true;
            }
            throw QrException(QR_WRONG_ARGUMENT, "Geometry with ID=" + std::to_string(reserveInfo.uniqueID) + " already exists");
        }
        LockSpatialFrame();
        if (!scene->TryReserveDynamicUpload(frameIndex, reserveInfo, dynamicBounds, reservation, true))
        {
            return false;
        }
    }

    scene->PopulateDynamicUploadGpuSubd(
        frameIndex, reserveInfo, layerMaterials, reservation, evalOpts.bakedNormalBasis);
    subdPass->AppendBatch(frameIndex, {
        table, std::move(coarseSh), reservation.baseVertexIndex, reservation.baseIndexIndex,
        evalOpts.phongStrength, evalOpts.bakedNormalBasis,
    });
    return true;
}

void VulkanDevice::ResetUploadLockStats()
{
    for (uint32_t i = 0; i < QR_UPLOAD_LANE_COUNT; ++i)
    {
        uploadLockWaitSumNs[i].store(0, std::memory_order_relaxed);
        uploadLockWaitMaxNs[i].store(0, std::memory_order_relaxed);
        uploadLockHoldSumNs[i].store(0, std::memory_order_relaxed);
        uploadLockHoldMaxNs[i].store(0, std::memory_order_relaxed);
        uploadLockCalls[i].store(0, std::memory_order_relaxed);
    }

    if (scene)
        scene->ResetBoundsScanStats();
}

void VulkanDevice::GetUploadLockStats(QrUploadLockStats *pStats) const
{
    if (pStats == nullptr)
        return;

    std::memset(pStats, 0, sizeof(*pStats));
    pStats->valid = true;

    for (uint32_t i = 0; i < QR_UPLOAD_LANE_COUNT; ++i)
    {
        pStats->lanes[i].calls = uploadLockCalls[i].load(std::memory_order_relaxed);
        pStats->lanes[i].waitSumNs = uploadLockWaitSumNs[i].load(std::memory_order_relaxed);
        pStats->lanes[i].waitMaxNs = uploadLockWaitMaxNs[i].load(std::memory_order_relaxed);
        pStats->lanes[i].holdSumNs = uploadLockHoldSumNs[i].load(std::memory_order_relaxed);
        pStats->lanes[i].holdMaxNs = uploadLockHoldMaxNs[i].load(std::memory_order_relaxed);
    }

    if (scene)
    {
        pStats->boundsScanSumNs = scene->GetBoundsScanSumNs();
        pStats->boundsScanCalls = scene->GetBoundsScanCalls();
        pStats->boundsScanVerts = scene->GetBoundsScanVerts();
    }
}

static bool IsValidGeometryType(QrGeometryType geomType)
{
    return geomType == QR_GEOMETRY_TYPE_STATIC ||
           geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE ||
           geomType == QR_GEOMETRY_TYPE_DYNAMIC;
}

static bool IsValidPassThroughType(QrGeometryPassThroughType type)
{
    return type == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
}

static bool IsValidVisibilityType(QrGeometryPrimaryVisibilityType type)
{
    return type == QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0 ||
           type == QR_GEOMETRY_VISIBILITY_TYPE_WORLD_1 ||
           type == QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2 ||
           type == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON ||
           type == QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER ||
           type == QR_GEOMETRY_VISIBILITY_TYPE_SKY;
}

static void ValidateGeometryFlagsAndPortal(const QrGeometryUploadInfo &info, bool allowGeometryWithSkyFlag)
{
    if (allowGeometryWithSkyFlag)
    {
        if (info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2)
        {
            throw QrException(QR_WRONG_ARGUMENT, "Geometry with QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2 cannot be used, as QrInstanceCreateInfo::allowGeometryWithSkyFlag was true");
        }
    }
    else
    {
        if (info.visibilityType == QR_GEOMETRY_VISIBILITY_TYPE_SKY)
        {
            throw QrException(QR_WRONG_ARGUMENT, "Geometry with QR_GEOMETRY_VISIBILITY_TYPE_SKY cannot be used, as QrInstanceCreateInfo::allowGeometryWithSkyFlag was false");
        }
    }

    if ((info.flags & QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT) != 0 &&
        (info.flags & QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_ADD_BIT) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT and QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_ADD_BIT must be set separately");
    }

    if (info.pPortalIndex != nullptr && info.passThroughType != QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Geometry's pPortalIndex is non-null, but geometry is not marked as portal");
    }

    if (info.pPortalIndex == nullptr && info.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Geometry is marked as portal, but pPortalIndex is null");
    }

    if (info.pPortalIndex && *(info.pPortalIndex) >= PORTAL_MAX_COUNT)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Geometry's portal index must be in [0, 62]");
    }
}

namespace
{

void ValidateGeometryUploadArgs(const QrGeometryUploadInfo *uploadInfo, bool allowGeometryWithSkyFlag)
{
    if (uploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (uploadInfo->pVertices == nullptr || uploadInfo->vertexCount == 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Incorrect vertex data");
    }

    if ((uploadInfo->pIndices == nullptr) != (uploadInfo->indexCount == 0))
    {
        throw QrException(QR_WRONG_ARGUMENT, "Incorrect index data");
    }

    if (!IsValidGeometryType(uploadInfo->geomType) ||
        !IsValidPassThroughType(uploadInfo->passThroughType) ||
        !IsValidVisibilityType(uploadInfo->visibilityType))
    {
        throw QrException(QR_WRONG_ARGUMENT, "Incorrect type of ray traced geometry");
    }

    ValidateGeometryFlagsAndPortal(*uploadInfo, allowGeometryWithSkyFlag);
}

void ValidateRasterizedPipelineStates(const QrRasterizedGeometryUploadInfo &info)
{
    const uint32_t particleFlags =
        QR_RASTERIZED_GEOMETRY_STATE_PARTICLE | QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE;
    const bool isDepthOnly = (info.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY) != 0;

    if (info.renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT &&
        (info.pipelineState &
         (QR_RASTERIZED_GEOMETRY_STATE_SMOKE | particleFlags | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY)) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT,
                          "Depth-only, smoke and particle states are only valid for DEFAULT rasterized geometry");
    }

    if ((info.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0 &&
        (info.pipelineState & particleFlags) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT,
                          "SMOKE and PARTICLE raster states are mutually exclusive");
    }

    if (isDepthOnly &&
        (info.pipelineState & (QR_RASTERIZED_GEOMETRY_STATE_SMOKE | particleFlags)) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT,
                          "DEPTH_ONLY is mutually exclusive with SMOKE and PARTICLE raster states");
    }

    if ((info.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE) != 0)
    {
        if (info.renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT)
        {
            throw QrException(QR_WRONG_ARGUMENT,
                              "SUBDIVIDE raster state is only valid for DEFAULT rasterized geometry");
        }
        if ((info.pipelineState &
             (QR_RASTERIZED_GEOMETRY_STATE_SMOKE | particleFlags |
              QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST)) != 0)
        {
            throw QrException(QR_WRONG_ARGUMENT,
                              "SUBDIVIDE raster state is incompatible with SMOKE, PARTICLE, and FORCE_LINE_LIST");
        }
    }

    const uint32_t depthFlags =
        QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
    if (info.renderType == QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN &&
        (info.pipelineState & depthFlags) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "SWAPCHAIN rasterized geometry cannot use depth state");
    }
}

void ValidateRasterizedUploadArgs(const QrRasterizedGeometryUploadInfo *pUploadInfo)
{
    if (pUploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (pUploadInfo->renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT &&
        pUploadInfo->renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN &&
        pUploadInfo->renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Incorrect render type of rasterized geometry");
    }

    if (pUploadInfo->pVertices == nullptr || pUploadInfo->vertexCount == 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Vertex data / count is null");
    }

    const bool hasIndices = pUploadInfo->pIndices != nullptr;
    const bool hasIndexCount = pUploadInfo->indexCount != 0;
    if (hasIndices != hasIndexCount)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Index data / count must be both not null or null");
    }

    ValidateRasterizedPipelineStates(*pUploadInfo);
}

} // namespace

struct VulkanDevice::InstancedMissScratch
{
    ASManager::InstancedGeometryReservation reservation = {};
    QrGeometryUploadInfo missInfo = {};
    QrGeometryUploadInfo subdMissInfo = {};
    std::vector<QrVertex> subdMissVerts;
    std::vector<uint32_t> subdMissIndices;
    const QrGeometryUploadInfo *resolvedInfo = nullptr;
    bool alreadyUploaded = false;
};

static QrGeometryUploadInfo PrepareInstancedHitInfo(const QrGeometryUploadInfo &uploadInfo,
                                                    const SpatialFrame &frame,
                                                    const QrSubdivisionParams &subdSnapshot,
                                                    bool wantsSubd,
                                                    uint64_t effectiveMeshKey)
{
    QrGeometryUploadInfo hitInfo = uploadInfo;
    hitInfo.instancedMeshKey = effectiveMeshKey;
    if (!frame.IsIdentity())
    {
        hitInfo.transform = SpatialTransform(frame, uploadInfo.transform);
    }
    if (!wantsSubd)
    {
        hitInfo.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
    }
    else if (subdSnapshot.bakedNormalBasis != QR_FALSE)
    {
        hitInfo.flags |= QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT;
    }
    return hitInfo;
}

bool VulkanDevice::TryReserveInstancedCacheMiss(uint32_t frameIndex,
                                                const QrGeometryUploadInfo &uploadInfo,
                                                uint64_t effectiveMeshKey,
                                                bool wantsSubd,
                                                InstancedMissScratch &scratch)
{
    using namespace std::string_literals;
    scratch.missInfo = !spatialFrame.IsIdentity() ? spatialFrame.Geometry(uploadInfo) : uploadInfo;
    scratch.missInfo.instancedMeshKey = effectiveMeshKey;
    const bool didSubd = wantsSubd &&
                         PrepareCpuSubdividedGeometry(scratch.missInfo, scratch.subdMissInfo,
                                                      scratch.subdMissVerts, scratch.subdMissIndices);
    if (!didSubd)
    {
        scratch.missInfo.flags &= ~uint32_t(QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT);
    }
    const QrGeometryUploadInfo &effectiveMiss = didSubd ? scratch.subdMissInfo : scratch.missInfo;

    UploadLockScope geometryLock(*this, geometryUploadMutex, g_uploadLane);
    if (scene->DoesUniqueIDExist(uploadInfo.uniqueID))
    {
        if (scene->DoesDynamicUniqueIDExist(uploadInfo.uniqueID))
        {
            scratch.alreadyUploaded = true;
            return true;
        }
        throw QrException(QR_WRONG_ARGUMENT, "Geometry with ID="s + std::to_string(uploadInfo.uniqueID) + " already exists");
    }
    LockSpatialFrame();
    if (!scene->TryReserveInstancedUpload(frameIndex, effectiveMiss, true, scratch.reservation))
    {
        return false;
    }
    scratch.resolvedInfo = &effectiveMiss;
    return true;
}

bool VulkanDevice::TryUploadInstancedGeometry(const QrGeometryUploadInfo &uploadInfo, bool reversesWinding)
{
    using namespace std::string_literals;

    if (uploadInfo.instancedMeshKey == 0 ||
        uploadInfo.geomType != QR_GEOMETRY_TYPE_DYNAMIC ||
        (uploadInfo.flags & QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT) != 0 ||
        reversesWinding ||
        ShouldSmoothWaterGeometry(uploadInfo))
    {
        return false;
    }

    const uint32_t frameIndex = currentFrameState.GetFrameIndex();
    const std::array<MaterialTextures, 3> layerMaterials =
        scene->GetASManager()->ResolveLayerMaterials(uploadInfo.geomMaterial);

    const QrSubdivisionParams subdSnapshot = GetSubdivisionParamsSnapshot();
    const bool wantsSubd = IsExplicitSubdRequested(uploadInfo, subdSnapshot);
    const uint64_t effectiveMeshKey =
        wantsSubd ? ComputeInstancedSubdMeshKey(uploadInfo, subdSnapshot) : uploadInfo.instancedMeshKey;
    const QrGeometryUploadInfo hitInfo =
        PrepareInstancedHitInfo(uploadInfo, spatialFrame, subdSnapshot, wantsSubd, effectiveMeshKey);

    InstancedMissScratch scratch;
    scratch.resolvedInfo = &hitInfo;
    bool cacheHit = false;
    {
        UploadLockScope geometryLock(*this, geometryUploadMutex, g_uploadLane);
        if (scene->DoesUniqueIDExist(uploadInfo.uniqueID))
        {
            if (scene->DoesDynamicUniqueIDExist(uploadInfo.uniqueID))
            {
                return true;
            }
            throw QrException(QR_WRONG_ARGUMENT, "Geometry with ID="s + std::to_string(uploadInfo.uniqueID) + " already exists");
        }
        LockSpatialFrame();
        cacheHit = scene->TryReserveInstancedUpload(frameIndex, hitInfo, false, scratch.reservation);
    }

    if (!cacheHit)
    {
        if (!TryReserveInstancedCacheMiss(frameIndex, uploadInfo, effectiveMeshKey, wantsSubd, scratch))
        {
            return false;
        }
        if (scratch.alreadyUploaded)
        {
            return true;
        }
    }

    scene->PopulateInstancedUpload(frameIndex, *scratch.resolvedInfo, layerMaterials, scratch.reservation);
    return true;
}

void VulkanDevice::UploadDynamicGeometryPrepared(const QrGeometryUploadInfo &info,
                                                 const DynamicGeometryBounds &bounds,
                                                 bool waterNormalsPreSmoothed)
{
    using namespace std::string_literals;

    const VertexCollectorFilterTypeFlags geomFlags = VertexCollectorFilterTypeFlags_GetForGeometry(info);

    Scene::DynamicUploadBounds dynamicBounds = {};
    dynamicBounds.localInit = bounds.worldBoundsValid;
    std::memcpy(dynamicBounds.localMin, bounds.worldMin, sizeof(dynamicBounds.localMin));
    std::memcpy(dynamicBounds.localMax, bounds.worldMax, sizeof(dynamicBounds.localMax));

    if (VertexCollector::ShouldTrackLocalBounds(geomFlags) && bounds.localInitialized)
    {
        rhi::DynamicDirtyLocalBounds &dirty = dynamicBounds.localDirtyBounds;
        std::memcpy(dirty.min, bounds.rawMin, sizeof(dirty.min));
        std::memcpy(dirty.max, bounds.rawMax, sizeof(dirty.max));
        std::memcpy(dirty.centroid, bounds.centroid, sizeof(dirty.centroid));
        dirty.valid = true;
    }

    const std::array<MaterialTextures, 3> layerMaterials =
        scene->GetASManager()->ResolveLayerMaterials(info.geomMaterial);
    const uint32_t frameIndex = currentFrameState.GetFrameIndex();

    DynamicGeometryReservation reservation = {};
    {
        UploadLockScope geometryLock(*this, geometryUploadMutex, g_uploadLane);

        if (scene->DoesUniqueIDExist(info.uniqueID))
        {
            if (scene->DoesDynamicUniqueIDExist(info.uniqueID))
            {
                return;
            }
            throw QrException(QR_WRONG_ARGUMENT, "Geometry with ID="s + std::to_string(info.uniqueID) + " already exists");
        }

        LockSpatialFrame();

        if (!scene->TryReserveDynamicUpload(frameIndex, info, dynamicBounds, reservation))
        {
            return;
        }
    }

    scene->PopulateDynamicUpload(frameIndex, info, layerMaterials, reservation, waterNormalsPreSmoothed);
}

namespace
{

void ReverseGeometryWinding(const QrGeometryUploadInfo &src,
                            QrGeometryUploadInfo &converted,
                            std::vector<uint32_t> &convertedIndices,
                            std::vector<QrVertex> &convertedVertices)
{
    if (src.pIndices != nullptr && src.indexCount >= 3)
    {
        convertedIndices.assign(src.pIndices, src.pIndices + src.indexCount);
        for (uint32_t index = 0; index + 2 < src.indexCount; index += 3)
        {
            std::swap(convertedIndices[index + 1], convertedIndices[index + 2]);
        }
        converted.pIndices = convertedIndices.data();
    }
    else if (src.pIndices == nullptr && src.vertexCount >= 3)
    {
        convertedVertices.assign(src.pVertices, src.pVertices + src.vertexCount);
        for (uint32_t vertex = 0; vertex + 2 < src.vertexCount; vertex += 3)
        {
            std::swap(convertedVertices[vertex + 1], convertedVertices[vertex + 2]);
        }
        converted.pVertices = convertedVertices.data();
    }
}

} // namespace

void VulkanDevice::UploadDynamicGeometryPath(const QrGeometryUploadInfo *uploadInfo,
                                             QrGeometryUploadInfo &converted,
                                             std::vector<QrVertex> &convertedVertices,
                                             const DynamicGeometryBounds &dynBounds)
{
    if (TryUploadDynamicSubdivided(*uploadInfo, dynBounds))
    {
        return;
    }
    ClearSubdBakedNormalsIfSet(uploadInfo, converted);
    const bool waterNormalsPreSmoothed = PreparePreLockWaterSmoothing(uploadInfo, converted, convertedVertices);
    UploadDynamicGeometryPrepared(*uploadInfo, dynBounds, waterNormalsPreSmoothed);
}

void VulkanDevice::UploadGeometry(const QrGeometryUploadInfo *uploadInfo)
{
    statsApiCallsGeometry.fetch_add(1, std::memory_order_relaxed);
    ValidateGeometryUploadArgs(uploadInfo, allowGeometryWithSkyFlag);

    using namespace std::string_literals;

    const bool reversesWinding = spatialFrame.ReversesWinding(uploadInfo->transform);
    if (TryUploadInstancedGeometry(*uploadInfo, reversesWinding))
    {
        return;
    }

    QrGeometryUploadInfo converted = *uploadInfo;
    thread_local std::vector<uint32_t> convertedIndices;
    thread_local std::vector<QrVertex> convertedVertices;

    bool modified = false;
    if (!spatialFrame.IsIdentity())
    {
        converted = spatialFrame.Geometry(*uploadInfo);
        modified = true;
    }
    if (reversesWinding)
    {
        ReverseGeometryWinding(*uploadInfo, converted, convertedIndices, convertedVertices);
        modified = true;
    }
    if (modified)
    {
        uploadInfo = &converted;
    }

    const bool traceBounds = uploadLockTracing.load(std::memory_order_relaxed);
    const auto boundsStart = traceBounds ? std::chrono::steady_clock::now() : std::chrono::steady_clock::time_point{};
    const bool isDynamic = (uploadInfo->geomType == QR_GEOMETRY_TYPE_DYNAMIC);
    DynamicGeometryBounds dynBounds = {};
    bool  localInit = false;
    float localMin[3] = {};
    float localMax[3] = {};
    if (isDynamic)
    {
        dynBounds = ComputeDynamicGeometryBounds(*uploadInfo);
    }
    else
    {
        AccumulateGeometryBounds(*uploadInfo, localInit, localMin, localMax);
    }
    if (traceBounds)
    {
        const uint64_t boundsNs = static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
            std::chrono::steady_clock::now() - boundsStart).count());
        scene->RecordBoundsScan(boundsNs, uploadInfo->vertexCount);
    }

    if (isDynamic)
    {
        UploadDynamicGeometryPath(uploadInfo, converted, convertedVertices, dynBounds);
        return;
    }

    QrGeometryUploadInfo subdStaticInfo = {};
    std::vector<QrVertex> subdStaticVerts;
    std::vector<uint32_t> subdStaticIndices;
    if (!ShouldSmoothWaterGeometry(*uploadInfo) &&
        PrepareCpuSubdividedGeometry(*uploadInfo, subdStaticInfo, subdStaticVerts, subdStaticIndices))
    {
        localInit = false;
        AccumulateGeometryBounds(subdStaticInfo, localInit, localMin, localMax);
        uploadInfo = &subdStaticInfo;
    }
    else
    {
        ClearSubdBakedNormalsIfSet(uploadInfo, converted);
    }

    const bool waterNormalsPreSmoothed = PreparePreLockWaterSmoothing(uploadInfo, converted, convertedVertices);

    UploadLockScope geometryLock(*this, geometryUploadMutex, g_uploadLane);

    if (scene->DoesUniqueIDExist(uploadInfo->uniqueID))
    {
        throw QrException(QR_WRONG_ARGUMENT, "Geometry with ID="s + std::to_string(uploadInfo->uniqueID) + " already exists");
    }

    LockSpatialFrame();

    if (uploadInfo->geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE)
    {
        geometryWindingFlips[uploadInfo->uniqueID] = reversesWinding;
    }

    scene->UploadWithBounds(currentFrameState.GetFrameIndex(), *uploadInfo, localInit, localMin, localMax,
                            waterNormalsPreSmoothed);
}

void VulkanDevice::UpdateGeometryTransform(const QrUpdateTransformInfo *updateInfo)
{
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    if (updateInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrUpdateTransformInfo converted = *updateInfo;
    const bool reversesWinding = spatialFrame.ReversesWinding(updateInfo->transform);
    const auto flipIt = geometryWindingFlips.find(updateInfo->movableStaticUniqueID);

    if (flipIt != geometryWindingFlips.end() && flipIt->second != reversesWinding)
    {
        throw QrException(QR_CANT_UPDATE_TRANSFORM, "Transform update of geometry with unique ID=" + std::to_string(updateInfo->movableStaticUniqueID) + " reverses its winding; re-upload the geometry instead");
    }

    if (!spatialFrame.IsIdentity())
    {
        converted.transform = SpatialTransform(spatialFrame, updateInfo->transform);
        updateInfo = &converted;
    }

    scene->UpdateTransform(*updateInfo);
}

void VulkanDevice::UpdateGeometryTexCoords(const QrUpdateTexCoordsInfo *updateInfo)
{
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    if (updateInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    scene->UpdateTexCoords(*updateInfo);
}

void VulkanDevice::UpdateGeometryMaterial(const QrGeometryMaterialUpdateInfo *pUpdateInfo)
{
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    if (pUpdateInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    scene->UpdateMaterial(*pUpdateInfo);
}

void VulkanDevice::UpdateGeometryMaterials(uint32_t count, const QrGeometryMaterialUpdateInfo *pUpdateInfos)
{
    if (count == 0u)
    {
        return;
    }

    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    if (pUpdateInfos == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    for (uint32_t i = 0u; i < count; i++)
    {
        scene->UpdateMaterial(pUpdateInfos[i]);
    }
}

static void ReverseRasterizedWinding(const QrRasterizedGeometryUploadInfo &uploadInfo,
                                     std::vector<QrVertex> &convertedVertices,
                                     std::vector<uint32_t> &convertedIndices,
                                     QrRasterizedGeometryUploadInfo &converted)
{
    if (uploadInfo.pIndices != nullptr && uploadInfo.indexCount >= 3)
    {
        const uint32_t *sourceIndices = static_cast<const uint32_t *>(uploadInfo.pIndices);
        convertedIndices.assign(sourceIndices, sourceIndices + uploadInfo.indexCount);

        for (uint32_t index = 0; index + 2 < uploadInfo.indexCount; index += 3)
        {
            std::swap(convertedIndices[index + 1], convertedIndices[index + 2]);
        }

        converted.pIndices = convertedIndices.data();
    }
    else if (uploadInfo.pIndices == nullptr && uploadInfo.vertexCount >= 3)
    {
        convertedVertices.assign(uploadInfo.pVertices, uploadInfo.pVertices + uploadInfo.vertexCount);

        for (uint32_t vertex = 0; vertex + 2 < uploadInfo.vertexCount; vertex += 3)
        {
            std::swap(convertedVertices[vertex + 1], convertedVertices[vertex + 2]);
        }
    }
}

static void ScaleSmokeGeometryForSpatialFrame(const QrRasterizedGeometryUploadInfo &uploadInfo,
                                              const SpatialFrame &spatialFrame,
                                              std::vector<QrVertex> &convertedVertices,
                                              QrRasterizedGeometryUploadInfo &converted)
{
    if (convertedVertices.empty())
    {
        convertedVertices.assign(uploadInfo.pVertices, uploadInfo.pVertices + uploadInfo.vertexCount);
    }

    for (QrVertex &vertex : convertedVertices)
    {
        vertex.normal[1] = spatialFrame.Length(vertex.normal[1]);
    }

    converted.smokeNoise.data[0] *= spatialFrame.InvScale();
    converted.smokeNoise.data[1] *= spatialFrame.InvScale();
    converted.smokeNoise.data[2] *= spatialFrame.InvScale();
    converted.smokeNoise.data[3] *= spatialFrame.Scale();
}

static const QrRasterizedGeometryUploadInfo *ApplyRasterizedSpatialConversion(
    const SpatialFrame &spatialFrame,
    const QrRasterizedGeometryUploadInfo *pUploadInfo,
    QrRasterizedGeometryUploadInfo &converted,
    const float *&pViewProjection,
    float convertedViewProjection[16],
    std::vector<QrVertex> &convertedVertices,
    std::vector<uint32_t> &convertedIndices)
{
    const bool spatialRenderType =
        pUploadInfo->renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
    const bool spatialConversion = !spatialFrame.IsIdentity() && spatialRenderType;
    const bool reversesWinding = spatialRenderType &&
        ShouldReverseRasterizedWinding(
            spatialFrame.ReversesWinding(pUploadInfo->transform), pUploadInfo->pipelineState);

    if (spatialConversion)
    {
        converted.transform = SpatialTransform(spatialFrame, pUploadInfo->transform);
    }

    if (reversesWinding)
    {
        ReverseRasterizedWinding(*pUploadInfo, convertedVertices, convertedIndices, converted);
    }

    if (spatialConversion)
    {
        if ((pUploadInfo->pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0)
        {
            ScaleSmokeGeometryForSpatialFrame(*pUploadInfo, spatialFrame, convertedVertices, converted);
        }

        if (pViewProjection != nullptr)
        {
            spatialFrame.ViewProjection(pViewProjection, convertedViewProjection);
            pViewProjection = convertedViewProjection;
        }
    }

    if (!convertedVertices.empty())
    {
        converted.pVertices = convertedVertices.data();
    }

    return (spatialConversion || reversesWinding) ? &converted : pUploadInfo;
}

void VulkanDevice::TrySubdivideRasterizedUpload(const QrRasterizedGeometryUploadInfo *&pUploadInfo,
                                                QrRasterizedGeometryUploadInfo &converted,
                                                std::vector<QrVertex> &coarseScratch,
                                                std::vector<QrVertex> &subdVerts,
                                                std::shared_ptr<const SubdStencilTable> &outTable)
{
    if ((pUploadInfo->pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE) == 0u)
    {
        return;
    }
    const QrSubdivisionParams sp = GetSubdivisionParamsSnapshot();
    if (sp.enabled == QR_FALSE || sp.maxLevel == 0u || pUploadInfo->vertexCount < 3u)
    {
        return;
    }

    const QrVertex *srcVerts = pUploadInfo->pVertices;
    const uint32_t *srcIdx = static_cast<const uint32_t *>(pUploadInfo->pIndices);
    bool hasNormals = false;
    for (uint32_t v = 0u; v < pUploadInfo->vertexCount; ++v)
    {
        const float *n = srcVerts[v].normal;
        if (n[0] * n[0] + n[1] * n[1] + n[2] * n[2] > 1e-8f)
        {
            hasNormals = true;
            break;
        }
    }
    if (!hasNormals)
    {
        GenerateCoarseSectorNormals(srcVerts, pUploadInfo->vertexCount, srcIdx,
                                    pUploadInfo->indexCount, false, coarseScratch);
        srcVerts = coarseScratch.data();
    }

    SubdBuildConfig cfg;
    cfg.scheme = sp.scheme;
    cfg.level = std::min(sp.maxLevel, 2u);
    cfg.creaseAngleDeg = sp.creaseAngleDeg;
    cfg.hasAuthoredNormals = hasNormals;
    outTable = subdCache.GetOrBuildRaw(
        srcVerts, pUploadInfo->vertexCount, srcIdx, pUploadInfo->indexCount, 0ull, cfg, frameId);
    if (outTable == nullptr || outTable->isPassThrough)
    {
        return;
    }

    EvaluateSubdivisionCpu(srcVerts, pUploadInfo->vertexCount, *outTable,
                           { sp.phongStrength, false }, subdVerts, nullptr);
    converted = *pUploadInfo;
    converted.pVertices = subdVerts.data();
    converted.vertexCount = static_cast<uint32_t>(subdVerts.size());
    converted.pIndices = outTable->indices.data();
    converted.indexCount = outTable->subdIndexCount;
    pUploadInfo = &converted;
}

void VulkanDevice::UploadRasterizedGeometry(const QrRasterizedGeometryUploadInfo *pUploadInfo,
                                                const float *pViewProjection, const QrViewport *pViewport)
{
    statsApiCallsRasterized.fetch_add(1, std::memory_order_relaxed);
    ValidateRasterizedUploadArgs(pUploadInfo);

    // An upload outside a started frame cannot be drawn -- the collector is
    // reset when the next frame starts -- so it is dropped here instead of
    // piling up while frames are skipped (a minimized window keeps the game,
    // and with it any draw producing uploads, running).
    if (!currentFrameState.WasFrameStarted())
    {
        UploadLockScope rasterLock(*this, rasterUploadMutex, g_uploadLane);
        if (!currentFrameState.WasFrameStarted())
        {
            if (!printedRasterUploadWithoutFrame)
            {
                printedRasterUploadWithoutFrame = true;
                Print("RHI: rasterized geometry uploaded outside a frame was dropped; the renderer is not drawing (minimized?)");
            }
            return;
        }
    }

    if (pUploadInfo->renderType != QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN)
    {
        LockSpatialFrame();
    }

    QrRasterizedGeometryUploadInfo converted = *pUploadInfo;
    float convertedViewProjection[16] = {};
    thread_local std::vector<QrVertex> convertedVertices;
    thread_local std::vector<uint32_t> convertedIndices;
    convertedVertices.clear();
    convertedIndices.clear();

    pUploadInfo = ApplyRasterizedSpatialConversion(
        spatialFrame, pUploadInfo, converted, pViewProjection,
        convertedViewProjection, convertedVertices, convertedIndices);

    thread_local std::vector<QrVertex> filteredSmokeVertices;
    thread_local std::vector<uint32_t> filteredSmokeIndices;
    thread_local std::vector<UnderwaterSmokeEvent> filteredSmokeEvents;
    filteredSmokeVertices.clear();
    filteredSmokeIndices.clear();
    filteredSmokeEvents.clear();
    if (pUploadInfo->renderType == QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT &&
        (pUploadInfo->pipelineState & QR_RASTERIZED_GEOMETRY_STATE_SMOKE) != 0u &&
        waterSlimeMediumVolumeCount.load(std::memory_order_acquire) > 0u)
    {
        std::vector<QrMediumVolume> mediaSnapshot;
        {
            std::lock_guard<std::mutex> lock(gpuParticleMutex);
            mediaSnapshot = activeMediumVolumes;
        }
        if (FilterUnderwaterSmokeUpload(*pUploadInfo, mediaSnapshot,
                                        filteredSmokeVertices, filteredSmokeIndices,
                                        filteredSmokeEvents))
        {
            if (!filteredSmokeEvents.empty())
            {
                std::lock_guard<std::mutex> lock(gpuParticleMutex);
                pendingUnderwaterSmokeEvents.insert(
                    pendingUnderwaterSmokeEvents.end(),
                    filteredSmokeEvents.begin(), filteredSmokeEvents.end());
            }
            if (filteredSmokeVertices.empty())
            {
                return;
            }
            converted = *pUploadInfo;
            converted.pVertices = filteredSmokeVertices.data();
            converted.vertexCount = static_cast<uint32_t>(filteredSmokeVertices.size());
            converted.pIndices = filteredSmokeIndices.empty() ? nullptr : filteredSmokeIndices.data();
            converted.indexCount = static_cast<uint32_t>(filteredSmokeIndices.size());
            pUploadInfo = &converted;
        }
    }

    thread_local std::vector<QrVertex> subdRasterCoarse;
    thread_local std::vector<QrVertex> subdRasterVerts;
    std::shared_ptr<const SubdStencilTable> subdRasterTable;
    TrySubdivideRasterizedUpload(pUploadInfo, converted, subdRasterCoarse, subdRasterVerts, subdRasterTable);

    UploadLockScope rasterLock(*this, rasterUploadMutex, g_uploadLane);
    if (!currentFrameState.WasFrameStarted())
    {
        return;
    }

    if (!rasterizedDataCollector->AddGeometry(currentFrameState.GetFrameIndex(), *pUploadInfo, pViewProjection, pViewport))
    {
        if (!printedRasterOverflow)
        {
            printedRasterOverflow = true;
            Print("RHI: the rasterized geometry buffer is full; the rest of the frame's overlays are skipped (raise rasterizedMaxVertexCount)");
        }
    }
}

QrResult VulkanDevice::UploadParticles(const QrParticleUploadInfo *pUploadInfo)
{
    statsApiCallsRasterized.fetch_add(1, std::memory_order_relaxed);

    if (pUploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (pUploadInfo->pPoints == nullptr || pUploadInfo->count == 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Particle point data / count is null");
    }

    if ((pUploadInfo->pipelineState & QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY) != 0)
    {
        throw QrException(QR_WRONG_ARGUMENT,
                          "DEPTH_ONLY is not valid for particle point uploads");
    }

    if (!currentFrameState.WasFrameStarted())
    {
        UploadLockScope rasterLock(*this, rasterUploadMutex, g_uploadLane);
        if (!currentFrameState.WasFrameStarted())
        {
            if (!printedRasterUploadWithoutFrame)
            {
                printedRasterUploadWithoutFrame = true;
                Print("RHI: particle points uploaded outside a frame were dropped; the renderer is not drawing (minimized?)");
            }
            return QR_SUCCESS;
        }
    }

    LockSpatialFrame();

    QrParticleUploadInfo converted = *pUploadInfo;
    thread_local std::vector<QrParticlePoint> convertedPoints;
    convertedPoints.clear();

    if (!spatialFrame.IsIdentity())
    {
        convertedPoints.resize(pUploadInfo->count);

        for (uint32_t i = 0; i < pUploadInfo->count; i++)
        {
            convertedPoints[i] = SpatialParticlePoint(spatialFrame, pUploadInfo->pPoints[i]);
        }

        converted.pPoints = convertedPoints.data();
        converted.viewRight = SpatialDirection(spatialFrame, pUploadInfo->viewRight);
        converted.viewUp = SpatialDirection(spatialFrame, pUploadInfo->viewUp);
        pUploadInfo = &converted;
    }

    UploadLockScope rasterLock(*this, rasterUploadMutex, g_uploadLane);
    if (!currentFrameState.WasFrameStarted())
    {
        return QR_SUCCESS;
    }

    if (!rasterizedDataCollector->AddParticles(currentFrameState.GetFrameIndex(), *pUploadInfo))
    {
        if (!printedParticlePointOverflow || frameId - lastParticlePointOverflowWarnFrameId >= 120u)
        {
            printedParticlePointOverflow = true;
            lastParticlePointOverflowWarnFrameId = frameId;
            Print("RHI: the particle point buffer is full; the overflowing particles are skipped this frame (raise rasterizedMaxVertexCount)");
        }

        return QR_CANT_UPLOAD_RASTERIZED_GEOMETRY;
    }

    return QR_SUCCESS;
}

void VulkanDevice::UploadDecal(const QrDecalUploadInfo *pUploadInfo)
{
    std::lock_guard<std::mutex> decalLock(decalUploadMutex);
    if (pUploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrDecalUploadInfo converted = *pUploadInfo;
    if (!spatialFrame.IsIdentity())
    {
        converted.transform = SpatialTransform(spatialFrame, pUploadInfo->transform);
        pUploadInfo = &converted;
    }

    decalManager->Upload(currentFrameState.GetFrameIndex(), *pUploadInfo, textureManager);
}

void VulkanDevice::UploadPortal(const QrPortalUploadInfo *pUploadInfo)
{
    std::lock_guard<std::mutex> portalLock(portalUploadMutex);
    if (pUploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrPortalUploadInfo converted = *pUploadInfo;
    if (!spatialFrame.IsIdentity())
    {
        converted = SpatialPortal(spatialFrame, *pUploadInfo);
        pUploadInfo = &converted;
    }

    portalList->Upload(currentFrameState.GetFrameIndex(), *pUploadInfo);
}

void VulkanDevice::ResolveSceneUp(float outUp[3])
{
    LockSpatialFrame();
    if (!spatialFrame.IsIdentity())
    {
        outUp[0] = 0.0f;
        outUp[1] = 0.0f;
        outUp[2] = 1.0f;
        return;
    }

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    if (hasHostWorldUp)
    {
        outUp[0] = lastHostWorldUp[0];
        outUp[1] = lastHostWorldUp[1];
        outUp[2] = lastHostWorldUp[2];
    }
    else
    {
        outUp[0] = 0.0f;
        outUp[1] = 0.0f;
        outUp[2] = 1.0f;
    }
}

void VulkanDevice::SubmitStaticGeometries()
{
    float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
    ResolveSceneUp(sceneUp);
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    scene->SubmitStatic(sceneUp);
}

void VulkanDevice::StartNewStaticScene()
{
    std::lock_guard<std::mutex> geometryLock(geometryUploadMutex);
    geometryWindingFlips.clear();
    scene->StartNewStatic();
    NotifyGpuParticlesStaticSceneChanged();
    ClearSurfaceStains();
    {
        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        pendingLiquidWaveImpulses.clear();
    }
    if (rhiLiquidWavePass != nullptr)
    {
        rhiLiquidWavePass->RequestClear();
    }
}

void VulkanDevice::UploadDirectionalLight(const QrDirectionalLightUploadInfo *pLightInfo)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrDirectionalLightUploadInfo converted = SpatialDirectionalLight(spatialFrame, *pLightInfo);
    scene->UploadLight(currentFrameState.GetFrameIndex(), converted);
}

void VulkanDevice::UploadSphericalLight(const QrSphericalLightUploadInfo *pLightInfo)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrSphericalLightUploadInfo converted = SpatialSphericalLight(spatialFrame, *pLightInfo);
    scene->UploadLight(currentFrameState.GetFrameIndex(), converted);
}

void VulkanDevice::BeginDeferredLightUploads(uint32_t slot)
{
    scene->BeginDeferredLightUploads(slot);
}

void VulkanDevice::EndDeferredLightUploads()
{
    scene->EndDeferredLightUploads();
}

void VulkanDevice::FlushDeferredLightUploads()
{
    scene->FlushDeferredLightUploads();
}

void VulkanDevice::SetParticleProxyGate(uint32_t gate, uint32_t glassParticles)
{
    std::lock_guard<std::mutex> rasterLock(rasterUploadMutex);

    const bool hasRefract = rhiAccelStructs != nullptr &&
        (rhiAccelStructs->HasGlassInstances() || rhiAccelStructs->HasLiquidInstances());
    const bool enabled = gate == 0u ? true : (gate == 2u ? false : (glassParticles != 0u && (lastReflRefrTraced || hasRefract)));

    if (rasterizedDataCollector != nullptr)
    {
        rasterizedDataCollector->SetParticleProxyCaptureEnabled(enabled);
    }

    if (enabled != particleProxyGateOpen)
    {
        particleProxyGateOpen = enabled;
        fprintf(stderr, "qray: particle proxy gate %s (refl/refr traced last frame: %s, glass/liquid instances: %s)\n",
                enabled ? "open" : "closed", lastReflRefrTraced ? "yes" : "no", hasRefract ? "present" : "absent");
    }
}

void VulkanDevice::UploadSpotlight(const QrSpotLightUploadInfo *pLightInfo)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrSpotLightUploadInfo converted = SpatialSpotLight(spatialFrame, *pLightInfo);
    scene->UploadLight(currentFrameState.GetFrameIndex(), converted);
}

void VulkanDevice::UploadPolygonalLight(const QrPolygonalLightUploadInfo *pLightInfo)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    QrPolygonalLightUploadInfo converted = SpatialPolygonalLight(spatialFrame, *pLightInfo);
    scene->UploadLight(currentFrameState.GetFrameIndex(), converted);
}

void VulkanDevice::UploadTexturedAreaLight(const QrTexturedAreaLightUploadInfo *pLightInfo)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    const MaterialTextures textures = textureManager->GetMaterialTextures(pLightInfo->material);
    const uint32_t textureIndex = textures.indices[MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX];

    QrTexturedAreaLightUploadInfo converted = SpatialTexturedAreaLight(spatialFrame, *pLightInfo);
    scene->UploadLight(currentFrameState.GetFrameIndex(), converted, textureIndex);
}

void VulkanDevice::UploadTexturedAreaLights(const QrTexturedAreaLightUploadInfo *pLightInfos, uint32_t count)
{
    statsApiCallsLights.fetch_add(1, std::memory_order_relaxed);

    if (pLightInfos == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    const uint32_t materialCacheSize = 512;
    uint32_t cachedMaterial[materialCacheSize];
    uint32_t cachedTextureIndex[materialCacheSize];
    bool     cachedValid[materialCacheSize] = {};

    const uint32_t frameIndex = currentFrameState.GetFrameIndex();

    for (uint32_t i = 0; i < count; i++)
    {
        const QrTexturedAreaLightUploadInfo *pLightInfo = pLightInfos + i;
        const uint32_t slot = pLightInfo->material & (materialCacheSize - 1);
        uint32_t textureIndex;

        if (cachedValid[slot] && cachedMaterial[slot] == pLightInfo->material)
        {
            textureIndex = cachedTextureIndex[slot];
        }
        else
        {
            const MaterialTextures textures = textureManager->GetMaterialTextures(pLightInfo->material);
            textureIndex = textures.indices[MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX];

            cachedMaterial[slot] = pLightInfo->material;
            cachedTextureIndex[slot] = textureIndex;
            cachedValid[slot] = true;
        }

        const QrTexturedAreaLightUploadInfo converted = SpatialTexturedAreaLight(spatialFrame, *pLightInfo);
        scene->UploadLight(frameIndex, converted, textureIndex);
    }
}

void VulkanDevice::UploadDtalGroups(const QrDtalGroupUploadBatch *pUploadInfo)
{
    if (pUploadInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    if (pUploadInfo->groupCount == 0 || pUploadInfo->pGroups == nullptr || pUploadInfo->pMembers == nullptr)
    {
        return;
    }

    std::vector<QrDtalGroupUploadInfo> convertedGroups;
    std::vector<QrDtalMemberUpload> convertedMembers;
    QrDtalGroupUploadBatch convertedBatch = *pUploadInfo;

    if (!spatialFrame.IsIdentity())
    {
        convertedGroups.resize(pUploadInfo->groupCount);
        convertedMembers.resize(pUploadInfo->memberCount);

        for (uint32_t i = 0; i < pUploadInfo->groupCount; i++)
        {
            convertedGroups[i] = SpatialDtalGroup(spatialFrame, pUploadInfo->pGroups[i]);
        }

        for (uint32_t i = 0; i < pUploadInfo->memberCount; i++)
        {
            convertedMembers[i] = SpatialDtalMember(spatialFrame, pUploadInfo->pMembers[i]);
        }

        convertedBatch.pGroups = convertedGroups.data();
        convertedBatch.pMembers = convertedMembers.data();
    }

    std::vector<uint32_t> textureIndices(pUploadInfo->groupCount);

    const uint32_t materialCacheSize = 512;
    uint32_t cachedMaterial[materialCacheSize];
    uint32_t cachedTextureIndex[materialCacheSize];
    bool     cachedValid[materialCacheSize] = {};

    for (uint32_t i = 0; i < pUploadInfo->groupCount; i++)
    {
        const QrDtalGroupUploadInfo *pGroup = pUploadInfo->pGroups + i;
        const uint32_t slot = pGroup->material & (materialCacheSize - 1);

        if (cachedValid[slot] && cachedMaterial[slot] == pGroup->material)
        {
            textureIndices[i] = cachedTextureIndex[slot];
        }
        else
        {
            const MaterialTextures textures = textureManager->GetMaterialTextures(pGroup->material);
            textureIndices[i] = textures.indices[MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX];

            cachedMaterial[slot] = pGroup->material;
            cachedTextureIndex[slot] = textureIndices[i];
            cachedValid[slot] = true;
        }
    }

    if (!scene->UploadDtalGroups(currentFrameState.GetFrameIndex(), convertedBatch, textureIndices.data()))
    {
        throw QrException(QR_WRONG_ARGUMENT, "DTAL group batch did not fit the renderer light storage");
    }
}

void VulkanDevice::PrepareLightGridForFrame(const QrDrawFrameInfo &drawInfo, uint32_t frameIndex)
{
    if (scene == nullptr || scene->GetLightManager() == nullptr || uniform == nullptr)
    {
        return;
    }

    const QrDrawFrameIlluminationParams *illum = drawInfo.pIlluminationParams;
    const bool gridEnabled =
        (illum == nullptr || illum->idTech8Configured == QR_FALSE) ? true : (illum->lightGridEnabled != 0);
    const ShGlobalUniform *gu = uniform->GetData();
    scene->GetLightManager()->FinalizeLightGrid(
        frameIndex, gridEnabled, gu->cameraPosition, gu->frameId,
        gu->luminanceWhitePoint,
        gu->sdrLightingParams[0] > 0.0f);
}

void VulkanDevice::GetLightGridStats(QrLightGridStats *pStats)
{
    if (pStats == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    scene->GetLightManager()->GetLightGridStats(pStats);
}

void VulkanDevice::GetIdTech8GpuTimings(QrIdTech8GpuTimings *pTimings) const
{
    if (pTimings == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *pTimings = {};
    if (framebuffers != nullptr)
    {
        pTimings->framebufferAllocatedBytes = framebuffers->GetAllocatedBytes();
    }
    if (nvrhiFrameSkeleton != nullptr)
    {
        nvrhiFrameSkeleton->FillIdTech8GpuTimings(*pTimings);
    }
}

void VulkanDevice::GetComposePostGpuTimings(QrComposePostGpuTimings *pTimings) const
{
    if (pTimings == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *pTimings = {};
    if (nvrhiFrameSkeleton != nullptr)
    {
        nvrhiFrameSkeleton->FillComposePostGpuTimings(*pTimings);
    }
}

void VulkanDevice::GetWaterGpuTimings(QrWaterGpuTimings *pTimings) const
{
    if (pTimings == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *pTimings = {};
    if (nvrhiFrameSkeleton != nullptr)
    {
        nvrhiFrameSkeleton->FillWaterGpuTimings(*pTimings);
    }
}

void VulkanDevice::GetLightMemoryDiagnostics(LightMemoryDiagnostics &outDiagnostics) const
{
    outDiagnostics = {};
    if (scene != nullptr && scene->GetLightManager() != nullptr)
    {
        const auto &lm = scene->GetLightManager();
        outDiagnostics.lightGridIdsDeviceBytes = lm->GetLightGridIdsDeviceBytes();
    }
    if (rhiRtDirectPass != nullptr)
    {
        outDiagnostics.lightVolumeProbesDeviceBytes = rhiRtDirectPass->GetLightVolumeProbesByteSize();
        outDiagnostics.gridBuildDispatchCount = rhiRtDirectPass->GetGridBuildDispatchCount();
    }
}

void VulkanDevice::GetHybridCullingDiagnostics(HybridCullingDiagnostics &outDiagnostics) const
{
    outDiagnostics = {};
    if (rhiAccelStructs != nullptr)
    {
        outDiagnostics.staticChunkCount = rhiAccelStructs->GetStaticVisibilityChunkCount();
        outDiagnostics.activeStaticChunkCount = rhiAccelStructs->GetActiveStaticChunkCount();
        outDiagnostics.culledStaticChunkCount = rhiAccelStructs->GetCulledStaticChunkCount();
        outDiagnostics.culledInstancedDrawCount = rhiAccelStructs->GetCulledInstancedDrawCount();
        g_lastCulledDynamicGeomCount.store(rhiAccelStructs->GetCulledDynamicGeomCount(), std::memory_order_relaxed);
        const VisibilityChunkSnapshot snap = rhiAccelStructs->GetVisibilityChunkSnapshot();
        snap.activeMask.ToUint32Words(outDiagnostics.activeChunkMaskWords);
    }
    else
    {
        g_lastCulledDynamicGeomCount.store(0u, std::memory_order_relaxed);
    }
    outDiagnostics.culledGridLightCount = 0u;
    if (decalManager != nullptr)
    {
        outDiagnostics.uploadedDecalCount = decalManager->GetLastUploadedDecalCount();
        outDiagnostics.culledDecalCount = decalManager->GetLastCulledDecalCount();
    }
    outDiagnostics.uploadedSmokePuffCount = lastUploadedSmokePuffCount;
    outDiagnostics.lastGpuChunkVisMaskWord0 = lastGpuChunkVisMask[0];
}

uint32_t VulkanDevice::GetLastCulledDynamicGeomCount() noexcept
{
    return g_lastCulledDynamicGeomCount.load(std::memory_order_relaxed);
}

void VulkanDevice::GetLightGridList(uint32_t cell, uint64_t *pLightUniqueIds, uint32_t maxCount, uint32_t *pCount)
{
    scene->GetLightManager()->GetLightGridList(cell, pLightUniqueIds, maxCount, pCount);
}

void VulkanDevice::GetLightGridTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                                    uint32_t maxCount, uint32_t *pCount)
{
    scene->GetLightManager()->GetLightGridTail(cell, pEntries, pBeta, maxCount, pCount);
}

void VulkanDevice::SetLightGridReachOverrides(const uint64_t *pLightUniqueIds, const float *pReaches,
                                              uint32_t count)
{
    if (scene == nullptr || scene->GetLightManager() == nullptr)
    {
        return;
    }
    if (count == 0u || pLightUniqueIds == nullptr || pReaches == nullptr)
    {
        scene->GetLightManager()->SetGridReachOverrides(nullptr, nullptr, 0u);
        return;
    }

    const uint32_t clampedCount = std::min<uint32_t>(count, Q2_LIGHT_GRID_SOURCE_CAPACITY);
    std::vector<float> scaledReaches(clampedCount);
    for (uint32_t i = 0u; i < clampedCount; i++)
    {
        scaledReaches[i] = spatialFrame.Length(pReaches[i]);
    }
    scene->GetLightManager()->SetGridReachOverrides(pLightUniqueIds, scaledReaches.data(), clampedCount);
}

void VulkanDevice::UploadClusterSkyVisibility(const QrClusterSkyVisibilityUploadInfo *pInfo)
{
    if (pInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (scene != nullptr && scene->GetLightManager() != nullptr)
    {
        scene->GetLightManager()->SetClusterSkyVisibility(pInfo->pClusterSkyVisibility, pInfo->numClusters);
    }
}

void VulkanDevice::SetFogVolumes(uint32_t count, const QrFogVolume *pVolumes)
{
    LockSpatialFrame();
    std::lock_guard<std::mutex> lock(fogAndSmokeMutex);

    if (count == 0 || pVolumes == nullptr)
    {
        fogVolumeCount = 0;
        fogVolumes = {};
        return;
    }

    count = std::min(count, static_cast<uint32_t>(QR_MAX_FOG_VOLUMES));

    for (uint32_t i = 0; i < count; i++)
    {
        fogVolumes[i] = spatialFrame.IsIdentity() ? pVolumes[i] : SpatialFogVolume(spatialFrame, pVolumes[i]);
    }
    fogVolumeCount = count;
}

uint32_t VulkanDevice::ResolveParticleMaterialTexture(QrMaterial material) const
{
    if (material == QR_NO_MATERIAL || textureManager == nullptr)
    {
        return 0u;
    }
    return textureManager->GetMaterialTextures(material).indices[MATERIAL_ALBEDO_ALPHA_INDEX];
}

QrResult VulkanDevice::SpawnParticleBurst(const QrParticleBurstInfo *pBurstInfo)
{
    if (pBurstInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    if (pBurstInfo->count == 0u)
    {
        return QR_SUCCESS;
    }

    LockSpatialFrame();
    const QrParticleBurstInfo converted = spatialFrame.ParticleBurst(*pBurstInfo);
    const uint32_t texIdx = ResolveParticleMaterialTexture(pBurstInfo->material);

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    pendingParticleBursts.push_back(converted);
    pendingParticleBurstTextureIndices.push_back(texIdx);
    return QR_SUCCESS;
}

QrResult VulkanDevice::SpawnLiquidSplash(const QrLiquidSplashInfo *pSplashInfo)
{
    if (pSplashInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    if (pSplashInfo->medium != QR_PARTICLE_MEDIUM_WATER &&
        pSplashInfo->medium != QR_PARTICLE_MEDIUM_SLIME &&
        pSplashInfo->medium != QR_PARTICLE_MEDIUM_LAVA)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    QrFloat3D hostUp = spatialFrame.SceneUpInHost();
    {
        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        if (hasHostWorldUp)
        {
            std::copy_n(lastHostWorldUp, 3, hostUp.data);
        }
    }

    QrParticleBurstInfo bursts[4] = {};
    const uint32_t burstCount = qrBuildLiquidSplashBursts(pSplashInfo, &hostUp, 4u, bursts);
    if (burstCount == 0u)
    {
        return QR_SUCCESS;
    }

    const uint32_t clampedCount = std::min(burstCount, 4u);
    for (uint32_t i = 0; i < clampedCount; i++)
    {
        bursts[i] = spatialFrame.ParticleBurst(bursts[i]);
    }

    {
        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        for (uint32_t i = 0; i < clampedCount; i++)
        {
            pendingParticleBursts.push_back(bursts[i]);
            pendingParticleBurstTextureIndices.push_back(0u);
        }
    }

    if ((pSplashInfo->flags & QR_LIQUID_SPLASH_DISABLE_WAVES_BIT) == 0u)
    {
        const float sizeScale =
            pSplashInfo->sizeScale > 0.0f ? std::clamp(pSplashInfo->sizeScale, 0.2f, 4.0f) : 1.0f;
        const float energy =
            pSplashInfo->impactEnergy > 0.0f ? std::clamp(pSplashInfo->impactEnergy, 0.1f, 8.0f) : 1.0f;

        QrLiquidWaveImpulseInfo wave = {};
        wave.position = spatialFrame.Point(pSplashInfo->origin);
        wave.velocity = spatialFrame.Point(pSplashInfo->velocity);
        const bool isLava = (pSplashInfo->medium == QR_PARTICLE_MEDIUM_LAVA);
        if (isLava)
        {
            wave.radius = std::clamp(0.65f * std::max(sizeScale, 0.85f), 0.52f, 1.85f);
            wave.strength = std::clamp(
                2.20f * std::sqrt(energy) * std::pow(std::max(sizeScale, 0.70f), 0.25f), 1.35f, 3.60f);
        }
        else
        {
            wave.radius = std::clamp(0.36f * sizeScale, 0.24f, 1.40f);
            wave.strength = std::clamp(0.90f * std::sqrt(energy) * std::pow(sizeScale, 0.35f), 0.30f, 2.50f);
        }
        wave.medium = pSplashInfo->medium;
        wave.flags = QR_LIQUID_WAVE_IMPULSE_RING_BIT;

        std::lock_guard<std::mutex> lock(gpuParticleMutex);
        if (pendingLiquidWaveImpulses.size() < 128u)
        {
            pendingLiquidWaveImpulses.push_back(wave);
        }
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::AddLiquidWaveImpulse(const QrLiquidWaveImpulseInfo *pImpulseInfo)
{
    if (pImpulseInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    const QrLiquidWaveImpulseInfo converted = spatialFrame.LiquidWaveImpulse(*pImpulseInfo);

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    if (pendingLiquidWaveImpulses.size() < 128u)
    {
        pendingLiquidWaveImpulses.push_back(converted);
    }
    return QR_SUCCESS;
}

uint32_t VulkanDevice::ConsumeAutoLiquidSplashes(uint32_t maxEvents, QrAutoLiquidSplashEvent *pOutEvents)
{
    if (pOutEvents == nullptr || maxEvents == 0u || rhiLiquidWavePass == nullptr)
    {
        return 0u;
    }

    std::vector<LiquidAutoSplashEvent> raw;
    rhiLiquidWavePass->ConsumeHostAutoSplashEvents(raw);
    if (raw.empty())
    {
        return 0u;
    }

    LockSpatialFrame();
    const uint32_t count = std::min(maxEvents, static_cast<uint32_t>(raw.size()));
    for (uint32_t i = 0u; i < count; i++)
    {
        const LiquidAutoSplashEvent &src = raw[i];
        QrAutoLiquidSplashEvent &dst = pOutEvents[i];
        dst = {};
        const QrFloat3D posScene = { { src.position[0], src.position[1], src.position[2] } };
        const QrFloat3D velScene = { { src.velocity[0], src.velocity[1], src.velocity[2] } };
        dst.position = spatialFrame.PointToHost(posScene);
        dst.velocity = spatialFrame.PointToHost(velScene);
        dst.sizeScale = src.sizeScale;
        dst.impactEnergy = src.impactEnergy;
        dst.medium = src.medium;
    }
    return count;
}

QrResult VulkanDevice::UploadParticleEmitters(uint32_t count, const QrParticleEmitterInfo *pEmitters)
{
    if (count > 0u && pEmitters == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    std::vector<QrParticleEmitterInfo> converted;
    std::vector<uint32_t> textureIndices;
    converted.reserve(count);
    textureIndices.reserve(count);
    for (uint32_t i = 0; i < count; i++)
    {
        converted.push_back(spatialFrame.ParticleEmitter(pEmitters[i]));
        textureIndices.push_back(ResolveParticleMaterialTexture(pEmitters[i].burst.material));
    }

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    std::unordered_map<uint64_t, RhiGpuParticlePass::EmitterRuntimeState> prevStates;
    for (size_t i = 0; i < activeParticleEmitters.size(); i++)
    {
        if (activeParticleEmitters[i].uniqueID != 0u)
        {
            prevStates[activeParticleEmitters[i].uniqueID] = activeEmitterStates[i];
        }
    }

    std::vector<RhiGpuParticlePass::EmitterRuntimeState> states(count);
    for (uint32_t i = 0; i < count; i++)
    {
        if (converted[i].uniqueID != 0u)
        {
            const auto it = prevStates.find(converted[i].uniqueID);
            if (it != prevStates.end())
            {
                states[i] = it->second;
            }
        }
    }

    activeParticleEmitters = std::move(converted);
    activeEmitterStates = std::move(states);
    activeEmitterTextureIndices = std::move(textureIndices);
    return QR_SUCCESS;
}

void VulkanDevice::NotifyGpuParticlesStaticSceneChanged()
{
    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    if (rhiGpuParticlePass != nullptr)
    {
        rhiGpuParticlePass->NotifyStaticGeometryChanged();
    }
}

QrResult VulkanDevice::ResetGpuParticles()
{
    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    pendingParticleBursts.clear();
    pendingParticleBurstTextureIndices.clear();
    std::fill(activeEmitterStates.begin(), activeEmitterStates.end(),
              RhiGpuParticlePass::EmitterRuntimeState{});
    gpuParticleSimTime = 0.0f;
    underwaterLiquidClouds.Clear();
    underwaterSmokeBubbleEmitter.Clear();
    pendingUnderwaterSmokeEvents.clear();
    if (rhiGpuParticlePass != nullptr)
    {
        rhiGpuParticlePass->RequestReset();
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::ConsumeGpuParticleScreenHits(QrGpuParticleScreenHits *pOutHits)
{
    if (pOutHits == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    pOutHits->bloodHits = 0u;
    pOutHits->acidHits = 0u;
    if (rhiGpuParticlePass != nullptr)
    {
        rhiGpuParticlePass->ConsumeScreenHits(pOutHits->bloodHits, pOutHits->acidHits);
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::CreateVectorField(const QrVectorFieldCreateInfo *pCreateInfo, QrVectorField *pResult)
{
    if (pResult == nullptr || pCreateInfo == nullptr)
    {
        if (pResult != nullptr)
        {
            *pResult = QR_EMPTY_VECTOR_FIELD;
        }
        return QR_WRONG_ARGUMENT;
    }

    *pResult = QR_EMPTY_VECTOR_FIELD;
    if (pCreateInfo->width == 0u || pCreateInfo->height == 0u || pCreateInfo->depth == 0u ||
        pCreateInfo->pVectorsXYZ == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    const uint64_t voxelCount =
        uint64_t(pCreateInfo->width) * uint64_t(pCreateInfo->height) * uint64_t(pCreateInfo->depth);
    if (voxelCount > 16777216ull)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (rhiGpuParticlePass == nullptr || !rhiGpuParticlePass->IsCreated())
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    LockSpatialFrame();
    std::vector<uint16_t> brick;
    RhiGpuParticlePass::ResampleVectorFieldToBrick(*pCreateInfo, spatialFrame, brick);

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    const uint32_t slot = rhiGpuParticlePass->AllocateVectorFieldSlot(brick);
    if (slot == UINT32_MAX)
    {
        return QR_FEATURE_UNAVAILABLE;
    }

    QrVectorField handle = nextVectorFieldHandle++;
    while (handle == QR_EMPTY_VECTOR_FIELD || vectorFieldSlots.find(handle) != vectorFieldSlots.end())
    {
        handle = nextVectorFieldHandle++;
    }

    vectorFieldSlots[handle] = slot;
    *pResult = handle;
    return QR_SUCCESS;
}

QrResult VulkanDevice::DestroyVectorField(QrVectorField vectorField)
{
    if (vectorField == QR_EMPTY_VECTOR_FIELD)
    {
        return QR_SUCCESS;
    }

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    const auto it = vectorFieldSlots.find(vectorField);
    if (it == vectorFieldSlots.end())
    {
        return QR_WRONG_ARGUMENT;
    }

    if (rhiGpuParticlePass != nullptr)
    {
        rhiGpuParticlePass->FreeVectorFieldSlot(it->second);
    }
    vectorFieldSlots.erase(it);
    return QR_SUCCESS;
}

QrResult VulkanDevice::SetVectorFieldVolumes(uint32_t count, const QrVectorFieldVolume *pVolumes)
{
    if (count > 0u && pVolumes == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    std::lock_guard<std::mutex> lock(gpuParticleMutex);

    const uint32_t capped = std::min<uint32_t>(count, QR_MAX_VECTOR_FIELD_VOLUMES);
    std::vector<QrVectorFieldVolume> nextVolumes;
    std::vector<uint32_t> nextSlots;
    nextVolumes.reserve(capped);
    nextSlots.reserve(capped);

    for (uint32_t i = 0; i < capped; i++)
    {
        uint32_t atlasSlot = 0u;
        if (pVolumes[i].kind == QR_VECTOR_FIELD_KIND_LUT_3D)
        {
            const auto it = vectorFieldSlots.find(pVolumes[i].field);
            if (it == vectorFieldSlots.end())
            {
                return QR_WRONG_ARGUMENT;
            }
            atlasSlot = it->second;
        }
        nextVolumes.push_back(spatialFrame.VectorFieldVolume(pVolumes[i]));
        nextSlots.push_back(atlasSlot);
    }

    activeVectorFieldVolumes = std::move(nextVolumes);
    activeVectorFieldAtlasSlots = std::move(nextSlots);
    return QR_SUCCESS;
}

QrResult VulkanDevice::StampSurfaceStain(const QrSurfaceStainInfo *pStainInfo)
{
    if (pStainInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    const QrSurfaceStainInfo converted = spatialFrame.SurfaceStain(*pStainInfo);

    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    if (pendingSurfaceStains.size() < RhiSurfaceStainPass::MAX_CPU_EVENTS)
    {
        pendingSurfaceStains.push_back(converted);
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::ClearSurfaceStains()
{
    std::lock_guard<std::mutex> lock(gpuParticleMutex);
    pendingSurfaceStains.clear();
    if (rhiSurfaceStainPass != nullptr)
    {
        rhiSurfaceStainPass->RequestClear();
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::GetSurfaceStainStats(QrSurfaceStainStats *pStats)
{
    if (pStats == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    if (rhiSurfaceStainPass != nullptr && rhiSurfaceStainPass->IsCreated())
    {
        *pStats = rhiSurfaceStainPass->GetStats();
    }
    else
    {
        *pStats = { 0u, RhiSurfaceStainPass::MAX_TILES };
    }
    return QR_SUCCESS;
}

QrResult VulkanDevice::SetMediumVolumes(uint32_t count, const QrMediumVolume *pVolumes)
{
    if (count > 0u && pVolumes == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    LockSpatialFrame();
    std::lock_guard<std::mutex> lock(gpuParticleMutex);

    const uint32_t capped = std::min<uint32_t>(count, QR_MAX_MEDIUM_VOLUMES);
    std::vector<QrMediumVolume> nextVolumes;
    nextVolumes.reserve(capped);
    for (uint32_t i = 0; i < capped; i++)
    {
        nextVolumes.push_back(spatialFrame.MediumVolume(pVolumes[i]));
    }

    uint32_t waterSlimeCount = 0u;
    for (const QrMediumVolume &vol : nextVolumes)
    {
        if (vol.kind == QR_PARTICLE_MEDIUM_WATER || vol.kind == QR_PARTICLE_MEDIUM_SLIME)
        {
            waterSlimeCount++;
        }
    }
    activeMediumVolumes = std::move(nextVolumes);
    waterSlimeMediumVolumeCount.store(waterSlimeCount, std::memory_order_release);
    mediumVolumesVersion++;
    return QR_SUCCESS;
}

void VulkanDevice::UploadDistortions(uint32_t count, const QrDistortionPrimitive *pPrimitives)
{
    if (count == 0)
    {
        return;
    }

    if (pPrimitives == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    LockSpatialFrame();

    std::lock_guard<std::mutex> distortionLock(distortionUploadMutex);
    const size_t remaining = kMaxFrameDistortionPrimitives > frameDistortions.size()
                                 ? (kMaxFrameDistortionPrimitives - frameDistortions.size())
                                 : 0;
    const size_t toAppend = std::min(static_cast<size_t>(count), remaining);

    for (size_t i = 0; i < toAppend; i++)
    {
        frameDistortions.push_back(SpatialDistortionPrimitive(spatialFrame, pPrimitives[i]));
    }
}

void VulkanDevice::ResolveManagedScreenLiquids(const QrDrawFrameInfo &drawInfo,
                                               const ShGlobalUniform *globalUniform,
                                               uint32_t upscaledWidth,
                                               uint32_t upscaledHeight,
                                               QrDrawFramePostEffectsParams &outPostEffectParams,
                                               ScreenLiquids::FrameOutput &outStorage)
{
    if (drawInfo.renderUiOnly != 0 || drawInfo.postEffectParams.pScreenLiquids == nullptr)
    {
        return;
    }

    ScreenLiquids::FrameInput in{};
    in.config = *drawInfo.postEffectParams.pScreenLiquids;
    in.cameraMedia = (drawInfo.pReflectRefractParams != nullptr)
                         ? drawInfo.pReflectRefractParams->typeOfMediaAroundCamera
                         : QR_MEDIA_TYPE_VACUUM;
    if (globalUniform != nullptr)
    {
        ScreenLiquids::ComputeScreenGravityFromInvView(
            globalUniform->invView, globalUniform->worldUpVector, in.gravX, in.gravY);
    }
    in.aspect = (upscaledHeight > 0u)
                    ? (static_cast<float>(upscaledWidth) / static_cast<float>(upscaledHeight))
                    : (16.0f / 9.0f);
    in.currentTime = drawInfo.currentTime;

    if ((in.config.flags & QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT) == 0u &&
        rhiGpuParticlePass != nullptr)
    {
        rhiGpuParticlePass->ConsumeScreenHits(in.gpuBloodHits, in.gpuAcidHits);
    }

    {
        std::lock_guard<std::mutex> lock(screenLiquidsMutex);
        screenLiquids.StepFrame(in, outStorage);
    }

    if (outPostEffectParams.pWaterDrops == nullptr && outStorage.water.isActive != 0)
    {
        outPostEffectParams.pWaterDrops = &outStorage.water;
    }
    if (outPostEffectParams.pAcidDrops == nullptr && outStorage.acidEmerge.isActive != 0)
    {
        outPostEffectParams.pAcidDrops = &outStorage.acidEmerge;
    }
    if (outPostEffectParams.pScreenDrops == nullptr && outStorage.screenDrops.isActive != 0)
    {
        outPostEffectParams.pScreenDrops = &outStorage.screenDrops;
    }
}

QrResult VulkanDevice::AddScreenLiquidSplash(const QrScreenLiquidSplashInfo *pSplashInfo)
{
    if (pSplashInfo == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    if (pSplashInfo->kind != QR_SCREEN_LIQUID_DROP_BLOOD &&
        pSplashInfo->kind != QR_SCREEN_LIQUID_DROP_ACID)
    {
        return QR_WRONG_ARGUMENT;
    }

    std::lock_guard<std::mutex> lock(screenLiquidsMutex);
    screenLiquids.QueueSplash(*pSplashInfo);
    return QR_SUCCESS;
}

QrResult VulkanDevice::TriggerScreenLiquidEmerge(QrScreenLiquidEmergeKind kind)
{
    if (kind != QR_SCREEN_LIQUID_EMERGE_WATER &&
        kind != QR_SCREEN_LIQUID_EMERGE_ACID)
    {
        return QR_WRONG_ARGUMENT;
    }

    std::lock_guard<std::mutex> lock(screenLiquidsMutex);
    screenLiquids.QueueEmerge(kind);
    return QR_SUCCESS;
}

QrResult VulkanDevice::ResetScreenLiquids()
{
    std::lock_guard<std::mutex> lock(screenLiquidsMutex);
    screenLiquids.Reset();
    return QR_SUCCESS;
}

QrResult VulkanDevice::GetScreenLiquidsStatus(QrScreenLiquidsStatus *pOutStatus) const
{
    if (pOutStatus == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }

    std::lock_guard<std::mutex> lock(screenLiquidsMutex);
    *pOutStatus = screenLiquids.GetStatus();
    return QR_SUCCESS;
}

void VulkanDevice::CreateMaterial(const QrMaterialCreateInfo *createInfo, QrMaterial *result)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (createInfo == nullptr || result == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *result = textureManager->CreateMaterial
    (
        currentFrameState.GetCmdBufferForMaterials(cmdManager),
        currentFrameState.GetFrameIndex(),
        *createInfo
    );
}

void VulkanDevice::CreateAnimatedMaterial(const QrAnimatedMaterialCreateInfo *createInfo, QrMaterial *result)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (createInfo == nullptr || result == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    if (createInfo->frameCount == 0)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Animated materials must have non-zero amount of frames");
    }

    if (createInfo->pFrames == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *result = textureManager->CreateAnimatedMaterial
    (
        currentFrameState.GetCmdBufferForMaterials(cmdManager),
        currentFrameState.GetFrameIndex(),
        *createInfo
    );
}

void VulkanDevice::ChangeAnimatedMaterialFrame(QrMaterial animatedMaterial, uint32_t frameIndex)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (!currentFrameState.WasFrameStarted())
    {
        throw QrException(QR_FRAME_WASNT_STARTED);
    }

    bool wasChanged = textureManager->ChangeAnimatedMaterialFrame(animatedMaterial, frameIndex);
}

void VulkanDevice::UpdateMaterial(const QrMaterialUpdateInfo *updateInfo)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (updateInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    // Out-of-frame calls (the live material editor restoring a snapshot from a
    // console command, before qrStartFrame) use the pre-frame command buffer,
    // exactly like CreateMaterial does.
    bool wasUpdated = textureManager->UpdateMaterial(
        currentFrameState.GetCmdBufferForMaterials(cmdManager), currentFrameState.GetFrameIndex(), *updateInfo);
}

void VulkanDevice::ReplaceMaterialContents(QrMaterial targetMaterial, const QrMaterialCreateInfo *pCreateInfo)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (pCreateInfo == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    textureManager->ReplaceMaterialContents(
        currentFrameState.GetCmdBufferForMaterials(cmdManager),
        currentFrameState.GetFrameIndex(),
        targetMaterial,
        *pCreateInfo);
}

bool VulkanDevice::CanUpdateMaterialContents(QrMaterial material, QrExtent2D size) const
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    return textureManager->CanUpdateMaterialContents(material, size);
}

void VulkanDevice::DestroyMaterial(QrMaterial material)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    textureManager->DestroyMaterial(currentFrameState.GetFrameIndex(), material);
}

void VulkanDevice::CreateSkyboxCubemap(const QrCubemapCreateInfo *createInfo, QrCubemap *result)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    if (createInfo == nullptr || result == nullptr)
    {
        throw QrException(QR_WRONG_ARGUMENT, "Argument is null");
    }

    *result = cubemapManager->CreateCubemap(currentFrameState.GetCmdBufferForMaterials(cmdManager), currentFrameState.GetFrameIndex(), *createInfo);
}

void VulkanDevice::DestroyCubemap(QrCubemap cubemap)
{
    std::lock_guard<std::mutex> materialLock(materialUploadMutex);
    cubemapManager->DestroyCubemap(currentFrameState.GetFrameIndex(), cubemap);
}
#pragma endregion
