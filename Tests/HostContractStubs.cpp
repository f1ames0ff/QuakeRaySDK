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

#include "qray/host_contract.h"

#include <vector>

namespace test_host
{

enum class Call
{
    CreateMaterial,
    CreateAnimatedMaterial,
    DestroyMaterial,
    BeginStatic,
    UploadGeometry,
    SubmitStatic,
    UploadSkyVisibility,
    SetFogVolumes,
    StartFrame,
    UpdateTransform,
    UpdateTexCoords,
    UpdateMaterial,
    UploadRasterized,
    UploadParticles,
    UploadDecal,
    UploadPortal,
    UploadDirectionalLight,
    UploadSphericalLight,
    UploadSpotLight,
    UploadPolygonalLight,
    UploadTexturedAreaLight,
    UploadDtal,
    DrawFrame,
};

struct State
{
    std::vector<Call> calls;
    std::vector<QrGeometryUploadInfo> geometries;
    std::vector<QrClusterSkyVisibilityUploadInfo> skyVisibility;
    std::vector<QrDtalGroupUploadBatch> dtals;
    QrMaterial nextMaterial = 100;
    bool failUploadGeometry = false;
};

State &GetState()
{
    static State state;
    return state;
}

void Reset()
{
    GetState() = State{};
}

} // namespace test_host

extern "C"
{

QrResult qrCreateMaterial(QrInstance, const QrMaterialCreateInfo *, QrMaterial *pResult)
{
    test_host::GetState().calls.push_back(test_host::Call::CreateMaterial);
    *pResult = test_host::GetState().nextMaterial++;
    return QR_SUCCESS;
}

QrResult qrCreateAnimatedMaterial(QrInstance, const QrAnimatedMaterialCreateInfo *, QrMaterial *pResult)
{
    test_host::GetState().calls.push_back(test_host::Call::CreateAnimatedMaterial);
    *pResult = test_host::GetState().nextMaterial++;
    return QR_SUCCESS;
}

QrResult qrDestroyMaterial(QrInstance, QrMaterial)
{
    test_host::GetState().calls.push_back(test_host::Call::DestroyMaterial);
    return QR_SUCCESS;
}

QrResult qrBeginStaticGeometries(QrInstance)
{
    test_host::GetState().calls.push_back(test_host::Call::BeginStatic);
    return QR_SUCCESS;
}

QrResult qrUploadGeometry(QrInstance, const QrGeometryUploadInfo *pInfo)
{
    auto &state = test_host::GetState();
    state.calls.push_back(test_host::Call::UploadGeometry);
    state.geometries.push_back(*pInfo);
    return state.failUploadGeometry ? QR_WRONG_ARGUMENT : QR_SUCCESS;
}

QrResult qrSubmitStaticGeometries(QrInstance)
{
    test_host::GetState().calls.push_back(test_host::Call::SubmitStatic);
    return QR_SUCCESS;
}

QrResult qrUploadClusterSkyVisibility(QrInstance, const QrClusterSkyVisibilityUploadInfo *pInfo)
{
    auto &state = test_host::GetState();
    state.calls.push_back(test_host::Call::UploadSkyVisibility);
    if (pInfo != nullptr)
        state.skyVisibility.push_back(*pInfo);
    return QR_SUCCESS;
}

QrResult qrSetFogVolumes(QrInstance, uint32_t, const QrFogVolume *)
{
    test_host::GetState().calls.push_back(test_host::Call::SetFogVolumes);
    return QR_SUCCESS;
}

QrResult qrStartFrame(QrInstance, const QrStartFrameInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::StartFrame);
    return QR_SUCCESS;
}

QrResult qrUpdateGeometryTransform(QrInstance, const QrUpdateTransformInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UpdateTransform);
    return QR_SUCCESS;
}

QrResult qrUpdateGeometryTexCoords(QrInstance, const QrUpdateTexCoordsInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UpdateTexCoords);
    return QR_SUCCESS;
}

QrResult qrUpdateGeometryMaterial(QrInstance, const QrGeometryMaterialUpdateInfo *)
{
    return QR_SUCCESS;
}

QrResult qrUpdateGeometryMaterials(QrInstance, uint32_t, const QrGeometryMaterialUpdateInfo *)
{
    return QR_SUCCESS;
}

QrResult qrUpdateMaterialContents(QrInstance, const QrMaterialUpdateInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UpdateMaterial);
    return QR_SUCCESS;
}

QrResult qrReplaceMaterialContents(QrInstance, QrMaterial, const QrMaterialCreateInfo *)
{
    return QR_SUCCESS;
}

QrResult qrUploadRasterizedGeometry(QrInstance, const QrRasterizedGeometryUploadInfo *,
                                    const float *, const QrViewport *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadRasterized);
    return QR_SUCCESS;
}

QrResult qrUploadParticles(QrInstance, const QrParticleUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadParticles);
    return QR_SUCCESS;
}

QrResult qrUploadDecal(QrInstance, const QrDecalUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadDecal);
    return QR_SUCCESS;
}

QrResult qrUploadPortal(QrInstance, const QrPortalUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadPortal);
    return QR_SUCCESS;
}

QrResult qrUploadDirectionalLight(QrInstance, const QrDirectionalLightUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadDirectionalLight);
    return QR_SUCCESS;
}

QrResult qrUploadSphericalLight(QrInstance, const QrSphericalLightUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadSphericalLight);
    return QR_SUCCESS;
}

QrResult qrUploadSpotLight(QrInstance, const QrSpotLightUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadSpotLight);
    return QR_SUCCESS;
}

QrResult qrUploadPolygonalLight(QrInstance, const QrPolygonalLightUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadPolygonalLight);
    return QR_SUCCESS;
}

QrResult qrUploadTexturedAreaLight(QrInstance, const QrTexturedAreaLightUploadInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::UploadTexturedAreaLight);
    return QR_SUCCESS;
}

QrResult qrUploadDtalGroups(QrInstance, const QrDtalGroupUploadBatch *pInfo)
{
    auto &state = test_host::GetState();
    state.calls.push_back(test_host::Call::UploadDtal);
    state.dtals.push_back(*pInfo);
    return QR_SUCCESS;
}

QrResult qrDrawFrame(QrInstance, const QrDrawFrameInfo *)
{
    test_host::GetState().calls.push_back(test_host::Call::DrawFrame);
    return QR_SUCCESS;
}

QrResult qrSpawnParticleBurst(QrInstance, const QrParticleBurstInfo *)
{
    return QR_SUCCESS;
}

QrResult qrUploadParticleEmitters(QrInstance, uint32_t, const QrParticleEmitterInfo *)
{
    return QR_SUCCESS;
}

QrResult qrResetGpuParticles(QrInstance)
{
    return QR_SUCCESS;
}

QrResult qrCreateVectorField(QrInstance, const QrVectorFieldCreateInfo *, QrVectorField *pResult)
{
    if (pResult != nullptr)
        *pResult = QR_EMPTY_VECTOR_FIELD;
    return QR_SUCCESS;
}

QrResult qrDestroyVectorField(QrInstance, QrVectorField)
{
    return QR_SUCCESS;
}

QrResult qrSetVectorFieldVolumes(QrInstance, uint32_t, const QrVectorFieldVolume *)
{
    return QR_SUCCESS;
}

QrResult qrStampSurfaceStain(QrInstance, const QrSurfaceStainInfo *)
{
    return QR_SUCCESS;
}

QrResult qrClearSurfaceStains(QrInstance)
{
    return QR_SUCCESS;
}

QrResult qrGetSurfaceStainStats(QrInstance, QrSurfaceStainStats *pOutStats)
{
    if (pOutStats != nullptr)
        *pOutStats = {};
    return QR_SUCCESS;
}

QrResult qrSetMediumVolumes(QrInstance, uint32_t, const QrMediumVolume *)
{
    return QR_SUCCESS;
}

QrResult qrSpawnLiquidSplash(QrInstance, const QrLiquidSplashInfo *)
{
    return QR_SUCCESS;
}

QrResult qrAddLiquidWaveImpulse(QrInstance, const QrLiquidWaveImpulseInfo *)
{
    return QR_SUCCESS;
}

uint32_t qrConsumeAutoLiquidSplashes(QrInstance, uint32_t, QrAutoLiquidSplashEvent *)
{
    return 0u;
}

uint32_t qrBuildLiquidSplashBursts(const QrLiquidSplashInfo *,
                                   const QrFloat3D *,
                                   uint32_t,
                                   QrParticleBurstInfo *)
{
    return 0u;
}

QrResult qrSetHdrDisplay(QrInstance, const QrHdrDisplayInfo *pInfo)
{
    return pInfo == nullptr ? QR_WRONG_ARGUMENT : QR_SUCCESS;
}

QrResult qrGetHdrDisplayStatus(QrInstance, QrHdrDisplayStatus *pStatus)
{
    if (pStatus == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    *pStatus = {};
    return QR_SUCCESS;
}

QrResult qrSetSubdivisionParams(QrInstance, const QrSubdivisionParams *pParams)
{
    return pParams == nullptr ? QR_WRONG_ARGUMENT : QR_SUCCESS;
}

QrResult qrGetSubdivisionParams(QrInstance, QrSubdivisionParams *pParams)
{
    if (pParams == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    *pParams = {};
    return QR_SUCCESS;
}

} // extern "C"
