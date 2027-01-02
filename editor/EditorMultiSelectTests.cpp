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

#include "Assets.h"
#include "EditorAiGeminiClient.h"
#include "EditorAiModelDownload.h"
#include "EditorAiTexture.h"
#include "EditorAiWorkerClient.h"
#include "EditorAiWorkerProtocol.h"
#include "EditorApp.h"
#include "EditorDecorations.h"
#include "EditorDismember.h"
#include "EditorDtalPipeline.h"
#include "EditorEntityFxMath.h"
#include "EditorFieldCatalog.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorLightSelection.h"
#include "EditorMaterial.h"
#include "EditorModes.h"
#include "EditorNativeEffectPreview.h"
#include "EditorOverlayPipeline.h"
#include "EditorParallel.h"
#include "EditorPhysicsDebug.h"
#include "EditorSceneRuntime.h"
#include "EditorSession.h"
#include "EditorSettings.h"
#include "EditorSpatial.h"
#include "EditorUi.h"
#include "EditorUndoHistory.h"
#include "EditorViewport.h"
#include "Scene.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <filesystem>
#include <fstream>
#include <limits>
#include <thread>

#if !defined(_WIN32)
#    include <sys/stat.h>
#endif
#include <string>
#include <unordered_set>
#include <vector>

namespace
{
QrMaterial g_nextTestMaterial = 1;
QrVectorField g_nextTestVectorField = 1;
std::vector<uint8_t> g_lastBakedAlbedo;
std::vector<uint8_t> g_lastBakedRme;
std::vector<uint8_t> g_lastBakedNormal;
uint32_t g_lastBakedWidth = 0;
uint32_t g_lastBakedHeight = 0;
uint32_t g_testBakeCreateCount = 0;
QrDrawFrameSkyParams g_lastDrawSkyParams = {};

struct RecordedTracedUpload
{
    uint64_t uniqueID = 0;
    float defaultEmission = 0.0f;
    uint32_t flags = 0;
    QrGeometryType geomType = QR_GEOMETRY_TYPE_STATIC;
    QrGeometryPassThroughType passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    QrFloat4D layerColor0 = { 1.0f, 1.0f, 1.0f, 1.0f };
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
};

struct RecordedRasterUpload
{
    QrRasterizedGeometryRenderType renderType = QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT;
    uint32_t pipelineState = 0;
    QrBlendFactor blendFuncSrc = QR_BLEND_FACTOR_ONE;
    QrBlendFactor blendFuncDst = QR_BLEND_FACTOR_ZERO;
    QrBlendFactor blendSrc = QR_BLEND_FACTOR_ONE;
    QrBlendFactor blendDst = QR_BLEND_FACTOR_ZERO;
    float texCoordScale[2] = { 1.0f, 1.0f };
    float texCoordOffset[2] = { 0.0f, 0.0f };
    QrFloat4D color = { 1.0f, 1.0f, 1.0f, 1.0f };
    QrMaterial material = QR_NO_MATERIAL;
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
};

bool g_recordRuntimeUploads = false;
std::vector<RecordedTracedUpload> g_recordedTracedUploads;
std::vector<RecordedRasterUpload> g_recordedRasterUploads;
std::vector<QrMaterial> g_destroyedTestMaterials;
std::vector<QrVectorField> g_destroyedTestVectorFields;
std::vector<QrMediumVolume> g_uploadedMediumVolumes;
uint32_t g_mediumVolumeUploadCalls = 0u;
std::vector<QrSphericalLightUploadInfo> g_uploadedSphericalLights;
std::vector<QrSpotLightUploadInfo> g_uploadedSpotLights;
std::vector<QrDistortionPrimitive> g_uploadedDistortions;

void ResetRuntimeUploadLog(bool enableRecording)
{
    g_recordRuntimeUploads = enableRecording;
    g_recordedTracedUploads.clear();
    g_recordedRasterUploads.clear();
    g_destroyedTestMaterials.clear();
    g_destroyedTestVectorFields.clear();
    g_uploadedMediumVolumes.clear();
    g_mediumVolumeUploadCalls = 0u;
    g_uploadedSphericalLights.clear();
    g_uploadedSpotLights.clear();
    g_uploadedDistortions.clear();
}

} // namespace

extern "C" {
QrResult QRCONV qrCreateMaterial(QrInstance qrInstance, const QrMaterialCreateInfo *pCreateInfo,
                                 QrMaterial *pResult)
{
    (void)qrInstance;
    if (pCreateInfo != nullptr)
    {
        g_lastBakedWidth = pCreateInfo->size.width;
        g_lastBakedHeight = pCreateInfo->size.height;
        const size_t bytes =
            size_t(pCreateInfo->size.width) * size_t(pCreateInfo->size.height) * 4;
        if (pCreateInfo->textures.pDataAlbedoAlpha != nullptr)
        {
            const auto *srcA =
                static_cast<const uint8_t *>(pCreateInfo->textures.pDataAlbedoAlpha);
            g_lastBakedAlbedo.assign(srcA, srcA + bytes);
        }
        if (pCreateInfo->textures.pDataRoughnessMetallicEmission != nullptr)
        {
            const auto *src = static_cast<const uint8_t *>(
                pCreateInfo->textures.pDataRoughnessMetallicEmission);
            g_lastBakedRme.assign(src, src + bytes);
        }
        if (pCreateInfo->textures.pDataNormal != nullptr)
        {
            const auto *srcN = static_cast<const uint8_t *>(pCreateInfo->textures.pDataNormal);
            g_lastBakedNormal.assign(srcN, srcN + bytes);
        }
    }
    g_testBakeCreateCount++;
    if (pResult != nullptr)
    {
        *pResult = g_nextTestMaterial++;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrDestroyMaterial(QrInstance qrInstance, QrMaterial material)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && material != QR_NO_MATERIAL)
    {
        g_destroyedTestMaterials.push_back(material);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrBeginStaticGeometries(QrInstance qrInstance)
{
    (void)qrInstance;
    return QR_SUCCESS;
}

QrResult QRCONV qrSubmitStaticGeometries(QrInstance qrInstance)
{
    (void)qrInstance;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadClusterSkyVisibility(QrInstance qrInstance,
                                             const QrClusterSkyVisibilityUploadInfo *pUploadInfo)
{
    (void)qrInstance;
    (void)pUploadInfo;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDirectionalLight(QrInstance qrInstance,
                                         const QrDirectionalLightUploadInfo *pUploadInfo)
{
    (void)qrInstance;
    (void)pUploadInfo;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSphericalLight(QrInstance qrInstance,
                                       const QrSphericalLightUploadInfo *pUploadInfo)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && pUploadInfo != nullptr)
    {
        g_uploadedSphericalLights.push_back(*pUploadInfo);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadSpotLight(QrInstance qrInstance, const QrSpotLightUploadInfo *pUploadInfo)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && pUploadInfo != nullptr)
    {
        g_uploadedSpotLights.push_back(*pUploadInfo);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDistortions(QrInstance qrInstance, uint32_t count,
                                    const QrDistortionPrimitive *pPrimitives)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && pPrimitives != nullptr && count > 0u)
    {
        g_uploadedDistortions.insert(g_uploadedDistortions.end(), pPrimitives, pPrimitives + count);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSpawnParticleBurst(QrInstance qrInstance, const QrParticleBurstInfo *pBurstInfo)
{
    (void)qrInstance;
    (void)pBurstInfo;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadParticleEmitters(QrInstance qrInstance, uint32_t count,
                                         const QrParticleEmitterInfo *pEmitters)
{
    (void)qrInstance;
    (void)count;
    (void)pEmitters;
    return QR_SUCCESS;
}

QrResult QRCONV qrResetGpuParticles(QrInstance qrInstance)
{
    (void)qrInstance;
    return QR_SUCCESS;
}

QrResult QRCONV qrCreateVectorField(QrInstance qrInstance,
                                    const QrVectorFieldCreateInfo *pCreateInfo,
                                    QrVectorField *pResult)
{
    (void)qrInstance;
    (void)pCreateInfo;
    if (pResult != nullptr)
    {
        *pResult = g_nextTestVectorField++;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrDestroyVectorField(QrInstance qrInstance, QrVectorField vectorField)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && vectorField != QR_EMPTY_VECTOR_FIELD)
    {
        g_destroyedTestVectorFields.push_back(vectorField);
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSetVectorFieldVolumes(QrInstance qrInstance, uint32_t count,
                                        const QrVectorFieldVolume *pVolumes)
{
    (void)qrInstance;
    (void)count;
    (void)pVolumes;
    return QR_SUCCESS;
}

QrResult QRCONV qrStampSurfaceStain(QrInstance qrInstance, const QrSurfaceStainInfo *pStainInfo)
{
    (void)qrInstance;
    (void)pStainInfo;
    return QR_SUCCESS;
}

QrResult QRCONV qrClearSurfaceStains(QrInstance qrInstance)
{
    (void)qrInstance;
    return QR_SUCCESS;
}

QrResult QRCONV qrGetSurfaceStainStats(QrInstance qrInstance, QrSurfaceStainStats *pOutStats)
{
    (void)qrInstance;
    if (pOutStats != nullptr)
    {
        *pOutStats = {};
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSetMediumVolumes(QrInstance qrInstance, uint32_t count,
                                   const QrMediumVolume *pVolumes)
{
    (void)qrInstance;
    g_mediumVolumeUploadCalls++;
    if (pVolumes != nullptr && count > 0u)
    {
        g_uploadedMediumVolumes.assign(pVolumes, pVolumes + count);
    }
    else
    {
        g_uploadedMediumVolumes.clear();
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSpawnLiquidSplash(QrInstance qrInstance,
                                    const QrLiquidSplashInfo *pSplashInfo)
{
    (void)qrInstance;
    (void)pSplashInfo;
    return QR_SUCCESS;
}

QrBool32 QRCONV qrIsRenderUpscaleTechniqueAvailable(QrInstance qrInstance,
                                                    QrRenderUpscaleTechnique technique)
{
    (void)qrInstance;
    (void)technique;
    return 0;
}

QrBool32 QRCONV qrIsFrameGenerationAvailable(QrInstance qrInstance,
                                             QrFrameGenerationMode mode)
{
    (void)qrInstance;
    (void)mode;
    return 0;
}

QrResult QRCONV qrSetFrameGeneration(QrInstance qrInstance,
                                     const QrFrameGenerationInfo *pInfo)
{
    (void)qrInstance;
    (void)pInfo;
    return QR_SUCCESS;
}

QrResult QRCONV qrGetFrameGenerationStatus(QrInstance qrInstance,
                                           QrFrameGenerationStatus *pStatus)
{
    (void)qrInstance;
    if (pStatus != nullptr)
    {
        *pStatus = {};
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadRasterizedGeometry(QrInstance qrInstance,
                                           const QrRasterizedGeometryUploadInfo *pUploadInfo,
                                           const float *pViewProjection,
                                           const QrViewport *pViewport)
{
    (void)qrInstance;
    (void)pViewProjection;
    (void)pViewport;
    if (g_recordRuntimeUploads && pUploadInfo != nullptr)
    {
        RecordedRasterUpload rec;
        rec.renderType = pUploadInfo->renderType;
        rec.pipelineState = pUploadInfo->pipelineState;
        rec.blendFuncSrc = pUploadInfo->blendFuncSrc;
        rec.blendFuncDst = pUploadInfo->blendFuncDst;
        rec.blendSrc = pUploadInfo->blendFuncSrc;
        rec.blendDst = pUploadInfo->blendFuncDst;
        rec.texCoordScale[0] = pUploadInfo->texCoordScale[0];
        rec.texCoordScale[1] = pUploadInfo->texCoordScale[1];
        rec.texCoordOffset[0] = pUploadInfo->texCoordOffset[0];
        rec.texCoordOffset[1] = pUploadInfo->texCoordOffset[1];
        rec.color = pUploadInfo->color;
        rec.material = pUploadInfo->material;
        if (pUploadInfo->pVertices != nullptr && pUploadInfo->vertexCount > 0u)
        {
            rec.vertices.assign(pUploadInfo->pVertices,
                                pUploadInfo->pVertices + pUploadInfo->vertexCount);
        }
        if (pUploadInfo->pIndices != nullptr && pUploadInfo->indexCount > 0u)
        {
            const auto *idxPtr = static_cast<const uint32_t *>(pUploadInfo->pIndices);
            rec.indices.assign(idxPtr, idxPtr + pUploadInfo->indexCount);
        }
        g_recordedRasterUploads.push_back(std::move(rec));
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadGeometry(QrInstance qrInstance, const QrGeometryUploadInfo *pUploadInfo)
{
    (void)qrInstance;
    if (g_recordRuntimeUploads && pUploadInfo != nullptr)
    {
        RecordedTracedUpload rec;
        rec.uniqueID = pUploadInfo->uniqueID;
        rec.defaultEmission = pUploadInfo->defaultEmission;
        rec.flags = pUploadInfo->flags;
        rec.geomType = pUploadInfo->geomType;
        rec.passThroughType = pUploadInfo->passThroughType;
        rec.layerColor0 = pUploadInfo->layerColors[0];
        if (pUploadInfo->pVertices != nullptr && pUploadInfo->vertexCount > 0u)
        {
            rec.vertices.assign(pUploadInfo->pVertices,
                                pUploadInfo->pVertices + pUploadInfo->vertexCount);
        }
        if (pUploadInfo->pIndices != nullptr && pUploadInfo->indexCount > 0u)
        {
            const auto *idxPtr = static_cast<const uint32_t *>(pUploadInfo->pIndices);
            rec.indices.assign(idxPtr, idxPtr + pUploadInfo->indexCount);
        }
        g_recordedTracedUploads.push_back(std::move(rec));
    }
    return QR_SUCCESS;
}

struct RecordedDtalUploadState
{
    uint32_t groupUploadCalls = 0;
    uint32_t lastGroupCount = 0;
    uint32_t lastMemberCount = 0;
    const QrDtalMemberUpload *lastMembersPtr = nullptr;
    uint32_t areaUploadCalls = 0;
    uint32_t lastAreaCount = 0;
    const QrTexturedAreaLightUploadInfo *lastAreaPtr = nullptr;
};

RecordedDtalUploadState g_recordedDtalUploads;

QrResult QRCONV qrUploadTexturedAreaLights(QrInstance qrInstance,
                                           const QrTexturedAreaLightUploadInfo *pUploadInfos,
                                           uint32_t count)
{
    (void)qrInstance;
    g_recordedDtalUploads.areaUploadCalls++;
    g_recordedDtalUploads.lastAreaCount = count;
    g_recordedDtalUploads.lastAreaPtr = pUploadInfos;
    return QR_SUCCESS;
}

QrResult QRCONV qrUploadDtalGroups(QrInstance qrInstance,
                                   const QrDtalGroupUploadBatch *pUploadInfo)
{
    (void)qrInstance;
    g_recordedDtalUploads.groupUploadCalls++;
    if (pUploadInfo != nullptr)
    {
        g_recordedDtalUploads.lastGroupCount = pUploadInfo->groupCount;
        g_recordedDtalUploads.lastMemberCount = pUploadInfo->memberCount;
        g_recordedDtalUploads.lastMembersPtr = pUploadInfo->pMembers;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrDrawFrame(QrInstance qrInstance, const QrDrawFrameInfo *pDrawInfo)
{
    (void)qrInstance;
    if (pDrawInfo != nullptr && pDrawInfo->pSkyParams != nullptr)
    {
        g_lastDrawSkyParams = *pDrawInfo->pSkyParams;
    }
    return QR_SUCCESS;
}

QrResult QRCONV qrSetHdrDisplay(QrInstance qrInstance, const QrHdrDisplayInfo *pInfo)
{
    (void)qrInstance;
    return pInfo == nullptr ? QR_WRONG_ARGUMENT : QR_SUCCESS;
}

QrResult QRCONV qrGetHdrDisplayStatus(QrInstance qrInstance, QrHdrDisplayStatus *pStatus)
{
    (void)qrInstance;
    if (pStatus == nullptr)
    {
        return QR_WRONG_ARGUMENT;
    }
    *pStatus = {};
    return QR_SUCCESS;
}

const char *QRCONV qrGetResultDescription(QrResult result)
{
    (void)result;
    return "ok";
}
}

void EditorWindow::GetCursorPosition(float &outX, float &outY) const
{
    outX = 0.0f;
    outY = 0.0f;
}

void EditorWindow::SetCursorVisible(bool visible)
{
    (void)visible;
}

void EditorWindow::SetMouseCapture(bool capture)
{
    (void)capture;
}

std::string EditorWindow::GetClipboardText()
{
    return {};
}

void EditorWindow::SetClipboardText(const char *text)
{
    (void)text;
}

namespace
{

bool Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "FAIL: %s\n", msg);
        return false;
    }
    return true;
}

bool Near(float a, float b, float eps = 1e-3f)
{
    return std::fabs(a - b) <= eps;
}

struct TestLightSpec
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float intensity = 300.0f;
    float radius = 16.0f;
    float r = 1.0f;
    float g = 1.0f;
    float b = 1.0f;
    int32_t style = 0;
    bool enabled = true;
};

EditorLight MakeTestLight(const TestLightSpec &spec)
{
    EditorLight l;
    l.position[0] = spec.x;
    l.position[1] = spec.y;
    l.position[2] = spec.z;
    l.radius = spec.radius;
    l.style = spec.style;
    l.enabled = spec.enabled;
    const float tint[3] = { spec.r, spec.g, spec.b };
    SetEditorLightTint(l, tint);
    SetEditorLightIntensity(l, spec.intensity);
    return l;
}

LightProjectionCamera MakeDefaultCam(float panelLeft = -1.0f, float minY = 0.0f)
{
    LightProjectionCamera cam;
    cam.origin[0] = 0.0f;
    cam.origin[1] = 0.0f;
    cam.origin[2] = 0.0f;
    cam.forward[0] = 1.0f;
    cam.forward[1] = 0.0f;
    cam.forward[2] = 0.0f;
    cam.right[0] = 0.0f;
    cam.right[1] = -1.0f;
    cam.right[2] = 0.0f;
    cam.up[0] = 0.0f;
    cam.up[1] = 0.0f;
    cam.up[2] = 1.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 1.0f;
    cam.viewportWidth = 1000.0f;
    cam.viewportHeight = 1000.0f;
    cam.visibleMinX = 0.0f;
    cam.visibleMinY = minY;
    cam.visibleMaxX = panelLeft;
    cam.visibleMaxY = 1000.0f;
    return cam;
}

void PopulateMarqueeTestLights(std::vector<EditorLight> &mapLights,
                               std::vector<EditorLight> &customLights)
{
    // At x = 100 forward, screenX = 500 - 5*y and screenY = 500 - 5*z.
    mapLights.push_back(MakeTestLight({ 100.0f, 20.0f, 0.0f, 300.0f }));
    mapLights.push_back(
        MakeTestLight({ 100.0f, -20.0f, -10.0f, 500.0f, 24.0f, 1.0f, 0.0f, 0.0f, 1, false }));
    mapLights.push_back(MakeTestLight({ 100.0f, -60.0f, 0.0f, 400.0f }));
    mapLights.push_back(MakeTestLight({ -50.0f, 0.0f, 0.0f, 200.0f }));
    mapLights.push_back(MakeTestLight({ 100.0f, 0.0f, 97.0f, 200.0f }));

    EditorLight offsetLight = MakeTestLight({ 100.0f, 80.0f, 0.0f, 350.0f });
    offsetLight.hasOffset = true;
    offsetLight.offset[1] = -70.0f;
    mapLights.push_back(offsetLight);

    customLights.push_back(MakeTestLight({ 100.0f, 0.0f, 10.0f, 600.0f }));
    customLights.push_back(MakeTestLight({ 100.0f, 80.0f, 0.0f, 600.0f }));
}

bool TestMarqueeVisibilityAndSelection()
{
    const LightProjectionCamera cam = MakeDefaultCam(760.0f, 24.0f);
    std::vector<EditorLight> mapLights;
    std::vector<EditorLight> customLights;
    PopulateMarqueeTestLights(mapLights, customLights);

    if (!Check(!IsMarqueeDragPastThreshold(100.0f, 100.0f, 102.0f, 101.0f),
               "sub-threshold jitter must not trigger marquee") ||
        !Check(IsMarqueeDragPastThreshold(100.0f, 100.0f, 105.0f, 100.0f),
               "drag past threshold must activate marquee"))
    {
        return false;
    }

    const MarqueeLightSelectionResult allVisible = SelectVisibleLightsInMarquee(
        cam, mapLights, customLights, { 999.0f, 999.0f, 0.0f, 0.0f, false, nullptr, nullptr });
    if (!Check(allVisible.mapIndices == std::vector<int32_t>({ 0, 1, 5 }),
               "full-screen marquee must exclude behind-camera, panel-covered, and menu-covered lights") ||
        !Check(allVisible.customIndices == std::vector<int32_t>({ 0, 1 }),
               "full-screen marquee missed visible custom lights"))
    {
        return false;
    }

    const MarqueeLightSelectionResult boxed = SelectVisibleLightsInMarquee(
        cam, mapLights, customLights, { 650.0f, 600.0f, 350.0f, 400.0f, false, nullptr, nullptr });
    if (!Check(boxed.mapIndices == std::vector<int32_t>({ 0, 1, 5 }),
               "tight marquee map selection mismatch") ||
        !Check(boxed.customIndices == std::vector<int32_t>({ 0 }),
               "tight marquee should exclude out-of-box custom light"))
    {
        return false;
    }

    const MarqueeLightSelectionResult added = SelectVisibleLightsInMarquee(
        cam, mapLights, customLights,
        { 50.0f, 450.0f, 150.0f, 550.0f, true, &boxed.mapIndices, &boxed.customIndices });
    if (!Check(added.mapIndices == std::vector<int32_t>({ 0, 1, 5 }),
               "additive marquee altered map indices unexpectedly") ||
        !Check(added.customIndices == std::vector<int32_t>({ 0, 1 }),
               "additive marquee failed to merge new custom index"))
    {
        return false;
    }

    LightProjectionCamera zeroCam;
    const MarqueeLightSelectionResult emptyRes = SelectVisibleLightsInMarquee(
        zeroCam, mapLights, customLights, { 0.0f, 0.0f, 100.0f, 100.0f, false, nullptr, nullptr });
    return Check(emptyRes.mapIndices.empty() && emptyRes.customIndices.empty(),
                 "zero viewport camera should return empty marquee selection");
}

EditorScene MakeTwoLeafTestScene()
{
    EditorScene scene;
    EditorBspNode root{};
    root.normal[0] = 1.0f;
    root.distance = 0.0f;
    root.children[0] = -1;
    root.children[1] = -2;
    scene.nodes.push_back(root);
    scene.worldClusters.numLeafs = 2;
    scene.worldClusters.leafCluster = { 2u, 1u };
    scene.worldClusters.contents = { -2, 0 };
    return scene;
}

bool VerifyInitialAggregateSpatialAndCone(const MultiLightAggregate &agg)
{
    const bool spatialOk = !agg.mixedSpot && agg.spot &&
                           agg.mixedPositionAxes == (0x1u | 0x4u) && agg.mixedDirectionAxes == 0u;
    return Check(spatialOk, "spot/position/direction mixed state mismatch") &&
           Check(!agg.mixedAngleInner && agg.mixedAngleOuter,
                 "angle_inner equal / angle_outer mixed mismatch");
}

bool VerifyInitialMixedAggregate(const MultiLightAggregate &agg)
{
    const bool flagsOk = agg.count == 2 && agg.allCustom && agg.anySpot;
    const bool enabledRadiusOk =
        !agg.mixedEnabled && agg.enabled && !agg.mixedRadius && Near(agg.radiusUnits, 16.0f);
    if (!Check(flagsOk && enabledRadiusOk, "initial flags/enabled/radius mismatch") ||
        !Check(agg.mixedIntensity && agg.mixedColor && agg.mixedStyle,
               "differing radiometry/style must be mixed"))
    {
        return false;
    }
    return VerifyInitialAggregateSpatialAndCone(agg);
}

bool VerifyBatchIntensityOverwrite(EditorLight &a, EditorLight &b)
{
    std::vector<const EditorLight *> cPtrs = { &a, &b };
    std::vector<bool> customFlags = { true, true };
    std::vector<EditorLight *> mPtrs = { &a, &b };

    ApplyBatchLightIntensity(mPtrs, 450.0f);
    if (!Check(Near(a.intensity, 450.0f) && Near(b.intensity, 450.0f),
               "batch intensity failed to overwrite both") ||
        !Check(!Near(a.tint[0], b.tint[0]) && Near(a.position[0], 10.0f) &&
                   Near(b.position[0], 30.0f),
               "batch intensity clobbered unrelated color/origin"))
    {
        return false;
    }

    const MultiLightAggregate agg = AggregateMultiLightState(cPtrs, &customFlags);
    return Check(!agg.mixedIntensity && Near(agg.intensity, 450.0f),
                 "intensity must become unmixed after batch set") &&
           Check(agg.mixedColor && agg.mixedStyle && agg.mixedPositionAxes == 0x5u &&
                     agg.mixedAngleOuter,
                 "other mixed flags disappeared prematurely");
}

bool VerifyBatchIntensityAndOrigin(EditorScene &scene, EditorLight &a, EditorLight &b)
{
    if (!VerifyBatchIntensityOverwrite(a, b))
    {
        return false;
    }
    std::vector<EditorLight *> mPtrs = { &a, &b };
    const float newPos[3] = { -20.0f, 999.0f, 999.0f };
    ApplyBatchLightOrigin(scene, mPtrs, 0x1u, newPos);
    const bool keptX = Near(a.position[0], -20.0f) && Near(b.position[0], -20.0f);
    const bool keptYZ = Near(a.position[1], 50.0f) && Near(b.position[1], 50.0f) &&
                        Near(a.position[2], 100.0f) && Near(b.position[2], 200.0f);
    return Check(keptX && keptYZ, "axis-masked origin X edit overwrote unrelated axes") &&
           Check(a.cluster == 1u && b.cluster == 1u,
                 "batch origin edit failed to re-resolve BSP cluster");
}

bool VerifyBatchTintStyleAndCone(EditorLight &a, EditorLight &b)
{
    std::vector<const EditorLight *> cPtrs = { &a, &b };
    std::vector<bool> customFlags = { true, true };
    std::vector<EditorLight *> mPtrs = { &a, &b };

    const float newTint[3] = { 0.25f, 0.50f, 0.75f };
    ApplyBatchLightTint(mPtrs, newTint);
    ApplyBatchLightEnabled(mPtrs, false);
    ApplyBatchLightStyle(mPtrs, 7);
    ApplyBatchLightAngleOuter(mPtrs, 60.0f);
    const MultiLightAggregate agg = AggregateMultiLightState(cPtrs, &customFlags);
    const bool converged =
        !agg.mixedColor && !agg.mixedEnabled && !agg.mixedStyle && !agg.mixedAngleOuter;
    const bool radianceOk = Near(a.color[1], 450.0f * kEditorLightIntensityScale * 0.5f) &&
                            Near(b.color[2], 450.0f * kEditorLightIntensityScale * 0.75f);
    return Check(converged, "batch color/enabled/style/angleOuter did not converge") &&
           Check(radianceOk, "batch tint did not recompute radiance using intensity scale");
}

bool VerifyEmitterShaftConvergence(const MultiLightAggregate &agg)
{
    const bool shaftsOk = !agg.mixedLightShafts && agg.lightShafts &&
                          !agg.mixedLightShaftsPower && Near(agg.lightShaftsPower, 2.5f);
    const bool distFalloffOk = !agg.mixedLightShaftsDistance &&
                               Near(agg.lightShaftsDistance, 512.0f) &&
                               !agg.mixedLightShaftsFalloff && Near(agg.lightShaftsFalloff, 1.75f);
    return Check(shaftsOk, "batch light_shafts/power failed to converge") &&
           Check(distFalloffOk, "batch shafts distance/falloff failed to converge") &&
           Check(!agg.mixedForceRasterize && agg.forceRasterize,
                 "batch forceRasterize failed to converge");
}

bool VerifyEmitterConvergenceFromDirectLights(EditorLight &a, EditorLight &b)
{
    a.emitterUniqueID = 101u;
    b.emitterUniqueID = 202u;
    std::vector<const EditorLight *> cPtrs = { &a, &b };
    std::vector<bool> emitterCustomFlags = { false, false };
    const MultiLightAggregate agg = AggregateMultiLightState(cPtrs, &emitterCustomFlags);

    const bool emitterMetaOk = agg.allEmitters && !agg.allCustom && agg.emitterCount == 2;
    const bool radiusOk = !agg.mixedRadius && Near(agg.radiusUnits, 32.0f);
    const bool coneOk =
        !agg.mixedSpot && !agg.spot && !agg.mixedAngleInner && Near(agg.angleInner, 22.0f);
    return Check(emitterMetaOk && radiusOk, "allEmitters flags or batch radius mismatch") &&
           Check(coneOk, "batch spot/angleInner failed to converge") &&
           VerifyEmitterShaftConvergence(agg);
}

bool VerifyAxisOffsetAndEmitterOverrides(EditorScene &scene, EditorLight &a, EditorLight &b)
{
    std::vector<const EditorLight *> cPtrs = { &a, &b };
    std::vector<EditorLight *> mPtrs = { &a, &b };
    const float newPos[3] = { -20.0f, 999.0f, 999.0f };
    const float batchOffset[3] = { -15.0f, 5.0f, -2.0f };
    ApplyBatchLightOrigin(scene, mPtrs, 0x1u, newPos);
    ApplyBatchLightHasOffset(scene, mPtrs, true);
    ApplyBatchLightOffset(scene, mPtrs, 0x2u, batchOffset);
    const bool offOk = a.hasOffset && b.hasOffset && Near(a.offset[1], 5.0f) &&
                       Near(b.offset[1], 5.0f) && Near(a.offset[0], 0.0f) && Near(b.offset[2], 0.0f);
    if (!Check(offOk, "axis-masked batch offset mutated unedited axes"))
    {
        return false;
    }

    const float batchDir[3] = { 0.0f, 1.0f, 0.0f };
    ApplyBatchLightDirection(mPtrs, 0x7u, batchDir);
    ApplyBatchLightAngleInner(mPtrs, 22.0f);
    ApplyBatchLightRadiusUnits(mPtrs, 32.0f);
    ApplyBatchLightShafts(mPtrs, true);
    ApplyBatchLightShaftsPower(mPtrs, 2.5f);
    ApplyBatchLightShaftsDistance(mPtrs, 512.0f);
    ApplyBatchLightShaftsFalloff(mPtrs, 1.75f);
    ApplyBatchLightForceRasterize(mPtrs, true);
    ApplyBatchLightSpot(mPtrs, false);

    if (!VerifyEmitterConvergenceFromDirectLights(a, b))
    {
        return false;
    }

    a.emitterUniqueID = 0u;
    std::vector<bool> mixedSourceFlags = { false, true };
    const MultiLightAggregate mixedSrc = AggregateMultiLightState(cPtrs, &mixedSourceFlags);
    return Check(!mixedSrc.allCustom && !mixedSrc.allEmitters && mixedSrc.mapEntityCount == 1 &&
                     mixedSrc.customCount == 1,
                 "mixed map+custom source counters incorrect");
}

bool TestMixedAggregationAndBatchOverwrite()
{
    EditorScene scene = MakeTwoLeafTestScene();
    EditorLight a =
        MakeTestLight({ 10.0f, 50.0f, 100.0f, 300.0f, 16.0f, 1.0f, 0.5f, 0.2f, 2, true });
    EditorLight b =
        MakeTestLight({ 30.0f, 50.0f, 200.0f, 600.0f, 16.0f, 0.2f, 0.8f, 1.0f, 5, true });
    a.spot = true;
    b.spot = true;
    a.direction[0] = 1.0f;
    b.direction[0] = 1.0f;
    a.angleInner = 10.0f;
    a.angleOuter = 30.0f;
    b.angleInner = 10.0f;
    b.angleOuter = 45.0f;

    std::vector<const EditorLight *> cPtrs = { &a, &b };
    std::vector<bool> customFlags = { true, true };
    if (!VerifyInitialMixedAggregate(AggregateMultiLightState(cPtrs, &customFlags)) ||
        !VerifyBatchIntensityAndOrigin(scene, a, b) ||
        !VerifyBatchTintStyleAndCone(a, b) ||
        !VerifyAxisOffsetAndEmitterOverrides(scene, a, b))
    {
        return false;
    }

    EditorEmitterLightOverride ov1;
    ov1.name = "flame.mdl";
    ov1.radius = 0.5f;
    ov1.intensity = 1.0f;
    ov1.offset[2] = 4.0f;
    EditorEmitterLightOverride ov2 = ov1;
    ov2.intensity = 3.0f;
    ov2.style = 4;
    ov2.hasStyle = true;
    const MultiEmitterAggregate eAgg = AggregateMultiEmitterOverrides({ ov1, ov2 });
    return Check(!eAgg.mixedRadius && eAgg.mixedIntensity && eAgg.mixedStyle &&
                     eAgg.mixedOffsetAxes == 0u,
                 "emitter multi-override aggregation mismatch");
}

bool ContainsColoredTextVertex(const ImDrawData *drawData, uint32_t expectedRgba)
{
    if (drawData == nullptr)
    {
        return false;
    }
    for (int i = 0; i < drawData->CmdListsCount; ++i)
    {
        const ImDrawList *dl = drawData->CmdLists[i];
        for (int v = 0; v < dl->VtxBuffer.Size; ++v)
        {
            if (dl->VtxBuffer[v].col == expectedRgba)
            {
                return true;
            }
        }
    }
    return false;
}

void CountQuestionGlyphMatches(const ImDrawData *drawData, const ImFontGlyph *qGlyph,
                               uint32_t expectedColor, int &outMatches, int &outGrayMatches)
{
    const uint32_t swatchGray = IM_COL32(170, 178, 190, 255);
    for (int i = 0; i < drawData->CmdListsCount; ++i)
    {
        const ImDrawList *dl = drawData->CmdLists[i];
        for (int v = 0; v + 3 < dl->VtxBuffer.Size; v++)
        {
            const ImDrawVert &vt = dl->VtxBuffer[v];
            if (std::fabs(vt.uv.x - qGlyph->U0) >= 1e-4f ||
                std::fabs(vt.uv.y - qGlyph->V0) >= 1e-4f)
            {
                continue;
            }
            if (vt.col == expectedColor)
            {
                outMatches++;
                outGrayMatches++;
            }
            else if (vt.col == swatchGray)
            {
                outGrayMatches++;
            }
        }
    }
}

void LogQuestionGlyphVertices(const ImDrawData *drawData, const ImFontGlyph *qGlyph)
{
    for (int i = 0; i < drawData->CmdListsCount; ++i)
    {
        const ImDrawList *dl = drawData->CmdLists[i];
        for (int v = 0; v + 3 < dl->VtxBuffer.Size; v++)
        {
            const ImDrawVert &vt = dl->VtxBuffer[v];
            if (std::fabs(vt.uv.x - qGlyph->U0) < 1e-4f &&
                std::fabs(vt.uv.y - qGlyph->V0) < 1e-4f)
            {
                std::fprintf(stderr, "  list=%d v=%d col=0x%08x pos=(%.1f,%.1f)\n", i, v, vt.col,
                             vt.pos.x, vt.pos.y);
            }
        }
    }
}

bool FindQuestionGlyphInDrawData(const ImDrawData *drawData, ImFontAtlas *atlas,
                                 uint32_t expectedColor)
{
    if (drawData == nullptr || atlas == nullptr)
    {
        return false;
    }
    ImFont *font = ImGui::GetFont();
    const ImFontBaked *baked = font->GetFontBaked(ImGui::GetFontSize());
    const ImFontGlyph *qGlyph =
        baked != nullptr ? const_cast<ImFontBaked *>(baked)->FindGlyphNoFallback('?') : nullptr;
    if (qGlyph == nullptr)
    {
        return false;
    }

    int matches = 0;
    int grayMatches = 0;
    CountQuestionGlyphMatches(drawData, qGlyph, expectedColor, matches, grayMatches);

    // 8 mixed "?" controls total (checkbox, sliderF, sliderI, combo, swatch, hex, X, Z); Y unmixed.
    if (matches < 7 || grayMatches != 8)
    {
        std::fprintf(
            stderr,
            "FindQuestionGlyphInDrawData: matches=%d (<7), grayMatches=%d (!=8), expectedCol=0x%08x\n",
            matches, grayMatches, expectedColor);
        LogQuestionGlyphVertices(drawData, qGlyph);
    }
    return matches >= 7 && grayMatches == 8;
}

bool TestEmitterMixedAggregationAndEdgeCases()
{
    std::vector<EditorEmitterLightOverride> overrides(2);
    overrides[0].name = "flame2";
    overrides[0].groupEdit = true;
    overrides[0].hasRadius = true;
    overrides[0].radius = 0.5f;
    overrides[0].hasIntensity = true;
    overrides[0].intensity = 2.0f;
    overrides[0].hasSpot = true;
    overrides[0].spot = true;
    overrides[0].hasDir = false;
    overrides[0].dir[2] = 1.0f;

    overrides[1].name = "flame2#1";
    overrides[1].groupEdit = false;
    overrides[1].hasRadius = true;
    overrides[1].radius = 1.5f;
    overrides[1].hasIntensity = true;
    overrides[1].intensity = 2.0f;
    overrides[1].hasSpot = true;
    overrides[1].spot = true;
    overrides[1].hasDir = true;
    overrides[1].dir[0] = 1.0f;
    overrides[1].dir[2] = 0.0f;

    const MultiEmitterAggregate agg = AggregateMultiEmitterOverrides(overrides);
    if (!Check(agg.count == 2 && agg.anyGroupEdit && agg.anyInstanceEdit && agg.mixedRadius &&
                   !agg.mixedIntensity && agg.anySpot && !agg.mixedSpot && !agg.mixedDirAxes,
               "mixed groupEdit + instance emitter aggregation mismatch"))
    {
        return false;
    }

    EditorLight mapL{};
    mapL.position[2] = 10.0f;
    mapL.intensity = 100.0f;
    EditorLight custL{};
    custL.position[1] = 50.0f;
    custL.position[2] = 10.0f;
    custL.intensity = 300.0f;
    const std::vector<const EditorLight *> mixedPtrs = { &mapL, &custL };
    const std::vector<bool> isCustom = { false, true };
    const MultiLightAggregate lagg = AggregateMultiLightState(mixedPtrs, &isCustom);
    return Check(!lagg.allCustom && lagg.mapEntityCount == 1 && lagg.customCount == 1 &&
                     lagg.mixedPositionAxes == 0x2u && lagg.mixedIntensity,
                 "mixed map + custom light aggregation mismatch");
}

bool VerifyGroupEditOverrideDirHandlers()
{
    EditorEmitterLightOverride groupOv;
    groupOv.name = "torch_group";
    groupOv.groupEdit = true;
    groupOv.spot = true;
    groupOv.hasDir = false;
    groupOv.dir[0] = 0.0f;
    groupOv.dir[1] = 0.0f;
    groupOv.dir[2] = 1.0f;

    EditorEmitterLightOverride instOv = groupOv;
    instOv.name = "torch_group#1";
    instOv.groupEdit = false;

    const float axisEditDir[3] = { 1.0f, 0.0f, 0.0f };
    ApplyEmitterDirectionAxes(groupOv, 0x1u, axisEditDir);
    ApplyEmitterDirectionAxes(instOv, 0x1u, axisEditDir);
    const bool groupPreservedAfterAxis =
        !groupOv.hasDir && Near(groupOv.dir[0], 0.0f) && Near(groupOv.dir[2], 1.0f);
    const bool instUpdatedAfterAxis =
        instOv.hasDir && Near(instOv.dir[0], std::sqrt(0.5f)) && Near(instOv.dir[2], std::sqrt(0.5f));
    if (!Check(groupPreservedAfterAxis, "axis direction edit modified groupEdit emitter override") ||
        !Check(instUpdatedAfterAxis, "axis direction edit failed to update instance emitter override"))
    {
        return false;
    }

    const float aimDir[3] = { 0.0f, -1.0f, 0.0f };
    ApplyEmitterAimDirection(groupOv, aimDir);
    ApplyEmitterAimDirection(instOv, aimDir);
    const bool groupPreservedAfterAim = !groupOv.hasDir && Near(groupOv.dir[2], 1.0f);
    const bool instUpdatedAfterAim =
        instOv.hasDir && Near(instOv.dir[1], -1.0f) && Near(instOv.dir[2], 0.0f);
    return Check(groupPreservedAfterAim, "camera aim modified groupEdit emitter override") &&
           Check(instUpdatedAfterAim, "camera aim failed to update instance emitter override");
}

bool TestGroupEditEmitterDirPreservation()
{
    EditorLight mapLight = MakeTestLight({ 0.0f, 0.0f, 0.0f });
    mapLight.spot = true;
    mapLight.direction[0] = 0.0f;
    mapLight.direction[1] = 1.0f;
    mapLight.direction[2] = 0.0f;

    EditorLight groupEmitter = MakeTestLight({ 10.0f, 0.0f, 0.0f });
    groupEmitter.emitterUniqueID = 10u;
    groupEmitter.groupEdit = true;
    groupEmitter.spot = true;
    groupEmitter.direction[0] = 0.0f;
    groupEmitter.direction[1] = 0.0f;
    groupEmitter.direction[2] = 1.0f;

    EditorLight instEmitter = MakeTestLight({ 20.0f, 0.0f, 0.0f });
    instEmitter.emitterUniqueID = 20u;
    instEmitter.groupEdit = false;
    instEmitter.spot = true;
    instEmitter.direction[0] = 0.0f;
    instEmitter.direction[1] = 1.0f;
    instEmitter.direction[2] = 0.0f;

    const std::vector<const EditorLight *> ptrs = { &mapLight, &groupEmitter, &instEmitter };
    const std::vector<bool> isCustom = { false, false, false };
    const MultiLightAggregate agg = AggregateMultiLightState(ptrs, &isCustom);
    const bool aggOk = !agg.allEmitters && agg.emitterCount == 2 && agg.mapEntityCount == 1 &&
                       agg.mixedDirectionAxes == 0u && Near(agg.direction[1], 1.0f);
    return Check(aggOk, "groupEdit emitter direction polluted mixed-light direction aggregation") &&
           VerifyGroupEditOverrideDirHandlers();
}

bool TestMixedStyleAggregationAndSteadyVsNone()
{
    EditorLight mapSteady = MakeTestLight({ 0.0f, 0.0f, 0.0f });
    mapSteady.style = 0;
    mapSteady.hasStyle = true;

    EditorLight customSteady = MakeTestLight({ 10.0f, 0.0f, 0.0f });
    customSteady.style = 0;
    customSteady.hasStyle = true;

    EditorLight emitterSteady = MakeTestLight({ 20.0f, 0.0f, 0.0f });
    emitterSteady.emitterUniqueID = 1u;
    emitterSteady.style = 0;
    emitterSteady.hasStyle = true;

    EditorLight emitterNone = MakeTestLight({ 30.0f, 0.0f, 0.0f });
    emitterNone.emitterUniqueID = 2u;
    emitterNone.style = 0;
    emitterNone.hasStyle = false;

    const std::vector<bool> flags3 = { false, true, false };
    const MultiLightAggregate steadyAgg =
        AggregateMultiLightState({ &mapSteady, &customSteady, &emitterSteady }, &flags3);
    if (!Check(!steadyAgg.mixedStyle && steadyAgg.styleIndex == 1 && steadyAgg.style == 0,
               "steady direct lights + steady emitter must aggregate to styleIndex=1 (steady)"))
    {
        return false;
    }

    const std::vector<bool> flags2 = { false, false };
    const MultiLightAggregate mixedAgg =
        AggregateMultiLightState({ &mapSteady, &emitterNone }, &flags2);
    if (!Check(mixedAgg.mixedStyle && mixedAgg.styleIndex == 1,
               "steady direct light + NONE emitter must flag mixedStyle"))
    {
        return false;
    }

    const MultiLightAggregate allNoneAgg =
        AggregateMultiLightState({ &emitterNone, &emitterNone }, &flags2);
    if (!Check(!allNoneAgg.mixedStyle && allNoneAgg.styleIndex == 0 && allNoneAgg.style == -1,
               "two NONE emitters must aggregate to styleIndex=0 (NONE)"))
    {
        return false;
    }

    EditorEmitterLightOverride ovSteady;
    ovSteady.name = "flame_steady";
    ovSteady.hasStyle = false;
    ovSteady.style = 4;
    ApplyEmitterStyleIndex(ovSteady, 1); // 1 == "steady" (style 0)
    if (!Check(ovSteady.hasStyle && ovSteady.style == 0,
               "assigning steady (index 1) must set hasStyle=true and style=0"))
    {
        return false;
    }

    EditorEmitterLightOverride ovNone = ovSteady;
    ovNone.name = "flame_none";
    ovNone.hasRadius = true;
    ovNone.radius = 0.75f;
    ApplyEmitterStyleIndex(ovNone, 0); // 0 == "NONE"
    if (!Check(!ovNone.hasStyle && ovNone.style == 0,
               "assigning NONE (index 0) must clear hasStyle=false"))
    {
        return false;
    }

    const std::string yamlBlock = RenderEmitterLightsBlock({ ovSteady, ovNone });
    const size_t nonePos = yamlBlock.find("- name: flame_none");
    return Check(yamlBlock.find("light_style: steady") != std::string::npos,
                 "steady emitter must serialize light_style: steady") &&
           Check(nonePos != std::string::npos &&
                     yamlBlock.find("light_style:", nonePos) == std::string::npos,
                 "NONE emitter must omit light_style when serialized alongside steady emitter");
}

struct ImGuiTestContextGuard
{
    ImGuiContext *ctx = nullptr;
    explicit ImGuiTestContextGuard(ImGuiContext *context) : ctx(context) {}
    ~ImGuiTestContextGuard()
    {
        if (ctx != nullptr)
        {
            ImGui::DestroyContext(ctx);
        }
    }
    ImGuiTestContextGuard(const ImGuiTestContextGuard &) = delete;
    ImGuiTestContextGuard &operator=(const ImGuiTestContextGuard &) = delete;
};

struct MixedWidgetHarness
{
    bool chkVal = false;
    float slFloatVal = 300.0f;
    int32_t slIntVal = 3;
    int32_t cmbVal = 0;
    float colorVal[3] = { 1.0f, 1.0f, 1.0f };
    float vecVal[3] = { 10.0f, 20.0f, 30.0f };
    uint8_t editedMask = 0;

    ImVec2 chkMin{};
    ImVec2 chkMax{};
    ImVec2 slFMin{};
    ImVec2 slFMax{};
    ImVec2 slIMin{};
    ImVec2 slIMax{};
    ImVec2 cmbMin{};
    ImVec2 cmbMax{};
    ImVec2 hexMin{};
    ImVec2 hexMax{};
    ImVec2 vecZMin{};
    ImVec2 vecZMax{};

    bool chkEdited = false;
    bool slFloatEdited = false;
    bool slIntEdited = false;
    bool cmbEdited = false;
    bool colorEdited = false;
    bool vecEdited = false;

    static EditorGuiRowOpts MakeMixedRowOpts(const char *rectName,
                                             std::function<void(const char *)> logFn,
                                             uint8_t mixedAxisMask = 0,
                                             uint8_t *editedAxisMask = nullptr)
    {
        EditorGuiRowOpts opts{};
        opts.logRect = std::move(logFn);
        opts.rectName = rectName;
        opts.mixed = true;
        opts.mixedAxisMask = mixedAxisMask;
        opts.editedAxisMask = editedAxisMask;
        return opts;
    }

    void RenderFrame()
    {
        static constexpr const char *kComboItems[] = { "steady", "flicker", "pulse" };
        chkEdited = false;
        slFloatEdited = false;
        slIntEdited = false;
        cmbEdited = false;
        colorEdited = false;
        vecEdited = false;
        editedMask = 0;

        ImGui::NewFrame();
        EditorGuiBeginPanel("LIGHT EDITOR", 1280.0f, 720.0f);

        chkEdited = EditorGuiCheckbox(
            "enabled", &chkVal,
            MakeMixedRowOpts("chk", [&](const char *) {
                chkMin = ImGui::GetItemRectMin();
                chkMax = ImGui::GetItemRectMax();
            }));
        EditorGuiRowOpts slFOpts = MakeMixedRowOpts("slF", [&](const char *) {
            slFMin = ImGui::GetItemRectMin();
            slFMax = ImGui::GetItemRectMax();
        });
        slFOpts.format = "%.0f";
        slFloatEdited = EditorGuiSliderFloat("light", &slFloatVal, 0.0f, 2000.0f, slFOpts);

        EditorGuiRowOpts slIOpts = MakeMixedRowOpts("slI", [&](const char *) {
            slIMin = ImGui::GetItemRectMin();
            slIMax = ImGui::GetItemRectMax();
        });
        slIOpts.format = "%d";
        slIntEdited = EditorGuiSliderInt("style_i", &slIntVal, 0, 10, slIOpts);

        cmbEdited = EditorGuiCombo(
            "style", &cmbVal, kComboItems, 3,
            MakeMixedRowOpts("cmb", [&](const char *) {
                cmbMin = ImGui::GetItemRectMin();
                cmbMax = ImGui::GetItemRectMax();
            }));
        colorEdited = EditorGuiColorHex(
            "color", colorVal,
            MakeMixedRowOpts("hex", [&](const char *) {
                hexMin = ImGui::GetItemRectMin();
                hexMax = ImGui::GetItemRectMax();
            }));
        vecEdited = EditorGuiVec3Input(
            "origin", vecVal, 2.0f,
            MakeMixedRowOpts(
                "vecZ",
                [&](const char *) {
                    vecZMin = ImGui::GetItemRectMin();
                    vecZMax = ImGui::GetItemRectMax();
                },
                0x5u, &editedMask));

        EditorGuiEndPanel();
        ImGui::Render();
    }

    void ClickAt(ImGuiIO &io, float x, float y, bool *outEditedOnDown = nullptr,
                 const bool *watchedFlag = nullptr)
    {
        io.AddMousePosEvent(x, y);
        RenderFrame();
        io.AddMouseButtonEvent(0, true);
        RenderFrame();
        if (outEditedOnDown != nullptr && watchedFlag != nullptr)
        {
            *outEditedOnDown = *watchedFlag;
        }
        io.AddMouseButtonEvent(0, false);
        RenderFrame();
    }
};

bool VerifyMixedGlyphsAndHover(MixedWidgetHarness &h, ImGuiIO &io)
{
    h.RenderFrame();
    const uint32_t expectedGray = IM_COL32(148, 156, 168, 255);
    const bool hasGrayGlyphs =
        ContainsColoredTextVertex(ImGui::GetDrawData(), expectedGray) &&
        FindQuestionGlyphInDrawData(ImGui::GetDrawData(), io.Fonts, expectedGray);
    if (!Check(hasGrayGlyphs, "EditorGui mixed widgets did not emit gray '?' glyphs into ImDrawList"))
    {
        return false;
    }

    io.AddMousePosEvent(h.slFMin.x + (h.slFMax.x - h.slFMin.x) * 0.5f,
                        (h.slFMin.y + h.slFMax.y) * 0.5f);
    h.RenderFrame();
    return Check(!h.chkEdited && !h.slFloatEdited && !h.slIntEdited && !h.cmbEdited &&
                     !h.colorEdited && !h.vecEdited && Near(h.slFloatVal, 300.0f),
                 "hovering mixed '?' widgets triggered spurious edit");
}

bool VerifyMixedCheckboxAndSliders(MixedWidgetHarness &h, ImGuiIO &io)
{
    h.ClickAt(io, (h.chkMin.x + h.chkMax.x) * 0.5f, (h.chkMin.y + h.chkMax.y) * 0.5f);
    if (!Check(h.chkEdited && h.chkVal, "clicking mixed '?' checkbox must apply checked=true"))
    {
        return false;
    }

    bool slFEditedDown = false;
    h.ClickAt(io, h.slFMin.x + (h.slFMax.x - h.slFMin.x) * 0.75f,
              (h.slFMin.y + h.slFMax.y) * 0.5f, &slFEditedDown, &h.slFloatEdited);
    if (!Check((slFEditedDown || h.slFloatEdited) && h.slFloatVal > 1000.0f,
               "clicking mixed '?' SliderFloat did not update value"))
    {
        return false;
    }

    bool slIMidEditedDown = false;
    h.ClickAt(io, h.slIMin.x + (h.slIMax.x - h.slIMin.x) * 0.50f,
              (h.slIMin.y + h.slIMax.y) * 0.5f, &slIMidEditedDown, &h.slIntEdited);
    if (!Check((slIMidEditedDown || h.slIntEdited) && h.slIntVal == 5,
               "clicking mixed '?' SliderInt at exact midpoint failed to emit edit"))
    {
        return false;
    }

    bool slIEditedDown = false;
    h.ClickAt(io, h.slIMin.x + (h.slIMax.x - h.slIMin.x) * 0.80f,
              (h.slIMin.y + h.slIMax.y) * 0.5f, &slIEditedDown, &h.slIntEdited);
    return Check((slIEditedDown || h.slIntEdited) && h.slIntVal >= 7,
                 "clicking mixed '?' SliderInt did not update value");
}

bool VerifyMixedHexAndCombo(MixedWidgetHarness &h, ImGuiIO &io)
{
    h.ClickAt(io, (h.hexMin.x + h.hexMax.x) * 0.5f, (h.hexMin.y + h.hexMax.y) * 0.5f);
    io.AddInputCharactersUTF8("FF0000");
    h.RenderFrame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    h.RenderFrame();
    const bool hexCommitted = h.colorEdited;
    io.AddKeyEvent(ImGuiKey_Enter, false);
    h.RenderFrame();
    if (!Check((hexCommitted || h.colorEdited) && Near(h.colorVal[0], 1.0f) &&
                   Near(h.colorVal[1], 0.0f) && Near(h.colorVal[2], 0.0f),
               "typing FF0000 + Enter into mixed '?' ColorHex failed to commit"))
    {
        return false;
    }

    const float cmbMidX = (h.cmbMin.x + h.cmbMax.x) * 0.5f;
    const float cmbMidY = (h.cmbMin.y + h.cmbMax.y) * 0.5f;
    const float itemH = (h.cmbMax.y - h.cmbMin.y);

    h.ClickAt(io, cmbMidX, cmbMidY);
    bool cmbEditedOnClick = false;
    h.ClickAt(io, cmbMidX, h.cmbMax.y + itemH * 1.25f, &cmbEditedOnClick, &h.cmbEdited);
    if (!Check((cmbEditedOnClick || h.cmbEdited) && h.cmbVal == 1,
               "selecting item 1 from mixed '?' Combo did not apply value=1"))
    {
        return false;
    }

    h.ClickAt(io, cmbMidX, cmbMidY);
    bool cmbEditedSameFirstVal = false;
    h.ClickAt(io, cmbMidX, h.cmbMax.y + itemH * 1.25f, &cmbEditedSameFirstVal, &h.cmbEdited);
    return Check((cmbEditedSameFirstVal || h.cmbEdited) && h.cmbVal == 1,
                 "selecting first light's existing value from mixed '?' Combo failed to emit batch edit");
}

bool VerifyMixedVec3PartialEdit(MixedWidgetHarness &h, ImGuiIO &io)
{
    const ImVec2 zCenter((h.vecZMin.x + h.vecZMax.x) * 0.5f,
                         (h.vecZMin.y + h.vecZMax.y) * 0.5f);
    io.AddMousePosEvent(zCenter.x, zCenter.y);
    h.RenderFrame();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddMouseButtonEvent(0, true);
    h.RenderFrame();
    io.AddMouseButtonEvent(0, false);
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    h.RenderFrame();
    io.AddKeyEvent(ImGuiKey_Enter, true);
    h.RenderFrame();
    const bool ctrlEnterEdited = h.vecEdited;
    const uint8_t ctrlEnterMask = h.editedMask;
    io.AddKeyEvent(ImGuiKey_Enter, false);
    h.RenderFrame();
    if (!Check(ctrlEnterEdited && ctrlEnterMask == 0x4u && Near(h.vecVal[2], 30.0f),
               "Ctrl+Click + Enter keeping first-light value on mixed '?' Vec3 failed to emit"))
    {
        return false;
    }

    io.DeltaTime = 0.5f;
    h.RenderFrame();
    io.DeltaTime = 1.0f / 60.0f;

    io.AddMousePosEvent(zCenter.x, zCenter.y);
    h.RenderFrame();
    io.AddMouseButtonEvent(0, true);
    h.RenderFrame();
    io.AddMousePosEvent(zCenter.x + 50.0f, zCenter.y);
    h.RenderFrame();
    const bool vecEditedDuringDrag = h.vecEdited;
    const uint8_t maskDuringDrag = h.editedMask;
    io.AddMouseButtonEvent(0, false);
    h.RenderFrame();

    return Check((vecEditedDuringDrag || h.vecEdited) && maskDuringDrag == 0x4u &&
                     Near(h.vecVal[0], 10.0f) && Near(h.vecVal[1], 20.0f) &&
                     !Near(h.vecVal[2], 30.0f),
                 "dragging mixed '?' Vec3 Z axis failed to isolate Z edit or clobbered X/Y");
}

bool TestImGuiMixedQuestionRenderingAndEdit()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    EditorGuiApplyStyle(1280.0f, 720.0f);

    MixedWidgetHarness h;
    return VerifyMixedGlyphsAndHover(h, io) && VerifyMixedCheckboxAndSliders(h, io) &&
           VerifyMixedHexAndCombo(h, io) && VerifyMixedVec3PartialEdit(h, io);
}

bool VerifyNoOpDirectionMutationAndStyleGate()
{
    EditorEmitterLightOverride groupOv;
    groupOv.name = "textures/sfx/torch";
    groupOv.groupEdit = true;
    groupOv.spot = true;
    groupOv.hasSpot = true;
    groupOv.dir[0] = 0.0f;
    groupOv.dir[1] = 1.0f;
    groupOv.dir[2] = 0.0f;
    const EditorEmitterLightOverride beforeGroup = groupOv;

    const float newDir[3] = { 0.0f, 0.0f, -1.0f };
    ApplyEmitterDirectionAxes(groupOv, 0x7u, newDir);
    if (!(groupOv == beforeGroup) || groupOv.hasDir)
    {
        return false;
    }
    ApplyEmitterAimDirection(groupOv, newDir);
    if (!(groupOv == beforeGroup) || groupOv.hasDir)
    {
        return false;
    }

    EditorEmitterLightOverride instOv = beforeGroup;
    instOv.groupEdit = false;
    const EditorEmitterLightOverride beforeInst = instOv;
    ApplyEmitterStyleIndex(instOv, 0);
    if (!(instOv == beforeInst))
    {
        return false;
    }
    ApplyEmitterStyleIndex(instOv, 1);
    if (instOv == beforeInst || !instOv.hasStyle || instOv.style != 0)
    {
        return false;
    }
    ApplyEmitterAimDirection(instOv, newDir);
    return instOv.hasDir && std::fabs(instOv.dir[2] + 1.0f) < 1e-4f;
}

bool VerifyEmitterResetAfterGroupToggleAndAlias()
{
    EditorEmitterLightOverride inst10;
    inst10.name = "sfx/flame2#10";
    inst10.groupEdit = false;
    inst10.hasIntensity = true;
    inst10.intensity = 3.5f;

    EditorEmitterLightOverride inst11;
    inst11.name = "sfx/flame2#11";
    inst11.groupEdit = false;
    inst11.hasIntensity = true;
    inst11.intensity = 4.0f;

    const std::vector<EditorEmitterLightOverride> baseline = { inst10, inst11 };

    EditorEmitterLightOverride other;
    other.name = "textures/sfx/torch";
    other.groupEdit = true;
    other.hasIntensity = true;
    other.intensity = 9.0f;
    std::vector<EditorEmitterLightOverride> current = { inst11, other };

    if (!ResetSingleEmitterOverride("textures/sfx/flame2.tga", 10u, current, baseline))
    {
        return false;
    }
    const EditorEmitterLightOverride *restored10 = FindEmitterOverrideExact(current, "sfx/flame2#10");
    return restored10 != nullptr && !restored10->groupEdit &&
           std::fabs(restored10->intensity - 3.5f) < 1e-4f &&
           FindEmitterOverrideExact(current, "sfx/flame2#11") != nullptr &&
           FindEmitterOverrideExact(current, "textures/sfx/torch") != nullptr;
}

bool VerifyEmitterResetOrderAndInstanceCleanup()
{
    EditorEmitterLightOverride a;
    a.name = "textures/sfx/flame1#1";
    a.groupEdit = false;
    a.hasIntensity = true;
    a.intensity = 2.0f;

    EditorEmitterLightOverride b;
    b.name = "textures/sfx/flame2#2";
    b.groupEdit = false;
    b.hasIntensity = true;
    b.intensity = 5.0f;

    const std::vector<EditorEmitterLightOverride> baseline = { a, b };
    std::vector<EditorEmitterLightOverride> current = baseline;
    current[0].intensity = 12.0f;

    if (!ResetSingleEmitterOverride("textures/sfx/flame1", 1u, current, baseline) ||
        !(current == baseline) ||
        ResetSingleEmitterOverride("textures/sfx/flame1", 1u, current, baseline))
    {
        return false;
    }

    EditorEmitterLightOverride grp;
    grp.name = "sfx/torch";
    grp.groupEdit = true;
    grp.hasIntensity = true;
    grp.intensity = 2.0f;
    EditorEmitterLightOverride inst = grp;
    inst.name = "textures/sfx/torch#20";
    inst.groupEdit = false;
    inst.intensity = 7.0f;

    const std::vector<EditorEmitterLightOverride> grpBaseline = { grp };
    std::vector<EditorEmitterLightOverride> grpCurrent = { grp, inst };
    return ResetSingleEmitterOverride("textures/sfx/torch", 20u, grpCurrent, grpBaseline) &&
           grpCurrent == grpBaseline;
}

bool VerifyEmitterNameCandidatesAndReset()
{
    std::vector<std::string> cands;
    BuildEmitterOverrideCandidates("textures/SFX/Flame2:42.tga", cands);
    const bool hasCanonical =
        std::find(cands.begin(), cands.end(), "textures/sfx/flame2:42") != cands.end();
    const bool hasShort = std::find(cands.begin(), cands.end(), "sfx/flame2:42") != cands.end();
    const bool hasBase =
        std::find(cands.begin(), cands.end(), "textures/sfx/flame2") != cands.end();
    return NormalizeEmitterNameBase("*12") == "#12" &&
           NormalizeEmitterNameBase("textures/SFX/Flame2.TGA") == "textures/sfx/flame2" &&
           hasCanonical && hasShort && hasBase && VerifyNoOpDirectionMutationAndStyleGate() &&
           VerifyEmitterResetAfterGroupToggleAndAlias() &&
           VerifyEmitterResetOrderAndInstanceCleanup();
}

bool VerifyAssetReadIgnoresDirectory()
{
    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "qray_editor_asset_dir_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);
    std::filesystem::create_directories(root / "default", ec);

    EditorAssetSource assets;
    assets.AddDirectory(root.string());
    std::vector<uint8_t> bytes;
    const bool ok = Check(!assets.Exists("default"), "Exists must return false for a directory") &&
                    Check(!assets.ReadFile("default", bytes) && bytes.empty(),
                          "ReadFile must return false without throwing on a directory");

    std::filesystem::remove_all(root, ec);
    return ok;
}

EditorLevelLight MakeSampleLevelLight(const std::string &className, float x, bool enabled,
                                        bool forceRasterize, bool spot)
{
    EditorLevelLight light;
    light.className = className;
    light.origin[0] = x;
    light.origin[1] = 20.0f;
    light.origin[2] = 64.0f;
    light.color[0] = 0.9f;
    light.color[1] = 0.5f;
    light.color[2] = 0.2f;
    light.radius = 0.5f;
    light.intensity = 2.5f;
    light.spot = spot;
    light.direction[0] = 0.0f;
    light.direction[1] = 0.0f;
    light.direction[2] = -1.0f;
    light.angleInner = 15.0f;
    light.angleOuter = 35.0f;
    light.enabled = enabled;
    light.forceRasterize = forceRasterize;
    return light;
}

bool WriteTextAndLoadDoc(const std::filesystem::path &path, const std::string &text,
                         EditorLevelDocument &doc)
{
    std::string error;
    if (!Check(WriteEditorFile(path.string(), text, error), "WriteEditorFile failed"))
    {
        return false;
    }
    return Check(doc.Load(path.string(), error), "EditorLevelDocument::Load failed");
}

bool VerifyPrimaryStandardLightProps(const EditorLevelLight &light)
{
    if (!Check(light.className == "textures/gothic_light/ironcrosslt2",
               "standard light class mismatch") ||
        !Check(light.forceRasterize && !light.enabled && light.spot,
               "standard light flags mismatch"))
    {
        return false;
    }

    return Check(std::fabs(light.intensity - 2.5f) < 0.01f &&
                     std::fabs(light.color[0] - 0.9f) < 0.01f,
                 "standard light radiometry mismatch");
}

bool VerifyFullStandardAndCustomRead(const EditorLevelDocument::ReadResult &fullRead)
{
    if (!Check(fullRead.hasLights && fullRead.lights.size() == 3,
               "expected 3 saved standard+custom lights on reload") ||
        !VerifyPrimaryStandardLightProps(fullRead.lights[0]))
    {
        return false;
    }

    return Check(fullRead.lights[1].className == "light" && fullRead.lights[1].enabled,
                 "second standard light mismatch") &&
           Check(fullRead.lights[2].className == "custom",
                 "custom light should round-trip class: custom") &&
           Check(HasSavedStandardLightsBlock(fullRead.lights),
                 "full read must have HasSavedStandardLightsBlock == true") &&
           Check(IsSavedStandardLightEntry(fullRead.lights[0]) &&
                     IsSavedStandardLightEntry(fullRead.lights[1]) &&
                     !IsSavedStandardLightEntry(fullRead.lights[2]),
                 "standard+custom entry classification mismatch");
}

bool VerifyPartialStandardAndCustomRead(const EditorLevelDocument::ReadResult &partialRead)
{
    return Check(partialRead.hasLights && partialRead.lights.size() == 2,
                 "expected 2 lights after partial delete") &&
           Check(partialRead.lights[0].className == "textures/gothic_light/ironcrosslt2" &&
                     partialRead.lights[1].className == "custom",
                 "partial standard light deletion should persist across reload") &&
           Check(HasSavedStandardLightsBlock(partialRead.lights) &&
                     IsSavedStandardLightEntry(partialRead.lights[0]) &&
                     !IsSavedStandardLightEntry(partialRead.lights[1]),
                 "partial read classification mismatch");
}

bool VerifyStandardAndCustomRoundTrip(const std::filesystem::path &tempDir)
{
    const std::filesystem::path yamlPath = tempDir / "qray.lights.yaml";
    const std::string seedYaml =
        "q3dm1:\n"
        "  lights:\n"
        "    - origin: 10 20 64\n"
        "      class: textures/gothic_light/ironcrosslt2\n"
        "      custom_note: keep_me\n";

    EditorLevelDocument doc;
    if (!WriteTextAndLoadDoc(yamlPath, seedYaml, doc))
    {
        return false;
    }

    std::vector<EditorLevelLight> lights = {
        MakeSampleLevelLight("textures/gothic_light/ironcrosslt2", 10.0f, false, true, true),
        MakeSampleLevelLight("light", 100.0f, true, false, false),
        MakeSampleLevelLight("custom", 220.0f, true, false, false),
    };

    const std::string merged =
        doc.WriteMerged("q3dm1", EditorLevelSky{}, EditorLevelFog{}, lights, true);
    if (!Check(merged.find("class: custom") != std::string::npos,
               "custom light should serialize class: custom") ||
        !WriteTextAndLoadDoc(yamlPath, merged, doc) ||
        !VerifyFullStandardAndCustomRead(doc.ReadLevel("q3dm1")))
    {
        return false;
    }

    lights.erase(lights.begin() + 1);
    const std::string partialMerged =
        doc.WriteMerged("q3dm1", EditorLevelSky{}, EditorLevelFog{}, lights, true);
    if (!Check(partialMerged.find("custom_note: keep_me") != std::string::npos,
               "unknown light subkey should stay preserved") ||
        !WriteTextAndLoadDoc(yamlPath, partialMerged, doc))
    {
        return false;
    }

    return VerifyPartialStandardAndCustomRead(doc.ReadLevel("q3dm1"));
}

bool VerifyLegacyLightsBlock(const std::filesystem::path &tempDir, EditorLevelDocument &doc)
{
    const std::string legacyYaml =
        "q3dm1:\n"
        "  lights:\n"
        "    - origin: 1 2 3\n"
        "      intensity: 1.5\n"
        "      color: ffffff\n"
        "      enabled: true\n"
        "    - origin: 4 5 6\n"
        "      intensity: 2.0\n"
        "      color: 3366cc\n"
        "      enabled: false\n";
    if (!WriteTextAndLoadDoc(tempDir / "legacy.lights.yaml", legacyYaml, doc))
    {
        return false;
    }

    const EditorLevelDocument::ReadResult legacyRead = doc.ReadLevel("q3dm1");
    if (!Check(legacyRead.hasLights && legacyRead.lights.size() == 2,
               "legacy custom-only lights count mismatch") ||
        !Check(legacyRead.lights[0].className.empty() && legacyRead.lights[1].className.empty(),
               "legacy custom-only lights block should load with empty classNames"))
    {
        return false;
    }

    return Check(!legacyRead.lights[0].forceRasterize && !legacyRead.lights[1].enabled,
                 "legacy light flags mismatch") &&
           Check(!HasSavedStandardLightsBlock(legacyRead.lights),
                 "legacy all-empty className entries must keep HasSavedStandardLightsBlock false") &&
           Check(!IsSavedStandardLightEntry(legacyRead.lights[0]) &&
                     !IsSavedStandardLightEntry(legacyRead.lights[1]),
                 "legacy entries must not classify as standard lights");
}

bool VerifyEmptyLightsAndLegacyRoundTrip(const std::filesystem::path &tempDir)
{
    const std::filesystem::path emptyPath = tempDir / "empty.lights.yaml";
    EditorLevelDocument doc;
    const std::string emptyYaml = doc.WriteMerged("q3dm1", EditorLevelSky{}, EditorLevelFog{}, {}, true);
    if (!Check(emptyYaml.find("lights: []") != std::string::npos,
               "all-deleted level should serialize lights: []") ||
        !WriteTextAndLoadDoc(emptyPath, emptyYaml, doc))
    {
        return false;
    }

    const EditorLevelDocument::ReadResult emptyRead = doc.ReadLevel("q3dm1");
    if (!Check(emptyRead.hasLights && emptyRead.lights.empty(),
               "lights: [] must reload with hasLights == true and 0 lights") ||
        !Check(HasSavedStandardLightsBlock(emptyRead.lights),
               "lights: [] must have HasSavedStandardLightsBlock == true"))
    {
        return false;
    }

    const std::string omitted =
        doc.WriteMerged("q3dm2", EditorLevelSky{}, EditorLevelFog{}, {}, false);
    if (!WriteTextAndLoadDoc(emptyPath, omitted, doc))
    {
        return false;
    }
    const EditorLevelDocument::ReadResult omittedRead = doc.ReadLevel("q3dm2");
    return Check(!omittedRead.hasLights, "omitted empty lights should reload with hasLights == false") &&
           VerifyLegacyLightsBlock(tempDir, doc);
}

bool VerifyCustomOnlyAfterAllStandardDeletedRoundTrip(const std::filesystem::path &tempDir)
{
    const std::filesystem::path customOnlyPath = tempDir / "custom_only.lights.yaml";
    EditorLevelDocument doc;
    const EditorLevelLight customOnly = MakeSampleLevelLight("custom", 320.0f, true, false, false);
    const std::string customOnlyYaml =
        doc.WriteMerged("q3dm3", EditorLevelSky{}, EditorLevelFog{}, { customOnly }, true);
    if (!Check(customOnlyYaml.find("class: custom") != std::string::npos &&
                   customOnlyYaml.find("lights: []") == std::string::npos,
               "0 standard + 1 custom should serialize non-empty lights with class: custom") ||
        !WriteTextAndLoadDoc(customOnlyPath, customOnlyYaml, doc))
    {
        return false;
    }

    const EditorLevelDocument::ReadResult customOnlyRead = doc.ReadLevel("q3dm3");
    if (!Check(customOnlyRead.hasLights && customOnlyRead.lights.size() == 1 &&
                   customOnlyRead.lights[0].className == "custom",
               "0 standard + 1 class: custom entry failed to round-trip") ||
        !Check(HasSavedStandardLightsBlock(customOnlyRead.lights) &&
                   !IsSavedStandardLightEntry(customOnlyRead.lights[0]),
               "0 standard + 1 class: custom entry must keep m_scene.lights empty while loading as custom"))
    {
        return false;
    }

    const EditorLevelLight legacyEntry = MakeSampleLevelLight("", 10.0f, true, false, false);
    const std::vector<EditorLevelLight> mixedLegacyAndCustom = { legacyEntry, customOnly };
    return Check(HasSavedStandardLightsBlock(mixedLegacyAndCustom) &&
                     !IsSavedStandardLightEntry(mixedLegacyAndCustom[0]) &&
                     !IsSavedStandardLightEntry(mixedLegacyAndCustom[1]),
                 "mixed empty + class: custom block classification mismatch");
}

bool VerifyCustomClassCaseAndLegacyUpgrade(const std::filesystem::path &tempDir)
{
    const EditorLevelLight customOnly = MakeSampleLevelLight("custom", 320.0f, true, false, false);
    const std::string sectionText =
        RenderEditorLevelSection("q3dm3", EditorLevelSky{}, EditorLevelFog{}, { customOnly }, true);
    if (!Check(sectionText.find("class: custom") != std::string::npos &&
                   sectionText.find("lights: []") == std::string::npos,
               "RenderEditorLevelSection with 0 standard + 1 custom must emit class: custom"))
    {
        return false;
    }

    EditorLevelDocument doc;
    const std::string mixedCaseYaml =
        "q3dm4:\n"
        "  lights:\n"
        "    - origin: 10 20 64\n"
        "      class: Custom\n"
        "      custom_note: keep_legacy\n"
        "    - origin: 30 40 64\n"
        "      class: CUSTOM\n";
    if (!WriteTextAndLoadDoc(tempDir / "mixed_case_custom.lights.yaml", mixedCaseYaml, doc))
    {
        return false;
    }
    const EditorLevelDocument::ReadResult caseRead = doc.ReadLevel("q3dm4");
    if (!Check(caseRead.hasLights && caseRead.lights.size() == 2,
               "mixed-case custom YAML read count mismatch") ||
        !Check(HasSavedStandardLightsBlock(caseRead.lights) &&
                   !IsSavedStandardLightEntry(caseRead.lights[0]) &&
                   !IsSavedStandardLightEntry(caseRead.lights[1]),
               "mixed-case class: Custom / CUSTOM must classify as custom"))
    {
        return false;
    }

    const std::string legacyWithNote =
        "q3dm5:\n"
        "  lights:\n"
        "    - origin: 10 20 64\n"
        "      custom_note: keep_legacy\n";
    if (!WriteTextAndLoadDoc(tempDir / "legacy_upgrade.lights.yaml", legacyWithNote, doc))
    {
        return false;
    }
    const EditorLevelLight upgraded = MakeSampleLevelLight("custom", 10.0f, true, false, false);
    const std::string merged =
        doc.WriteMerged("q3dm5", EditorLevelSky{}, EditorLevelFog{}, { upgraded }, true);
    return Check(merged.find("class: custom") != std::string::npos &&
                     merged.find("custom_note: keep_legacy") != std::string::npos,
                 "legacy custom light upgrade to class: custom must preserve extra keys");
}

bool VerifyBaselineMapLightAtAlignment()
{
    EditorLight bsp0;
    bsp0.className = "light";
    EditorLight bsp1;
    bsp1.className = "light_torch";
    EditorLight gen0;
    gen0.className = "flame";
    gen0.emitterUniqueID = 77u;
    std::vector<EditorLight> baseline = { bsp0, bsp1, gen0 };
    std::vector<EditorLight> current = baseline;

    if (!Check(CountLeadingBspLights(current) == 2 &&
                   BaselineMapLightAt(0, current, baseline) == &baseline[0] &&
                   BaselineMapLightAt(1, current, baseline) == &baseline[1] &&
                   BaselineMapLightAt(2, current, baseline) == nullptr &&
                   BaselineMapLightAt(-1, current, baseline) == nullptr,
               "aligned BaselineMapLightAt failed"))
    {
        return false;
    }

    current.erase(current.begin());
    return Check(CountLeadingBspLights(current) == 1 &&
                     BaselineMapLightAt(0, current, baseline) == nullptr,
                 "shifted BaselineMapLightAt after deletion must return nullptr");
}

bool TestLevelDocumentStandardAndCustomLightsRoundTrip()
{
    std::error_code ec;
    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / "qray_lights_roundtrip_test";
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);
    if (!Check(!ec, "failed to create temp test directory"))
    {
        return false;
    }

    const bool ok = VerifyStandardAndCustomRoundTrip(tempDir) &&
                    VerifyEmptyLightsAndLegacyRoundTrip(tempDir) &&
                    VerifyCustomOnlyAfterAllStandardDeletedRoundTrip(tempDir) &&
                    VerifyCustomClassCaseAndLegacyUpgrade(tempDir) &&
                    VerifyBaselineMapLightAtAlignment();
    std::filesystem::remove_all(tempDir, ec);
    return ok;
}

bool TestBaselineCustomAndMapLightGuards()
{
    std::vector<EditorLight> customBaseline = {
        MakeTestLight({ 10.0f, 0.0f, 0.0f, 100.0f }),
        MakeTestLight({ 20.0f, 0.0f, 0.0f, 200.0f }),
    };
    if (BaselineCustomLightAt(1, customBaseline, customBaseline) != &customBaseline[1] ||
        BaselineCustomLightAt(-1, customBaseline, customBaseline) != nullptr ||
        BaselineCustomLightAt(2, customBaseline, customBaseline) != nullptr)
    {
        return Check(false, "BaselineCustomLightAt should resolve matching-size valid indices");
    }

    std::vector<EditorLight> customAfterDelete = { customBaseline[1] };
    return Check(BaselineCustomLightAt(0, customAfterDelete, customBaseline) == nullptr,
                 "BaselineCustomLightAt must return nullptr when custom light count shifts");
}

bool TestColocatedExtraClaimPrefersClassName()
{
    const std::filesystem::path tmpPath =
        std::filesystem::temp_directory_path() / "qray_colocated_extra_test.lights.yaml";
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);

    const std::string initialYaml =
        "q3dm17:\n"
        "  lights:\n"
        "    - origin: 10 20 30\n"
        "      class: light\n"
        "      custom_tag: keep_entity\n"
        "    - origin: 10 20 30\n"
        "      class: fixtures/torch\n"
        "      custom_tag: keep_torch\n";
    std::string ioErr;
    if (!WriteEditorFile(tmpPath.string(), initialYaml, ioErr))
    {
        return Check(false, "WriteEditorFile failed for colocated extra test");
    }

    EditorLevelDocument doc;
    const bool loaded = doc.Load(tmpPath.string(), ioErr);
    std::filesystem::remove(tmpPath, ec);
    if (!Check(loaded, "EditorLevelDocument::Load failed for colocated extra test"))
    {
        return false;
    }

    EditorLevelSky sky;
    EditorLevelFog fog;
    EditorLevelLight remainingTorch;
    remainingTorch.origin[0] = 10.0f;
    remainingTorch.origin[1] = 20.0f;
    remainingTorch.origin[2] = 30.0f;
    remainingTorch.className = "fixtures/torch";
    const std::string merged = doc.WriteMerged("q3dm17", sky, fog, { remainingTorch });
    return Check(merged.find("custom_tag: keep_torch") != std::string::npos &&
                     merged.find("custom_tag: keep_entity") == std::string::npos,
                 "Colocated light removal must preserve extra keys by matching className");
}

std::vector<uint8_t> MakeSplitBlackWhiteRgba(uint32_t width, uint32_t height, uint32_t splitX)
{
    std::vector<uint8_t> rgba(size_t(width) * size_t(height) * 4, 255);
    for (uint32_t y = 0; y < height; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            const uint8_t v = x >= splitX ? 255 : 0;
            const size_t off = (size_t(y) * width + x) * 4;
            rgba[off + 0] = v;
            rgba[off + 1] = v;
            rgba[off + 2] = v;
        }
    }
    return rgba;
}

bool VerifySmoothFeatherCurveAndThinStrip(const std::vector<uint8_t> &rgba)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    std::vector<float> m4;
    std::vector<float> m8;
    ComputeEditorMask({ white, 0.25f, 4.0f, 1.0f, nullptr, nullptr, 0, 0, true }, rgba.data(), 64,
                      64, m4, nullptr);
    ComputeEditorMask({ white, 0.25f, 8.0f, 1.0f, nullptr, nullptr, 0, 0, true }, rgba.data(), 64,
                      64, m8, nullptr);

    const size_t row = 32u * 64u;
    if (!Check(m4.size() == 4096 && m4[row + 60] > 0.99f && m4[row + 4] < 0.01f,
               "gloss feathered endpoints mismatch") ||
        !Check(m4[row + 31] < 0.85f && m4[row + 32] < 0.99f,
               "gloss feather still leaves sharp cliff at edge"))
    {
        return false;
    }

    for (uint32_t x = 28; x < 35; x++)
    {
        if (!Check(m4[row + x + 1] > m4[row + x],
                   "gloss feather transition must be strictly monotonic across edge"))
        {
            return false;
        }
    }

    const float slope4 = m4[row + 33] - m4[row + 29];
    const float slope8 = m8[row + 33] - m8[row + 29];
    return Check(m4[row + 28] > 0.01f && m8[row + 24] > m4[row + 24] && m8[row + 24] > 0.02f &&
                     slope8 < slope4,
                 "feather=8 did not soften slope and widen tail relative to feather=4");
}

bool VerifyFeatherRange1To16(const std::vector<uint8_t> &rgba)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    float prevTail = 0.0f;
    for (int f = 1; f <= 16; f++)
    {
        std::vector<float> m;
        ComputeEditorMask({ white, 0.25f, float(f), 1.0f, nullptr, nullptr, 0, 0, true },
                          rgba.data(), 64, 64, m, nullptr);
        const size_t row = 32u * 64u;
        const bool mono = m[row + 33] > m[row + 32] && m[row + 32] > m[row + 31] &&
                          m[row + 31] > m[row + 30];
        const bool notFlat = m[row + 63] > 0.85f && m[row + 0] < 0.15f;
        const bool tailGrew = m[row + 24] >= prevTail;
        if (!Check(mono && notFlat && tailGrew, "gloss feather failed monotonic 1..16 check"))
        {
            return false;
        }
        prevTail = m[row + 24];
    }
    return Check(prevTail > 0.05f, "gloss feather=16 tail too narrow");
}

bool TestSmoothGlossFeathering()
{
    const std::vector<uint8_t> splitRgba = MakeSplitBlackWhiteRgba(64, 64, 32);
    if (!VerifySmoothFeatherCurveAndThinStrip(splitRgba) || !VerifyFeatherRange1To16(splitRgba))
    {
        return false;
    }

    std::vector<uint8_t> stripRgba(64u * 64u * 4u, 0);
    for (uint32_t y = 0; y < 64; y++)
    {
        const size_t off = (size_t(y) * 64u + 32u) * 4u;
        stripRgba[off + 0] = 255;
        stripRgba[off + 1] = 255;
        stripRgba[off + 2] = 255;
        stripRgba[off + 3] = 255;
    }
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    std::vector<float> stripMask;
    ComputeEditorMask({ white, 0.25f, 4.0f, 1.0f, nullptr, nullptr, 0, 0, true },
                      stripRgba.data(), 64, 64, stripMask, nullptr);
    return Check(stripMask[32u * 64u + 32u] >= 0.25f && stripMask[32u * 64u + 30u] > 0.01f,
                 "thin 1px highlight collapsed under gloss feathering");
}

std::vector<uint8_t> MakeVerticalWhiteStripRgba(uint32_t width, uint32_t height, uint32_t xStart,
                                                uint32_t xEnd)
{
    std::vector<uint8_t> rgba(size_t(width) * size_t(height) * 4u, 0);
    for (uint32_t y = 0; y < height; y++)
    {
        for (uint32_t x = 0; x < width; x++)
        {
            const uint8_t v = (x >= xStart && x <= xEnd) ? 255 : 0;
            const size_t off = (size_t(y) * width + x) * 4u;
            rgba[off + 0] = v;
            rgba[off + 1] = v;
            rgba[off + 2] = v;
            rgba[off + 3] = 255;
        }
    }
    return rgba;
}

bool VerifyLumaFeatherOneOnStrip(uint32_t xStart, uint32_t xEnd, const char *msg)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const std::vector<uint8_t> strip = MakeVerticalWhiteStripRgba(32, 32, xStart, xEnd);
    std::vector<float> mask;
    ComputeEditorMask({ white, 0.2f, 1.0f, 1.0f, nullptr, nullptr, 0, 0, false }, strip.data(), 32,
                      32, mask, nullptr);
    const size_t row = 16u * 32u;
    bool ok = mask.size() == 1024;
    for (uint32_t x = xStart; x <= xEnd; x++)
    {
        ok = ok && mask[row + x] >= 0.95f;
    }
    const bool edgesOk = mask[row + xStart - 1] > 0.05f && mask[row + xStart - 1] <= 0.30f &&
                         mask[row + xEnd + 1] > 0.05f && mask[row + xEnd + 1] <= 0.30f &&
                         Near(mask[row + xStart - 2], 0.0f, 1e-6f) &&
                         Near(mask[row + xEnd + 2], 0.0f, 1e-6f);
    return Check(ok && edgesOk, msg);
}

bool VerifyLumaFeatherRadiusOne()
{
    return VerifyLumaFeatherOneOnStrip(
               15, 16, "luma feather=1 on 2px strip bled beyond 1px or over-inflated neighbors") &&
           VerifyLumaFeatherOneOnStrip(
               16, 16, "luma feather=1 on 1px strip bled beyond 1px or collapsed center");
}

bool VerifyLumaFeatherMonotonicForRadius(const std::vector<uint8_t> &strip1, int radius)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const size_t row = 16u * 32u;
    std::vector<float> mask;
    ComputeEditorMask({ white, 0.2f, float(radius), 1.0f, nullptr, nullptr, 0, 0, false },
                      strip1.data(), 32, 32, mask, nullptr);
    for (int d = 0; d < radius; d++)
    {
        if (!Check(mask[row + size_t(16 - d)] > mask[row + size_t(16 - d - 1)] &&
                       mask[row + size_t(16 + d)] > mask[row + size_t(16 + d + 1)],
                   "luma feather falloff must be strictly monotonic within radius"))
        {
            return false;
        }
    }
    return Check(mask[row + size_t(16 - radius)] > 0.0f &&
                     mask[row + size_t(16 + radius)] > 0.0f &&
                     Near(mask[row + size_t(16 - radius - 1)], 0.0f, 1e-6f) &&
                     Near(mask[row + size_t(16 + radius + 1)], 0.0f, 1e-6f),
                 "luma feather must stop strictly at requested pixel radius");
}

bool VerifyLumaZeroAndInvalidFeather(const std::vector<uint8_t> &strip1)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const size_t row = 16u * 32u;
    const float feathers[] = { 0.0f, -2.0f, std::numeric_limits<float>::quiet_NaN() };
    for (float f : feathers)
    {
        std::vector<float> mask;
        ComputeEditorMask({ white, 0.2f, f, 1.0f, nullptr, nullptr, 0, 0, false }, strip1.data(),
                          32, 32, mask, nullptr);
        if (!Check(mask.size() == 1024 && Near(mask[row + 16], 1.0f) &&
                       Near(mask[row + 15], 0.0f, 1e-6f) && Near(mask[row + 17], 0.0f, 1e-6f),
                   "luma zero/negative/NaN feather must not bleed into neighbor pixels"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyMaxFeatherRadius128()
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const float maxFeather = float(kEditorMaskFeatherMax);
    const std::vector<uint8_t> wide = MakeVerticalWhiteStripRgba(300, 4, 150, 150);
    std::vector<float> mask;
    ComputeEditorMask({ white, 0.2f, maxFeather, 1.0f, nullptr, nullptr, 0, 0, false }, wide.data(),
                      300, 4, mask, nullptr);
    const size_t row = 2u * 300u;
    if (!Check(mask.size() == 1200 && mask[row + 150] > 0.0f, "feather=128 center collapsed"))
    {
        return false;
    }
    for (int d = 0; d < kEditorMaskFeatherMax; d++)
    {
        if (!Check(mask[row + size_t(150 - d)] > mask[row + size_t(150 - d - 1)] &&
                       mask[row + size_t(150 + d)] > mask[row + size_t(150 + d + 1)],
                   "feather=128 falloff must decrease monotonically across full 128px span"))
        {
            return false;
        }
    }
    return Check(mask[row + size_t(150 - kEditorMaskFeatherMax)] > 0.0f &&
                     mask[row + size_t(150 + kEditorMaskFeatherMax)] > 0.0f &&
                     Near(mask[row + size_t(150 - kEditorMaskFeatherMax - 1)], 0.0f, 1e-6f) &&
                     Near(mask[row + size_t(150 + kEditorMaskFeatherMax + 1)], 0.0f, 1e-6f),
                 "feather=128 did not stop strictly at 128px");
}

bool VerifyFeather128OnSmallTextureAndGloss(const std::vector<uint8_t> &strip1)
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const float maxFeather = float(kEditorMaskFeatherMax);
    std::vector<float> small;
    ComputeEditorMask({ white, 0.2f, maxFeather, 1.0f, nullptr, nullptr, 0, 0, false },
                      strip1.data(), 32, 32, small, nullptr);
    const bool boundsOk = small.size() == 1024 &&
                          std::all_of(small.begin(), small.end(), [](float v) {
                              return std::isfinite(v) && v >= 0.0f && v <= 1.0f;
                          }) &&
                          small[16u * 32u + 16u] > 0.0f &&
                          small[16u * 32u + 16u] >= small[16u * 32u];
    if (!Check(boundsOk, "feather=128 on 32x32 texture exceeded bounds or collapsed"))
    {
        return false;
    }

    const std::vector<uint8_t> split = MakeSplitBlackWhiteRgba(64, 64, 32);
    std::vector<float> gloss;
    ComputeEditorMask({ white, 0.25f, maxFeather, 1.0f, nullptr, nullptr, 0, 0, true }, split.data(),
                      64, 64, gloss, nullptr);
    const bool glossFinite =
        gloss.size() == 4096 &&
        std::all_of(gloss.begin(), gloss.end(), [](float v) { return std::isfinite(v); });
    return Check(glossFinite && gloss[32u * 64u + 63u] > gloss[32u * 64u + 0u],
                 "gloss color cap failed at feather=128");
}

bool TestStrictLumaFeatherRadius()
{
    const std::vector<uint8_t> strip1 = MakeVerticalWhiteStripRgba(32, 32, 16, 16);
    return VerifyLumaFeatherRadiusOne() && VerifyLumaFeatherMonotonicForRadius(strip1, 2) &&
           VerifyLumaFeatherMonotonicForRadius(strip1, 4) &&
           VerifyLumaZeroAndInvalidFeather(strip1) && VerifyMaxFeatherRadius128() &&
           VerifyFeather128OnSmallTextureAndGloss(strip1);
}

bool VerifySoftAndHardBrushDabs()
{
    const std::vector<uint8_t> empty(64u * 64u, 0);
    std::vector<float> accum(64u * 64u, 0.0f);
    std::vector<uint8_t> softOut = empty;
    const bool softChanged =
        ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, 8.0f, 0.0f, 1.0f, false }, 64, 64, empty,
                                accum, softOut);
    if (!Check(softChanged && softOut[32u * 64u + 32u] > softOut[32u * 64u + 36u] &&
                   softOut[32u * 64u + 36u] > 0 && softOut[32u * 64u + 40u] == 0,
               "soft brush falloff or radius mismatch"))
    {
        return false;
    }

    accum.assign(64u * 64u, 0.0f);
    std::vector<uint8_t> hardOut = empty;
    ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, 6.0f, 1.0f, 1.0f, false }, 64, 64, empty,
                            accum, hardOut);
    return Check(hardOut[32u * 64u + 32u] == 255 && hardOut[32u * 64u + 35u] == 255 &&
                     hardOut[32u * 64u + 40u] == 0,
                 "hard brush interior or outside radius mismatch");
}

bool VerifyBrushInvalidAndAdditiveStrokes()
{
    const std::vector<uint8_t> base(32u * 32u, 0);
    std::vector<float> accum(32u * 32u, 0.0f);
    std::vector<uint8_t> mask = base;
    const float qnan = std::numeric_limits<float>::quiet_NaN();
    if (!Check(!ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, qnan, 0.5f, 1.0f, false }, 32,
                                        32, base, accum, mask) &&
                   !ApplyEditorBrushSegment({ qnan, 0.5f, 0.5f, 0.5f, 4.0f, 0.5f, 1.0f, false },
                                            32, 32, base, accum, mask),
               "non-finite brush stroke inputs must be rejected"))
    {
        return false;
    }

    accum.assign(32u * 32u, 0.0f);
    ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, 1e20f, 1.0f, 0.5f, false }, 32, 32, base,
                            accum, mask);
    if (!Check(mask[0] == 128 && mask[32u * 32u - 1] == 128,
               "huge brush radius overflowed or failed to fill canvas cleanly"))
    {
        return false;
    }

    const std::vector<uint8_t> halfBase(32u * 32u, 128);
    accum.assign(32u * 32u, 0.0f);
    std::vector<uint8_t> secondStroke = halfBase;
    ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, 4.0f, 1.0f, 0.5f, false }, 32, 32,
                            halfBase, accum, secondStroke);
    return Check(secondStroke[16u * 32u + 16u] == 192,
                 "second stroke at opacity=0.5 failed alpha-over buildup from 128 to 192");
}

bool TestBrushStrokeEvaluation()
{
    if (!VerifySoftAndHardBrushDabs() || !VerifyBrushInvalidAndAdditiveStrokes())
    {
        return false;
    }

    const std::vector<uint8_t> base(64u * 64u, 0);
    std::vector<float> accum(64u * 64u, 0.0f);
    std::vector<uint8_t> mask = base;
    for (int pass = 0; pass < 4; pass++)
    {
        const float u0 = (pass % 2 == 0) ? 0.3f : 0.7f;
        const float u1 = (pass % 2 == 0) ? 0.7f : 0.3f;
        ApplyEditorBrushSegment({ u0, 0.5f, u1, 0.5f, 6.0f, 1.0f, 0.5f, false }, 64, 64, base,
                                accum, mask);
    }

    const uint8_t maxByte = *std::max_element(mask.begin(), mask.end());
    if (!Check(maxByte == 128 && mask[32u * 64u + 32u] == 128,
               "single-stroke opacity=0.5 exceeded 128/255 cap across repeated passes"))
    {
        return false;
    }

    const std::vector<uint8_t> base2 = mask;
    accum.assign(64u * 64u, 0.0f);
    ApplyEditorBrushSegment({ 0.5f, 0.5f, 0.5f, 0.5f, 6.0f, 1.0f, 1.0f, true }, 64, 64, base2,
                            accum, mask);
    return Check(mask[32u * 64u + 32u] == 0, "erase brush stroke did not clear painted texel");
}

EditorMaterialParams MakeBrushRoundTripMaterial()
{
    EditorMaterialParams mat;
    mat.hasColorEmissive = true;
    EditorEmissiveBlock lumaBrush;
    lumaBrush.brushWidth = 16;
    lumaBrush.brushHeight = 16;
    lumaBrush.brushMask.assign(256, 0);
    for (size_t i = 0; i < 256; i++)
    {
        lumaBrush.brushMask[i] = (i < 40 || i > 200) ? uint8_t(0) : uint8_t((i * 17) & 0xffu);
    }
    lumaBrush.feather = 2.0f;
    lumaBrush.factor = 1.5f;
    lumaBrush.blend = 2;
    mat.emissiveBlocks.push_back(lumaBrush);

    EditorEmissiveBlock lumaColor;
    lumaColor.color[0] = 0.2f;
    lumaColor.color[1] = 0.8f;
    lumaColor.color[2] = 0.4f;
    lumaColor.threshold = 0.15f;
    mat.emissiveBlocks.push_back(lumaColor);

    mat.hasColorGloss = true;
    EditorGlossBlock glossBrush;
    glossBrush.brushWidth = 8;
    glossBrush.brushHeight = 8;
    glossBrush.brushMask.assign(64, 42);
    glossBrush.brushMask[0] = 255;
    glossBrush.brushMask[63] = 0;
    glossBrush.feather = 3.0f;
    glossBrush.roughness = 0.12f;
    glossBrush.metalness = 0.85f;
    mat.glossBlocks.push_back(glossBrush);
    return mat;
}

bool VerifyMalformedBrushYamlRejected(const std::filesystem::path &tempDir)
{
    const std::string badYaml =
        "qray_materials:\n"
        "  - name: textures/bad_brush\n"
        "    luma:\n"
        "      - brush: 0x4 4*00\n"
        "      - brush: 4097x4097 16785409*00\n"
        "      - brush: 2x2 00,ff,80\n"
        "      - brush: 2x2 5*00\n"
        "      - brush: 2x2 4*00,\n"
        "      - brush: 2x2 4*zz\n"
        "      - brush: 2x2 {00},ff,00,ff\n"
        "        feather: 1e20\n"
        "    gloss:\n"
        "      - brush: 2x2 0*ff,4*00\n"
        "        feather: nan\n";
    const std::filesystem::path badPath = tempDir / "bad.materials.yaml";
    std::string err;
    if (!Check(WriteEditorFile(badPath.string(), badYaml, err), "write bad brush yaml"))
    {
        return false;
    }
    EditorMaterialsDocument doc;
    EditorMaterialParams readBad;
    if (!Check(doc.Load(badPath.string(), err) && doc.ReadMaterial("bad_brush", readBad),
               "load bad brush yaml"))
    {
        return false;
    }
    for (const EditorEmissiveBlock &blk : readBad.emissiveBlocks)
    {
        if (!Check(!IsBrushBlock(blk) && blk.brushMask.empty() && blk.feather >= 0.0f &&
                       blk.feather <= float(kEditorMaskFeatherMax),
                   "malformed luma brush YAML entry must be rejected cleanly"))
        {
            return false;
        }
    }
    if (!Check(!readBad.emissiveBlocks.empty() &&
                   Near(readBad.emissiveBlocks.back().feather, float(kEditorMaskFeatherMax)),
               "oversized YAML feather must clamp to kEditorMaskFeatherMax"))
    {
        return false;
    }
    for (const EditorGlossBlock &blk : readBad.glossBlocks)
    {
        if (!Check(!IsBrushBlock(blk) && blk.brushMask.empty() && std::isfinite(blk.feather),
                   "malformed gloss brush YAML entry must be rejected cleanly"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyLargeFeatherYamlRoundTrip(const std::filesystem::path &tempDir)
{
    EditorMaterialParams mat;
    mat.hasColorEmissive = true;
    EditorEmissiveBlock b64;
    b64.color[0] = 1.0f;
    b64.feather = 64.0f;
    EditorEmissiveBlock b128;
    b128.color[1] = 1.0f;
    b128.feather = float(kEditorMaskFeatherMax);
    mat.emissiveBlocks = { b64, b128 };

    EditorMaterialsDocument doc;
    const std::string yaml = doc.WriteMerged({ { "large_feather_mat", mat } });
    const std::filesystem::path yamlPath = tempDir / "large_feather.materials.yaml";
    std::string err;
    EditorMaterialParams loaded;
    if (!Check(WriteEditorFile(yamlPath.string(), yaml, err) &&
                   doc.Load(yamlPath.string(), err) &&
                   doc.ReadMaterial("large_feather_mat", loaded) &&
                   loaded.emissiveBlocks.size() == 2,
               "failed large feather YAML round-trip"))
    {
        return false;
    }
    return Check(Near(loaded.emissiveBlocks[0].feather, 64.0f) &&
                     Near(loaded.emissiveBlocks[1].feather, float(kEditorMaskFeatherMax)),
                 "feather 64/128 was unexpectedly clamped during YAML round-trip");
}

bool VerifyBrushRoundTripMatch(const EditorMaterialParams &expected,
                               const EditorMaterialParams &actual)
{
    if (!Check(actual.emissiveBlocks.size() == 2 && actual.glossBlocks.size() == 1,
               "round-trip block counts mismatch"))
    {
        return false;
    }
    const EditorEmissiveBlock &el = expected.emissiveBlocks[0];
    const EditorEmissiveBlock &al = actual.emissiveBlocks[0];
    const EditorGlossBlock &eg = expected.glossBlocks[0];
    const EditorGlossBlock &ag = actual.glossBlocks[0];
    const bool lumaOk = IsBrushBlock(al) && al.brushWidth == el.brushWidth &&
                        al.brushHeight == el.brushHeight && al.brushMask == el.brushMask;
    const bool glossOk = IsBrushBlock(ag) && ag.brushWidth == eg.brushWidth &&
                         ag.brushHeight == eg.brushHeight && ag.brushMask == eg.brushMask;
    return Check(lumaOk && glossOk, "luma/gloss brush mask YAML round-trip mismatch");
}

bool TestBrushMaskYamlRoundTrip()
{
    std::error_code ec;
    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / "qray_brush_yaml_roundtrip";
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    const EditorMaterialParams expected = MakeBrushRoundTripMaterial();
    EditorMaterialsDocument doc;
    const std::string yaml = doc.WriteMerged({ { "brush_mat", expected } });
    const std::filesystem::path yamlPath = tempDir / "qray.materials.yaml";
    std::string err;
    EditorMaterialParams actual;
    const bool loaded = WriteEditorFile(yamlPath.string(), yaml, err) &&
                        doc.Load(yamlPath.string(), err) &&
                        doc.ReadMaterial("brush_mat", actual);

    const bool ok = Check(loaded, "failed to load round-trip brush yaml") &&
                    VerifyBrushRoundTripMatch(expected, actual) &&
                    VerifyMalformedBrushYamlRejected(tempDir) &&
                    VerifyLargeFeatherYamlRoundTrip(tempDir);
    std::filesystem::remove_all(tempDir, ec);
    return ok;
}

bool TestGlossMultiBlockBlendAndBakeInvalidation()
{
    EditorScene scene;
    EditorTexture tex;
    tex.name = "test_albedo";
    tex.width = 16;
    tex.height = 16;
    tex.rgba.assign(16u * 16u * 4u, 255);
    scene.textures.push_back(tex);

    EditorMaterialParams params;
    params.glossEnabled = true;
    params.hasColorGloss = true;
    EditorGlossBlock b0;
    b0.brushWidth = 16;
    b0.brushHeight = 16;
    b0.brushMask.assign(256, 255);
    b0.roughness = 0.0f;
    EditorGlossBlock b1 = b0;
    b1.roughness = 1.0f;
    params.glossBlocks = { b0, b1 };

    EditorMaterialBakes bakes;
    const std::vector<QrMaterial> pool = { 10 };
    const auto resolve = [](const std::string &n) -> int32_t {
        return n == "test_albedo" ? 0 : -1;
    };
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    g_testBakeCreateCount = 0;
    bakes.BeginPass();
    const QrMaterial m0 = bakes.Get(dummyInstance, "test_albedo", params, scene, pool, resolve);
    const uint8_t blendedRough = g_lastBakedRme.empty() ? 0 : g_lastBakedRme[0];
    bakes.EndPass(dummyInstance);

    params.glossBlocks[0].brushMask[0] = 128;
    bakes.BeginPass();
    const QrMaterial m1 = bakes.Get(dummyInstance, "test_albedo", params, scene, pool, resolve);
    bakes.EndPass(dummyInstance);
    bakes.Destroy(dummyInstance);

    return Check(m0 != QR_NO_MATERIAL && m1 != QR_NO_MATERIAL && m0 != m1 &&
                     g_testBakeCreateCount == 2,
                 "brush mask edit did not invalidate EditorMaterialBakes cache") &&
           Check(blendedRough >= 120 && blendedRough <= 135,
                 "overlapping gloss blocks failed to blend roughness smoothly");
}

bool TestComputeMaskEdgeCases()
{
    const float white[3] = { 1.0f, 1.0f, 1.0f };
    std::vector<float> zeroOut;
    ComputeEditorMask({ white, 0.25f, 4.0f, 1.0f, nullptr, nullptr, 0, 0, true }, nullptr, 0, 0,
                      zeroOut, nullptr);
    if (!Check(zeroOut.empty(), "zero-size ComputeEditorMask must clear outMask"))
    {
        return false;
    }

    const uint8_t gradientRgba[12] = { 255, 255, 255, 255, 200, 200, 200, 255, 0, 0, 0, 255 };
    std::vector<float> gradMask;
    ComputeEditorMask({ white, 0.25f, -20.0f, 1.0f, nullptr, nullptr, 0, 0, true }, gradientRgba,
                      3, 1, gradMask, nullptr);
    if (!Check(gradMask.size() == 3 && Near(gradMask[0], 1.0f) && gradMask[1] > 0.05f &&
                   gradMask[1] < 0.95f && Near(gradMask[2], 0.0f),
               "isGloss negative/zero feather color-distance falloff failed to interpolate"))
    {
        return false;
    }

    const std::vector<uint8_t> brush2x2 = { 0, 255, 0, 255 };
    std::vector<float> upsampled;
    ComputeEditorMask({ nullptr, 0.0f, 0.0f, 1.0f, nullptr, &brush2x2, 2, 2, false }, nullptr, 4,
                      4, upsampled, nullptr);
    return Check(upsampled.size() == 16 && Near(upsampled[0], 0.0f) && Near(upsampled[3], 1.0f) &&
                     upsampled[1] > 0.1f && upsampled[1] < 0.9f,
                 "bilinear brush resampling with nullptr rgba mismatch");
}

int CountPurpleOverlayVertices(const ImDrawData *drawData, uint8_t *outMaxAlpha = nullptr)
{
    int count = 0;
    uint8_t maxA = 0;
    const uint32_t targetRgb = IM_COL32(216, 24, 255, 0) & 0x00ffffffu;
    for (int i = 0; drawData != nullptr && i < drawData->CmdListsCount; ++i)
    {
        const ImDrawList *dl = drawData->CmdLists[i];
        for (int v = 0; v < dl->VtxBuffer.Size; ++v)
        {
            const uint32_t col = dl->VtxBuffer[v].col;
            const uint8_t a = uint8_t(col >> 24);
            if ((col & 0x00ffffffu) == targetRgb && a > 0 && a <= 128)
            {
                count++;
                maxA = std::max(maxA, a);
            }
        }
    }
    if (outMaxAlpha != nullptr)
    {
        *outMaxAlpha = maxA;
    }
    return count;
}

template <typename DrawFn>
void RenderPanelUiFrame(float &outPanelW, ImVec2 &outMin, ImVec2 &outMax, DrawFn &&fn)
{
    ImGui::NewFrame();
    EditorGuiBeginPanel("MATERIAL EDITOR", 1280.0f, 720.0f);
    outPanelW = ImGui::GetWindowWidth();
    fn();
    outMin = ImGui::GetItemRectMin();
    outMax = ImGui::GetItemRectMax();
    EditorGuiEndPanel();
    ImGui::Render();
}

bool VerifyImagePickAndOverlayCap(ImGuiIO &io)
{
    std::vector<float> overlay64(64u * 64u, 0.0f);
    std::fill(overlay64.begin() + 32u * 64u, overlay64.end(), 1.0f);
    float panelW = 0.0f;
    ImVec2 rMin{};
    ImVec2 rMax{};
    float pickU = 0.0f;
    float pickV = 0.0f;
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        EditorImagePick("##pick", 1, 64, 64, pickU, pickV, &overlay64);
    });

    uint8_t maxAlpha = 0;
    const int vtx64 = CountPurpleOverlayVertices(ImGui::GetDrawData(), &maxAlpha);
    if (!Check(Near(panelW, 536.0f, 1.0f) && Near(kEditorGuiPanelWidth, 536.0f) &&
                   Near(kEditorGuiLabelWidth, 176.0f) && maxAlpha == 128 && vtx64 == 32 * 4,
               "widened panel or 1:1 run-merged purple overlay mismatch"))
    {
        return false;
    }

    io.AddMousePosEvent((rMin.x + rMax.x) * 0.5f, (rMin.y + rMax.y) * 0.5f);
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {});
    io.AddMouseButtonEvent(0, true);
    bool picked = false;
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        picked = EditorImagePick("##pick", 1, 64, 64, pickU, pickV, &overlay64);
    });
    io.AddMouseButtonEvent(0, false);
    if (!Check(picked && Near(pickU, 0.5f, 0.05f) && Near(pickV, 0.5f, 0.05f),
               "EditorImagePick click coordinates mismatch"))
    {
        return false;
    }

    std::vector<float> checker256(256u * 256u, 0.0f);
    for (size_t i = 0; i < checker256.size(); i++)
    {
        checker256[i] = ((i + i / 256) % 2 == 0) ? 1.0f : 0.25f;
    }
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        EditorImagePick("##pick256", 1, 256, 256, pickU, pickV, &checker256);
    });
    const int vtx256 = CountPurpleOverlayVertices(ImGui::GetDrawData());
    return Check(vtx256 > 0 && vtx256 <= 96 * 96 * 4,
                 "large texture purple overlay exceeded 96x96 grid vertex cap");
}

bool VerifyPolygonOverlaySuppression()
{
    std::vector<float> poly = { 0.2f, 0.2f, 0.8f, 0.2f, 0.8f, 0.8f, 0.2f, 0.8f };
    float panelW = 0.0f;
    ImVec2 rMin{};
    ImVec2 rMax{};
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        EditorPolygonEdit("##poly_nofill", 1, 64, 64, poly, 16, nullptr);
    });
    const uint32_t whitePolyFill = IM_COL32(255, 255, 255, 128);
    if (!Check(ContainsColoredTextVertex(ImGui::GetDrawData(), whitePolyFill),
               "EditorPolygonEdit without overlayMask must draw white concave fill"))
    {
        return false;
    }

    const std::vector<float> overlay64(64u * 64u, 1.0f);
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        EditorPolygonEdit("##poly_with_overlay", 1, 64, 64, poly, 16, &overlay64);
    });
    return Check(!ContainsColoredTextVertex(ImGui::GetDrawData(), whitePolyFill) &&
                     CountPurpleOverlayVertices(ImGui::GetDrawData()) > 0 &&
                     ContainsColoredTextVertex(ImGui::GetDrawData(), IM_COL32(255, 255, 255, 220)),
                 "EditorPolygonEdit with overlayMask must suppress white fill and keep outline");
}

bool VerifyBrushUiDragAndErase(ImGuiIO &io, std::vector<uint8_t> &mask, ImVec2 &outMin,
                               ImVec2 &outMax)
{
    EditorBrushToolSettings tool{ 6.0f, 0.5f, 0.5f, false };
    float panelW = 0.0f;
    const auto renderBrush = [&](const EditorBrushToolSettings &t) {
        bool edited = false;
        RenderPanelUiFrame(panelW, outMin, outMax, [&]() {
            edited = EditorBrushEdit("##ui_brush", 1, 64, 64, mask, t, nullptr);
        });
        return edited;
    };

    renderBrush(tool);
    const float midY = (outMin.y + outMax.y) * 0.5f;
    const float leftX = outMin.x + (outMax.x - outMin.x) * 0.25f;
    const float rightX = outMin.x + (outMax.x - outMin.x) * 0.75f;
    io.AddMousePosEvent((outMin.x + outMax.x) * 0.5f, midY);
    renderBrush(tool);
    const uint32_t outerRingCol = IM_COL32(236, 140, 255, 240);
    const uint32_t innerRingCol = IM_COL32(255, 255, 255, 175);
    if (!Check(ContainsColoredTextVertex(ImGui::GetDrawData(), outerRingCol) &&
                   ContainsColoredTextVertex(ImGui::GetDrawData(), innerRingCol),
               "hovered EditorBrushEdit missing cursor rings"))
    {
        return false;
    }

    io.AddMousePosEvent(leftX, midY);
    renderBrush(tool);
    io.AddMouseButtonEvent(0, true);
    const bool downChanged = renderBrush(tool);
    io.AddMousePosEvent(rightX, midY);
    const bool dragChanged = renderBrush(tool);
    io.AddMousePosEvent(outMax.x + 8.0f, midY);
    renderBrush(tool);
    const bool activeRingOk = ContainsColoredTextVertex(ImGui::GetDrawData(), outerRingCol);
    io.AddMouseButtonEvent(0, false);
    renderBrush(tool);

    const uint8_t maxVal = *std::max_element(mask.begin(), mask.end());
    if (!Check(downChanged && dragChanged && activeRingOk && maxVal == 128 &&
                   mask[32u * 64u + 32u] == 128,
               "EditorBrushEdit LMB paint stroke or active edge cursor ring failed"))
    {
        return false;
    }

    tool.hardness = 1.0f;
    tool.opacity = 1.0f;
    io.AddMousePosEvent((outMin.x + outMax.x) * 0.5f, midY);
    renderBrush(tool);
    if (!Check(!ContainsColoredTextVertex(ImGui::GetDrawData(), innerRingCol),
               "hardness=1.0 brush should not draw inner hardness ring"))
    {
        return false;
    }

    io.AddMouseButtonEvent(1, true);
    renderBrush(tool);
    io.AddMousePosEvent(rightX, midY);
    renderBrush(tool);
    io.AddMouseButtonEvent(1, false);
    renderBrush(tool);
    return Check(mask[32u * 64u + 32u] == 0, "EditorBrushEdit RMB drag did not erase texel");
}

bool VerifyBrushUiCtrlWheelZoom(ImGuiIO &io, std::vector<uint8_t> &mask, const ImVec2 &rMin,
                                const ImVec2 &rMax)
{
    std::fill(mask.begin(), mask.end(), uint8_t(0));
    const EditorBrushToolSettings tool{ 2.0f, 1.0f, 1.0f, false };
    float panelW = 0.0f;
    ImVec2 bMin{};
    ImVec2 bMax{};
    const auto render = [&]() {
        RenderPanelUiFrame(panelW, bMin, bMax, [&]() {
            EditorBrushEdit("##ui_brush", 1, 64, 64, mask, tool, nullptr);
        });
    };

    const float cx = rMin.x + (rMax.x - rMin.x) * 0.8f;
    const float cy = rMin.y + (rMax.y - rMin.y) * 0.5f;
    io.AddMousePosEvent(cx, cy);
    render();
    io.AddKeyEvent(ImGuiMod_Ctrl, true);
    io.AddMouseWheelEvent(0.0f, 3.0f);
    render();
    io.AddKeyEvent(ImGuiMod_Ctrl, false);
    render();

    io.AddMousePosEvent(rMin.x + (rMax.x - rMin.x) * 0.2f, cy);
    render();
    io.AddMouseButtonEvent(0, true);
    render();
    io.AddMouseButtonEvent(0, false);
    render();

    const uint8_t unzoomedCol = mask[32u * 64u + 13u];
    const uint8_t zoomedColMax =
        *std::max_element(mask.begin() + 32u * 64u + 20u, mask.begin() + 32u * 64u + 64u);
    return Check(unzoomedCol == 0 && zoomedColMax == 255,
                 "EditorBrushEdit Ctrl+wheel zoom did not remap pointer UV");
}

bool TestEditorUiOverlayAndBrushCanvas()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));
    EditorGuiApplyStyle(1280.0f, 720.0f);

    std::vector<uint8_t> mask(64u * 64u, 0);
    ImVec2 rMin{};
    ImVec2 rMax{};
    return VerifyImagePickAndOverlayCap(io) && VerifyPolygonOverlaySuppression() &&
           VerifyBrushUiDragAndErase(io, mask, rMin, rMax) &&
           VerifyBrushUiCtrlWheelZoom(io, mask, rMin, rMax);
}

bool TestEmissiveBrushBake()
{
    EditorScene scene;
    EditorTexture tex;
    tex.name = "emiss_brush_tex";
    tex.width = 8;
    tex.height = 8;
    tex.rgba.assign(8u * 8u * 4u, 255);
    scene.textures.push_back(tex);
    EditorMaterialParams params;
    params.emissiveEnabled = true;
    params.hasColorEmissive = true;
    EditorEmissiveBlock eb;
    eb.brushWidth = 8;
    eb.brushHeight = 8;
    eb.brushMask.assign(64, 0);
    eb.brushMask[3u * 8u + 4u] = 255;
    params.emissiveBlocks.push_back(eb);

    EditorMaterialBakes bakes;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const auto resolve = [](const std::string &n) -> int32_t {
        return n == "emiss_brush_tex" ? 0 : -1;
    };
    bakes.BeginPass();
    const QrMaterial mat =
        bakes.Get(dummyInstance, "emiss_brush_tex", params, scene, { 1 }, resolve);
    const EditorMaterialEmission emiss = bakes.EmissionOf(mat);
    const uint8_t bakedEmis =
        g_lastBakedRme.size() >= 64u * 4u ? g_lastBakedRme[(3u * 8u + 4u) * 4u + 2] : 0;
    bakes.EndPass(dummyInstance);
    bakes.Destroy(dummyInstance);
    return Check(mat != QR_NO_MATERIAL && bakedEmis == 255 && emiss.valid && emiss.hasGlow,
                 "emissive brush bake did not emit expected RME channel and glow bounds");
}

std::vector<uint8_t> BuildSyntheticAiTestDiffuse(uint32_t size)
{
    std::vector<uint8_t> diffuse(size_t(size) * size_t(size) * 4u, 44u);
    for (uint32_t y = 0; y < size; y++)
    {
        for (uint32_t x = 0; x < size; x++)
        {
            const size_t idx = (size_t(y) * size + x) * 4u;
            diffuse[idx + 3u] = 255u;
            const bool onPlateau = x >= 8u && x < 24u && y >= 8u && y < 24u;
            const bool onCore = x >= 14u && x < 18u && y >= 14u && y < 18u;
            if (onCore)
            {
                diffuse[idx + 0u] = 255u;
                diffuse[idx + 1u] = 220u;
                diffuse[idx + 2u] = 70u;
            }
            else if (onPlateau)
            {
                diffuse[idx + 0u] = 200u;
                diffuse[idx + 1u] = 200u;
                diffuse[idx + 2u] = 200u;
            }
        }
    }
    return diffuse;
}

bool VerifyAiNormalsAndGloss(const std::vector<uint8_t> &diffuse, uint32_t size,
                             std::vector<uint8_t> &outNormals)
{
    if (!Check(GenerateEditorAiTextureFromDiffuse(diffuse.data(), size, size, nullptr,
                                                  EditorAiMapKind::Normals, outNormals) &&
                   outNormals.size() == diffuse.size(),
               "AI normal generation failed"))
    {
        return false;
    }

    const bool leftOk = outNormals[(16u * size + 8u) * 4u + 0u] < 120u;
    const bool topOk = outNormals[(8u * size + 16u) * 4u + 1u] > 136u;
    const bool flatZOk = outNormals[0u * 4u + 2u] > 240u;
    if (!Check(leftOk && topOk && flatZOk, "AI normal tangent signs or flat Z mismatch"))
    {
        return false;
    }

    std::vector<uint8_t> gloss;
    if (!Check(GenerateEditorAiTextureFromDiffuse(diffuse.data(), size, size, nullptr,
                                                  EditorAiMapKind::Gloss, gloss) &&
                   gloss.size() == diffuse.size(),
               "AI gloss generation failed"))
    {
        return false;
    }
    return Check(gloss[(12u * size + 12u) * 4u + 0u] > gloss[(2u * size + 2u) * 4u + 0u],
                 "AI gloss should rank bright raised surface higher than dark crevice");
}

bool VerifyAiEmissiveAndTgaRoundTrip(const std::vector<uint8_t> &diffuse, uint32_t size,
                                     const std::vector<uint8_t> &normals)
{
    std::vector<uint8_t> emissive;
    if (!Check(GenerateEditorAiTextureFromDiffuse(diffuse.data(), size, size, nullptr,
                                                  EditorAiMapKind::Emissive, emissive) &&
                   emissive.size() == diffuse.size(),
               "AI emissive generation failed"))
    {
        return false;
    }
    const bool coreBright = emissive[(16u * size + 16u) * 4u + 0u] > 180u;
    const bool bgDark = emissive[(2u * size + 2u) * 4u + 0u] == 0u;
    if (!Check(coreBright && bgDark,
               "AI emissive should isolate bright glowing core from dark background"))
    {
        return false;
    }

    const std::vector<uint8_t> tga = EncodeEditorTgaRgba(normals.data(), size, size);
    uint32_t outW = 0;
    uint32_t outH = 0;
    std::vector<uint8_t> decoded;
    return Check(DecodeEditorImageRgba(tga, outW, outH, decoded) && outW == size &&
                     outH == size && decoded == normals,
                 "EncodeEditorTgaRgba round-trip mismatch");
}

bool VerifyAiGeneratedMapsAndTgaRoundTrip()
{
    constexpr uint32_t kSize = 32u;
    const std::vector<uint8_t> diffuse = BuildSyntheticAiTestDiffuse(kSize);
    std::vector<uint8_t> normals;
    return VerifyAiNormalsAndGloss(diffuse, kSize, normals) &&
           VerifyAiEmissiveAndTgaRoundTrip(diffuse, kSize, normals);
}

bool TestAiTextureGenerationAndButton()
{
    if (!VerifyAiGeneratedMapsAndTgaRoundTrip())
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));
    EditorGuiApplyStyle(1280.0f, 720.0f);

    float panelW = 0.0f;
    ImVec2 rMin{};
    ImVec2 rMax{};
    std::string path = "textures/test_norm.tga";
    bool browseClicked = false;
    bool aiClicked = false;
    RenderPanelUiFrame(panelW, rMin, rMax, [&]() {
        EditorGuiTexturePath("texture_normals", path, &browseClicked, {}, &aiClicked);
    });
    return Check(!browseClicked && !aiClicked && rMax.x > rMin.x,
                 "EditorGuiTexturePath with Generate with AI button failed to lay out");
}

void AppendTestQuadSurface(EditorScene &scene, const char *name, float xPos, bool withFaces)
{
    EditorSurface surf;
    surf.textureName = name;
    const float coords[4][2] = { { -16.0f, -16.0f }, { 16.0f, -16.0f },
                                 { 16.0f, 16.0f },   { -16.0f, 16.0f } };
    for (int i = 0; i < 4; i++)
    {
        QrVertex v = {};
        v.position[0] = xPos;
        v.position[1] = coords[i][0];
        v.position[2] = coords[i][1];
        v.normal[0] = -1.0f;
        v.packedColor = 0xFFFFFFFFu;
        surf.vertices.push_back(v);
    }
    surf.indices = { 0, 1, 2, 0, 2, 3 };
    if (withFaces)
    {
        EditorSurfaceFace face;
        face.normal[0] = -1.0f;
        for (int i = 0; i < 4; i++)
        {
            face.positions.push_back(QrFloat3D{ { xPos, coords[i][0], coords[i][1] } });
            face.texCoords.push_back(QrFloat2D{ { 0.0f, 0.0f } });
        }
        surf.faces.push_back(std::move(face));
    }
    scene.surfaces.push_back(std::move(surf));
}

bool TestPickSceneFaceSkipsDisabledMaterials()
{
    EditorScene scene;
    AppendTestQuadSurface(scene, "textures/front_mat", 100.0f, true);
    AppendTestQuadSurface(scene, "textures/back_mat", 200.0f, true);
    AppendTestQuadSurface(scene, "textures/fallback_mat", 50.0f, false);

    EditorMaterialTable materials;
    materials.Rebuild(scene);
    const float origin[3] = { 0.0f, 0.0f, 0.0f };
    const float dir[3] = { 1.0f, 0.0f, 0.0f };

    if (!Check(PickSceneFace(scene, origin, dir, &materials).surface == 2 &&
                   PickSceneFace(scene, origin, dir, nullptr).surface == 2,
               "PickSceneFace should initially hit nearest fallback surface"))
    {
        return false;
    }

    materials.At(size_t(materials.IndexOf("textures/fallback_mat"))).enabled = false;
    if (!Check(PickSceneFace(scene, origin, dir, &materials).surface == 0,
               "PickSceneFace should skip disabled fallback surface"))
    {
        return false;
    }

    materials.At(size_t(materials.IndexOf("textures/front_mat"))).enabled = false;
    if (!Check(PickSceneFace(scene, origin, dir, &materials).surface == 1,
               "PickSceneFace should skip disabled face surface and pick behind it"))
    {
        return false;
    }

    materials.At(size_t(materials.IndexOf("textures/back_mat"))).enabled = false;
    return Check(PickSceneFace(scene, origin, dir, &materials).surface == -1 &&
                     PickSceneFace(scene, origin, dir, nullptr).surface == 2,
                 "PickSceneFace should return -1 when all hit surfaces are disabled");
}

bool TestEmitClippedAabbOutlineProjects12Edges()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    const EditorCameraBasis cam = {
        { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        1.0f, 1.0f, 800.0f, 600.0f,
    };

    ImGui::NewFrame();
    ImDrawList *bg = ImGui::GetBackgroundDrawList();
    const int baseIdx = bg->IdxBuffer.Size;
    bg->AddLine(ImVec2(10.0f, 10.0f), ImVec2(50.0f, 50.0f), IM_COL32(255, 255, 255, 255), 2.0f);
    const int oneLineIdx = bg->IdxBuffer.Size - baseIdx;

    const float boxMin[3] = { 80.0f, -10.0f, -10.0f };
    const float boxMax[3] = { 120.0f, 10.0f, 10.0f };
    const int boxStartIdx = bg->IdxBuffer.Size;
    EmitClippedAabbOutline(bg, cam, boxMin, boxMax, IM_COL32(255, 170, 40, 255), 2.0f);
    const int boxIdx = bg->IdxBuffer.Size - boxStartIdx;

    const float flatMin[3] = { 80.0f, -10.0f, 5.0f };
    const float flatMax[3] = { 120.0f, 10.0f, 5.0f };
    const int flatStartIdx = bg->IdxBuffer.Size;
    EmitClippedAabbOutline(bg, cam, flatMin, flatMax, IM_COL32(255, 170, 40, 255), 2.0f);
    const int flatIdx = bg->IdxBuffer.Size - flatStartIdx;

    const float behindMin[3] = { -120.0f, -10.0f, -10.0f };
    const float behindMax[3] = { -80.0f, 10.0f, 10.0f };
    const int behindStartIdx = bg->IdxBuffer.Size;
    EmitClippedAabbOutline(bg, cam, behindMin, behindMax, IM_COL32(255, 170, 40, 255), 2.0f);
    const int behindIdx = bg->IdxBuffer.Size - behindStartIdx;
    ImGui::Render();

    return Check(oneLineIdx > 0 && boxIdx == 12 * oneLineIdx && flatIdx == 12 * oneLineIdx &&
                     behindIdx == 0,
                 "EmitClippedAabbOutline should emit 12 edges for visible/flat AABBs and 0 behind");
}

void AppendLe32(std::vector<uint8_t> &buf, uint32_t value)
{
    for (int i = 0; i < 4; i++)
    {
        buf.push_back(uint8_t((value >> (i * 8)) & 0xFFu));
    }
}

void AppendLeF32(std::vector<uint8_t> &buf, float value)
{
    uint32_t bits = 0;
    std::memcpy(&bits, &value, sizeof(bits));
    AppendLe32(buf, bits);
}

std::vector<uint8_t> BuildMinimalTestIdpoMdl()
{
    std::vector<uint8_t> bytes;
    AppendLe32(bytes, 0x4F504449u); // "IDPO"
    AppendLe32(bytes, 6u);          // version 6
    for (int i = 0; i < 3; i++)
    {
        AppendLeF32(bytes, 1.0f);
    }
    for (int i = 0; i < 7; i++)
    {
        AppendLe32(bytes, 0u);
    }
    for (uint32_t count : { 1u, 2u, 2u, 3u, 1u, 1u, 0u, 0u, 0u })
    {
        AppendLe32(bytes, count);
    }
    AppendLe32(bytes, 0u);
    bytes.insert(bytes.end(), 4, 1u);
    bytes.insert(bytes.end(), 36, 0u);
    for (uint32_t v : { 1u, 0u, 1u, 2u })
    {
        AppendLe32(bytes, v);
    }
    bytes.insert(bytes.end(), 28, 0u);
    const uint8_t verts[3][4] = {
        { 0, 0, 0, 0 },
        { 10, 2, 4, 0 },
        { 0, 20, 12, 0 },
    };
    for (const auto &v : verts)
    {
        bytes.insert(bytes.end(), v, v + 4);
    }
    return bytes;
}

std::vector<uint8_t> BuildMinimalTestBsp29WithEntity(const std::string &entities)
{
    std::vector<uint8_t> bsp(124, 0);
    const auto write32 = [&bsp](size_t offset, uint32_t value) {
        for (int i = 0; i < 4; i++)
        {
            bsp[offset + size_t(i)] = uint8_t((value >> (i * 8)) & 0xFFu);
        }
    };
    write32(0, 29u);
    for (size_t i = 0; i < 15; i++)
    {
        write32(4 + i * 8, 124u);
    }

    const uint32_t entOffset = uint32_t(bsp.size());
    bsp.insert(bsp.end(), entities.begin(), entities.end());
    bsp.push_back('\0');
    write32(4 + 0 * 8, entOffset);
    write32(8 + 0 * 8, uint32_t(entities.size() + 1));

    const uint32_t leafOffset = uint32_t(bsp.size());
    bsp.resize(bsp.size() + 56, 0);
    write32(leafOffset, uint32_t(-2));
    write32(leafOffset + 4, uint32_t(-1));
    write32(leafOffset + 28, uint32_t(-1));
    write32(leafOffset + 32, uint32_t(-1));
    write32(4 + 10 * 8, leafOffset);
    write32(8 + 10 * 8, 56u);
    return bsp;
}

bool WriteBinaryFile(const std::filesystem::path &path, const std::vector<uint8_t> &bytes)
{
    std::FILE *fp = std::fopen(path.string().c_str(), "wb");
    if (fp == nullptr)
    {
        return false;
    }
    const size_t written = std::fwrite(bytes.data(), 1, bytes.size(), fp);
    std::fclose(fp);
    return written == bytes.size();
}

struct ScopedTempDir
{
    std::filesystem::path path;
    ~ScopedTempDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(path, ec);
    }
};

EditorCameraBasis MakeMdlBoundsTestCam()
{
    EditorCameraBasis cam{};
    cam.origin[1] = 55.0f;
    cam.origin[2] = -14.0f;
    cam.forward[0] = 1.0f;
    cam.right[1] = -1.0f;
    cam.up[2] = 1.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 0.75f;
    cam.viewportWidth = 800.0f;
    cam.viewportHeight = 600.0f;
    return cam;
}

bool BoundsNear(const EditorAliasInstance &inst, const float expectedMin[3],
                const float expectedMax[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (!Near(inst.boundsMin[axis], expectedMin[axis]) ||
            !Near(inst.boundsMax[axis], expectedMax[axis]))
        {
            return false;
        }
    }
    return true;
}

bool VerifyMdlBoundsMatchSurface(const EditorAliasInstance &inst, const EditorSurface &surface)
{
    const float expectedMin[3] = { 80.0f, 50.0f, -20.0f };
    const float expectedMax[3] = { 100.0f, 60.0f, -8.0f };
    if (!Check(inst.hasBounds && inst.aliasInstanceId != 0 &&
                   BoundsNear(inst, expectedMin, expectedMax) && !surface.vertices.empty(),
               "alias model world bounds did not match rotated/translated pose"))
    {
        return false;
    }
    for (const QrVertex &v : surface.vertices)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            if (v.position[axis] < inst.boundsMin[axis] - 1.0e-3f ||
                v.position[axis] > inst.boundsMax[axis] + 1.0e-3f)
            {
                return Check(false, "alias vertex exceeded aliasInstance world AABB");
            }
        }
    }
    return true;
}

int DrawTestAabbAndCountIndices(const float boundsMin[3], const float boundsMax[3])
{
    ImGuiContext *ctx = ImGui::CreateContext();
    ImGuiTestContextGuard guard(ctx);
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    unsigned char *pixels = nullptr;
    int fontW = 0;
    int fontH = 0;
    io.Fonts->GetTexDataAsRGBA32(&pixels, &fontW, &fontH);
    ImGui::NewFrame();
    ImDrawList *dl = ImGui::GetBackgroundDrawList();
    const int startIdx = dl->IdxBuffer.Size;
    EmitClippedAabbOutline(dl, MakeMdlBoundsTestCam(), boundsMin, boundsMax,
                           IM_COL32(255, 190, 0, 255), 2.0f);
    const int drawnIdx = dl->IdxBuffer.Size - startIdx;
    ImGui::Render();
    return drawnIdx;
}

bool TestAliasModelWorldBounds()
{
    const auto stamp = std::chrono::steady_clock::now().time_since_epoch().count();
    ScopedTempDir tmp{ std::filesystem::temp_directory_path() /
                       ("qray_test_mdl_bounds_" + std::to_string(stamp)) };
    std::error_code ec;
    std::filesystem::create_directories(tmp.path / "progs", ec);
    const std::filesystem::path mdlPath = tmp.path / "progs" / "test_box.mdl";
    if (!Check(!ec && WriteBinaryFile(mdlPath, BuildMinimalTestIdpoMdl()),
               "failed to write temp test_box.mdl"))
    {
        return false;
    }

    const std::string entities =
        "{\n\"classname\" \"worldspawn\"\n}\n"
        "{\n\"classname\" \"misc_model\"\n\"model\" \"progs/test_box.mdl\"\n"
        "\"origin\" \"100 50 -20\"\n\"angles\" \"0 90 0\"\n}\n";
    EditorAssetSource assets;
    EditorScene scene;
    std::string error;
    EditorSceneLoadOptions options;
    options.assets = &assets;
    if (!Check(assets.AddDirectory(tmp.path.string()), "AddDirectory failed") ||
        !Check(LoadEditorSceneBspMemory(BuildMinimalTestBsp29WithEntity(entities), "test_mdl.bsp",
                                        nullptr, scene, error, options),
               error.c_str()) ||
        !Check(scene.aliasInstances.size() == 1 && scene.surfaces.size() == 1,
               "expected 1 aliasInstance and 1 alias surface") ||
        !VerifyMdlBoundsMatchSurface(scene.aliasInstances[0], scene.surfaces[0]))
    {
        return false;
    }

    const int drawnIdx = DrawTestAabbAndCountIndices(scene.aliasInstances[0].boundsMin,
                                                     scene.aliasInstances[0].boundsMax);
    return Check(drawnIdx > 0 && (drawnIdx % 12) == 0,
                 "EmitClippedAabbOutline should emit 12 edges for transformed Q1 mdl AABB");
}

bool TestHighResNormalBakePreservesDetail()
{
    EditorScene scene;
    EditorTexture albedo;
    albedo.name = "low_albedo";
    albedo.width = 16;
    albedo.height = 16;
    albedo.rgba.assign(16u * 16u * 4u, 200u);
    scene.textures.push_back(std::move(albedo));

    EditorTexture normal;
    normal.name = "high_normal";
    normal.width = 64;
    normal.height = 64;
    normal.rgba.assign(64u * 64u * 4u, 128u);
    for (size_t i = 0; i < 64u * 64u; ++i)
    {
        normal.rgba[i * 4u + 2u] = 255u;
        normal.rgba[i * 4u + 3u] = 255u;
    }
    normal.rgba[(10u * 64u + 12u) * 4u + 0u] = 160u;
    scene.textures.push_back(std::move(normal));

    EditorMaterialParams params;
    params.normalTexture = "high_normal";
    params.bumpScale = 1.0f;

    EditorMaterialBakes bakes;
    const std::vector<QrMaterial> pool = { 10, 11 };
    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "low_albedo")
        {
            return 0;
        }
        if (n == "high_normal")
        {
            return 1;
        }
        return -1;
    };
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    g_lastBakedNormal.clear();
    g_lastBakedWidth = 0;
    g_lastBakedHeight = 0;
    bakes.BeginPass();
    const QrMaterial baked = bakes.Get(dummyInstance, "low_albedo", params, scene, pool, resolve);
    bakes.EndPass(dummyInstance);
    bakes.Destroy(dummyInstance);

    const uint8_t boostedNx =
        g_lastBakedNormal.size() > ((10u * 64u + 12u) * 4u)
            ? g_lastBakedNormal[(10u * 64u + 12u) * 4u + 0u]
            : 0u;
    return Check(baked != QR_NO_MATERIAL && g_lastBakedWidth == 64u && g_lastBakedHeight == 64u &&
                     boostedNx > 160u,
                 "EditorMaterialBakes should preserve high-res normal dimensions and slope gain");
}

bool TestBakeInvalidateTexturePreservesUnrelatedMapBakes()
{
    auto makeSolidTex = [](const char *name) {
        EditorTexture tex;
        tex.name = name;
        tex.width = 4;
        tex.height = 4;
        tex.rgba.assign(4u * 4u * 4u, 180u);
        return tex;
    };

    EditorScene scene;
    scene.textures.push_back(makeSolidTex("map_wall"));
    scene.textures.push_back(makeSolidTex("map_wall_norm"));
    scene.textures.push_back(makeSolidTex("preview_skin"));
    scene.textures.push_back(makeSolidTex("preview_skin_gloss"));

    EditorMaterialParams mapParams;
    mapParams.normalTexture = "map_wall_norm";

    EditorMaterialParams previewParams;
    previewParams.glossEnabled = true;
    previewParams.glossTexture = "preview_skin_gloss";

    const std::vector<QrMaterial> pool = { 10, 11, 12, 13 };
    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "map_wall")
            return 0;
        if (n == "map_wall_norm")
            return 1;
        if (n == "preview_skin")
            return 2;
        if (n == "preview_skin_gloss")
            return 3;
        return -1;
    };

    EditorMaterialBakes bakes;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    bakes.BeginPass();
    const QrMaterial mapMat = bakes.Get(dummyInstance, "map_wall", mapParams, scene, pool, resolve);
    const QrMaterial previewMat =
        bakes.Get(dummyInstance, "preview_skin", previewParams, scene, pool, resolve);
    bakes.EndPass(dummyInstance);

    const bool removedPreview = bakes.InvalidateTexture(dummyInstance, 3);
    const bool unrelatedRemoved = bakes.InvalidateTexture(dummyInstance, 99);
    const QrMaterial mapMatAfter =
        bakes.Get(dummyInstance, "map_wall", mapParams, scene, pool, resolve);
    const bool ok = Check(mapMat != QR_NO_MATERIAL && previewMat != QR_NO_MATERIAL &&
                              removedPreview && !unrelatedRemoved && bakes.Count() == 1u &&
                              mapMatAfter == mapMat,
                          "InvalidateTexture should drop only targeted bakes and keep map bakes intact");
    bakes.Destroy(dummyInstance);
    return ok;
}

bool VerifyClearedYamlDroppedOwnedKeys(const std::string &merged)
{
    static constexpr const char *kAbsentKeys[] = {
        "texture_gloss", "texture_normals", "is_light", "bump_scale",
        "light_projector", "light_color", "light_brightness",
    };
    for (const char *key : kAbsentKeys)
    {
        if (!Check(merged.find(key) == std::string::npos,
                   "WriteMerged must drop cleared owned material keys"))
        {
            return false;
        }
    }
    return Check(merged.find("texture_emissive: NONE") != std::string::npos &&
                     merged.find("mirror: false") != std::string::npos &&
                     merged.find("light_upoffset: 12") != std::string::npos &&
                     merged.find("# keep unowned comment") != std::string::npos,
                 "WriteMerged must override shader defaults and keep unowned lines");
}

bool VerifyReloadedClearedParams(const EditorMaterialParams &afterReload)
{
    const bool clearedOk = afterReload.normalTexture.empty() &&
                           afterReload.glossTexture.empty() &&
                           afterReload.emissiveTexture.empty() &&
                           !afterReload.luma && !afterReload.mirror &&
                           !afterReload.lightProjector && !afterReload.hasLightColor;
    const bool floatsOk = std::fabs(afterReload.bumpScale - 1.0f) < 1e-4f &&
                          std::fabs(afterReload.lightBrightness - 1.0f) < 1e-4f;
    return Check(clearedOk && floatsOk,
                 "Reloaded cleared material must stay cleared and disabled");
}

bool TestMaterialYamlClearAndDefaultResetRoundTrip()
{
    const std::filesystem::path tempDir =
        std::filesystem::temp_directory_path() / "qray_material_clear_roundtrip";
    std::error_code ec;
    std::filesystem::remove_all(tempDir, ec);
    std::filesystem::create_directories(tempDir, ec);

    const std::filesystem::path yamlPath = tempDir / "qray.materials.yaml";
    const std::string initialYaml =
        "qray_materials:\n"
        "  - name: models/mapobjects/bitch/orb\n"
        "    # keep unowned comment\n"
        "    light_upoffset: 12\n"
        "    texture_normals: models/mapobjects/bitch/orb_norm.tga\n"
        "    texture_gloss: models/mapobjects/bitch/orb_gloss.tga\n"
        "    texture_emissive: models/mapobjects/bitch/orb\n"
        "    bump_scale: 2.5\n"
        "    mirror: true\n"
        "    is_light: true\n"
        "    light_projector: true\n"
        "    light_color: ff4d4d\n"
        "    light_brightness: 0.5\n";

    std::string err;
    EditorMaterialsDocument doc;
    EditorMaterialParams cleared;
    if (!Check(WriteEditorFile(yamlPath.string(), initialYaml, err) &&
                   doc.Load(yamlPath.string(), err) &&
                   doc.ReadMaterial("models/mapobjects/bitch/orb", cleared),
               "failed to load initial qray.materials.yaml for clear round-trip test"))
    {
        std::filesystem::remove_all(tempDir, ec);
        return false;
    }

    cleared.normalTexture.clear();
    cleared.glossTexture.clear();
    cleared.emissiveTexture.clear();
    cleared.mirror = false;
    cleared.luma = false;
    cleared.bumpScale = 1.0f;
    cleared.lightProjector = false;
    cleared.hasLightColor = false;
    cleared.lightBrightness = 1.0f;

    EditorMaterialEntry entry;
    entry.name = "models/mapobjects/bitch/orb";
    entry.params = cleared;
    entry.clearDefaultEmissive = true;
    entry.clearDefaultMirror = true;

    const std::string merged = doc.WriteMerged({ entry });
    EditorMaterialsDocument reloaded;
    EditorMaterialParams afterReload;
    afterReload.emissiveTexture = "models/mapobjects/bitch/orb";
    afterReload.mirror = true;
    const bool savedOk = WriteEditorFile(yamlPath.string(), merged, err) &&
                         reloaded.Load(yamlPath.string(), err) &&
                         reloaded.ReadMaterial("models/mapobjects/bitch/orb", afterReload);

    const bool checksOk = Check(savedOk, "failed to save/reload cleared material") &&
                          VerifyClearedYamlDroppedOwnedKeys(merged) &&
                          VerifyReloadedClearedParams(afterReload);

    std::filesystem::remove_all(tempDir, ec);
    return checksOk;
}

bool VerifyHeatHazeLightsRoundTrip()
{
    EditorLevelLight pointLight = MakeSampleLevelLight("light", 40.0f, true, false, false);
    pointLight.heatHaze = true;
    pointLight.heatHazeStrength = 2.25f;
    pointLight.heatHazeRadius = 1.4f;
    pointLight.heatHazeHeight = 2.8f;

    EditorLevelLight spotLight = MakeSampleLevelLight("custom", 120.0f, true, false, true);
    spotLight.heatHaze = true;
    spotLight.heatHazeStrength = 0.65f;
    spotLight.heatHazeRadius = 0.5f;
    spotLight.heatHazeHeight = 3.2f;

    EditorLevelDocument doc;
    const std::string saved =
        doc.WriteMerged("test_level", EditorLevelSky{}, EditorLevelFog{}, { pointLight, spotLight });
    if (!Check(saved.find("heat_haze: true") != std::string::npos &&
                   saved.find("heat_haze_strength:") != std::string::npos &&
                   saved.find("heat_haze_radius:") != std::string::npos &&
                   saved.find("heat_haze_height:") != std::string::npos,
               "heat_haze keys missing from serialized lights YAML"))
    {
        return false;
    }

    EditorLevelDocument reloaded;
    reloaded.LoadFromText(saved);
    const EditorLevelDocument::ReadResult read = reloaded.ReadLevel("test_level");
    if (!Check(read.hasLights && read.lights.size() == 2u, "heat_haze light count mismatch"))
    {
        return false;
    }
    const bool roundTripOk =
        read.lights[0].heatHaze && Near(read.lights[0].heatHazeStrength, 2.25f) &&
        Near(read.lights[0].heatHazeRadius, 1.4f) && Near(read.lights[0].heatHazeHeight, 2.8f) &&
        read.lights[1].heatHaze && Near(read.lights[1].heatHazeStrength, 0.65f) &&
        Near(read.lights[1].heatHazeRadius, 0.5f) && Near(read.lights[1].heatHazeHeight, 3.2f);
    if (!Check(roundTripOk, "heat_haze light values failed YAML round-trip"))
    {
        return false;
    }

    EditorLevelLight resetLight = pointLight;
    resetLight.heatHaze = false;
    resetLight.heatHazeStrength = 1.0f;
    resetLight.heatHazeRadius = 0.75f;
    resetLight.heatHazeHeight = 1.5f;
    const std::string resetSaved =
        reloaded.WriteMerged("test_level", EditorLevelSky{}, EditorLevelFog{}, { resetLight });
    return Check(resetSaved.find("heat_haze") == std::string::npos,
                 "resetting light heat_haze to defaults must drop heat_haze keys");
}

bool VerifyHeatHazeMaterialsRoundTrip()
{
    EditorMaterialEntry entry;
    entry.name = "textures/test_brazier";
    entry.params.heatHaze = true;
    entry.params.heatHazeStrength = 1.85f;
    entry.params.heatHazeRadius = 0.9f;
    entry.params.heatHazeHeight = 2.4f;

    EditorMaterialsDocument doc;
    const std::string saved = doc.WriteMerged({ entry });
    if (!Check(saved.find("heat_haze: true") != std::string::npos &&
                   saved.find("heat_haze_strength:") != std::string::npos &&
                   saved.find("heat_haze_radius:") != std::string::npos &&
                   saved.find("heat_haze_height:") != std::string::npos,
               "heat_haze keys missing from serialized materials YAML"))
    {
        return false;
    }

    EditorMaterialsDocument reloaded;
    reloaded.LoadFromText(saved);
    EditorMaterialParams parsed;
    if (!Check(reloaded.ReadMaterial("textures/test_brazier", parsed),
               "failed to read heat_haze material back"))
    {
        return false;
    }
    const bool parsedOk = parsed.heatHaze && Near(parsed.heatHazeStrength, 1.85f) &&
                          Near(parsed.heatHazeRadius, 0.9f) && Near(parsed.heatHazeHeight, 2.4f);
    if (!Check(parsedOk, "heat_haze material values failed YAML round-trip"))
    {
        return false;
    }

    entry.params.heatHaze = false;
    entry.params.heatHazeStrength = 1.0f;
    entry.params.heatHazeRadius = 0.0f;
    entry.params.heatHazeHeight = 1.5f;
    const std::string resetSaved = reloaded.WriteMerged({ entry });
    return Check(resetSaved.find("heat_haze") == std::string::npos,
                 "resetting material heat_haze to defaults must drop heat_haze keys");
}

bool TestHeatHazeYamlRoundTrip()
{
    return VerifyHeatHazeLightsRoundTrip() && VerifyHeatHazeMaterialsRoundTrip();
}

EditorLightClipboard BuildSampleLightClipboard()
{
    EditorLight sceneLight;
    sceneLight.position[0] = 100.0f;
    sceneLight.position[1] = 200.0f;
    sceneLight.position[2] = 50.0f;
    sceneLight.hasOffset = true;
    sceneLight.offset[0] = 5.0f;
    sceneLight.offset[1] = -10.0f;
    sceneLight.offset[2] = 15.0f;
    sceneLight.className = "light";
    sceneLight.emitterUniqueID = 42u;
    sceneLight.modelSizeMeters = 1.5f;
    sceneLight.enabled = false;
    sceneLight.intensity = 600.0f;

    EditorLight customLight;
    customLight.position[0] = 125.0f;
    customLight.position[1] = 210.0f;
    customLight.position[2] = 65.0f;
    customLight.spot = true;
    customLight.angleOuter = 40.0f;

    EditorLightClipboard clip;
    clip.lights = BuildCopiedLights({ sceneLight }, { 0, 0, -1 }, 0, { customLight }, { 0 }, 0);
    clip.copyCameraForward[0] = 1.0f;
    return clip;
}

bool TestLightClipboardCopy()
{
    const auto floatEq = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    const EditorLightClipboard clip = BuildSampleLightClipboard();
    if (!Check(clip.lights.size() == 2u, "BuildCopiedLights count/dedup mismatch"))
    {
        return false;
    }

    const EditorLight &c0 = clip.lights[0];
    const bool posOk = !c0.hasOffset && floatEq(c0.offset[0], 0.0f) &&
                       floatEq(c0.offset[1], 0.0f) && floatEq(c0.offset[2], 0.0f) &&
                       floatEq(c0.position[0], 105.0f) && floatEq(c0.position[1], 190.0f) &&
                       floatEq(c0.position[2], 65.0f);
    const bool metaOk = c0.className.empty() && c0.emitterUniqueID == 0u &&
                        floatEq(c0.modelSizeMeters, 0.0f) && c0.enabled &&
                        floatEq(c0.intensity, 600.0f);
    return Check(posOk && metaOk, "BuildCopiedLights sanitization / offset fold failed");
}

bool TestLightClipboardPaste()
{
    const auto floatEq = [](float a, float b) { return std::fabs(a - b) < 1e-3f; };
    EditorLightClipboard clip = BuildSampleLightClipboard();

    const float samePos[3] = { 4.0f, 0.0f, 0.0f };
    const float forward[3] = { 1.0f, 0.0f, 0.0f };
    const std::vector<EditorLight> paste1 = BuildPastedLights(clip, samePos, forward, 16.0f, 96.0f);
    const std::vector<EditorLight> paste2 = BuildPastedLights(clip, samePos, forward, 16.0f, 96.0f);
    const bool inPlaceOk = paste1.size() == 2u && paste2.size() == 2u &&
                           floatEq(paste1[0].position[0], 105.0f) &&
                           floatEq(paste1[0].position[2], 81.0f) &&
                           floatEq(paste1[1].position[0], 125.0f) &&
                           floatEq(paste2[1].position[2], 97.0f);

    const float movedPos[3] = { 500.0f, 100.0f, 50.0f };
    const std::vector<EditorLight> paste3 =
        BuildPastedLights(clip, movedPos, forward, 16.0f, 96.0f);
    const bool movedOk = paste3.size() == 2u &&
                         floatEq(paste3[0].position[0], 586.0f) &&
                         floatEq(paste3[0].position[1], 90.0f) &&
                         floatEq(paste3[1].position[0], 606.0f) &&
                         floatEq(paste3[1].position[1], 110.0f);
    return Check(inPlaceOk && movedOk, "BuildPastedLights stepping / group placement failed");
}

struct ScopedTempTestDir
{
    std::filesystem::path dir;

    explicit ScopedTempTestDir(const char *suffix)
        : dir(std::filesystem::temp_directory_path() / suffix)
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
        std::filesystem::create_directories(dir, ec);
    }

    ~ScopedTempTestDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(dir, ec);
    }
};

bool VerifyAiUpscaleFitDimensions()
{
    uint32_t fitW = 0;
    uint32_t fitH = 0;
    ComputeEditorAiUpscaleFitDimensions(64u, 64u, 768u, fitW, fitH);
    const bool sqOk = (fitW == 768u && fitH == 768u);
    ComputeEditorAiUpscaleFitDimensions(128u, 64u, 768u, fitW, fitH);
    const bool wideOk = (fitW == 768u && fitH == 384u);
    ComputeEditorAiUpscaleFitDimensions(32u, 64u, 256u, fitW, fitH);
    const bool minOk = (fitW == 256u && fitH == 512u);
    ComputeEditorAiUpscaleFitDimensions(16u, 128u, 768u, fitW, fitH);
    const bool skinnyOk = (fitW == 128u && fitH == 768u && (fitW % 64u) == 0u &&
                           (fitH % 64u) == 0u);
    return Check(sqOk && wideOk && minOk && skinnyOk,
                 "ComputeEditorAiUpscaleFitDimensions mismatch");
}

bool VerifyAiLocalConfigAliases(const std::filesystem::path &cfgPath)
{
    static constexpr const char *kLegacyNames[] = {
        "deepbump",
        "local",
        "lotus_depth_d",
        "lotus_normal_d",
    };
    for (const char *legacy : kLegacyNames)
    {
        {
            std::ofstream f(cfgPath, std::ios::binary | std::ios::trunc);
            f << "{\n  \"active_backend\": \"" << legacy << "\",\n  \"processing_res\": 768\n}\n";
        }
        EditorAiLocalConfig cfg;
        std::string err;
        if (!Check(LoadEditorAiLocalConfig(cfgPath, cfg, err) &&
                       cfg.activeBackend == EditorAiBackend::PbrFusion4,
                   (std::string("Legacy alias failed mapping to PbrFusion4: ") + legacy).c_str()))
        {
            return false;
        }
    }
    return true;
}

bool VerifyAiLocalConfigPersistence(const std::filesystem::path &cfgPath,
                                   const std::filesystem::path &tmpDir)
{
    EditorAiLocalConfig cfg;
    std::string err;
    if (!Check(LoadEditorAiLocalConfig(cfgPath, cfg, err) &&
                   cfg.activeBackend == EditorAiBackend::PbrFusion4 && cfg.processingRes == 768u,
               "missing ai_local.json should default to PbrFusion4 at 768 px"))
    {
        return false;
    }

    const bool idOk =
        std::string(EditorAiBackendId(EditorAiBackend::PbrFusion4)) == "pbrfusion4" &&
        std::string(EditorAiBackendDisplayName(EditorAiBackend::PbrFusion4)) ==
            "PBRFusion4 (GGUF)" &&
        std::string(EditorAiBackendModelFilename(EditorAiBackend::PbrFusion4)) ==
            "pbrfusion4-fp16.gguf";
    if (!Check(idOk, "PbrFusion4 backend identifiers mismatch"))
    {
        return false;
    }

    cfg.activeBackend = EditorAiBackend::StableDelight;
    cfg.processingRes = 128u; // Should clamp to >= 512.
    cfg.modelsDir = tmpDir.string();
    if (!Check(SaveEditorAiLocalConfig(cfgPath, cfg, err) &&
                   LoadEditorAiLocalConfig(cfgPath, cfg, err) &&
                   cfg.activeBackend == EditorAiBackend::StableDelight &&
                   cfg.processingRes == 512u && cfg.modelsDir == tmpDir.string(),
               "ai_local.json save/reload or processingRes clamping failed"))
    {
        return false;
    }

    cfg.activeBackend = EditorAiBackend::PbrFusion4;
    cfg.processingRes = 1024u;
    return Check(SaveEditorAiLocalConfig(cfgPath, cfg, err) &&
                     LoadEditorAiLocalConfig(cfgPath, cfg, err) &&
                     cfg.activeBackend == EditorAiBackend::PbrFusion4 && cfg.processingRes == 1024u,
                 "ai_local.json 1024 px round-trip failed");
}

bool TestAiLocalConfigAndUpscaleFit()
{
    ScopedTempTestDir tmp("qray_test_ai_local");
    const std::filesystem::path cfgPath = tmp.dir / "ai_local.json";
    if (!VerifyAiLocalConfigPersistence(cfgPath, tmp.dir) || !VerifyAiLocalConfigAliases(cfgPath))
    {
        return false;
    }

    const std::filesystem::path dummyModel = tmp.dir / "pbrfusion4-fp16.gguf";
    {
        std::ofstream mf(dummyModel, std::ios::binary);
        mf << "gguf";
    }
    const std::filesystem::path resolved =
        ResolveEditorAiModelPath(EditorAiBackend::PbrFusion4, "", tmp.dir.string());
    if (!Check(resolved == dummyModel.lexically_normal(),
               "ResolveEditorAiModelPath failed finding modelsDir GGUF file"))
    {
        return false;
    }

    return VerifyAiUpscaleFitDimensions();
}

void BuildTestBumpField(uint32_t size, std::vector<float> &height, std::vector<uint8_t> &diffuse)
{
    height.assign(size_t(size) * size, 0.0f);
    diffuse.assign(size_t(size) * size * 4u, 140u);
    for (uint32_t y = 0; y < size; y++)
    {
        for (uint32_t x = 0; x < size; x++)
        {
            diffuse[(size_t(y) * size + x) * 4u + 3u] = 255u;
            if (x >= 10u && x < 22u && y >= 10u && y < 22u)
            {
                height[size_t(y) * size + x] = 1.0f;
            }
        }
    }
}

bool VerifyTgaWriteDecodeRoundTrip(uint32_t size, const std::vector<uint8_t> &norm)
{
    ScopedTempTestDir tmp("qray_test_ai_tga");
    const std::filesystem::path tgaPath = tmp.dir / "sub" / "normal.tga";
    if (!Check(WriteEditorRgbaTga(tgaPath, size, size, norm), "WriteEditorRgbaTga failed"))
    {
        return false;
    }
    std::ifstream f(tgaPath, std::ios::binary);
    const std::vector<uint8_t> encoded{ std::istreambuf_iterator<char>(f),
                                        std::istreambuf_iterator<char>() };
    uint32_t decW = 0;
    uint32_t decH = 0;
    std::vector<uint8_t> decoded;
    return Check(DecodeEditorImageRgba(encoded, decW, decH, decoded) && decW == size &&
                     decH == size && decoded == norm,
                 "TGA write/decode round-trip mismatch");
}

bool TestAiHeightToNormalAndInvertHeight()
{
    constexpr uint32_t kSize = 32u;
    std::vector<float> height;
    std::vector<uint8_t> diffuse;
    BuildTestBumpField(kSize, height, diffuse);

    EditorAiNormalParams p;
    p.strength = 1.2f;
    p.microDetail = 0.0f;
    p.invertHeight = false;
    std::vector<uint8_t> norm;
    BuildEditorNormalMapFromHeight(height, kSize, kSize, &diffuse, p, norm);

    p.invertHeight = true;
    std::vector<uint8_t> inv;
    BuildEditorNormalMapFromHeight(height, kSize, kSize, &diffuse, p, inv);

    const size_t flatIdx = (size_t(16) * kSize + 16u) * 4u;
    const size_t leftIdx = (size_t(16) * kSize + 10u) * 4u;
    const size_t topIdx = (size_t(10) * kSize + 16u) * 4u;
    const bool centerFlat =
        norm[flatIdx + 0] == 128u && norm[flatIdx + 1] == 128u && norm[flatIdx + 2] == 255u;
    const bool signFlipped = norm[leftIdx + 0] < 128u && inv[leftIdx + 0] > 128u &&
                             norm[topIdx + 1] < 128u && inv[topIdx + 1] > 128u;
    if (!Check(centerFlat && signFlipped,
               "Invert Height must flip convex bump into concave recess"))
    {
        return false;
    }

    std::vector<uint8_t> litPos;
    std::vector<uint8_t> litInv;
    BuildEditorNormalLitPreviewRgba(diffuse, norm, kSize, kSize, -90.0f, litPos);
    BuildEditorNormalLitPreviewRgba(diffuse, inv, kSize, kSize, -90.0f, litInv);
    const size_t botIdx = (size_t(21) * kSize + 16u) * 4u;
    if (!Check(litPos[topIdx] > litPos[botIdx] && litInv[botIdx] > litInv[topIdx],
               "Lit Preview shading must invert top vs bottom rim luminance on Invert Height"))
    {
        return false;
    }

    return VerifyTgaWriteDecodeRoundTrip(kSize, norm);
}

bool TestAiGlossAndEmissiveAdjustments()
{
    std::vector<uint8_t> rawGloss = { 64, 64, 64, 255, 192, 192, 192, 255 };
    std::vector<uint8_t> adjGloss;
    ApplyEditorGlossAdjustments(rawGloss, 2u, 1u, EditorAiToneParams{ 2.0f, 0.1f }, adjGloss);
    if (!Check(adjGloss.size() == 8u && adjGloss[0] < 64u && adjGloss[4] > 192u,
               "ApplyEditorGlossAdjustments failed contrast scaling"))
    {
        return false;
    }

    std::vector<uint8_t> rawEmiss = { 20, 20, 20, 255, 220, 80, 30, 255 };
    std::vector<uint8_t> adjEmiss;
    ApplyEditorEmissiveAdjustments(rawEmiss, 2u, 1u, EditorAiToneParams{ 1.5f, 0.25f }, adjEmiss);
    return Check(adjEmiss.size() == 8u && adjEmiss[0] == 0u && adjEmiss[4] > 180u,
                 "ApplyEditorEmissiveAdjustments failed threshold clipping");
}

bool VerifyLotusPrepAndDownsample()
{
    std::vector<uint8_t> diffuse(size_t(64) * 64 * 4u, 153u);
    for (size_t i = 0; i < size_t(64) * 64; i++)
    {
        diffuse[i * 4u + 3u] = 255u;
    }

    EditorAiLotusPrep prep;
    PrepareEditorLotusInputNchw(diffuse, 64u, 64u, 512u, true, prep);
    if (!Check(prep.fitW == 512u && prep.fitH == 512u && prep.halo == 64u &&
                   prep.tensor.channels == 3 && prep.tensor.width == 640 &&
                   prep.tensor.height == 640 && (prep.tensor.width % 8) == 0,
               "PrepareEditorLotusInputNchw generated wrong dimensions or halo"))
    {
        return false;
    }

    EditorAiTensorNchw pred = prep.tensor;
    const size_t plane = size_t(pred.width) * size_t(pred.height);
    for (size_t i = 0; i < plane; i++)
    {
        pred.data[0u * plane + i] = 0.2f;
        pred.data[1u * plane + i] = 0.6f;
        pred.data[2u * plane + i] = 0.8f;
    }

    std::vector<float> down;
    DownsampleEditorLotusOutputNchw(pred, prep, 64u, 64u, down);
    return Check(down.size() == size_t(64) * 64 * 3u && std::abs(down[0] - 0.2f) < 0.01f &&
                     std::abs(down[1] - 0.6f) < 0.01f && std::abs(down[2] - 0.8f) < 0.01f,
                 "DownsampleEditorLotusOutputNchw value mismatch");
}

bool VerifySkinnyLotusTrimAlignment()
{
    EditorAiLotusPrep skinnyPrep;
    const std::vector<uint8_t> skinnyDiff(size_t(16) * 128 * 4u, 180u);
    PrepareEditorLotusInputNchw(skinnyDiff, 16u, 128u, 768u, true, skinnyPrep);
    return Check(skinnyPrep.fitW == 128u && skinnyPrep.fitH == 768u && skinnyPrep.halo == 64u &&
                     (skinnyPrep.tensor.width % 64) == 0 && (skinnyPrep.tensor.height % 64) == 0,
                 "PrepareEditorLotusInputNchw must pad skinny 16x128 trims to multiples of 64");
}

void BuildSyntheticAiDiffuseTile(uint32_t size, std::vector<uint8_t> &diffuse)
{
    diffuse.assign(size_t(size) * size * 4u, 48u);
    for (uint32_t y = 0; y < size; y++)
    {
        for (uint32_t x = 0; x < size; x++)
        {
            uint8_t *px = diffuse.data() + (size_t(y) * size + x) * 4u;
            px[3] = 255u;
            if (x >= 16u && x < 48u && y >= 16u && y < 48u)
            {
                px[0] = 200u;
                px[1] = 200u;
                px[2] = 200u;
            }
            if (x >= 28u && x < 36u && y >= 28u && y < 36u)
            {
                px[0] = 255u;
                px[1] = 220u;
                px[2] = 80u;
            }
        }
    }
}

bool VerifyNativeEmissiveInference()
{
    constexpr uint32_t kSize = 64u;
    std::vector<uint8_t> diffuse;
    BuildSyntheticAiDiffuseTile(kSize, diffuse);

    EditorAiInferenceRequest emissiveReq;
    emissiveReq.mapKind = EditorAiMapKind::Emissive;
    emissiveReq.width = kSize;
    emissiveReq.height = kSize;
    emissiveReq.diffuseRgba = diffuse;
    const EditorAiInferenceResult emRes = RunEditorAiTextureInference(emissiveReq);
    const size_t hotIdx = (size_t(32) * kSize + 32u) * 4u;
    return Check(emRes.ok && emRes.rawColorRgba[0] == 0u && emRes.rawColorRgba[hotIdx] > 64u,
                 "Native Emissive extraction failed");
}

bool VerifyDiffusePrepAndUniqueOverridePath()
{
    constexpr uint32_t kGradSize = 32u;
    std::vector<uint8_t> grad(size_t(kGradSize) * kGradSize * 4u, 255u);
    for (uint32_t y = 0; y < kGradSize; y++)
    {
        for (uint32_t x = 0; x < kGradSize; x++)
        {
            const uint8_t v = uint8_t(40u + (x * 180u) / (kGradSize - 1u));
            const size_t i = (size_t(y) * kGradSize + x) * 4u;
            grad[i + 0u] = v;
            grad[i + 1u] = v;
            grad[i + 2u] = v;
        }
    }
    const std::vector<uint8_t> gradOrig = grad;
    std::vector<uint8_t> out;
    PreprocessEditorAiDiffuse(grad, kGradSize, kGradSize, EditorAiDiffusePrepParams{}, out);
    if (!Check(out == grad && grad == gradOrig, "Idle diffuse prep must be exact copy"))
    {
        return false;
    }

    EditorAiDiffusePrepParams flatParams{ 1.0f, 0.0f, false };
    PreprocessEditorAiDiffuse(grad, kGradSize, kGradSize, flatParams, out);
    const int origDiff = int(grad[(kGradSize - 1u) * 4u]) - int(grad[0]);
    const int flatDiff = int(out[(kGradSize - 1u) * 4u]) - int(out[0]);
    if (!Check(out[3] == 255u && grad == gradOrig && std::abs(flatDiff) < origDiff / 2,
               "Flatten lighting must reduce illumination gradient without altering source"))
    {
        return false;
    }

    constexpr uint32_t kStepSize = 16u;
    std::vector<uint8_t> checker(size_t(kStepSize) * kStepSize * 4u, 255u);
    for (uint32_t y = 0; y < kStepSize; y++)
    {
        for (uint32_t x = 0; x < kStepSize; x++)
        {
            const uint8_t v = ((x + y) & 1u) != 0u ? 240u : 20u;
            const size_t i = (size_t(y) * kStepSize + x) * 4u;
            checker[i + 0u] = v;
            checker[i + 1u] = v;
            checker[i + 2u] = v;
        }
    }
    PreprocessEditorAiDiffuse(checker, kStepSize, kStepSize, EditorAiDiffusePrepParams{ 0.0f, 1.0f, true },
                              out);
    return Check(out[0] > 80u && out[4] < 180u, "Pre-smooth must damp high-frequency step contrast");
}

bool VerifyPerKindAiOutputPathsAndOverwrite()
{
    const std::string pNorm =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Normals);
    const std::string pHeight =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Height);
    const std::string pGloss =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Gloss);
    const std::string pEmiss =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Emissive);
    const std::string pUp =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Upscale);
    const std::string pDelit =
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Delight);
    const bool pathsOk =
        pNorm == "textures/normal_map/base_wall/metal1_normals.tga" &&
        pHeight == "textures/height_map/base_wall/metal1_height.tga" &&
        pGloss == "textures/gloss_map/base_wall/metal1_gloss.tga" &&
        pEmiss == "textures/emissive_map/base_wall/metal1_emissive.tga" &&
        pUp == "textures/upscaled/base_wall/metal1_upscaled.tga" &&
        pDelit == "textures/delit/base_wall/metal1_delit.tga" &&
        BuildGeneratedTextureRelativePath("textures/base_wall/metal1", EditorAiMapKind::Normals) ==
            pNorm;

    ScopedTempTestDir tmp("qray_test_overwrite_ai_path");
    const std::vector<uint8_t> first(16u * 4u, 42u);
    const std::vector<uint8_t> second(16u * 4u, 199u);
    const bool wroteBoth = WriteEditorRgbaTga(tmp.dir / pNorm, 4u, 4u, first) &&
                           WriteEditorRgbaTga(tmp.dir / pNorm, 4u, 4u, second);
    std::ifstream in(tmp.dir / pNorm, std::ios::binary | std::ios::ate);
    const bool overwriteOk =
        wroteBoth && in.good() && size_t(in.tellg()) == 18u + 16u * 4u &&
        (in.seekg(18), uint8_t(in.get()) == 199u);
    return Check(pathsOk && overwriteOk,
                 "BuildGeneratedTextureRelativePath per-kind folders and overwrite failed");
}

bool TestAiCppLotusPrepAndWorker()
{
    return VerifyLotusPrepAndDownsample() && VerifySkinnyLotusTrimAlignment() &&
           VerifyDiffusePrepAndUniqueOverridePath() && VerifyPerKindAiOutputPathsAndOverwrite() &&
           VerifyNativeEmissiveInference();
}

bool VerifyWorkerStdoutParsing()
{
    const EditorAiWorkerMessage prog = ParseAiWorkerStdoutLine("PROGRESS 45 UNet tile 2/4");
    const EditorAiWorkerMessage vram =
        ParseAiWorkerStdoutLine("VRAM total=17179869184 free=16106127360 budget=12884901888");
    const EditorAiWorkerMessage prov = ParseAiWorkerStdoutLine("PROVIDER ggml-vulkan (RX 9070)");
    const EditorAiWorkerMessage done = ParseAiWorkerStdoutLine("DONE");
    const EditorAiWorkerMessage err = ParseAiWorkerStdoutLine("ERROR Out of memory");
    const EditorAiWorkerMessage unk = ParseAiWorkerStdoutLine("vk init log line");
    return Check(prog.kind == EditorAiWorkerMsgKind::Progress && prog.percent == 45 &&
                     prog.text == "UNet tile 2/4" &&
                     vram.kind == EditorAiWorkerMsgKind::Vram &&
                     vram.totalVramBytes == 17179869184ULL &&
                     vram.budgetVramBytes == 12884901888ULL &&
                     prov.kind == EditorAiWorkerMsgKind::Provider &&
                     prov.text == "ggml-vulkan (RX 9070)" &&
                     done.kind == EditorAiWorkerMsgKind::Done &&
                     err.kind == EditorAiWorkerMsgKind::Error && err.text == "Out of memory" &&
                     unk.kind == EditorAiWorkerMsgKind::Unknown,
                 "ParseAiWorkerStdoutLine protocol mismatch");
}

bool TestAiWorkerProtocolAndVramBudget()
{
    constexpr uint64_t kGiB = 1ULL << 30;
    const EditorAiVramBudget b16 = ComputeEditorAiVramBudget(16ULL * kGiB, 15ULL * kGiB, 0.75);
    const EditorAiVramBudget bLowFree = ComputeEditorAiVramBudget(16ULL * kGiB, 4ULL * kGiB, 0.75);
    const EditorAiVramBudget b4 = ComputeEditorAiVramBudget(4ULL * kGiB, 4ULL * kGiB, 0.75);
    if (!Check(b16.maxAllowedBytes == 12ULL * kGiB && b16.effectiveBudgetBytes == 12ULL * kGiB &&
                   bLowFree.effectiveBudgetBytes == (4ULL * kGiB - bLowFree.reserveBytes) &&
                   b4.reserveBytes == (512ULL << 20) && b4.effectiveBudgetBytes == 3ULL * kGiB,
               "ComputeEditorAiVramBudget 75% VRAM cap formula mismatch"))
    {
        return false;
    }

    if (!VerifyWorkerStdoutParsing())
    {
        return false;
    }

    ScopedTempTestDir tmp("qray_test_qrai_roundtrip");
    EditorAiTensorNchw src;
    src.channels = 3u;
    src.width = 4u;
    src.height = 2u;
    src.data.assign(24u, 0.375f);
    src.data[13] = 0.875f;
    const std::filesystem::path binPath = tmp.dir / "tensor.qrai";
    std::string ioErr;
    EditorAiTensorNchw dst;
    return Check(WriteAiBinaryTensorFile(binPath, src, ioErr) &&
                     ReadAiBinaryTensorFile(binPath, dst, ioErr) && dst.channels == src.channels &&
                     dst.width == src.width && dst.height == src.height && dst.data == src.data,
                 ("QRAI binary tensor round-trip mismatch: " + ioErr).c_str());
}

bool VerifyOnlineDownloadBehavior()
{
    const char *onlineEnv = std::getenv("QRAY_TEST_ONLINE_DOWNLOAD");
    if (onlineEnv == nullptr || std::string(onlineEnv) != "1")
    {
        return true;
    }

    ScopedTempTestDir tmp("qray_test_ai_online_dl");
    const EditorAiModelDownloadSpec upSpec =
        GetEditorAiModelDownloadSpec(EditorAiBackend::RealPlksrPbrify);
    const std::filesystem::path goodPath = tmp.dir / upSpec.filename;
    EditorAiDownloadProgress progress;
    const EditorAiDownloadResult okRes = DownloadEditorAiFile(
        upSpec.url, goodPath, upSpec.sha256Hex, upSpec.expectedBytes, &progress, nullptr);
    if (!Check(okRes.ok && std::filesystem::is_regular_file(goodPath) &&
                   progress.bytesDownloaded.load() == upSpec.expectedBytes &&
                   okRes.actualSha256 == upSpec.sha256Hex,
               ("Online model download probe failed: " + okRes.errorMessage).c_str()))
    {
        return false;
    }

    const std::filesystem::path badPath = tmp.dir / "bad_upscale.gguf";
    const EditorAiDownloadResult badRes = DownloadEditorAiFile(
        upSpec.url, badPath,
        "0000000000000000000000000000000000000000000000000000000000000000",
        upSpec.expectedBytes, nullptr, nullptr);
    const std::filesystem::path partPath = badPath.string() + ".part";
    return Check(!badRes.ok && badRes.errorMessage.find("SHA-256") != std::string::npos &&
                     !std::filesystem::exists(badPath) && !std::filesystem::exists(partPath),
                 "SHA-256 mismatch must reject file and delete temporary .part");
}

bool VerifyExpectedGgufDownloadSpecs()
{
    const EditorAiModelDownloadSpec pbrSpec =
        GetEditorAiModelDownloadSpec(EditorAiBackend::PbrFusion4);
    const EditorAiModelDownloadSpec delightSpec =
        GetEditorAiModelDownloadSpec(EditorAiBackend::StableDelight);
    const EditorAiModelDownloadSpec upSpec =
        GetEditorAiModelDownloadSpec(EditorAiBackend::RealPlksrPbrify);

    struct ExpectedSpec
    {
        const EditorAiModelDownloadSpec &spec;
        const char *filename;
        const char *url;
        const char *sha256Hex;
        uint64_t bytes;
    };
    const ExpectedSpec cases[] = {
        { pbrSpec, "pbrfusion4-fp16.gguf",
          "https://huggingface.co/f13d/pbrfusion4-fp16.gguf/resolve/main/"
          "pbrfusion4-fp16.gguf",
          "d96e4e97a4f9cfc4e76867cc592aa6de415a7612e27098e53aebc84a63f8a123", 1896418560ULL },
        { delightSpec, "yoso-delight-v0-4-base-fp16.gguf",
          "https://huggingface.co/f13d/yoso-delight-v0-4-base-fp16.gguf/resolve/main/"
          "yoso-delight-v0-4-base-fp16.gguf",
          "5abe8aa64ec7ccf94110fb154ca7d9f1ad94256eb24f5e5c8aec03daf3ed754d", 2596045792ULL },
        { upSpec, "4x-pbrify-rplksrd-v3-fp16.gguf",
          "https://huggingface.co/f13d/4x-pbrify-rplksrd-v3-fp16.gguf/resolve/main/"
          "4x-pbrify-rplksrd-v3-fp16.gguf",
          "492af1d06fb024a55fb3a744fe560bb2bdcca72ef7606355c8c99b325b8a3cbf", 14854656ULL },
    };
    for (const ExpectedSpec &c : cases)
    {
        const bool match = std::string(c.spec.filename) == c.filename &&
                           std::string(c.spec.url) == c.url &&
                           std::string(c.spec.sha256Hex) == c.sha256Hex &&
                           c.spec.expectedBytes == c.bytes;
        if (!Check(match, "GetEditorAiModelDownloadSpec metadata mismatch"))
        {
            return false;
        }
    }
    return true;
}

bool TestAiModelDownloadSpecsAndSha256()
{
    const std::string emptyHash = ComputeEditorBufferSha256Hex(nullptr, 0u);
    if (!Check(emptyHash == "e3b0c44298fc1c149afbf4c8996fb92427ae41e4649b934ca495991b7852b855",
               "SHA-256 empty vector mismatch"))
    {
        return false;
    }

    static constexpr uint8_t kAbc[] = { 'a', 'b', 'c' };
    const std::string abcHash = ComputeEditorBufferSha256Hex(kAbc, sizeof(kAbc));
    if (!Check(abcHash == "ba7816bf8f01cfea414140de5dae2223b00361a396177a9cb410ff61f20015ad",
               "SHA-256 'abc' vector mismatch"))
    {
        return false;
    }

    ScopedTempTestDir tmp("qray_test_sha_file");
    const std::filesystem::path p = tmp.dir / "abc.bin";
    {
        std::ofstream f(p, std::ios::binary);
        f.write("abc", 3);
    }
    std::string fileHash;
    if (!Check(ComputeEditorFileSha256Hex(p, fileHash) && fileHash == abcHash,
               "ComputeEditorFileSha256Hex mismatch"))
    {
        return false;
    }

    if (!VerifyExpectedGgufDownloadSpecs())
    {
        return false;
    }

    return VerifyOnlineDownloadBehavior();
}

bool VerifyLevelEffectsYamlReadAndMerge(EditorLevelDocument &reloaded, EditorLevelFog &outFog)
{
    EditorLevelDocument doc;
    doc.LoadFromText(
        "start:\n"
        "  fog:\n"
        "    color: ffffff\n"
        "    density: 0\n"
        "    enabled: false\n"
        "  effects:\n"
        "    - shape: heat_box\n"
        "      name: custom_zone\n"
        "      origin: 10 20 30\n"
        "      size: 4 6 2.5\n"
        "      custom_tag: keep_me\n"
        "      strength: 0.72\n");

    const EditorLevelDocument::ReadResult initial = doc.ReadLevel("start");
    if (!Check(initial.hasEffects && initial.effects.size() == 1 &&
                   initial.effects[0].name == "custom_zone" &&
                   initial.effects[0].shape == EditorEffectShape::HeatBox &&
                   std::fabs(initial.effects[0].size[1] - 6.0f) < 1e-4f,
               "ReadLevel must parse existing effects block"))
    {
        return false;
    }

    EditorLevelEffect box = initial.effects[0];
    box.radius = 0.45f;
    box.enabled = false;
    EditorLevelEffect cyl;
    cyl.shape = EditorEffectShape::HeatCylinder;
    cyl.name = "torch_1";
    cyl.origin[0] = 80.0f;
    cyl.origin[1] = -40.0f;
    cyl.origin[2] = 16.0f;
    cyl.radius = 0.55f;
    cyl.height = 1.6f;
    cyl.strength = 0.85f;
    cyl.frequency = 2.4f;
    cyl.speed = 1.3f;
    cyl.dispersion = 0.16f;

    const std::string merged = doc.WriteMerged(
        "start", EditorLevelSky{}, initial.fog, {}, false, { box, cyl }, true);
    if (!Check(merged.find("custom_tag: keep_me") != std::string::npos &&
                   merged.find("edge_feather: 0.45") != std::string::npos &&
                   merged.find("enabled: false") != std::string::npos &&
                   merged.find("- shape: heat_cylinder") != std::string::npos,
               "WriteMerged must serialize both shapes and preserve unknown keys"))
    {
        return false;
    }

    outFog = initial.fog;
    reloaded.LoadFromText(merged);
    return true;
}

bool VerifyLevelEffectsYamlRoundTripAndEmpty(const EditorLevelDocument &reloaded,
                                             const EditorLevelFog &fog)
{
    const EditorLevelDocument::ReadResult roundTrip = reloaded.ReadLevel("start");
    if (!Check(roundTrip.hasEffects && roundTrip.effects.size() == 2 &&
                   roundTrip.effects[0].shape == EditorEffectShape::HeatBox &&
                   !roundTrip.effects[0].enabled &&
                   std::fabs(roundTrip.effects[0].radius - 0.45f) < 1e-4f &&
                   roundTrip.effects[1].shape == EditorEffectShape::HeatCylinder &&
                   roundTrip.effects[1].name == "torch_1" &&
                   std::fabs(roundTrip.effects[1].radius - 0.55f) < 1e-4f,
               "Reloaded effects YAML round-trip mismatch"))
    {
        return false;
    }

    const std::string emptyMerged =
        reloaded.WriteMerged("start", EditorLevelSky{}, fog, {}, false, {}, true);
    EditorLevelDocument cleared;
    cleared.LoadFromText(emptyMerged);
    const EditorLevelDocument::ReadResult emptyRead = cleared.ReadLevel("start");
    return Check(emptyRead.hasEffects && emptyRead.effects.empty() &&
                     emptyMerged.find("effects: []") != std::string::npos,
                 "Empty effects deletion must persist as effects: []");
}

bool VerifyLavaHeatEffectClusteringAndPick()
{
    EditorScene scene;
    EditorSurface lava;
    lava.kind = EditorSurfaceKind::Lava;
    auto addQuad = [&lava](float x0, float y0, float x1, float y1, float z) {
        EditorSurfaceFace f;
        f.positions = {
            { { x0, y0, z } }, { { x1, y0, z } }, { { x1, y1, z } }, { { x0, y1, z } },
        };
        lava.faces.push_back(std::move(f));
    };
    addQuad(0.0f, 0.0f, 80.0f, 80.0f, -64.0f);
    addQuad(80.0f, 0.0f, 160.0f, 80.0f, -64.0f);
    addQuad(400.0f, 0.0f, 520.0f, 120.0f, -64.0f);
    scene.surfaces.push_back(std::move(lava));

    const std::vector<EditorLevelEffect> lavaEffects = GenerateLavaHeatEffectsFromScene(scene);
    if (!Check(lavaEffects.size() == 2 &&
                   std::fabs(lavaEffects[0].size[0] - 4.0f) < 1e-3f &&
                   std::fabs(lavaEffects[0].size[1] - 2.0f) < 1e-3f &&
                   std::fabs(lavaEffects[1].size[0] - 3.0f) < 1e-3f &&
                   std::fabs(lavaEffects[1].size[1] - 3.0f) < 1e-3f,
               "GenerateLavaHeatEffectsFromScene must merge touching faces and separate pits"))
    {
        return false;
    }

    const QrDistortionPrimitive prim = MakeDistortionPrimitiveFromEffect(lavaEffects[0], 1u);
    if (!Check(prim.type == QR_DISTORTION_TYPE_HEAT_BOX &&
                   std::fabs(prim.axis.data[0] - 2.0f) < 1e-4f &&
                   std::fabs(prim.axis.data[2] - 1.1f) < 1e-4f,
               "MakeDistortionPrimitiveFromEffect HeatBox conversion mismatch"))
    {
        return false;
    }

    const float rayOrg[3] = { 80.0f, -200.0f, -30.0f };
    const float rayDir[3] = { 0.0f, 1.0f, 0.0f };
    float pickDist = 0.0f;
    return Check(PickEffectVolume(lavaEffects, rayOrg, rayDir, pickDist) == 0 && pickDist > 100.0f,
                 "PickEffectVolume must hit the front lava box");
}

bool TestLevelEffectsYamlAndLavaClustering()
{
    EditorLevelDocument reloaded;
    EditorLevelFog fog;
    return VerifyLevelEffectsYamlReadAndMerge(reloaded, fog) &&
           VerifyLevelEffectsYamlRoundTripAndEmpty(reloaded, fog) &&
           VerifyLavaHeatEffectClusteringAndPick();
}

bool TestSpriteMarkerEmittersAutoInit()
{
    EditorScene scene;
    auto addMarker = [&scene](const char *cls, const char *groupTag, float x, float y, float z) {
        EditorSpriteMarker m;
        m.className = cls;
        m.groupTag = groupTag;
        m.origin[0] = x;
        m.origin[1] = y;
        m.origin[2] = z;
        m.suggestRadius = 0.45f;
        scene.spriteMarkers.push_back(m);
    };
    addMarker("misc_particle", "misc_particle:SKILL/hardskill_particles", 144.0f, -160.0f, 144.0f);
    addMarker("misc_particle", "misc_particle:SKILL/hardskill_particles", 160.0f, -144.0f, 144.0f); // 22 units from the first one
    addMarker("misc_spark", "misc_spark", 1776.0f, -944.0f, 98.0f);

    // A saved emitter already owns the spark marker; the two neighbours have nothing yet.
    std::vector<EditorLevelEffect> effects;
    EditorLevelEffect saved = qray::fx::MakeDefaultSpriteEmitter(qray::fx::PresetId::SparksShower);
    saved.name = "saved_spark";
    saved.origin[0] = 1780.0f;
    saved.origin[1] = -944.0f;
    saved.origin[2] = 98.0f;
    effects.push_back(saved);

    const size_t added = AppendSpriteMarkerEmitters(scene, effects);
    if (!Check(added == 2 && effects.size() == 3,
               "auto-init creates one emitter per marker without its own emitter"))
    {
        return false;
    }
    const std::vector<int32_t> owner = AssignSpriteMarkerEmitters(scene.spriteMarkers, effects);
    const bool everyOwned = owner.size() == 3 && owner[0] == 1 && owner[1] == 2 && owner[2] == 0;
    const bool distinctNames = effects[1].name != effects[2].name;
    const bool sitsOnMarkers = std::fabs(effects[1].origin[0] - 144.0f) < 1e-4f &&
                               std::fabs(effects[2].origin[0] - 160.0f) < 1e-4f;
    if (!Check(everyOwned && distinctNames && sitsOnMarkers &&
                   std::fabs(effects[1].suppressRadius - 0.45f) < 1e-4f &&
                   effects[1].group == "misc_particle:SKILL/hardskill_particles" &&
                   effects[2].group == "misc_particle:SKILL/hardskill_particles" &&
                   effects[0].group == "misc_spark",
               "adjacent markers each get their own emitter and group tags (including backfill)"))
    {
        return false;
    }
    return Check(AppendSpriteMarkerEmitters(scene, effects) == 0,
                 "auto-init is idempotent once every marker has an emitter");
}

bool TestSpriteEmitterLevelEffectsAndMarkers()
{
    EditorLevelEffect fx = qray::fx::MakeDefaultSpriteEmitter(qray::fx::PresetId::FireEmbers);
    fx.name = "boiler_embers";
    fx.origin[0] = 160.0f;
    fx.origin[1] = -80.0f;
    fx.origin[2] = 48.0f;
    fx.direction[0] = 0.0f;
    fx.direction[1] = 1.0f;
    fx.direction[2] = 0.0f;
    fx.spriteFilter = "progs/s_dotsml_wht.spr";
    fx.suppressRadius = 2.0f;
    fx.keepSpriteLight = false;
    fx.smoke.alpha = 0.42f;
    fx.gpu.spawnRate = 33.0f;
    fx.heatHaze = true;
    fx.radius = 0.8f;
    fx.height = 2.5f;

    EditorLevelDocument doc;
    doc.LoadFromText("ad_swamp:\n  fog:\n    density: 0.01\n");
    const std::string written =
        doc.WriteMerged("ad_swamp", EditorLevelSky{}, EditorLevelFog{}, {}, false, { fx }, false);
    EditorLevelDocument reloaded;
    reloaded.LoadFromText(written);
    const EditorLevelDocument::ReadResult res = reloaded.ReadLevel("ad_swamp");
    if (!Check(res.hasEffects && res.effects.size() == 1 && res.effects[0] == fx,
               "EditorLevelDocument must round-trip SpriteEmitter cleanly"))
    {
        return false;
    }

    const std::string secondWrite =
        reloaded.WriteMerged("ad_swamp", EditorLevelSky{}, EditorLevelFog{}, {}, false,
                             res.effects, false);
    if (!Check(written == secondWrite, "SpriteEmitter YAML serialization must be idempotent"))
    {
        return false;
    }

    const float rayOrg[3] = { 160.0f, -200.0f, 48.0f };
    const float rayDir[3] = { 0.0f, 1.0f, 0.0f };
    float pickDist = 0.0f;
    return Check(PickEffectVolume(res.effects, rayOrg, rayDir, pickDist) == 0 && pickDist > 0.0f,
                 "PickEffectVolume must pick SpriteEmitter volumes in viewport");
}

bool VerifyDisplayFitButtonsAndCombos()
{
    const ImGuiStyle &style = ImGui::GetStyle();
    static constexpr const char *kFitButtons[] = {
        "Regenerate",
        "Unload Mod",
        "Download Model (1.25 GB)",
    };
    for (const char *btn : kFitButtons)
    {
        const float fitted = EditorGuiFitButtonWidth(btn);
        const float needed =
            ImGui::CalcTextSize(btn, nullptr, true).x + style.FramePadding.x * 2.0f;
        if (!Check(fitted >= needed - 0.1f,
                   (std::string("EditorGuiFitButtonWidth too narrow for ") + btn).c_str()))
        {
            return false;
        }
    }

    static constexpr const char *kComboA[] = { "768 px (Default)" };
    static constexpr const char *kComboB[] = { "PBRFusion4 (GGUF)" };
    const float wA = EditorGuiComboWidth(kComboA, 1);
    const float needA = ImGui::CalcTextSize(kComboA[0], nullptr, true).x +
                        style.FramePadding.x * 2.0f + ImGui::GetFrameHeight();
    const float wB = EditorGuiComboWidth(kComboB, 1);
    const float needB = ImGui::CalcTextSize(kComboB[0], nullptr, true).x +
                        style.FramePadding.x * 2.0f + ImGui::GetFrameHeight();
    return Check(wA >= needA - 0.1f && wB >= needB - 0.1f,
                 "EditorGuiComboWidth failed to fit item text and dropdown arrow");
}

bool CheckAlignedRowWidgets(float contentMinX, float contentMaxX, float labelLimit,
                            const std::string &ellipsizedLong)
{
    bool chk = true;
    bool clrRst = false;
    bool slRst = false;
    bool texRst = false;
    bool vecRst = false;
    bool browse = false;
    bool aiGen = false;
    float slVal = 0.5f;
    float col[3] = { 0.4f, 0.6f, 0.8f };
    float vec[3] = { 1.0f, 2.0f, 3.0f };
    std::string texPath = "textures/base_wall.tga";
    float slStartX = 0.0f;

    EditorGuiCheckbox("enabled", &chk, { true, true, nullptr, nullptr, &clrRst });
    const ImVec2 rstChkMin = ImGui::GetItemRectMin();
    const ImVec2 rstChkMax = ImGui::GetItemRectMax();
    EditorGuiColorHex("light_color", col, { true, true, nullptr, nullptr, &clrRst });
    const ImVec2 rstClrMin = ImGui::GetItemRectMin();
    const ImVec2 rstClrMax = ImGui::GetItemRectMax();
    EditorGuiSliderFloat("rt_dtal_proxy_model_minarea", &slVal, 0.0f, 1024.0f,
                         { true, true, nullptr, "%.1f", &slRst,
                           [&](const char *) { slStartX = ImGui::GetItemRectMin().x; }, "sl" });
    const ImVec2 rstSlMin = ImGui::GetItemRectMin();
    const ImVec2 rstSlMax = ImGui::GetItemRectMax();
    EditorGuiTexturePath("texture_normals", texPath, &browse,
                         { true, true, nullptr, nullptr, &texRst }, &aiGen);
    const ImVec2 rstTexMin = ImGui::GetItemRectMin();
    const ImVec2 rstTexMax = ImGui::GetItemRectMax();
    EditorGuiVec3Input("origin", vec, 1.0f, { true, true, nullptr, nullptr, &vecRst });
    const ImVec2 rstVecMin = ImGui::GetItemRectMin();
    const ImVec2 rstVecMax = ImGui::GetItemRectMax();
    static constexpr const char *kLightBtns[] = {
        "Teleport", "Clone in world", "Clone here", "Remove",
    };
    EditorGuiButtonRow(kLightBtns, nullptr, 4);
    const ImVec2 lastBtnMin = ImGui::GetItemRectMin();
    const ImVec2 lastBtnMax = ImGui::GetItemRectMax();

    const float resetMinXs[] = { rstChkMin.x, rstClrMin.x, rstTexMin.x, rstVecMin.x };
    const float resetMaxXs[] = { rstChkMax.x, rstClrMax.x, rstSlMax.x, rstTexMax.x, rstVecMax.x };
    bool resetAligned = true;
    for (float x : resetMinXs)
    {
        resetAligned &= Near(x, rstSlMin.x, 1.0f);
    }
    for (float x : resetMaxXs)
    {
        resetAligned &= (x <= contentMaxX + 1.0f);
    }
    const float ellipW = ImGui::CalcTextSize(ellipsizedLong.c_str()).x;
    const bool labelClear = ellipW <= labelLimit + 0.5f && (contentMinX + ellipW <= slStartX);
    const bool buttonsFit =
        lastBtnMin.x >= contentMinX - 0.5f && lastBtnMax.x <= contentMaxX + 0.5f;
    return Check(resetAligned && labelClear && buttonsFit,
                 "UI panel alignment, ellipsize, or button row overflow check failed");
}

bool VerifyPanelRowsAlignment(float displayW, float displayH)
{
    const bool open = EditorGuiBeginPanel("MATERIAL EDITOR", displayW, displayH);
    if (!Check(open && Near(kEditorGuiPanelWidth, 536.0f, 1e-4f) &&
                   Near(kEditorGuiLabelWidth, 176.0f, 1e-4f),
               "panel geometry constants changed unexpectedly"))
    {
        EditorGuiEndPanel();
        return false;
    }

    const ImGuiStyle &style = ImGui::GetStyle();
    EditorGuiBeginScroll("##LayoutTestScroll");
    const float contentMinX = ImGui::GetCursorScreenPos().x;
    const float contentMaxX = contentMinX + ImGui::GetContentRegionAvail().x;
    const float labelLimit =
        std::max(24.0f * EditorGuiScale(),
                 std::round(kEditorGuiLabelWidth * EditorGuiScale()) - style.ItemSpacing.x);
    const std::string ellipsizedLong =
        EditorGuiEllipsize("rt_dtal_proxy_model_minarea", labelLimit);
    const bool ok = CheckAlignedRowWidgets(contentMinX, contentMaxX, labelLimit, ellipsizedLong);
    EditorGuiEndScroll();
    EditorGuiEndPanel();
    return ok;
}

bool TestEditorGuiSpacingAndButtonFitConsistency()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    static constexpr float kCases[][2] = {
        { 1280.0f, 720.0f },
        { 2560.0f, 1440.0f },
        { 3840.0f, 2160.0f },
    };
    for (const auto &dc : kCases)
    {
        io.DisplaySize = ImVec2(dc[0], dc[1]);
        EditorGuiApplyStyle(dc[0], dc[1]);
        ImGui::NewFrame();
        const bool ok = VerifyDisplayFitButtonsAndCombos() && VerifyPanelRowsAlignment(dc[0], dc[1]);
        ImGui::Render();
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

void BuildEmbeddedPbrTestScene(EditorScene &scene)
{
    EditorTexture albedo;
    albedo.name = "shiny_albedo";
    albedo.width = 16;
    albedo.height = 16;
    albedo.rgba.assign(16u * 16u * 4u, 180u);
    albedo.isMetallicEnv = true;
    EditorOverlayStage envStage;
    envStage.isEnvironment = true;
    albedo.shaderStages.push_back(envStage);
    albedo.baseStageIndex = 1u;
    albedo.roughnessMask.assign(16u * 16u, 40u);
    albedo.metallicMask.assign(16u * 16u, 220u);
    scene.textures.push_back(std::move(albedo));

    EditorTexture normal;
    normal.name = "test_norm";
    normal.width = 16;
    normal.height = 16;
    normal.rgba.assign(16u * 16u * 4u, 128u);
    for (size_t i = 0; i < 16u * 16u; ++i)
    {
        normal.rgba[i * 4u + 2u] = 255u;
        normal.rgba[i * 4u + 3u] = 255u;
    }
    scene.textures.push_back(std::move(normal));
}

bool BakeMatchesRmeBytes(EditorMaterialBakes &bakes, const EditorMaterialParams &params,
                         const EditorScene &scene,
                         const std::function<int32_t(const std::string &)> &resolve,
                         uint8_t expectRough, uint8_t expectMetal, uint8_t tol = 0u)
{
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11 };
    g_lastBakedRme.clear();
    g_lastBakedNormal.clear();
    const QrMaterial baked =
        bakes.Get(dummyInstance, "shiny_albedo", params, scene, pool, resolve);
    if (baked == QR_NO_MATERIAL || g_lastBakedRme.empty() || g_lastBakedNormal.empty())
    {
        return false;
    }
    const int d0 = std::abs(int(g_lastBakedRme[0]) - int(expectRough));
    const int d1 = std::abs(int(g_lastBakedRme[1]) - int(expectMetal));
    return d0 <= int(tol) && d1 <= int(tol);
}

bool TestBakeNormalPreservesEmbeddedPbrMasks()
{
    EditorScene scene;
    BuildEmbeddedPbrTestScene(scene);

    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "shiny_albedo")
        {
            return 0;
        }
        return (n == "test_norm") ? 1 : -1;
    };

    EditorMaterialParams params;
    params.normalTexture = "test_norm";
    params.glossEnabled = false;

    EditorMaterialBakes bakes;
    bakes.BeginPass();
    const bool okA = BakeMatchesRmeBytes(bakes, params, scene, resolve, 40u, 220u);

    EditorMaterialParams paramsB = params;
    paramsB.disabledStagesMask = 1u;
    const uint8_t defaultRoughByte = uint8_t(kEditorDefaultRoughness * 255.0f);
    const bool okB = BakeMatchesRmeBytes(bakes, paramsB, scene, resolve, defaultRoughByte, 0u);

    EditorMaterialParams paramsC = params;
    paramsC.disabledStagesMask = 0u;
    paramsC.glossEnabled = true;
    paramsC.roughnessOverride = 0.5f;
    paramsC.metalnessFactor = 0.25f;
    const bool okC = BakeMatchesRmeBytes(bakes, paramsC, scene, resolve, 128u, 64u, 1u);

    return Check(okA && okB && okC,
                 "Normal-map bake must preserve embedded metallic/roughness masks unless env "
                 "stage is disabled or gloss override is active");
}

void BuildParallaxTestScene(EditorScene &scene)
{
    EditorTexture albedo;
    albedo.name = "wall_albedo";
    albedo.width = 4;
    albedo.height = 4;
    albedo.rgba.assign(16u * 4u, 200u);
    scene.textures.push_back(std::move(albedo));

    EditorTexture normal;
    normal.name = "wall_norm";
    normal.width = 4;
    normal.height = 4;
    normal.rgba.assign(16u * 4u, 128u);
    for (size_t i = 0; i < 16u; ++i)
    {
        normal.rgba[i * 4u + 0u] = 160u;
        normal.rgba[i * 4u + 2u] = 250u;
        normal.rgba[i * 4u + 3u] = 255u;
    }
    scene.textures.push_back(std::move(normal));

    EditorTexture heightTex;
    heightTex.name = "wall_height";
    heightTex.width = 4;
    heightTex.height = 4;
    heightTex.rgba.resize(16u * 4u, 255u);
    for (size_t i = 0; i < 16u; ++i)
    {
        heightTex.rgba[i * 4u + 0u] = 72u;
        heightTex.rgba[i * 4u + 1u] = 72u;
        heightTex.rgba[i * 4u + 2u] = 72u;
    }
    scene.textures.push_back(std::move(heightTex));
}

bool VerifyParallaxUploadAndYaml(const EditorMaterialParams &withNormals)
{
    QrGeometryUploadInfo upOpaque = {};
    ApplyEditorMaterial(withNormals, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upOpaque);
    const bool okUpOpaque = Near(upOpaque.layerColors[2].data[2], 0.05f, 1e-5f) &&
                            Near(upOpaque.layerColors[2].data[3], 0.0f, 1e-5f);

    EditorMaterialParams bevelMat = withNormals;
    bevelMat.parallaxMode = EditorParallaxMode::Bevel;
    QrGeometryUploadInfo upBevel = {};
    ApplyEditorMaterial(bevelMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upBevel);
    const bool okUpBevel = Near(upBevel.layerColors[2].data[2], 0.05f, 1e-5f) &&
                           Near(upBevel.layerColors[2].data[3], 1.0f, 1e-5f);

    EditorMaterialParams glassMat = withNormals;
    glassMat.type = EditorMaterialType::Glass;
    glassMat.glassIor = 1.5f;
    glassMat.glassThickness = 2.0f;
    QrGeometryUploadInfo upGlass = {};
    ApplyEditorMaterial(glassMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upGlass);
    const bool okUpGlass = Near(upGlass.layerColors[2].data[2], 0.0f, 1e-5f);

    EditorMaterialParams sssMat = withNormals;
    sssMat.sssEnabled = true;
    sssMat.sssStrength = 0.5f;
    QrGeometryUploadInfo upSss = {};
    ApplyEditorMaterial(sssMat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upSss);
    const bool okUpSss = Near(upSss.layerColors[2].data[2], 0.0f, 1e-5f);

    ScopedTempTestDir tmp("qray_parallax_yaml");
    const std::filesystem::path yamlPath = tmp.dir / "qray.materials.yaml";
    EditorMaterialsDocument doc;
    EditorMaterialEntry entry;
    entry.name = "textures/base_wall/test_pom";
    entry.params = withNormals;
    EditorMaterialEntry bevelEntry;
    bevelEntry.name = "textures/base_wall/test_pom_bevel";
    bevelEntry.params = bevelMat;
    std::string err;
    EditorMaterialsDocument reloaded;
    EditorMaterialParams readBack;
    EditorMaterialParams readBackBevel;
    const bool yamlOk = WriteEditorFile(yamlPath.string(), doc.WriteMerged({ entry, bevelEntry }), err) &&
                        reloaded.Load(yamlPath.string(), err) &&
                        reloaded.ReadMaterial(entry.name, readBack) &&
                        reloaded.ReadMaterial(bevelEntry.name, readBackBevel) &&
                        readBack.heightTexture == "wall_height" &&
                        Near(readBack.parallaxScale, 0.05f, 1e-4f) &&
                        readBack.parallaxMode == EditorParallaxMode::Emboss &&
                        readBackBevel.parallaxMode == EditorParallaxMode::Bevel;
    return okUpOpaque && okUpBevel && okUpGlass && okUpSss && yamlOk;
}

template <typename Resolver>
bool VerifyHeightBakeInvalidation(EditorMaterialBakes &bakes, QrInstance instance,
                                  const EditorMaterialParams &heightOnly,
                                  const EditorScene &scene, const std::vector<QrMaterial> &pool,
                                  const Resolver &resolve)
{
    const size_t before = bakes.Count();
    const int32_t heightIdx = resolve("wall_height");
    const bool invalidated = bakes.InvalidateTexture(instance, heightIdx);
    const bool shrunk = bakes.Count() < before;
    const bool repeat = bakes.InvalidateTexture(instance, heightIdx);
    g_lastBakedNormal.clear();
    const QrMaterial rebaked =
        bakes.Get(instance, "wall_albedo", heightOnly, scene, pool, resolve);
    return invalidated && shrunk && !repeat && rebaked != QR_NO_MATERIAL &&
           g_lastBakedNormal.size() == 16u * 4u && g_lastBakedNormal[3] == 72u;
}

bool TestParallaxHeightBakeUploadAndYamlRoundTrip()
{
    EditorScene scene;
    BuildParallaxTestScene(scene);

    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "wall_albedo")
        {
            return 0;
        }
        if (n == "wall_norm")
        {
            return 1;
        }
        return (n == "wall_height") ? 2 : -1;
    };
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11 };

    EditorMaterialParams withNormals;
    withNormals.normalTexture = "wall_norm";
    withNormals.heightTexture = "wall_height";
    withNormals.parallaxScale = 0.05f;

    EditorMaterialBakes bakes;
    bakes.BeginPass();
    g_lastBakedNormal.clear();
    const QrMaterial bakedA =
        bakes.Get(dummyInstance, "wall_albedo", withNormals, scene, pool, resolve);
    const bool okA = bakedA != QR_NO_MATERIAL && g_lastBakedNormal.size() == 16u * 4u &&
                     g_lastBakedNormal[0] > 160u && g_lastBakedNormal[3] == 72u;

    EditorMaterialParams heightOnly;
    heightOnly.heightTexture = "wall_height";
    heightOnly.parallaxScale = 0.05f;
    g_lastBakedNormal.clear();
    const QrMaterial bakedB =
        bakes.Get(dummyInstance, "wall_albedo", heightOnly, scene, pool, resolve);
    const bool okB = bakedB != QR_NO_MATERIAL && g_lastBakedNormal.size() == 16u * 4u &&
                     g_lastBakedNormal[0] == 128u && g_lastBakedNormal[1] == 128u &&
                     g_lastBakedNormal[2] == 255u && g_lastBakedNormal[3] == 72u;

    return Check(okA && okB && VerifyParallaxUploadAndYaml(withNormals) &&
                     VerifyHeightBakeInvalidation(bakes, dummyInstance, heightOnly, scene, pool,
                                                  resolve),
                 "Parallax height alpha bake, upload channel, and YAML round-trip failed");
}

void BuildRealPlksrSyntheticBuffers(std::vector<uint8_t> &orig, std::vector<uint8_t> &raw)
{
    constexpr uint32_t kOrigW = 8u;
    constexpr uint32_t kOrigH = 8u;
    constexpr uint32_t kRawW = 32u;
    constexpr uint32_t kRawH = 32u;
    orig.assign(kOrigW * kOrigH * 4u, 255u);
    for (uint32_t y = 0u; y < kOrigH; y++)
    {
        for (uint32_t x = 0u; x < kOrigW; x++)
        {
            const size_t idx = (size_t(y) * kOrigW + x) * 4u;
            orig[idx + 0u] = 40u;
            orig[idx + 1u] = 80u;
            orig[idx + 2u] = 120u;
            orig[idx + 3u] = (x < 4u && y < 4u) ? 128u : 255u;
        }
    }
    raw.assign(kRawW * kRawH * 4u, 255u);
    for (uint32_t y = 0u; y < kRawH; y++)
    {
        for (uint32_t x = 0u; x < kRawW; x++)
        {
            const size_t idx = (size_t(y) * kRawW + x) * 4u;
            const bool hi = ((x / 4u + y / 4u) % 2u) == 0u;
            raw[idx + 0u] = hi ? 200u : 60u;
            raw[idx + 1u] = 100u;
            raw[idx + 2u] = 180u;
            raw[idx + 3u] = (x < 16u && y < 16u) ? 128u : 255u;
        }
    }
}

bool VerifyRealPlksrPreviews(const std::vector<uint8_t> &orig, const std::vector<uint8_t> &out4Full)
{
    constexpr uint32_t kOrigW = 8u;
    constexpr uint32_t kOrigH = 8u;
    constexpr uint32_t kRawW = 32u;
    constexpr uint32_t kRawH = 32u;
    std::vector<uint8_t> cmpPreview;
    std::vector<uint8_t> detPreview;
    BuildEditorUpscaleComparePreviewRgba(orig, kOrigW, kOrigH, out4Full, kRawW, kRawH, cmpPreview);
    BuildEditorUpscaleDetailPreviewRgba(orig, kOrigW, kOrigH, out4Full, kRawW, kRawH, detPreview);
    const bool sizeOk =
        cmpPreview.size() == kRawW * kRawH * 4u && detPreview.size() == kRawW * kRawH * 4u;
    const bool pixelsOk =
        cmpPreview[(size_t(10) * kRawW + 4u) * 4u + 0u] == 40u &&
        cmpPreview[(size_t(10) * kRawW + (kRawW / 2u)) * 4u + 0u] == 245u &&
        cmpPreview[(size_t(10) * kRawW + 24u) * 4u + 0u] ==
            out4Full[(size_t(10) * kRawW + 24u) * 4u + 0u] &&
        detPreview[0] != 128u;
    return sizeOk && pixelsOk;
}

bool VerifyRealPlksrAdjustmentAndPreviews()
{
    constexpr uint32_t kOrigW = 8u;
    constexpr uint32_t kOrigH = 8u;
    constexpr uint32_t kRawW = 32u;
    constexpr uint32_t kRawH = 32u;
    std::vector<uint8_t> orig;
    std::vector<uint8_t> raw;
    BuildRealPlksrSyntheticBuffers(orig, raw);

    const EditorAiUpscaleInput in{ orig, kOrigW, kOrigH, raw, kRawW, kRawH };
    EditorAiUpscaleParams p4Full;
    std::vector<uint8_t> out4Full;
    uint32_t outW = 0u;
    uint32_t outH = 0u;
    ApplyEditorUpscaleAdjustments(in, p4Full, out4Full, outW, outH);
    if (!Check(outW == kRawW && outH == kRawH && out4Full == raw,
               "4x full-strength upscale adjustment must match raw buffer"))
    {
        return false;
    }

    EditorAiUpscaleParams p4Zero = p4Full;
    p4Zero.strength = 0.0f;
    std::vector<uint8_t> out4Zero;
    ApplyEditorUpscaleAdjustments(in, p4Zero, out4Zero, outW, outH);
    const bool blendZeroOk = outW == kRawW && outH == kRawH && out4Zero[0] == 40u &&
                             out4Zero[3] == 128u &&
                             out4Zero[(size_t(28) * kRawW + 28u) * 4u + 3u] == 255u;

    EditorAiUpscaleParams p2 = p4Full;
    p2.outputScale = 2;
    p2.sharpen = 0.5f;
    std::vector<uint8_t> out2;
    ApplyEditorUpscaleAdjustments(in, p2, out2, outW, outH);
    const bool down2xOk = outW == 16u && outH == 16u && out2.size() == 16u * 16u * 4u &&
                          out2[3] == 128u && out2[(size_t(12) * 16u + 12u) * 4u + 3u] == 255u;

    return Check(blendZeroOk && down2xOk && VerifyRealPlksrPreviews(orig, out4Full),
                 "RealPLKSR upscale adjustments / 2x downsample / previews failed");
}

bool VerifyLiveRealPlksrWorker()
{
    const std::filesystem::path modelPath =
        ResolveEditorAiModelPath(EditorAiBackend::RealPlksrPbrify);
    if (modelPath.empty() || FindEditorAiWorkerExecutable("").empty())
    {
        return true;
    }

    constexpr uint32_t kSrcW = 32u;
    constexpr uint32_t kSrcH = 32u;
    std::vector<uint8_t> src(kSrcW * kSrcH * 4u, 255u);
    for (uint32_t y = 0u; y < kSrcH; y++)
    {
        for (uint32_t x = 0u; x < kSrcW; x++)
        {
            const size_t idx = (size_t(y) * kSrcW + x) * 4u;
            const bool chk = (((x / 4u) + (y / 4u)) % 2u) == 0u;
            src[idx + 0u] = chk ? 210u : 55u;
            src[idx + 1u] = uint8_t(60u + y * 5u);
            src[idx + 2u] = uint8_t(200u - x * 4u);
            src[idx + 3u] = (x < 16u && y < 16u) ? 128u : 255u;
        }
    }
    EditorAiInferenceRequest req;
    req.backend = EditorAiBackend::RealPlksrPbrify;
    req.mapKind = EditorAiMapKind::Upscale;
    req.width = kSrcW;
    req.height = kSrcH;
    req.seamless = true;
    req.diffuseRgba = std::move(src);
    const EditorAiInferenceResult res = RunEditorAiTextureInference(req);
    if (!Check(res.ok && res.outputWidth == 128u && res.outputHeight == 128u &&
                   res.rawColorRgba.size() == 128u * 128u * 4u,
               ("Live RealPLKSR GGUF inference failed: " + res.errorMessage).c_str()))
    {
        return false;
    }
    const uint8_t alphaTopLeft = res.rawColorRgba[(size_t(24) * 128u + 24u) * 4u + 3u];
    const uint8_t alphaBotRight = res.rawColorRgba[(size_t(96) * 128u + 96u) * 4u + 3u];
    uint8_t minR = 255u;
    uint8_t maxR = 0u;
    for (size_t i = 0u; i < 128u * 128u; i++)
    {
        minR = std::min(minR, res.rawColorRgba[i * 4u + 0u]);
        maxR = std::max(maxR, res.rawColorRgba[i * 4u + 0u]);
    }
    return Check(alphaTopLeft == 128u && alphaBotRight == 255u && (maxR - minR) > 40u,
                 "Live RealPLKSR output alpha preservation or dynamic range check failed");
}

bool TestRealPlksrUpscaleAdjustmentsAndLiveWorker()
{
    const bool idOk =
        std::string(EditorAiBackendId(EditorAiBackend::RealPlksrPbrify)) == "realplksr_pbrify" &&
        std::string(EditorAiBackendDisplayName(EditorAiBackend::RealPlksrPbrify)) ==
            "4x-PBRify RealPLKSR (GGUF)" &&
        std::string(EditorAiBackendModelFilename(EditorAiBackend::RealPlksrPbrify)) ==
            "4x-pbrify-rplksrd-v3-fp16.gguf" &&
        std::string(EditorAiMapKindId(EditorAiMapKind::Upscale)) == "upscaled" &&
        BuildGeneratedTextureRelativePath("textures/base_wall/brick1", EditorAiMapKind::Upscale) ==
            "textures/upscaled/base_wall/brick1_upscaled.tga";
    if (!Check(idOk, "RealPLKSR backend/map kind identifiers mismatch"))
    {
        return false;
    }
    return VerifyRealPlksrAdjustmentAndPreviews() && VerifyLiveRealPlksrWorker();
}

std::vector<float> NormalizeTestFieldPercentile01(std::vector<float> vals)
{
    if (vals.empty())
    {
        return vals;
    }
    std::vector<float> sorted = vals;
    std::sort(sorted.begin(), sorted.end());
    const float lo = sorted[(sorted.size() - 1u) / 100u];
    const float hi = sorted[((sorted.size() - 1u) * 99u) / 100u];
    const float span = std::max(1e-5f, hi - lo);
    for (float &v : vals)
    {
        v = std::clamp((v - lo) / span, 0.0f, 1.0f);
    }
    return vals;
}

float EvalTestSyntheticRelief(int ix, int iy, uint32_t w, uint32_t h, bool seamless)
{
    const auto wrap = [](int c, int n) -> int {
        const int r = c % n;
        return r < 0 ? r + n : r;
    };
    const uint32_t sx = uint32_t(seamless ? wrap(ix, int(w)) : std::clamp(ix, 0, int(w) - 1));
    const uint32_t sy = uint32_t(seamless ? wrap(iy, int(h)) : std::clamp(iy, 0, int(h) - 1));
    const double u = (double(sx) + 0.5) / double(w);
    const double v = (double(sy) + 0.5) / double(h);
    constexpr double kTwoPi = 6.283185307179586;
    const double groove =
        (sx >= w / 4u && sx < (3u * w) / 4u && sy >= h / 4u && sy < (3u * h) / 4u) ? -0.30 : 0.20;
    const double wave = 0.14 * std::sin(kTwoPi * 2.0 * u + 0.4) * std::cos(kTwoPi * 3.0 * v) +
                        0.08 * std::cos(kTwoPi * 5.0 * u - 1.1);
    return float(groove + wave);
}

bool VerifyPbrFusionBilateralEdgePreservation(bool seamless)
{
    constexpr uint32_t kSize = 32u;
    std::vector<float> noisy(size_t(kSize) * kSize, 0.0f);
    for (uint32_t y = 0u; y < kSize; y++)
    {
        for (uint32_t x = 0u; x < kSize; x++)
        {
            const float base = (x < 16u) ? 0.15f : 0.85f;
            const float ripple = (((x + y) & 1u) != 0u) ? 0.03f : -0.03f;
            noisy[size_t(y) * kSize + x] = base + ripple;
        }
    }

    std::vector<float> identity;
    ApplyEditorHeightBilateralSmooth(noisy, kSize, kSize, 0.0f, seamless, identity);
    if (!Check(identity == noisy, "Bilateral smooth with strength 0 must return exact copy"))
    {
        return false;
    }

    std::vector<float> smoothed;
    ApplyEditorHeightBilateralSmooth(noisy, kSize, kSize, 0.25f, seamless, smoothed);
    if (!Check(smoothed.size() == noisy.size(), "Bilateral output size mismatch"))
    {
        return false;
    }

    float maxFlatDev = 0.0f;
    for (uint32_t y = 2u; y < 30u; y++)
    {
        for (uint32_t x = 2u; x < 14u; x++)
        {
            maxFlatDev = std::max(maxFlatDev, std::abs(smoothed[size_t(y) * kSize + x] - 0.15f));
        }
    }
    const float edgeJump =
        smoothed[size_t(16) * kSize + 16u] - smoothed[size_t(16) * kSize + 15u];
    return Check(maxFlatDev < 0.015f && edgeJump > 0.60f,
                 "Bilateral filter must damp flat ripple while preserving sharp relief step");
}

bool VerifyPbrFusionSyncedHeightAndNormals()
{
    constexpr uint32_t kSize = 32u;
    std::vector<float> base(size_t(kSize) * kSize, 0.40f);
    std::vector<uint8_t> diffuse(size_t(kSize) * kSize * 4u, 128u);
    for (uint32_t y = 0u; y < kSize; y++)
    {
        for (uint32_t x = 0u; x < kSize; x++)
        {
            diffuse[(size_t(y) * kSize + x) * 4u + 3u] = 255u;
            if (x >= 10u && x < 22u && y >= 10u && y < 22u)
            {
                base[size_t(y) * kSize + x] = 0.60f;
            }
        }
    }

    EditorAiNormalParams normCfg;
    normCfg.strength = 1.0f;
    normCfg.microDetail = 0.0f;
    normCfg.invertHeight = false;

    std::vector<float> adj1;
    std::vector<float> adj2;
    std::vector<float> adjInv;
    std::vector<uint8_t> hRgba1;
    std::vector<uint8_t> hRgba2;
    std::vector<uint8_t> hRgbaInv;
    BuildEditorAdjustedHeightFieldAndRgba(base, kSize, kSize, false, { 1.0f, 0.0f }, adj1, hRgba1);
    BuildEditorAdjustedHeightFieldAndRgba(base, kSize, kSize, false, { 2.0f, 0.0f }, adj2, hRgba2);
    BuildEditorAdjustedHeightFieldAndRgba(base, kSize, kSize, true, { 1.0f, 0.0f }, adjInv,
                                          hRgbaInv);

    std::vector<uint8_t> norm1;
    std::vector<uint8_t> norm2;
    std::vector<uint8_t> normInv;
    BuildEditorNormalMapFromHeight(adj1, kSize, kSize, &diffuse, normCfg, norm1);
    BuildEditorNormalMapFromHeight(adj2, kSize, kSize, &diffuse, normCfg, norm2);
    BuildEditorNormalMapFromHeight(adjInv, kSize, kSize, &diffuse, normCfg, normInv);

    const size_t leftIdx = (size_t(16) * kSize + 10u) * 4u;
    const size_t topIdx = (size_t(10) * kSize + 16u) * 4u;
    const size_t centerIdx = (size_t(16) * kSize + 16u) * 4u;
    const bool gainSynced = (128 - int(norm2[leftIdx])) > (128 - int(norm1[leftIdx]) + 10);
    const bool invertSynced = hRgbaInv[centerIdx] < hRgbaInv[0] && norm1[leftIdx] < 128u &&
                              normInv[leftIdx] > 128u && norm1[topIdx + 1] < 128u &&
                              normInv[topIdx + 1] > 128u;
    return Check(gainSynced && invertSynced,
                 "Contrast/Gain and Invert Height must propagate 1:1 from height to normals");
}

bool VerifyPbrFusionIntensityBlend()
{
    constexpr uint32_t kSize = 32u;
    std::vector<float> flat(size_t(kSize) * kSize, 0.45f);
    std::vector<uint8_t> diffuse(size_t(kSize) * kSize * 4u, 32u);
    for (uint32_t y = 0u; y < kSize; y++)
    {
        for (uint32_t x = 0u; x < kSize; x++)
        {
            const size_t i = (size_t(y) * kSize + x) * 4u;
            diffuse[i + 3u] = 255u;
            if (x >= 10u && x < 22u && y >= 10u && y < 22u)
            {
                diffuse[i + 0u] = 200u;
                diffuse[i + 1u] = 200u;
                diffuse[i + 2u] = 200u;
            }
        }
    }

    std::vector<float> zeroBlend;
    ApplyEditorHeightIntensityBlend(flat, diffuse, kSize, kSize, 0.0f, zeroBlend);
    if (!Check(zeroBlend == flat, "IntensityBlend=0.0f must preserve height field verbatim"))
    {
        return false;
    }

    std::vector<float> lifted;
    ApplyEditorHeightIntensityBlend(flat, diffuse, kSize, kSize, 0.25f, lifted);
    const float centerH = lifted[size_t(16) * kSize + 16u];
    const float bgH = lifted[size_t(2) * kSize + 2u];
    return Check(lifted.size() == flat.size() && centerH > bgH + 0.5f,
                 "IntensityBlend=0.25f must lift bright plateau relative to dark background");
}

void BuildSpeckledMacroDiffuse(uint32_t size, bool includeMacroPlateau,
                               std::vector<uint8_t> &outDiffuse)
{
    outDiffuse.resize(size_t(size) * size * 4u);
    for (uint32_t y = 0u; y < size; y++)
    {
        for (uint32_t x = 0u; x < size; x++)
        {
            const bool insidePlateau =
                includeMacroPlateau && x >= 16u && x < 48u && y >= 16u && y < 48u;
            const int base = includeMacroPlateau ? (insidePlateau ? 180 : 48) : 128;
            const int grain = (((x & 2u) ^ (y & 2u)) != 0u) ? 45 : -45;
            const uint8_t v = uint8_t(std::clamp(base + grain, 0, 255));
            const size_t i = (size_t(y) * size + x) * 4u;
            outDiffuse[i + 0u] = v;
            outDiffuse[i + 1u] = v;
            outDiffuse[i + 2u] = v;
            outDiffuse[i + 3u] = 255u;
        }
    }
}

bool VerifyPbrFusionFrequencySeparation()
{
    constexpr uint32_t kSize = 64u;
    const std::vector<float> flat(size_t(kSize) * kSize, 0.5f);
    std::vector<uint8_t> macroSpeckled;
    std::vector<uint8_t> flatNoisy;
    BuildSpeckledMacroDiffuse(kSize, true, macroSpeckled);
    BuildSpeckledMacroDiffuse(kSize, false, flatNoisy);

    std::vector<float> blended;
    ApplyEditorHeightIntensityBlend(flat, macroSpeckled, kSize, kSize, 0.25f, blended, true);
    float maxAdjDelta = 0.0f;
    double centerSum = 0.0;
    double bgSum = 0.0;
    size_t bgCount = 0u;
    for (uint32_t y = 22u; y < 42u; y++)
    {
        for (uint32_t x = 22u; x < 41u; x++)
        {
            const size_t idx = size_t(y) * kSize + x;
            maxAdjDelta = std::max(maxAdjDelta, std::abs(blended[idx + 1u] - blended[idx]));
            centerSum += blended[idx];
        }
    }
    for (uint32_t y = 0u; y < 9u; y++)
    {
        for (uint32_t x = 0u; x < 9u; x++)
        {
            bgSum += blended[size_t(y) * kSize + x];
            bgCount++;
        }
    }
    const bool macroSmooth =
        maxAdjDelta < 0.03f && (centerSum / double(20u * 19u)) > (bgSum / double(bgCount)) + 0.5;

    std::vector<float> flatNoisyOut;
    ApplyEditorHeightIntensityBlend(flat, flatNoisy, kSize, kSize, 0.25f, flatNoisyOut, true);
    const bool pureGrainIgnored = (flatNoisyOut == flat);

    EditorAiNormalParams normCfg{};
    normCfg.microDetail = 0.0f;
    std::vector<uint8_t> normFlat;
    BuildEditorNormalMapFromHeight(flat, kSize, kSize, &macroSpeckled, normCfg, normFlat);
    normCfg.microDetail = 0.20f;
    std::vector<uint8_t> normMicro;
    BuildEditorNormalMapFromHeight(flat, kSize, kSize, &macroSpeckled, normCfg, normMicro);
    const size_t p0 = (size_t(28) * kSize + 28u) * 4u;
    const size_t p1 = (size_t(28) * kSize + 29u) * 4u;
    const bool microToNormalsOnly =
        normFlat[p0] == 128u && std::abs(int(normMicro[p0]) - int(normMicro[p1])) >= 8;

    return Check(macroSmooth, "PBR Fusion height blend must keep macro plateau smooth") &&
           Check(pureGrainIgnored, "PBR Fusion height blend must ignore flat diffuse grain") &&
           Check(microToNormalsOnly, "PBR Fusion normals must capture diffuse micro-detail");
}

bool TestPbrFusionBilateralAndSyncedHeightNormal()
{
    return VerifyPbrFusionBilateralEdgePreservation(false) &&
           VerifyPbrFusionBilateralEdgePreservation(true) &&
           VerifyPbrFusionSyncedHeightAndNormals() && VerifyPbrFusionIntensityBlend() &&
           VerifyPbrFusionFrequencySeparation();
}

void BuildGlossMaskBakeTestScene(EditorScene &scene)
{
    EditorTexture albedo{ "m_albedo", 4, 4, std::vector<uint8_t>(16u * 4u, 200u) };
    EditorTexture gloss{ "m_gloss", 4, 4, std::vector<uint8_t>(16u * 4u, 255u) };
    const uint8_t bands[5] = { 0u, 25u, 98u, 180u, 255u };
    for (uint32_t i = 0; i < 16u; i++)
    {
        const uint8_t g = bands[std::min<uint32_t>(i, 4u)];
        gloss.rgba[i * 4u + 0u] = g;
        gloss.rgba[i * 4u + 1u] = g;
        gloss.rgba[i * 4u + 2u] = g;
    }
    EditorTexture normal{ "m_norm", 4, 4, std::vector<uint8_t>(16u * 4u, 128u) };
    for (uint32_t i = 0; i < 16u; i++)
    {
        normal.rgba[i * 4u + 2u] = 255u;
        normal.rgba[i * 4u + 3u] = 200u;
    }
    scene.textures = { std::move(albedo), std::move(gloss), std::move(normal) };
}

int32_t ResolveGlossMaskBakeTestTex(const std::string &n)
{
    if (n == "m_albedo")
    {
        return 0;
    }
    if (n == "m_gloss")
    {
        return 1;
    }
    return (n == "m_norm") ? 2 : -1;
}

bool VerifyMaskedRmeBands(const std::vector<uint8_t> &rme)
{
    return rme.size() == 16u * 4u && rme[0 * 4u + 1u] == 0u && rme[1 * 4u + 1u] == 0u &&
           rme[2 * 4u + 1u] > 20u && rme[2 * 4u + 1u] < 200u && rme[3 * 4u + 1u] >= 225u &&
           rme[4 * 4u + 1u] >= 225u;
}

bool TestGlossMapMasksMetalnessBake()
{
    EditorScene scene;
    BuildGlossMaskBakeTestScene(scene);

    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11, 12 };

    EditorMaterialParams params;
    params.glossEnabled = true;
    params.glossTexture = "m_gloss";
    params.normalTexture = "m_norm";
    params.metalnessFactor = 0.9f;
    params.metalnessFromNormalAlpha = false;

    EditorMaterialBakes bakes;
    bakes.BeginPass();
    g_lastBakedRme.clear();
    const QrMaterial mMasked =
        bakes.Get(dummyInstance, "m_albedo", params, scene, pool, ResolveGlossMaskBakeTestTex);
    const bool maskedOk = (mMasked != QR_NO_MATERIAL) && VerifyMaskedRmeBands(g_lastBakedRme);

    EditorMaterialParams normalAlphaParams = params;
    normalAlphaParams.metalnessFromNormalAlpha = true;
    g_lastBakedRme.clear();
    bakes.Get(dummyInstance, "m_albedo", normalAlphaParams, scene, pool,
              ResolveGlossMaskBakeTestTex);
    const bool normalAlphaOk =
        g_lastBakedRme.size() == 16u * 4u && g_lastBakedRme[0 * 4u + 1u] > 100u;

    EditorMaterialParams noGlossParams;
    noGlossParams.glossEnabled = true;
    noGlossParams.normalTexture = "m_norm";
    noGlossParams.roughnessOverride = 0.7f;
    noGlossParams.metalnessFactor = 0.9f;
    g_lastBakedRme.clear();
    bakes.Get(dummyInstance, "m_albedo", noGlossParams, scene, pool, ResolveGlossMaskBakeTestTex);
    const bool noGlossOk = g_lastBakedRme.size() == 16u * 4u && g_lastBakedRme[1u] >= 225u;

    return Check(maskedOk, "texture_gloss must mask metalness_factor") &&
           Check(normalAlphaOk, "metalness_from_normal_alpha must override gloss mask") &&
           Check(noGlossOk, "gloss-free baked material must preserve metalness_factor");
}

bool VerifyPbrFusionPrepModes()
{
    for (uint32_t res : { 512u, 768u, 1024u })
    {
        const std::vector<uint8_t> sqDiff(size_t(128u) * 128u * 4u, 96u);
        EditorAiLotusPrep prep;
        PrepareEditorLotusInputNchw(sqDiff, 128u, 128u, res, true, prep);
        const bool ok = prep.fitW == res && prep.fitH == res && prep.halo == 64u &&
                        prep.tensor.width == int64_t(res) + 128 &&
                        prep.tensor.height == int64_t(res) + 128;
        if (!Check(ok, "PrepareEditorLotusInputNchw must preserve full resolution + 64px wrap halo"))
        {
            return false;
        }
    }

    const std::vector<uint8_t> atlasDiff(size_t(256u) * 256u * 4u, 96u);
    EditorAiLotusPrep nonSeamless;
    PrepareEditorLotusInputNchw(atlasDiff, 256u, 256u, 768u, false, nonSeamless);
    return Check(nonSeamless.fitW == 768u && nonSeamless.fitH == 768u && nonSeamless.halo == 0u &&
                     nonSeamless.tensor.width == 768 && nonSeamless.tensor.height == 768,
                 "Non-seamless PrepareEditorLotusInputNchw must keep full 768px with 0 halo");
}

bool VerifySyntheticPbrFusionDetrendAndUpsample()
{
    constexpr uint32_t kFit = 64u;
    constexpr uint32_t kHalo = 32u;
    constexpr uint32_t kWork = kFit + 2u * kHalo;

    EditorAiLotusPrep prep;
    prep.fitW = kFit;
    prep.fitH = kFit;
    prep.halo = kHalo;

    EditorAiTensorNchw pred;
    pred.channels = 3;
    pred.width = int64_t(kWork);
    pred.height = int64_t(kWork);
    const size_t plane = size_t(kWork) * size_t(kWork);
    pred.data.resize(3u * plane);

    std::vector<float> expectedRaw(size_t(kFit) * kFit);
    for (uint32_t y = 0; y < kFit; y++)
    {
        for (uint32_t x = 0; x < kFit; x++)
        {
            expectedRaw[size_t(y) * kFit + x] =
                EvalTestSyntheticRelief(int(x), int(y), kFit, kFit, true);
        }
    }
    const std::vector<float> expectedNorm = NormalizeTestFieldPercentile01(expectedRaw);

    for (uint32_t y = 0; y < kWork; y++)
    {
        const int iy = int(y) - int(kHalo);
        const double vy = (double(y) + 0.5 - double(kHalo)) / double(kFit) * 2.0 - 1.0;
        for (uint32_t x = 0; x < kWork; x++)
        {
            const int ix = int(x) - int(kHalo);
            const double ux = (double(x) + 0.5 - double(kHalo)) / double(kFit) * 2.0 - 1.0;
            const double tilt = 0.08 * ux + 0.12 * vy + 0.05 * ux * vy;
            const float val =
                float(double(EvalTestSyntheticRelief(ix, iy, kFit, kFit, true)) + tilt + 0.35);
            const size_t idx = size_t(y) * kWork + x;
            pred.data[0u * plane + idx] = val;
            pred.data[1u * plane + idx] = val;
            pred.data[2u * plane + idx] = val;
        }
    }

    std::vector<float> detrended;
    ExtractEditorPbrFusionHeight(pred, prep, kFit, kFit, detrended);
    if (!Check(detrended.size() == expectedNorm.size(),
               "ExtractEditorPbrFusionHeight output size mismatch"))
    {
        return false;
    }

    float maxErr = 0.0f;
    for (size_t i = 0; i < detrended.size(); i++)
    {
        maxErr = std::max(maxErr, std::abs(detrended[i] - expectedNorm[i]));
    }
    if (!Check(maxErr < 0.01f, "PBRFusion4 wrap-halo linear detrend failed"))
    {
        return false;
    }

    std::vector<float> upsampled;
    ExtractEditorPbrFusionHeight(pred, prep, 128u, 128u, upsampled);
    if (!Check(upsampled.size() == size_t(128u) * 128u,
               "ExtractEditorPbrFusionHeight upsampling output size mismatch"))
    {
        return false;
    }

    EditorAiLotusPrep noHaloPrep;
    noHaloPrep.fitW = kFit;
    noHaloPrep.fitH = kFit;
    noHaloPrep.halo = 0u;
    EditorAiTensorNchw jumpPred;
    jumpPred.channels = 3;
    jumpPred.width = int64_t(kFit);
    jumpPred.height = int64_t(kFit);
    const size_t noHaloPlane = size_t(kFit) * size_t(kFit);
    jumpPred.data.resize(3u * noHaloPlane);
    for (uint32_t y = 0u; y < kFit; y++)
    {
        for (uint32_t x = 0u; x < kFit; x++)
        {
            const float val = 0.25f + 0.40f * (float(x) / float(kFit - 1u)) +
                              0.25f * (float(y) / float(kFit - 1u));
            const size_t idx = size_t(y) * kFit + x;
            jumpPred.data[0u * noHaloPlane + idx] = val;
            jumpPred.data[1u * noHaloPlane + idx] = val;
            jumpPred.data[2u * noHaloPlane + idx] = val;
        }
    }
    std::vector<float> healed;
    ExtractEditorPbrFusionHeight(jumpPred, noHaloPrep, kFit, kFit, healed, true);
    double maxEdgeJump = 0.0;
    for (uint32_t y = 0u; y < kFit; y++)
    {
        maxEdgeJump =
            std::max(maxEdgeJump, std::abs(double(healed[size_t(y) * kFit + kFit - 1u]) -
                                           double(healed[size_t(y) * kFit])));
    }
    for (uint32_t x = 0u; x < kFit; x++)
    {
        maxEdgeJump =
            std::max(maxEdgeJump, std::abs(double(healed[size_t(kFit - 1u) * kFit + x]) -
                                           double(healed[x])));
    }
    return Check(maxEdgeJump < 0.05,
                 "Periodic seam healing (halo=0) must reduce border discontinuity below 0.05");
}

std::vector<uint8_t> MakeDarkPanelTestDiffuse(uint32_t size)
{
    std::vector<uint8_t> img(size_t(size) * size * 4u, 255u);
    for (uint32_t y = 0; y < size; y++)
    {
        for (uint32_t x = 0; x < size; x++)
        {
            const bool seamGap = (x < 6u || x >= size - 6u || y < 6u || y >= size - 6u);
            const bool innerPocket = (x >= 44u && x < 84u && y >= 44u && y < 84u);
            const uint8_t baseLum = seamGap ? 14u : (innerPocket ? 22u : 52u);
            const uint8_t grain = uint8_t(((x * 7u + y * 13u) % 9u));
            const uint8_t v = uint8_t(baseLum + grain);
            const size_t i = (size_t(y) * size + x) * 4u;
            img[i + 0u] = v;
            img[i + 1u] = uint8_t(v > 4u ? v - 4u : 0u);
            img[i + 2u] = uint8_t(v > 8u ? v - 8u : 0u);
        }
    }
    return img;
}

bool InBoxU32(uint32_t x, uint32_t y, uint32_t x0, uint32_t x1, uint32_t y0, uint32_t y1)
{
    return x >= x0 && x < x1 && y >= y0 && y < y1;
}

std::vector<uint8_t> MakeDarkMetalRaisedRuneDiffuse(uint32_t size)
{
    std::vector<uint8_t> img(size_t(size) * size * 4u, 255u);
    for (uint32_t y = 0u; y < size; y++)
    {
        for (uint32_t x = 0u; x < size; x++)
        {
            const bool inOuter = InBoxU32(x, y, 52u, 76u, 28u, 100u) ||
                                 InBoxU32(x, y, 32u, 96u, 52u, 76u);
            const bool inInner = InBoxU32(x, y, 56u, 72u, 32u, 96u) ||
                                 InBoxU32(x, y, 36u, 92u, 56u, 72u);
            const uint8_t grain = uint8_t((x * 7u + y * 13u) % 9u);
            const uint8_t lum = inInner ? 188u : (inOuter ? 160u : uint8_t(32u + grain));
            const size_t i = (size_t(y) * size + x) * 4u;
            img[i + 0u] = lum;
            img[i + 1u] = uint8_t(inOuter ? (lum * 9u) / 10u : (lum > 2u ? lum - 2u : 0u));
            img[i + 2u] = uint8_t(inOuter ? (lum * 3u) / 4u : (lum > 4u ? lum - 4u : 0u));
        }
    }
    return img;
}

double MeanHeightInMask(const std::vector<float> &heights, uint32_t size,
                        const std::function<bool(uint32_t, uint32_t)> &pred)
{
    double sum = 0.0;
    size_t count = 0u;
    for (uint32_t y = 0u; y < size; y++)
    {
        for (uint32_t x = 0u; x < size; x++)
        {
            if (pred(x, y))
            {
                sum += double(heights[size_t(y) * size + x]);
                count++;
            }
        }
    }
    return count > 0u ? (sum / double(count)) : 0.0;
}

bool AllHeightsFinite(const std::vector<float> &heights)
{
    for (float hVal : heights)
    {
        if (!std::isfinite(hVal))
        {
            return false;
        }
    }
    return true;
}

bool IsEdgeBand(uint32_t x, uint32_t y, uint32_t size, uint32_t pad)
{
    return x < pad || x >= size - pad || y < pad || y >= size - pad;
}

double ComputeHeightWrapGap(const std::vector<float> &heights, uint32_t size)
{
    double edgeGapSum = 0.0;
    for (uint32_t y = 0u; y < size; y++)
    {
        edgeGapSum += std::abs(double(heights[size_t(y) * size]) -
                               double(heights[size_t(y) * size + size - 1u]));
    }
    for (uint32_t x = 0u; x < size; x++)
    {
        edgeGapSum += std::abs(double(heights[x]) - double(heights[size_t(size - 1u) * size + x]));
    }
    return edgeGapSum / double(2u * size);
}

bool CheckBorderVsCenterDepthBias(const std::vector<float> &heights, uint32_t size)
{
    if (!AllHeightsFinite(heights))
    {
        return Check(false, "Live PBRFusion4 returned non-finite height");
    }
    const double seamMean = MeanHeightInMask(heights, size, [size](uint32_t x, uint32_t y) {
        return IsEdgeBand(x, y, size, 6u);
    });
    const double innerMean = MeanHeightInMask(heights, size, [](uint32_t x, uint32_t y) {
        return InBoxU32(x, y, 44u, 84u, 44u, 84u);
    });
    const double bezelMean = MeanHeightInMask(heights, size, [size](uint32_t x, uint32_t y) {
        return !IsEdgeBand(x, y, size, 6u) && !InBoxU32(x, y, 44u, 84u, 44u, 84u);
    });
    const double outerBezelMean = MeanHeightInMask(heights, size, [size](uint32_t x, uint32_t y) {
        return !IsEdgeBand(x, y, size, 6u) && !InBoxU32(x, y, 44u, 84u, 44u, 84u) &&
               IsEdgeBand(x, y, size, 24u);
    });
    const double innerBezelMean = MeanHeightInMask(heights, size, [size](uint32_t x, uint32_t y) {
        return !InBoxU32(x, y, 44u, 84u, 44u, 84u) && InBoxU32(x, y, 28u, 100u, 28u, 100u) &&
               !IsEdgeBand(x, y, size, 6u);
    });

    const double wrapGap = ComputeHeightWrapGap(heights, size);
    const double bezelBias = std::abs(outerBezelMean - innerBezelMean);
    return Check(bezelBias < 0.12 && seamMean < innerMean && innerMean < bezelMean &&
                     wrapGap < 0.12,
                 "Live dark-panel PBRFusion4 bezel uniformity, elevation order, or wrap seam failed");
}

bool VerifyLiveDarkPanelPbrFusion()
{
    if (!IsEditorAiWorkerAvailable(".") ||
        ResolveEditorAiModelPath(EditorAiBackend::PbrFusion4, ".").empty())
    {
        return true;
    }

    constexpr uint32_t kSize = 128u;
    EditorAiInferenceRequest req;
    req.backend = EditorAiBackend::PbrFusion4;
    req.mapKind = EditorAiMapKind::Height;
    req.width = kSize;
    req.height = kSize;
    req.processingRes = 768u;
    req.seamless = true;
    req.diffuseRgba = MakeDarkPanelTestDiffuse(kSize);
    const EditorAiInferenceResult res = RunEditorAiTextureInference(req);
    if (!Check(res.ok && res.rawHeight.size() == size_t(kSize) * kSize,
               ("Live PBRFusion4 dark-panel inference failed: " + res.errorMessage).c_str()))
    {
        return false;
    }
    return CheckBorderVsCenterDepthBias(res.rawHeight, kSize);
}

double MeanRectChannelU8(const std::vector<uint8_t> &rgba, uint32_t stride, uint32_t x0,
                         uint32_t x1, uint32_t y0, uint32_t y1, size_t ch)
{
    double sum = 0.0;
    size_t cnt = 0u;
    for (uint32_t y = y0; y < y1; y++)
    {
        for (uint32_t x = x0; x < x1; x++)
        {
            sum += double(rgba[(size_t(y) * stride + x) * 4u + ch]);
            cnt++;
        }
    }
    return cnt > 0u ? (sum / double(cnt)) : 0.0;
}

bool VerifyRaisedRuneElevationAndSlopes(const std::vector<float> &adjHeight,
                                        const std::vector<uint8_t> &diffuse, uint32_t kSize)
{
    const double runeMean = MeanHeightInMask(adjHeight, kSize, [](uint32_t x, uint32_t y) {
        return InBoxU32(x, y, 54u, 74u, 54u, 74u);
    });
    const double bgMean = MeanHeightInMask(adjHeight, kSize, [kSize](uint32_t x, uint32_t y) {
        return IsEdgeBand(x, y, kSize, 24u);
    });
    if (!Check(runeMean > bgMean + 0.05,
               "Live PBRFusion4 raised rune must be strictly higher than dark metal background"))
    {
        return false;
    }

    std::vector<uint8_t> normalRgba;
    BuildEditorNormalMapFromHeight(adjHeight, kSize, kSize, &diffuse, EditorAiNormalParams{},
                                   normalRgba);
    const double leftNx = MeanRectChannelU8(normalRgba, kSize, 30u, 36u, 54u, 74u, 0u);
    const double rightNx = MeanRectChannelU8(normalRgba, kSize, 92u, 98u, 54u, 74u, 0u);
    const double topNy = MeanRectChannelU8(normalRgba, kSize, 54u, 74u, 26u, 32u, 1u);
    const double bottomNy = MeanRectChannelU8(normalRgba, kSize, 54u, 74u, 96u, 102u, 1u);
    return Check(leftNx < 127.0 && rightNx > 129.0 && topNy < 127.0 && bottomNy > 129.0,
                 "Live PBRFusion4 derived normal edge signs must match convex raised rune");
}

bool VerifyLiveRaisedRunePbrFusion()
{
    if (!IsEditorAiWorkerAvailable(".") ||
        ResolveEditorAiModelPath(EditorAiBackend::PbrFusion4, ".").empty())
    {
        return true;
    }

    constexpr uint32_t kSize = 128u;
    const std::vector<uint8_t> diffuse = MakeDarkMetalRaisedRuneDiffuse(kSize);
    EditorAiInferenceRequest req;
    req.backend = EditorAiBackend::PbrFusion4;
    req.mapKind = EditorAiMapKind::Height;
    req.width = kSize;
    req.height = kSize;
    req.processingRes = 768u;
    req.seamless = true;
    req.diffuseRgba = diffuse;
    const EditorAiInferenceResult res = RunEditorAiTextureInference(req);
    if (!Check(res.ok && res.rawHeight.size() == size_t(kSize) * kSize,
               ("Live PBRFusion4 raised-rune inference failed: " + res.errorMessage).c_str()))
    {
        return false;
    }

    std::vector<float> smoothed;
    ApplyEditorHeightBilateralSmooth(res.rawHeight, kSize, kSize, 0.25f, true, smoothed);
    std::vector<float> blended;
    ApplyEditorHeightIntensityBlend(smoothed, diffuse, kSize, kSize, 0.25f, blended);
    std::vector<float> adjHeight;
    std::vector<uint8_t> heightRgba;
    BuildEditorAdjustedHeightFieldAndRgba(blended, kSize, kSize, false, {}, adjHeight, heightRgba);
    return VerifyRaisedRuneElevationAndSlopes(adjHeight, diffuse, kSize);
}

bool TestPbrFusionPrepDetrendAndLiveWorker()
{
    return VerifyPbrFusionPrepModes() && VerifySyntheticPbrFusionDetrendAndUpsample() &&
           VerifyLiveDarkPanelPbrFusion() && VerifyLiveRaisedRunePbrFusion();
}

struct ScopedFormatAdapterGuard
{
    explicit ScopedFormatAdapterGuard(const EditorFormatAdapter &adapter)
    {
        RegisterEditorFormatAdapter(adapter);
    }
    ~ScopedFormatAdapterGuard() { UnregisterEditorFormatAdapter(); }
};

struct MockAdapterState
{
    int loadCalls = 0;
    int extractCalls = 0;
    bool lastParseBspLights = true;
    bool legacyAlwaysPopulate = false;
};

MockAdapterState &GetMockAdapterState()
{
    static MockAdapterState state;
    return state;
}

bool MockCanLoadBsp(const std::vector<uint8_t> &bytes)
{
    return bytes.size() >= 4 && bytes[0] == 'M' && bytes[1] == 'O' && bytes[2] == 'C' &&
           bytes[3] == 'K';
}

bool MockLoadBspScene(const std::vector<uint8_t> &bytes, const std::string &, EditorScene &scene,
                      std::string &error, const EditorSceneLoadOptions &options)
{
    if (!MockCanLoadBsp(bytes))
    {
        error = "bad mock bsp";
        return false;
    }
    MockAdapterState &st = GetMockAdapterState();
    st.loadCalls++;
    st.lastParseBspLights = options.parseBspLights;
    scene.usesExternalLightingModel = true;
    if (st.legacyAlwaysPopulate || options.parseBspLights)
    {
        EditorLight light = MakeTestLight({ 12.0f, 34.0f, 56.0f, 250.0f });
        light.className = "textures/q3/lamp1";
        scene.lights.push_back(light);
        scene.bspLights.push_back(light);
    }
    return true;
}

bool MockExtractBspLights(const std::vector<uint8_t> &bytes, const std::string &,
                          const EditorScene &, std::vector<EditorLight> &outLights,
                          std::string &error, const EditorSceneLoadOptions &options)
{
    if (!MockCanLoadBsp(bytes))
    {
        error = "bad mock bsp";
        return false;
    }
    MockAdapterState &st = GetMockAdapterState();
    st.extractCalls++;
    st.lastParseBspLights = options.parseBspLights;
    outLights.push_back(MakeTestLight({ 1.0f, 2.0f, 3.0f, 300.0f }));
    outLights.push_back(MakeTestLight({ 4.0f, 5.0f, 6.0f, 500.0f }));
    return true;
}

bool CheckOp(bool ok, const std::string &error, const char *fallback)
{
    return Check(ok, error.empty() ? fallback : error.c_str());
}

bool PrepareMinimalLazyBspAssets(const std::filesystem::path &dir, EditorAssetSource &assets)
{
    std::error_code ec;
    std::filesystem::create_directories(dir / "progs", ec);
    const std::filesystem::path mdlPath = dir / "progs" / "test_box.mdl";
    return Check(!ec && WriteBinaryFile(mdlPath, BuildMinimalTestIdpoMdl()),
                 "failed to write lazy test_box.mdl") &&
           Check(assets.AddDirectory(dir.string()), "AddDirectory failed for lazy BSP test");
}

bool VerifyBuiltInBsp29FileAndOptIn(const std::vector<uint8_t> &bspBytes,
                                     const std::filesystem::path &dir,
                                     const EditorAssetSource &assets)
{
    const std::filesystem::path bspPath = dir / "lazy_test.bsp";
    if (!Check(WriteBinaryFile(bspPath, bspBytes), "failed to write lazy_test.bsp"))
    {
        return false;
    }

    EditorSceneLoadOptions defaultOpts;
    defaultOpts.assets = &assets;
    EditorScene loadedScene;
    std::string error;
    const bool loadOk = LoadEditorSceneBsp(bspPath.string(), nullptr, loadedScene, error, defaultOpts);
    if (!CheckOp(loadOk, error, "LoadEditorSceneBsp failed") ||
        !Check(loadedScene.lights.empty() && loadedScene.bspLights.empty(),
               "LoadEditorSceneBsp must default to 0 map lights"))
    {
        return false;
    }

    std::vector<EditorLight> fileLights;
    const bool extOk =
        ExtractEditorSceneBspLights(bspPath.string(), loadedScene, fileLights, error, defaultOpts);
    if (!CheckOp(extOk, error, "ExtractEditorSceneBspLights failed") ||
        !Check(fileLights.size() == 3, "ExtractEditorSceneBspLights expected 3 SP lights"))
    {
        return false;
    }

    EditorScene parsedScene;
    EditorSceneLoadOptions parseOpts = defaultOpts;
    parseOpts.parseBspLights = true;
    const bool optInOk =
        LoadEditorSceneBspMemory(bspBytes, "lazy.bsp", nullptr, parsedScene, error, parseOpts);
    return CheckOp(optInOk, error, "opt-in LoadEditorSceneBspMemory failed") &&
           Check(parsedScene.lights.size() == 3 && parsedScene.bspLights.size() == 3 &&
                     parsedScene.bspLightsExtracted,
                 "opt-in parseBspLights load should populate both lights and bspLights");
}

bool VerifyBuiltInSpAndMpExtraction(const std::vector<uint8_t> &bspBytes, const EditorScene &scene)
{
    std::string error;
    std::vector<EditorLight> spLights;
    const bool spOk =
        ExtractEditorSceneBspLightsMemory(bspBytes, "lazy.bsp", scene, spLights, error);
    if (!CheckOp(spOk, error, "ExtractEditorSceneBspLightsMemory SP failed") ||
        !Check(spLights.size() == 3, "expected 3 SP lights from BSP29"))
    {
        return false;
    }

    const bool fieldsOk =
        spLights[0].className == "light" && Near(spLights[0].intensity, 400.0f) &&
        spLights[1].className == "light_torch_small_walltorch" &&
        Near(spLights[1].position[2], 10.0f + 0.75f * kEditorUnitsPerMeter);
    if (!Check(fieldsOk, "extracted BSP29 light fields mismatch"))
    {
        return false;
    }

    EditorSceneLoadOptions mpOpts;
    mpOpts.multiplayer = true;
    std::vector<EditorLight> mpLights;
    const bool mpOk =
        ExtractEditorSceneBspLightsMemory(bspBytes, "lazy.bsp", scene, mpLights, error, mpOpts);
    return CheckOp(mpOk, error, "ExtractEditorSceneBspLightsMemory MP failed") &&
           Check(mpLights.size() == 2, "MP extraction must inhibit spawnflags 2048 light");
}

bool VerifyBuiltInLazyBspLights()
{
    ScopedTempTestDir tmp("qray_test_lazy_bsp");
    EditorAssetSource assets;
    if (!PrepareMinimalLazyBspAssets(tmp.dir, assets))
    {
        return false;
    }

    const std::string entities =
        "{\n\"classname\" \"worldspawn\"\n}\n"
        "{\n\"classname\" \"misc_model\"\n\"model\" \"progs/test_box.mdl\"\n"
        "\"origin\" \"0 0 0\"\n}\n"
        "{\n\"classname\" \"info_player_start\"\n\"origin\" \"10 20 30\"\n\"angle\" \"90\"\n}\n"
        "{\n\"classname\" \"light\"\n\"origin\" \"100 0 50\"\n\"light\" \"400\"\n}\n"
        "{\n\"classname\" \"light_torch_small_walltorch\"\n\"origin\" \"0 100 10\"\n}\n"
        "{\n\"classname\" \"light\"\n\"origin\" \"-40 0 20\"\n\"spawnflags\" \"2048\"\n}\n";
    const std::vector<uint8_t> bspBytes = BuildMinimalTestBsp29WithEntity(entities);

    EditorSceneLoadOptions opts;
    opts.assets = &assets;
    EditorScene scene;
    std::string error;
    const bool loadOk =
        LoadEditorSceneBspMemory(bspBytes, "lazy.bsp", nullptr, scene, error, opts);
    if (!CheckOp(loadOk, error, "LoadEditorSceneBspMemory failed") ||
        !Check(scene.hasCamera && scene.lights.empty() && scene.bspLights.empty() &&
                   !scene.bspLightsExtracted,
               "default BSP29 load must skip default light generation while preserving spawn"))
    {
        return false;
    }

    return VerifyBuiltInSpAndMpExtraction(bspBytes, scene) &&
           VerifyBuiltInBsp29FileAndOptIn(bspBytes, tmp.dir, assets);
}

bool VerifyLegacyAdapterLazyStripping()
{
    MockAdapterState &st = GetMockAdapterState();
    st = MockAdapterState{};
    st.legacyAlwaysPopulate = true;

    EditorFormatAdapter adapter;
    adapter.canLoadBspMemory = MockCanLoadBsp;
    adapter.loadBspSceneMemory = MockLoadBspScene;
    ScopedFormatAdapterGuard guard(adapter);

    const std::vector<uint8_t> mockBytes = { 'M', 'O', 'C', 'K', 0, 1, 2, 3 };
    EditorScene scene;
    std::string error;
    const bool loadOk = LoadEditorSceneBspMemory(mockBytes, "mock.bsp", nullptr, scene, error);
    return CheckOp(loadOk, error, "legacy adapter load failed") &&
           Check(scene.lights.empty() && scene.bspLights.size() == 1 && scene.bspLightsExtracted,
                 "legacy adapter default load must strip scene.lights while keeping bspLights");
}

bool VerifyGatedAdapterFallbackExtract()
{
    const std::vector<uint8_t> mockBytes = { 'M', 'O', 'C', 'K', 0, 1, 2, 3 };
    MockAdapterState &st = GetMockAdapterState();
    st = MockAdapterState{};

    EditorFormatAdapter gatedAdapter;
    gatedAdapter.canLoadBspMemory = MockCanLoadBsp;
    gatedAdapter.loadBspSceneMemory = MockLoadBspScene;
    ScopedFormatAdapterGuard guard(gatedAdapter);

    EditorScene scene;
    std::string error;
    const bool loadOk = LoadEditorSceneBspMemory(mockBytes, "mock.bsp", nullptr, scene, error);
    if (!CheckOp(loadOk, error, "gated adapter load failed") ||
        !Check(!st.lastParseBspLights && scene.lights.empty() && scene.bspLights.empty() &&
                   !scene.bspLightsExtracted,
               "gated adapter default load must leave lights empty"))
    {
        return false;
    }

    std::vector<EditorLight> extracted;
    const bool extOk =
        ExtractEditorSceneBspLightsMemory(mockBytes, "mock.bsp", scene, extracted, error);
    return CheckOp(extOk, error, "fallback adapter extract failed") &&
           Check(st.lastParseBspLights && extracted.size() == 1,
                 "fallback adapter extraction must pass parseBspLights=true");
}

bool VerifyDedicatedAdapterExtract()
{
    const std::vector<uint8_t> mockBytes = { 'M', 'O', 'C', 'K', 0, 1, 2, 3 };
    MockAdapterState &st = GetMockAdapterState();
    st = MockAdapterState{};

    EditorFormatAdapter adapter;
    adapter.canLoadBspMemory = MockCanLoadBsp;
    adapter.loadBspSceneMemory = MockLoadBspScene;
    adapter.extractBspLightsMemory = MockExtractBspLights;
    ScopedFormatAdapterGuard guard(adapter);

    EditorScene scene;
    std::string error;
    const bool loadOk = LoadEditorSceneBspMemory(mockBytes, "mock.bsp", nullptr, scene, error);
    if (!CheckOp(loadOk, error, "dedicated adapter load failed") ||
        !Check(st.loadCalls == 1 && st.extractCalls == 0 && scene.lights.empty() &&
                   !scene.bspLightsExtracted,
               "default load must not invoke extractBspLightsMemory"))
    {
        return false;
    }

    std::vector<EditorLight> extracted;
    const bool extOk =
        ExtractEditorSceneBspLightsMemory(mockBytes, "mock.bsp", scene, extracted, error);
    return CheckOp(extOk, error, "dedicated adapter extract failed") &&
           Check(st.loadCalls == 1 && st.extractCalls == 1 && st.lastParseBspLights &&
                     extracted.size() == 2,
                 "dedicated extractBspLightsMemory must bypass full scene reload");
}

bool TestLazyBspLightExtraction()
{
    return VerifyBuiltInLazyBspLights() && VerifyLegacyAdapterLazyStripping() &&
           VerifyGatedAdapterFallbackExtract() && VerifyDedicatedAdapterExtract();
}

bool MockLoadBspSceneNoLights(const std::vector<uint8_t> &bytes, const std::string &,
                              EditorScene &scene, std::string &error,
                              const EditorSceneLoadOptions &options)
{
    if (!MockCanLoadBsp(bytes))
    {
        error = "bad mock bsp";
        return false;
    }
    MockAdapterState &st = GetMockAdapterState();
    st.loadCalls++;
    st.lastParseBspLights = options.parseBspLights;
    scene.usesExternalLightingModel = true;
    return true;
}

bool CheckProcLightExtraction(const std::string &path, const EditorScene &scene,
                              const EditorSceneLoadOptions &opts, const char *label)
{
    MockAdapterState &st = GetMockAdapterState();
    st = MockAdapterState{};
    std::vector<EditorLight> extracted;
    std::string error;
    if (!CheckOp(ExtractEditorSceneBspLights(path, scene, extracted, error, opts), error, label))
    {
        return false;
    }
    return Check(extracted.size() == 2u, label) && Check(st.extractCalls == 1, label);
}

bool CheckProcVfsMemoryLoad(EditorAssetSource &assets, const EditorSceneLoadOptions &opts)
{
    std::vector<uint8_t> procBytes;
    if (!Check(assets.ReadFile("maps/test_ext.proc", procBytes),
               "failed to read test_ext.proc via VFS"))
    {
        return false;
    }
    EditorScene vfsScene;
    std::string error;
    if (!CheckOp(LoadEditorSceneBspMemory(procBytes, "maps/test_ext.proc", nullptr, vfsScene, error,
                                          opts),
                 error, "LoadEditorSceneBspMemory(.proc vfs) failed"))
    {
        return false;
    }
    return Check(vfsScene.lights.size() == 2u, "LoadEditorSceneBspMemory(.proc vfs) lights") &&
           Check(vfsScene.bspLights.size() == 2u, "LoadEditorSceneBspMemory(.proc vfs) bspLights") &&
           Check(vfsScene.bspLightsExtracted, "LoadEditorSceneBspMemory(.proc vfs) extracted");
}

bool TestAutoMapLightExtensionAndExtraction()
{
    ScopedTempTestDir tmp("qray_test_auto_maplights");
    std::error_code ec;
    std::filesystem::create_directories(tmp.dir / "maps", ec);
    const std::filesystem::path procPath = tmp.dir / "maps" / "test_ext.proc";
    const std::string procText = "MOCK0123";
    if (!Check(!ec, "create_directories failed for .proc test") ||
        !Check(WriteBinaryFile(procPath, std::vector<uint8_t>(procText.begin(), procText.end())),
               "failed to write test_ext.proc"))
    {
        return false;
    }

    EditorAssetSource assets;
    if (!Check(assets.AddDirectory(tmp.dir.string()), "AddDirectory failed for .proc test"))
    {
        return false;
    }

    MockAdapterState &st = GetMockAdapterState();
    st = MockAdapterState{};

    EditorFormatAdapter adapter;
    adapter.extraMapExtensions = { ".proc" };
    adapter.canLoadBspMemory = MockCanLoadBsp;
    adapter.loadBspSceneMemory = MockLoadBspSceneNoLights;
    adapter.extractBspLightsMemory = MockExtractBspLights;
    ScopedFormatAdapterGuard guard(adapter);

    EditorSceneLoadOptions opts;
    opts.assets = &assets;
    opts.parseBspLights = true;

    EditorScene scene;
    std::string error;
    if (!CheckOp(LoadEditorScene(procPath.string(), nullptr, scene, error, opts), error,
                 "LoadEditorScene(.proc) failed"))
    {
        return false;
    }
    const bool loadedOk = Check(scene.lights.size() == 2u, "LoadEditorScene(.proc) lights count") &&
                          Check(scene.bspLights.size() == 2u, "LoadEditorScene(.proc) bspLights") &&
                          Check(scene.bspLightsExtracted, "LoadEditorScene(.proc) extracted") &&
                          Check(st.loadCalls == 1, "LoadEditorScene(.proc) loadCalls") &&
                          Check(st.extractCalls == 1, "LoadEditorScene(.proc) extractCalls");
    return loadedOk &&
           CheckProcLightExtraction(procPath.string(), scene, opts,
                                    "ExtractEditorSceneBspLights(.proc disk)") &&
           CheckProcLightExtraction("maps/test_ext.proc", scene, opts,
                                    "ExtractEditorSceneBspLights(.proc vfs)") &&
           CheckProcVfsMemoryLoad(assets, opts);
}

bool CheckNewAndSkyOnlyLevelSession(EditorSceneRuntime &rt)
{
    EditorLevelDocument newDoc;
    const EditorLevelApplyResult newRes = rt.ApplyLevelDocument(newDoc, "newmap");
    if (!Check(!newRes.hasLights, "new map must have hasLights=false") ||
        !Check(rt.scene.lights.size() == 2u, "new map must keep auto-extracted map lights"))
    {
        return false;
    }

    EditorLevelDocument skyOnlyDoc;
    skyOnlyDoc.LoadFromText(
        RenderEditorLevelSection("oldsky", EditorLevelSky{}, EditorLevelFog{}, {}, false));
    rt.scene.lights = rt.scene.bspLights;
    const EditorLevelApplyResult skyRes = rt.ApplyLevelDocument(skyOnlyDoc, "oldsky");
    return Check(!skyRes.hasLights, "sky-only map must have hasLights=false") &&
           Check(rt.scene.lights.size() == 2u, "sky-only map must keep auto-extracted map lights") &&
           Check(rt.customLights.empty(), "sky-only map must have no customLights");
}

bool CheckLegacyAndSavedLevelSession(EditorSceneRuntime &rt)
{
    EditorLevelDocument legacyDoc;
    legacyDoc.LoadFromText(
        "oldlegacy:\n"
        "  lights:\n"
        "    - origin: 1 2 3\n"
        "      intensity: 1.5\n"
        "      color: ffffff\n"
        "      enabled: true\n");
    rt.scene.lights = rt.scene.bspLights;
    const EditorLevelApplyResult legacyRes = rt.ApplyLevelDocument(legacyDoc, "oldlegacy");
    const bool legacyOk =
        Check(legacyRes.hasLights, "legacy map must have hasLights=true") &&
        Check(!legacyRes.replacedStandardLights, "legacy map must not replace standard lights") &&
        Check(rt.scene.lights.size() == 2u, "legacy map must keep auto-extracted map lights") &&
        Check(rt.customLights.size() == 1u, "legacy map must load custom entry");
    if (!legacyOk)
    {
        return false;
    }

    const EditorLevelLight savedStd = MakeSampleLevelLight("light", 120.0f, true, false, false);
    EditorLevelDocument stdDoc;
    stdDoc.LoadFromText(
        RenderEditorLevelSection("oldstd", EditorLevelSky{}, EditorLevelFog{}, { savedStd }, true));
    rt.scene.lights = rt.scene.bspLights;
    const EditorLevelApplyResult stdRes = rt.ApplyLevelDocument(stdDoc, "oldstd");
    return Check(stdRes.hasLights, "saved standard lights must have hasLights=true") &&
           Check(stdRes.replacedStandardLights, "saved standard lights must replace map lights") &&
           Check(rt.scene.lights.size() == 1u, "saved standard lights count") &&
           Check(rt.customLights.empty(), "saved standard lights must have no customLights") &&
           Check(rt.scene.bspLights.size() == 2u, "saved standard lights must preserve bspLights");
}

bool CheckEmptyLightsPersistence(EditorSceneRuntime &rt)
{
    EditorLevelDocument emptyDoc;
    emptyDoc.LoadFromText(
        RenderEditorLevelSection("oldempty", EditorLevelSky{}, EditorLevelFog{}, {}, true));
    rt.scene.lights = rt.scene.bspLights;
    const EditorLevelApplyResult emptyRes = rt.ApplyLevelDocument(emptyDoc, "oldempty");
    const bool emptyOk =
        Check(emptyRes.hasLights, "explicit lights: [] must have hasLights=true") &&
        Check(emptyRes.replacedStandardLights, "explicit lights: [] must replace map lights") &&
        Check(rt.scene.lights.empty(), "explicit lights: [] must clear map lights") &&
        Check(rt.scene.bspLights.size() == 2u, "explicit lights: [] must preserve bspLights");
    if (!emptyOk)
    {
        return false;
    }

    const std::string emptyYaml =
        RenderEditorLevelSection("newmap", EditorLevelSky{}, EditorLevelFog{}, {},
                                 !rt.scene.bspLights.empty());
    EditorLevelDocument roundTrip;
    roundTrip.LoadFromText(emptyYaml);
    rt.scene.lights = rt.scene.bspLights;
    const EditorLevelApplyResult clearRes = rt.ApplyLevelDocument(roundTrip, "newmap");
    return Check(emptyYaml.find("lights: []") != std::string::npos,
                 "new map with bspLights must serialize lights: [] after deleting all") &&
           Check(clearRes.hasLights, "reloaded lights: [] must have hasLights=true") &&
           Check(clearRes.replacedStandardLights,
                 "reloaded lights: [] must set replacedStandardLights") &&
           Check(rt.scene.lights.empty(), "reloaded lights: [] must stay empty");
}

bool TestAutoMapLightsNewAndOldLevelSession()
{
    EditorSceneRuntime rt;
    EditorLight mapA = MakeTestLight({ 10.0f, 20.0f, 30.0f, 300.0f });
    EditorLight mapB = MakeTestLight({ 40.0f, 50.0f, 60.0f, 400.0f });
    mapA.className = "light";
    mapB.className = "light";
    rt.scene.bspLights = { mapA, mapB };
    rt.scene.lights = rt.scene.bspLights;
    rt.scene.bspLightsExtracted = true;

    return CheckNewAndSkyOnlyLevelSession(rt) && CheckLegacyAndSavedLevelSession(rt) &&
           CheckEmptyLightsPersistence(rt);
}

EditorScene BuildTorchDtalTestScene()
{
    EditorScene scene;
    EditorAliasInstance torch;
    torch.modelName = "progs/flame2.mdl";
    torch.textureName = "progs/flame2.mdl:frame0";
    torch.origin[0] = 64.0f;
    torch.origin[1] = 32.0f;
    torch.origin[2] = 16.0f;
    torch.modelSizeMeters = 0.5f;
    torch.uniqueID = 100u;
    torch.aliasInstanceId = 1u;
    scene.aliasInstances.push_back(torch);

    EditorSurface surf;
    surf.textureName = "progs/flame2.mdl:frame0";
    EditorSurfaceFace face;
    face.normal[0] = 0.0f;
    face.normal[1] = 0.0f;
    face.normal[2] = 1.0f;
    face.aliasInstanceId = 1u;
    face.positions = { { 60.0f, 30.0f, 16.0f }, { 70.0f, 30.0f, 16.0f }, { 60.0f, 40.0f, 16.0f } };
    face.texCoords = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 0.0f, 1.0f } };
    surf.faces.push_back(std::move(face));
    scene.surfaces.push_back(std::move(surf));
    return scene;
}

bool TestAliasTorchDlightAndLevelLightsSwitch()
{
    const EditorScene scene = BuildTorchDtalTestScene();
    EditorMaterialTable materials;
    const int32_t matIdx = materials.Ensure("progs/flame2.mdl:frame0");
    EditorMaterialParams &params = materials.At(size_t(matIdx));
    EditorDtalMaterialLookup lookup;
    EditorRenderSettings settings;
    EditorDtalBuildResult out;

    params.luma = false;
    for (float tl : { 0.0f, 1.0f, 2.0f })
    {
        settings.truelight = tl;
        BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
        if (!Check(out.generatedLightBases.empty() && out.emissiveLights.empty(),
                   "torch with is_light=false must emit neither DLIGHT nor DTAL"))
        {
            return false;
        }
    }

    params.luma = true;
    params.hasLightColor = false;
    params.lightBrightness = 1.0f;

    settings.truelight = 1.0f;
    settings.levelLights = false;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
    const bool okDlightDefault =
        out.generatedLightBases.size() == 1 &&
        Near(out.generatedLightBases[0].position[0], 64.0f, 1e-4f) && out.emissiveLights.empty();

    settings.levelLights = true;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
    const bool okLevelDtal = out.generatedLightBases.empty() && !out.emissiveLights.empty();

    settings.truelight = 2.0f;
    settings.levelLights = false;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
    const bool okTruelight2NoDlight = out.generatedLightBases.empty() && out.emissiveLights.empty();

    settings.levelLights = true;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
    const bool okTruelight2Dtal = out.generatedLightBases.empty() && !out.emissiveLights.empty();

    settings.truelight = 0.0f;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, out);
    const bool okLegacyDlight = out.generatedLightBases.size() == 1 && out.emissiveLights.empty();

    return Check(okDlightDefault && okLevelDtal && okTruelight2NoDlight && okTruelight2Dtal &&
                     okLegacyDlight,
                 "torch DLIGHT vs rt_level_lights DTAL switching mismatch");
}

bool TestMapLightClassGroupEdit()
{
    EditorScene scene;
    std::vector<EditorLight> lights(4);

    lights[0].className = "light_flame_large_yellow";
    lights[0].position[0] = 10.0f;
    lights[0].style = 1;

    lights[1].className = "Light_Flame_Large_Yellow";
    lights[1].position[0] = 200.0f;
    lights[1].style = 6;

    lights[2].className = "light";
    lights[2].position[0] = 400.0f;
    lights[2].style = 2;

    lights[3].className = "light_flame_large_yellow";
    lights[3].emitterUniqueID = 42u;
    lights[3].position[0] = 600.0f;

    if (!Check(CountMapLightsInClass(lights, "light_flame_large_yellow") == 2u,
               "CountMapLightsInClass should count only matching BSP map lights"))
    {
        return false;
    }

    const EditorLight before = lights[0];
    lights[0].position[0] = 999.0f;
    lights[0].enabled = false;
    lights[0].hasOffset = true;
    lights[0].offset[2] = 12.0f;
    const float warmTint[3] = { 1.0f, 0.5f, 0.1f };
    SetEditorLightTint(lights[0], warmTint);
    lights[0].hasColor = true;
    SetEditorLightIntensity(lights[0], 500.0f);

    const size_t updated = PropagateMapLightClassEdit(scene, lights, 0u, before);
    const bool okPeer = !lights[1].enabled && lights[1].hasOffset &&
                        Near(lights[1].offset[2], 12.0f, 1e-4f) && lights[1].hasColor &&
                        Near(lights[1].tint[1], 0.5f, 1e-3f) &&
                        Near(lights[1].intensity, 500.0f, 1e-3f) &&
                        Near(lights[1].position[0], 200.0f, 1e-4f) && lights[1].style == 6;
    const bool okUnrelated = lights[2].enabled && Near(lights[2].intensity, 300.0f, 1e-3f) &&
                             lights[3].enabled && Near(lights[3].intensity, 300.0f, 1e-3f);
    return Check(updated == 1u && okPeer && okUnrelated,
                 "PropagateMapLightClassEdit failed to update class peers while keeping per-light "
                 "origins and untouched fields");
}

bool TestIsLightPreservesTextureAlbedo()
{
    EditorScene scene;
    EditorTexture torch;
    torch.name = "torch";
    torch.width = 4;
    torch.height = 4;
    torch.rgba.resize(16u * 4u);
    for (size_t i = 0; i < 16u; ++i)
    {
        torch.rgba[i * 4u + 0u] = 255u;
        torch.rgba[i * 4u + 1u] = 140u;
        torch.rgba[i * 4u + 2u] = 20u;
        torch.rgba[i * 4u + 3u] = 255u;
    }
    scene.textures.push_back(std::move(torch));

    EditorTexture norm;
    norm.name = "torch_norm";
    norm.width = 4;
    norm.height = 4;
    norm.rgba.resize(16u * 4u);
    for (size_t i = 0; i < 16u; ++i)
    {
        norm.rgba[i * 4u + 0u] = 128u;
        norm.rgba[i * 4u + 1u] = 128u;
        norm.rgba[i * 4u + 2u] = 255u;
        norm.rgba[i * 4u + 3u] = 255u;
    }
    scene.textures.push_back(std::move(norm));

    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "torch")
        {
            return 0;
        }
        return (n == "torch_norm") ? 1 : -1;
    };

    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11 };

    EditorMaterialParams params;
    params.luma = true;
    params.emissiveEnabled = false;
    params.hasLightColor = true;
    params.lightColor[0] = 1.0f;
    params.lightColor[1] = 1.0f;
    params.lightColor[2] = 1.0f;

    EditorMaterialBakes bakes;
    bakes.BeginPass();
    const QrMaterial bareMat = bakes.Get(dummyInstance, "torch", params, scene, pool, resolve);
    if (!Check(bareMat == QR_NO_MATERIAL,
               "is_light without emissive mask should not trigger white-overwrite bake"))
    {
        bakes.Destroy(dummyInstance);
        return false;
    }

    params.normalTexture = "torch_norm";
    g_lastBakedAlbedo.clear();
    g_lastBakedRme.clear();
    const QrMaterial normMat = bakes.Get(dummyInstance, "torch", params, scene, pool, resolve);
    const bool okAlbedo = g_lastBakedAlbedo.size() >= 4u && g_lastBakedAlbedo[0] == 255u &&
                          g_lastBakedAlbedo[1] == 140u && g_lastBakedAlbedo[2] == 20u;
    const bool okRme = g_lastBakedRme.size() >= 4u && g_lastBakedRme[2] == 0u;
    bakes.Destroy(dummyInstance);
    return Check(normMat != QR_NO_MATERIAL && okAlbedo && okRme,
                 "is_light with baked normal map must preserve original albedo and zero unmasked "
                 "emission");
}

bool VerifyKelvinCurveEndpoints()
{
    float rgb[3] = {};
    EditorKelvinToRgb(6500.0f, rgb);
    const bool ok6500 =
        Near(rgb[0], 1.0f, 1e-4f) && Near(rgb[1], 1.0f, 1e-4f) && Near(rgb[2], 1.0f, 1e-4f);

    EditorKelvinToRgb(1000.0f, rgb);
    const bool ok1000 = Near(rgb[0], 1.0f, 1e-4f) && rgb[1] < 0.35f && Near(rgb[2], 0.0f, 1e-4f);

    EditorKelvinToRgb(2000.0f, rgb);
    const bool ok2000 = Near(rgb[0], 1.0f, 1e-4f) && rgb[1] > 0.45f && rgb[2] < 0.15f;

    EditorKelvinToRgb(12000.0f, rgb);
    const bool ok12000 = Near(rgb[2], 1.0f, 1e-4f) && rgb[0] < 0.80f && rgb[1] < 0.88f;

    return Check(ok6500 && ok1000 && ok2000 && ok12000,
                 "Kelvin curve endpoints (1000/2000/6500/12000 K) mismatch");
}

bool VerifyKelvinColorMath()
{
    if (!VerifyKelvinCurveEndpoints())
    {
        return false;
    }

    float rgb[3] = {};
    for (int k = 1000; k <= 12000; k += 500)
    {
        EditorKelvinToRgb(float(k), rgb);
        if (!Check(Near(EditorRgbToKelvin(rgb), float(k), 1.0f),
                   "Kelvin <-> RGB round-trip exceeded 1 K tolerance"))
        {
            return false;
        }
    }

    const float white[3] = { 1.0f, 1.0f, 1.0f };
    const float warm[3] = { 1.0f, 0.55f, 0.10f };
    const float green[3] = { 0.0f, 1.0f, 0.0f };
    const float red[3] = { 1.0f, 0.0f, 0.0f };
    const float magenta[3] = { 1.0f, 0.0f, 1.0f };
    const float gray[3] = { 0.5f, 0.5f, 0.5f };
    return Check(EditorIsNearKelvinColor(white) && EditorIsNearKelvinColor(warm) &&
                     !EditorIsNearKelvinColor(green) && !EditorIsNearKelvinColor(red) &&
                     !EditorIsNearKelvinColor(magenta) && !EditorIsNearKelvinColor(gray),
                 "EditorIsNearKelvinColor classification mismatch");
}

struct LightColorWidgetFrameOut
{
    bool edited = false;
    ImVec2 slResetMin{};
    ImVec2 slResetMax{};
    ImVec2 lcResetMin{};
    ImVec2 lcResetMax{};
    ImVec2 toggleCenter{};
    float contentMaxX = 0.0f;
};

LightColorWidgetFrameOut RenderLightColorWidgetFrame(float displayW, float displayH, float rgb[3],
                                                     EditorLightColorMode *mode, bool mixed)
{
    LightColorWidgetFrameOut out{};
    ImGui::NewFrame();
    EditorGuiBeginPanel("MATERIAL EDITOR", displayW, displayH);
    EditorGuiBeginScroll("##LightColorTestScroll");
    out.contentMaxX = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;

    bool slReset = false;
    float slVal = 1.0f;
    EditorGuiSliderFloat("light_brightness", &slVal, 0.0f, 32.0f,
                         { true, true, nullptr, "%.2f", &slReset });
    out.slResetMin = ImGui::GetItemRectMin();
    out.slResetMax = ImGui::GetItemRectMax();

    bool lcReset = false;
    out.edited = EditorGuiLightColor("light_color", rgb, mode,
                                     { true, true, "Tint", nullptr, &lcReset, nullptr, nullptr,
                                       false, mixed });
    out.lcResetMin = ImGui::GetItemRectMin();
    out.lcResetMax = ImGui::GetItemRectMax();

    const float toggleW = EditorGuiFitButtonWidth("RGB", 40.0f);
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    out.toggleCenter = ImVec2(out.lcResetMin.x - spacingX - 0.5f * toggleW,
                              0.5f * (out.lcResetMin.y + out.lcResetMax.y));

    EditorGuiEndScroll();
    EditorGuiEndPanel();
    ImGui::Render();
    return out;
}

bool VerifyLightColorWidgetAtDisplay(ImGuiIO &io, float displayW, float displayH)
{
    io.DisplaySize = ImVec2(displayW, displayH);
    EditorGuiApplyStyle(displayW, displayH);

    float rgb[3] = { 1.0f, 1.0f, 1.0f };
    EditorLightColorMode mode = EditorLightColorMode::Kelvin;
    const LightColorWidgetFrameOut kFrame =
        RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    if (!Check(Near(kFrame.lcResetMin.x, kFrame.slResetMin.x, 1.0f) &&
                   kFrame.lcResetMax.x <= kFrame.contentMaxX + 1.0f,
               "Kelvin light_color row reset alignment or width overflow failed"))
    {
        return false;
    }

    io.AddMousePosEvent(kFrame.toggleCenter.x, kFrame.toggleCenter.y);
    RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    io.AddMouseButtonEvent(0, true);
    RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    io.AddMouseButtonEvent(0, false);
    const LightColorWidgetFrameOut switchedToRgb =
        RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    if (!Check(!switchedToRgb.edited && mode == EditorLightColorMode::Rgb &&
                   Near(switchedToRgb.lcResetMin.x, switchedToRgb.slResetMin.x, 1.0f) &&
                   switchedToRgb.lcResetMax.x <= switchedToRgb.contentMaxX + 1.0f,
               "Mode toggle did not switch cleanly to RGB"))
    {
        return false;
    }

    io.AddMousePosEvent(switchedToRgb.toggleCenter.x, switchedToRgb.toggleCenter.y);
    RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    io.AddMouseButtonEvent(0, true);
    RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    io.AddMouseButtonEvent(0, false);
    const LightColorWidgetFrameOut switchedBack =
        RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, false);
    if (!Check(!switchedBack.edited && mode == EditorLightColorMode::Kelvin,
               "Mode toggle did not switch cleanly back to Kelvin"))
    {
        return false;
    }

    const LightColorWidgetFrameOut mixedFrame =
        RenderLightColorWidgetFrame(displayW, displayH, rgb, &mode, true);
    return Check(!mixedFrame.edited && Near(mixedFrame.lcResetMin.x, mixedFrame.slResetMin.x, 1.0f),
                 "Mixed Kelvin light_color row alignment check failed");
}

bool TestKelvinColorConversionAndWidget()
{
    if (!VerifyKelvinColorMath())
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    return VerifyLightColorWidgetAtDisplay(io, 1920.0f, 1080.0f) &&
           VerifyLightColorWidgetAtDisplay(io, 3840.0f, 2160.0f);
}

constexpr uint64_t kTorch1Uid = 0x2000000000000001ull;
constexpr uint64_t kTorch2Uid = 0x2000000000000002ull;

void AppendForceRasterTriangle(EditorSurface &surf, uint32_t aliasId, float baseX)
{
    const float coords[3][3] = {
        { baseX, 0.0f, 0.0f },
        { baseX + 8.0f, 0.0f, 0.0f },
        { baseX, 0.0f, 20.0f },
    };
    EditorSurfaceFace face;
    face.normal[1] = 1.0f;
    face.cluster = 1u;
    face.aliasInstanceId = aliasId;
    face.firstIndex = uint32_t(surf.indices.size());
    face.indexCount = 3u;
    for (int i = 0; i < 3; i++)
    {
        face.positions.push_back({ coords[i][0], coords[i][1], coords[i][2] });
        face.texCoords.push_back({ i == 1 ? 1.0f : 0.0f, i == 2 ? 1.0f : 0.0f });
        QrVertex v = {};
        std::copy_n(coords[i], 3, v.position);
        v.normal[1] = 1.0f;
        v.texCoord[0] = i == 1 ? 1.0f : 0.0f;
        v.texCoord[1] = i == 2 ? 1.0f : 0.0f;
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = 1u;
        surf.indices.push_back(uint32_t(surf.vertices.size()));
        surf.vertices.push_back(v);
    }
    surf.faces.push_back(std::move(face));
}

void BuildForceRasterTestRuntime(EditorSceneRuntime &runtime, bool torchIsLight)
{
    runtime.settings = EditorRenderSettings{};
    runtime.settings.truelight = 1.0f;

    EditorTexture wallTex;
    wallTex.name = "textures/wall";
    wallTex.width = 2;
    wallTex.height = 2;
    wallTex.rgba.assign(16u, 180u);
    runtime.scene.textures.push_back(std::move(wallTex));

    EditorTexture flameTex;
    flameTex.name = "progs/flame2.mdl:frame0";
    flameTex.width = 2;
    flameTex.height = 2;
    flameTex.rgba.assign(16u, 255u);
    flameTex.fullbright.assign(4u, 255u);
    runtime.scene.textures.push_back(std::move(flameTex));

    EditorSurface wallSurf;
    wallSurf.textureName = "textures/wall";
    wallSurf.texture = 0;
    wallSurf.hasAuthoredNormals = true;
    AppendForceRasterTriangle(wallSurf, 0u, 0.0f);
    runtime.scene.surfaces.push_back(std::move(wallSurf));

    EditorAliasInstance inst1;
    inst1.modelName = "progs/flame2.mdl";
    inst1.textureName = "progs/flame2.mdl:frame0";
    inst1.origin[0] = 100.0f;
    inst1.uniqueID = kTorch1Uid;
    inst1.aliasInstanceId = 1u;
    inst1.hasBounds = true;
    std::copy_n(std::array<float, 3>{ 92.0f, -8.0f, -4.0f }.data(), 3, inst1.boundsMin);
    std::copy_n(std::array<float, 3>{ 108.0f, 8.0f, 36.0f }.data(), 3, inst1.boundsMax);
    runtime.scene.aliasInstances.push_back(std::move(inst1));

    EditorAliasInstance inst2;
    inst2.modelName = "progs/flame2.mdl";
    inst2.textureName = "progs/flame2.mdl:frame0";
    inst2.origin[0] = 200.0f;
    inst2.uniqueID = kTorch2Uid;
    inst2.aliasInstanceId = 2u;
    inst2.hasBounds = true;
    std::copy_n(std::array<float, 3>{ 192.0f, -8.0f, -4.0f }.data(), 3, inst2.boundsMin);
    std::copy_n(std::array<float, 3>{ 208.0f, 8.0f, 36.0f }.data(), 3, inst2.boundsMax);
    runtime.scene.aliasInstances.push_back(std::move(inst2));

    EditorSurface torchSurf;
    torchSurf.textureName = "progs/flame2.mdl:frame0";
    torchSurf.texture = 1;
    torchSurf.hasAuthoredNormals = true;
    AppendForceRasterTriangle(torchSurf, 1u, 100.0f);
    AppendForceRasterTriangle(torchSurf, 2u, 200.0f);
    runtime.scene.surfaces.push_back(std::move(torchSurf));

    const int32_t wallMat = runtime.materials.Ensure("textures/wall");
    const int32_t torchMat = runtime.materials.Ensure("progs/flame2.mdl:frame0");
    (void)wallMat;
    if (torchMat >= 0)
    {
        runtime.materials.At(size_t(torchMat)).luma = torchIsLight;
        runtime.materials.At(size_t(torchMat)).lightBrightness = 1.0f;
    }
}

bool VerifyForceRasterDefault(const EditorAssetSource &assets, const EditorCameraBasis &cam,
                              QrInstance dummyInstance, QrMaterial fallbackMat)
{
    EditorSceneRuntime rt;
    BuildForceRasterTestRuntime(rt, true);
    rt.CreateTextureMaterials(dummyInstance, assets);
    ResetRuntimeUploadLog(true);
    if (!Check(rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat),
               "default static upload failed"))
    {
        return false;
    }
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);

    if (!Check(g_recordedTracedUploads.size() == 2u, "default should trace 2 surfaces") ||
        !Check(g_recordedRasterUploads.empty(), "default should emit 0 raster uploads") ||
        !Check(!rt.HasForceRasterizedSurfaces(), "default should have no raster batches") ||
        !Check(!rt.HasForceRasterizedSetChanged(), "default set should be clean"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }
    const bool lightsOk = rt.scene.lights.size() == 2u && rt.scene.lights[0].enabled &&
                          rt.scene.lights[1].enabled;
    rt.DestroyGpuResources(dummyInstance);
    return Check(lightsOk, "default torch dlights should remain active");
}

bool CheckGroupRasterDrawIntegrity(const RecordedRasterUpload &draw)
{
    const uint32_t expectedState =
        QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST | QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE;
    const bool matAlive =
        draw.material != QR_NO_MATERIAL &&
        std::find(g_destroyedTestMaterials.begin(), g_destroyedTestMaterials.end(),
                  draw.material) == g_destroyedTestMaterials.end();
    if (!Check(draw.renderType == QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT, "renderType") ||
        !Check(draw.vertices.size() == 6u, "raster vertex count") ||
        !Check(draw.indices.size() == 6u, "raster index count") ||
        !Check(draw.pipelineState == expectedState, "pipeline state") ||
        !Check(std::abs(draw.vertices[0].position[0] - (100.0f / kEditorUnitsPerMeter)) < 1e-4f,
               "meter scaling"))
    {
        return false;
    }
    return Check(matAlive, "material lifetime");
}

bool VerifyForceRasterEmitterGroup(const EditorAssetSource &assets, const EditorCameraBasis &cam,
                                   QrInstance dummyInstance, QrMaterial fallbackMat)
{
    EditorSceneRuntime rt;
    BuildForceRasterTestRuntime(rt, true);
    rt.CreateTextureMaterials(dummyInstance, assets);
    EditorEmitterLightOverride groupOv;
    groupOv.name = "progs/flame2.mdl:frame0";
    groupOv.forceRasterize = true;
    rt.emitterLightOverrides.push_back(groupOv);

    ResetRuntimeUploadLog(true);
    if (!Check(rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat),
               "group force_rasterize static upload failed"))
    {
        return false;
    }
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);

    bool ok = Check(g_recordedTracedUploads.size() == 1u, "group should trace only wall") &&
              Check(g_recordedTracedUploads[0].uniqueID == 1u, "group traced uniqueID") &&
              Check(g_recordedRasterUploads.size() == 1u, "group should emit 1 raster draw") &&
              CheckGroupRasterDrawIntegrity(g_recordedRasterUploads[0]) &&
              Check(rt.HasForceRasterizedSurfaces(), "group should hold raster batches") &&
              Check(!rt.HasForceRasterizedSetChanged(), "group set should be clean") &&
              Check(rt.scene.lights.size() == 2u, "group light count") &&
              Check(rt.scene.lights[0].forceRasterize, "light 0 force_rasterize") &&
              Check(rt.scene.lights[1].forceRasterize, "light 1 force_rasterize");
    rt.DestroyGpuResources(dummyInstance);
    return ok;
}

bool VerifyForceRasterSingleInstance(EditorSceneRuntime &rt, const EditorAssetSource &assets,
                                     const EditorCameraBasis &cam, QrInstance dummyInstance,
                                     QrMaterial fallbackMat)
{
    BuildForceRasterTestRuntime(rt, true);
    rt.CreateTextureMaterials(dummyInstance, assets);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);

    EditorEmitterLightOverride instOv;
    instOv.name = "progs/flame2.mdl:frame0#" + std::to_string(kTorch1Uid);
    instOv.forceRasterize = true;
    instOv.groupEdit = false;
    rt.emitterLightOverrides.push_back(instOv);
    rt.ReapplyGeneratedLights();
    if (!Check(rt.HasForceRasterizedSetChanged(),
               "single-instance emitter force_rasterize should mark set dirty"))
    {
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);

    if (!Check(g_recordedTracedUploads.size() == 2u, "single-instance traced upload count") ||
        !Check(g_recordedTracedUploads[0].indices.size() == 3u, "wall index count") ||
        !Check(g_recordedTracedUploads[1].indices.size() == 3u, "torch #2 index count"))
    {
        return false;
    }
    const float torch2X = g_recordedTracedUploads[1].vertices[0].position[0];
    const float torch1X = g_recordedRasterUploads.empty()
                              ? 0.0f
                              : g_recordedRasterUploads[0].vertices[0].position[0];
    return Check(std::abs(torch2X - (200.0f / kEditorUnitsPerMeter)) < 1e-4f, "torch #2 traced X") &&
           Check(g_recordedRasterUploads.size() == 1u, "single raster upload count") &&
           Check(g_recordedRasterUploads[0].vertices.size() == 3u, "single raster vert count") &&
           Check(std::abs(torch1X - (100.0f / kEditorUnitsPerMeter)) < 1e-4f, "torch #1 raster X") &&
           Check(!rt.HasForceRasterizedSetChanged(), "single-instance set clean after upload");
}

bool VerifyForceRasterMapLight(EditorSceneRuntime &rt, const EditorAssetSource &assets,
                               const EditorCameraBasis &cam, QrInstance dummyInstance,
                               QrMaterial fallbackMat)
{
    rt.emitterLightOverrides.clear();
    const int32_t torchMat = rt.materials.IndexOf("progs/flame2.mdl:frame0");
    rt.materials.At(size_t(torchMat)).luma = false;
    EditorLight mapTorch;
    mapTorch.className = "light_torch_small_walltorch";
    mapTorch.position[0] = 100.0f;
    mapTorch.position[2] = 30.0f;
    mapTorch.radius = 120.0f;
    mapTorch.cluster = 1u;
    mapTorch.forceRasterize = false;
    rt.scene.lights = { mapTorch };
    rt.scene.bspLights = { mapTorch };

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    if (!Check(g_recordedTracedUploads.size() == 2u, "map off traced count") ||
        !Check(g_recordedRasterUploads.empty(), "map off raster empty") ||
        !Check(!rt.HasForceRasterizedSurfaces(), "map off no raster batches"))
    {
        return false;
    }

    rt.scene.lights[0].forceRasterize = true;
    rt.scene.bspLights[0].forceRasterize = true;
    if (!Check(rt.HasForceRasterizedSetChanged(),
               "map light force_rasterize toggle should mark set dirty"))
    {
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    if (!Check(g_recordedTracedUploads.size() == 2u, "map on traced count") ||
        !Check(g_recordedRasterUploads.size() == 1u, "map on raster count"))
    {
        return false;
    }
    const float tracedX = g_recordedTracedUploads[1].vertices[0].position[0];
    const float rasterX = g_recordedRasterUploads[0].vertices[0].position[0];
    return Check(g_recordedTracedUploads[1].indices.size() == 3u, "map on torch #2 traced") &&
           Check(std::abs(tracedX - (200.0f / kEditorUnitsPerMeter)) < 1e-4f, "map traced X") &&
           Check(g_recordedRasterUploads[0].indices.size() == 3u, "map on torch #1 raster") &&
           Check(std::abs(rasterX - (100.0f / kEditorUnitsPerMeter)) < 1e-4f, "map raster X");
}

bool VerifyForceRasterMaterialAndDestroy(EditorSceneRuntime &rt, const EditorAssetSource &assets,
                                         const EditorCameraBasis &cam, QrInstance dummyInstance,
                                         QrMaterial fallbackMat)
{
    rt.scene.lights.clear();
    rt.scene.bspLights.clear();
    const int32_t wallMat = rt.materials.IndexOf("textures/wall");
    const int32_t torchMat = rt.materials.IndexOf("progs/flame2.mdl:frame0");
    rt.materials.At(size_t(wallMat)).forceRasterize = true;
    rt.materials.At(size_t(torchMat)).forceRasterize = true;
    if (!Check(rt.HasForceRasterizedSetChanged(),
               "material force_rasterize should mark alias instances dirty"))
    {
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    if (!Check(g_recordedTracedUploads.size() == 1u, "wall still traced") ||
        !Check(g_recordedTracedUploads[0].uniqueID == 1u, "wall uniqueID") ||
        !Check(g_recordedTracedUploads[0].indices.size() == 3u, "wall index count") ||
        !Check(g_recordedRasterUploads.size() == 1u, "all torches rasterized") ||
        !Check(g_recordedRasterUploads[0].indices.size() == 6u, "all torch indices"))
    {
        return false;
    }

    rt.DestroyGpuResources(dummyInstance);
    return Check(!rt.HasForceRasterizedSurfaces(), "clear raster surfaces on destroy") &&
           Check(!rt.HasForceRasterizedSetChanged(), "clear raster set on destroy");
}

bool TestForceRasterizeAliasModels()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorAssetSource assets;
    EditorCameraBasis cam;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    QrMaterial fallbackMat = 999u;

    if (!VerifyForceRasterDefault(assets, cam, dummyInstance, fallbackMat) ||
        !VerifyForceRasterEmitterGroup(assets, cam, dummyInstance, fallbackMat))
    {
        return false;
    }

    EditorSceneRuntime rt;
    const bool ok = VerifyForceRasterSingleInstance(rt, assets, cam, dummyInstance, fallbackMat) &&
                    VerifyForceRasterMapLight(rt, assets, cam, dummyInstance, fallbackMat) &&
                    VerifyForceRasterMaterialAndDestroy(rt, assets, cam, dummyInstance,
                                                        fallbackMat);
    rt.DestroyGpuResources(dummyInstance);
    return ok;
}

bool VerifyLightModelListAndDefaults()
{
    const std::vector<std::string> quakeDefaults = DefaultEditorLightModels();
    if (!Check(std::find(quakeDefaults.begin(), quakeDefaults.end(), "flame.mdl") !=
                   quakeDefaults.end(),
               "Quake 1 default light models should include flame.mdl") ||
        !Check(std::find(quakeDefaults.begin(), quakeDefaults.end(), "flame2.mdl") !=
                   quakeDefaults.end(),
               "Quake 1 default light models should include flame2.mdl"))
    {
        return false;
    }

    const std::vector<std::string> parsed = ParseEditorLightModelList(
        "progs/flame.mdl:frame0, Flame2.MDL; models/flame2.mdl\nlantern.mdl");
    if (!Check(parsed.size() == 3u, "parsed size") ||
        !Check(parsed[0] == "flame.mdl", "parsed[0]") ||
        !Check(parsed[1] == "flame2.mdl", "parsed[1]") ||
        !Check(parsed[2] == "lantern.mdl", "parsed[2]") ||
        !Check(FormatEditorLightModelList(parsed) == "flame.mdl flame2.mdl lantern.mdl",
               "FormatEditorLightModelList mismatch"))
    {
        return false;
    }

    EditorFormatAdapter customAdapter;
    customAdapter.defaultLightModels = { "models/torch_custom.md3", "braziers.iqm" };
    ScopedFormatAdapterGuard adapterGuard(customAdapter);
    const std::vector<std::string> adapterModels = DefaultEditorLightModels();
    return Check(adapterModels.size() == 2u, "adapter size") &&
           Check(adapterModels[0] == "models/torch_custom.md3", "adapter[0]") &&
           Check(adapterModels[1] == "braziers.iqm", "adapter[1]");
}

EditorAliasInstance MakeTestAlias(const char *className, const char *modelName,
                                  const char *textureName, float x, uint64_t uid, uint32_t aliasId)
{
    EditorAliasInstance inst;
    inst.className = className;
    inst.modelName = modelName;
    inst.textureName = textureName;
    inst.origin[0] = x;
    inst.origin[1] = 200.0f;
    inst.origin[2] = 64.0f;
    inst.uniqueID = uid;
    inst.aliasInstanceId = aliasId;
    return inst;
}

EditorLight MakeTestTorchBspLight(const char *className, float x, float intensity)
{
    EditorLight light;
    light.className = className;
    light.position[0] = x;
    light.position[1] = 200.0f;
    light.position[2] = 64.0f + 0.75f * kEditorUnitsPerMeter;
    light.intensity = intensity;
    return light;
}

void SetupProtectedSceneFixture(EditorScene &scene, std::vector<EditorLight> &bspLights)
{
    const EditorAliasInstance torch1 =
        MakeTestAlias("light_torch_small_walltorch", "progs/flame.mdl", "progs/flame.mdl:frame0",
                      100.0f, 0x2000000000000001ull, 1u);
    const EditorAliasInstance torch2 =
        MakeTestAlias("light_flame_large_yellow", "progs/flame2.mdl", "progs/flame2.mdl:frame0",
                      400.0f, 0x2000000000000002ull, 2u);
    const EditorAliasInstance monster =
        MakeTestAlias("monster_army", "progs/soldier.mdl", "progs/soldier.mdl:frame0", 700.0f,
                      0x2000000000000003ull, 3u);
    const EditorAliasInstance torch3 =
        MakeTestAlias("light_torch_small_walltorch", "progs/flame.mdl", "progs/flame.mdl:frame0",
                      550.0f, 0x2000000000000004ull, 4u);
    scene.aliasInstances = { torch1, torch2, monster, torch3 };

    const EditorLight t1Light = MakeTestTorchBspLight("light_torch_small_walltorch", 100.0f, 225.0f);
    const EditorLight t2Light = MakeTestTorchBspLight("light_flame_large_yellow", 400.0f, 350.0f);
    const EditorLight t3Light = MakeTestTorchBspLight("light_torch_small_walltorch", 550.0f, 410.0f);
    EditorLight roomLight;
    roomLight.className = "light";
    roomLight.position[0] = -200.0f;
    roomLight.position[1] = -200.0f;
    roomLight.position[2] = 128.0f;
    roomLight.intensity = 300.0f;
    bspLights = { t1Light, t2Light, roomLight, t3Light };

    EditorLight emitterTorch2;
    emitterTorch2.emitterUniqueID = torch2.uniqueID;
    emitterTorch2.className = torch2.textureName;
    std::copy_n(torch2.origin, 3, emitterTorch2.position);
    emitterTorch2.enabled = false;
    scene.lights = { t1Light, roomLight, emitterTorch2 };
}

bool VerifyProtectedDeleteMixed(EditorScene &scene, const std::vector<std::string> &models)
{
    if (!Check(EditorAliasMatchesLightModelList(scene.aliasInstances[0], models), "torch1 match") ||
        !Check(EditorAliasMatchesLightModelList(scene.aliasInstances[1], models), "torch2 match") ||
        !Check(!EditorAliasMatchesLightModelList(scene.aliasInstances[2], models), "monster match"))
    {
        return false;
    }
    if (!Check(IsProtectedModelLight(scene, scene.lights[0], models), "protect torch1") ||
        !Check(!IsProtectedModelLight(scene, scene.lights[1], models), "do not protect room light") ||
        !Check(IsProtectedModelLight(scene, scene.lights[2], models), "protect emitter"))
    {
        return false;
    }

    for (int idx = 1; idx >= 0; idx--)
    {
        if (IsProtectedModelLight(scene, scene.lights[size_t(idx)], models))
        {
            scene.lights[size_t(idx)].enabled = false;
        }
        else
        {
            scene.lights.erase(scene.lights.begin() + idx);
        }
    }
    return Check(scene.lights.size() == 2u, "room light should be erased") &&
           Check(!scene.lights[0].enabled, "torch1 should be disabled") &&
           Check(scene.lights[0].className == "light_torch_small_walltorch", "torch1 preserved");
}

bool VerifyRestoreModelLightsNoDuplicates(EditorScene &scene,
                                         const std::vector<EditorLight> &bspLights)
{
    const std::vector<const EditorAliasInstance *> targets = {
        &scene.aliasInstances[0],
        &scene.aliasInstances[1],
        &scene.aliasInstances[3],
    };
    const ModelLightRestoreResult res1 = RestoreLightsForAliasInstances(scene, bspLights, targets);
    if (!Check(res1.added == 1u, "added torch3") ||
        !Check(res1.reenabledMap == 1u, "reenabled torch1") ||
        !Check(res1.emitterUniqueIDsToEnable.size() == 1u, "emitter enable list size") ||
        !Check(res1.emitterUniqueIDsToEnable[0] == scene.aliasInstances[1].uniqueID, "emitter uid") ||
        !Check(scene.lights.size() == 3u, "total lights after restore") ||
        !Check(scene.lights[0].enabled, "torch1 enabled") ||
        !Check(scene.lights[1].emitterUniqueID == 0u, "torch3 before emitters") ||
        !Check(std::fabs(scene.lights[1].intensity - 410.0f) < 1e-3f, "torch3 intensity") ||
        !Check(scene.lights[2].emitterUniqueID == scene.aliasInstances[1].uniqueID, "emitter last"))
    {
        return false;
    }

    scene.lights[2].enabled = true;
    const ModelLightRestoreResult res2 = RestoreLightsForAliasInstances(scene, bspLights, targets);
    return Check(res2.added == 0u, "no repeat add") &&
           Check(res2.reenabledMap == 0u, "no repeat reenable") &&
           Check(res2.emitterUniqueIDsToEnable.empty(), "no repeat emitter enable") &&
           Check(scene.lights.size() == 3u, "no duplicates added");
}

bool VerifySingleModelFallbackRestore(EditorScene &scene, const std::vector<EditorLight> &bspLights)
{
    EditorAliasInstance orphanTorch = MakeTestAlias(
        "light_torch_small_walltorch", "progs/flame.mdl", "progs/flame.mdl:frame0", 900.0f,
        0x2000000000000005ull, 5u);
    orphanTorch.origin[1] = -50.0f;
    orphanTorch.origin[2] = 40.0f;
    scene.aliasInstances.push_back(orphanTorch);

    const ModelLightRestoreResult res =
        RestoreLightsForAliasInstances(scene, bspLights, { &scene.aliasInstances.back() });
    const float expectedZ = 40.0f + 0.75f * kEditorUnitsPerMeter;
    return Check(res.added == 1u, "fallback added 1") &&
           Check(scene.lights.size() == 4u, "fallback size 4") &&
           Check(scene.lights[2].emitterUniqueID == 0u, "fallback map light slot") &&
           Check(scene.lights[2].className == "light_torch_small_walltorch", "fallback className") &&
           Check(std::fabs(scene.lights[2].position[0] - 900.0f) < 1e-3f, "fallback X") &&
           Check(std::fabs(scene.lights[2].position[2] - expectedZ) < 1e-3f, "fallback Z");
}

bool VerifyProtectedDeleteAndRestore()
{
    EditorScene scene;
    std::vector<EditorLight> bspLights;
    SetupProtectedSceneFixture(scene, bspLights);
    const std::vector<std::string> models = DefaultEditorLightModels();
    return VerifyProtectedDeleteMixed(scene, models) &&
           VerifyRestoreModelLightsNoDuplicates(scene, bspLights) &&
           VerifySingleModelFallbackRestore(scene, bspLights);
}

bool TestProtectedModelLightsAndRegeneration()
{
    return VerifyLightModelListAndDefaults() && VerifyProtectedDeleteAndRestore();
}

bool TestLocalLightVolumesYamlAndAutoGen()
{
    std::string yaml = "e1m1:\n  lights: []\nother_map:\n  lights: []\n";
    std::vector<EditorLocalLightVolume> authored(2);
    authored[0].name = "Atrium";
    authored[0].origin[0] = 128.0f;
    authored[0].origin[1] = -64.0f;
    authored[0].origin[2] = 96.0f;
    authored[0].halfExtents[0] = 320.0f;
    authored[0].halfExtents[1] = 200.0f;
    authored[0].halfExtents[2] = 140.0f;
    authored[0].enabled = true;
    authored[1].name = "Hallway";
    authored[1].origin[0] = 640.0f;
    authored[1].origin[1] = 0.0f;
    authored[1].origin[2] = 80.0f;
    authored[1].halfExtents[0] = 480.0f;
    authored[1].halfExtents[1] = 96.0f;
    authored[1].halfExtents[2] = 112.0f;
    authored[1].enabled = false;

    MergeEditorLocalLightVolumesYaml(yaml, "e1m1", authored, true);

    std::vector<EditorLocalLightVolume> parsed;
    bool hasBlock = false;
    ReadEditorLocalLightVolumesYaml(yaml, "e1m1", parsed, hasBlock);
    if (!hasBlock || parsed.size() != 2u || !(parsed[0] == authored[0]) || !(parsed[1] == authored[1]))
    {
        std::fprintf(stderr, "Local volumes YAML roundtrip mismatch\n");
        return false;
    }

    const float rayOrigin[3] = { -400.0f, -64.0f, 96.0f };
    const float rayDir[3] = { 1.0f, 0.0f, 0.0f };
    float pickDist = 0.0f;
    if (PickLocalLightVolume(parsed, rayOrigin, rayDir, pickDist) != 0)
    {
        std::fprintf(stderr, "PickLocalLightVolume failed to hit Atrium AABB\n");
        return false;
    }

    MergeEditorLocalLightVolumesYaml(yaml, "e1m1", {}, true);
    ReadEditorLocalLightVolumesYaml(yaml, "e1m1", parsed, hasBlock);
    if (!hasBlock || !parsed.empty() || yaml.find("other_map:") == std::string::npos)
    {
        std::fprintf(stderr, "Empty local_volumes: [] persistence or sibling preservation failed\n");
        return false;
    }

    EditorScene scene;
    scene.hasBounds = true;
    scene.boundsMin[0] = -512.0f;
    scene.boundsMin[1] = -256.0f;
    scene.boundsMin[2] = 0.0f;
    scene.boundsMax[0] = 512.0f;
    scene.boundsMax[1] = 256.0f;
    scene.boundsMax[2] = 256.0f;
    const std::vector<EditorLocalLightVolume> autoVols = GenerateEditorLocalLightVolumes(scene);
    return !autoVols.empty() && autoVols[0].halfExtents[0] > 0.0f;
}

float EvalDefaultMaterialEmission(const EditorMaterialParams &mat)
{
    QrGeometryUploadInfo upload = {};
    ApplyEditorMaterial(mat, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upload);
    return upload.defaultEmission;
}

bool VerifyUniformLightEmissionScalars()
{
    EditorMaterialParams lightParams;
    lightParams.enabled = true;
    lightParams.emissiveEnabled = true;
    lightParams.luma = true;
    lightParams.emissiveFactor = 1.0f;

    lightParams.lightBrightness = 0.0f;
    const float offScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.lightBrightness = 0.50f;
    const float halfScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.lightBrightness = 0.61f;
    const float dimScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.lightBrightness = 1.0f;
    const float unitScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.lightBrightness = 5.0f;
    const float mediumScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.lightBrightness = 50.0f;
    const float brightScale = EvalDefaultMaterialEmission(lightParams);
    lightParams.emissiveEnabled = false;
    const float disabledScale = EvalDefaultMaterialEmission(lightParams);

    EditorMaterialParams lightHalfParams = lightParams;
    lightHalfParams.emissiveEnabled = true;
    lightHalfParams.lightBrightness = 1.0f;
    lightHalfParams.emissiveFactor = 0.5f;
    const float lightHalf = EvalDefaultMaterialEmission(lightHalfParams);

    const float expectedHalf = 0.85f * std::pow(0.50f, 0.45f);
    const float expectedDim = 0.85f * std::pow(0.61f, 0.45f);
    return Check(offScale > 0.0f && offScale < 1e-4f, "brightness 0 avoids legacy 1.0 fallback") &&
           Check(std::fabs(halfScale - expectedHalf) < 1e-4f, "half lamp defaultEmission") &&
           Check(std::fabs(dimScale - expectedDim) < 1e-4f, "dim lamp defaultEmission") &&
           Check(std::fabs(unitScale - 0.85f) < 1e-4f, "unit lamp defaultEmission") &&
           Check(std::fabs(mediumScale - 2.21f) < 1e-4f, "5.0 lamp HDR defaultEmission") &&
           Check(std::fabs(brightScale - 17.51f) < 1e-3f, "bright 50 lamp HDR defaultEmission") &&
           Check(std::fabs(lightHalf - 0.425f) < 1e-4f, "uniform luma factor=0.5 scales half") &&
           Check(halfScale > offScale && dimScale > halfScale && unitScale > dimScale &&
                     mediumScale > unitScale && brightScale > unitScale * 20.0f,
                 "lamp defaultEmission scales monotonically") &&
           Check(disabledScale == 0.0f, "emissiveEnabled=false zeros defaultEmission");
}

bool VerifyNonLightAndMaskedEmissionScalars()
{
    EditorMaterialParams nonLightParams;
    nonLightParams.enabled = true;
    nonLightParams.emissiveEnabled = true;
    nonLightParams.luma = false;
    nonLightParams.emissiveFactor = 1.0f;
    const float nonLightUnit = EvalDefaultMaterialEmission(nonLightParams);
    nonLightParams.emissiveFactor = 0.5f;
    const float nonLightHalf = EvalDefaultMaterialEmission(nonLightParams);
    nonLightParams.emissiveFactor = 3.0f;
    const float nonLightHdr = EvalDefaultMaterialEmission(nonLightParams);
    nonLightParams.emissiveFactor = 0.0f;
    const float nonLightZero = EvalDefaultMaterialEmission(nonLightParams);

    EditorMaterialParams maskedTexParams;
    maskedTexParams.enabled = true;
    maskedTexParams.emissiveEnabled = true;
    maskedTexParams.luma = false;
    maskedTexParams.emissiveTexture = "lamp_glow";
    maskedTexParams.emissiveFactor = 1.0f;
    const float maskedTexUnit = EvalDefaultMaterialEmission(maskedTexParams);
    maskedTexParams.emissiveFactor = 3.0f;
    const float maskedTexHdr = EvalDefaultMaterialEmission(maskedTexParams);

    EditorMaterialParams blockParams = nonLightParams;
    blockParams.emissiveFactor = 1.0f;
    blockParams.hasColorEmissive = true;
    EditorEmissiveBlock block;
    block.factor = 2.5f;
    blockParams.emissiveBlocks.push_back(block);
    const float blockHdr = EvalDefaultMaterialEmission(blockParams);

    return Check(std::fabs(nonLightUnit - 1.0f) < 1e-4f,
                 "uniform non-light emissiveFactor=1 emits 1.0") &&
           Check(std::fabs(nonLightHalf - 0.5f) < 1e-4f,
                 "uniform non-light emissiveFactor=0.5 emits 0.5") &&
           Check(std::fabs(nonLightHdr - 3.0f) < 1e-4f, "non-light emissiveFactor>1 unlocks HDR") &&
           Check(nonLightZero == 0.0f, "uniform non-light emissiveFactor=0 zeros defaultEmission") &&
           Check(maskedTexUnit == 0.0f, "masked texture emissiveFactor=1 preserves 0.0 default") &&
           Check(std::fabs(maskedTexHdr - 3.0f) < 1e-4f, "masked texture HDR unlocks >1") &&
           Check(std::fabs(blockHdr - 2.5f) < 1e-4f, "color block factor>1 unlocks HDR");
}

bool VerifyApplyEditorMaterialEmissionScalars()
{
    return VerifyUniformLightEmissionScalars() && VerifyNonLightAndMaskedEmissionScalars();
}

bool VerifyRuntimeEmissionUploadByLightBrightness()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    const auto runUpload = [](float lampBrightness, bool wallEmissiveEnabled, float &outWall,
                              float &outLamp, size_t &outBakes) {
        EditorSceneRuntime rt;
        BuildForceRasterTestRuntime(rt, true);
        const int32_t wallIdx = rt.materials.IndexOf("textures/wall");
        const int32_t flameIdx = rt.materials.IndexOf("progs/flame2.mdl:frame0");
        if (wallIdx >= 0)
        {
            rt.materials.At(size_t(wallIdx)).luma = true;
            rt.materials.At(size_t(wallIdx)).emissiveEnabled = wallEmissiveEnabled;
            rt.materials.At(size_t(wallIdx)).lightBrightness = 50.0f;
        }
        if (flameIdx >= 0)
        {
            rt.materials.At(size_t(flameIdx)).luma = true;
            rt.materials.At(size_t(flameIdx)).emissiveEnabled = true;
            rt.materials.At(size_t(flameIdx)).lightBrightness = lampBrightness;
        }

        EditorAssetSource assets;
        QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
        rt.CreateTextureMaterials(dummyInstance, assets);
        ResetRuntimeUploadLog(true);
        const bool ok = rt.UploadStaticGeometry(dummyInstance, assets, QrMaterial(999u));
        outWall = g_recordedTracedUploads.size() >= 1u ? g_recordedTracedUploads[0].defaultEmission
                                                       : -1.0f;
        outLamp = g_recordedTracedUploads.size() >= 2u ? g_recordedTracedUploads[1].defaultEmission
                                                       : -1.0f;
        outBakes = rt.materialBakes.Count();
        rt.DestroyGpuResources(dummyInstance);
        return ok && g_recordedTracedUploads.size() == 2u;
    };

    float wallDim = -1.0f;
    float lampDim = -1.0f;
    size_t dimBakes = 999u;
    float wallBright = -1.0f;
    float lampBright = -1.0f;
    size_t brightBakes = 999u;
    float wallUniform = -1.0f;
    float lampUniform = -1.0f;
    size_t uniformBakes = 999u;
    const float expectedDim = 0.85f * std::pow(0.61f, 0.45f);
    return Check(runUpload(0.61f, false, wallDim, lampDim, dimBakes), "dim static upload succeeded") &&
           Check(runUpload(50.0f, false, wallBright, lampBright, brightBakes),
                 "bright static upload succeeded") &&
           Check(runUpload(1.0f, true, wallUniform, lampUniform, uniformBakes),
                 "uniform wall static upload succeeded") &&
           Check(wallDim == 0.0f && wallBright == 0.0f,
                 "non-emissive wall must keep defaultEmission == 0.0") &&
           Check(std::fabs(wallUniform - 17.51f) < 1e-3f && uniformBakes == 0u,
                 "uniform emissive wall uploads 17.51 without GPU bake") &&
           Check(std::fabs(lampDim - expectedDim) < 1e-4f, "dim lamp upload scale") &&
           Check(std::fabs(lampBright - 17.51f) < 1e-3f, "bright lamp upload scale");
}

bool TestMaterialEmissionScaleByLightBrightness()
{
    return VerifyApplyEditorMaterialEmissionScalars() &&
           VerifyRuntimeEmissionUploadByLightBrightness();
}

struct MediumTestQuadRect
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float z = 0.0f;
};

void AppendMediumTestQuad(EditorScene &scene, const char *texName, EditorSurfaceKind kind,
                          const MediumTestQuadRect &r)
{
    EditorSurface surf;
    surf.textureName = texName;
    surf.kind = kind;
    EditorSurfaceFace face;
    face.normal[2] = 1.0f;
    const float corners[4][3] = {
        { r.x0, r.y0, r.z },
        { r.x1, r.y0, r.z },
        { r.x1, r.y1, r.z },
        { r.x0, r.y1, r.z },
    };
    for (int i = 0; i < 4; i++)
    {
        QrVertex v = {};
        std::copy_n(corners[i], 3, v.position);
        v.normal[2] = 1.0f;
        surf.vertices.push_back(v);
        face.positions.push_back({ { corners[i][0], corners[i][1], corners[i][2] } });
    }
    surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    face.indexCount = 6u;
    surf.faces.push_back(std::move(face));
    scene.surfaces.push_back(std::move(surf));
}

bool PointInsideMediumBoxUnits(const EditorResolvedMediumVolume &vol, float x, float y, float z)
{
    return x >= vol.boundsMinUnits[0] && x <= vol.boundsMaxUnits[0] &&
           y >= vol.boundsMinUnits[1] && y <= vol.boundsMaxUnits[1] &&
           z >= vol.boundsMinUnits[2] && z <= vol.boundsMaxUnits[2];
}

void BuildLShapedPoolBspScene(EditorScene &scene)
{
    scene.nodes.resize(6);
    scene.nodes[0] = { { 1.0f, 0.0f, 0.0f }, 288.0f, { 1, 2 } };
    scene.nodes[1] = { { 1.0f, 0.0f, 0.0f }, 480.0f, { -8, -7 } };
    scene.nodes[2] = { { 0.0f, 0.0f, 1.0f }, 128.0f, { -6, 3 } };
    scene.nodes[3] = { { 1.0f, 0.0f, 0.0f }, 128.0f, { 4, 5 } };
    scene.nodes[4] = { { 0.0f, 1.0f, 0.0f }, 64.0f, { -5, -3 } };
    scene.nodes[5] = { { 0.0f, 0.0f, 1.0f }, 64.0f, { -2, -4 } };

    EditorWorldClusters &wc = scene.worldClusters;
    wc.numLeafs = 8u;
    wc.mins.resize(9u);
    wc.maxs.resize(9u);
    wc.flags.assign(9u, QR_WORLD_CLUSTER_SOLID_BIT);
    wc.leafCluster.resize(8u, 0u);
    wc.contents = { -2, -3, -3, -3, -2, 0, -5, -3 };

    const float mn1[3] = { 0, 0, 64 }, mx1[3] = { 128, 128, 128 };
    const float mn2[3] = { 128, 0, 64 }, mx2[3] = { 256, 64, 128 };
    const float mn3[3] = { 0, 0, 0 }, mx3[3] = { 128, 128, 64 };
    const float mn4[3] = { 128, 64, 0 }, mx4[3] = { 256, 128, 128 };
    const float mn5[3] = { 0, 0, 128 }, mx5[3] = { 256, 128, 256 };
    const float mn6[3] = { 320, 0, 32 }, mx6[3] = { 448, 128, 96 };
    const float mn7[3] = { 500, 0, 64 }, mx7[3] = { 564, 64, 128 };
    const float *minsList[7] = { mn1, mn2, mn3, mn4, mn5, mn6, mn7 };
    const float *maxsList[7] = { mx1, mx2, mx3, mx4, mx5, mx6, mx7 };
    const uint8_t flagsList[7] = {
        QR_WORLD_CLUSTER_LIQUID_BIT, QR_WORLD_CLUSTER_LIQUID_BIT, QR_WORLD_CLUSTER_LIQUID_BIT,
        QR_WORLD_CLUSTER_SOLID_BIT,  0u,                          QR_WORLD_CLUSTER_LIQUID_BIT,
        QR_WORLD_CLUSTER_LIQUID_BIT,
    };
    for (size_t k = 0; k < 7u; k++)
    {
        const size_t leaf = k + 1u;
        wc.mins[leaf] = { { minsList[k][0], minsList[k][1], minsList[k][2] } };
        wc.maxs[leaf] = { { maxsList[k][0], maxsList[k][1], maxsList[k][2] } };
        wc.flags[leaf] = flagsList[k];
        wc.leafCluster[leaf] = uint32_t(leaf);
    }

    AppendMediumTestQuad(scene, "*water1", EditorSurfaceKind::Water,
                         { 0.0f, 0.0f, 128.0f, 128.0f, 128.0f });
    AppendMediumTestQuad(scene, "*lava1", EditorSurfaceKind::Lava,
                         { 320.0f, 0.0f, 448.0f, 128.0f, 96.0f });
    AppendMediumTestQuad(scene, "*water_untagged", EditorSurfaceKind::Water,
                         { 500.0f, 0.0f, 564.0f, 64.0f, 128.0f });
}

bool VerifyParsedParticleMediumParams(const EditorMaterialParams &parsed)
{
    const bool scalarOk = parsed.particleMedium == EditorParticleMediumType::Lava &&
                          Near(parsed.particleMediumDensity, 2.4f) &&
                          Near(parsed.particleMediumViscosity, -1.0f) &&
                          Near(parsed.particleMediumGravityScale, 0.45f);
    const bool flowOk = Near(parsed.particleMediumFlow[0], -1.5f) &&
                        Near(parsed.particleMediumFlow[1], 2.25f) &&
                        Near(parsed.particleMediumFlow[2], 0.5f);
    const bool hazardOk = Near(parsed.particleMediumTurbulenceStrength, -0.5f) &&
                          Near(parsed.particleMediumTurbulenceFrequency, 1.6f) &&
                          Near(parsed.particleMediumQuench, -1.0f) &&
                          Near(parsed.particleMediumHazard, 4.25f) &&
                          Near(parsed.particleMediumDepth, 3.2f) &&
                          parsed.particleMediumPassThrough == 1;
    return Check(scalarOk, "parsed medium scalar values mismatch") &&
           Check(flowOk, "parsed medium flow mismatch") &&
           Check(hazardOk, "parsed medium turbulence/hazard/depth/passThrough mismatch");
}

bool TestMaterialParticleMediumYamlRoundTrip()
{
    EditorMaterialEntry entry;
    entry.name = "*lava1";
    entry.params.particleMedium = EditorParticleMediumType::Lava;
    entry.params.particleMediumDensity = 2.4f;
    entry.params.particleMediumViscosity = -1.0f;
    entry.params.particleMediumGravityScale = 0.45f;
    entry.params.particleMediumFlow[0] = -1.5f;
    entry.params.particleMediumFlow[1] = 2.25f;
    entry.params.particleMediumFlow[2] = 0.5f;
    entry.params.particleMediumTurbulenceStrength = -0.5f;
    entry.params.particleMediumTurbulenceFrequency = 1.6f;
    entry.params.particleMediumQuench = -1.0f;
    entry.params.particleMediumHazard = 4.25f;
    entry.params.particleMediumDepth = 3.2f;
    entry.params.particleMediumPassThrough = 1;

    EditorMaterialsDocument doc;
    const std::string saved = doc.WriteMerged({ entry });
    if (!Check(saved.find("particle_medium: lava") != std::string::npos, "missing particle_medium") ||
        !Check(saved.find("particle_medium_flow: -1.5 2.25 0.5") != std::string::npos,
               "missing signed flow vector") ||
        !Check(saved.find("particle_medium_pass_through: true") != std::string::npos,
               "missing pass_through flag"))
    {
        return false;
    }

    EditorMaterialsDocument reloaded;
    reloaded.LoadFromText(saved);
    EditorMaterialParams parsed;
    if (!Check(reloaded.ReadMaterial("*lava1", parsed), "failed to reload particle_medium material") ||
        !VerifyParsedParticleMediumParams(parsed))
    {
        return false;
    }

    entry.params = EditorMaterialParams{};
    const std::string cleared = reloaded.WriteMerged({ entry });
    return Check(cleared.find("particle_medium") == std::string::npos,
                 "resetting particleMedium to None must strip all particle_medium YAML keys");
}

bool VerifyWaterBspBoxes(const std::vector<EditorResolvedMediumVolume> &volumes)
{
    int waterCount = 0;
    bool hasDeepWest = false;
    for (const EditorResolvedMediumVolume &v : volumes)
    {
        if (v.kind != EditorParticleMediumType::Water)
        {
            continue;
        }
        waterCount++;
        if (PointInsideMediumBoxUnits(v, 192.0f, 96.0f, 96.0f))
        {
            return Check(false, "water L-pool must never leak into solid stone corner");
        }
        if (Near(v.boundsMinUnits[0], 0.0f) && Near(v.boundsMaxUnits[0], 128.0f) &&
            Near(v.boundsMinUnits[2], 0.0f) && Near(v.boundsMaxUnits[2], 128.0f) &&
            Near(v.gpuVolume.worldFromLocal.matrix[0][0], 1.6f) &&
            Near(v.gpuVolume.worldFromLocal.matrix[0][3], 1.6f))
        {
            hasDeepWest = true;
        }
    }
    return Check(waterCount == 2, "expected 2 lossless water boxes after coplanar Z merge") &&
           Check(hasDeepWest, "expected deep underwater leaf flood-fill and coplanar Z merge");
}

bool TestSceneMaterialMediumVolumesBspLeaves()
{
    EditorScene scene;
    BuildLShapedPoolBspScene(scene);
    EditorMaterialTable table;
    table.Rebuild(scene);

    const int32_t wIdx = table.IndexOf("*water1");
    const int32_t lIdx = table.IndexOf("*lava1");
    if (!Check(wIdx >= 0 && lIdx >= 0, "expected water and lava materials in table"))
    {
        return false;
    }
    table.At(size_t(wIdx)).particleMedium = EditorParticleMediumType::Water;
    table.At(size_t(wIdx)).particleMediumFlow[0] = 2.0f;
    table.At(size_t(lIdx)).particleMedium = EditorParticleMediumType::Lava;

    std::vector<EditorResolvedMediumVolume> volumes;
    BuildSceneMaterialMediumVolumes(scene, table, volumes);

    if (!Check(volumes.size() == 3u, "expected 2 water + 1 lava volumes (untagged water ignored)") ||
        !VerifyWaterBspBoxes(volumes))
    {
        return false;
    }

    const EditorResolvedMediumVolume *lavaVol = nullptr;
    for (const EditorResolvedMediumVolume &v : volumes)
    {
        if (v.kind == EditorParticleMediumType::Lava)
        {
            lavaVol = &v;
        }
    }
    return Check(lavaVol != nullptr, "expected lava medium volume") &&
           Check((lavaVol->gpuVolume.flags & QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT) != 0u,
                 "opaque lava surface must auto-enable pass-through") &&
           Check(lavaVol->gpuVolume.priority == 20, "lava priority mismatch");
}

bool TestSceneMaterialMediumVolumesFallbackRaycastAndRuntimeSync()
{
    EditorSceneRuntime rt;
    AppendMediumTestQuad(rt.scene, "custom_pool", EditorSurfaceKind::Opaque,
                         { 0.0f, 0.0f, 80.0f, 80.0f, 120.0f });
    AppendMediumTestQuad(rt.scene, "stone", EditorSurfaceKind::Opaque,
                         { -40.0f, -40.0f, 120.0f, 120.0f, 40.0f });
    rt.materials.Rebuild(rt.scene);
    const int32_t poolIdx = rt.materials.IndexOf("custom_pool");
    if (!Check(poolIdx >= 0, "expected custom_pool material"))
    {
        return false;
    }
    rt.materials.At(size_t(poolIdx)).particleMedium = EditorParticleMediumType::Custom;

    std::vector<EditorResolvedMediumVolume> autoVols;
    BuildSceneMaterialMediumVolumes(rt.scene, rt.materials, autoVols);
    if (!Check(autoVols.size() == 1u, "fallback raycast expected 1 medium volume") ||
        !Check(Near(autoVols[0].boundsMaxUnits[2], 120.0f) &&
                   Near(autoVols[0].boundsMinUnits[2], 40.0f),
               "fallback auto floor trace must reach z=40 stone bottom") ||
        !Check(Near(autoVols[0].gpuVolume.worldFromLocal.matrix[2][2], 1.0f) &&
                   Near(autoVols[0].gpuVolume.worldFromLocal.matrix[2][3], 2.0f),
               "fallback auto depth meter transform mismatch"))
    {
        return false;
    }

    rt.materials.At(size_t(poolIdx)).particleMediumDepth = 3.5f;
    EditorAssetSource assets;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1));
    ResetRuntimeUploadLog(false);
    if (!Check(rt.UploadStaticGeometry(dummyInstance, assets, QR_NO_MATERIAL),
               "UploadStaticGeometry failed in medium sync test"))
    {
        return false;
    }
    if (!Check(g_uploadedMediumVolumes.size() == 1u, "UploadStaticGeometry must upload medium volumes") ||
        !Check(Near(rt.resolvedMediumVolumes[0].boundsMinUnits[2], -20.0f),
               "explicit particleMediumDepth override mismatch"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    rt.materials.At(size_t(poolIdx)).particleMedium = EditorParticleMediumType::None;
    rt.mediumVolumesDirty = true;
    rt.UploadParticleSystems(dummyInstance, assets, false);
    const bool clearedOk =
        Check(g_uploadedMediumVolumes.empty(), "clearing material medium must clear GPU volumes");
    rt.DestroyGpuResources(dummyInstance);
    return clearedOk;
}

EditorAiLocalConfig MakePopulatedGeminiTestConfig(const EditorAiLocalConfig &base)
{
    EditorAiLocalConfig cfg = base;
    cfg.provider = EditorAiProvider::GeminiApi;
    cfg.geminiApiKey = "AIzaTestKey123";
    cfg.geminiModel = "gemini-nano-banana-2.1";
    cfg.geminiImageSize = "2K";
    cfg.dialogParams.prompt = "металлические панели: ржавчина";
    cfg.dialogParams.heightPrompt = "болты выпуклые, швы вогнутые";
    cfg.dialogParams.normalPrompt = "четкие фаски, ровные пластины";
    cfg.dialogParams.glossPrompt = "ржавчина матовая, кромки блестящие";
    cfg.dialogParams.presetId = "metal_rust";
    cfg.dialogParams.textureStyle = EditorAiTextureStyle::CartoonComic;
    cfg.dialogParams.useReference = false;
    cfg.dialogParams.upscale = { 2, 0.75f, 0.35f, false };
    cfg.dialogParams.delight = { 0.85f, 0.40f, false };
    cfg.dialogParams.delightUseUpscaled = false;
    cfg.dialogParams.pbrSeamless = false;
    cfg.dialogParams.pbrUseUpscaled = false;
    cfg.dialogParams.pbrUseDelit = false;
    cfg.dialogParams.pbrGenerateHeight = false;
    cfg.dialogParams.pbrGenerateNormals = true;
    cfg.dialogParams.pbrGenerateGloss = false;
    cfg.dialogParams.pbrHeight = { true, 0.2f, 0.55f, 0.12f, { 1.45f, -0.15f } };
    cfg.dialogParams.pbrNormal = {
        false, true, 0.1f, 0.25f, 0.30f, { 1.10f, 0.05f }, 2.1f, 0.35f, 0.42f, 0.15f
    };
    cfg.dialogParams.pbrGloss = { true, 0.3f, 0.65f, { 1.80f, 0.22f } };
    cfg.dialogParams.emissiveTone = { 2.25f, 0.18f };
    return cfg;
}

bool VerifyGeminiKeyOnlyPreservation(const std::filesystem::path &cfgPath,
                                      const EditorAiLocalConfig &orig)
{
    std::string err;
    EditorAiLocalConfig keyOnlyUpdate;
    if (!LoadEditorAiLocalConfig(cfgPath, keyOnlyUpdate, err))
    {
        return false;
    }
    keyOnlyUpdate.geminiApiKey = "AIzaUpdatedFromSystemTab999";
    EditorAiLocalConfig afterKeyUpdate;
    return SaveEditorAiLocalConfig(cfgPath, keyOnlyUpdate, err) &&
           LoadEditorAiLocalConfig(cfgPath, afterKeyUpdate, err) &&
           afterKeyUpdate.geminiApiKey == "AIzaUpdatedFromSystemTab999" &&
           afterKeyUpdate.provider == orig.provider &&
           afterKeyUpdate.dialogParams == orig.dialogParams;
}

bool VerifyLegacyPreservePixelArtJson(const std::filesystem::path &tmpDir)
{
    std::string err;
    const std::filesystem::path legacyStylePath = tmpDir / "ai_legacy_px.json";
    {
        std::ofstream lf(legacyStylePath, std::ios::binary | std::ios::trunc);
        lf << "{\"dialog_params\":{\"preserve_pixel_art\":true}}";
    }
    EditorAiLocalConfig legacyPx;
    return LoadEditorAiLocalConfig(legacyStylePath, legacyPx, err) &&
           legacyPx.dialogParams.textureStyle == EditorAiTextureStyle::PixelArt;
}

bool VerifyGeminiReloadedConfigState(const EditorAiLocalConfig &cfg,
                                     const EditorAiLocalConfig &reloaded)
{
    return reloaded == cfg && !reloaded.dialogParams.useReference &&
           !reloaded.dialogParams.pbrGenerateHeight &&
           reloaded.dialogParams.pbrGenerateNormals &&
           !reloaded.dialogParams.pbrGenerateGloss &&
           reloaded.dialogParams.heightPrompt == cfg.dialogParams.heightPrompt &&
           reloaded.dialogParams.normalPrompt == cfg.dialogParams.normalPrompt &&
           reloaded.dialogParams.glossPrompt == cfg.dialogParams.glossPrompt &&
           std::abs(reloaded.dialogParams.pbrNormal.directSmooth - 0.42f) < 1e-3f &&
           std::abs(reloaded.dialogParams.pbrNormal.directMicroDetail - 0.15f) < 1e-3f &&
           reloaded.dialogParams.pbrHeight != EditorAiPbrHeightParams{} &&
           reloaded.dialogParams.pbrNormal != EditorAiPbrNormalParams{} &&
           reloaded.dialogParams.pbrGloss != EditorAiPbrGlossParams{};
}

bool VerifyGeminiLegacyConfigDefaults(const EditorAiLocalConfig &cfg)
{
    return cfg.provider == EditorAiProvider::LocalGguf &&
           cfg.geminiModel == "gemini-nano-banana-3" && cfg.geminiImageSize == "1K" &&
           cfg.dialogParams.useReference && cfg.dialogParams.pbrGenerateHeight &&
           cfg.dialogParams.pbrGenerateNormals && cfg.dialogParams.pbrGenerateGloss &&
           cfg.dialogParams.heightPrompt.empty() && cfg.dialogParams.normalPrompt.empty() &&
           cfg.dialogParams.glossPrompt.empty() &&
           cfg.dialogParams.pbrNormal.directSmooth == 0.0f &&
           cfg.dialogParams.pbrNormal.directMicroDetail == 0.0f;
}

bool VerifyGeminiConfigRoundTrip()
{
    ScopedTempTestDir tmp("qray_test_gemini_cfg");
    const std::filesystem::path cfgPath = tmp.dir / "ai_local.json";
    std::string err;

    {
        std::ofstream legacy(cfgPath, std::ios::binary | std::ios::trunc);
        legacy << "{\"active_backend\":\"pbrfusion4\",\"processing_res\":768,\"models_dir\":\"\"}";
    }
    EditorAiLocalConfig baseCfg;
    const bool legacyOk = LoadEditorAiLocalConfig(cfgPath, baseCfg, err) &&
                          VerifyGeminiLegacyConfigDefaults(baseCfg);

    const EditorAiLocalConfig cfg = MakePopulatedGeminiTestConfig(baseCfg);
    const bool savedOk = SaveEditorAiLocalConfig(cfgPath, cfg, err);

    EditorAiLocalConfig reloaded;
    const bool reloadOk = LoadEditorAiLocalConfig(cfgPath, reloaded, err) &&
                          VerifyGeminiReloadedConfigState(cfg, reloaded);
    const bool keyPreserveOk = VerifyGeminiKeyOnlyPreservation(cfgPath, cfg);
    if (!Check(VerifyLegacyPreservePixelArtJson(tmp.dir),
               "Legacy preserve_pixel_art JSON migration failed"))
    {
        return false;
    }

#if !defined(_WIN32)
    struct stat st{};
    const bool permOk = (::stat(cfgPath.c_str(), &st) == 0) && ((st.st_mode & 0777) == 0600);
#else
    const bool permOk = true;
#endif
    return Check(legacyOk && savedOk && reloadOk && keyPreserveOk && permOk,
                 "Gemini Cloud config round-trip, defaults, or POSIX 0600 permissions failed");
}

bool IsValidStrictJson(const std::string &s);

bool VerifyGeminiCodecAndAspectRatios(std::vector<uint8_t> &outPng, std::string &outB64)
{
    std::vector<uint8_t> rgba(16u * 4u, 255u);
    for (uint32_t i = 0; i < 16u; i++)
    {
        rgba[i * 4u + 0u] = uint8_t(10u + i * 12u);
        rgba[i * 4u + 1u] = uint8_t(200u - i * 8u);
        rgba[i * 4u + 2u] = 77u;
    }
    std::vector<uint8_t> dec;
    uint32_t decW = 0u;
    uint32_t decH = 0u;
    const bool pngOk = EncodeEditorRgbPng(4u, 4u, rgba, outPng) &&
                       DecodeEditorImageRgba(outPng, decW, decH, dec) && decW == 4u &&
                       decH == 4u && dec == rgba;

    outB64 = EncodeBase64(outPng.data(), outPng.size());
    std::vector<uint8_t> b64Back;
    const bool b64Ok = !outB64.empty() && DecodeBase64(outB64, b64Back) && b64Back == outPng;
    const bool ratioOk = SelectGeminiAspectRatio(128u, 128u) == "1:1" &&
                         SelectGeminiAspectRatio(128u, 64u) == "16:9" &&
                         SelectGeminiAspectRatio(64u, 256u) == "1:4";
    return pngOk && b64Ok && ratioOk;
}

bool VerifyGeminiPromptVariants(std::string &outPixelPrompt)
{
    EditorAiInferenceRequest req;
    req.mapKind = EditorAiMapKind::Height;
    req.seamless = true;
    req.preservePixelArt = true;
    req.userPrompt = "металлические панели: ржавчина вогнутая";
    outPixelPrompt = BuildGeminiPbrPrompt(req);
    const bool promptOk =
        outPixelPrompt.find("1:1 orthographic pixel alignment") != std::string::npos &&
        outPixelPrompt.find("flat stone") != std::string::npos &&
        outPixelPrompt.find("pixel-art") != std::string::npos &&
        outPixelPrompt.find("seamless") != std::string::npos &&
        outPixelPrompt.find("ржавчина вогнутая") != std::string::npos;

    EditorAiInferenceRequest upReq;
    upReq.mapKind = EditorAiMapKind::Upscale;
    upReq.textureStyle = EditorAiTextureStyle::Realism;
    const std::string upReal = BuildGeminiPbrPrompt(upReq);
    EditorAiInferenceRequest hReq;
    hReq.mapKind = EditorAiMapKind::Height;
    hReq.textureStyle = EditorAiTextureStyle::Realism;
    const std::string hSmooth = BuildGeminiPbrPrompt(hReq);
    upReq.textureStyle = EditorAiTextureStyle::RetroGame;
    const std::string retro = BuildGeminiPbrPrompt(upReq);
    upReq.textureStyle = EditorAiTextureStyle::CartoonComic;
    const std::string cartoon = BuildGeminiPbrPrompt(upReq);
    return promptOk &&
           upReal.find("Do NOT keep a pixelated or pixel-art look") != std::string::npos &&
           upReal.find("preserving its original pixel-art style") == std::string::npos &&
           hSmooth.find("without blocky pixel-art stair-stepping") != std::string::npos &&
           hSmooth.find("Respect the original pixel-art shapes") == std::string::npos &&
           retro.find("classic retro game") != std::string::npos &&
           cartoon.find("cartoon/comic") != std::string::npos;
}

bool VerifyGeminiJsonRequestsAndResponses(const std::string &prompt, const std::vector<uint8_t> &png,
                                          const std::string &b64)
{
    const std::string reqJson = BuildGeminiGenerateContentJson(prompt, b64, "1:1", "1K");
    const std::string req2Json =
        BuildGeminiGenerateContentJsonWithImages(prompt, { "AAAA", "BBBB" }, "3:2", "1K");
    const std::string req5Json =
        BuildGeminiGenerateContentJsonWithImages(prompt, { "A", "B", "C", "D", "E" }, "1:1", "");
    const bool reqOk = reqJson.find("\"responseModalities\":[\"IMAGE\",\"TEXT\"]") != std::string::npos &&
                       reqJson.find("\"aspectRatio\":\"1:1\"") != std::string::npos &&
                       reqJson.find("ржавчина вогнутая") != std::string::npos &&
                       IsValidStrictJson(reqJson) && IsValidStrictJson(req2Json) &&
                       IsValidStrictJson(req5Json);

    ParsedGeminiImageResponse pCamel;
    const std::string camelResp =
        "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{\"mimeType\":\"image/png\","
        "\"data\":\"" +
        b64 + "\"}}]}}]}";
    ParsedGeminiImageResponse pSnake;
    const std::string snakeResp =
        "{\"candidates\":[{\"content\":{\"parts\":[{\"inline_data\":{\"mime_type\":\"image/png\","
        "\"data\":\"" +
        b64 + "\"}}]}}]}";
    ParsedGeminiImageResponse pErr;
    const bool parseOk =
        ParseGeminiGenerateContentResponse(camelResp, pCamel) && pCamel.hasImage &&
        pCamel.imageBytes == png && ParseGeminiGenerateContentResponse(snakeResp, pSnake) &&
        pSnake.hasImage && pSnake.imageBytes == png &&
        ParseGeminiGenerateContentResponse("{\"error\":{\"message\":\"Invalid key\"}}", pErr) &&
        !pErr.hasImage && pErr.errorMessage == "Invalid key";
    return reqOk && parseOk;
}

bool VerifyGeminiPngBase64AndProtocol()
{
    std::vector<uint8_t> png;
    std::string b64;
    std::string prompt;
    const bool ok = VerifyGeminiCodecAndAspectRatios(png, b64) &&
                    VerifyGeminiPromptVariants(prompt) &&
                    VerifyGeminiJsonRequestsAndResponses(prompt, png, b64);
    return Check(ok, "Gemini PNG/Base64/JSON protocol verification failed");
}

std::string MakeSyntheticGeminiImageJson(uint32_t w, uint32_t h, bool withCenterPlateau)
{
    std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4u, 255u);
    for (uint32_t y = 0; y < h; y++)
    {
        for (uint32_t x = 0; x < w; x++)
        {
            uint8_t v = 30u;
            if (withCenterPlateau && y >= 64u && y < 192u && x >= 128u && x < 384u)
            {
                v = 230u;
            }
            const size_t idx = (size_t(y) * w + x) * 4u;
            rgba[idx + 0u] = v;
            rgba[idx + 1u] = v;
            rgba[idx + 2u] = v;
        }
    }
    std::vector<uint8_t> png;
    EncodeEditorRgbPng(w, h, rgba, png);
    return "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{\"mimeType\":"
           "\"image/png\",\"data\":\"" +
           EncodeBase64(png.data(), png.size()) + "\"}}]}}]}";
}

bool VerifyGeminiMockPixelResampling(const EditorAiInferenceRequest &upReq,
                                     const std::string &synthJson, bool preservePixelArt)
{
    EditorAiInferenceRequest cbReq = upReq;
    cbReq.preservePixelArt = preservePixelArt;
    for (uint32_t y = 0; y < 64u; y++)
    {
        for (uint32_t x = 0; x < 64u; x++)
        {
            const uint8_t v = ((x + y) & 1u) != 0u ? 255u : 0u;
            const size_t idx = (size_t(y) * 64u + x) * 4u;
            cbReq.diffuseRgba[idx + 0u] = v;
            cbReq.diffuseRgba[idx + 1u] = v;
            cbReq.diffuseRgba[idx + 2u] = v;
        }
    }
    std::string capturedPngB64;
    const EditorAiGeminiTransportFn captureTransport =
        [&](const std::string &, const std::string &, const std::string &body,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            const size_t marker = body.find("\"data\":\"");
            if (marker != std::string::npos)
            {
                const size_t start = marker + 8u;
                const size_t end = body.find('"', start);
                if (end != std::string::npos)
                {
                    capturedPngB64 = body.substr(start, end - start);
                }
            }
            resp.statusCode = 200;
            resp.body = synthJson;
            return true;
        };
    const EditorAiInferenceResult r =
        RunEditorAiGeminiInferenceWithTransport(cbReq, captureTransport);
    std::vector<uint8_t> pngBytes;
    uint32_t cw = 0u;
    uint32_t ch = 0u;
    std::vector<uint8_t> canvasRgba;
    if (!r.ok || !DecodeBase64(capturedPngB64, pngBytes) ||
        !DecodeEditorImageRgba(pngBytes, cw, ch, canvasRgba) || cw != 512u || ch != 512u)
    {
        return false;
    }
    bool hasIntermediate = false;
    for (size_t i = 0; i < size_t(cw) * size_t(ch); i++)
    {
        const uint8_t v = canvasRgba[i * 4u];
        if (v > 10u && v < 245u)
        {
            hasIntermediate = true;
            break;
        }
    }
    return preservePixelArt ? !hasIntermediate : hasIntermediate;
}

bool VerifyGeminiMockGlossPostProcess()
{
    std::vector<uint8_t> noisyGloss(32u * 32u * 4u, 255u);
    for (uint32_t y = 0; y < 32u; y++)
    {
        for (uint32_t x = 0; x < 32u; x++)
        {
            const int base = (x < 16u) ? 40 : 210;
            const int ripple = (((x + y) & 1u) != 0u) ? 8 : -8;
            const uint8_t v = uint8_t(base + ripple);
            const size_t i = (size_t(y) * 32u + x) * 4u;
            noisyGloss[i + 0u] = v;
            noisyGloss[i + 1u] = v;
            noisyGloss[i + 2u] = v;
        }
    }
    std::vector<uint8_t> smoothedGloss;
    std::vector<uint8_t> invertedGloss;
    EditorAiPbrGlossParams gpSmooth{ false, 0.0f, 0.35f, { 1.0f, 0.0f } };
    EditorAiPbrGlossParams gpInv{ true, 0.0f, 0.0f, { 1.0f, 0.0f } };
    ApplyEditorGlossPostProcess(noisyGloss, 32u, 32u, true, gpSmooth, smoothedGloss);
    ApplyEditorGlossPostProcess(noisyGloss, 32u, 32u, true, gpInv, invertedGloss);
    const size_t gLeft = (size_t(16) * 32u + 8u) * 4u;
    const size_t gLeftNext = (size_t(16) * 32u + 9u) * 4u;
    const size_t gRight = (size_t(16) * 32u + 24u) * 4u;
    return smoothedGloss.size() == noisyGloss.size() &&
           invertedGloss.size() == noisyGloss.size() &&
           std::abs(int(smoothedGloss[gLeft]) - int(smoothedGloss[gLeftNext])) < 8 &&
           int(smoothedGloss[gRight]) - int(smoothedGloss[gLeft]) > 140 &&
           invertedGloss[gLeft] > invertedGloss[gRight] + 100;
}

EditorAiInferenceRequest MakeMockGeminiHeightReq()
{
    EditorAiInferenceRequest req;
    req.provider = EditorAiProvider::GeminiApi;
    req.mapKind = EditorAiMapKind::Height;
    req.width = 128u;
    req.height = 64u;
    req.seamless = true;
    req.geminiApiKey = "test-secret-key";
    req.geminiModel = "gemini-nano-banana-3";
    req.geminiImageSize = "1K";
    req.diffuseRgba.assign(128u * 64u * 4u, 96u);
    return req;
}

bool VerifyGeminiCancelTransportMock(const EditorAiInferenceRequest &heightReq)
{
    std::atomic<bool> cancelFlag{ true };
    const EditorAiGeminiTransportFn cancelTransport =
        [](const std::string &, const std::string &, const std::string &,
           const std::atomic<bool> *cancelPtr, EditorAiGeminiHttpResponse &resp) {
            if (cancelPtr != nullptr && cancelPtr->load(std::memory_order_relaxed))
            {
                resp.cancelled = true;
                resp.transportError = "Cancelled";
                return false;
            }
            return true;
        };
    const EditorAiInferenceResult cRes =
        RunEditorAiGeminiInferenceWithTransport(heightReq, cancelTransport, &cancelFlag);
    return !cRes.ok && cRes.cancelled;
}

bool VerifyGeminiMockHeightGlossCases(const EditorAiInferenceRequest &heightReq,
                                       const EditorAiGeminiTransportFn &mockTransport,
                                       const bool &sawEndpointAndKey, const bool &sawSquareAspect)
{
    const EditorAiInferenceResult hRes =
        RunEditorAiGeminiInferenceWithTransport(heightReq, mockTransport);
    const bool hOk = hRes.ok && sawEndpointAndKey && sawSquareAspect &&
                     hRes.outputWidth == 128u && hRes.outputHeight == 64u &&
                     hRes.rawHeight.size() == 128u * 64u &&
                     hRes.rawHeight[size_t(32) * 128u + 64u] >
                         hRes.rawHeight[size_t(4) * 128u + 4u] + 0.5f &&
                     std::abs(hRes.rawHeight[0] - hRes.rawHeight[size_t(63) * 128u]) < 0.05f;

    std::vector<uint8_t> normOut;
    BuildEditorNormalMapFromHeight(hRes.rawHeight, 128u, 64u, nullptr, EditorAiNormalParams{},
                                   normOut);
    EditorAiInferenceRequest glossReq = heightReq;
    glossReq.mapKind = EditorAiMapKind::Gloss;
    const EditorAiInferenceResult gRes =
        RunEditorAiGeminiInferenceWithTransport(glossReq, mockTransport);
    const bool gOk = gRes.ok && gRes.rawHeight.empty() &&
                     gRes.rawColorRgba.size() == 128u * 64u * 4u &&
                     gRes.rawColorRgba[(size_t(32) * 128u + 64u) * 4u] > 180u &&
                     gRes.rawColorRgba[(size_t(4) * 128u + 4u) * 4u] < 60u;

    return Check(hOk, "Gemini mock Cloud Height verification failed") &&
           Check(normOut.size() == 128u * 64u * 4u,
                 "Gemini mock Cloud Normals verification failed") &&
           Check(gOk, "Gemini mock Cloud Gloss verification failed");
}

bool VerifyGeminiMockUpscaleAndDelight(const EditorAiInferenceRequest &upReq,
                                       const EditorAiInferenceRequest &delightReq,
                                       const EditorAiGeminiTransportFn &mockTransport)
{
    const EditorAiInferenceResult uRes =
        RunEditorAiGeminiInferenceWithTransport(upReq, mockTransport);
    const bool uOk = uRes.ok && uRes.outputWidth == 256u && uRes.outputHeight == 256u &&
                     uRes.rawColorRgba.size() == 256u * 256u * 4u;

    const EditorAiInferenceResult delightInf = RunEditorAiTextureInference(delightReq);
    const EditorAiInferenceResult delightGem =
        RunEditorAiGeminiInferenceWithTransport(delightReq, mockTransport);
    const bool delightOk = !delightGem.ok &&
                           delightGem.errorMessage.find("disabled for Gemini API") !=
                               std::string::npos &&
                           delightInf.errorMessage.find("Gemini") == std::string::npos;

    return Check(uOk, "Gemini mock Cloud Upscale verification failed") &&
           Check(delightOk, "Gemini mock Cloud De-light guard verification failed");
}

bool VerifyGeminiMockInferenceAndSeamless()
{
    EditorAiInferenceRequest missingKeyReq;
    missingKeyReq.provider = EditorAiProvider::GeminiApi;
    missingKeyReq.width = 64u;
    missingKeyReq.height = 64u;
    missingKeyReq.diffuseRgba.assign(64u * 64u * 4u, 128u);
    const EditorAiInferenceResult failNoKey = RunEditorAiTextureInference(missingKeyReq);
    if (!Check(!failNoKey.ok && failNoKey.errorMessage.find("API key") != std::string::npos,
               "Missing Gemini API key must fail fast cleanly"))
    {
        return false;
    }

    const std::string synthJson = MakeSyntheticGeminiImageJson(512u, 512u, true);
    bool sawSquareAspect = false;
    bool sawEndpointAndKey = false;
    const EditorAiGeminiTransportFn mockTransport =
        [&](const std::string &url, const std::string &apiKey, const std::string &body,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            sawEndpointAndKey =
                (url == "https://generativelanguage.googleapis.com/v1beta/models/"
                        "gemini-nano-banana-3:generateContent" &&
                 apiKey == "test-secret-key");
            sawSquareAspect = body.find("\"aspectRatio\":\"1:1\"") != std::string::npos;
            resp.statusCode = 200;
            resp.body = synthJson;
            return true;
        };

    const EditorAiInferenceRequest heightReq = MakeMockGeminiHeightReq();
    EditorAiInferenceRequest upReq = heightReq;
    upReq.mapKind = EditorAiMapKind::Upscale;
    upReq.width = 64u;
    upReq.height = 64u;
    upReq.upscaleScale = 4;
    upReq.diffuseRgba.assign(64u * 64u * 4u, 96u);
    EditorAiInferenceRequest delightReq = heightReq;
    delightReq.mapKind = EditorAiMapKind::Delight;

    return VerifyGeminiMockHeightGlossCases(heightReq, mockTransport, sawEndpointAndKey,
                                            sawSquareAspect) &&
           VerifyGeminiMockUpscaleAndDelight(upReq, delightReq, mockTransport) &&
           Check(VerifyGeminiCancelTransportMock(heightReq),
                 "Gemini mock Cloud cancel verification failed") &&
           Check(VerifyGeminiMockPixelResampling(upReq, synthJson, true) &&
                     VerifyGeminiMockPixelResampling(upReq, synthJson, false),
                 "Gemini mock Cloud resampling verification failed") &&
           Check(VerifyGeminiMockGlossPostProcess(),
                 "Gemini mock Cloud Gloss post-process verification failed");
}

size_t CountSubstringOccurrences(const std::string &haystack, const std::string &needle)
{
    size_t count = 0u;
    size_t pos = 0u;
    while ((pos = haystack.find(needle, pos)) != std::string::npos)
    {
        count++;
        pos += needle.size();
    }
    return count;
}

void BuildEdgeStitchPair(uint32_t kSize, std::vector<uint8_t> &target, std::vector<uint8_t> &ref)
{
    target.assign(size_t(kSize) * kSize * 4u, 255u);
    ref.assign(size_t(kSize) * kSize * 4u, 255u);
    for (uint32_t y = 0u; y < kSize; y++)
    {
        for (uint32_t x = 0u; x < kSize; x++)
        {
            const size_t idx = (size_t(y) * kSize + x) * 4u;
            target[idx + 0u] = uint8_t(20u + x);
            target[idx + 1u] = uint8_t(40u + y);
            target[idx + 2u] = 90u;
            ref[idx + 0u] = uint8_t(160u + x);
            ref[idx + 1u] = uint8_t(120u + y);
            ref[idx + 2u] = 220u;
        }
    }
}

bool CheckOneEdgeCroppedStrip(const std::vector<uint8_t> &stitched,
                              const EditorAiSeamCanvasLayout &layout,
                              const std::vector<uint8_t> &target, const std::vector<uint8_t> &ref,
                              EditorAiReferenceEdge edge, uint32_t kSize, uint32_t kStrip)
{
    std::vector<uint8_t> croppedTarget;
    std::vector<uint8_t> croppedStrip;
    if (!CropEditorRgbaSubRect(stitched, layout.canvasW, layout.canvasH,
                               { layout.targetX, layout.targetY, layout.targetW, layout.targetH },
                               croppedTarget) ||
        !CropEditorRgbaSubRect(stitched, layout.canvasW, layout.canvasH,
                               { layout.refX, layout.refY, layout.refW, layout.refH },
                               croppedStrip) ||
        croppedTarget != target)
    {
        return false;
    }

    const uint32_t expRefX = (edge == EditorAiReferenceEdge::Left) ? (kSize - kStrip) : 0u;
    const uint32_t expRefY = (edge == EditorAiReferenceEdge::Top) ? (kSize - kStrip) : 0u;
    const size_t checkIdx = (size_t(5u) * layout.refW + 3u) * 4u;
    const size_t refIdx = (size_t(5u + expRefY) * kSize + (3u + expRefX)) * 4u;
    return croppedStrip.size() == size_t(layout.refW) * layout.refH * 4u &&
           croppedStrip[checkIdx + 0u] == ref[refIdx + 0u] &&
           croppedStrip[checkIdx + 1u] == ref[refIdx + 1u];
}

bool VerifyOneEdgeStitchedCanvasAndCrop(EditorAiReferenceEdge edge)
{
    constexpr uint32_t kSize = 16u;
    constexpr uint32_t kStrip = 8u;
    std::vector<uint8_t> target;
    std::vector<uint8_t> ref;
    BuildEdgeStitchPair(kSize, target, ref);

    EditorAiSeamStitchInput in{ target, kSize, kSize, ref, kSize, kSize, edge, kStrip, true };
    std::vector<uint8_t> stitched;
    EditorAiSeamCanvasLayout layout;
    if (!BuildEditorStitchedSeamRgba(in, stitched, layout))
    {
        return false;
    }

    const bool horiz =
        (edge == EditorAiReferenceEdge::Left || edge == EditorAiReferenceEdge::Right);
    const uint32_t expW = horiz ? (kSize + kStrip) : kSize;
    const uint32_t expH = horiz ? kSize : (kSize + kStrip);
    if (layout.canvasW != expW || layout.canvasH != expH ||
        stitched.size() != size_t(expW) * expH * 4u || layout.edge != edge)
    {
        return false;
    }

    return CheckOneEdgeCroppedStrip(stitched, layout, target, ref, edge, kSize, kStrip);
}

bool ValidateJsonValue(const std::string &s, size_t &i, int depth);

void SkipJsonWsTest(const std::string &s, size_t &i)
{
    while (i < s.size() && (s[i] == ' ' || s[i] == '\t' || s[i] == '\n' || s[i] == '\r'))
    {
        i++;
    }
}

bool ValidateJsonStringTest(const std::string &s, size_t &i)
{
    if (i >= s.size() || s[i] != '"')
        return false;
    i++;
    while (i < s.size())
    {
        const unsigned char c = static_cast<unsigned char>(s[i++]);
        if (c == '"')
            return true;
        if (c == '\\')
        {
            if (i >= s.size())
                return false;
            i++;
        }
        else if (c < 0x20u)
        {
            return false;
        }
    }
    return false;
}

bool ConsumeJsonObjectKeyColon(const std::string &s, size_t &i)
{
    if (!ValidateJsonStringTest(s, i))
        return false;
    SkipJsonWsTest(s, i);
    if (i >= s.size() || s[i] != ':')
        return false;
    i++;
    SkipJsonWsTest(s, i);
    return true;
}

bool ValidateJsonContainer(const std::string &s, size_t &i, int depth, bool isObject)
{
    const char openCh = isObject ? '{' : '[';
    const char closeCh = isObject ? '}' : ']';
    if (i >= s.size() || s[i] != openCh)
        return false;
    i++;
    SkipJsonWsTest(s, i);
    if (i < s.size() && s[i] == closeCh)
    {
        i++;
        return true;
    }
    while (i < s.size())
    {
        if (isObject && !ConsumeJsonObjectKeyColon(s, i))
            return false;
        if (!ValidateJsonValue(s, i, depth + 1))
            return false;
        SkipJsonWsTest(s, i);
        if (i < s.size() && s[i] == ',')
        {
            i++;
            SkipJsonWsTest(s, i);
            continue;
        }
        if (i < s.size() && s[i] == closeCh)
        {
            i++;
            return true;
        }
        return false;
    }
    return false;
}

bool ConsumeJsonKeywordTest(const std::string &s, size_t &i)
{
    for (const char *kw : { "true", "false", "null" })
    {
        const size_t len = std::strlen(kw);
        if (s.compare(i, len, kw) == 0)
        {
            i += len;
            return true;
        }
    }
    return false;
}

bool ValidateJsonValue(const std::string &s, size_t &i, int depth)
{
    if (depth > 32)
        return false;
    SkipJsonWsTest(s, i);
    if (i >= s.size())
        return false;
    if (s[i] == '{' || s[i] == '[')
        return ValidateJsonContainer(s, i, depth, s[i] == '{');
    if (s[i] == '"')
        return ValidateJsonStringTest(s, i);
    if (ConsumeJsonKeywordTest(s, i))
        return true;
    const size_t start = i;
    if (s[i] == '-')
        i++;
    while (i < s.size() && (std::isdigit(static_cast<unsigned char>(s[i])) || s[i] == '.' ||
                            s[i] == 'e' || s[i] == 'E' || s[i] == '+' || s[i] == '-'))
    {
        i++;
    }
    return i > start;
}

bool IsValidStrictJson(const std::string &s)
{
    size_t i = 0u;
    if (!ValidateJsonValue(s, i, 0))
        return false;
    SkipJsonWsTest(s, i);
    return i == s.size();
}

bool VerifyGeminiStitchedStripSelectionAndFourEdges()
{
    const uint32_t s512 = SelectGeminiStitchedStripSize(512u, 512u, 512u, 512u,
                                                        EditorAiReferenceEdge::Left);
    const uint32_t s256h = SelectGeminiStitchedStripSize(256u, 512u, 512u, 512u,
                                                         EditorAiReferenceEdge::Left);
    const uint32_t s128r = SelectGeminiStitchedStripSize(512u, 512u, 128u, 512u,
                                                         EditorAiReferenceEdge::Left);
    const bool sizesOk = (s512 == 256u) && (s256h == 256u) && (s128r == 128u) &&
                         (SelectGeminiAspectRatio(512u + s512, 512u) == "3:2") &&
                         (SelectGeminiAspectRatio(256u + s256h, 512u) == "1:1") &&
                         (SelectGeminiAspectRatio(512u + s128r, 512u) == "5:4");

    const bool edgesOk = VerifyOneEdgeStitchedCanvasAndCrop(EditorAiReferenceEdge::Left) &&
                         VerifyOneEdgeStitchedCanvasAndCrop(EditorAiReferenceEdge::Right) &&
                         VerifyOneEdgeStitchedCanvasAndCrop(EditorAiReferenceEdge::Top) &&
                         VerifyOneEdgeStitchedCanvasAndCrop(EditorAiReferenceEdge::Bottom);
    return Check(sizesOk, "Gemini stitched strip selection & aspect ratio check failed") &&
           Check(edgesOk, "4-edge stitched seam canvas & crop verification failed");
}

std::string MakeSplitGeminiResponseJson(uint32_t w, uint32_t h, uint32_t splitX, int mode,
                                        uint8_t leftVal, uint8_t rightVal)
{
    std::vector<uint8_t> rgba(size_t(w) * h * 4u, 255u);
    for (uint32_t y = 0u; y < h; y++)
    {
        for (uint32_t x = 0u; x < w; x++)
        {
            const size_t i = (size_t(y) * w + x) * 4u;
            if (mode == 1)
            {
                const uint8_t v =
                    (x < splitX)
                        ? uint8_t(40u + (x * 40u) / std::max(1u, splitX - 1u))
                        : uint8_t(80u + ((x - splitX) * 140u) / std::max(1u, w - splitX - 1u));
                rgba[i + 0u] = v;
                rgba[i + 1u] = v;
                rgba[i + 2u] = v;
            }
            else if (mode == 2)
            {
                const uint8_t v = (x < splitX) ? leftVal : rightVal;
                rgba[i + 0u] = v;
                rgba[i + 1u] = v;
                rgba[i + 2u] = v;
            }
            else if (x < splitX)
            {
                rgba[i + 0u] = leftVal;
                rgba[i + 1u] = 20u;
                rgba[i + 2u] = leftVal;
            }
            else
            {
                rgba[i + 0u] = 20u;
                rgba[i + 1u] = rightVal;
                rgba[i + 2u] = rightVal;
            }
        }
    }
    std::vector<uint8_t> png;
    EncodeEditorRgbPng(w, h, rgba, png);
    return "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{\"mimeType\":"
           "\"image/png\",\"data\":\"" +
           EncodeBase64(png.data(), png.size()) + "\"}}]}}]}";
}

bool VerifyGeminiMultimodalUpscaleMock()
{
    const std::string respJson = MakeSplitGeminiResponseJson(768u, 512u, 256u, 0, 240u, 220u);
    size_t capturedImageCount = 0u;
    bool saw32Aspect = false;
    bool sawOrthoPrompt = false;
    const EditorAiGeminiTransportFn mockTransport =
        [&](const std::string &, const std::string &, const std::string &body,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            capturedImageCount = CountSubstringOccurrences(body, "\"data\":\"");
            saw32Aspect = body.find("\"aspectRatio\":\"3:2\"") != std::string::npos;
            sawOrthoPrompt =
                body.find("do NOT wrap horizontally across the joined edge") != std::string::npos;
            resp.statusCode = 200;
            resp.body = respJson;
            return true;
        };

    EditorAiInferenceRequest req;
    req.provider = EditorAiProvider::GeminiApi;
    req.mapKind = EditorAiMapKind::Upscale;
    req.width = 64u;
    req.height = 64u;
    req.upscaleScale = 4;
    req.seamless = true;
    req.geminiApiKey = "test-secret-key";
    req.geminiModel = "gemini-nano-banana-3";
    req.diffuseRgba.assign(64u * 64u * 4u, 90u);
    req.referenceEdge = EditorAiReferenceEdge::Left;
    req.refDiffuseWidth = 64u;
    req.refDiffuseHeight = 64u;
    req.refDiffuseRgba.assign(64u * 64u * 4u, 200u);

    const EditorAiInferenceResult res = RunEditorAiGeminiInferenceWithTransport(req, mockTransport);
    const size_t center = (size_t(128u) * 256u + 128u) * 4u;
    const bool ok = res.ok && capturedImageCount == 2u && saw32Aspect && sawOrthoPrompt &&
                    res.outputWidth == 256u && res.outputHeight == 256u &&
                    res.rawColorRgba.size() == 256u * 256u * 4u &&
                    res.rawColorRgba[center + 0u] < 40u && res.rawColorRgba[center + 1u] > 190u;
    return Check(ok, "Gemini multimodal stitched Upscale mock verification failed");
}

bool VerifyStitchedPbrHeightMockCase(const EditorAiInferenceRequest &baseReq,
                                     const EditorAiGeminiTransportFn &transport,
                                     const size_t &pbrImgCount, const bool &pbrAspectOk)
{
    const EditorAiInferenceResult hRes = RunEditorAiGeminiInferenceWithTransport(baseReq, transport);
    return hRes.ok && pbrImgCount == 1u && pbrAspectOk && hRes.outputWidth == 64u &&
           hRes.outputHeight == 64u && hRes.refStripWidth == 32u && hRes.refStripHeight == 64u &&
           std::abs(hRes.refCropU0 - 0.5f) < 0.01f && hRes.rawHeight.size() == 64u * 64u &&
           hRes.refStripHeightField.size() == 32u * 64u &&
           hRes.rawHeight[size_t(32u) * 64u + 63u] - hRes.rawHeight[size_t(32u) * 64u] > 0.35f;
}

bool VerifyStitchedPbrGlossMockCase(EditorAiInferenceRequest gReq,
                                    const EditorAiGeminiTransportFn &transport,
                                    const size_t &pbrImgCount, const bool &pbrAspectOk)
{
    gReq.mapKind = EditorAiMapKind::Gloss;
    const EditorAiInferenceResult gRes = RunEditorAiGeminiInferenceWithTransport(gReq, transport);
    return gRes.ok && pbrImgCount == 1u && pbrAspectOk &&
           gRes.rawColorRgba.size() == 64u * 64u * 4u &&
           gRes.refStripColorRgba.size() == 32u * 64u * 4u && gRes.rawColorRgba[0u] >= 180u &&
           gRes.rawColorRgba[0u] <= 200u && gRes.refStripColorRgba[0u] >= 50u &&
           gRes.refStripColorRgba[0u] <= 70u;
}

bool VerifyGeminiStitchedPbrMocks()
{
    const std::string heightResp = MakeSplitGeminiResponseJson(768u, 512u, 256u, 1, 0u, 0u);
    const std::string glossResp = MakeSplitGeminiResponseJson(768u, 512u, 256u, 2, 60u, 190u);
    bool useGlossResp = false;
    size_t pbrImgCount = 0u;
    bool pbrAspectOk = false;
    const EditorAiGeminiTransportFn transport =
        [&](const std::string &, const std::string &, const std::string &body,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            pbrImgCount = CountSubstringOccurrences(body, "\"data\":\"");
            pbrAspectOk = body.find("\"aspectRatio\":\"3:2\"") != std::string::npos;
            resp.statusCode = 200;
            resp.body = useGlossResp ? glossResp : heightResp;
            return true;
        };

    EditorAiInferenceRequest hReq;
    hReq.provider = EditorAiProvider::GeminiApi;
    hReq.mapKind = EditorAiMapKind::Height;
    hReq.width = 64u;
    hReq.height = 64u;
    hReq.seamless = true;
    hReq.geminiApiKey = "test-secret-key";
    hReq.geminiModel = "gemini-nano-banana-3";
    hReq.diffuseRgba.assign(64u * 64u * 4u, 128u);
    hReq.referenceEdge = EditorAiReferenceEdge::Left;
    hReq.refDiffuseWidth = 64u;
    hReq.refDiffuseHeight = 64u;
    hReq.refDiffuseRgba.assign(64u * 64u * 4u, 160u);

    const bool hOk = VerifyStitchedPbrHeightMockCase(hReq, transport, pbrImgCount, pbrAspectOk);
    useGlossResp = true;
    const bool gOk = VerifyStitchedPbrGlossMockCase(hReq, transport, pbrImgCount, pbrAspectOk);
    return Check(hOk, "Gemini stitched PBR Height mock verification failed") &&
           Check(gOk, "Gemini stitched PBR Gloss mock verification failed");
}

void BuildRosettaCalibInputs(uint32_t kW, uint32_t kStripW, std::vector<float> &trueRef,
                             std::vector<float> &refSavedStrip, std::vector<float> &predRefStrip,
                             std::vector<float> &trueTarget, std::vector<float> &predTarget)
{
    trueRef.assign(size_t(kW) * kW, 0.0f);
    refSavedStrip.assign(size_t(kStripW) * kW, 0.0f);
    predRefStrip.assign(size_t(kStripW) * kW, 0.0f);
    trueTarget.assign(size_t(kW) * kW, 0.0f);
    predTarget.assign(size_t(kW) * kW, 0.0f);
    for (uint32_t y = 0u; y < kW; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const float tv = 0.5f + 0.25f * std::sin(float(y) * 0.15f + float(x) * 0.08f);
            trueRef[size_t(y) * kW + x] = tv;
            const float tgtTrue =
                0.5f + 0.25f * std::sin(float(y) * 0.15f + float(x + kW) * 0.08f);
            trueTarget[size_t(y) * kW + x] = tgtTrue;
            predTarget[size_t(y) * kW + x] = 0.7f * tgtTrue + 0.18f;
            if (x >= kStripW)
            {
                const size_t si = size_t(y) * kStripW + (x - kStripW);
                refSavedStrip[si] = tv;
                predRefStrip[si] = 0.7f * tv + 0.18f;
            }
        }
    }
}

bool VerifyRosettaStoneCalibCases()
{
    constexpr uint32_t kW = 64u;
    constexpr uint32_t kStripW = 32u;
    std::vector<float> trueRef;
    std::vector<float> refSavedStrip;
    std::vector<float> predRefStrip;
    std::vector<float> trueTarget;
    std::vector<float> predTarget;
    BuildRosettaCalibInputs(kW, kStripW, trueRef, refSavedStrip, predRefStrip, trueTarget,
                            predTarget);

    const EditorAiToneCalibration stitchedCalib = FitEditorScalarCalibration(
        predRefStrip, refSavedStrip, kStripW, kW, EditorAiReferenceEdge::Left);
    std::vector<float> calibrated = predTarget;
    ApplyEditorToneCalibrationToField(stitchedCalib, calibrated);
    float maxErr = 0.0f;
    float maxSeamJump = 0.0f;
    for (uint32_t y = 0u; y < kW; y++)
    {
        maxSeamJump = std::max(maxSeamJump,
                               std::abs(trueRef[size_t(y) * kW + (kW - 1u)] -
                                        calibrated[size_t(y) * kW]) -
                                   std::abs(trueRef[size_t(y) * kW + (kW - 1u)] -
                                            trueTarget[size_t(y) * kW]));
        for (uint32_t x = 0u; x < kW; x++)
        {
            const size_t i = size_t(y) * kW + x;
            maxErr = std::max(maxErr, std::abs(calibrated[i] - trueTarget[i]));
        }
    }

    std::vector<float> stylePred(size_t(kW) * kW, 0.0f);
    for (size_t i = 0u; i < stylePred.size(); i++)
    {
        stylePred[i] = 0.7f * trueRef[i] + 0.18f;
    }
    const EditorAiToneCalibration styleCalib = FitEditorScalarCalibration(
        stylePred, trueRef, 0u, 0u, EditorAiReferenceEdge::None);
    ApplyEditorToneCalibrationToField(styleCalib, stylePred);
    double sumDiff = 0.0;
    for (size_t i = 0u; i < stylePred.size(); i++)
    {
        sumDiff += double(trueRef[i]) - double(stylePred[i]);
    }
    const double meanDiff = std::abs(sumDiff) / double(stylePred.size());
    return Check(stitchedCalib.valid && maxErr < 0.02f && maxSeamJump < 0.02f,
                 "Rosetta-stone stitched scalar calibration check failed") &&
           Check(styleCalib.valid && meanDiff < 0.03,
                 "Style-only scalar distribution calibration check failed");
}

bool VerifyRosettaStoneCalibrationAndSeamNormals()
{
    if (!VerifyRosettaStoneCalibCases())
    {
        return false;
    }
    constexpr uint32_t kW = 64u;

    std::vector<float> rampHeight(size_t(kW) * kW, 0.0f);
    for (uint32_t y = 0u; y < kW; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            rampHeight[size_t(y) * kW + x] = 0.208f + float(x) * 0.008f;
        }
    }
    EditorAiNormalParams seamParams;
    seamParams.seamless = true;
    seamParams.referenceEdge = EditorAiReferenceEdge::Left;
    seamParams.refSeamBorderHeight.assign(kW, 0.200f);
    std::vector<uint8_t> normSeam;
    BuildEditorNormalMapFromHeight(rampHeight, kW, kW, nullptr, seamParams, normSeam);

    EditorAiNormalParams naiveParams;
    naiveParams.seamless = true;
    naiveParams.referenceEdge = EditorAiReferenceEdge::None;
    std::vector<uint8_t> normNaive;
    BuildEditorNormalMapFromHeight(rampHeight, kW, kW, nullptr, naiveParams, normNaive);

    const size_t px0 = (size_t(32u) * kW + 0u) * 4u;
    const size_t px1 = (size_t(32u) * kW + 1u) * 4u;
    const int seamDiffR = std::abs(int(normSeam[px0]) - int(normSeam[px1]));
    const int naiveDiffR = std::abs(int(normNaive[px0]) - int(normNaive[px1]));
    return Check(seamDiffR <= 2 && naiveDiffR > 40,
                 "Seam-aware normal gradient continuity check failed");
}

std::vector<uint8_t> MakeSolidTestRgba(uint8_t r, uint8_t g, uint8_t b, uint32_t w, uint32_t h)
{
    std::vector<uint8_t> out(size_t(w) * h * 4u, 255u);
    for (size_t i = 0u; i < size_t(w) * h; i++)
    {
        out[i * 4u + 0u] = r;
        out[i * 4u + 1u] = g;
        out[i * 4u + 2u] = b;
    }
    return out;
}

bool VerifySingleAndBridgeAspectCases()
{
    uint32_t sL = 0u;
    uint32_t sR = 0u;
    uint32_t sT = 0u;
    uint32_t sB = 0u;

    SelectGeminiGridStripSizes({ 512u, 512u, true, false, false, false, 512u, 0u, 0u, 0u }, sL,
                               sR, sT, sB);
    const bool singleOk = (sL == 256u && sR == 0u && sT == 0u && sB == 0u &&
                           SelectGeminiAspectRatio(512u + sL, 512u) == "3:2");

    SelectGeminiGridStripSizes({ 512u, 512u, true, true, false, false, 512u, 512u, 0u, 0u }, sL,
                               sR, sT, sB);
    const bool bridgeOk = (sL == 128u && sR == 128u && sT == 0u && sB == 0u &&
                           SelectGeminiAspectRatio(512u + sL + sR, 512u) == "3:2");
    return singleOk && bridgeOk;
}

bool VerifyThreeAndRingAspectCases()
{
    uint32_t sL = 0u;
    uint32_t sR = 0u;
    uint32_t sT = 0u;
    uint32_t sB = 0u;

    SelectGeminiGridStripSizes({ 512u, 512u, true, true, true, false, 512u, 512u, 512u, 0u }, sL,
                               sR, sT, sB);
    const double r3 = double(512u + sL + sR) / double(512u + sT);
    const std::string lbl3 = SelectGeminiAspectRatio(512u + sL + sR, 512u + sT);
    const double targetR3 = (lbl3 == "5:4") ? 1.25 : ((lbl3 == "4:3") ? (4.0 / 3.0) : 1.0);
    const bool threeSideOk =
        (sL >= 32u && sR == sL && sT >= 32u && std::abs(std::log(r3 / targetR3)) < 0.015);

    SelectGeminiGridStripSizes({ 512u, 512u, true, true, true, true, 512u, 512u, 512u, 512u }, sL,
                               sR, sT, sB);
    const bool ringOk = (sL == 128u && sR == 128u && sT == 128u && sB == 128u &&
                         SelectGeminiAspectRatio(512u + sL + sR, 512u + sT + sB) == "1:1");
    return threeSideOk && ringOk;
}

bool VerifyCornerThreeRingAspectCases()
{
    uint32_t sL = 0u;
    uint32_t sR = 0u;
    uint32_t sT = 0u;
    uint32_t sB = 0u;

    SelectGeminiGridStripSizes({ 512u, 512u, true, false, true, false, 512u, 0u, 512u, 0u }, sL,
                               sR, sT, sB);
    const bool lCornerOk = (sL == 128u && sT == 128u && sR == 0u && sB == 0u &&
                            SelectGeminiAspectRatio(512u + sL, 512u + sT) == "1:1");
    return lCornerOk && VerifyThreeAndRingAspectCases();
}

bool VerifyGridStripAspectSolverCases()
{
    return VerifySingleAndBridgeAspectCases() && VerifyCornerThreeRingAspectCases();
}

bool VerifyGridCornerStitchingCases()
{
    const std::vector<uint8_t> target = MakeSolidTestRgba(50u, 90u, 130u, 16u, 16u);
    std::array<EditorAiRefTextureBuffers, 9> grid{};
    grid[kEditorAiGridLeft].diffuseWidth = 16u;
    grid[kEditorAiGridLeft].diffuseHeight = 16u;
    grid[kEditorAiGridLeft].diffuseRgba = MakeSolidTestRgba(200u, 40u, 40u, 16u, 16u);
    grid[kEditorAiGridRight].diffuseWidth = 16u;
    grid[kEditorAiGridRight].diffuseHeight = 16u;
    grid[kEditorAiGridRight].diffuseRgba = MakeSolidTestRgba(40u, 200u, 40u, 16u, 16u);

    std::vector<uint8_t> stitched;
    EditorAiGridSeamLayout layout;
    const bool bridgeStitchOk =
        BuildEditorGridStitchedSeamRgba({ target, 16u, 16u, grid, 8u, 8u, 0u, 0u, true, false },
                                        stitched, layout) &&
        layout.canvasW == 32u && layout.canvasH == 16u && stitched[0u] == 200u &&
        stitched[size_t(8u) * 4u] == 50u && stitched[size_t(24u) * 4u + 1u] == 200u;

    grid[kEditorAiGridRight] = {};
    grid[kEditorAiGridTop].diffuseWidth = 16u;
    grid[kEditorAiGridTop].diffuseHeight = 16u;
    grid[kEditorAiGridTop].diffuseRgba = MakeSolidTestRgba(40u, 80u, 220u, 16u, 16u);
    std::vector<uint8_t> blendCornerRgba;
    EditorAiGridSeamLayout blendLayout;
    const bool cornerBlendOk =
        BuildEditorGridStitchedSeamRgba(
            { target, 16u, 16u, grid, 8u, 0u, 8u, 0u, true, false }, blendCornerRgba, blendLayout) &&
        blendLayout.canvasW == 24u && blendLayout.canvasH == 24u && blendCornerRgba[0u] > 40u;

    grid[kEditorAiGridTopLeft].diffuseWidth = 16u;
    grid[kEditorAiGridTopLeft].diffuseHeight = 16u;
    grid[kEditorAiGridTopLeft].diffuseRgba = MakeSolidTestRgba(220u, 210u, 30u, 16u, 16u);
    std::vector<uint8_t> explicitCornerRgba;
    EditorAiGridSeamLayout explicitLayout;
    const bool explicitCornerOk =
        BuildEditorGridStitchedSeamRgba(
            { target, 16u, 16u, grid, 8u, 0u, 8u, 0u, true, true }, explicitCornerRgba,
            explicitLayout) &&
        explicitCornerRgba[0u] == 220u && explicitCornerRgba[1u] == 210u &&
        explicitCornerRgba[(size_t(12u) * 24u + 12u) * 4u] == 128u;
    return bridgeStitchOk && cornerBlendOk && explicitCornerOk;
}

bool VerifyGridStripAspectSolverAndCornerStitching()
{
    return Check(VerifyGridStripAspectSolverCases(),
                 "Gemini multi-side 2D aspect strip solver verification failed") &&
           Check(VerifyGridCornerStitchingCases(),
                 "Multi-side grid stitching, corner patch, and bridge mask check failed");
}

std::string MakeBridgeGeminiResponseJson(int mode)
{
    constexpr uint32_t kW = 768u;
    constexpr uint32_t kH = 512u;
    std::vector<uint8_t> rgba(size_t(kW) * kH * 4u, 255u);
    for (uint32_t y = 0u; y < kH; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const size_t i = (size_t(y) * kW + x) * 4u;
            if (mode == 1)
            {
                const uint8_t v = uint8_t(30u + (x * 190u) / (kW - 1u));
                rgba[i + 0u] = v;
                rgba[i + 1u] = v;
                rgba[i + 2u] = v;
            }
            else if (mode == 2)
            {
                const uint8_t v = (x < 128u) ? 60u : ((x < 640u) ? 150u : 210u);
                rgba[i + 0u] = v;
                rgba[i + 1u] = v;
                rgba[i + 2u] = v;
            }
            else if (x < 128u)
            {
                rgba[i + 0u] = 240u;
                rgba[i + 1u] = 20u;
                rgba[i + 2u] = 20u;
            }
            else if (x < 640u)
            {
                rgba[i + 0u] = 20u;
                rgba[i + 1u] = 220u;
                rgba[i + 2u] = 40u;
            }
            else
            {
                rgba[i + 0u] = 20u;
                rgba[i + 1u] = 40u;
                rgba[i + 2u] = 240u;
            }
        }
    }
    std::vector<uint8_t> png;
    EncodeEditorRgbPng(kW, kH, rgba, png);
    return "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{\"mimeType\":"
           "\"image/png\",\"data\":\"" +
           EncodeBase64(png.data(), png.size()) + "\"}}]}}]}";
}

EditorAiRefTextureBuffers MakeNamedRefBufferTest(const char *name, uint8_t v)
{
    EditorAiRefTextureBuffers b;
    b.materialName = name;
    b.diffuseWidth = 64u;
    b.diffuseHeight = 64u;
    b.diffuseRgba.assign(64u * 64u * 4u, v);
    return b;
}

EditorAiInferenceRequest MakeMultiNeighborUpscaleTestReq()
{
    EditorAiInferenceRequest upReq;
    upReq.provider = EditorAiProvider::GeminiApi;
    upReq.mapKind = EditorAiMapKind::Upscale;
    upReq.width = 64u;
    upReq.height = 64u;
    upReq.upscaleScale = 4;
    upReq.seamless = true;
    upReq.geminiApiKey = "test-secret-key";
    upReq.geminiModel = "gemini-nano-banana-3";
    upReq.diffuseRgba.assign(64u * 64u * 4u, 90u);
    upReq.neighborGrid[kEditorAiGridLeft] = MakeNamedRefBufferTest("left_mat", 180u);
    upReq.neighborGrid[kEditorAiGridRight] = MakeNamedRefBufferTest("right_mat", 200u);
    upReq.styleRefs.push_back(MakeNamedRefBufferTest("style_a", 140u));
    upReq.styleRefs.push_back(MakeNamedRefBufferTest("style_b", 160u));
    return upReq;
}

struct MultiNeighborCaptureState
{
    size_t capturedCount = 0u;
    bool saw32Aspect = false;
    bool sawLeftAndRight = false;
    bool sawOrthoVertOnly = false;
    bool allPayloadsValidJson = true;
};

bool VerifyBridgeHeightOutputCase(const EditorAiInferenceRequest &upReq,
                                  const EditorAiGeminiTransportFn &transport,
                                  const MultiNeighborCaptureState &cap)
{
    EditorAiInferenceRequest hReq = upReq;
    hReq.mapKind = EditorAiMapKind::Height;
    const EditorAiInferenceResult hRes = RunEditorAiGeminiInferenceWithTransport(hReq, transport);
    return hRes.ok && cap.capturedCount == 1u && cap.saw32Aspect &&
           hRes.activeCardinalMask == (kEditorAiCardinalLeft | kEditorAiCardinalRight) &&
           hRes.refStrips[0].present && hRes.refStrips[1].present && !hRes.refStrips[2].present &&
           hRes.rawHeight[size_t(32u) * 64u + 63u] - hRes.rawHeight[size_t(32u) * 64u] > 0.45f;
}

bool VerifyBridgeGlossOutputCase(const EditorAiInferenceRequest &upReq,
                                 const EditorAiGeminiTransportFn &transport,
                                 const MultiNeighborCaptureState &cap)
{
    EditorAiInferenceRequest gReq = upReq;
    gReq.mapKind = EditorAiMapKind::Gloss;
    const EditorAiInferenceResult gRes = RunEditorAiGeminiInferenceWithTransport(gReq, transport);
    return gRes.ok && cap.capturedCount == 1u && gRes.refStrips[0].present &&
           gRes.refStrips[1].present && gRes.rawColorRgba[0u] >= 140u &&
           gRes.rawColorRgba[0u] <= 160u && gRes.refStrips[0].colorRgba[0u] >= 50u &&
           gRes.refStrips[0].colorRgba[0u] <= 70u && gRes.refStrips[1].colorRgba[0u] >= 200u &&
           gRes.refStrips[1].colorRgba[0u] <= 220u;
}

bool VerifyMultiNeighborBridgePbrCases(const EditorAiInferenceRequest &upReq,
                                       const EditorAiGeminiTransportFn &transport,
                                       const MultiNeighborCaptureState &cap, std::string &activeResp,
                                       const std::string &hJson, const std::string &gJson)
{
    activeResp = hJson;
    if (!VerifyBridgeHeightOutputCase(upReq, transport, cap))
    {
        return false;
    }
    activeResp = gJson;
    return VerifyBridgeGlossOutputCase(upReq, transport, cap) && cap.allPayloadsValidJson;
}

bool VerifyMultiNeighborGeminiUpscaleAndPbrMocks()
{
    const std::string upJson = MakeBridgeGeminiResponseJson(0);
    const std::string hJson = MakeBridgeGeminiResponseJson(1);
    const std::string gJson = MakeBridgeGeminiResponseJson(2);
    MultiNeighborCaptureState cap;
    std::string activeResp = upJson;

    const EditorAiGeminiTransportFn transport =
        [&](const std::string &, const std::string &, const std::string &body,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            cap.allPayloadsValidJson &= IsValidStrictJson(body);
            cap.capturedCount = CountSubstringOccurrences(body, "\"data\":\"");
            cap.saw32Aspect = body.find("\"aspectRatio\":\"3:2\"") != std::string::npos;
            cap.sawLeftAndRight = body.find("left and right") != std::string::npos;
            cap.sawOrthoVertOnly =
                body.find("do NOT wrap horizontally across the joined edge") != std::string::npos;
            resp.statusCode = 200;
            resp.body = activeResp;
            return true;
        };

    const EditorAiInferenceRequest upReq = MakeMultiNeighborUpscaleTestReq();
    const EditorAiInferenceResult upRes = RunEditorAiGeminiInferenceWithTransport(upReq, transport);
    const size_t center = (size_t(128u) * 256u + 128u) * 4u;
    const bool nbUpOk = upRes.ok && cap.capturedCount == 5u && cap.saw32Aspect &&
                        cap.sawLeftAndRight && cap.sawOrthoVertOnly && upRes.outputWidth == 256u &&
                        upRes.rawColorRgba[center + 0u] < 40u &&
                        upRes.rawColorRgba[center + 1u] > 190u;

    EditorAiInferenceRequest flashReq = upReq;
    flashReq.geminiModel = "gemini-2.5-flash-image";
    const EditorAiInferenceResult flashRes =
        RunEditorAiGeminiInferenceWithTransport(flashReq, transport);
    const bool flashCapOk = flashRes.ok && cap.capturedCount <= 3u;
    const bool bridgeOk =
        VerifyMultiNeighborBridgePbrCases(upReq, transport, cap, activeResp, hJson, gJson);

    return Check(nbUpOk && flashCapOk && cap.allPayloadsValidJson,
                 "Multi-neighbor + styleRefs Gemini Upscale & Flash limit check failed") &&
           Check(bridgeOk, "Multi-strip 4+6 Gemini PBR Height & Gloss verification failed");
}

bool VerifyMultiStripHeightCalibrationCase()
{
    constexpr uint32_t kW = 64u;
    constexpr uint32_t kStripW = 16u;
    std::vector<float> trueL(size_t(kStripW) * kW);
    std::vector<float> predL(size_t(kStripW) * kW);
    std::vector<float> trueR(size_t(kStripW) * kW);
    std::vector<float> predR(size_t(kStripW) * kW);
    std::vector<float> trueTarget(size_t(kW) * kW);
    std::vector<float> predTarget(size_t(kW) * kW);

    for (uint32_t y = 0u; y < kW; y++)
    {
        for (uint32_t x = 0u; x < kStripW; x++)
        {
            const float vl = 0.5f + 0.25f * std::sin(float(y) * 0.14f + float(x) * 0.12f);
            trueL[size_t(y) * kStripW + x] = vl;
            predL[size_t(y) * kStripW + x] = 0.7f * vl + 0.18f;
            const float vr = 0.5f + 0.25f * std::cos(float(y) * 0.11f + float(x) * 0.10f);
            trueR[size_t(y) * kStripW + x] = vr;
            predR[size_t(y) * kStripW + x] = 0.7f * vr + 0.18f;
        }
        for (uint32_t x = 0u; x < kW; x++)
        {
            const float vt = 0.5f + 0.25f * std::sin(float(y) * 0.13f + float(x + kStripW) * 0.09f);
            trueTarget[size_t(y) * kW + x] = vt;
            predTarget[size_t(y) * kW + x] = 0.7f * vt + 0.18f;
        }
    }

    const std::vector<EditorAiCalibrationSamplePair> pairs = {
        { &predL, &trueL, kStripW, kW, EditorAiReferenceEdge::Left },
        { &predR, &trueR, kStripW, kW, EditorAiReferenceEdge::Right },
    };
    const EditorAiToneCalibration multiCalib = FitEditorMultiStripCalibration(pairs);
    ApplyEditorToneCalibrationToField(multiCalib, predTarget);
    float maxCalibErr = 0.0f;
    for (size_t i = 0u; i < predTarget.size(); i++)
    {
        maxCalibErr = std::max(maxCalibErr, std::abs(predTarget[i] - trueTarget[i]));
    }
    return multiCalib.valid && maxCalibErr < 0.02f;
}

bool VerifyFourCornerSeamNormalCase()
{
    constexpr uint32_t kW = 64u;
    std::vector<float> ramp2d(size_t(kW) * kW);
    for (uint32_t y = 0u; y < kW; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            ramp2d[size_t(y) * kW + x] = 0.205f + 0.005f * float(x + 1u) + 0.005f * float(y + 1u);
        }
    }
    EditorAiNormalParams seamParams;
    seamParams.seamless = true;
    seamParams.seamBorders.hasLeft = true;
    seamParams.seamBorders.hasTop = true;
    seamParams.seamBorders.hasCornerTL = true;
    seamParams.seamBorders.cornerTL = 0.205f;
    seamParams.seamBorders.left.resize(kW);
    seamParams.seamBorders.top.resize(kW);
    for (uint32_t i = 0u; i < kW; i++)
    {
        seamParams.seamBorders.left[i] = 0.205f + 0.005f * float(i + 1u);
        seamParams.seamBorders.top[i] = 0.205f + 0.005f * float(i + 1u);
    }
    std::vector<uint8_t> normSeam;
    BuildEditorNormalMapFromHeight(ramp2d, kW, kW, nullptr, seamParams, normSeam);

    EditorAiNormalParams naiveParams;
    naiveParams.seamless = true;
    std::vector<uint8_t> normNaive;
    BuildEditorNormalMapFromHeight(ramp2d, kW, kW, nullptr, naiveParams, normNaive);

    const size_t p00 = 0u;
    const size_t p11 = (size_t(1u) * kW + 1u) * 4u;
    const int cornerDiff =
        std::max(std::abs(int(normSeam[p00]) - int(normSeam[p11])),
                 std::abs(int(normSeam[p00 + 1u]) - int(normSeam[p11 + 1u])));
    const int naiveCornerDiff = std::abs(int(normNaive[p00]) - int(normNaive[p11]));
    return cornerDiff <= 2 && naiveCornerDiff > 40;
}

bool VerifyMultiStripCalibrationAndFourCornerNormals()
{
    std::vector<uint8_t> centerRgba(64u * 64u * 4u, 255u);
    for (size_t i = 0u; i < 64u * 64u; i++)
    {
        centerRgba[i * 4u + 0u] = 33u;
        centerRgba[i * 4u + 1u] = 177u;
        centerRgba[i * 4u + 2u] = 99u;
    }
    std::array<EditorAiRefTextureBuffers, 9> prevGrid{};
    prevGrid[kEditorAiGridLeft].diffuseWidth = 64u;
    prevGrid[kEditorAiGridLeft].diffuseHeight = 64u;
    prevGrid[kEditorAiGridLeft].diffuseRgba.assign(64u * 64u * 4u, 111u);
    prevGrid[kEditorAiGridRight] = prevGrid[kEditorAiGridLeft];
    std::vector<uint8_t> prevRgba;
    uint32_t prevW = 0u;
    uint32_t prevH = 0u;
    const bool prevOk =
        BuildEditor3x3SeamPreviewRgba(
            { centerRgba, 64u, 64u, prevGrid, EditorAiMapKind::Upscale }, prevRgba, prevW, prevH) &&
        prevW > 64u && prevH == 64u;
    const uint32_t sL = (prevW - 64u) / 2u;
    const bool centerPreserved =
        prevOk && prevRgba[(size_t(10u) * prevW + sL + 10u) * 4u + 1u] == 177u &&
        centerRgba[0u] == 33u;

    return Check(VerifyMultiStripHeightCalibrationCase(),
                 "Multi-strip Rosetta-stone calibration verification failed") &&
           Check(VerifyFourCornerSeamNormalCase(),
                 "Four-border + four-corner Scharr normal continuity check failed") &&
           Check(centerPreserved, "Live 3x3 seam preview compositor check failed");
}

bool VerifyGeminiTargetAspectDimensions()
{
    struct DimExpectation
    {
        uint32_t srcW = 0u;
        uint32_t srcH = 0u;
        const char *sizeTag = "1K";
        uint32_t expW = 0u;
        uint32_t expH = 0u;
    };
    static constexpr DimExpectation kCases[] = {
        { 64u, 64u, "1K", 1024u, 1024u },
        { 128u, 64u, "1K", 1024u, 512u },
        { 64u, 128u, "2K", 1024u, 2048u },
        { 0u, 0u, "2K", 2048u, 2048u },
    };
    for (const DimExpectation &c : kCases)
    {
        uint32_t w = 0u;
        uint32_t h = 0u;
        ComputeEditorAiGeminiTargetDimensions(c.srcW, c.srcH, c.sizeTag, w, h);
        if (w != c.expW || h != c.expH)
        {
            return Check(false, "ComputeEditorAiGeminiTargetDimensions aspect/size check failed");
        }
    }
    return true;
}

bool VerifyGeminiNoRefPrompts()
{
    EditorAiInferenceRequest req;
    req.provider = EditorAiProvider::GeminiApi;
    req.mapKind = EditorAiMapKind::Upscale;
    req.useReference = false;
    req.textureStyle = EditorAiTextureStyle::Realism;
    req.userPrompt = "worn industrial floor";
    const std::string purePrompt = BuildGeminiPbrPrompt(req);
    const bool pureOk =
        purePrompt.find("from scratch") != std::string::npos &&
        purePrompt.find("1:1 orthographic layout alignment") == std::string::npos &&
        purePrompt.find("Upscale") == std::string::npos;

    EditorAiInferenceRequest pixelReq = req;
    pixelReq.textureStyle = EditorAiTextureStyle::PixelArt;
    const std::string pixelPrompt = BuildGeminiPbrPrompt(pixelReq);
    const bool pixelOk =
        pixelPrompt.find("pixel-art") != std::string::npos &&
        pixelPrompt.find("from scratch") != std::string::npos &&
        pixelPrompt.find("1:1 orthographic pixel alignment") == std::string::npos;

    EditorAiInferenceRequest style1Req = req;
    style1Req.styleRefs.push_back(MakeNamedRefBufferTest("style_a", 120u));
    const std::string s1Prompt = BuildGeminiPbrPrompt(style1Req);
    const bool s1Ok = s1Prompt.find("Image 1 is a finished reference tile.") != std::string::npos &&
                      s1Prompt.find("Image 2") == std::string::npos;

    EditorAiInferenceRequest style2Req = style1Req;
    style2Req.styleRefs.push_back(MakeNamedRefBufferTest("style_b", 150u));
    const std::string s2Prompt = BuildGeminiPbrPrompt(style2Req);
    const bool s2Ok =
        s2Prompt.find("Images 1..2 are finished style reference tiles.") != std::string::npos;

    EditorAiInferenceRequest nbReq = req;
    nbReq.neighborGrid[kEditorAiGridLeft] = MakeNamedRefBufferTest("left_mat", 180u);
    const std::string nbPrompt = BuildGeminiPbrPrompt(nbReq);
    const bool nbOk =
        nbPrompt.find("neutral gray center gap") != std::string::npos &&
        nbPrompt.find("synthesize a seamless new center panel") != std::string::npos;

    return Check(pureOk && pixelOk && s1Ok && s2Ok && nbOk,
                 "Gemini Upscale or Generate useReference=false prompt check failed");
}

bool VerifyGeminiTargetDimensionsAndPrompts()
{
    return VerifyGeminiTargetAspectDimensions() && VerifyGeminiNoRefPrompts();
}

struct NoRefGeminiCapture
{
    size_t imageCount = 0u;
    bool validJson = true;
    bool hasAspect169 = false;
    bool hasAspect11 = false;
    bool hasSize1K = false;
    bool hasSize2K = false;
};

EditorAiGeminiTransportFn MakeNoRefGeminiMockTransport(const std::string &respJson,
                                                       NoRefGeminiCapture &cap)
{
    return [&respJson, &cap](const std::string &, const std::string &, const std::string &body,
                             const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
        cap.validJson &= IsValidStrictJson(body);
        cap.imageCount = CountSubstringOccurrences(body, "\"data\":\"");
        cap.hasAspect169 = body.find("\"aspectRatio\":\"16:9\"") != std::string::npos;
        cap.hasAspect11 = body.find("\"aspectRatio\":\"1:1\"") != std::string::npos;
        cap.hasSize1K = body.find("\"imageSize\":\"1K\"") != std::string::npos;
        cap.hasSize2K = body.find("\"imageSize\":\"2K\"") != std::string::npos;
        resp.statusCode = 200;
        resp.body = respJson;
        return true;
    };
}

bool VerifyGeminiNoRefGuardrails(const EditorAiGeminiTransportFn &transport)
{
    const bool capOk = !EditorAiProviderSupportsGenerationWithoutReference(EditorAiProvider::LocalGguf) &&
                       EditorAiProviderSupportsGenerationWithoutReference(EditorAiProvider::GeminiApi);

    EditorAiInferenceRequest cloudHeightReq;
    cloudHeightReq.provider = EditorAiProvider::GeminiApi;
    cloudHeightReq.mapKind = EditorAiMapKind::Height;
    cloudHeightReq.useReference = false;
    cloudHeightReq.width = 64u;
    cloudHeightReq.height = 64u;
    cloudHeightReq.geminiApiKey = "test-secret-key";
    cloudHeightReq.geminiModel = "gemini-nano-banana-3";
    const EditorAiInferenceResult cloudHeightRes =
        RunEditorAiGeminiInferenceWithTransport(cloudHeightReq, transport);

    EditorAiInferenceRequest cloudGlossReq = cloudHeightReq;
    cloudGlossReq.mapKind = EditorAiMapKind::Gloss;
    const EditorAiInferenceResult cloudGlossRes =
        RunEditorAiGeminiInferenceWithTransport(cloudGlossReq, transport);

    EditorAiInferenceRequest localUpReq = cloudHeightReq;
    localUpReq.provider = EditorAiProvider::LocalGguf;
    localUpReq.mapKind = EditorAiMapKind::Upscale;
    const EditorAiInferenceResult localUpRes = RunEditorAiTextureInference(localUpReq);

    EditorAiInferenceRequest localHeightReq = localUpReq;
    localHeightReq.mapKind = EditorAiMapKind::Height;
    const EditorAiInferenceResult localHeightRes = RunEditorAiTextureInference(localHeightReq);

    return Check(capOk && !cloudHeightRes.ok && !cloudGlossRes.ok && !localUpRes.ok &&
                     !localHeightRes.ok,
                 "useReference=false guardrails for PBR Fusion / Local GGUF failed");
}

EditorAiInferenceRequest MakeBaseNoRefUpscaleReq(uint32_t w, uint32_t h, const char *sizeTag)
{
    EditorAiInferenceRequest req;
    req.provider = EditorAiProvider::GeminiApi;
    req.mapKind = EditorAiMapKind::Upscale;
    req.useReference = false;
    req.width = w;
    req.height = h;
    req.geminiApiKey = "test-secret-key";
    req.geminiModel = "gemini-nano-banana-3";
    req.geminiImageSize = sizeTag;
    req.userPrompt = "rusted bolted steel floor";
    return req;
}

bool VerifyGeminiNoRefPureCases(const EditorAiGeminiTransportFn &transport, NoRefGeminiCapture &cap)
{
    struct PureCase
    {
        uint32_t srcW = 0u;
        uint32_t srcH = 0u;
        const char *sizeTag = "1K";
        uint32_t expW = 0u;
        uint32_t expH = 0u;
        bool exp169 = false;
    };
    static constexpr PureCase kCases[] = {
        { 128u, 64u, "1K", 1024u, 512u, true },
        { 64u, 64u, "2K", 2048u, 2048u, false },
    };
    for (const PureCase &c : kCases)
    {
        const EditorAiInferenceRequest req = MakeBaseNoRefUpscaleReq(c.srcW, c.srcH, c.sizeTag);
        const EditorAiInferenceResult res = RunEditorAiGeminiInferenceWithTransport(req, transport);
        const bool aspectOk = c.exp169 ? cap.hasAspect169 : cap.hasAspect11;
        const bool sizeOk = (std::string(c.sizeTag) == "2K") ? cap.hasSize2K : cap.hasSize1K;
        if (!res.ok || !cap.validJson || cap.imageCount != 0u || !aspectOk || !sizeOk ||
            res.outputWidth != c.expW || res.outputHeight != c.expH)
        {
            return Check(false, "Gemini pure useReference=false 1K/2K inference check failed");
        }
    }
    return true;
}

bool VerifyGeminiNoRefWithRefsCases(const EditorAiGeminiTransportFn &transport,
                                    NoRefGeminiCapture &cap)
{
    EditorAiInferenceRequest styleReq = MakeBaseNoRefUpscaleReq(64u, 64u, "1K");
    styleReq.styleRefs.push_back(MakeNamedRefBufferTest("style_a", 120u));
    styleReq.styleRefs.push_back(MakeNamedRefBufferTest("style_b", 150u));
    const EditorAiInferenceResult styleRes =
        RunEditorAiGeminiInferenceWithTransport(styleReq, transport);
    const bool styleOk = styleRes.ok && cap.imageCount == 2u && styleRes.outputWidth == 1024u &&
                         styleRes.outputHeight == 1024u;

    EditorAiInferenceRequest nbReq = MakeBaseNoRefUpscaleReq(64u, 64u, "1K");
    nbReq.neighborGrid[kEditorAiGridLeft] = MakeNamedRefBufferTest("left_mat", 180u);
    nbReq.neighborGrid[kEditorAiGridRight] = MakeNamedRefBufferTest("right_mat", 200u);
    const EditorAiInferenceResult nbRes = RunEditorAiGeminiInferenceWithTransport(nbReq, transport);
    const bool nbOk = nbRes.ok && cap.imageCount == 3u && nbRes.outputWidth == 1024u &&
                      nbRes.outputHeight == 1024u;

    const std::vector<uint8_t> emptyOrig;
    const EditorAiUpscaleInput adjIn{
        emptyOrig, 0u, 0u, nbRes.rawColorRgba, nbRes.outputWidth, nbRes.outputHeight,
    };
    const EditorAiUpscaleParams adjParams{ 4, 1.0f, 0.25f, true };
    std::vector<uint8_t> adjOut;
    uint32_t adjW = 0u;
    uint32_t adjH = 0u;
    ApplyEditorUpscaleAdjustments(adjIn, adjParams, adjOut, adjW, adjH);
    const bool adjOk = (adjW == 1024u && adjH == 1024u &&
                        adjOut.size() == size_t(1024u) * 1024u * 4u);
    return Check(styleOk && nbOk && adjOk,
                 "Gemini Upscale or Generate useReference=false ref/adjustments check failed");
}

bool VerifyGeminiNoRefInferenceAndGuardrails()
{
    const std::string respJson = MakeSyntheticGeminiImageJson(128u, 128u, false);
    NoRefGeminiCapture cap;
    const EditorAiGeminiTransportFn transport = MakeNoRefGeminiMockTransport(respJson, cap);
    return VerifyGeminiNoRefPureCases(transport, cap) &&
           VerifyGeminiNoRefWithRefsCases(transport, cap) &&
           VerifyGeminiNoRefGuardrails(transport);
}

bool VerifyPromptPresetsSplit()
{
    const std::vector<EditorAiPromptPreset> &presets = GetEditorAiPromptPresets();
    if (presets.size() < 5u || presets[0].id != std::string("auto"))
    {
        return false;
    }
    if (presets[0].prompt[0] != '\0' || presets[0].heightPrompt[0] != '\0' ||
        presets[0].normalPrompt[0] != '\0' || presets[0].glossPrompt[0] != '\0')
    {
        return false;
    }
    for (size_t i = 1u; i < presets.size(); i++)
    {
        if (presets[i].prompt[0] == '\0' || presets[i].heightPrompt[0] == '\0' ||
            presets[i].normalPrompt[0] == '\0' || presets[i].glossPrompt[0] == '\0')
        {
            return false;
        }
    }
    return true;
}

bool VerifyHeightMapPrompt(const std::string &hPrompt)
{
    return hPrompt.find("monochrome PBR displacement height map") != std::string::npos &&
           hPrompt.find("User material instructions: painted bunker wall") != std::string::npos &&
           hPrompt.find("Height map instructions: rivets raised") != std::string::npos;
}

bool VerifyNormalMapPrompt(const std::string &nPrompt)
{
    const bool hasNormalSpec = nPrompt.find("tangent-space RGB PBR normal map") != std::string::npos &&
                               nPrompt.find("DirectX +Y down") != std::string::npos &&
                               nPrompt.find("(128, 128, 255)") != std::string::npos &&
                               nPrompt.find("tangent-space RGB normal map") != std::string::npos;
    const bool noMono = nPrompt.find("monochrome map") == std::string::npos &&
                        nPrompt.find("monochrome PBR displacement height map") == std::string::npos;
    const bool hasUser =
        nPrompt.find("User material instructions: painted bunker wall") != std::string::npos &&
        nPrompt.find("Normal map instructions: sharp 45-degree bevels") != std::string::npos;
    return hasNormalSpec && noMono && hasUser;
}

bool VerifyGlossMapPrompt(const std::string &gPrompt)
{
    return gPrompt.find("User material instructions: painted bunker wall") != std::string::npos &&
           gPrompt.find("Gloss map instructions: matte olive paint") != std::string::npos;
}

bool VerifyGeminiSeparateMapPromptsAndPresets()
{
    EditorAiInferenceRequest hReq;
    hReq.mapKind = EditorAiMapKind::Height;
    hReq.userPrompt = "painted bunker wall with steel panels";
    hReq.mapPrompt = "rivets raised, seams deep";
    const std::string hPrompt = BuildGeminiPbrPrompt(hReq);

    EditorAiInferenceRequest nReq = hReq;
    nReq.mapKind = EditorAiMapKind::Normals;
    nReq.mapPrompt = "sharp 45-degree bevels, neutral flat interiors";
    nReq.neighborGrid[kEditorAiGridLeft].diffuseWidth = 64u;
    nReq.neighborGrid[kEditorAiGridLeft].diffuseHeight = 64u;
    nReq.neighborGrid[kEditorAiGridLeft].diffuseRgba.assign(64u * 64u * 4u, 128u);
    const std::string nPrompt = BuildGeminiPbrPrompt(nReq);

    EditorAiInferenceRequest gReq = hReq;
    gReq.mapKind = EditorAiMapKind::Gloss;
    gReq.mapPrompt = "matte olive paint, shiny bare edges";
    const std::string gPrompt = BuildGeminiPbrPrompt(gReq);

    const bool presetsOk = VerifyPromptPresetsSplit();
    const bool promptsOk =
        VerifyHeightMapPrompt(hPrompt) && VerifyNormalMapPrompt(nPrompt) &&
        VerifyGlossMapPrompt(gPrompt);
    return Check(presetsOk && promptsOk, "Separate map prompts and split presets check failed");
}

std::string MakeSyntheticRgbNormalJson(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> rgba(size_t(w) * size_t(h) * 4u, 255u);
    for (uint32_t y = 0u; y < h; y++)
    {
        for (uint32_t x = 0u; x < w; x++)
        {
            uint8_t r = 128u;
            uint8_t g = 128u;
            uint8_t b = 255u;
            if (x >= w / 8u && x < (w * 3u) / 8u && y >= h / 4u && y < (h * 3u) / 4u)
            {
                r = 220u;
                g = 128u;
                b = 180u;
            }
            else if (x >= (w * 5u) / 8u && x < (w * 7u) / 8u && y >= h / 4u && y < (h * 3u) / 4u)
            {
                r = 128u;
                g = 220u;
                b = 180u;
            }
            const size_t i = (size_t(y) * w + x) * 4u;
            rgba[i + 0u] = r;
            rgba[i + 1u] = g;
            rgba[i + 2u] = b;
        }
    }
    std::vector<uint8_t> png;
    EncodeEditorRgbPng(w, h, rgba, png);
    return "{\"candidates\":[{\"content\":{\"parts\":[{\"inlineData\":{\"mimeType\":"
           "\"image/png\",\"data\":\"" +
           EncodeBase64(png.data(), png.size()) + "\"}}]}}]}";
}

std::vector<uint8_t> MakeSyntheticDirectNormalBuffer(uint32_t w, uint32_t h)
{
    std::vector<uint8_t> baseNorm(size_t(w) * h * 4u, 255u);
    for (uint32_t y = 0u; y < h; y++)
    {
        for (uint32_t x = 0u; x < w; x++)
        {
            const size_t i = (size_t(y) * w + x) * 4u;
            const bool left = (x < 16u);
            baseNorm[i + 0u] = left ? 190u : 128u;
            baseNorm[i + 1u] = left ? 168u : 128u;
            baseNorm[i + 2u] = left ? 210u : 255u;
        }
    }
    return baseNorm;
}

bool VerifyDirectNormalIdAndInvertCases(const std::vector<uint8_t> &baseNorm, uint32_t kW,
                                        uint32_t kH)
{
    const size_t slopedIdx = (size_t(16) * kW + 8u) * 4u;
    const size_t flatIdx = (size_t(16) * kW + 24u) * 4u;
    std::vector<uint8_t> outId;
    EditorAiPbrNormalParams p;
    ApplyEditorNormalPostProcessAxes({ baseNorm, kW, kH, nullptr, true, true, p }, outId);
    const bool idOk = outId.size() == baseNorm.size() && outId[flatIdx + 0u] == 128u &&
                      outId[flatIdx + 1u] == 128u && outId[flatIdx + 2u] == 255u;
    const bool slopeIdOk = outId[slopedIdx + 0u] > 165u && outId[slopedIdx + 1u] > 145u;

    std::vector<uint8_t> outInv;
    p.invert = true;
    ApplyEditorNormalPostProcessAxes({ baseNorm, kW, kH, nullptr, true, true, p }, outInv);
    const bool invOk = outInv[slopedIdx + 0u] < 100u && outInv[slopedIdx + 1u] < 115u;

    std::vector<uint8_t> outInvY;
    p.invert = false;
    p.invertY = true;
    ApplyEditorNormalPostProcessAxes({ baseNorm, kW, kH, nullptr, true, true, p }, outInvY);
    const bool invYOk = outInvY[slopedIdx + 0u] > 165u && outInvY[slopedIdx + 1u] < 115u;

    return Check(idOk && slopeIdOk, "Direct normal post-process identity failed") &&
           Check(invOk, "Direct normal post-process invert failed") &&
           Check(invYOk, "Direct normal post-process invertY failed");
}

bool VerifyDirectNormalStrengthAndSmoothCases(const std::vector<uint8_t> &baseNorm, uint32_t kW,
                                              uint32_t kH)
{
    const size_t slopedIdx = (size_t(16) * kW + 8u) * 4u;
    const size_t flatIdx = (size_t(16) * kW + 24u) * 4u;
    std::vector<uint8_t> outWeak;
    std::vector<uint8_t> outStrong;
    EditorAiPbrNormalParams p;
    p.strength = 0.5f;
    ApplyEditorNormalPostProcessAxes({ baseNorm, kW, kH, nullptr, true, true, p }, outWeak);
    p.strength = 2.0f;
    ApplyEditorNormalPostProcessAxes({ baseNorm, kW, kH, nullptr, true, true, p }, outStrong);
    const bool strOk = outStrong[slopedIdx + 0u] > outWeak[slopedIdx + 0u] &&
                       outStrong[flatIdx + 0u] == 128u && outStrong[flatIdx + 2u] == 255u;

    std::vector<uint8_t> noisyNorm(size_t(kW) * kH * 4u, 255u);
    for (uint32_t y = 0u; y < kH; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const size_t i = (size_t(y) * kW + x) * 4u;
            noisyNorm[i + 0u] = (((x + y) & 1u) != 0u) ? 142u : 114u;
            noisyNorm[i + 1u] = 128u;
            noisyNorm[i + 2u] = 250u;
        }
    }
    std::vector<uint8_t> outSmoothed;
    p = EditorAiPbrNormalParams{};
    p.directSmooth = 0.5f;
    ApplyEditorNormalPostProcessAxes({ noisyNorm, kW, kH, nullptr, true, true, p }, outSmoothed);
    const int deltaBefore = std::abs(int(noisyNorm[flatIdx + 0u]) - int(noisyNorm[flatIdx + 4u]));
    const int deltaAfter =
        std::abs(int(outSmoothed[flatIdx + 0u]) - int(outSmoothed[flatIdx + 4u]));
    return Check(strOk, "Direct normal post-process strength failed") &&
           Check(deltaAfter < deltaBefore, "Direct normal post-process smooth failed");
}

bool VerifyDirectNormalMicroDetailCase(uint32_t kW, uint32_t kH)
{
    std::vector<uint8_t> flatAll(size_t(kW) * kH * 4u, 255u);
    std::vector<uint8_t> diffuse(size_t(kW) * kH * 4u, 255u);
    for (uint32_t y = 0u; y < kH; y++)
    {
        for (uint32_t x = 0u; x < kW; x++)
        {
            const size_t i = (size_t(y) * kW + x) * 4u;
            flatAll[i + 0u] = 128u;
            flatAll[i + 1u] = 128u;
            flatAll[i + 2u] = 255u;
            const uint8_t d = (x < 16u) ? 230u : 25u;
            diffuse[i + 0u] = d;
            diffuse[i + 1u] = d;
            diffuse[i + 2u] = d;
        }
    }
    std::vector<uint8_t> outMicro;
    EditorAiPbrNormalParams p;
    p.directMicroDetail = 0.35f;
    ApplyEditorNormalPostProcessAxes({ flatAll, kW, kH, &diffuse, true, true, p }, outMicro);
    const size_t edgeIdx = (size_t(16) * kW + 15u) * 4u;
    return Check(outMicro[edgeIdx + 0u] != 128u, "Direct normal post-process micro-detail failed");
}

bool VerifyDirectNormalPostProcessCases()
{
    constexpr uint32_t kW = 32u;
    constexpr uint32_t kH = 32u;
    const std::vector<uint8_t> baseNorm = MakeSyntheticDirectNormalBuffer(kW, kH);
    return VerifyDirectNormalIdAndInvertCases(baseNorm, kW, kH) &&
           VerifyDirectNormalStrengthAndSmoothCases(baseNorm, kW, kH) &&
           VerifyDirectNormalMicroDetailCase(kW, kH);
}

bool VerifyDirectNormalResultGeometry(const EditorAiInferenceResult &res)
{
    if (!res.ok || res.mapKind != EditorAiMapKind::Normals || !res.rawHeight.empty())
    {
        return false;
    }
    if (res.rawColorRgba.size() != 64u * 64u * 4u)
    {
        return false;
    }
    const size_t rightIdx = (size_t(32) * 64u + 16u) * 4u;
    const size_t downIdx = (size_t(32) * 64u + 48u) * 4u;
    const size_t flatIdx = (size_t(4) * 64u + 4u) * 4u;
    const bool rightOk = res.rawColorRgba[rightIdx + 0u] > 170u;
    const bool downOk = res.rawColorRgba[downIdx + 1u] > 170u;
    const bool flatOk = std::abs(int(res.rawColorRgba[flatIdx + 0u]) - 128) <= 2 &&
                        std::abs(int(res.rawColorRgba[flatIdx + 1u]) - 128) <= 2 &&
                        res.rawColorRgba[flatIdx + 2u] >= 253u;
    if (!rightOk || !downOk || !flatOk)
    {
        return false;
    }
    for (size_t i = 0u; i < 64u * 64u; i++)
    {
        const uint8_t *p = res.rawColorRgba.data() + i * 4u;
        const float nx = (float(p[0]) - 128.0f) / 127.0f;
        const float ny = (float(p[1]) - 128.0f) / 127.0f;
        const float nz = (float(p[2]) - 128.0f) / 127.0f;
        const float len = std::sqrt(nx * nx + ny * ny + nz * nz);
        if (p[2] <= 128u || p[3] != 255u || std::abs(len - 1.0f) >= 0.04f)
        {
            return false;
        }
    }
    return true;
}

bool VerifyDirectNormalStitchedGridCase(const EditorAiInferenceRequest &req,
                                        const EditorAiGeminiTransportFn &transport)
{
    EditorAiInferenceRequest gridReq = req;
    gridReq.neighborGrid[kEditorAiGridLeft].diffuseWidth = 64u;
    gridReq.neighborGrid[kEditorAiGridLeft].diffuseHeight = 64u;
    gridReq.neighborGrid[kEditorAiGridLeft].diffuseRgba.assign(64u * 64u * 4u, 110u);
    const EditorAiInferenceResult gridRes =
        RunEditorAiGeminiInferenceWithTransport(gridReq, transport);
    return gridRes.ok && gridRes.mapKind == EditorAiMapKind::Normals && gridRes.rawHeight.empty() &&
           gridRes.rawColorRgba.size() == 64u * 64u * 4u && gridRes.refStrips[0].present &&
           gridRes.refStrips[0].normalRgba.size() ==
               size_t(gridRes.refStrips[0].width) * size_t(gridRes.refStrips[0].height) * 4u;
}

bool VerifyGeminiDirectNormalInferenceAndPostProcess()
{
    const std::string normalResp = MakeSyntheticRgbNormalJson(512u, 512u);
    const EditorAiGeminiTransportFn mockTransport =
        [&](const std::string &, const std::string &, const std::string &,
            const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
            resp.statusCode = 200;
            resp.body = normalResp;
            return true;
        };

    EditorAiInferenceRequest req;
    req.provider = EditorAiProvider::GeminiApi;
    req.mapKind = EditorAiMapKind::Normals;
    req.width = 64u;
    req.height = 64u;
    req.seamless = true;
    req.geminiApiKey = "test-secret-key";
    req.geminiModel = "gemini-nano-banana-3";
    req.diffuseRgba.assign(64u * 64u * 4u, 96u);

    const EditorAiInferenceResult res = RunEditorAiGeminiInferenceWithTransport(req, mockTransport);
    EditorAiInferenceRequest noRefNormReq = req;
    noRefNormReq.useReference = false;
    const EditorAiInferenceResult noRefRes =
        RunEditorAiGeminiInferenceWithTransport(noRefNormReq, mockTransport);

    return Check(VerifyDirectNormalResultGeometry(res),
                 "Gemini direct RGB Normal geometry/unit-length check failed") &&
           Check(VerifyDirectNormalStitchedGridCase(req, mockTransport),
                 "Gemini direct RGB Normal Seam Grid strip check failed") &&
           Check(!noRefRes.ok, "Gemini Normals useReference=false guardrail failed") &&
           VerifyDirectNormalPostProcessCases();
}

struct MockBatchTransportState
{
    std::vector<std::string> bodies;
    int failOnCall = -1;
    int cancelAfterCall = -1;
    std::atomic<bool> cancelFlag{ false };
    std::string heightJson;
    std::string normalJson;
};

EditorAiGeminiTransportFn MakeMockBatchTransport(MockBatchTransportState &st)
{
    return [&st](const std::string &, const std::string &, const std::string &body,
                 const std::atomic<bool> *, EditorAiGeminiHttpResponse &resp) {
        const int idx = int(st.bodies.size());
        st.bodies.push_back(body);
        if (idx == st.cancelAfterCall)
        {
            st.cancelFlag.store(true, std::memory_order_relaxed);
        }
        if (idx == st.failOnCall)
        {
            resp.statusCode = 500;
            resp.body = "{\"error\":{\"message\":\"Simulated server error\"}}";
            return true;
        }
        resp.statusCode = 200;
        resp.body = (idx == 1) ? st.normalJson : st.heightJson;
        return true;
    };
}

std::vector<EditorAiInferenceRequest> MakeMockPbrBatch3()
{
    EditorAiInferenceRequest baseReq;
    baseReq.provider = EditorAiProvider::GeminiApi;
    baseReq.width = 64u;
    baseReq.height = 64u;
    baseReq.geminiApiKey = "test-secret-key";
    baseReq.geminiModel = "gemini-nano-banana-3";
    baseReq.userPrompt = "SHARED_METAL_DESC";
    baseReq.diffuseRgba.assign(64u * 64u * 4u, 96u);

    std::vector<EditorAiInferenceRequest> batch3(3u, baseReq);
    batch3[0].mapKind = EditorAiMapKind::Height;
    batch3[0].mapPrompt = "HEIGHT_ONLY_TAG";
    batch3[1].mapKind = EditorAiMapKind::Normals;
    batch3[1].mapPrompt = "NORMALS_ONLY_TAG";
    batch3[2].mapKind = EditorAiMapKind::Gloss;
    batch3[2].mapPrompt = "GLOSS_ONLY_TAG";
    return batch3;
}

bool VerifyBatchProgressAndTags(const std::vector<int32_t> &pcts,
                                const std::vector<std::string> &stages)
{
    if (pcts.empty() || pcts.back() != 100)
    {
        return false;
    }
    for (size_t i = 1u; i < pcts.size(); i++)
    {
        if (pcts[i] < pcts[i - 1u])
        {
            return false;
        }
    }
    for (const std::string &s : stages)
    {
        if (s.find("Normals (2/3)") != std::string::npos)
        {
            return true;
        }
    }
    return false;
}

bool VerifyPromptIsolationBody(const std::string &body, const char *ownTag, const char *otherTag)
{
    return body.find("SHARED_METAL_DESC") != std::string::npos &&
           body.find(ownTag) != std::string::npos && body.find(otherTag) == std::string::npos;
}

bool VerifyBatchPromptIsolation(const std::vector<std::string> &bodies,
                                const EditorAiBatchResult &res3)
{
    if (bodies.size() != 3u || res3.items.size() != 3u || res3.cancelled ||
        !res3.errorMessage.empty())
    {
        return false;
    }
    if (res3.items[0].mapKind != EditorAiMapKind::Height ||
        res3.items[1].mapKind != EditorAiMapKind::Normals ||
        res3.items[2].mapKind != EditorAiMapKind::Gloss)
    {
        return false;
    }
    const bool hOk = VerifyPromptIsolationBody(bodies[0], "HEIGHT_ONLY_TAG", "NORMALS_ONLY_TAG");
    const bool nOk = VerifyPromptIsolationBody(bodies[1], "NORMALS_ONLY_TAG", "HEIGHT_ONLY_TAG");
    const bool gOk = VerifyPromptIsolationBody(bodies[2], "GLOSS_ONLY_TAG", "HEIGHT_ONLY_TAG");
    return hOk && nOk && gOk;
}

bool VerifyGeminiMultiPassPbrBatch()
{
    MockBatchTransportState st;
    st.heightJson = MakeSyntheticGeminiImageJson(128u, 128u, true);
    st.normalJson = MakeSyntheticRgbNormalJson(128u, 128u);
    const EditorAiGeminiTransportFn mockTransport = MakeMockBatchTransport(st);
    const std::vector<EditorAiInferenceRequest> batch3 = MakeMockPbrBatch3();

    std::vector<int32_t> pcts;
    std::vector<std::string> stages;
    const EditorAiBatchResult res3 = RunEditorAiGeminiBatchWithTransport(
        batch3, mockTransport,
        [&](int32_t p, const std::string &s) {
            pcts.push_back(p);
            stages.push_back(s);
        });

    const bool monoOk = VerifyBatchProgressAndTags(pcts, stages);
    const bool isoOk = VerifyBatchPromptIsolation(st.bodies, res3);

    st.bodies.clear();
    st.failOnCall = 1;
    const EditorAiBatchResult partialRes =
        RunEditorAiGeminiBatchWithTransport(batch3, mockTransport, nullptr);
    const bool partialOk = !partialRes.cancelled && partialRes.items.size() == 1u &&
                           partialRes.items[0].mapKind == EditorAiMapKind::Height &&
                           partialRes.errorMessage.find("Normals") != std::string::npos;

    st.bodies.clear();
    st.failOnCall = -1;
    st.cancelFlag.store(false, std::memory_order_relaxed);
    st.cancelAfterCall = 0;
    const EditorAiBatchResult cancelRes =
        RunEditorAiGeminiBatchWithTransport(batch3, mockTransport, nullptr, &st.cancelFlag);
    const bool cancelOk = cancelRes.cancelled && st.bodies.size() == 1u;

    return Check(monoOk, "batch progress check failed") &&
           Check(isoOk, "batch prompt isolation check failed") &&
           Check(partialOk, "batch partial preservation check failed") &&
           Check(cancelOk, "batch cancellation check failed");
}


bool TestAiGeminiCloudClientAndConfig()
{
    return VerifyGeminiConfigRoundTrip() && VerifyGeminiPngBase64AndProtocol() &&
           VerifyGeminiMockInferenceAndSeamless() &&
           VerifyGeminiStitchedStripSelectionAndFourEdges() &&
           VerifyGeminiMultimodalUpscaleMock() && VerifyGeminiStitchedPbrMocks() &&
           VerifyRosettaStoneCalibrationAndSeamNormals() &&
           VerifyGridStripAspectSolverAndCornerStitching() &&
           VerifyMultiNeighborGeminiUpscaleAndPbrMocks() &&
           VerifyMultiStripCalibrationAndFourCornerNormals() &&
           VerifyGeminiTargetDimensionsAndPrompts() && VerifyGeminiNoRefInferenceAndGuardrails() &&
           VerifyGeminiSeparateMapPromptsAndPresets() &&
           VerifyGeminiDirectNormalInferenceAndPostProcess() && VerifyGeminiMultiPassPbrBatch();
}

bool VerifyInitialTabRoutingCases()
{
    struct RoutingExpectation
    {
        const char *arg;
        int32_t tabIndex;
        EditorWorkspaceMode mode;
        bool matched;
    };
    static constexpr RoutingExpectation kCases[] = {
        { "Effects", int32_t(EditorEffectsTab::Volumes), EditorWorkspaceMode::Effects, true },
        { "volumes", int32_t(EditorEffectsTab::Volumes), EditorWorkspaceMode::Effects, true },
        { "EffectsEntities", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "EntityFx", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "entityfx", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "EntityEffects", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "Projectiles", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "EventBindings", int32_t(EditorEffectsTab::Entities), EditorWorkspaceMode::Effects, true },
        { "Entities", 2, EditorWorkspaceMode::Material, true },
        { "Emitters", int32_t(EditorEffectsTab::Emitters), EditorWorkspaceMode::Effects, true },
        { "emitters", int32_t(EditorEffectsTab::Emitters), EditorWorkspaceMode::Effects, true },
        { "Fields", int32_t(EditorEffectsTab::Fields), EditorWorkspaceMode::Effects, true },
        { "VectorFields", int32_t(EditorEffectsTab::Fields), EditorWorkspaceMode::Effects, true },
        { "Bursts", int32_t(EditorEffectsTab::Bursts), EditorWorkspaceMode::Effects, true },
        { "BurstTester", int32_t(EditorEffectsTab::Bursts), EditorWorkspaceMode::Effects, true },
        { "Particles", int32_t(EditorEffectsTab::Bursts), EditorWorkspaceMode::Effects, true },
        { "vfx", int32_t(EditorEffectsTab::Bursts), EditorWorkspaceMode::Effects, true },
        { "EffectsGlobal", int32_t(EditorEffectsTab::PostFx), EditorWorkspaceMode::Effects, true },
        { "PostFX", int32_t(EditorEffectsTab::PostFx), EditorWorkspaceMode::Effects, true },
        { "Post-FX", int32_t(EditorEffectsTab::PostFx), EditorWorkspaceMode::Effects, true },
        { "Physics", 0, EditorWorkspaceMode::Physics, true },
        { "Dismember", 0, EditorWorkspaceMode::Physics, true },
        { "Decorations", 0, EditorWorkspaceMode::Decorations, true },
        { "Props", 0, EditorWorkspaceMode::Decorations, true },
        { "ModelsLayer", 0, EditorWorkspaceMode::Decorations, true },
        { "Entity", int32_t(EditorLightTab::Entity), EditorWorkspaceMode::Light, true },
        { "Custom", int32_t(EditorLightTab::Custom), EditorWorkspaceMode::Light, true },
        { "Global", int32_t(EditorLightTab::Global), EditorWorkspaceMode::Light, true },
        { "Sky", int32_t(EditorLightTab::SkySun), EditorWorkspaceMode::Light, true },
        { "Sun", int32_t(EditorLightTab::SkySun), EditorWorkspaceMode::Light, true },
        { "SkySun", int32_t(EditorLightTab::SkySun), EditorWorkspaceMode::Light, true },
        { "Cosmic", int32_t(EditorLightTab::SkySun), EditorWorkspaceMode::Light, true },
        { "Clouds", int32_t(EditorLightTab::CloudsFog), EditorWorkspaceMode::Light, true },
        { "Volumetrics", int32_t(EditorLightTab::CloudsFog), EditorWorkspaceMode::Light, true },
        { "Atmosphere", int32_t(EditorLightTab::CloudsFog), EditorWorkspaceMode::Light, true },
        { "Fog", int32_t(EditorLightTab::CloudsFog), EditorWorkspaceMode::Light, true },
        { "LocalGI", int32_t(EditorLightTab::LocalGi), EditorWorkspaceMode::Light, true },
        { "LightSystem", int32_t(EditorLightTab::System), EditorWorkspaceMode::Light, true },
        { "Models", int32_t(EditorMaterialTab::Models), EditorWorkspaceMode::Material, true },
        { "Entities", int32_t(EditorMaterialTab::Entities), EditorWorkspaceMode::Material, true },
        { "Liquids", int32_t(EditorMaterialTab::Liquids), EditorWorkspaceMode::Material, true },
        { "Water", int32_t(EditorMaterialTab::Liquids), EditorWorkspaceMode::Material, true },
        { "Acid", int32_t(EditorMaterialTab::Liquids), EditorWorkspaceMode::Material, true },
        { "System", int32_t(EditorMaterialTab::System), EditorWorkspaceMode::Material, true },
        { "UnknownTab", 0, EditorWorkspaceMode::Material, false },
        { "", 0, EditorWorkspaceMode::Material, false },
    };

    for (const RoutingExpectation &tc : kCases)
    {
        const EditorInitialTabResolution actual = ResolveEditorInitialTab(tc.arg);
        if (!Check(actual.mode == tc.mode && actual.tabIndex == tc.tabIndex &&
                       actual.matched == tc.matched,
                   (std::string("ResolveEditorInitialTab mismatch for: ") + tc.arg).c_str()))
        {
            return false;
        }
    }
    return true;
}

bool VerifyEffectsTabPredicates()
{
    for (int32_t tab = 0; tab < int32_t(EditorEffectsTab::Count); ++tab)
    {
        const bool isVol = IsEditorEffectsVolumeTab(tab);
        const bool isEnt = IsEditorEffectsEntityTab(tab);
        const bool isPart = IsEditorEffectsParticleTab(tab);
        const bool hasOverlay = HasEditorEffectsViewportOverlays(tab);
        if (!Check(!(isVol && isPart), "effects tab cannot be both volume and particle") ||
            !Check(!(isEnt && isVol) && !(isEnt && isPart),
                   "effects entity tab cannot also be volume or particle"))
        {
            return false;
        }
        const auto tabEnum = static_cast<EditorEffectsTab>(tab);
        const bool expectVol = (tabEnum == EditorEffectsTab::Volumes);
        const bool expectEnt = (tabEnum == EditorEffectsTab::Entities);
        const bool expectPart = (tabEnum == EditorEffectsTab::Emitters ||
                                 tabEnum == EditorEffectsTab::Fields ||
                                 tabEnum == EditorEffectsTab::Bursts);
        const bool expectOverlay = (tabEnum != EditorEffectsTab::PostFx);
        if (!Check(isVol == expectVol && isEnt == expectEnt && isPart == expectPart &&
                       hasOverlay == expectOverlay,
                   "unified Effects & VFX tab predicate mismatch"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyEffectsTabBarFitAtResolution(float displayW, float displayH)
{
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(displayW, displayH);
    EditorGuiApplyStyle(displayW, displayH);
    ImGui::NewFrame();

    bool ok = EditorGuiBeginPanel("EFFECTS & VFX", displayW, displayH);
    if (ok)
    {
        const ImGuiStyle &style = ImGui::GetStyle();
        const float rowStartX = ImGui::GetCursorScreenPos().x;
        const float rowStartY = ImGui::GetCursorScreenPos().y;
        const float rowAvail = ImGui::GetContentRegionAvail().x;
        constexpr int32_t kTabCount = int32_t(EditorEffectsTab::Count);
        const float trashW = EditorGuiIconButtonSize();
        const float tabsAvail = rowAvail - (trashW + style.ItemSpacing.x);
        const float tabW = std::max(
            50.0f * EditorGuiScale(),
            (tabsAvail - style.ItemSpacing.x * float(kTabCount - 1)) / float(kTabCount));

        int32_t activeTab = int32_t(EditorEffectsTab::Volumes);
        bool resetClicked = false;
        EditorGuiTabs(kEditorEffectsTabLabels, kTabCount, &activeTab, true, &resetClicked, "Reset");
        const ImVec2 trashMax = ImGui::GetItemRectMax();
        ok &= Check(trashMax.x <= rowStartX + rowAvail + 1.0f,
                    "unified Effects & VFX tab bar overflowed panel width");
        ok &= Check(trashMax.y - rowStartY <= ImGui::GetFrameHeight() + 2.0f,
                    "unified Effects & VFX tab bar unexpectedly wrapped to multiple rows");

        for (int32_t i = 0; i < kTabCount; ++i)
        {
            const float needed =
                ImGui::CalcTextSize(kEditorEffectsTabLabels[i], nullptr, true).x +
                style.FramePadding.x * 2.0f;
            ok &= Check(needed <= tabW + 0.5f,
                        (std::string("Effects & VFX tab label clipped: ") +
                         kEditorEffectsTabLabels[i])
                            .c_str());
        }
    }
    EditorGuiEndPanel();
    ImGui::Render();
    return ok;
}

bool TestUnifiedEffectsVfxModeTabsAndRouting()
{
    if (!VerifyInitialTabRoutingCases() || !VerifyEffectsTabPredicates())
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    return VerifyEffectsTabBarFitAtResolution(1280.0f, 720.0f) &&
           VerifyEffectsTabBarFitAtResolution(3840.0f, 2160.0f);
}

void AppendAliasPose(std::vector<uint8_t> &out, const char *name, uint8_t zTop)
{
    for (int i = 0; i < 8; i++)
    {
        out.push_back(0);
    }
    for (int i = 0; i < 16; i++)
    {
        const char ch = (name != nullptr && name[i] != '\0') ? name[i] : '\0';
        out.push_back(uint8_t(ch));
        if (ch == '\0')
        {
            for (int j = i + 1; j < 16; j++)
            {
                out.push_back(0);
            }
            break;
        }
    }
    const uint8_t verts[3][4] = {
        { 10, 0, zTop, 0 },
        { 0, 10, 0, 0 },
        { 0, 0, 0, 0 },
    };
    for (const auto &v : verts)
    {
        out.insert(out.end(), v, v + 4);
    }
}

std::vector<uint8_t> BuildSyntheticAliasMdl(int32_t synctype,
                                            const std::vector<float> &groupIntervals,
                                            int32_t singleFrameCount = 1)
{
    std::vector<uint8_t> out;
    const bool hasGroup = groupIntervals.size() > 1u;
    const int32_t numFrames = hasGroup ? 1 : std::max(1, singleFrameCount);

    AppendLe32(out, 0x4F504449u); // "IDPO"
    AppendLe32(out, 6u);
    AppendLeF32(out, 1.0f);
    AppendLeF32(out, 1.0f);
    AppendLeF32(out, 1.0f);
    AppendLeF32(out, 0.0f);
    AppendLeF32(out, 0.0f);
    AppendLeF32(out, 0.0f);
    AppendLeF32(out, 16.0f);
    AppendLeF32(out, 0.0f);
    AppendLeF32(out, 0.0f);
    AppendLeF32(out, 0.0f);
    AppendLe32(out, 1u); // numSkins
    AppendLe32(out, 2u); // skinWidth
    AppendLe32(out, 2u); // skinHeight
    AppendLe32(out, 3u); // numVerts
    AppendLe32(out, 1u); // numTris
    AppendLe32(out, uint32_t(numFrames));
    AppendLe32(out, uint32_t(synctype));
    AppendLe32(out, 0u);
    AppendLeF32(out, 1.0f);

    // 1 skin (type 0, 4 pixels)
    AppendLe32(out, 0u);
    out.insert(out.end(), 4u, 200u);

    // 3 stverts
    for (int i = 0; i < 3; i++)
    {
        AppendLe32(out, 0u);
        AppendLe32(out, uint32_t(i & 1));
        AppendLe32(out, uint32_t((i >> 1) & 1));
    }

    // 1 triangle
    AppendLe32(out, 1u);
    AppendLe32(out, 0u);
    AppendLe32(out, 1u);
    AppendLe32(out, 2u);

    if (hasGroup)
    {
        AppendLe32(out, 1u); // frameType = group
        AppendLe32(out, uint32_t(groupIntervals.size()));
        for (int i = 0; i < 8; i++)
        {
            out.push_back(0);
        }
        for (float iv : groupIntervals)
        {
            AppendLeF32(out, iv);
        }
        for (size_t g = 0; g < groupIntervals.size(); g++)
        {
            const std::string fname = "g" + std::to_string(g);
            AppendAliasPose(out, fname.c_str(), uint8_t(10u + g * 20u));
        }
    }
    else
    {
        for (int32_t f = 0; f < numFrames; f++)
        {
            AppendLe32(out, 0u);
            const std::string fname = "f" + std::to_string(f);
            AppendAliasPose(out, fname.c_str(), uint8_t(10u + f * 20u));
        }
    }
    return out;
}

bool WriteBinaryBytes(const std::filesystem::path &path, const std::vector<uint8_t> &bytes)
{
    std::error_code ec;
    std::filesystem::create_directories(path.parent_path(), ec);
    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    out.write(reinterpret_cast<const char *>(bytes.data()), std::streamsize(bytes.size()));
    return out.good();
}

bool VerifyInitialModelsYamlRead(const std::string &initial, EditorDecorationsDocument &outDoc)
{
    outDoc.LoadFromText(initial);
    const EditorDecorationsDocument::ReadResult read1 = outDoc.ReadLevel("e1m1");
    if (!Check(read1.present && read1.hasModels && read1.models.size() == 1u,
               "models yaml should parse e1m1 entry") ||
        !Check(read1.models[0].name == "torch_old", "parsed name") ||
        !Check(read1.models[0].model == "progs/flame.mdl", "parsed model"))
    {
        return false;
    }
    return Check(read1.models[0].animate && read1.models[0].fps == 0.0f,
                 "parsed native animate");
}

bool VerifyModelsYamlMergeAndClear(EditorDecorationsDocument &doc,
                                   const EditorModelDecoration &initialModel)
{
    EditorModelDecoration updated = initialModel;
    updated.origin[0] = 64.0f;
    updated.fps = 12.0f;
    EditorModelDecoration added;
    added.name = "custom_mdl";
    added.model = "models/prop.mdl";
    added.origin[0] = 100.0f;
    added.origin[1] = -20.0f;
    added.origin[2] = 12.0f;
    added.scale = 1.5f;

    const std::string merged = doc.WriteMerged("e1m1", { updated, added }, false);
    if (!Check(merged.find("note: keep_item_extra") != std::string::npos,
               "unknown item field should survive merge") ||
        !Check(merged.find("custom_note: preserve_level") != std::string::npos,
               "unrelated level should survive merge") ||
        !Check(merged.find("# keep comment") != std::string::npos,
               "unrelated comment should survive merge") ||
        !Check(merged.find("fps: 12") != std::string::npos, "explicit fps should serialize"))
    {
        return false;
    }

    doc.LoadFromText(merged);
    const EditorDecorationsDocument::ReadResult read2 = doc.ReadLevel("e1m1");
    if (!Check(read2.models.size() == 2u, "round-trip should read 2 models") ||
        !Check(std::abs(read2.models[0].origin[0] - 64.0f) < 1e-4f, "round-trip origin") ||
        !Check(std::abs(read2.models[1].scale - 1.5f) < 1e-4f, "round-trip scale"))
    {
        return false;
    }

    const std::string cleared = doc.WriteMerged("e1m1", {}, true);
    doc.LoadFromText(cleared);
    const EditorDecorationsDocument::ReadResult readCleared = doc.ReadLevel("e1m1");
    if (!Check(cleared.find("models: []") != std::string::npos,
               "clearing saved models must write models: []"))
    {
        return false;
    }
    return Check(readCleared.present && readCleared.hasModels && readCleared.models.empty(),
                 "re-reading cleared models must keep empty models block");
}

bool VerifyModelsYamlRoundTripAndMerge()
{
    const std::string initial =
        "e1m1:\n"
        "  models:\n"
        "    - name: torch_old\n"
        "      model: progs/flame.mdl\n"
        "      origin: 10 20 30\n"
        "      angles: 0 90 0\n"
        "      scale: 1\n"
        "      skin: 0\n"
        "      frame: 0\n"
        "      animate: true\n"
        "      enabled: true\n"
        "      note: keep_item_extra\n"
        "e1m2:\n"
        "  # keep comment\n"
        "  custom_note: preserve_level\n"
        "  models:\n"
        "    - model: progs/barrel.mdl\n"
        "      origin: 1 2 3\n";

    EditorDecorationsDocument doc;
    if (!VerifyInitialModelsYamlRead(initial, doc))
    {
        return false;
    }
    const EditorDecorationsDocument::ReadResult read1 = doc.ReadLevel("e1m1");
    return VerifyModelsYamlMergeAndClear(doc, read1.models[0]);
}

bool VerifyDecorationTransformAndBounds()
{
    const float angles[3] = { 15.0f, -45.0f, 25.0f };
    float rot[3][3] = {};
    BuildEditorDecorationRotation3x3(angles, rot);
    float extracted[3] = {};
    ExtractEditorDecorationAnglesDeg3x3(rot, extracted);
    float rot2[3][3] = {};
    BuildEditorDecorationRotation3x3(extracted, rot2);
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            if (!Check(std::abs(rot[r][c] - rot2[r][c]) < 1e-4f, "euler rot round-trip"))
            {
                return false;
            }
        }
    }

    const float startAngles[3] = { 0.0f, 0.0f, 0.0f };
    const float zAxis[3] = { 0.0f, 0.0f, 1.0f };
    float rotatedAngles[3] = {};
    RotateEditorDecorationAnglesAroundAxis(startAngles, zAxis, 90.0f, rotatedAngles);
    EditorModelDecoration dec;
    dec.origin[0] = 100.0f;
    dec.origin[1] = 200.0f;
    dec.origin[2] = 50.0f;
    dec.scale = 2.0f;
    std::copy_n(rotatedAngles, 3, dec.angles);

    const float localPos[3] = { 3.0f, 0.0f, 0.0f };
    const float center[3] = { 1.0f, 0.0f, 2.0f };
    float world[3] = {};
    TransformEditorDecorationPoint(dec, localPos, center, world);
    // (3 + 1) * 2 = +8 along local +X, rotated +90 around Z -> +8 along world +Y; z = 2*2 = +4
    if (!Check(std::abs(world[0] - 100.0f) < 1e-3f && std::abs(world[1] - 208.0f) < 1e-3f &&
                   std::abs(world[2] - 54.0f) < 1e-3f,
               "TransformEditorDecorationPoint must apply frameCenter, scale, rot, and origin"))
    {
        return false;
    }

    EditorPreviewModel model;
    model.frames.resize(1);
    std::copy_n(center, 3, model.frames[0].center);
    QrVertex v0 = {};
    v0.position[0] = -1.0f;
    v0.position[1] = -2.0f;
    v0.position[2] = -2.0f;
    QrVertex v1 = {};
    v1.position[0] = 3.0f;
    v1.position[1] = 2.0f;
    v1.position[2] = 4.0f;
    model.frames[0].vertices = { v0, v1 };

    float bmin[3] = {};
    float bmax[3] = {};
    float sizeMeters = 0.0f;
    if (!Check(ComputeEditorDecorationBounds(dec, model, bmin, bmax, sizeMeters),
               "ComputeEditorDecorationBounds failed") ||
        !Check(sizeMeters > 0.0f, "bounds size meters positive"))
    {
        return false;
    }

    EditorAliasInstance alias;
    alias.isDecoration = true;
    alias.decorationIndex = 0;
    alias.hasBounds = true;
    std::copy_n(bmin, 3, alias.boundsMin);
    std::copy_n(bmax, 3, alias.boundsMax);
    const float rayOrigin[3] = { 50.0f, 200.0f, 54.0f };
    const float rayDir[3] = { 1.0f, 0.0f, 0.0f };
    float pickDist = 0.0f;
    if (!Check(PickEditorDecorationBounds({ dec }, { alias }, rayOrigin, rayDir, pickDist) == 0,
               "PickEditorDecorationBounds should hit enabled decoration"))
    {
        return false;
    }
    dec.enabled = false;
    return Check(PickEditorDecorationBounds({ dec }, { alias }, rayOrigin, rayDir, pickDist) == -1,
                 "PickEditorDecorationBounds should skip disabled decoration");
}

bool VerifySyntheticGroupModelLoading(const EditorAssetSource &assets,
                                     EditorPreviewModel &outSyncModel,
                                     EditorPreviewModel &outRandModel)
{
    std::string err;
    if (!Check(LoadEditorPreviewModel("progs/sync_grp.mdl", assets, nullptr, outSyncModel, err),
               "load sync mdl") ||
        !Check(LoadEditorPreviewModel("progs/rand_grp.mdl", assets, nullptr, outRandModel, err),
               "load rand mdl"))
    {
        return false;
    }

    if (!Check(!outSyncModel.randomSync && outRandModel.randomSync, "synctype parsed") ||
        !Check(outSyncModel.frames.size() == 1u && outSyncModel.frames[0].groupPoses.size() == 3u,
               "group poses count"))
    {
        return false;
    }

    const auto &gp = outSyncModel.frames[0].groupPoses;
    if (!Check(std::abs(gp[0].intervalSeconds - 0.08f) < 1e-4f, "cumulative interval 0") ||
        !Check(std::abs(gp[1].intervalSeconds - 0.10f) < 1e-4f, "cumulative interval 1") ||
        !Check(std::abs(gp[2].intervalSeconds - 0.12f) < 1e-4f, "cumulative interval 2"))
    {
        return false;
    }
    return Check(std::abs(outRandModel.frames[0].groupPoses[1].intervalSeconds - 0.08f) < 1e-4f,
                 "per-frame interval decoding");
}

bool VerifyGroupIntervalAndPhaseStepping(const EditorPreviewModel &syncModel,
                                         const EditorPreviewModel &randModel)
{
    const auto &gp = syncModel.frames[0].groupPoses;
    EditorModelDecoration dec;
    dec.animate = true;
    dec.fps = 0.0f; // Native
    const EditorDecorationPoseRef p0 = ResolveEditorDecorationPose(dec, syncModel, 0.04, 1u);
    const EditorDecorationPoseRef p1 = ResolveEditorDecorationPose(dec, syncModel, 0.10, 1u);
    const EditorDecorationPoseRef p2 = ResolveEditorDecorationPose(dec, syncModel, 0.20, 1u);
    const EditorDecorationPoseRef pWrap = ResolveEditorDecorationPose(dec, syncModel, 0.34, 1u);
    if (!Check(std::abs(p0.center[2] - gp[0].center[2]) < 1e-3f, "native group step 0") ||
        !Check(std::abs(p1.center[2] - gp[1].center[2]) < 1e-3f, "native group step 1") ||
        !Check(std::abs(p2.center[2] - gp[2].center[2]) < 1e-3f, "native group step 2") ||
        !Check(std::abs(pWrap.center[2] - gp[0].center[2]) < 1e-3f, "native group step wrap"))
    {
        return false;
    }

    bool sawDiffPhase = false;
    for (uint32_t s = 2u; s < 32u; s++)
    {
        const EditorDecorationPoseRef a = ResolveEditorDecorationPose(dec, randModel, 0.02, 1u);
        const EditorDecorationPoseRef b = ResolveEditorDecorationPose(dec, randModel, 0.02, s);
        if (std::abs(a.center[2] - b.center[2]) > 1e-2f)
        {
            sawDiffPhase = true;
            break;
        }
    }
    dec.fps = 20.0f; // 0.05s uniform override
    const EditorDecorationPoseRef ov = ResolveEditorDecorationPose(dec, syncModel, 0.06, 1u);
    if (!Check(sawDiffPhase, "ST_RAND deterministic phase spread across seeds"))
    {
        return false;
    }
    return Check(std::abs(ov.center[2] - gp[1].center[2]) < 1e-3f, "explicit fps override");
}

bool VerifyAliasFrameGroupNativeTiming()
{
    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / "qray_decor_timing_test";
    struct TempDirCleanup
    {
        std::filesystem::path dir;
        ~TempDirCleanup()
        {
            std::error_code ec;
            std::filesystem::remove_all(dir, ec);
        }
    };
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);
    const TempDirCleanup cleanup{ tmpDir };

    // Model A: ST_SYNC with cumulative intervals 0.08, 0.18, 0.30 -> durations 0.08, 0.10, 0.12
    const auto bytesSync = BuildSyntheticAliasMdl(0, { 0.08f, 0.18f, 0.30f });
    // Model B: ST_RAND with non-monotonic per-frame intervals 0.12, 0.08, 0.12
    const auto bytesRand = BuildSyntheticAliasMdl(1, { 0.12f, 0.08f, 0.12f });
    if (!Check(WriteBinaryBytes(tmpDir / "progs" / "sync_grp.mdl", bytesSync), "write sync mdl") ||
        !Check(WriteBinaryBytes(tmpDir / "progs" / "rand_grp.mdl", bytesRand), "write rand mdl"))
    {
        return false;
    }

    EditorAssetSource assets;
    MountEditorGameDirectory(assets, tmpDir.string());
    EditorPreviewModel syncModel;
    EditorPreviewModel randModel;
    if (!VerifySyntheticGroupModelLoading(assets, syncModel, randModel))
    {
        return false;
    }
    return VerifyGroupIntervalAndPhaseStepping(syncModel, randModel);
}

bool VerifyRuntimeDecorationsStaticDynamicAndMaterials()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    const std::filesystem::path tmpDir =
        std::filesystem::temp_directory_path() / "qray_decor_runtime_test";
    std::error_code ec;
    std::filesystem::remove_all(tmpDir, ec);

    const auto crateBytes = BuildSyntheticAliasMdl(0, {}, 1);
    const auto flameBytes = BuildSyntheticAliasMdl(1, { 0.1f, 0.1f }, 1);
    if (!Check(WriteBinaryBytes(tmpDir / "progs" / "crate.mdl", crateBytes), "write crate.mdl") ||
        !Check(WriteBinaryBytes(tmpDir / "progs" / "flame.mdl", flameBytes), "write flame.mdl"))
    {
        return false;
    }

    EditorAssetSource assets;
    MountEditorGameDirectory(assets, tmpDir.string());
    EditorCameraBasis cam;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    QrMaterial fallbackMat = 999u;

    EditorSceneRuntime rt;
    rt.settings = EditorRenderSettings{};
    rt.settings.truelight = 1.0f;
    EditorTexture wallTex;
    wallTex.name = "textures/wall";
    wallTex.width = 2;
    wallTex.height = 2;
    wallTex.rgba.assign(16u, 180u);
    rt.scene.textures.push_back(std::move(wallTex));
    EditorSurface wallSurf;
    wallSurf.textureName = "textures/wall";
    wallSurf.texture = 0;
    wallSurf.hasAuthoredNormals = true;
    AppendForceRasterTriangle(wallSurf, 0u, 0.0f);
    rt.scene.surfaces.push_back(std::move(wallSurf));
    rt.materials.Rebuild(rt.scene);
    rt.CaptureBaseSceneCounts();

    EditorMaterialsDocument matDoc;
    matDoc.LoadFromText(
        "materials:\n"
        "  - name: progs/crate.mdl:frame0\n"
        "    roughness_override: 0.25\n"
        "  - name: progs/flame.mdl:frame0\n"
        "    is_light: true\n"
        "    emissive_factor: 3\n");
    EditorMaterialsDocument baseMatDoc;
    EditorDecorationsDocument decDoc;
    decDoc.LoadFromText(
        "e1m1:\n"
        "  models:\n"
        "    - name: crate1\n"
        "      model: progs/crate.mdl\n"
        "      origin: 32 0 16\n"
        "      animate: false\n"
        "    - name: flame1\n"
        "      model: progs/flame.mdl\n"
        "      origin: 96 0 24\n"
        "      animate: true\n");

    rt.CreateTextureMaterials(dummyInstance, assets);
    rt.ApplyMaterialsDocuments(matDoc, &baseMatDoc);
    const EditorDecorationBuildContext decCtx{
        dummyInstance, nullptr, &matDoc, &baseMatDoc, {},
    };
    rt.ApplyDecorationsDocument(decDoc, "e1m1", assets, decCtx);

    const int32_t crateMatIdx = rt.materials.IndexOf("progs/crate.mdl:frame0");
    const int32_t flameMatIdx = rt.materials.IndexOf("progs/flame.mdl:frame0");
    if (!Check(rt.scene.aliasInstances.size() == 2u, "2 decoration alias instances") ||
        !Check(rt.scene.aliasInstances[0].isDecoration &&
                   rt.scene.aliasInstances[0].uniqueID == ((uint64_t(3) << 60) | 1u),
               "static decoration alias UID") ||
        !Check(crateMatIdx >= 0 &&
                   std::abs(rt.materials.At(size_t(crateMatIdx)).roughnessOverride - 0.25f) < 1e-4f,
               "crate material override loaded") ||
        !Check(flameMatIdx >= 0 && rt.materials.At(size_t(flameMatIdx)).luma,
               "flame material override loaded") ||
        !Check(rt.scene.surfaces.size() == 2u,
               "only static crate should batch into static scene.surfaces (not animated flame)"))
    {
        rt.DestroyGpuResources(dummyInstance);
        std::filesystem::remove_all(tmpDir, ec);
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const size_t staticCount = g_recordedTracedUploads.size();
    rt.UploadDynamicDecorations(dummyInstance, assets, cam, 0.15f, fallbackMat);
    const bool dynamicUploaded =
        g_recordedTracedUploads.size() == staticCount + 1u &&
        g_recordedTracedUploads.back().uniqueID == 0x60000100ull &&
        g_recordedTracedUploads.back().geomType == QR_GEOMETRY_TYPE_DYNAMIC &&
        (g_recordedTracedUploads.back().flags & QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT) != 0u;

    rt.DestroyGpuResources(dummyInstance);
    std::filesystem::remove_all(tmpDir, ec);
    return Check(staticCount == 2u, "wall + static crate uploaded statically") &&
           Check(dynamicUploaded,
                 "animated flame must upload dynamically with ray-only emission bit");
}

bool VerifyDecorationModelLightGenerationAndMove()
{
    const std::vector<std::string> lightModels = { "flame.mdl", "torch_custom.mdl" };
    if (!Check(EditorModelPathMatchesLightModelList("progs/flame.mdl", lightModels),
               "default flame.mdl matches") ||
        !Check(EditorModelPathMatchesLightModelList("models/torch_custom.mdl", lightModels),
               "custom torch_custom.mdl matches") ||
        !Check(!EditorModelPathMatchesLightModelList("progs/crate.mdl", lightModels),
               "crate.mdl should not match"))
    {
        return false;
    }

    EditorScene scene;
    std::vector<EditorLight> bspLights;
    EditorLight nearbyBsp;
    nearbyBsp.position[0] = 80.0f;
    nearbyBsp.position[1] = 200.0f;
    nearbyBsp.position[2] = 32.0f;
    nearbyBsp.className = "light";
    nearbyBsp.radius = 200.0f;
    SetEditorLightIntensity(nearbyBsp, 250.0f);
    bspLights.push_back(nearbyBsp);

    EditorAliasInstance alias;
    alias.isDecoration = true;
    alias.decorationIndex = 0;
    alias.modelName = "models/torch_custom.mdl";
    alias.className = "decoration";
    alias.origin[0] = 100.0f;
    alias.origin[1] = 200.0f;
    alias.origin[2] = 30.0f;
    alias.uniqueID = (uint64_t(3) << 60) | 1u;
    alias.aliasInstanceId = 1u;
    alias.hasBounds = true;
    alias.boundsMin[0] = 94.0f;
    alias.boundsMin[1] = 194.0f;
    alias.boundsMin[2] = 24.0f;
    alias.boundsMax[0] = 106.0f;
    alias.boundsMax[1] = 206.0f;
    alias.boundsMax[2] = 54.0f;
    scene.aliasInstances.push_back(alias);

    const ModelLightRestoreResult first =
        RestoreLightsForAliasInstances(scene, bspLights, { &scene.aliasInstances[0] });
    const ModelLightRestoreResult second =
        RestoreLightsForAliasInstances(scene, bspLights, { &scene.aliasInstances[0] });
    if (!Check(first.added == 1u && scene.lights.size() == 1u,
               "decoration should generate 1 fallback light") ||
        !Check(second.added == 0u && scene.lights.size() == 1u,
               "second generate must not duplicate light") ||
        !Check(scene.lights[0].className == "light_decoration", "light_decoration className") ||
        !Check(std::abs(scene.lights[0].position[0] - 100.0f) < 1e-3f &&
                   std::abs(scene.lights[0].position[2] - 43.5f) < 1e-2f,
               "decoration light spawned at bounds zFrac=0.65 (not stolen from nearby BSP light)"))
    {
        return false;
    }

    // Move decoration + attached light together by (+64, -32, +16)
    const float delta[3] = { 64.0f, -32.0f, 16.0f };
    for (int axis = 0; axis < 3; axis++)
    {
        scene.aliasInstances[0].origin[axis] += delta[axis];
        scene.aliasInstances[0].boundsMin[axis] += delta[axis];
        scene.aliasInstances[0].boundsMax[axis] += delta[axis];
        scene.lights[0].position[axis] += delta[axis];
    }
    return Check(EditorMapLightMatchesAliasInstance(scene.lights[0], scene.aliasInstances[0]),
                 "moved attached light matches moved decoration") &&
           Check(FindAttachedAliasInstanceForLight(scene, scene.lights[0]) ==
                     &scene.aliasInstances[0],
                 "FindAttachedAliasInstanceForLight stays linked after move");
}

bool TestDecorationsLayerEndToEnd()
{
    return VerifyModelsYamlRoundTripAndMerge() && VerifyDecorationTransformAndBounds() &&
           VerifyAliasFrameGroupNativeTiming() &&
           VerifyRuntimeDecorationsStaticDynamicAndMaterials() &&
           VerifyDecorationModelLightGenerationAndMove();
}

bool VerifyUndoCommitCombinedLabel(EditorUndoHistory &history)
{
    EditorUndoSnapshot s1 = history.Current();
    EditorLight c1;
    c1.position[0] = 100.0f;
    s1.state.customLights.push_back(c1);
    s1.selection.selectedCustomLight = 0;
    if (!Check(history.CommitIfChanged(s1) && history.UndoCount() == 1u && !history.CanRedo(),
               "commit step 1 stack state") ||
        !Check(history.NextUndoLabel() == "Lights", "commit step 1 label Lights"))
    {
        return false;
    }

    EditorUndoSnapshot s2 = history.Current();
    s2.label.clear();
    EditorModelDecoration d1;
    d1.model = "progs/flame.mdl";
    s2.state.decorations.push_back(d1);
    s2.state.customLights[0].position[0] = 120.0f;
    s2.selection.selectedDecoration = 0;
    if (!Check(history.CommitIfChanged(s2) && history.UndoCount() == 2u,
               "commit step 2 count") ||
        !Check(history.NextUndoLabel() == "Models + Lights", "commit step 2 combined label"))
    {
        return false;
    }
    return true;
}

bool VerifyUndoStepAndNoOpSelection(EditorUndoHistory &history)
{
    std::string label;
    const EditorUndoSnapshot *u1 = history.Undo(&label);
    if (!Check(u1 != nullptr && label == "Models + Lights", "undo step 2 label") ||
        !Check(u1->state.decorations.empty() && u1->state.customLights.size() == 1u,
               "undo step 2 state collections") ||
        !Check(std::fabs(u1->state.customLights[0].position[0] - 100.0f) < 1.0e-5f,
               "undo step 2 custom light pos") ||
        !Check(history.UndoCount() == 1u && history.RedoCount() == 1u, "undo/redo counts"))
    {
        return false;
    }
    if (!Check(history.NextRedoLabel() == "Models + Lights" &&
                   history.NextUndoLabel() == "Lights",
               "next undo/redo labels after step 2"))
    {
        return false;
    }

    EditorUndoSnapshot selOnly = history.Current();
    selOnly.selection.selectedMaterial = 0;
    return Check(!history.CommitIfChanged(selOnly) && history.UndoCount() == 1u,
                 "no-op selection commit skips history step") &&
           Check(history.RedoCount() == 1u && history.Current().selection.selectedMaterial == 0,
                 "no-op selection commit preserves redo and updates selection");
}

bool TestUndoBasicBranchingAndNoOp()
{
    EditorMaterialTable materials;
    materials.Ensure("textures/wall");

    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    history.Reset(materials, s0);
    if (!Check(history.IsInitialized() && history.MaxSteps() == kEditorUndoMaxSteps,
               "undo history initialized") ||
        !Check(!history.CanUndo() && !history.CanRedo(), "undo history initial empty stacks"))
    {
        return false;
    }
    if (!VerifyUndoCommitCombinedLabel(history) || !VerifyUndoStepAndNoOpSelection(history))
    {
        return false;
    }

    EditorUndoSnapshot sBranch = history.Current();
    sBranch.label.clear();
    sBranch.state.settings.bloomIntensity = 0.75f;
    if (!Check(history.CommitIfChanged(sBranch) && history.UndoCount() == 2u,
               "new edit after undo commits"))
    {
        return false;
    }
    return Check(!history.CanRedo() && history.RedoCount() == 0u,
                 "new edit after undo clears redo stack") &&
           Check(history.NextUndoLabel() == "Sky & Settings", "branch commit label");
}

bool CommitSequentialExposureSteps(EditorUndoHistory &history, int count)
{
    for (int i = 1; i <= count; i++)
    {
        EditorUndoSnapshot snap = history.Current();
        snap.label.clear();
        snap.state.settings.localExposure = float(i);
        if (!Check(history.CommitIfChanged(snap), "commit step inside 130 loop"))
        {
            return false;
        }
    }
    return Check(history.UndoCount() == 100u && history.RedoCount() == 0u,
                 "undo stack capped at 100 entries after 130 edits") &&
           Check(std::fabs(history.Current().state.settings.localExposure - 130.0f) < 1.0e-5f,
                 "latest localExposure is 130");
}

bool VerifyUndo100StepsDownTo30(EditorUndoHistory &history)
{
    for (int step = 0; step < 100; step++)
    {
        const EditorUndoSnapshot *undone = history.Undo();
        if (!Check(undone != nullptr &&
                       std::fabs(undone->state.settings.localExposure - float(129 - step)) <
                           1.0e-5f,
                   "undo LIFO order down to oldest retained entry 30"))
        {
            return false;
        }
    }
    return Check(!history.CanUndo() && history.Undo() == nullptr, "undo exhausted at step 30") &&
           Check(history.RedoCount() == 100u &&
                     std::fabs(history.Current().state.settings.localExposure - 30.0f) < 1.0e-5f,
                 "oldest retained step is 30");
}

bool VerifyRedo100StepsUpTo130(EditorUndoHistory &history)
{
    for (int step = 0; step < 100; step++)
    {
        const EditorUndoSnapshot *redone = history.Redo();
        if (!Check(redone != nullptr &&
                       std::fabs(redone->state.settings.localExposure - float(31 + step)) < 1.0e-5f,
                   "redo LIFO order back up to 130"))
        {
            return false;
        }
    }
    return Check(!history.CanRedo() && history.Redo() == nullptr && history.UndoCount() == 100u,
                 "redo exhausted after restoring all 100 steps");
}

bool TestUndoMax100StepCapacity()
{
    EditorMaterialTable materials;
    EditorUndoHistory history(kEditorUndoMaxSteps);
    EditorUndoSnapshot initial;
    initial.state.settings.localExposure = 0.0f;
    history.Reset(materials, initial);

    return CommitSequentialExposureSteps(history, 130) && VerifyUndo100StepsDownTo30(history) &&
           VerifyRedo100StepsUpTo130(history);
}

bool SetupMaterialUndoDeltaScenario(EditorMaterialTable &current, EditorMaterialTable &baseline,
                                    EditorUndoHistory &history, int32_t &outFlameIdx,
                                    std::vector<uint8_t> &outExpectedMask)
{
    const int32_t wallIdx = current.Ensure("textures/wall");
    current.At(size_t(wallIdx)).roughnessOverride = 0.5f;
    baseline = current;
    history.Reset(current, EditorUndoSnapshot{});

    // Passive lazy registration of a model skin must not create an undo diff.
    outFlameIdx = current.Ensure("progs/flame.mdl:frame0");
    EditorMaterialParams flameBaseParams;
    flameBaseParams.luma = true;
    flameBaseParams.emissiveFactor = 2.0f;
    current.At(size_t(outFlameIdx)) = flameBaseParams;
    const int32_t baseFlameIdx = baseline.Ensure("progs/flame.mdl:frame0");
    baseline.At(size_t(baseFlameIdx)) = flameBaseParams;
    history.RegisterInitialMaterialIfAbsent("progs/flame.mdl:frame0", flameBaseParams);

    EditorUndoSnapshot sPassive;
    sPassive.state.modifiedMaterials = history.CaptureModifiedMaterials(current);
    if (!Check(!history.CommitIfChanged(sPassive) && history.UndoCount() == 0u,
               "passive material registration creates zero undo steps"))
    {
        return false;
    }

    current.At(size_t(outFlameIdx)).roughnessOverride = 0.15f;
    EditorEmissiveBlock brush;
    brush.brushWidth = 2u;
    brush.brushHeight = 2u;
    brush.brushMask = { 0u, 128u, 255u, 64u };
    outExpectedMask = brush.brushMask;
    current.At(size_t(outFlameIdx)).emissiveBlocks.push_back(brush);

    EditorUndoSnapshot sEdited;
    sEdited.state.modifiedMaterials = history.CaptureModifiedMaterials(current);
    return Check(sEdited.state.modifiedMaterials.size() == 1u &&
                     sEdited.state.modifiedMaterials.count("textures/wall") == 0u,
                 "only edited material recorded in delta map") &&
           Check(history.CommitIfChanged(sEdited), "edited material snapshot commits");
}

bool VerifyMaterialUndoPastSaveAndRedo(EditorMaterialTable &current,
                                       const EditorMaterialTable &baseline,
                                       EditorUndoHistory &history, int32_t flameIdx,
                                       const std::vector<uint8_t> &expectedMask)
{
    auto defaultFn = [](const std::string &) { return EditorMaterialParams{}; };
    if (!Check(CollectDirtyMaterialNames(current, baseline, defaultFn).empty(),
               "clean after simulated Apply"))
    {
        return false;
    }

    const EditorUndoSnapshot *undone = history.Undo();
    if (!Check(undone != nullptr &&
                   ApplyEditorUndoMaterials(current, history.MaterialOrigin(),
                                            undone->state.modifiedMaterials),
               "undo applies material restore"))
    {
        return false;
    }
    const std::vector<std::string> dirtyAfterUndo =
        CollectDirtyMaterialNames(current, baseline, defaultFn);
    if (!Check(std::fabs(current.At(size_t(flameIdx)).roughnessOverride + 1.0f) < 1.0e-5f,
               "undo restores initial roughnessOverride") ||
        !Check(current.At(size_t(flameIdx)).emissiveBlocks.empty() &&
                   dirtyAfterUndo.size() == 1u && dirtyAfterUndo[0] == "progs/flame.mdl:frame0",
               "undo past save restores initial params and flags dirty"))
    {
        return false;
    }

    const EditorUndoSnapshot *redone = history.Redo();
    if (!Check(redone != nullptr &&
                   ApplyEditorUndoMaterials(current, history.MaterialOrigin(),
                                            redone->state.modifiedMaterials),
               "redo applies material restore") ||
        !Check(CollectDirtyMaterialNames(current, baseline, defaultFn).empty() &&
                   std::fabs(current.At(size_t(flameIdx)).roughnessOverride - 0.15f) < 1.0e-5f,
               "redo restores roughness and clears dirty flag"))
    {
        return false;
    }
    return Check(current.At(size_t(flameIdx)).emissiveBlocks.size() == 1u &&
                     current.At(size_t(flameIdx)).emissiveBlocks[0].brushMask == expectedMask,
                 "redo restores material brush mask");
}

bool TestUndoMaterialsOriginAndDirtyTracking()
{
    EditorMaterialTable current;
    EditorMaterialTable baseline;
    EditorUndoHistory history;
    int32_t flameIdx = -1;
    std::vector<uint8_t> expectedMask;
    if (!SetupMaterialUndoDeltaScenario(current, baseline, history, flameIdx, expectedMask))
    {
        return false;
    }
    baseline = current;
    return VerifyMaterialUndoPastSaveAndRedo(current, baseline, history, flameIdx, expectedMask);
}

bool TestUndoFullSubsystemRoundTrip()
{
    EditorMaterialTable mats;
    mats.Ensure("textures/floor");

    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    s0.state.skyGlobal = true;
    s0.state.sun.enabled = false;
    s0.selection.selectedMaterial = 0;
    history.Reset(mats, s0);

    EditorUndoSnapshot s1 = history.Current();
    mats.At(0).mirror = true;
    s1.state.modifiedMaterials = history.CaptureModifiedMaterials(mats);
    s1.state.settings.fogDensity = 0.08f;
    s1.state.sun.enabled = true;
    s1.state.sun.pitch = 125.0f;
    s1.state.skyGlobal = false;
    s1.state.skyLevel.set[0] = true;
    s1.state.skyLevel.values[0] = "1";
    EditorLight ml;
    ml.position[2] = 64.0f;
    s1.state.mapLights.push_back(ml);
    EditorLight cl;
    cl.position[1] = -32.0f;
    s1.state.customLights.push_back(cl);
    EditorEmitterLightOverride ov;
    ov.name = "progs/flame.mdl";
    ov.hasRadius = true;
    ov.radius = 0.75f;
    s1.state.emitterLightOverrides.push_back(ov);
    EditorLevelEffect fx;
    fx.name = "lava_haze";
    s1.state.levelEffects.push_back(fx);
    s1.state.hasSavedEffects = true;
    EditorParticleEmitterDef pem;
    pem.name = "sparks";
    pem.spawnRate = 90.0f;
    s1.state.particleEmitters.push_back(pem);
    EditorVectorFieldDef vf;
    vf.name = "wind";
    vf.intensityUnits = 400.0f;
    s1.state.vectorFields.push_back(vf);
    EditorModelDecoration dec;
    dec.model = "progs/flame2.mdl";
    dec.origin[0] = 55.0f;
    dec.animate = true;
    s1.state.decorations.push_back(dec);
    s1.state.hasSavedDecorations = true;
    EditorLocalLightVolume lv;
    lv.name = "room_01";
    lv.origin[0] = 128.0f;
    lv.halfExtents[2] = 96.0f;
    s1.state.localLightVolumes.push_back(lv);
    s1.state.hasSavedLocalVolumes = true;
    s1.selection.selectedEffect = 0;
    s1.selection.selectedParticleEmitter = 0;
    s1.selection.selectedVectorField = 0;
    s1.selection.selectedDecoration = 0;
    s1.selection.selectedLocalVolume = 0;

    if (!Check(history.CommitIfChanged(s1) && history.NextUndoLabel() == "Scene",
               "multi-subsystem commit produces Scene label"))
    {
        return false;
    }

    const EditorUndoSnapshot *undone = history.Undo();
    if (!Check(undone != nullptr && undone->state == s0.state &&
               undone->selection.selectedDecoration == -1 &&
               undone->selection.selectedLocalVolume == -1 &&
               undone->selection.selectedMaterial == 0,
               "full subsystem undo restores bit-for-bit initial state"))
    {
        return false;
    }

    const EditorUndoSnapshot *redone = history.Redo();
    return Check(redone != nullptr && redone->state == s1.state &&
                 redone->selection.selectedDecoration == 0 &&
                 redone->selection.selectedLocalVolume == 0 &&
                 redone->selection.selectedEffect == 0,
                 "full subsystem redo restores bit-for-bit edited state");
}

bool TestUndoRedoHistory()
{
    return TestUndoBasicBranchingAndNoOp() && TestUndoMax100StepCapacity() &&
           TestUndoMaterialsOriginAndDirtyTracking() && TestUndoFullSubsystemRoundTrip();
}

bool CheckLevelFogEmission(const EditorRenderSettings &settings,
                           float expectedDensity,
                           const char *pMessage)
{
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 0.0f };
    EditorFrameParams params;
    BuildEditorFrameParams(settings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr, params);
    return Check(std::fabs(params.fog.density - expectedDensity) < 1e-6f &&
                     (expectedDensity > 0.0f || params.fog.skyBlend == 0.0f),
                 pMessage);
}

bool CheckLevelFogPersistenceAndUndo(const EditorLevelDocument &doc,
                                     const EditorRenderSettings &settings)
{
    EditorLevelFog savedFog;
    std::copy_n(settings.fogColor, 3, savedFog.color);
    savedFog.density = settings.fogDensity;
    savedFog.enabled = settings.fogEnabled && savedFog.density > 0.0f;
    const std::string merged = doc.WriteMerged("start", EditorLevelSky{}, savedFog, {});
    EditorLevelDocument reloaded;
    reloaded.LoadFromText(merged);
    const EditorLevelDocument::ReadResult readBack = reloaded.ReadLevel("start");
    if (!Check(readBack.hasFog && readBack.fog.enabled &&
                   std::fabs(readBack.fog.density - 0.04f) < 1e-4f,
               "EditorLevelDocument must persist enabled: true and density round-trip"))
    {
        return false;
    }

    EditorMaterialTable mats;
    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    s0.state.settings.fogEnabled = false;
    s0.state.settings.fogDensity = 0.04f;
    history.Reset(mats, s0);

    EditorUndoSnapshot s1 = s0;
    s1.state.settings.fogEnabled = true;
    if (!Check(history.CommitIfChanged(s1) && history.NextUndoLabel() == "Sky & Settings",
               "Toggling fogEnabled must record Sky & Settings undo step"))
    {
        return false;
    }
    const EditorUndoSnapshot *undone = history.Undo();
    if (!Check(undone != nullptr && !undone->state.settings.fogEnabled,
               "Undo must restore fogEnabled cleanly"))
    {
        return false;
    }
    const EditorUndoSnapshot *redone = history.Redo();
    return Check(redone != nullptr && redone->state.settings.fogEnabled,
                 "Redo must restore fogEnabled cleanly");
}

bool TestEditorLevelFogEnabledRoundTrip()
{
    EditorLevelDocument doc;
    doc.LoadFromText(
        "start:\n"
        "  fog:\n"
        "    color: 4d334d\n"
        "    density: 0.04\n"
        "    enabled: false\n");

    EditorSceneRuntime runtime;
    const EditorLevelApplyResult applied = runtime.ApplyLevelDocument(doc, "start");
    if (!Check(applied.hasFog && !runtime.settings.fogEnabled &&
                   std::fabs(runtime.settings.fogDensity - 0.04f) < 1e-5f,
               "ApplyLevelDocument must keep fogDensity while fogEnabled is false"))
    {
        return false;
    }

    if (!CheckLevelFogEmission(runtime.settings, 0.0f,
                               "BuildEditorFrameParams must send zero fog density when fogEnabled is false"))
    {
        return false;
    }

    runtime.settings.fogEnabled = true;
    if (!CheckLevelFogEmission(runtime.settings, 0.04f / 64.0f,
                               "BuildEditorFrameParams must emit density / 64 when fogEnabled is true"))
    {
        return false;
    }

    return CheckLevelFogPersistenceAndUndo(doc, runtime.settings);
}

void AppendTestBoxMesh(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices,
                       const float bmin[3], const float bmax[3], const float frameCenter[3])
{
    static constexpr int kFaces[6][4] = {
        { 0, 2, 3, 1 }, { 4, 5, 7, 6 }, { 0, 1, 5, 4 },
        { 2, 6, 7, 3 }, { 0, 4, 6, 2 }, { 1, 3, 7, 5 },
    };
    static constexpr float kNormals[6][3] = {
        { -1, 0, 0 }, { 1, 0, 0 }, { 0, -1, 0 }, { 0, 1, 0 }, { 0, 0, -1 }, { 0, 0, 1 },
    };
    float corners[8][3] = {};
    for (int i = 0; i < 8; i++)
    {
        corners[i][0] = ((i & 1) ? bmax[0] : bmin[0]) - frameCenter[0];
        corners[i][1] = ((i & 2) ? bmax[1] : bmin[1]) - frameCenter[1];
        corners[i][2] = ((i & 4) ? bmax[2] : bmin[2]) - frameCenter[2];
    }
    for (int f = 0; f < 6; f++)
    {
        const uint32_t base = uint32_t(verts.size());
        for (int c = 0; c < 4; c++)
        {
            QrVertex v{};
            std::copy_n(corners[kFaces[f][c]], 3, v.position);
            std::copy_n(kNormals[f], 3, v.normal);
            v.texCoord[0] = (c == 1 || c == 2) ? 1.0f : 0.0f;
            v.texCoord[1] = (c >= 2) ? 1.0f : 0.0f;
            v.packedColor = 0xFFFFFFFFu;
            verts.push_back(v);
        }
        indices.push_back(base + 0);
        indices.push_back(base + 1);
        indices.push_back(base + 2);
        indices.push_back(base + 0);
        indices.push_back(base + 2);
        indices.push_back(base + 3);
    }
}

EditorPreviewModel MakeTestHumanMdl()
{
    EditorPreviewModel model;
    model.path = "progs/soldier.mdl";
    EditorTexture skin;
    skin.name = "progs/soldier.mdl:skin0";
    skin.width = 4;
    skin.height = 4;
    skin.rgba.assign(64, 200u);
    model.skins.push_back(skin);

    for (int f = 0; f < 2; f++)
    {
        EditorPreviewModelFrame frame;
        frame.name = (f == 0) ? "stand1" : "run1";
        frame.center[0] = (f == 0) ? 1.0f : 5.0f;
        frame.center[1] = (f == 0) ? 0.0f : -2.0f;
        frame.center[2] = (f == 0) ? 12.0f : 14.0f;
        frame.radius = 28.0f;

        const float dyArmR = (f == 1) ? 4.0f : 0.0f;
        const float torsoMin[3] = { -6.0f, -6.0f, 0.0f };
        const float torsoMax[3] = { 6.0f, 6.0f, 24.0f };
        const float armRMin[3] = { -3.0f, 4.0f + dyArmR, 12.0f };
        const float armRMax[3] = { 3.0f, 22.0f + dyArmR, 18.0f };
        const float armLMin[3] = { -3.0f, -22.0f, 12.0f };
        const float armLMax[3] = { 3.0f, -4.0f, 18.0f };

        AppendTestBoxMesh(frame.vertices, frame.indices, torsoMin, torsoMax, frame.center);
        AppendTestBoxMesh(frame.vertices, frame.indices, armRMin, armRMax, frame.center);
        AppendTestBoxMesh(frame.vertices, frame.indices, armLMin, armLMax, frame.center);
        model.frames.push_back(std::move(frame));
    }
    return model;
}

bool TestDismemberYamlRoundTrip()
{
    const EditorSessionPaths sp = BuildEditorSessionPaths("", "", "/tmp/quake/id1/maps/e1m1.bsp");
    if (!Check(sp.dismember == "/tmp/quake/id1/maps/qray.dismember.yaml", "dismember session path") ||
        !Check(sp.dismemberBackup == "/tmp/quake/id1/maps/qray.backup_dismember.yaml",
               "dismember backup path") ||
        !Check(sp.effects == "/tmp/quake/id1/maps/qray.effects.yaml", "entity effects session path") ||
        !Check(sp.effectsBackup == "/tmp/quake/id1/maps/qray.backup_effects.yaml",
               "entity effects backup path") ||
        !Check(sp.fxRecipes == "/tmp/quake/id1/maps/qray.fx_recipes.yaml",
               "fx recipes session path"))
    {
        return false;
    }

    EditorDismemberPreset preset;
    preset.modelName = "PROGS\\SOLDIER.MDL";
    preset.topologyHash = 0x1122334455667788ull;
    preset.tier = EditorDismemberTier::Normal;
    preset.refFrame = 0;

    EditorCutPlaneDef arm;
    arm.name = "arm_r";
    arm.parentPiece = 0;
    arm.kind = EditorCutKind::Limb;
    arm.zone = EditorCutZone::Upper;
    arm.pos[0] = 0.0f;
    arm.pos[1] = 10.0f;
    arm.pos[2] = 15.0f;
    arm.normal[0] = 0.0f;
    arm.normal[1] = 1.0f;
    arm.normal[2] = 0.0f;
    arm.halfSize[0] = 8.0f;
    arm.halfSize[1] = 7.0f;
    arm.depth = 20.0f;

    EditorCutPlaneDef gun;
    gun.name = "gun";
    gun.parentPiece = 1;
    gun.kind = EditorCutKind::Weapon;
    gun.zone = EditorCutZone::Auto;
    gun.pos[0] = 2.0f;
    gun.pos[1] = 18.0f;
    gun.pos[2] = 15.0f;
    gun.normal[0] = 0.0f;
    gun.normal[1] = 1.0f;
    gun.normal[2] = 0.0f;
    gun.halfSize[0] = 6.0f;
    gun.halfSize[1] = 6.0f;
    gun.depth = 12.0f;

    preset.cuts = { arm, gun };
    const std::string yaml = EditorDismemberDocument::FormatPresetsYaml({ preset });

    EditorDismemberDocument doc;
    doc.LoadFromText(yaml);
    const std::vector<EditorDismemberPreset> parsed = doc.ReadAll();
    if (!Check(parsed.size() == 1u, "parsed 1 preset"))
    {
        return false;
    }
    const EditorDismemberPreset &rp = parsed[0];
    return Check(rp.modelName == "progs/soldier.mdl", "normalized model name") &&
           Check(rp.topologyHash == 0x1122334455667788ull, "topology hash") &&
           Check(rp.tier == EditorDismemberTier::Normal, "tier roundtrip") &&
           Check(rp.cuts.size() == 2u, "2 cuts roundtrip") &&
           Check(rp.cuts[1].parentPiece == 1, "named parent roundtrip") &&
           Check(rp.cuts[1].kind == EditorCutKind::Weapon, "weapon kind roundtrip") &&
           Check(rp.cuts[0].zone == EditorCutZone::Upper, "upper zone roundtrip") &&
           Check(std::fabs(rp.cuts[0].halfSize[0] - 8.0f) < 0.05f, "halfSize roundtrip") &&
           Check(std::fabs(rp.cuts[0].depth - 20.0f) < 0.05f, "depth roundtrip");
}

bool TestBoundedPlaneSingleLimbAndCaps()
{
    const EditorPreviewModel model = MakeTestHumanMdl();
    EditorDismemberPreset preset;
    preset.modelName = "progs/soldier.mdl";
    preset.refFrame = 0;

    EditorCutPlaneDef cut;
    cut.name = "arm_r";
    cut.parentPiece = 0;
    cut.kind = EditorCutKind::Limb;
    cut.pos[0] = 0.0f;
    cut.pos[1] = 12.0f;
    cut.pos[2] = 15.0f;
    cut.normal[0] = 0.0f;
    cut.normal[1] = 1.0f;
    cut.normal[2] = 0.0f;
    cut.halfSize[0] = 8.0f;
    cut.halfSize[1] = 8.0f;
    cut.depth = 20.0f;
    preset.cuts.push_back(cut);

    EditorDismemberEvalResult eval0, eval1;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval0),
               "eval frame 0") ||
        !Check(EvaluateDismemberPreview(model, preset, 1, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval1),
               "eval frame 1"))
    {
        return false;
    }

    return Check(eval0.pieces.size() == 2u, "2 pieces (body + right arm)") &&
           Check(eval0.cutDetachedTris.size() == 1u && eval0.cutDetachedTris[0] > 0u,
                 "detached tris > 0") &&
           Check(eval0.pieces[0].capTriangleCount > 0u && eval0.pieces[1].capTriangleCount > 0u,
                 "both body and limb have ear-clipped meat caps") &&
           Check(eval0.pieces[1].refCentroid[1] > 10.0f,
                 "detached piece is +Y arm (opposite -Y arm stays on body)") &&
           Check(eval0.cutDetachedTris[0] == eval1.cutDetachedTris[0],
                 "ref_frame invariance across animated frame 1");
}

bool TestClickPickCutPlacement()
{
    const EditorPreviewModel model = MakeTestHumanMdl();
    EditorDismemberPreset emptyPreset;
    emptyPreset.modelName = "progs/soldier.mdl";
    emptyPreset.refFrame = 0;

    EditorDismemberEvalResult eval;
    if (!Check(EvaluateDismemberPreview(model, emptyPreset, 1, 0.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval),
               "eval un-cut frame 1"))
    {
        return false;
    }

    const float worldCenter[3] = { 0.0f, 0.0f, 0.0f };
    const float scale = 1.0f;
    const float rotation[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    const float rayOrigin[3] = { 100.0f, 19.0f - model.frames[1].center[1],
                                 15.0f - model.frames[1].center[2] };
    const float rayDir[3] = { -1.0f, 0.0f, 0.0f };

    const EditorModelRayHit hit =
        RaycastDismemberPieces(eval.pieces, worldCenter, scale, rotation, rayOrigin, rayDir);
    if (!Check(hit.hit, "ray hit +Y arm on frame 1") ||
        !Check(std::fabs(hit.refPoint[1] - 15.0f) < 0.1f, "recovered exact ref_frame Y=15"))
    {
        return false;
    }

    EditorCutPlaneDef autoCut;
    if (!Check(EstimateBoundedCutAtHit(model, 0, hit, 0, autoCut), "estimate cut at hit"))
    {
        return false;
    }

    emptyPreset.cuts.push_back(autoCut);
    EditorDismemberEvalResult sliced;
    return Check(EvaluateDismemberPreview(model, emptyPreset, 1, 0.0f,
                                          EditorDismemberPreviewZone::AllCuts, sliced),
                 "eval click-estimated cut") &&
           Check(!sliced.cutDetachedTris.empty() && sliced.cutDetachedTris[0] > 0u,
                 "click-estimated cut detaches limb triangles");
}

bool HasLeftFootOnConnectedPiece(const EditorSlicedPiece &pc)
{
    for (const auto &sm : pc.subMeshes)
    {
        for (const QrVertex &v : sm.vertices)
        {
            if (v.position[1] > 4.0f && v.position[2] < -15.0f)
            {
                return true;
            }
        }
    }
    return false;
}

bool ArmPieceHasSword(const EditorSlicedPiece &pc)
{
    for (const auto &sm : pc.subMeshes)
    {
        for (const QrVertex &v : sm.vertices)
        {
            if (v.position[1] < -19.0f)
            {
                return true;
            }
        }
    }
    return false;
}

EditorPreviewModel BuildConnectedHumanTestModel()
{
    EditorPreviewModel model;
    model.path = "progs/connected_human.mdl";
    EditorTexture skin;
    skin.name = "progs/connected_human.mdl:skin0";
    skin.width = 4;
    skin.height = 4;
    skin.rgba.assign(64, 200u);
    model.skins.push_back(skin);

    EditorPreviewModelFrame frame;
    frame.name = "stand";
    frame.radius = 28.0f;

    const float pelvis[2][3] = { { -4.0f, -4.0f, 0.0f }, { 4.0f, 4.0f, 12.0f } };
    const float hipL[2][3] = { { -4.0f, 4.0f, 0.0f }, { 4.0f, 10.0f, 8.0f } };
    const float legL[2][3] = { { -4.0f, 4.0f, -20.0f }, { 4.0f, 10.0f, 0.0f } };
    const float hipR[2][3] = { { -4.0f, -10.0f, 0.0f }, { 4.0f, -4.0f, 8.0f } };
    const float legR[2][3] = { { -4.0f, -10.0f, -20.0f }, { 4.0f, -4.0f, 0.0f } };
    const float chest[2][3] = { { -4.0f, -4.0f, 12.0f }, { 4.0f, 4.0f, 24.0f } };
    const float armL[2][3] = { { -4.0f, 4.0f, 12.0f }, { 4.0f, 16.0f, 20.0f } };
    const float armR[2][3] = { { -4.0f, -16.0f, 12.0f }, { 4.0f, -4.0f, 20.0f } };
    const float sword[2][3] = { { -2.0f, -20.0f, 13.0f }, { 2.0f, -17.5f, 22.0f } };

    AppendTestBoxMesh(frame.vertices, frame.indices, pelvis[0], pelvis[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, hipL[0], hipL[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, legL[0], legL[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, hipR[0], hipR[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, legR[0], legR[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, chest[0], chest[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, armL[0], armL[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, armR[0], armR[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, sword[0], sword[1], frame.center);
    model.frames.push_back(std::move(frame));
    return model;
}

bool VerifyFlippedAndArmSwordCuts(const EditorPreviewModel &model, EditorDismemberPreset preset,
                                   uint32_t expectedLegTris)
{
    float pitchPlus90[3] = {};
    PitchYawDegToNormal(90.0f, 35.0f, pitchPlus90);
    preset.cuts[0].normal[0] = pitchPlus90[0];
    preset.cuts[0].normal[1] = pitchPlus90[1];
    preset.cuts[0].normal[2] = pitchPlus90[2];
    EditorDismemberEvalResult evalUp;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalUp),
               "eval flipped +Z normal") ||
        !Check(evalUp.cutDetachedTris[0] == expectedLegTris,
               "flipped normal detaches exact same right leg") ||
        !Check(evalUp.pieces[1].refCentroid[1] < -4.0f, "flipped cut still detaches right leg") ||
        !Check(evalUp.pieces[1].explodeOffsetLocal[2] < 0.0f,
               "flipped explode still pushes leg outward (-Z)"))
    {
        return false;
    }

    EditorCutPlaneDef mirrored = preset.cuts[0];
    MirrorCutPlaneLeftRight(mirrored);
    if (!Check(mirrored.name == "limb_1", "MirrorCutPlaneLeftRight does not append _m"))
    {
        return false;
    }

    EditorCutPlaneDef cutArmR;
    cutArmR.name = "arm_r";
    cutArmR.parentPiece = 1; // intentionally wrong parent (legR)
    cutArmR.pos[0] = 0.0f;
    cutArmR.pos[1] = -10.0f;
    cutArmR.pos[2] = 16.0f;
    cutArmR.normal[0] = 0.0f;
    cutArmR.normal[1] = -1.0f;
    cutArmR.normal[2] = 0.0f;
    cutArmR.halfSize[0] = 5.5f;
    cutArmR.halfSize[1] = 5.5f;
    preset.cuts.push_back(cutArmR);

    EditorDismemberEvalResult evalArm;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalArm),
               "eval stale parent armR + floating sword") ||
        !Check(evalArm.pieces.size() == 3u, "body + legR + armR(with sword)"))
    {
        return false;
    }
    return Check(ArmPieceHasSword(evalArm.pieces[2]), "floating sword attached to severed right arm");
}

bool TestConnectedTwoLegsSingleLegCutAndFlipInvariance()
{
    const EditorPreviewModel model = BuildConnectedHumanTestModel();

    EditorDismemberPreset preset;
    preset.modelName = "progs/connected_human.mdl";
    preset.refFrame = 0;

    EditorCutPlaneDef cutLegR;
    cutLegR.name = "limb_1";
    cutLegR.parentPiece = 0;
    cutLegR.pos[0] = 0.0f;
    cutLegR.pos[1] = -7.0f;
    cutLegR.pos[2] = -10.0f;
    cutLegR.normal[0] = 0.0f;
    cutLegR.normal[1] = 0.0f;
    cutLegR.normal[2] = -1.0f;
    cutLegR.halfSize[0] = 5.5f;
    cutLegR.halfSize[1] = 5.5f;
    preset.cuts.push_back(cutLegR);

    EditorDismemberEvalResult evalDown;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalDown),
               "eval connected human legR -Z") ||
        !Check(evalDown.pieces.size() == 2u, "only 2 pieces (body+legL vs legR)") ||
        !Check(evalDown.cutDetachedTris[0] > 0u, "legR detached tris > 0"))
    {
        return false;
    }
    if (!Check(evalDown.pieces[1].refCentroid[1] < -4.0f, "detached piece is -Y right leg") ||
        !Check(HasLeftFootOnConnectedPiece(evalDown.pieces[0]),
               "left leg stays 100% intact on body") ||
        !Check(!HasLeftFootOnConnectedPiece(evalDown.pieces[1]),
               "left leg did not leak into right leg piece") ||
        !Check(!evalDown.cutSeamSegmentsLocal.empty() && !evalDown.cutSeamSegmentsLocal[0].empty(),
               "seam ring recorded for viewport"))
    {
        return false;
    }

    return VerifyFlippedAndArmSwordCuts(model, preset, evalDown.cutDetachedTris[0]);
}

bool NearVec3Eq(const float a[3], const float b[3])
{
    return Near(a[0], b[0]) && Near(a[1], b[1]) && Near(a[2], b[2]);
}

bool NearZeroVec3(const float a[3])
{
    return Near(a[0], 0.0f) && Near(a[1], 0.0f) && Near(a[2], 0.0f);
}

bool VerifyExplodedParentEdgeCases(const EditorPreviewModel &model, EditorDismemberPreset preset)
{
    EditorDismemberEvalResult evalZero;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 0.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalZero),
               "eval zero explode") ||
        !Check(NearZeroVec3(evalZero.cutVisualOffsetLocal[1].data()),
               "zero explode produces zero child cut visual offset"))
    {
        return false;
    }

    preset.cuts[1].pos[0] = 200.0f;
    EditorDismemberEvalResult evalMiss;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 14.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalMiss),
               "eval unsliced child cut") ||
        !Check(evalMiss.cutEffectiveParentPiece[1] == 1 &&
                   Near(evalMiss.cutVisualOffsetLocal[1][0],
                        evalMiss.pieces[1].explodeOffsetLocal[0]),
               "unsliced child cut must not snap visual offset back to body"))
    {
        return false;
    }

    preset.cuts[1].pos[0] = -1.0f;
    EditorDismemberEvalResult evalFallback;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 14.0f,
                                         EditorDismemberPreviewZone::AllCuts, evalFallback),
               "eval body-fallback cut") ||
        !Check(evalFallback.cutEffectiveParentPiece[1] == 0 &&
                   NearZeroVec3(evalFallback.cutVisualOffsetLocal[1].data()),
               "body-fallback cut reports body visual offset"))
    {
        return false;
    }
    return true;
}

bool TestDismemberExplodedParentCutVisualOffset()
{
    EditorPreviewModel model;
    model.path = "progs/chain_limb.mdl";
    EditorTexture skin;
    skin.name = "progs/chain_limb.mdl:skin0";
    skin.width = 4;
    skin.height = 4;
    skin.rgba.assign(64, 200u);
    model.skins.push_back(skin);

    EditorPreviewModelFrame frame;
    frame.name = "stand";
    frame.radius = 40.0f;

    const float body[2][3] = { { -6.0f, -6.0f, -6.0f }, { 4.0f, 6.0f, 6.0f } };
    const float upperLimb[2][3] = { { 4.0f, -3.0f, -3.0f }, { 20.0f, 3.0f, 3.0f } };
    const float lowerLimb[2][3] = { { 20.0f, -3.0f, -3.0f }, { 36.0f, 3.0f, 3.0f } };
    AppendTestBoxMesh(frame.vertices, frame.indices, body[0], body[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, upperLimb[0], upperLimb[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, lowerLimb[0], lowerLimb[1], frame.center);
    model.frames.push_back(std::move(frame));

    EditorDismemberPreset preset;
    preset.modelName = "progs/chain_limb.mdl";
    preset.refFrame = 0;

    EditorCutPlaneDef cut0;
    cut0.name = "limb_1";
    cut0.parentPiece = 0;
    cut0.pos[0] = 12.0f;
    cut0.pos[1] = 0.0f;
    cut0.pos[2] = 0.0f;
    cut0.normal[0] = 1.0f;
    cut0.normal[1] = 0.0f;
    cut0.normal[2] = 0.0f;
    cut0.halfSize[0] = 8.0f;
    cut0.halfSize[1] = 8.0f;

    EditorCutPlaneDef cut1 = cut0;
    cut1.name = "limb_2";
    cut1.parentPiece = 1;
    cut1.pos[0] = 28.0f;
    preset.cuts = { cut0, cut1 };

    EditorDismemberEvalResult eval;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 14.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval),
               "eval hierarchical exploded cuts") ||
        !Check(eval.pieces.size() == 3u && eval.cutEffectiveParentPiece.size() == 2u &&
                   eval.cutVisualOffsetLocal.size() == 2u,
               "exploded eval piece and visual offset counts") ||
        !Check(eval.cutEffectiveParentPiece[0] == 0 && eval.cutEffectiveParentPiece[1] == 1,
               "cutEffectiveParentPiece tracks parent piece 1 for child cut"))
    {
        return false;
    }

    const float *p1Off = eval.pieces[1].explodeOffsetLocal;
    const float p1Len = std::sqrt(p1Off[0] * p1Off[0] + p1Off[1] * p1Off[1] + p1Off[2] * p1Off[2]);
    if (!Check(p1Len > 10.0f, "parent piece 1 must explode outward") ||
        !Check(NearZeroVec3(eval.cutVisualOffsetLocal[0].data()),
               "root cut 0 must stay at zero parent offset") ||
        !Check(NearVec3Eq(eval.cutVisualOffsetLocal[1].data(), p1Off),
               "child cut 1 visual offset must equal shifted parent piece explodeOffsetLocal"))
    {
        return false;
    }
    return VerifyExplodedParentEdgeCases(model, preset);
}

float TestDot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

bool CheckRightHandedOrthonormal(const float axes[3][3], const char *msg)
{
    const float cx[3] = {
        axes[0][1] * axes[1][2] - axes[0][2] * axes[1][1],
        axes[0][2] * axes[1][0] - axes[0][0] * axes[1][2],
        axes[0][0] * axes[1][1] - axes[0][1] * axes[1][0],
    };
    return Check(Near(TestDot3(axes[0], axes[0]), 1.0f, 1e-4f) &&
                     Near(TestDot3(axes[1], axes[1]), 1.0f, 1e-4f) &&
                     Near(TestDot3(axes[2], axes[2]), 1.0f, 1e-4f) &&
                     Near(TestDot3(axes[0], axes[1]), 0.0f, 1e-4f) &&
                     Near(TestDot3(axes[0], axes[2]), 0.0f, 1e-4f) &&
                     Near(TestDot3(axes[1], axes[2]), 0.0f, 1e-4f) &&
                     TestDot3(cx, axes[2]) > 0.99f,
                 msg);
}

bool VerifyGizmoBases()
{
    float axes[3][3] = {};
    const float nUp[3] = { 0.0f, 0.0f, 1.0f };
    EditorTransformGizmo::BuildNormalBasis(nUp, axes);
    if (!CheckRightHandedOrthonormal(axes, "BuildNormalBasis +Z orthonormal right-handed"))
    {
        return false;
    }
    const float nDown[3] = { 0.0f, 0.0f, -1.0f };
    EditorTransformGizmo::BuildNormalBasis(nDown, axes);
    if (!CheckRightHandedOrthonormal(axes, "BuildNormalBasis -Z orthonormal right-handed"))
    {
        return false;
    }
    const float nTilt[3] = { 0.26f, -0.88f, 0.39f };
    EditorTransformGizmo::BuildNormalBasis(nTilt, axes);
    if (!CheckRightHandedOrthonormal(axes, "BuildNormalBasis tilted orthonormal right-handed"))
    {
        return false;
    }
    const float spotDir[3] = { 0.0f, 2.0f, 0.0f };
    EditorTransformGizmo::BuildSpotBasis(true, spotDir, axes);
    return Check(Near(axes[0][0], 0.0f) && Near(axes[0][1], 1.0f) && Near(axes[1][0], -1.0f) &&
                     Near(axes[1][1], 0.0f) && Near(axes[2][2], 1.0f),
                 "BuildSpotBasis aligns local X/Y horizontally with spot direction");
}

bool VerifyGizmoCenterAndArrowDrag(const EditorCameraBasis &cam, EditorTransformGizmo &gizmo)
{
    EditorGizmoPose pose;
    EditorGizmoConfig cfg;
    cfg.arrowLength = 2.5f;
    cfg.centerGrabPixels = 10.0f;
    cfg.snapTranslationToInt = false;
    cfg.rotationArcMask = uint8_t((1u << 1) | (1u << 2));

    const EditorGizmoHit centerHit = gizmo.HitTest(cam, pose, cfg, 642.0f, 360.0f);
    if (!Check(centerHit.part == EditorGizmoPart::Center, "Center hit when centerGrabPixels > 0"))
    {
        return false;
    }

    cfg.centerGrabPixels = 0.0f;
    float ox = 0.0f, oy = 0.0f, tx = 0.0f, ty = 0.0f;
    const float tipXWorld[3] = { cfg.arrowLength, 0.0f, 0.0f };
    if (!Check(EditorTransformGizmo::ProjectWorldPoint(cam, pose.origin, ox, oy) &&
                   EditorTransformGizmo::ProjectWorldPoint(cam, tipXWorld, tx, ty),
               "ProjectWorldPoint origin and X arrow tip"))
    {
        return false;
    }

    const float midX = 0.5f * (ox + tx);
    const float midY = 0.5f * (oy + ty);
    if (!Check(gizmo.BeginDrag(cam, pose, cfg, midX, midY), "BeginDrag on X arrow") ||
        !Check(gizmo.IsDragging() && !gizmo.IsDraggingRotation() && gizmo.DragAxis() == 0,
               "Axis drag state matches X arrow"))
    {
        return false;
    }
    float deltaWorld[3] = {};
    if (!Check(gizmo.ComputeDragTranslationWorld(midX + (tx - ox), midY + (ty - oy), deltaWorld) &&
                   Near(deltaWorld[0], cfg.arrowLength, 1e-2f) && Near(deltaWorld[1], 0.0f, 1e-3f),
               "ComputeDragTranslationWorld unsnapped full arrow move"))
    {
        return false;
    }
    gizmo.EndDrag();

    cfg.snapTranslationToInt = true;
    if (!Check(gizmo.BeginDrag(cam, pose, cfg, midX, midY) &&
                   gizmo.ComputeDragTranslationWorld(midX + (tx - ox), midY + (ty - oy),
                                                     deltaWorld) &&
                   Near(deltaWorld[0], 3.0f, 1e-4f),
               "ComputeDragTranslationWorld integer snapping rounds to 3"))
    {
        return false;
    }
    gizmo.EndDrag();
    return true;
}

bool VerifyGizmoArcAndRingRotation(const EditorCameraBasis &cam, EditorTransformGizmo &gizmo)
{
    EditorGizmoPose pose;
    EditorGizmoConfig cfg;
    cfg.arrowLength = 2.5f;
    cfg.centerGrabPixels = 0.0f;
    cfg.rotationArcMask = uint8_t((1u << 1) | (1u << 2));

    const float arcRadius = cfg.arrowLength * cfg.arcRadiusScale;
    const float arcPt[3] = { arcRadius * std::cos(2.3561945f), arcRadius * std::sin(2.3561945f),
                             0.0f };
    float ax = 0.0f, ay = 0.0f;
    const float startDir[3] = { 1.0f, 0.0f, 0.0f };
    if (!Check(EditorTransformGizmo::ProjectWorldPoint(cam, arcPt, ax, ay),
               "Project rotation arc point") ||
        !Check(gizmo.BeginDrag(cam, pose, cfg, ax, ay, startDir),
               "BeginDrag on Z rotation arc") ||
        !Check(gizmo.IsDraggingRotation() && gizmo.DragAxis() == 2,
               "RotateArc drag state matches Z arc"))
    {
        return false;
    }
    float rotDir[3] = {};
    if (!Check(gizmo.ComputeDragDirectionWorld(cam.forward, ax - 90.0f, ay, rotDir) &&
                   Near(rotDir[0], std::cos(45.0f * 3.14159265f / 180.0f), 1e-3f) &&
                   Near(rotDir[1], std::sin(45.0f * 3.14159265f / 180.0f), 1e-3f) &&
                   Near(rotDir[2], 0.0f, 1e-4f),
               "ComputeDragDirectionWorld edge-on tangent drag rotates unit direction by +45 deg around Z"))
    {
        return false;
    }
    gizmo.EndDrag();

    EditorCameraBasis topCam;
    topCam.origin[2] = 30.0f;
    topCam.forward[2] = -1.0f;
    topCam.right[0] = 1.0f;
    topCam.up[1] = 1.0f;
    topCam.tanHalfFovX = 1.0f;
    topCam.tanHalfFovY = 0.5625f;
    topCam.viewportWidth = 1280.0f;
    topCam.viewportHeight = 720.0f;
    cfg.rotationArcMask = uint8_t((1u << 0) | (1u << 1) | (1u << 2));

    const float topArcPt[3] = { arcRadius * 0.70710678f, arcRadius * 0.70710678f, 0.0f };
    float tax = 0.0f, tay = 0.0f, oxTop = 0.0f, oyTop = 0.0f;
    if (!Check(EditorTransformGizmo::ProjectWorldPoint(topCam, pose.origin, oxTop, oyTop) &&
                   EditorTransformGizmo::ProjectWorldPoint(topCam, topArcPt, tax, tay) &&
                   gizmo.BeginDrag(topCam, pose, cfg, tax, tay, startDir),
               "BeginDrag on face-on Z rotation ring"))
    {
        return false;
    }
    const float sPx = tax - oxTop;
    float deg = 0.0f;
    const float quadSteps[5][3] = {
        { oxTop - sPx, oyTop - sPx, 90.0f },  { oxTop - sPx, oyTop + sPx, 180.0f },
        { oxTop + sPx, oyTop + sPx, 270.0f }, { oxTop + sPx, oyTop - sPx, 360.0f },
        { oxTop - sPx, oyTop - sPx, 450.0f },
    };
    for (int qi = 0; qi < 5; qi++)
    {
        if (!Check(gizmo.ComputeDragRotationDegrees(quadSteps[qi][0], quadSteps[qi][1], deg) &&
                       Near(deg, quadSteps[qi][2], 0.25f),
                   "Face-on circular ring drag tracks continuous 0..450 deg rotation"))
        {
            return false;
        }
    }
    gizmo.EndDrag();
    return true;
}

EditorCameraBasis MakeEntityFxTestCamera()
{
    EditorCameraBasis cam;
    cam.origin[0] = 5.0f;
    cam.origin[1] = -25.0f;
    cam.origin[2] = 8.0f;
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 0.5625f;
    cam.viewportWidth = 1280.0f;
    cam.viewportHeight = 720.0f;
    return cam;
}

bool VerifyEntityFxGizmoScreenRelative(const EditorCameraBasis &cam)
{
    const float viewHeights[3] = { 720.0f, 1080.0f, 2160.0f };
    const float depths[3] = { 11.0f, 25.0f, 80.0f };
    for (float vh : viewHeights)
    {
        EditorCameraBasis c = cam;
        c.viewportHeight = vh;
        c.viewportWidth = vh * (16.0f / 9.0f);
        c.tanHalfFovX = c.tanHalfFovY * (c.viewportWidth / c.viewportHeight);
        const float expectedPx = (0.5f * 200.0f) / 1.15f;
        for (float depth : depths)
        {
            const float pt[3] = {
                c.origin[0] + c.forward[0] * depth,
                c.origin[1] + c.forward[1] * depth,
                c.origin[2] + c.forward[2] * depth,
            };
            const float arrowLen = ComputeEntityFxGizmoArrowLength(c, pt);
            const float tip[3] = {
                pt[0] + c.right[0] * arrowLen,
                pt[1] + c.right[1] * arrowLen,
                pt[2] + c.right[2] * arrowLen,
            };
            float x0 = 0.0f;
            float y0 = 0.0f;
            float x1 = 0.0f;
            float y1 = 0.0f;
            if (!Check(EditorTransformGizmo::ProjectWorldPoint(c, pt, x0, y0) &&
                           EditorTransformGizmo::ProjectWorldPoint(c, tip, x1, y1),
                       "gizmo screen-relative points project"))
            {
                return false;
            }
            const float px = std::hypot(x1 - x0, y1 - y0);
            if (!Check(Near(px, expectedPx, 0.5f),
                       "gizmo arrow projects to viewport-relative pixel length"))
            {
                return false;
            }
        }
    }
    return true;
}

bool VerifyEntityFxRuntimeMatchesPose(const EntityFxPreviewFrame &frame,
                                      const qray::fx::EffectBinding &binding,
                                      const qray::fx::EffectSlot &slot,
                                      const EntityFxSlotWorldPose &slotPose)
{
    qray::fx::EntityEffectsDocument doc;
    doc.bindings.push_back(binding);
    doc.bindings[0].slots = { slot };
    qray::fx::EntityEffectsRuntime rt;
    rt.SetDocument(doc);
    rt.SetVisualScale(frame.visualScale);
    rt.SeedRandom(11u);
    qray::fx::EntityObservation obs = {};
    obs.instanceId = 1;
    obs.classname = "rocket";
    for (int a = 0; a < 3; ++a)
    {
        obs.origin[a] = frame.entityOriginUnits[a] / kEditorUnitsPerMeter;
        obs.forward[a] = frame.forward[a];
        obs.left[a] = frame.left[a];
        obs.up[a] = frame.up[a];
        obs.surfaceNormal[a] = frame.forward[a];
    }
    obs.simulatedTravelMeters = 0.0f;
    const float camMeters[3] = { 0, 0, 0 };
    rt.Step(0.0, 0.016f, false, camMeters, &obs, 1);
    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.CollectGpuEmitters(emitters, fields);
    if (!Check(emitters.size() == 1u, "runtime emitted one preview GPU emitter"))
    {
        return false;
    }
    const QrParticleEmitterInfo &em = emitters[0];
    for (int a = 0; a < 3; ++a)
    {
        if (!Check(Near(em.burst.origin.data[a] * kEditorUnitsPerMeter, slotPose.originUnits[a],
                        1e-2f),
                   "runtime emitter origin matches gizmo/overlay slot pose") ||
            !Check(Near(em.burst.direction.data[a], slotPose.dirWorld[a], 1e-3f),
                   "runtime emitter direction matches gizmo/overlay slot dir"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyEntityFxPreviewCoordinateRoundTrip(const EditorCameraBasis &cam)
{
    float rot[3][3] = {};
    ComputeEntityFxOrbitRotation(cam, 0.65f, 0.25f, rot);
    const float frameCenter[3] = { 0.2f, -0.1f, 0.35f };
    const float worldCenter[3] = { 8.0f, 2.0f, 10.0f };
    const float motionOffset[3] = { 0.5f, 0.0f, -0.25f };
    const float modelScale = 0.25f;
    const EntityFxPreviewFrame frame =
        BuildEntityFxPreviewFrame(worldCenter, modelScale, rot, frameCenter, motionOffset, true);
    for (int a = 0; a < 3; ++a)
    {
        const float rotatedCenter = rot[a][0] * frameCenter[0] + rot[a][1] * frameCenter[1] +
                                    rot[a][2] * frameCenter[2];
        const float expected = worldCenter[a] + motionOffset[a] - modelScale * rotatedCenter;
        if (!Check(Near(frame.entityOriginUnits[a], expected, 1e-4f),
                   "entity origin removes rotated frame.center at visualScale"))
        {
            return false;
        }
    }

    qray::fx::EffectBinding binding;
    binding.name = "rocket_fx";
    binding.matchType = qray::fx::EffectMatchType::Classname;
    binding.match = "rocket";
    binding.scale = 1.5f;
    qray::fx::EffectSlot slot =
        qray::fx::MakeDefaultEffectSlot(qray::fx::EffectSlotType::GpuParticles);
    slot.offset[0] = 0.4f;
    slot.offset[1] = -0.3f;
    slot.offset[2] = 0.2f;
    slot.offsetSpace = qray::fx::EffectOffsetSpace::Local;
    slot.direction[0] = 0.2f;
    slot.direction[1] = 0.9f;
    slot.direction[2] = -0.3f;
    slot.directionMode = qray::fx::EffectDirectionMode::Local;

    const EntityFxSlotWorldPose slotPose =
        ComputeEntityFxSlotWorldPose(frame, binding, slot, nullptr);
    if (!VerifyEntityFxRuntimeMatchesPose(frame, binding, slot, slotPose))
    {
        return false;
    }

    const float deltaWorld[3] = {
        frame.forward[0] * 100.0f,
        frame.forward[1] * 100.0f,
        frame.forward[2] * 100.0f,
    };
    float deltaLocal[3] = {};
    RotateEntityFxWorldToLocal(frame.rotation, deltaWorld, deltaLocal);
    const float invDenom = 1.0f / (binding.scale * frame.visualScale * kEditorUnitsPerMeter);
    qray::fx::EffectSlot moved = slot;
    for (int a = 0; a < 3; ++a)
    {
        moved.offset[a] += deltaLocal[a] * invDenom;
    }
    const EntityFxSlotWorldPose movedPose =
        ComputeEntityFxSlotWorldPose(frame, binding, moved, nullptr);
    for (int a = 0; a < 3; ++a)
    {
        if (!Check(Near(movedPose.originUnits[a],
                        slotPose.originUnits[a] + 100.0f * frame.forward[a], 1e-3f),
                   "local-space gizmo drag maps back to exact real-meter offset"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyMultiFramePreviewScaleStability(const EditorCameraBasis &cam)
{
    EditorPreviewModel model;
    model.frames.resize(2);
    model.frames[0].radius = 10.0f;
    model.frames[0].center[0] = 1.0f;
    model.frames[1].radius = 22.0f;
    model.frames[1].center[0] = 2.5f;

    const float stableRadius = ComputeStablePreviewModelRadius(model);
    if (!Check(Near(stableRadius, 22.0f, 1e-4f),
               "multi-frame preview uses max radius across all frames"))
    {
        return false;
    }

    float rot[3][3] = {};
    ComputeEntityFxOrbitRotation(cam, 0.4f, 0.1f, rot);
    const float worldCenter[3] = { 8.0f, 2.0f, 10.0f };
    const float zeroOffset[3] = {};
    const float scale = 6.5f / stableRadius;
    const EntityFxPreviewFrame f0 =
        BuildEntityFxPreviewFrame(worldCenter, scale, rot, model.frames[0].center, zeroOffset, true);
    const EntityFxPreviewFrame f1 =
        BuildEntityFxPreviewFrame(worldCenter, scale, rot, model.frames[1].center, zeroOffset, true);

    return Check(Near(f0.visualScale, f1.visualScale, 1e-6f),
                 "multi-frame animation keeps visualScale constant across frames");
}

bool TestEntityFxPreviewCoordinateBinding()
{
    const EditorCameraBasis cam = MakeEntityFxTestCamera();
    return VerifyEntityFxGizmoScreenRelative(cam) &&
           VerifyEntityFxPreviewCoordinateRoundTrip(cam) &&
           VerifyMultiFramePreviewScaleStability(cam);
}

bool TestSharedEditorTransformGizmo()
{
    if (!VerifyGizmoBases())
    {
        return false;
    }
    EditorCameraBasis cam;
    cam.origin[1] = -30.0f;
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;
    cam.tanHalfFovX = 1.0f;
    cam.tanHalfFovY = 0.5625f;
    cam.viewportWidth = 1280.0f;
    cam.viewportHeight = 720.0f;

    EditorTransformGizmo gizmo;
    if (!VerifyGizmoCenterAndArrowDrag(cam, gizmo) || !VerifyGizmoArcAndRingRotation(cam, gizmo))
    {
        return false;
    }

    EditorGizmoPose pose;
    EditorGizmoConfig cfg;
    cfg.arrowLength = 2.5f;
    cfg.centerGrabPixels = 0.0f;
    cfg.rotationArcMask = uint8_t((1u << 0) | (1u << 1) | (1u << 2));
    const std::string logStr = gizmo.FormatAxesLog(cam, pose, cfg);
    return Check(logStr.find(" 0 640,360 ") != std::string::npos,
                 "FormatAxesLog formats origin and axis tips");
}

bool VerifyEulerRoundTrips()
{
    float u[3] = {}, v[3] = {}, n[3] = {};
    const float zeroRot[3] = { 0.0f, 0.0f, 0.0f };
    EulerXYZDegToBasis(zeroRot, u, v, n);
    if (!Check(Near(u[0], 1.0f, 1e-4f) && Near(v[1], 1.0f, 1e-4f) && Near(n[2], 1.0f, 1e-4f),
               "Identity rot (0,0,0) forms horizontal +Z plane with u=+X, v=+Y"))
    {
        return false;
    }

    const float cases[][3] = {
        { 0.0f, 0.0f, 0.0f },   { 90.0f, 0.0f, 0.0f },  { 180.0f, 0.0f, 0.0f },
        { 0.0f, 90.0f, 0.0f },  { 0.0f, 270.0f, 0.0f }, { 35.0f, 120.0f, 245.0f },
        { 315.0f, 15.0f, 195.0f },
    };
    for (const auto &rotIn : cases)
    {
        float u0[3] = {}, v0[3] = {}, n0[3] = {}, extracted[3] = {};
        EulerXYZDegToBasis(rotIn, u0, v0, n0);
        BasisToEulerXYZDeg(u0, v0, n0, extracted);
        for (int a = 0; a < 3; a++)
        {
            if (!Check(extracted[a] >= 0.0f && extracted[a] < 360.0f,
                       "BasisToEulerXYZDeg wraps into [0, 360)"))
            {
                return false;
            }
        }
        float u1[3] = {}, v1[3] = {}, n1[3] = {};
        EulerXYZDegToBasis(extracted, u1, v1, n1);
        for (int k = 0; k < 3; k++)
        {
            if (!Check(Near(u0[k], u1[k], 1e-3f) && Near(v0[k], v1[k], 1e-3f) &&
                           Near(n0[k], n1[k], 1e-3f),
                       "EulerXYZDegToBasis/BasisToEulerXYZDeg round-trips orthonormal basis"))
            {
                return false;
            }
        }
    }

    const float refRot[3] = { 15.0f, 85.0f, 40.0f };
    const float past90[3] = { 15.0f, 95.0f, 40.0f };
    EulerXYZDegToBasis(past90, u, v, n);
    float contRot[3] = {};
    BasisToEulerXYZDeg(u, v, n, contRot, refRot);
    return Check(Near(contRot[0], 15.0f, 0.1f) && Near(contRot[1], 95.0f, 0.1f) &&
                     Near(contRot[2], 40.0f, 0.1f),
                 "BasisToEulerXYZDeg preserves continuous branch across Y=90 deg");
}

bool VerifyMirroredCutBasis()
{
    EditorCutPlaneDef origCut;
    origCut.pos[1] = 8.0f;
    origCut.rotDeg[0] = 25.0f;
    origCut.rotDeg[1] = 140.0f;
    origCut.rotDeg[2] = 65.0f;
    SyncCutNormalFromRot(origCut);
    const float origN[3] = { origCut.normal[0], origCut.normal[1], origCut.normal[2] };
    EditorCutPlaneDef mir = origCut;
    MirrorCutPlaneLeftRight(mir);
    float mu[3] = {}, mv[3] = {}, mn[3] = {};
    ComputeCutPlaneBasis(mir, mu, mv, mn);
    const float crossCheck[3] = {
        mu[1] * mv[2] - mu[2] * mv[1],
        mu[2] * mv[0] - mu[0] * mv[2],
        mu[0] * mv[1] - mu[1] * mv[0],
    };
    return Check(Near(mir.pos[1], -8.0f, 1e-4f) && Near(mn[0], origN[0], 1e-4f) &&
                     Near(mn[1], -origN[1], 1e-4f) && Near(mn[2], origN[2], 1e-4f) &&
                     Near(crossCheck[0], mn[0], 1e-4f) && Near(crossCheck[1], mn[1], 1e-4f) &&
                     Near(crossCheck[2], mn[2], 1e-4f),
                 "MirrorCutPlaneLeftRight keeps right-handed orthonormal mirrored basis");
}

bool VerifyLegacyAndRolledYamlRoundTrip()
{
    const std::string legacyYaml =
        "version: 1\n"
        "models:\n"
        "  \"progs/test_compat.mdl#0000000000000000\":\n"
        "    model: \"progs/test_compat.mdl\"\n"
        "    tier: auto\n"
        "    ref_frame: 0\n"
        "    cuts:\n"
        "      - name: \"legacy\"\n"
        "        pos: [0.0, 0.0, 12.0]\n"
        "        normal: [0.6, 0.0, 0.8]\n"
        "        size: [16.0, 8.0]\n"
        "        depth: 16.0\n";
    EditorDismemberDocument doc;
    if (!Check(doc.LoadFromText(legacyYaml), "Load legacy YAML without rot"))
    {
        return false;
    }
    std::vector<EditorDismemberPreset> presets = doc.ReadAll();
    if (!Check(presets.size() == 1u && presets[0].cuts.size() == 1u && !presets[0].cuts[0].hasRot,
               "Legacy preset cut keeps hasRot=false"))
    {
        return false;
    }
    float legU[3] = {}, legV[3] = {}, u[3] = {}, v[3] = {}, n[3] = {};
    ComputeCutBasisVectors(presets[0].cuts[0].normal, legU, legV);
    ComputeCutPlaneBasis(presets[0].cuts[0], u, v, n);
    if (!Check(Near(u[0], legU[0], 1e-4f) && Near(u[1], legU[1], 1e-4f) &&
                   Near(v[2], legV[2], 1e-4f),
               "Legacy preset without rot computes exact legacy card basis"))
    {
        return false;
    }

    EditorCutPlaneDef rolledCut;
    rolledCut.name = "rolled";
    rolledCut.rotDeg[2] = 45.0f;
    SyncCutNormalFromRot(rolledCut);
    presets[0].cuts.push_back(rolledCut);

    const std::string formatted = EditorDismemberDocument::FormatPresetsYaml(presets);
    EditorDismemberDocument docReload;
    if (!Check(docReload.LoadFromText(formatted), "Reload formatted YAML with rot"))
    {
        return false;
    }
    const std::vector<EditorDismemberPreset> reloaded = docReload.ReadAll();
    return Check(reloaded.size() == 1u && reloaded[0].cuts.size() == 2u &&
                     !reloaded[0].cuts[0].hasRot && reloaded[0].cuts[1].hasRot &&
                     Near(reloaded[0].cuts[1].rotDeg[2], 45.0f, 0.05f),
                 "YAML round-trip preserves rot on rotated cuts while leaving legacy untouched");
}

bool TestCutPlaneEuler3AxisAndBackwardCompat()
{
    return VerifyEulerRoundTrips() && VerifyMirroredCutBasis() &&
           VerifyLegacyAndRolledYamlRoundTrip();
}

bool VerifyHangingArmCutSequence(const EditorPreviewModel &model, const EditorDismemberPreset &preset)
{
    EditorDismemberEvalResult eval;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 14.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval),
               "eval hanging arm cut sequence") ||
        !Check(eval.pieces.size() == 4u, "expected body + waist + armR + armL") ||
        !Check(eval.pieces[0].refCentroid[2] > 10.0f &&
                   std::fabs(eval.pieces[0].refCentroid[1]) < 2.0f &&
                   NearZeroVec3(eval.pieces[0].explodeOffsetLocal),
               "torso stays body (piece 0) with zero explode offset") ||
        !Check(eval.pieces[3].refCentroid[1] > 4.0f &&
                   eval.pieces[3].surfaceTriangleCount < eval.pieces[0].surfaceTriangleCount,
               "left arm detaches as smaller limb while keeping torso as body") ||
        !Check(eval.cutEffectiveParentPiece[1] == 0 && eval.cutEffectiveParentPiece[2] == 0 &&
                   Near(eval.cutVisualOffsetLocal[1][1], 0.0f) &&
                   Near(eval.cutVisualOffsetLocal[2][1], 0.0f),
               "both arm cuts remain anchored at zero body offset"))
    {
        return false;
    }
    return true;
}

bool TestRootBodyHangingArmCutKeepsLargerTorso()
{
    EditorPreviewModel model;
    model.path = "progs/hanging_arm_human.mdl";
    EditorTexture skin;
    skin.name = "progs/hanging_arm_human.mdl:skin0";
    skin.width = 4;
    skin.height = 4;
    skin.rgba.assign(64, 200u);
    model.skins.push_back(skin);

    EditorPreviewModelFrame frame;
    frame.name = "stand";
    frame.radius = 32.0f;

    const float legs[2][3] = { { -3.0f, -4.0f, -28.0f }, { 3.0f, 4.0f, 7.0f } };
    const float torso[2][3] = { { -3.0f, -4.0f, 7.0f }, { 3.0f, 4.0f, 22.0f } };
    const float rShoulder[2][3] = { { -3.0f, -8.0f, 7.0f }, { 3.0f, -4.0f, 20.0f } };
    const float rForearm[2][3] = { { -3.0f, -8.0f, 1.0f }, { 3.0f, -6.0f, 7.0f } };
    const float lShoulder[2][3] = { { -3.0f, 4.0f, 7.0f }, { 3.0f, 8.0f, 20.0f } };
    const float lForearm[2][3] = { { -3.0f, 6.0f, 1.0f }, { 3.0f, 8.0f, 7.0f } };
    AppendTestBoxMesh(frame.vertices, frame.indices, legs[0], legs[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, torso[0], torso[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, rShoulder[0], rShoulder[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, rForearm[0], rForearm[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, lShoulder[0], lShoulder[1], frame.center);
    AppendTestBoxMesh(frame.vertices, frame.indices, lForearm[0], lForearm[1], frame.center);
    model.frames.push_back(std::move(frame));

    EditorDismemberPreset preset;
    preset.modelName = "progs/hanging_arm_human.mdl";
    preset.refFrame = 0;

    EditorCutPlaneDef cutWaist;
    cutWaist.name = "limb_1";
    cutWaist.parentPiece = 0;
    cutWaist.pos[0] = 0.0f;
    cutWaist.pos[1] = 0.0f;
    cutWaist.pos[2] = 6.5f;
    cutWaist.normal[0] = 0.0f;
    cutWaist.normal[1] = 0.0f;
    cutWaist.normal[2] = -1.0f;
    cutWaist.halfSize[0] = 5.0f;
    cutWaist.halfSize[1] = 5.0f;

    EditorCutPlaneDef cutArmR = cutWaist;
    cutArmR.name = "limb_2";
    cutArmR.pos[0] = 0.0f;
    cutArmR.pos[1] = -4.5f;
    cutArmR.pos[2] = 13.5f;
    cutArmR.normal[0] = 0.0f;
    cutArmR.normal[1] = -1.0f;
    cutArmR.normal[2] = 0.0f;
    cutArmR.halfSize[0] = 5.0f;
    cutArmR.halfSize[1] = 8.0f;

    EditorCutPlaneDef cutArmL = cutArmR;
    cutArmL.name = "limb_3";
    cutArmL.pos[1] = 4.5f;
    cutArmL.normal[1] = 1.0f;

    preset.cuts = { cutWaist, cutArmR, cutArmL };

    const float nudgeYs[3] = { 4.3f, 4.5f, 4.7f };
    const float signNs[2] = { 1.0f, -1.0f };
    for (float ny : nudgeYs)
    {
        for (float sn : signNs)
        {
            preset.cuts[2].pos[1] = ny;
            preset.cuts[2].normal[1] = sn;
            if (!VerifyHangingArmCutSequence(model, preset))
            {
                return false;
            }
        }
    }
    return true;
}

bool CheckClipboardCut0(const EditorCutPlaneDef &cut0)
{
    if (!Check(cut0.hasRot && Near(cut0.rotDeg[0], 15.0f, 0.05f) &&
                   Near(cut0.rotDeg[1], 310.0f, 0.05f) &&
                   Near(cut0.rotDeg[2], 42.0f, 0.05f) &&
                   cut0.kind == EditorCutKind::Weapon && cut0.zone == EditorCutZone::Upper,
               "Pasted preset preserves rotated cut orientation and flags"))
    {
        return false;
    }
    return Check(Near(cut0.pos[0], 3.5f) && Near(cut0.halfSize[1], 11.5f) &&
                     Near(cut0.depth, 28.0f),
                 "Pasted preset preserves cut[0] geometry bounds cleanly");
}

bool CheckClipboardCut1(const EditorCutPlaneDef &cut1)
{
    return Check(cut1.parentPiece == 1 && !cut1.hasRot && Near(cut1.normal[0], 0.6f, 1e-4f) &&
                     Near(cut1.normal[2], 0.8f, 1e-4f),
                 "Pasted preset preserves legacy cut[1] orientation cleanly");
}

bool CheckClipboardPresetFields(const EditorDismemberPreset &dst)
{
    if (!Check(dst.modelName == "progs/dog_explosive.mdl" &&
                   dst.topologyHash == 0x123456789abcdef0ULL &&
                   dst.tier == EditorDismemberTier::Large && dst.refFrame == 40 &&
                   dst.cuts.size() == 2u,
               "Pasted preset keeps target identity, copies tier, and clamps refFrame"))
    {
        return false;
    }
    return CheckClipboardCut0(dst.cuts[0]) && CheckClipboardCut1(dst.cuts[1]);
}

bool CheckClipboardYamlAndCap(const EditorDismemberPreset &src, const EditorDismemberPreset &dst,
                              const EditorCutPlaneDef &cut1)
{
    const std::string yamlText = EditorDismemberDocument::FormatPresetsYaml({ src, dst });
    EditorDismemberDocument reloadDoc;
    if (!Check(reloadDoc.LoadFromText(yamlText), "Reload YAML with source and pasted presets"))
    {
        return false;
    }
    const std::vector<EditorDismemberPreset> reloaded = reloadDoc.ReadAll();
    if (!Check(reloaded.size() == 2u && reloaded[0].modelName == "progs/dog.mdl" &&
                   reloaded[1].modelName == "progs/dog_explosive.mdl" &&
                   reloaded[1].cuts.size() == 2u && reloaded[1].cuts[0].hasRot &&
                   !reloaded[1].cuts[1].hasRot &&
                   Near(reloaded[1].cuts[0].rotDeg[2], 42.0f, 0.05f),
               "YAML round-trip preserves copied preset on destination model"))
    {
        return false;
    }

    EditorDismemberPreset oversized = src;
    oversized.cuts.clear();
    for (size_t i = 0; i < kEditorMaxCutPlanes + 4u; i++)
    {
        EditorCutPlaneDef c = cut1;
        c.name = "c_" + std::to_string(i);
        c.parentPiece = int32_t(i + 5u);
        oversized.cuts.push_back(c);
    }
    EditorDismemberPreset cappedTarget;
    cappedTarget.modelName = "progs/capped.mdl";
    ApplyCopiedDismemberPreset(oversized, 10, cappedTarget);
    return Check(cappedTarget.cuts.size() == kEditorMaxCutPlanes &&
                     cappedTarget.cuts[0].parentPiece == 0 &&
                     cappedTarget.cuts[kEditorMaxCutPlanes - 1u].parentPiece ==
                         int32_t(kEditorMaxCutPlanes - 1u),
                 "Preset paste caps cut count and clamps parentPiece per index");
}

bool CheckSingleCutPaste(const EditorCutPlaneDef &cut1)
{
    EditorCutPlaneDef cutDst;
    cutDst.name = "torso_keep_name";
    EditorCutPlaneDef cutSrc = cut1;
    cutSrc.parentPiece = 4;
    ApplyCopiedCutPlane(cutSrc, 1, cutDst);
    if (!Check(cutDst.name == "torso_keep_name" && cutDst.parentPiece == 1 &&
                   cutDst.kind == EditorCutKind::Weapon && cutDst.zone == EditorCutZone::Upper &&
                   Near(cutDst.pos[0], 3.5f) && Near(cutDst.pos[1], -2.0f) &&
                   Near(cutDst.pos[2], 14.0f),
               "Single cut paste preserves target name, clamps parent, copies coords"))
    {
        return false;
    }
    return Check(cutDst.hasRot && Near(cutDst.rotDeg[0], 15.0f, 0.05f) &&
                     Near(cutDst.rotDeg[1], 310.0f, 0.05f) &&
                     Near(cutDst.rotDeg[2], 42.0f, 0.05f) && Near(cutDst.halfSize[0], 9.0f) &&
                     Near(cutDst.halfSize[1], 11.5f) && Near(cutDst.depth, 28.0f),
                 "Single cut paste copies rotation and card bounds");
}

bool TestDismemberPresetAndCutClipboard()
{
    EditorDismemberPreset src;
    src.modelName = "progs/dog.mdl";
    src.topologyHash = 0x0102030405060708ULL;
    src.tier = EditorDismemberTier::Large;
    src.refFrame = 90;

    EditorCutPlaneDef cut1;
    cut1.name = "limb_1";
    cut1.kind = EditorCutKind::Weapon;
    cut1.zone = EditorCutZone::Upper;
    cut1.pos[0] = 3.5f;
    cut1.pos[1] = -2.0f;
    cut1.pos[2] = 14.0f;
    cut1.rotDeg[0] = 15.0f;
    cut1.rotDeg[1] = 310.0f;
    cut1.rotDeg[2] = 42.0f;
    SyncCutNormalFromRot(cut1);
    cut1.halfSize[0] = 9.0f;
    cut1.halfSize[1] = 11.5f;
    cut1.depth = 28.0f;

    EditorCutPlaneDef cut2;
    cut2.name = "limb_2";
    cut2.parentPiece = 1;
    cut2.kind = EditorCutKind::Limb;
    cut2.zone = EditorCutZone::Lower;
    cut2.pos[0] = 8.0f;
    cut2.pos[1] = 4.0f;
    cut2.pos[2] = 19.0f;
    cut2.normal[0] = 0.6f;
    cut2.normal[1] = 0.0f;
    cut2.normal[2] = 0.8f;
    cut2.hasRot = false;
    cut2.halfSize[0] = 6.5f;
    cut2.halfSize[1] = 7.5f;
    cut2.depth = 20.0f;
    src.cuts = { cut1, cut2 };

    EditorDismemberPreset dst;
    dst.modelName = "progs/dog_explosive.mdl";
    dst.topologyHash = 0x123456789abcdef0ULL;
    ApplyCopiedDismemberPreset(src, 40, dst);

    return CheckClipboardPresetFields(dst) && CheckClipboardYamlAndCap(src, dst, cut1) &&
           CheckSingleCutPaste(cut1);
}

bool CheckParsedCosmicSettings(const EditorRenderSettings &yamlSettings,
                               const EditorRenderSettings &cfgSettings,
                               bool hasSky)
{
    return Check(hasSky && yamlSettings == cfgSettings,
                 "cosmic/cirrus/planet YAML round-trip differs from config.cfg parse") &&
           Check(yamlSettings.cirrusEnabled, "parsed cirrusEnabled mismatch") &&
           Check(Near(yamlSettings.cirrusHeight, 320000.0f), "parsed cirrusHeight mismatch") &&
           Check(yamlSettings.cosmicStyle == 2, "parsed cosmicStyle mismatch") &&
           Check(Near(yamlSettings.spaceFactor, 0.85f), "parsed spaceFactor mismatch") &&
           Check(Near(yamlSettings.cosmicColor1[0], 51.0f / 255.0f, 1e-4f), "parsed cosmicColor1 mismatch") &&
           Check(yamlSettings.planetEnabled && yamlSettings.planetType == 2, "parsed planet type mismatch") &&
           Check(Near(yamlSettings.planetSize, 1.5f), "parsed planetSize mismatch") &&
           Check(yamlSettings.planetRings && Near(yamlSettings.planetRingTilt, 32.0f),
                 "parsed planet rings mismatch");
}

bool VerifyCosmicSkyYamlAndConfigRoundTrip()
{
    static constexpr const char *kNewKeys[20] = {
        "rt_sky_cirrus", "rt_sky_cirrus_coverage", "rt_sky_cirrus_density",
        "rt_sky_cirrus_height", "rt_sky_cirrus_speed", "rt_sky_cosmic_preset",
        "rt_sky_cosmic_style", "rt_sky_cosmic_intensity", "rt_sky_cosmic_seed",
        "rt_sky_cosmic_scale", "rt_sky_cosmic_color1", "rt_sky_cosmic_color2",
        "rt_sky_space_factor", "rt_sky_planet", "rt_sky_planet_type",
        "rt_sky_planet_size", "rt_sky_planet_pitch", "rt_sky_planet_yaw",
        "rt_sky_planet_rings", "rt_sky_planet_ring_tilt",
    };
    if (!Check(kEditorSkyKeyCount == 65, "expected 65 managed sky keys") ||
        !Check(std::string(kEditorSkyKeyNames[64]) == "rt_sky_planet_ring_tilt",
               "unexpected final sky key name"))
    {
        return false;
    }

    EditorLevelSky sky;
    static constexpr const char *kTestVals[20] = {
        "1", "0.35", "1.2", "320000", "1.5", "0", "2", "1.75", "9.5", "1.4",
        "51 153 255", "204 51 102", "0.85", "1", "2", "1.5", "-35", "125", "1", "32",
    };
    std::string cfgText;
    for (int i = 0; i < 20; ++i)
    {
        const int32_t idx = EditorSkyKeyIndex(kNewKeys[i]);
        if (!Check(idx >= 45 && idx < kEditorSkyKeyCount, "missing new sky key index"))
        {
            return false;
        }
        sky.values[idx] = kTestVals[i];
        sky.set[idx] = true;
        cfgText += std::string(kNewKeys[i]) + " \"" + kTestVals[i] + "\"\n";
    }

    EditorRenderSettings cfgSettings;
    EditorSunState cfgSun;
    if (!Check(ApplyEditorConfigText(cfgText, cfgSettings, cfgSun) == 20,
               "ApplyEditorConfigText did not apply all 20 cosmic/cirrus/planet cvars"))
    {
        return false;
    }

    const std::filesystem::path tmpPath =
        std::filesystem::temp_directory_path() / "qray_cosmic_sky_roundtrip.lights.yaml";
    const std::string yaml = EditorLevelDocument{}.WriteMerged("start", sky, EditorLevelFog{}, {});
    std::string ioErr;
    if (!Check(WriteEditorFile(tmpPath.string(), yaml, ioErr), "write cosmic lights.yaml"))
    {
        return false;
    }
    EditorLevelDocument doc;
    const bool loaded = doc.Load(tmpPath.string(), ioErr);
    std::error_code ec;
    std::filesystem::remove(tmpPath, ec);
    if (!Check(loaded, "load cosmic lights.yaml"))
    {
        return false;
    }

    const auto read = doc.ReadLevel("start");
    EditorRenderSettings yamlSettings;
    EditorSunState yamlSun;
    ApplyEditorSkyScope(read.sky, true, yamlSettings, yamlSun);
    return CheckParsedCosmicSettings(yamlSettings, cfgSettings, read.hasSky);
}

bool VerifyCustomCosmicFrameParams(const EditorRenderSettings &s)
{
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 2.0f };
    EditorFrameParams fp;
    BuildEditorFrameParams(s, sunDir, moonDir, 0.0f, 16.0f, viewer, nullptr, fp);
    if (!Check(fp.sky.proceduralCirrusEnabled == 1, "cirrus enabled mismatch") ||
        !Check(Near(fp.sky.proceduralCirrusHeightMeters, 280000.0f), "cirrus height mismatch") ||
        !Check(fp.sky.proceduralCosmicStyle == QR_COSMIC_SKY_STYLE_NEBULA_RIFT, "cosmic style mismatch") ||
        !Check(Near(fp.sky.proceduralSpaceFactor, 0.90f), "space factor mismatch") ||
        !Check(fp.sky.proceduralPlanets[0].enabled == 1, "planet 0 enabled mismatch") ||
        !Check(Near(fp.sky.proceduralPlanets[0].angularRadius, 0.20f), "planet 0 radius mismatch") ||
        !Check(fp.sky.proceduralPlanets[0].direction.data[2] > 0.65f, "planet 0 elevation mismatch") ||
        !Check(fp.sky.proceduralPlanets[0].ringsEnabled == 1, "planet 0 rings mismatch"))
    {
        return false;
    }

    QrDrawFrameInfo drawInfo = {};
    drawInfo.pSkyParams = &fp.sky;
    g_lastDrawSkyParams = {};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1));
    EditorDrawFrame(dummyInstance, &drawInfo);
    return Check(Near(EditorMetersLength(280000.0f), 7000.0f), "cirrus meter conversion mismatch") &&
           Check(Near(g_lastDrawSkyParams.proceduralCirrusHeightMeters, 7000.0f),
                 "EditorDrawFrame failed to convert cirrus height to meters");
}

bool VerifyCosmicPresetAndSlot0Override(EditorRenderSettings s)
{
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 2.0f };
    EditorFrameParams fp;

    s.cosmicPreset = 3;
    s.planetEnabled = false;
    BuildEditorFrameParams(s, sunDir, moonDir, 0.0f, 16.0f, viewer, nullptr, fp);
    if (!Check(fp.sky.proceduralCosmicStyle == QR_COSMIC_SKY_STYLE_NEBULA_RIFT, "preset 3 style mismatch") ||
        !Check(Near(fp.sky.proceduralSpaceFactor, 0.95f), "preset 3 space factor mismatch") ||
        !Check(fp.sky.proceduralPlanets[0].enabled == 1 &&
                   fp.sky.proceduralPlanets[0].surfaceType == QR_SKY_PLANET_SURFACE_GAS_GIANT,
               "preset 3 planet 0 mismatch") ||
        !Check(fp.sky.proceduralPlanets[1].enabled == 1 &&
                   fp.sky.proceduralPlanets[1].surfaceType == QR_SKY_PLANET_SURFACE_VOLCANIC,
               "preset 3 planet 1 mismatch"))
    {
        return false;
    }

    s.planetEnabled = true;
    s.planetType = 0;
    BuildEditorFrameParams(s, sunDir, moonDir, 0.0f, 16.0f, viewer, nullptr, fp);
    return Check(fp.sky.proceduralPlanets[0].surfaceType == QR_SKY_PLANET_SURFACE_ROCKY,
                 "manual planet failed to override preset slot 0") &&
           Check(fp.sky.proceduralPlanets[1].enabled == 1 &&
                     fp.sky.proceduralPlanets[1].surfaceType == QR_SKY_PLANET_SURFACE_VOLCANIC,
                 "manual planet clobbered preset slot 1");
}

bool VerifyCosmicPresetCopyToCustom()
{
    EditorRenderSettings copied;
    ApplyEditorCosmicPresetToCustom(3, copied);
    return Check(copied.cosmicPreset == 0 && copied.cosmicStyle == 2, "copied preset style mismatch") &&
           Check(Near(copied.spaceFactor, 0.95f), "copied preset space factor mismatch") &&
           Check(copied.planetEnabled && copied.planetType == 1, "copied preset planet mismatch") &&
           Check(copied.planetRings && Near(copied.planetRingTilt, 26.0f), "copied preset rings mismatch");
}

bool VerifyCosmicPresetsAndPlanetOverrides()
{
    EditorRenderSettings s;
    s.cirrusEnabled = true;
    s.cirrusCoverage = 0.40f;
    s.cirrusDensity = 0.70f;
    s.cirrusHeight = 280000.0f;
    s.cirrusSpeed = 0.8f;
    s.cosmicPreset = 0;
    s.cosmicStyle = 2;
    s.cosmicIntensity = 1.6f;
    s.cosmicSeed = 5.0f;
    s.cosmicScale = 1.25f;
    s.spaceFactor = 0.90f;
    s.planetEnabled = true;
    s.planetType = 1;
    s.planetSize = 1.25f;
    s.planetPitch = -44.0f;
    s.planetYaw = 116.0f;
    s.planetRings = true;
    s.planetRingTilt = 26.0f;
    return VerifyCustomCosmicFrameParams(s) &&
           VerifyCosmicPresetAndSlot0Override(s) &&
           VerifyCosmicPresetCopyToCustom();
}

bool TestEditorCosmicCirrusAndPlanetSettings()
{
    return VerifyCosmicSkyYamlAndConfigRoundTrip() && VerifyCosmicPresetsAndPlanetOverrides();
}

class FieldLocaleResetGuard
{
  public:
    explicit FieldLocaleResetGuard(std::string_view restoreTo = "en") : m_restore(restoreTo) {}
    ~FieldLocaleResetGuard() { EditorSetActiveFieldLocale(m_restore); }
    FieldLocaleResetGuard(const FieldLocaleResetGuard &) = delete;
    FieldLocaleResetGuard &operator=(const FieldLocaleResetGuard &) = delete;

  private:
    std::string m_restore;
};

bool IsValidFieldDisplayName(std::string_view name)
{
    if (name.empty())
    {
        return false;
    }
    const unsigned char first = static_cast<unsigned char>(name.front());
    if (first < 'A' || first > 'Z')
    {
        return false;
    }
    return name.find('_') == std::string_view::npos &&
           name.find("##") == std::string_view::npos &&
           name.find("rt_") == std::string_view::npos;
}

bool IsValidFieldDescription(std::string_view desc)
{
    if (desc.empty())
    {
        return false;
    }
    return desc.find('_') == std::string_view::npos &&
           desc.find("##") == std::string_view::npos &&
           desc.find("rt_") == std::string_view::npos &&
           desc.find("fog_") == std::string_view::npos;
}

bool CheckDefaultFieldCatalogInvariants()
{
    size_t count = 0;
    const EditorFieldSpec *specs = EditorDefaultFieldSpecs(count);
    if (!Check(specs != nullptr && count > 0u, "default field catalog must not be empty"))
    {
        return false;
    }

    std::unordered_set<std::string> seenIds;
    seenIds.reserve(count);
    for (size_t i = 0; i < count; ++i)
    {
        const EditorFieldSpec &spec = specs[i];
        const bool nonNull = spec.id != nullptr && spec.name != nullptr && spec.description != nullptr;
        if (!Check(nonNull, "catalog entry pointers must be non-null"))
        {
            return false;
        }
        const std::string_view id(spec.id);
        if (!Check(!id.empty() && seenIds.insert(std::string(id)).second,
                   (std::string("duplicate or empty catalog id: ") + spec.id).c_str()))
        {
            return false;
        }
        if (!Check(IsValidFieldDisplayName(spec.name),
                   (std::string("invalid field display name for ") + spec.id).c_str()))
        {
            return false;
        }
        if (!Check(IsValidFieldDescription(spec.description),
                   (std::string("invalid field description for ") + spec.id).c_str()))
        {
            return false;
        }
    }
    return true;
}

bool CheckInvalidLocaleRejections()
{
    static constexpr EditorFieldSpec kBogus[] = {
        { "fog", "Bogus Fog", "Should be rejected." },
    };
    const EditorFieldLocaleTable emptyCode{ "", "Empty", kBogus, 1u };
    const EditorFieldLocaleTable enOverride{ "en", "English Override", kBogus, 1u };
    const EditorFieldLocaleTable nullEntries{ "xx", "Null Entries", nullptr, 1u };
    const bool rejectedEmpty = !EditorRegisterFieldLocale(emptyCode);
    const bool rejectedEn = !EditorRegisterFieldLocale(enOverride);
    const bool rejectedNull = !EditorRegisterFieldLocale(nullEntries);
    const bool rejectedMissing = !EditorSetActiveFieldLocale("zz_missing");
    return Check(rejectedEmpty && rejectedEn && rejectedNull && rejectedMissing,
                 "invalid locale operations must return false");
}

bool CheckRussianLocaleOverridesAndFallback(std::string_view enBloomDesc)
{
    static constexpr EditorFieldSpec kRuEntries[] = {
        { "fog", "Объемный туман", "Включить объемный туман на уровне." },
        { "rt_bloom", "Свечение", nullptr },
    };
    const EditorFieldLocaleTable ruTable{ "ru", "Russian", kRuEntries, std::size(kRuEntries) };
    if (!Check(EditorRegisterFieldLocale(ruTable) && EditorSetActiveFieldLocale("ru") &&
                   EditorActiveFieldLocale() == "ru",
               "failed to register and activate Russian locale"))
    {
        return false;
    }

    const std::string_view ruFogName(EditorFieldDisplayName("fog"));
    const char *ruFogDesc = EditorFieldDescription("fog");
    const bool fogMatches =
        ruFogName == "Объемный туман" && ruFogDesc != nullptr &&
        std::string_view(ruFogDesc) == "Включить объемный туман на уровне.";

    const std::string_view ruBloomName(EditorFieldDisplayName("rt_bloom"));
    const char *ruBloomDesc = EditorFieldDescription("rt_bloom");
    const bool partialFallbackOk =
        ruBloomName == "Свечение" && ruBloomDesc != nullptr &&
        std::string_view(ruBloomDesc) == enBloomDesc;

    const bool untranslatedOk =
        std::string_view(EditorFieldDisplayName("rt_gi_level")) == "GI Quality";

    return Check(fogMatches && partialFallbackOk && untranslatedOk,
                 "localized lookup or partial/untranslated fallback to English failed");
}

bool CheckFieldLocaleRegistrationAndFallback()
{
    const FieldLocaleResetGuard localeGuard("en");
    if (!Check(EditorActiveFieldLocale() == "en", "initial field locale must be en") ||
        !CheckInvalidLocaleRejections())
    {
        return false;
    }

    const char *enFogDesc = EditorFieldDescription("fog");
    const char *enBloomDesc = EditorFieldDescription("rt_bloom");
    if (!Check(enFogDesc != nullptr && enBloomDesc != nullptr &&
                   std::string_view(enFogDesc).find("fog_") == std::string_view::npos,
               "English fog description must exist and omit raw cvar names"))
    {
        return false;
    }

    if (!CheckRussianLocaleOverridesAndFallback(enBloomDesc))
    {
        return false;
    }

    return Check(EditorSetActiveFieldLocale("en") &&
                     std::string_view(EditorFieldDisplayName("fog")) == "Volumetric Fog",
                 "restoring English locale must return Volumetric Fog");
}

bool VerifyCatalogWidgetsForResolution(float displayW, float displayH)
{
    if (!Check(EditorGuiBeginPanel("FIELD CATALOG TEST", displayW, displayH),
               "failed to open catalog test panel"))
    {
        EditorGuiEndPanel();
        return false;
    }

    EditorGuiBeginScroll("##CatalogWidgetScroll");
    const float contentMaxX = ImGui::GetCursorScreenPos().x + ImGui::GetContentRegionAvail().x;
    bool matEnabled = true;
    bool matRst = false;
    bool vfieldEnabled = false;
    bool vfieldRst = false;
    bool bloomEnabled = true;
    float fogVal = 0.5f;
    bool txtRst = false;
    bool fogReset = false;
    std::string effectName = "TorchHaze";

    EditorGuiCheckbox("material.enabled", &matEnabled, { true, true, nullptr, nullptr, &matRst });
    const ImGuiID matId = ImGui::GetItemID();
    const float rstX1 = ImGui::GetItemRectMin().x;
    EditorGuiCheckbox("vfield.enabled", &vfieldEnabled, { true, true, nullptr, nullptr, &vfieldRst });
    const ImGuiID vfId = ImGui::GetItemID();
    const float rstX2 = ImGui::GetItemRectMin().x;
    EditorGuiCheckbox("rt_bloom", &bloomEnabled, { false, true });
    EditorGuiTextInput("effect.name", effectName, 64u, { true, true, nullptr, nullptr, &txtRst });
    const ImVec2 txtRstMin = ImGui::GetItemRectMin();
    const ImVec2 txtRstMax = ImGui::GetItemRectMax();
    EditorGuiSliderFloat("fog_density", &fogVal, 0.0f, 1.0f,
                         { true, true, nullptr, "%.2f", &fogReset });
    const ImVec2 slRstMin = ImGui::GetItemRectMin();

    EditorGuiEndScroll();
    EditorGuiEndPanel();

    return Check(matId != 0u && vfId != 0u && matId != vfId && Near(rstX1, rstX2, 1.0f) &&
                     Near(txtRstMin.x, slRstMin.x, 1.0f) && txtRstMax.x <= contentMaxX + 1.0f,
                 "distinct shared-label widget IDs or TextInput alignment check failed");
}

bool CheckFieldWidgetsHeadlessImGui()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    static constexpr float kCases[][2] = {
        { 1920.0f, 1080.0f },
        { 3840.0f, 2160.0f },
    };
    for (const auto &dc : kCases)
    {
        io.DisplaySize = ImVec2(dc[0], dc[1]);
        EditorGuiApplyStyle(dc[0], dc[1]);
        ImGui::NewFrame();
        const bool ok = VerifyCatalogWidgetsForResolution(dc[0], dc[1]);
        ImGui::Render();
        if (!ok)
        {
            return false;
        }
    }
    return true;
}

bool CheckDtalFieldCatalogDisplayNames()
{
    static constexpr std::pair<const char *, const char *> kExpected[] = {
        { "rt_dtal_proxy_minarea", "DTAL Proxy Min Area" },
        { "rt_dtal_proxy_model_minarea", "DTAL Model Proxy Min Area" },
        { "rt_dtal_model_minarea", "DTAL Model Min Area" },
        { "rt_dtal_model_maxpolys", "DTAL Model Max Polys" },
        { "rt_dtal_model_budget", "DTAL Model Light Budget" },
    };
    for (const auto &[id, expected] : kExpected)
    {
        if (!Check(std::string_view(EditorFieldDisplayName(id)) == expected,
                   (std::string("unexpected field display name for ") + id).c_str()))
        {
            return false;
        }
    }
    return true;
}

bool TestEditorFieldCatalogAndLocalization()
{
    return CheckDefaultFieldCatalogInvariants() && CheckFieldLocaleRegistrationAndFallback() &&
           CheckFieldWidgetsHeadlessImGui() && CheckDtalFieldCatalogDisplayNames();
}

EditorSurfaceFace MakeRectDtalFace(const std::array<QrFloat3D, 4> &pts,
                                   const std::array<QrFloat2D, 4> &uvs, const float normal[3])
{
    EditorSurfaceFace face;
    std::copy_n(normal, 3, face.normal);
    face.positions.assign(pts.begin(), pts.end());
    face.texCoords.assign(uvs.begin(), uvs.end());
    return face;
}

void BuildCompoundDtalScene(const std::vector<EditorSurfaceFace> &faces, EditorScene &outScene,
                            EditorMaterialTable &outMaterials, EditorMaterialParams **outParams)
{
    outScene = EditorScene{};
    EditorSurface surf;
    surf.textureName = "textures/compound_lamp";
    surf.faces = faces;
    outScene.surfaces.push_back(std::move(surf));
    outMaterials = EditorMaterialTable{};
    const int32_t idx = outMaterials.Ensure("textures/compound_lamp");
    EditorMaterialParams &params = outMaterials.At(size_t(idx));
    params.enabled = true;
    params.luma = true;
    params.lightBrightness = 4.0f;
    params.hasLightColor = true;
    params.lightColor[0] = 1.0f;
    params.lightColor[1] = 0.9f;
    params.lightColor[2] = 0.8f;
    *outParams = &params;
}

bool VerifyCompoundCaseAConcave(const EditorRenderSettings &settings,
                              const EditorDtalMaterialLookup &lookup,
                              const std::array<QrFloat2D, 4> &unitUvs)
{
    const float nWall[3] = { 1.0f, 0.0f, 0.0f };
    const float nCeil[3] = { 0.0f, 0.0f, -1.0f };
    const EditorSurfaceFace fWall = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 8.0f } }, QrFloat3D{ { 0.0f, 4.0f, 8.0f } },
          QrFloat3D{ { 0.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 0.0f, 10.0f } } },
        unitUvs, nWall);
    const EditorSurfaceFace fCeil = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 10.0f } }, QrFloat3D{ { 2.0f, 0.0f, 10.0f } },
          QrFloat3D{ { 2.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 4.0f, 10.0f } } },
        unitUvs, nCeil);

    EditorScene scene;
    EditorMaterialTable mats;
    EditorMaterialParams *params = nullptr;
    BuildCompoundDtalScene({ fWall, fCeil }, scene, mats, &params);
    params->lightProjector = true;
    params->lightFocus = 45.0f;

    EditorDtalBuildResult out;
    BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, out);
    if (!Check(out.emissiveLights.size() == 1u,
               "Case A: 90-deg concave corner in projector mode must merge into 1 light"))
    {
        return false;
    }
    const QrTexturedAreaLightUploadInfo &info = out.emissiveLights[0].info;
    const float invSqrt2 = 1.0f / std::sqrt(2.0f);
    if (!Check(Near(info.normal.data[0], invSqrt2, 1e-4f) &&
                   Near(info.normal.data[1], 0.0f, 1e-4f) &&
                   Near(info.normal.data[2], -invSqrt2, 1e-4f) &&
                   Near(info.area, 16.0f, 1e-3f),
               "Case A: merged corner must use 45-deg normal and combined area"))
    {
        return false;
    }
    for (int k = 0; k < info.numVerts; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        const float px = info.C.data[0] + info.A.data[0] * u + info.B.data[0] * v;
        const float pz = info.C.data[2] + info.A.data[2] * u + info.B.data[2] * v;
        if (!Check(px > 0.0f && pz < 10.0f,
                   "Case A: concave merged emitter plane must stay inside room without wall/ceiling penetration"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyCompoundCaseBAndC(const EditorRenderSettings &settings,
                             const EditorDtalMaterialLookup &lookup,
                             const std::array<QrFloat2D, 4> &unitUvs)
{
    const float nSide[3] = { 1.0f, 0.0f, 0.0f };
    const float nBottom[3] = { 0.0f, 0.0f, -1.0f };
    const EditorSurfaceFace fBottom = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 8.0f } }, QrFloat3D{ { 2.0f, 0.0f, 8.0f } },
          QrFloat3D{ { 2.0f, 4.0f, 8.0f } }, QrFloat3D{ { 0.0f, 4.0f, 8.0f } } },
        unitUvs, nBottom);
    const EditorSurfaceFace fSide = MakeRectDtalFace(
        { QrFloat3D{ { 2.0f, 0.0f, 8.0f } }, QrFloat3D{ { 2.0f, 4.0f, 8.0f } },
          QrFloat3D{ { 2.0f, 4.0f, 10.0f } }, QrFloat3D{ { 2.0f, 0.0f, 10.0f } } },
        unitUvs, nSide);

    EditorScene sceneB;
    EditorMaterialTable matsB;
    EditorMaterialParams *paramsB = nullptr;
    BuildCompoundDtalScene({ fBottom, fSide }, sceneB, matsB, &paramsB);
    paramsB->lightProjector = false;
    paramsB->lightFocus = 45.0f;

    EditorDtalBuildResult outB;
    BuildEditorSceneEmissiveLights(sceneB, matsB, settings, lookup, outB);
    if (!Check(outB.emissiveLights.size() == 1u,
               "Case B: 90-deg convex corner with light_focus>0 must merge into 1 light"))
    {
        return false;
    }
    const QrTexturedAreaLightUploadInfo &infoB = outB.emissiveLights[0].info;
    for (int k = 0; k < infoB.numVerts; k++)
    {
        const float u = infoB.uvVerts[k].data[0];
        const float v = infoB.uvVerts[k].data[1];
        const float px = infoB.C.data[0] + infoB.A.data[0] * u + infoB.B.data[0] * v;
        const float pz = infoB.C.data[2] + infoB.A.data[2] * u + infoB.B.data[2] * v;
        if (!Check(px - pz > -6.0f,
                   "Case B: convex merged emitter plane must sit strictly in front of outer ridge"))
        {
            return false;
        }
    }

    const float nZ[3] = { 0.0f, 0.0f, 1.0f };
    const float nY[3] = { 0.0f, 1.0f, 0.0f };
    const EditorSurfaceFace fLargeZ = MakeRectDtalFace(
        { QrFloat3D{ { -8.0f, 0.0f, 0.0f } }, QrFloat3D{ { 0.0f, 0.0f, 0.0f } },
          QrFloat3D{ { 0.0f, 8.0f, 0.0f } }, QrFloat3D{ { -8.0f, 8.0f, 0.0f } } },
        unitUvs, nZ);
    const EditorSurfaceFace fLargeX = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, -8.0f } }, QrFloat3D{ { 0.0f, 8.0f, -8.0f } },
          QrFloat3D{ { 0.0f, 8.0f, 0.0f } }, QrFloat3D{ { 0.0f, 0.0f, 0.0f } } },
        unitUvs, nSide);
    const EditorSurfaceFace fSmallY = MakeRectDtalFace(
        { QrFloat3D{ { -4.0f, 8.0f, -4.0f } }, QrFloat3D{ { 0.0f, 8.0f, -4.0f } },
          QrFloat3D{ { 0.0f, 8.0f, 0.0f } }, QrFloat3D{ { -4.0f, 8.0f, 0.0f } } },
        unitUvs, nY);

    EditorScene sceneC;
    EditorMaterialTable matsC;
    EditorMaterialParams *paramsC = nullptr;
    BuildCompoundDtalScene({ fLargeZ, fLargeX, fSmallY }, sceneC, matsC, &paramsC);
    paramsC->lightProjector = true;

    EditorDtalBuildResult outC;
    BuildEditorSceneEmissiveLights(sceneC, matsC, settings, lookup, outC);
    const float sumLen = std::sqrt(64.0f * 64.0f + 16.0f * 16.0f + 64.0f * 64.0f);
    const bool okCount = outC.emissiveLights.size() == 1u;
    const QrFloat3D n = okCount ? outC.emissiveLights[0].info.normal : QrFloat3D{};
    return Check(okCount && Near(n.data[0], 64.0f / sumLen, 1e-4f) &&
                     Near(n.data[1], 16.0f / sumLen, 1e-4f) &&
                     Near(n.data[2], 64.0f / sumLen, 1e-4f),
                 "Case C: area-weighted merged normal must weight large faces more than small face");
}

bool VerifyCompoundSplitsAndNonDir(const EditorRenderSettings &settings,
                                   const EditorDtalMaterialLookup &lookup,
                                   const std::array<QrFloat2D, 4> &unitUvs)
{
    const float nPosX[3] = { 1.0f, 0.0f, 0.0f };
    const float nNegX[3] = { -1.0f, 0.0f, 0.0f };
    const EditorSurfaceFace fA = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 0.0f, 4.0f, 0.0f } },
          QrFloat3D{ { 0.0f, 4.0f, 4.0f } }, QrFloat3D{ { 0.0f, 0.0f, 4.0f } } },
        unitUvs, nPosX);
    const EditorSurfaceFace fB = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 0.0f, 0.0f, 4.0f } },
          QrFloat3D{ { 0.0f, 4.0f, 4.0f } }, QrFloat3D{ { 0.0f, 4.0f, 0.0f } } },
        unitUvs, nNegX);

    EditorScene sceneD;
    EditorMaterialTable matsD;
    EditorMaterialParams *paramsD = nullptr;
    BuildCompoundDtalScene({ fA, fB }, sceneD, matsD, &paramsD);
    paramsD->lightProjector = true;
    EditorDtalBuildResult outD;
    BuildEditorSceneEmissiveLights(sceneD, matsD, settings, lookup, outD);
    if (!Check(outD.emissiveLights.size() == 2u, "Case D: opposing 180-deg faces must stay separate"))
    {
        return false;
    }

    const float nUp[3] = { 0.0f, 0.0f, 1.0f };
    const EditorSurfaceFace f1 = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 4.0f, 0.0f, 0.0f } },
          QrFloat3D{ { 4.0f, 4.0f, 0.0f } }, QrFloat3D{ { 0.0f, 4.0f, 0.0f } } },
        unitUvs, nUp);
    const EditorSurfaceFace f2 = MakeRectDtalFace(
        { QrFloat3D{ { 68.0f, 0.0f, 0.0f } }, QrFloat3D{ { 72.0f, 0.0f, 0.0f } },
          QrFloat3D{ { 72.0f, 4.0f, 0.0f } }, QrFloat3D{ { 68.0f, 4.0f, 0.0f } } },
        unitUvs, nUp);

    EditorScene sceneE;
    EditorMaterialTable matsE;
    EditorMaterialParams *paramsE = nullptr;
    BuildCompoundDtalScene({ f1, f2 }, sceneE, matsE, &paramsE);
    paramsE->lightProjector = true;
    EditorDtalBuildResult outE;
    BuildEditorSceneEmissiveLights(sceneE, matsE, settings, lookup, outE);
    if (!Check(outE.emissiveLights.size() == 2u, "Case E: separated coplanar fixtures must stay distinct"))
    {
        return false;
    }

    const float nCeil[3] = { 0.0f, 0.0f, -1.0f };
    const EditorSurfaceFace fWall = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 8.0f } }, QrFloat3D{ { 0.0f, 4.0f, 8.0f } },
          QrFloat3D{ { 0.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 0.0f, 10.0f } } },
        unitUvs, nPosX);
    const EditorSurfaceFace fCeil = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 10.0f } }, QrFloat3D{ { 2.0f, 0.0f, 10.0f } },
          QrFloat3D{ { 2.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 4.0f, 10.0f } } },
        unitUvs, nCeil);

    EditorScene sceneF;
    EditorMaterialTable matsF;
    EditorMaterialParams *paramsF = nullptr;
    BuildCompoundDtalScene({ fWall, fCeil }, sceneF, matsF, &paramsF);
    EditorDtalBuildResult outF;
    BuildEditorSceneEmissiveLights(sceneF, matsF, settings, lookup, outF);
    return Check(outF.emissiveLights.size() == 2u,
                 "Case F: non-directional DTAL must not forcibly merge 90-deg corner");
}

bool VerifyCompoundTiledUv(const EditorRenderSettings &settings,
                           const EditorDtalMaterialLookup &lookup,
                           const std::array<QrFloat2D, 4> &unitUvs)
{
    const float nWall[3] = { 1.0f, 0.0f, 0.0f };
    const float nCeil[3] = { 0.0f, 0.0f, -1.0f };
    const std::array<QrFloat2D, 4> uvsTile2 = {
        QrFloat2D{ { 1.0f, 0.0f } },
        QrFloat2D{ { 2.0f, 0.0f } },
        QrFloat2D{ { 2.0f, 1.0f } },
        QrFloat2D{ { 1.0f, 1.0f } },
    };
    const EditorSurfaceFace fWall = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 8.0f } }, QrFloat3D{ { 0.0f, 4.0f, 8.0f } },
          QrFloat3D{ { 0.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 0.0f, 10.0f } } },
        unitUvs, nWall);
    const EditorSurfaceFace fCeil = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 10.0f } }, QrFloat3D{ { 2.0f, 0.0f, 10.0f } },
          QrFloat3D{ { 2.0f, 4.0f, 10.0f } }, QrFloat3D{ { 0.0f, 4.0f, 10.0f } } },
        uvsTile2, nCeil);

    EditorScene scene;
    EditorMaterialTable mats;
    EditorMaterialParams *params = nullptr;
    BuildCompoundDtalScene({ fWall, fCeil }, scene, mats, &params);
    params->lightProjector = true;

    EditorDtalBuildResult out;
    BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, out);
    if (!Check(out.emissiveLights.size() == 1u, "Case G: tiled angled corner must merge into 1 light"))
    {
        return false;
    }
    const QrTexturedAreaLightUploadInfo &info = out.emissiveLights[0].info;
    float uMin = info.uvVerts[0].data[0];
    float uMax = info.uvVerts[0].data[0];
    float vMin = info.uvVerts[0].data[1];
    float vMax = info.uvVerts[0].data[1];
    for (int k = 1; k < info.numVerts; k++)
    {
        uMin = std::min(uMin, info.uvVerts[k].data[0]);
        uMax = std::max(uMax, info.uvVerts[k].data[0]);
        vMin = std::min(vMin, info.uvVerts[k].data[1]);
        vMax = std::max(vMax, info.uvVerts[k].data[1]);
    }
    return Check((uMax - uMin) <= 1.05f && (vMax - vMin) <= 1.05f,
                 "Case G: angled tiled UVs must normalize to single-tile span (<= 1.05)");
}

bool TestCompoundDtalDirectionalMerge()
{
    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    EditorDtalMaterialLookup lookup;

    const std::array<QrFloat2D, 4> unitUvs = {
        QrFloat2D{ { 0.0f, 0.0f } },
        QrFloat2D{ { 1.0f, 0.0f } },
        QrFloat2D{ { 1.0f, 1.0f } },
        QrFloat2D{ { 0.0f, 1.0f } },
    };

    return VerifyCompoundCaseAConcave(settings, lookup, unitUvs) &&
           VerifyCompoundCaseBAndC(settings, lookup, unitUvs) &&
           VerifyCompoundSplitsAndNonDir(settings, lookup, unitUvs) &&
           VerifyCompoundTiledUv(settings, lookup, unitUvs);
}

EditorSurface MakeEmissiveQuadSurface(const char *texName)
{
    EditorSurface surf;
    surf.textureName = texName;
    const float n[3] = { 0.0f, 0.0f, 1.0f };
    surf.faces.push_back(MakeRectDtalFace(
        { { { 0.0f, 0.0f, 0.0f }, { 32.0f, 0.0f, 0.0f }, { 32.0f, 32.0f, 0.0f }, { 0.0f, 32.0f, 0.0f } } },
        { { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } } }, n));
    return surf;
}

bool CheckUncheckedIsLightYamlDropsLightKeys(const EditorMaterialParams &srcParams)
{
    EditorMaterialsDocument doc;
    EditorMaterialEntry entry;
    entry.name = "textures/panel_light";
    entry.params = srcParams;
    const std::string saved = doc.WriteMerged({ entry });
    if (!Check(saved.find("is_light") == std::string::npos &&
                   saved.find("light_projector") == std::string::npos &&
                   saved.find("light_shafts") == std::string::npos &&
                   saved.find("light_styles") == std::string::npos &&
                   saved.find("light_focus") == std::string::npos &&
                   saved.find("light_min_area") == std::string::npos &&
                   saved.find("heat_haze: true") != std::string::npos,
               "unchecked is_light must drop light_* YAML keys while preserving heat_haze"))
    {
        return false;
    }

    EditorMaterialsDocument reloaded;
    reloaded.LoadFromText(saved);
    EditorMaterialParams parsed;
    return Check(reloaded.ReadMaterial("textures/panel_light", parsed) && !parsed.luma &&
                     !parsed.lightProjector && !parsed.lightShafts && !parsed.lightStyles &&
                     parsed.heatHaze,
                 "reloaded unchecked is_light material must stay disabled");
}

bool TestCastAreaLightDisablesNestedDtalSettings()
{
    EditorScene scene;
    EditorTexture tex;
    tex.name = "textures/panel_light";
    tex.width = 4;
    tex.height = 4;
    tex.rgba.assign(64u, 255u);
    tex.isEmissiveShader = true;
    scene.textures.push_back(std::move(tex));
    scene.surfaces.push_back(MakeEmissiveQuadSurface("textures/panel_light"));

    EditorMaterialTable materials;
    const int32_t idx = materials.Ensure("textures/panel_light");
    EditorMaterialParams &params = materials.At(size_t(idx));
    params.enabled = true;
    params.emissiveEnabled = true;
    params.emissiveFactor = 1.0f;
    params.luma = false;
    params.lightProjector = true;
    params.lightShafts = true;
    params.lightShaftsPower = 3.0f;
    params.lightShaftsDistance = 8.0f;
    params.lightStyles = true;
    params.lightFocus = 25.0f;
    params.lightFocusSoft = 10.0f;
    params.lightMinArea = 24.0f;
    params.heatHaze = true;

    EditorDtalMaterialLookup lookup;
    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    settings.emissiveNee = false;
    EditorDtalBuildResult offRes;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, offRes);
    if (!Check(offRes.emissiveLights.empty(),
               "unchecked is_light without emissive NEE must emit zero DTAL lights"))
    {
        return false;
    }

    settings.emissiveNee = true;
    EditorDtalBuildResult autoRes;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, autoRes);
    const bool autoClearedNested =
        autoRes.emissiveLights.size() == 1u &&
        Near(autoRes.emissiveLights[0].info.projector, 0.0f, 1e-6f) &&
        autoRes.emissiveLights[0].info.lightShafts == 0 &&
        Near(autoRes.emissiveLights[0].info.angleInner, 0.0f, 1e-6f) &&
        Near(autoRes.emissiveLights[0].info.angleOuter, 0.0f, 1e-6f);
    return Check(autoClearedNested,
                 "unchecked is_light under emissive NEE must not retain projector, shafts, or focus") &&
           CheckUncheckedIsLightYamlDropsLightKeys(params);
}

struct DynamicTestMesh
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
};

struct DynamicTestRect
{
    float origin[3] = {};
    float uAxis[3] = { 1.0f, 0.0f, 0.0f };
    float vAxis[3] = { 0.0f, 1.0f, 0.0f };
    float lenU = 1.0f;
    float lenV = 1.0f;
    float uvMin[2] = { 0.0f, 0.0f };
    float uvMax[2] = { 1.0f, 1.0f };
    bool uvFlipU = false;
    bool sharedVerts = true;
};

uint32_t AddDynamicTestVertex(DynamicTestMesh &mesh, const float pos[3], const float uv[2],
                              const float normal[3])
{
    QrVertex v = {};
    std::copy_n(pos, 3, v.position);
    std::copy_n(uv, 2, v.texCoord);
    std::copy_n(normal, 3, v.normal);
    const uint32_t idx = uint32_t(mesh.verts.size());
    mesh.verts.push_back(v);
    return idx;
}

void AppendDynamicTestRect(DynamicTestMesh &mesh, const DynamicTestRect &rect)
{
    const float normal[3] = {
        rect.uAxis[1] * rect.vAxis[2] - rect.uAxis[2] * rect.vAxis[1],
        rect.uAxis[2] * rect.vAxis[0] - rect.uAxis[0] * rect.vAxis[2],
        rect.uAxis[0] * rect.vAxis[1] - rect.uAxis[1] * rect.vAxis[0],
    };
    const float uv0[2] = { rect.uvFlipU ? rect.uvMax[0] : rect.uvMin[0], rect.uvMin[1] };
    const float uv1[2] = { rect.uvFlipU ? rect.uvMin[0] : rect.uvMax[0], rect.uvMin[1] };
    const float uv2[2] = { rect.uvFlipU ? rect.uvMin[0] : rect.uvMax[0], rect.uvMax[1] };
    const float uv3[2] = { rect.uvFlipU ? rect.uvMax[0] : rect.uvMin[0], rect.uvMax[1] };
    float p[4][3] = {};
    const float cornerU[4] = { 0.0f, rect.lenU, rect.lenU, 0.0f };
    const float cornerV[4] = { 0.0f, 0.0f, rect.lenV, rect.lenV };
    for (int c = 0; c < 4; c++)
    {
        for (int a = 0; a < 3; a++)
        {
            p[c][a] = rect.origin[a] + cornerU[c] * rect.uAxis[a] + cornerV[c] * rect.vAxis[a];
        }
    }
    const float *uvs[4] = { uv0, uv1, uv2, uv3 };
    if (rect.sharedVerts)
    {
        const uint32_t base = uint32_t(mesh.verts.size());
        for (int c = 0; c < 4; c++)
        {
            AddDynamicTestVertex(mesh, p[c], uvs[c], normal);
        }
        mesh.indices.insert(mesh.indices.end(),
                            { base, base + 1u, base + 2u, base, base + 2u, base + 3u });
        return;
    }
    const int tris[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    for (int t = 0; t < 2; t++)
    {
        for (int k = 0; k < 3; k++)
        {
            const int c = tris[t][k];
            const uint32_t idx = AddDynamicTestVertex(mesh, p[c], uvs[c], normal);
            mesh.indices.push_back(idx);
        }
    }
}

void AppendDynamicTestTri(DynamicTestMesh &mesh, const float p0[3], const float p1[3],
                          const float p2[3], const float uv0[2], const float uv1[2],
                          const float uv2[2], const float normal[3])
{
    const uint32_t i0 = AddDynamicTestVertex(mesh, p0, uv0, normal);
    const uint32_t i1 = AddDynamicTestVertex(mesh, p1, uv1, normal);
    const uint32_t i2 = AddDynamicTestVertex(mesh, p2, uv2, normal);
    mesh.indices.insert(mesh.indices.end(), { i0, i1, i2 });
}

float MergedLightWorldArea(const QrTexturedAreaLightUploadInfo &info)
{
    if (info.numVerts != 4)
    {
        return 0.0f;
    }
    float p[4][3] = {};
    for (int k = 0; k < 4; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        for (int a = 0; a < 3; a++)
        {
            p[k][a] = info.C.data[a] + info.A.data[a] * u + info.B.data[a] * v;
        }
    }
    const float e1[3] = { p[1][0] - p[0][0], p[1][1] - p[0][1], p[1][2] - p[0][2] };
    const float e2[3] = { p[3][0] - p[0][0], p[3][1] - p[0][1], p[3][2] - p[0][2] };
    const float cross[3] = {
        e1[1] * e2[2] - e1[2] * e2[1],
        e1[2] * e2[0] - e1[0] * e2[2],
        e1[0] * e2[1] - e1[1] * e2[0],
    };
    return std::sqrt(cross[0] * cross[0] + cross[1] * cross[1] + cross[2] * cross[2]);
}

float SumDtalAreas(const std::vector<EditorEmissiveLight> &lights)
{
    float sum = 0.0f;
    for (const EditorEmissiveLight &light : lights)
    {
        sum += light.info.area;
    }
    return sum;
}

struct DynamicTestUvBounds
{
    float uMin = 1.0e9f;
    float uMax = -1.0e9f;
    float vMin = 1.0e9f;
    float vMax = -1.0e9f;
};

DynamicTestUvBounds ComputeDynamicUvBounds(const QrTexturedAreaLightUploadInfo &info)
{
    DynamicTestUvBounds bounds;
    for (int k = 0; k < info.numVerts; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        bounds.uMin = std::min(bounds.uMin, u);
        bounds.uMax = std::max(bounds.uMax, u);
        bounds.vMin = std::min(bounds.vMin, v);
        bounds.vMax = std::max(bounds.vMax, v);
    }
    return bounds;
}

struct DynamicTestWorldBounds
{
    float xMin = 1.0e9f;
    float xMax = -1.0e9f;
    float yMin = 1.0e9f;
    float yMax = -1.0e9f;
};

DynamicTestWorldBounds ComputeDynamicWorldBounds(const QrTexturedAreaLightUploadInfo &info)
{
    DynamicTestWorldBounds bounds;
    for (int k = 0; k < info.numVerts; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        const float px = info.C.data[0] + info.A.data[0] * u + info.B.data[0] * v;
        const float py = info.C.data[1] + info.A.data[1] * u + info.B.data[1] * v;
        bounds.xMin = std::min(bounds.xMin, px);
        bounds.xMax = std::max(bounds.xMax, px);
        bounds.yMin = std::min(bounds.yMin, py);
        bounds.yMax = std::max(bounds.yMax, py);
    }
    return bounds;
}

struct DynamicDtalTestContext
{
    DynamicTestMesh mesh;
    EditorRenderSettings settings;
    EditorMaterialParams params;
    EditorMaterialEmission emission;
    EditorDynamicMeshDtalRequest request;
    int32_t budget = 64;
    uint64_t nextUniqueId = 9000;

    explicit DynamicDtalTestContext(bool maskedMaterial = false)
    {
        settings.truelight = 1.0f;
        settings.modelLights = true;
        settings.dtalModelMaxPolys = 8;
        settings.dtalModelBudget = 512;
        params.enabled = true;
        params.luma = true;
        params.lightBrightness = 4.0f;
        params.hasLightColor = true;
        params.lightColor[0] = 1.0f;
        params.lightColor[1] = 0.9f;
        params.lightColor[2] = 0.8f;
        if (maskedMaterial)
        {
            emission.valid = true;
            emission.mean = 1.0f;
            emission.meanBase = 1.0f;
            emission.color[0] = 1.0f;
            emission.color[1] = 0.9f;
            emission.color[2] = 0.8f;
        }
        request.settings = &settings;
        request.params = &params;
        request.lightMaterial = maskedMaterial ? 77u : QR_NO_MATERIAL;
        request.emission = emission;
        request.vertices = &mesh.verts;
        request.indices = &mesh.indices;
        request.cluster = 5u;
        request.budgetRemaining = &budget;
        request.nextUniqueId = &nextUniqueId;
    }

    void Build(std::vector<EditorEmissiveLight> &outLights)
    {
        request.emission = emission;
        request.lightMaterial = emission.valid ? 77u : QR_NO_MATERIAL;
        BuildEditorDynamicMeshAreaLights(request, outLights);
    }
};

bool VerifyDynamicSingleRectAndRotatedStrip()
{
    DynamicDtalTestContext ctx(false);
    DynamicTestRect rect;
    rect.lenU = 32.0f;
    rect.lenV = 16.0f;
    rect.sharedVerts = false;
    AppendDynamicTestRect(ctx.mesh, rect);
    std::vector<EditorEmissiveLight> lights;
    ctx.Build(lights);
    if (!Check(lights.size() == 1u && lights[0].info.numVerts == 4 &&
                   Near(lights[0].info.area, 512.0f, 1e-3f) &&
                   Near(MergedLightWorldArea(lights[0].info), 512.0f, 1e-2f) &&
                   Near(lights[0].info.normal.data[2], 1.0f, 1e-4f) && ctx.budget == 63 &&
                   ctx.nextUniqueId == 9001 && lights[0].isAliasModel,
               "dynamic coplanar rect (unshared verts) must merge into 1 minimal rectangle"))
    {
        return false;
    }

    DynamicDtalTestContext stripCtx(false);
    const float invSqrt2 = 1.0f / std::sqrt(2.0f);
    for (int i = 0; i < 8; i++)
    {
        DynamicTestRect seg;
        seg.origin[0] = 10.0f + float(i) * 8.0f * invSqrt2;
        seg.origin[1] = -5.0f + float(i) * 8.0f * invSqrt2;
        seg.origin[2] = 3.0f;
        seg.uAxis[0] = invSqrt2;
        seg.uAxis[1] = invSqrt2;
        seg.vAxis[0] = -invSqrt2;
        seg.vAxis[1] = invSqrt2;
        seg.lenU = 8.0f;
        seg.lenV = 4.0f;
        seg.uvMin[0] = float(i);
        seg.uvMax[0] = float(i + 1);
        AppendDynamicTestRect(stripCtx.mesh, seg);
    }
    std::vector<EditorEmissiveLight> stripLights;
    stripCtx.Build(stripLights);
    return Check(stripLights.size() == 1u && stripLights[0].info.numVerts == 4 &&
                     Near(stripLights[0].info.area, 256.0f, 1e-2f) &&
                     Near(MergedLightWorldArea(stripLights[0].info), 256.0f, 1e-1f),
                 "rotated 45-deg narrow strip must use minimal-area bounding rectangle, not world AABB");
}

bool VerifyDynamicSegmentedAndSmallTris()
{
    DynamicDtalTestContext segCtx(false);
    segCtx.settings.dtalModelMaxPolys = 8;
    for (int i = 0; i < 8; i++)
    {
        DynamicTestRect seg;
        seg.origin[0] = float(i) * 8.0f;
        seg.lenU = 8.0f;
        seg.lenV = 2.0f;
        seg.uvMin[0] = float(i);
        seg.uvMax[0] = float(i + 1);
        AppendDynamicTestRect(segCtx.mesh, seg);
    }
    std::vector<EditorEmissiveLight> segLights;
    segCtx.Build(segLights);
    if (!Check(segLights.size() == 1u && segLights[0].info.numVerts == 4 &&
                   Near(segLights[0].info.area, 128.0f, 1e-2f) && segCtx.budget == 63,
               "16-triangle segmented strip must collapse to 1 rectangle under maxPolys=8"))
    {
        return false;
    }

    DynamicDtalTestContext smallCtx(false);
    for (int i = 0; i < 4; i++)
    {
        DynamicTestRect seg;
        seg.origin[0] = float(i) * 0.5f;
        seg.lenU = 0.5f;
        seg.lenV = 1.0f;
        seg.uvMin[0] = float(i) * 0.25f;
        seg.uvMax[0] = float(i + 1) * 0.25f;
        AppendDynamicTestRect(smallCtx.mesh, seg);
    }
    std::vector<EditorEmissiveLight> smallLights;
    smallCtx.Build(smallLights);
    if (!Check(smallLights.size() == 1u && smallLights[0].info.numVerts == 4 &&
                   Near(smallLights[0].info.area, 2.0f, 1e-3f),
               "sub-threshold small triangles forming a 2x1 lamp must merge into 1 rectangle"))
    {
        return false;
    }

    DynamicDtalTestContext tCtx(false);
    DynamicTestRect left;
    left.lenU = 2.0f;
    left.lenV = 2.0f;
    AppendDynamicTestRect(tCtx.mesh, left);
    DynamicTestRect rightTop;
    rightTop.origin[0] = 2.0f;
    rightTop.origin[1] = 1.0f;
    rightTop.lenU = 2.0f;
    rightTop.lenV = 1.0f;
    AppendDynamicTestRect(tCtx.mesh, rightTop);
    DynamicTestRect rightBottom;
    rightBottom.origin[0] = 2.0f;
    rightBottom.lenU = 2.0f;
    rightBottom.lenV = 1.0f;
    AppendDynamicTestRect(tCtx.mesh, rightBottom);
    std::vector<EditorEmissiveLight> tLights;
    tCtx.Build(tLights);
    return Check(tLights.size() == 1u && tLights[0].info.numVerts == 4 &&
                     Near(tLights[0].info.area, 8.0f, 1e-3f) &&
                     Near(MergedLightWorldArea(tLights[0].info), 8.0f, 1e-2f),
                 "T-junction coplanar quad must merge into 1 rectangle");
}

bool VerifyDynamicFanAndOctagon()
{
    // 4-triangle fan from center of 8x8 square.
    {
        DynamicDtalTestContext fanCtx(false);
        const float center[3] = { 4.0f, 4.0f, 0.0f };
        const float corners[4][3] = {
            { 0.0f, 0.0f, 0.0f },
            { 8.0f, 0.0f, 0.0f },
            { 8.0f, 8.0f, 0.0f },
            { 0.0f, 8.0f, 0.0f },
        };
        const float centerUv[2] = { 0.5f, 0.5f };
        const float cornerUv[4][2] = { { 0.0f, 0.0f }, { 1.0f, 0.0f }, { 1.0f, 1.0f }, { 0.0f, 1.0f } };
        const float normal[3] = { 0.0f, 0.0f, 1.0f };
        for (int i = 0; i < 4; i++)
        {
            AppendDynamicTestTri(fanCtx.mesh, center, corners[i], corners[(i + 1) % 4], centerUv,
                                 cornerUv[i], cornerUv[(i + 1) % 4], normal);
        }
        std::vector<EditorEmissiveLight> fanLights;
        fanCtx.Build(fanLights);
        if (!Check(fanLights.size() == 1u && fanLights[0].info.numVerts == 4 &&
                       Near(fanLights[0].info.area, 64.0f, 1e-3f) &&
                       Near(MergedLightWorldArea(fanLights[0].info), 64.0f, 1e-2f),
                   "4-triangle center fan must merge into 1 exact square"))
        {
            return false;
        }
    }

    // 8-triangle octagon fan: true MABR is 50 (45-deg rotated), info.area stays 46.
    {
        DynamicDtalTestContext octCtx(false);
        const float verts[8][3] = {
            { 3.0f, 0.0f, 0.0f }, { 5.0f, 0.0f, 0.0f }, { 8.0f, 3.0f, 0.0f }, { 8.0f, 5.0f, 0.0f },
            { 5.0f, 8.0f, 0.0f }, { 3.0f, 8.0f, 0.0f }, { 0.0f, 5.0f, 0.0f }, { 0.0f, 3.0f, 0.0f },
        };
        const float center[3] = { 4.0f, 4.0f, 0.0f };
        const float centerUv[2] = { 0.5f, 0.5f };
        const float normal[3] = { 0.0f, 0.0f, 1.0f };
        for (int i = 0; i < 8; i++)
        {
            const float *a = verts[i];
            const float *b = verts[(i + 1) % 8];
            const float uvA[2] = { a[0] / 8.0f, a[1] / 8.0f };
            const float uvB[2] = { b[0] / 8.0f, b[1] / 8.0f };
            AppendDynamicTestTri(octCtx.mesh, center, a, b, centerUv, uvA, uvB, normal);
        }
        std::vector<EditorEmissiveLight> octLights;
        octCtx.Build(octLights);
        if (!Check(octLights.size() == 1u && octLights[0].info.numVerts == 4 &&
                       Near(octLights[0].info.area, 46.0f, 1e-2f) &&
                       Near(MergedLightWorldArea(octLights[0].info), 50.0f, 5e-2f),
                   "octagon fan must emit 1 MABR rectangle preserving exact area 46 over 50 MABR"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyDynamicLShapeSplit()
{
    DynamicDtalTestContext lCtx(false);
    for (int y = 0; y < 4; y++)
    {
        DynamicTestRect sq;
        sq.origin[1] = float(y) * 4.0f;
        sq.lenU = 4.0f;
        sq.lenV = 4.0f;
        AppendDynamicTestRect(lCtx.mesh, sq);
    }
    for (int x = 1; x < 4; x++)
    {
        DynamicTestRect sq;
        sq.origin[0] = float(x) * 4.0f;
        sq.lenU = 4.0f;
        sq.lenV = 4.0f;
        AppendDynamicTestRect(lCtx.mesh, sq);
    }
    std::vector<EditorEmissiveLight> lLights;
    lCtx.Build(lLights);
    float worldAreaSum = 0.0f;
    bool allQuads = true;
    for (const EditorEmissiveLight &light : lLights)
    {
        allQuads = allQuads && light.info.numVerts == 4 &&
                   Near(MergedLightWorldArea(light.info), light.info.area, 1e-2f);
        worldAreaSum += MergedLightWorldArea(light.info);
    }
    return Check(lLights.size() == 2u && allQuads && Near(SumDtalAreas(lLights), 112.0f, 1e-2f) &&
                     Near(worldAreaSum, 112.0f, 1e-1f),
                 "L-shaped lamp must split into 2 dense rectangles without phantom center");
}

bool VerifyDynamicNonConvexShapes()
{
    if (!VerifyDynamicLShapeSplit())
    {
        return false;
    }

    // Two parallel strips separated by 4 units and corner-touching squares must stay separate.
    {
        DynamicDtalTestContext twoCtx(false);
        DynamicTestRect a;
        a.lenU = 32.0f;
        a.lenV = 4.0f;
        AppendDynamicTestRect(twoCtx.mesh, a);
        DynamicTestRect b;
        b.origin[1] = 8.0f;
        b.lenU = 32.0f;
        b.lenV = 4.0f;
        AppendDynamicTestRect(twoCtx.mesh, b);
        std::vector<EditorEmissiveLight> twoLights;
        twoCtx.Build(twoLights);
        if (!Check(twoLights.size() == 2u && Near(SumDtalAreas(twoLights), 256.0f, 1e-2f),
                   "parallel separated strips must remain 2 distinct rectangles"))
        {
            return false;
        }

        DynamicDtalTestContext cornerCtx(false);
        DynamicTestRect c1;
        c1.lenU = 4.0f;
        c1.lenV = 4.0f;
        AppendDynamicTestRect(cornerCtx.mesh, c1);
        DynamicTestRect c2;
        c2.origin[0] = 4.0f;
        c2.origin[1] = 4.0f;
        c2.lenU = 4.0f;
        c2.lenV = 4.0f;
        AppendDynamicTestRect(cornerCtx.mesh, c2);
        std::vector<EditorEmissiveLight> cornerLights;
        cornerCtx.Build(cornerLights);
        if (!Check(cornerLights.size() == 2u && Near(SumDtalAreas(cornerLights), 32.0f, 1e-2f),
                   "corner-touching squares must not merge"))
        {
            return false;
        }
    }

    // Isolated single triangle must stay 3-vertex triangle.
    {
        DynamicDtalTestContext singleCtx(false);
        const float p0[3] = { 0.0f, 0.0f, 0.0f };
        const float p1[3] = { 4.0f, 0.0f, 0.0f };
        const float p2[3] = { 0.0f, 4.0f, 0.0f };
        const float uv0[2] = { 0.0f, 0.0f };
        const float uv1[2] = { 1.0f, 0.0f };
        const float uv2[2] = { 0.0f, 1.0f };
        const float normal[3] = { 0.0f, 0.0f, 1.0f };
        AppendDynamicTestTri(singleCtx.mesh, p0, p1, p2, uv0, uv1, uv2, normal);
        std::vector<EditorEmissiveLight> singleLights;
        singleCtx.Build(singleLights);
        if (!Check(singleLights.size() == 1u && singleLights[0].info.numVerts == 3 &&
                       Near(singleLights[0].info.area, 8.0f, 1e-3f),
                   "isolated single triangle must remain a 3-vertex triangle"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyDynamicAnglesAndDirectional()
{
    DynamicDtalTestContext cornerCtx(false);
    DynamicTestRect wall;
    wall.origin[2] = 8.0f;
    wall.uAxis[0] = 0.0f;
    wall.uAxis[1] = 1.0f;
    wall.vAxis[0] = 0.0f;
    wall.vAxis[1] = 0.0f;
    wall.vAxis[2] = 1.0f;
    wall.lenU = 4.0f;
    wall.lenV = 2.0f;
    AppendDynamicTestRect(cornerCtx.mesh, wall);
    DynamicTestRect ceil;
    ceil.origin[2] = 10.0f;
    ceil.uAxis[0] = 1.0f;
    ceil.uAxis[1] = 0.0f;
    ceil.uAxis[2] = 0.0f;
    ceil.vAxis[0] = 0.0f;
    ceil.vAxis[1] = 1.0f;
    ceil.vAxis[2] = 0.0f;
    ceil.lenU = 2.0f;
    ceil.lenV = 4.0f;
    AppendDynamicTestRect(cornerCtx.mesh, ceil);
    std::vector<EditorEmissiveLight> nonDirLights;
    cornerCtx.Build(nonDirLights);
    if (!Check(nonDirLights.size() == 2u,
               "non-directional 90-deg corner must stay 2 separate lights"))
    {
        return false;
    }

    DynamicDtalTestContext dirCtx(false);
    dirCtx.params.lightProjector = true;
    dirCtx.params.lightFocus = 25.0f;
    AppendDynamicTestRect(dirCtx.mesh, wall);
    AppendDynamicTestRect(dirCtx.mesh, ceil);
    std::vector<EditorEmissiveLight> dirLights;
    dirCtx.Build(dirLights);
    return Check(dirLights.size() == 1u,
                 "directional 90-deg corner must continue merging via directional path");
}

bool VerifyDynamicOpposingAndCylinder()
{
    DynamicDtalTestContext oppCtx(false);
    DynamicTestRect front;
    front.lenU = 4.0f;
    front.lenV = 4.0f;
    AppendDynamicTestRect(oppCtx.mesh, front);
    DynamicTestRect back;
    back.uAxis[0] = -1.0f;
    back.vAxis[1] = -1.0f;
    back.lenU = 4.0f;
    back.lenV = 4.0f;
    AppendDynamicTestRect(oppCtx.mesh, back);
    std::vector<EditorEmissiveLight> oppLights;
    oppCtx.Build(oppLights);
    if (!Check(oppLights.size() == 2u, "opposing 180-deg faces must stay separate"))
    {
        return false;
    }

    DynamicDtalTestContext cylCtx(false);
    cylCtx.settings.dtalModelMaxPolys = 64;
    constexpr int kCylSegments = 72;
    constexpr float kPi = 3.14159265358979323846f;
    constexpr float kRadius = 32.0f;
    for (int i = 0; i < kCylSegments; i++)
    {
        const float a0 = 2.0f * kPi * float(i) / float(kCylSegments);
        const float a1 = 2.0f * kPi * float(i + 1) / float(kCylSegments);
        const float mid = 0.5f * (a0 + a1);
        const float chord = 2.0f * kRadius * std::sin(0.5f * (a1 - a0));
        DynamicTestRect seg;
        seg.origin[0] = kRadius * std::cos(a0);
        seg.origin[1] = kRadius * std::sin(a0);
        seg.uAxis[0] = -std::sin(mid);
        seg.uAxis[1] = std::cos(mid);
        seg.vAxis[0] = 0.0f;
        seg.vAxis[1] = 0.0f;
        seg.vAxis[2] = 1.0f;
        seg.lenU = chord;
        seg.lenV = 8.0f;
        AppendDynamicTestRect(cylCtx.mesh, seg);
    }
    std::vector<EditorEmissiveLight> cylLights;
    cylCtx.Build(cylLights);
    bool hasOppositeNormals = false;
    for (size_t i = 0; i < cylLights.size(); i++)
    {
        for (size_t j = i + 1; j < cylLights.size(); j++)
        {
            const float *na = cylLights[i].info.normal.data;
            const float *nb = cylLights[j].info.normal.data;
            if (na[0] * nb[0] + na[1] * nb[1] + na[2] * nb[2] < -0.9f)
            {
                hasOppositeNormals = true;
            }
        }
    }
    return Check(cylLights.size() >= 24u && hasOppositeNormals,
                 "smooth 5-deg cylinder segments must not collapse into one plane");
}

bool VerifyDynamicMaskedUvAtlas()
{
    DynamicDtalTestContext maskedCtx(true);
    DynamicTestRect rect;
    rect.lenU = 16.0f;
    rect.lenV = 8.0f;
    rect.uvMin[0] = 10.0f;
    rect.uvMin[1] = 20.0f;
    rect.uvMax[0] = 11.0f;
    rect.uvMax[1] = 21.0f;
    AppendDynamicTestRect(maskedCtx.mesh, rect);
    std::vector<EditorEmissiveLight> lights;
    maskedCtx.Build(lights);
    if (!Check(lights.size() == 1u && lights[0].info.numVerts == 4 &&
                   lights[0].info.material == 77u,
               "masked atlas UV rectangle must merge into 1 textured quad"))
    {
        return false;
    }
    const DynamicTestUvBounds bounds = ComputeDynamicUvBounds(lights[0].info);
    return Check(Near(bounds.uMin, 10.0f, 1e-3f) && Near(bounds.uMax, 11.0f, 1e-3f) &&
                     Near(bounds.vMin, 20.0f, 1e-3f) && Near(bounds.vMax, 21.0f, 1e-3f) &&
                     Near(MergedLightWorldArea(lights[0].info), 128.0f, 1e-2f),
                 "masked atlas UV rectangle must preserve UV affine map");
}

bool VerifyDynamicMaskedUvRotated()
{
    DynamicDtalTestContext rotMasked(true);
    const float invSqrt2 = 1.0f / std::sqrt(2.0f);
    DynamicTestRect rotRect;
    rotRect.origin[0] = 4.0f;
    rotRect.origin[1] = -2.0f;
    rotRect.origin[2] = 6.0f;
    rotRect.uAxis[0] = invSqrt2;
    rotRect.uAxis[1] = invSqrt2;
    rotRect.vAxis[0] = -invSqrt2;
    rotRect.vAxis[1] = invSqrt2;
    rotRect.lenU = 32.0f;
    rotRect.lenV = 8.0f;
    rotRect.uvMin[0] = 2.0f;
    rotRect.uvMin[1] = 5.0f;
    rotRect.uvMax[0] = 6.0f;
    rotRect.uvMax[1] = 6.0f;
    AppendDynamicTestRect(rotMasked.mesh, rotRect);
    std::vector<EditorEmissiveLight> rotLights;
    rotMasked.Build(rotLights);
    if (!Check(rotLights.size() == 1u && rotLights[0].info.numVerts == 4,
               "rotated 45-deg masked rectangle must merge into 1 quad"))
    {
        return false;
    }
    const DynamicTestUvBounds rotBounds = ComputeDynamicUvBounds(rotLights[0].info);
    return Check(Near(rotBounds.uMin, 2.0f, 1e-3f) && Near(rotBounds.uMax, 6.0f, 1e-3f) &&
                     Near(rotBounds.vMin, 5.0f, 1e-3f) && Near(rotBounds.vMax, 6.0f, 1e-3f) &&
                     Near(MergedLightWorldArea(rotLights[0].info), 256.0f, 1e-1f),
                 "rotated 45-deg masked rectangle must preserve non-axis-aligned UV affine map");
}

bool VerifyDynamicMaskedUvAtlasAndRepeat()
{
    if (!VerifyDynamicMaskedUvAtlas() || !VerifyDynamicMaskedUvRotated())
    {
        return false;
    }

    DynamicDtalTestContext repeatCtx(true);
    DynamicTestRect left;
    left.lenU = 16.0f;
    left.lenV = 8.0f;
    AppendDynamicTestRect(repeatCtx.mesh, left);
    DynamicTestRect right;
    right.origin[0] = 16.0f;
    right.lenU = 16.0f;
    right.lenV = 8.0f;
    AppendDynamicTestRect(repeatCtx.mesh, right);
    std::vector<EditorEmissiveLight> repeatLights;
    repeatCtx.Build(repeatLights);
    const DynamicTestUvBounds repeatBounds =
        repeatLights.size() == 1u ? ComputeDynamicUvBounds(repeatLights[0].info)
                                  : DynamicTestUvBounds{};
    return Check(repeatLights.size() == 1u && repeatLights[0].info.numVerts == 4 &&
                     Near(repeatBounds.uMin, 0.0f, 1e-3f) && Near(repeatBounds.uMax, 2.0f, 1e-3f) &&
                     Near(MergedLightWorldArea(repeatLights[0].info), 256.0f, 1e-2f),
                 "repeating 2-tile masked strip must merge into 1 rectangle spanning [0..2] UV");
}

bool VerifyDynamicMaskedMirroredUv()
{
    DynamicTestRect left;
    left.lenU = 16.0f;
    left.lenV = 8.0f;
    DynamicTestRect right;
    right.origin[0] = 16.0f;
    right.lenU = 16.0f;
    right.lenV = 8.0f;
    right.uvFlipU = true;

    DynamicDtalTestContext maskedMirror(true);
    AppendDynamicTestRect(maskedMirror.mesh, left);
    AppendDynamicTestRect(maskedMirror.mesh, right);
    std::vector<EditorEmissiveLight> maskedLights;
    maskedMirror.Build(maskedLights);
    if (!Check(maskedLights.size() == 2u && maskedLights[0].info.numVerts == 4 &&
                   maskedLights[1].info.numVerts == 4 &&
                   Near(SumDtalAreas(maskedLights), 256.0f, 1e-2f),
               "mirrored UV halves under masked material must remain 2 clean rectangles"))
    {
        return false;
    }

    DynamicDtalTestContext plainMirror(false);
    AppendDynamicTestRect(plainMirror.mesh, left);
    AppendDynamicTestRect(plainMirror.mesh, right);
    std::vector<EditorEmissiveLight> plainLights;
    plainMirror.Build(plainLights);
    return Check(plainLights.size() == 1u && plainLights[0].info.numVerts == 4 &&
                     Near(MergedLightWorldArea(plainLights[0].info), 256.0f, 1e-2f),
                 "mirrored UV halves under unmasked material must merge geometrically");
}

bool VerifyDynamicGlowClipping()
{
    DynamicDtalTestContext glowCtx(true);
    glowCtx.emission.mean = 1.0f;
    glowCtx.emission.hasGlow = true;
    glowCtx.emission.glowUvMin[0] = 0.25f;
    glowCtx.emission.glowUvMin[1] = 0.25f;
    glowCtx.emission.glowUvMax[0] = 0.75f;
    glowCtx.emission.glowUvMax[1] = 0.75f;
    glowCtx.emission.glowMean = 4.0f;
    DynamicTestRect lamp;
    lamp.lenU = 16.0f;
    lamp.lenV = 16.0f;
    AppendDynamicTestRect(glowCtx.mesh, lamp);
    DynamicTestRect frame;
    frame.origin[1] = 16.0f;
    frame.lenU = 16.0f;
    frame.lenV = 4.0f;
    frame.uvMin[0] = 0.0f;
    frame.uvMin[1] = 0.0f;
    frame.uvMax[0] = 0.2f;
    frame.uvMax[1] = 0.2f;
    AppendDynamicTestRect(glowCtx.mesh, frame);
    std::vector<EditorEmissiveLight> glowLights;
    glowCtx.Build(glowLights);
    const DynamicTestWorldBounds wb =
        glowLights.size() == 1u ? ComputeDynamicWorldBounds(glowLights[0].info)
                                : DynamicTestWorldBounds{};
    const bool cornersInGlowRect = glowLights.size() == 1u && glowLights[0].info.numVerts == 4 &&
                                   Near(wb.xMin, 4.0f, 1e-2f) && Near(wb.xMax, 12.0f, 1e-2f) &&
                                   Near(wb.yMin, 4.0f, 1e-2f) && Near(wb.yMax, 12.0f, 1e-2f);
    if (!Check(glowLights.size() == 1u && cornersInGlowRect &&
                   Near(glowLights[0].info.area, 64.0f, 1e-2f) &&
                   Near(glowLights[0].info.meanEmiss, 4.0f, 1e-4f) &&
                   Near(MergedLightWorldArea(glowLights[0].info), 64.0f, 1e-2f),
               "glow clipping must discard dark frame and emit 1 clipped 8x8 glowing rectangle"))
    {
        return false;
    }

    DynamicDtalTestContext darkCtx(true);
    darkCtx.emission.mean = 1.0f;
    darkCtx.emission.hasGlow = true;
    darkCtx.emission.glowUvMin[0] = 0.25f;
    darkCtx.emission.glowUvMin[1] = 0.25f;
    darkCtx.emission.glowUvMax[0] = 0.75f;
    darkCtx.emission.glowUvMax[1] = 0.75f;
    darkCtx.emission.glowMean = 4.0f;
    DynamicTestRect darkRect;
    darkRect.lenU = 16.0f;
    darkRect.lenV = 16.0f;
    darkRect.uvMin[0] = 0.8f;
    darkRect.uvMin[1] = 0.8f;
    darkRect.uvMax[0] = 1.0f;
    darkRect.uvMax[1] = 1.0f;
    AppendDynamicTestRect(darkCtx.mesh, darkRect);
    std::vector<EditorEmissiveLight> darkLights;
    darkCtx.Build(darkLights);
    return Check(darkLights.empty(),
                 "face completely outside glowUv must be discarded when hasGlow is active");
}

EditorSurfaceFace MakeTriDtalFace(const std::array<QrFloat3D, 3> &pts,
                                  const std::array<QrFloat2D, 3> &uvs, const float normal[3])
{
    EditorSurfaceFace face;
    std::copy_n(normal, 3, face.normal);
    face.positions.assign(pts.begin(), pts.end());
    face.texCoords.assign(uvs.begin(), uvs.end());
    return face;
}

bool VerifyAliasStaticCoplanarMergeParity()
{
    EditorScene scene;
    EditorAliasInstance inst;
    inst.modelName = "progs/testlamp.ase";
    inst.textureName = "progs/testlamp.ase:frame0";
    inst.uniqueID = 100u;
    inst.aliasInstanceId = 1u;
    scene.aliasInstances.push_back(inst);

    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    EditorSurfaceFace mainA = MakeTriDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 16.0f, 0.0f, 0.0f } },
          QrFloat3D{ { 16.0f, 16.0f, 0.0f } } },
        { QrFloat2D{ { 0.0f, 0.0f } }, QrFloat2D{ { 1.0f, 0.0f } }, QrFloat2D{ { 1.0f, 1.0f } } },
        normal);
    EditorSurfaceFace mainB = MakeTriDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 16.0f, 16.0f, 0.0f } },
          QrFloat3D{ { 0.0f, 16.0f, 0.0f } } },
        { QrFloat2D{ { 0.0f, 0.0f } }, QrFloat2D{ { 1.0f, 1.0f } }, QrFloat2D{ { 0.0f, 1.0f } } },
        normal);
    EditorSurfaceFace darkFace = MakeTriDtalFace(
        { QrFloat3D{ { 0.0f, 16.0f, 0.0f } }, QrFloat3D{ { 16.0f, 16.0f, 0.0f } },
          QrFloat3D{ { 16.0f, 22.0f, 0.0f } } },
        { QrFloat2D{ { 0.0f, 0.0f } }, QrFloat2D{ { 0.2f, 0.0f } }, QrFloat2D{ { 0.2f, 0.2f } } },
        normal);
    mainA.aliasInstanceId = 1u;
    mainB.aliasInstanceId = 1u;
    darkFace.aliasInstanceId = 1u;

    EditorSurface surf;
    surf.textureName = "progs/testlamp.ase:frame0";
    surf.faces = { mainA, mainB };
    scene.surfaces.push_back(std::move(surf));

    EditorMaterialTable materials;
    const int32_t matIdx = materials.Ensure("progs/testlamp.ase:frame0");
    EditorMaterialParams &params = materials.At(size_t(matIdx));
    params.enabled = true;
    params.luma = true;
    params.lightBrightness = 4.0f;
    params.hasLightColor = true;
    params.lightColor[0] = 1.0f;
    params.lightColor[1] = 0.9f;
    params.lightColor[2] = 0.8f;

    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    settings.modelLights = true;

    EditorDtalMaterialLookup lookup;
    EditorDtalBuildResult unmaskedOut;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, unmaskedOut);
    if (!Check(unmaskedOut.emissiveLights.size() == 1u &&
                   unmaskedOut.emissiveLights[0].info.numVerts == 4 &&
                   Near(unmaskedOut.emissiveLights[0].info.area, 256.0f, 1e-2f),
               "static alias non-directional coplanar triangles must merge into 1 rectangle"))
    {
        return false;
    }

    lookup.surfaceMaterial = [](const EditorSurface &, const EditorMaterialParams &) {
        return QrMaterial(77u);
    };
    lookup.materialEmission = [](QrMaterial) {
        EditorMaterialEmission em;
        em.valid = true;
        em.mean = 1.0f;
        em.meanBase = 1.0f;
        em.hasGlow = true;
        em.glowUvMin[0] = 0.25f;
        em.glowUvMin[1] = 0.25f;
        em.glowUvMax[0] = 0.75f;
        em.glowUvMax[1] = 0.75f;
        em.glowMean = 4.0f;
        return em;
    };
    scene.surfaces[0].faces = { mainA, mainB, darkFace };
    EditorDtalBuildResult maskedOut;
    BuildEditorSceneEmissiveLights(scene, materials, settings, lookup, maskedOut);
    return Check(maskedOut.emissiveLights.size() == 1u &&
                     maskedOut.emissiveLights[0].info.numVerts == 4 &&
                     maskedOut.emissiveLights[0].info.material == 77u &&
                     Near(maskedOut.emissiveLights[0].info.area, 64.0f, 1e-2f) &&
                     Near(maskedOut.emissiveLights[0].info.meanEmiss, 4.0f, 1e-4f) &&
                     Near(MergedLightWorldArea(maskedOut.emissiveLights[0].info), 64.0f, 1e-2f),
                 "static alias glow-clipped non-directional triangles must discard dark face and merge");
}

bool TestDynamicMeshCoplanarAreaLightMerge()
{
    return VerifyDynamicSingleRectAndRotatedStrip() && VerifyDynamicSegmentedAndSmallTris() &&
           VerifyDynamicFanAndOctagon() && VerifyDynamicNonConvexShapes() &&
           VerifyDynamicAnglesAndDirectional() && VerifyDynamicOpposingAndCylinder() &&
           VerifyDynamicMaskedUvAtlasAndRepeat() && VerifyDynamicMaskedMirroredUv() &&
           VerifyDynamicGlowClipping() && VerifyAliasStaticCoplanarMergeParity();
}

bool CheckMultiLightHeatHazeBatch(EditorLight &lightA, EditorLight &lightB)
{
    lightA.heatHaze = true;
    lightB.heatHaze = false;
    lightA.heatHazeStrength = 1.0f;
    lightB.heatHazeStrength = 2.5f;
    const std::vector<const EditorLight *> constPtrs = { &lightA, &lightB };
    const MultiLightAggregate agg = AggregateMultiLightState(constPtrs);
    if (!Check(agg.anyHeatHaze && agg.mixedHeatHaze && agg.mixedHeatHazeStrength,
               "AggregateMultiLightState must track mixed Heat Haze state"))
    {
        return false;
    }

    const std::vector<EditorLight *> mutPtrs = { &lightA, &lightB };
    ApplyBatchLightHeatHaze(mutPtrs, true);
    ApplyBatchLightHeatHazeStrength(mutPtrs, 3.2f);
    ApplyBatchLightHeatHazeRadius(mutPtrs, 1.4f);
    ApplyBatchLightHeatHazeHeight(mutPtrs, 2.8f);
    return Check(lightA.heatHaze && lightB.heatHaze &&
                     Near(lightA.heatHazeStrength, 3.2f, 1e-4f) &&
                     Near(lightB.heatHazeRadius, 1.4f, 1e-4f) &&
                     Near(lightB.heatHazeHeight, 2.8f, 1e-4f),
                 "ApplyBatchLightHeatHaze* must update every selected light");
}

bool CheckPropagatedPeerProperties(const EditorLight &peer, const EditorLight &untouched)
{
    if (!peer.heatHaze || !peer.lightShafts || !peer.spot || peer.style != 4)
    {
        return false;
    }
    if (!Near(peer.heatHazeStrength, 2.25f, 1e-4f) ||
        !Near(peer.heatHazeRadius, 1.35f, 1e-4f) ||
        !Near(peer.heatHazeHeight, 3.1f, 1e-4f))
    {
        return false;
    }
    if (!Near(peer.lightShaftsPower, 4.0f, 1e-4f) ||
        !Near(peer.lightShaftsDistance, 12.0f, 1e-4f) ||
        !Near(peer.lightShaftsFalloff, 1.75f, 1e-4f) ||
        !Near(peer.angleInner, 15.0f, 1e-4f) ||
        !Near(peer.position[0], 128.0f, 1e-4f))
    {
        return false;
    }
    return !untouched.heatHaze && !untouched.lightShafts && !untouched.spot;
}

bool TestMapLightGroupEditAllProperties()
{
    EditorScene scene;
    std::vector<EditorLight> lights(3);
    lights[0].className = "light_torch_small_walltorch";
    lights[1].className = "light_torch_small_walltorch";
    lights[2].className = "light";
    lights[1].position[0] = 128.0f;

    const EditorLight before = lights[0];
    lights[0].heatHaze = true;
    lights[0].heatHazeStrength = 2.25f;
    lights[0].heatHazeRadius = 1.35f;
    lights[0].heatHazeHeight = 3.1f;
    lights[0].lightShafts = true;
    lights[0].lightShaftsPower = 4.0f;
    lights[0].lightShaftsDistance = 12.0f;
    lights[0].lightShaftsFalloff = 1.75f;
    lights[0].spot = true;
    lights[0].angleInner = 15.0f;
    lights[0].angleOuter = 45.0f;
    lights[0].style = 4;

    const size_t updated = PropagateMapLightClassEdit(scene, lights, 0u, before);
    return Check(updated == 1u && CheckPropagatedPeerProperties(lights[1], lights[2]),
                 "PropagateMapLightClassEdit must propagate Heat Haze and Light Shafts to peers") &&
           CheckMultiLightHeatHazeBatch(lights[0], lights[2]);
}

struct SteamDiscoveryTestDir
{
    std::filesystem::path root;
    explicit SteamDiscoveryTestDir(const char *name)
        : root(std::filesystem::temp_directory_path() / name)
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
        std::filesystem::create_directories(root, ec);
    }
    ~SteamDiscoveryTestDir()
    {
        std::error_code ec;
        std::filesystem::remove_all(root, ec);
    }
};

std::string g_mockAdapterDefaultGameDir;

std::string MockFindAdapterDefaultGameDir()
{
    return g_mockAdapterDefaultGameDir;
}

bool CheckBrowserEntryLabelFormatting()
{
    return Check(FormatEditorBrowserEntryLabel("ad", true) == "ad/", "dir label trailing slash") &&
           Check(FormatEditorBrowserEntryLabel("e1m1.bsp", false) == "e1m1.bsp",
                 "file label unchanged");
}

bool CheckSteamRootAndVdfLookup()
{
    SteamDiscoveryTestDir tmp("qray_steam_discovery_test");
    std::error_code ec;

    const std::filesystem::path directRoot = tmp.root / "steam_direct";
    const std::filesystem::path customInstall =
        directRoot / "steamapps" / "common" / "QuakeCustom";
    std::filesystem::create_directories(customInstall, ec);
    {
        std::ofstream acf(directRoot / "steamapps" / "appmanifest_2310.acf");
        acf << "\"AppState\"\n{\n\t\"installdir\"\t\t\"QuakeCustom\"\n}\n";
    }

    const std::string foundDirect =
        FindSteamAppInRoots({ directRoot.string() }, 2310u, "Quake");
    if (!Check(std::filesystem::weakly_canonical(foundDirect, ec) ==
                   std::filesystem::weakly_canonical(customInstall, ec),
               "direct appmanifest installdir lookup"))
    {
        return false;
    }

    const std::filesystem::path mainSteam = tmp.root / "steam_main";
    const std::filesystem::path extraLib = tmp.root / "steam_extra";
    const std::filesystem::path extraQuake = extraLib / "steamapps" / "common" / "Quake";
    std::filesystem::create_directories(mainSteam / "config", ec);
    std::filesystem::create_directories(extraQuake, ec);
    {
        std::string vdfLib = extraLib.string();
        std::string escaped;
        for (char c : vdfLib)
        {
            if (c == '\\')
            {
                escaped.push_back('\\');
            }
            escaped.push_back(c);
        }
        std::ofstream vdf(mainSteam / "config" / "libraryfolders.vdf");
        vdf << "\"libraryfolders\"\n{\n\t\"1\"\n\t{\n\t\t\"path\"\t\t\"" << escaped
            << "\"\n\t}\n}\n";
    }

    const std::string foundVdf = FindSteamAppInRoots({ mainSteam.string() }, 2310u, "Quake");
    if (!Check(std::filesystem::weakly_canonical(foundVdf, ec) ==
                   std::filesystem::weakly_canonical(extraQuake, ec),
               "secondary libraryfolders.vdf lookup"))
    {
        return false;
    }

    const std::string missing =
        FindSteamAppInRoots({ (tmp.root / "does_not_exist").string() }, 2310u, "Quake");
    return Check(missing.empty(), "missing steam root returns empty");
}

bool CheckQuakeFlavorSelectionAndAdapterHook()
{
    SteamDiscoveryTestDir tmp("qray_steam_flavor_test");
    std::error_code ec;

    const std::filesystem::path classicOnly = tmp.root / "quake_classic";
    std::filesystem::create_directories(classicOnly / "id1", ec);
    if (!Check(std::filesystem::weakly_canonical(
                   SelectQuakeGameDirectoryFromRoot(classicOnly.string()), ec) ==
                   std::filesystem::weakly_canonical(classicOnly, ec),
               "classic root selected when rerelease absent"))
    {
        return false;
    }

    const std::filesystem::path remasteredRoot = tmp.root / "quake_remastered";
    const std::filesystem::path rereleaseDir = remasteredRoot / "rerelease";
    std::filesystem::create_directories(rereleaseDir / "id1", ec);
    {
        std::ofstream kpf(rereleaseDir / "QuakeEX.kpf");
        kpf << "KPF";
    }
    if (!Check(std::filesystem::weakly_canonical(
                   SelectQuakeGameDirectoryFromRoot(remasteredRoot.string()), ec) ==
                   std::filesystem::weakly_canonical(rereleaseDir, ec),
               "rerelease preferred when QuakeEX.kpf or id1 exists"))
    {
        return false;
    }

    {
        EditorFormatAdapter noHookAdapter;
        ScopedFormatAdapterGuard guard(noHookAdapter);
        if (!Check(FindEditorDefaultGameDirectory().empty(),
                   "external adapter without findDefaultGameDir skips Q1 Steam fallback"))
        {
            return false;
        }
    }

    {
        g_mockAdapterDefaultGameDir = rereleaseDir.string();
        EditorFormatAdapter customHookAdapter;
        customHookAdapter.findDefaultGameDir = MockFindAdapterDefaultGameDir;
        ScopedFormatAdapterGuard guard(customHookAdapter);
        const std::string resolved = FindEditorDefaultGameDirectory();
        if (!Check(std::filesystem::weakly_canonical(resolved, ec) ==
                       std::filesystem::weakly_canonical(rereleaseDir, ec),
                   "external adapter findDefaultGameDir honored"))
        {
            return false;
        }
    }

    return true;
}

bool TestSteamDiscoveryAndBrowserLabels()
{
    return CheckBrowserEntryLabelFormatting() && CheckSteamRootAndVdfLookup() &&
           CheckQuakeFlavorSelectionAndAdapterHook();
}

bool VerifySwitchModLabelCase(const std::vector<std::string> &dirs,
                              const std::vector<std::string> &expected, const char *caseName)
{
    const std::vector<std::string> actual = FormatEditorSwitchModLabels(dirs);
    if (!Check(actual.size() == expected.size(), caseName))
    {
        return false;
    }
    for (size_t i = 0; i < expected.size(); ++i)
    {
        if (!Check(actual[i] == expected[i], caseName))
        {
            return false;
        }
    }
    return true;
}

bool TestFormatEditorSwitchModLabels()
{
    return VerifySwitchModLabelCase(
               { "/games/Quake/ad", "/games/Quake/dopa", "/games/Quake/mg1" },
               { "ad", "dopa", "mg1" }, "unique mod names") &&
           VerifySwitchModLabelCase(
               { "/steam/Quake/id1", "/steam/Quake/hipnotic", "/steam/Quake/rerelease/id1",
                 "/steam/Quake/rerelease/hipnotic", "/steam/Quake/rerelease/mg1" },
               { "id1 (Quake)", "hipnotic (Quake)", "id1 (rerelease)", "hipnotic (rerelease)",
                 "mg1" },
               "steam Quake + rerelease mod names") &&
           VerifySwitchModLabelCase(
               { "/work/a/build/id1", "/work/b/build/id1" },
               { "id1 (a/build)", "id1 (b/build)" }, "matching parent mod names") &&
           VerifySwitchModLabelCase(
               { "/steam/Quake/ID1", "/steam/Quake/rerelease/id1" },
               { "ID1 (Quake)", "id1 (rerelease)" }, "case-insensitive mod names");
}

bool VerifyLightTabPredicates()
{
    for (int32_t tab = 0; tab < int32_t(EditorLightTab::Count); ++tab)
    {
        const auto tabEnum = static_cast<EditorLightTab>(tab);
        const bool expectSel = (tabEnum == EditorLightTab::Entity || tabEnum == EditorLightTab::Custom);
        const bool expectGi = (tabEnum == EditorLightTab::LocalGi);
        if (!Check(IsEditorLightSelectionTab(tab) == expectSel &&
                       IsEditorLightLocalGiTab(tab) == expectGi,
                   "Light Editor tab predicate mismatch"))
        {
            return false;
        }
    }
    return true;
}

bool VerifyLightTabBarLayoutAtResolution(float displayW, float displayH)
{
    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(displayW, displayH);
    EditorGuiApplyStyle(displayW, displayH);
    ImGui::NewFrame();

    bool ok = EditorGuiBeginPanel("LIGHT EDITOR", displayW, displayH);
    if (ok)
    {
        const ImGuiStyle &style = ImGui::GetStyle();
        const ImVec2 startPos = ImGui::GetCursorScreenPos();
        const float rowAvail = ImGui::GetContentRegionAvail().x;
        const float frameH = ImGui::GetFrameHeight();
        int32_t activeTab = int32_t(EditorLightTab::Global);
        bool resetClicked = false;
        EditorGuiTabs(kEditorLightTabLabels, int32_t(EditorLightTab::Count), &activeTab, true,
                      &resetClicked, "Reset");
        const ImVec2 endMax = ImGui::GetItemRectMax();
        const float totalH = endMax.y - startPos.y;
        const float row0H = std::max(frameH, EditorGuiIconButtonSize());
        const float maxTwoRowH = row0H + style.ItemSpacing.y + frameH + 2.0f;
        ok &= Check(endMax.x <= startPos.x + rowAvail + 1.0f,
                    "Light Editor tab bar overflowed panel width");
        ok &= Check(totalH > frameH * 1.5f && totalH <= maxTwoRowH,
                    "Light Editor 7-tab bar should wrap cleanly into 2 balanced rows");
    }
    EditorGuiEndPanel();
    ImGui::Render();
    return ok;
}

void MutateAllLightTabDomains(EditorRenderSettings &s, EditorSunState &sun)
{
    s.brightness = 2.2f;
    s.restirGi = true;
    s.ssdo = false;
    s.tonemapWhite = 12.0f;
    s.hdrPeakNits = 1600.0f;

    s.skyType = QR_SKY_TYPE_CUBEMAP;
    s.skyScale = 3.5f;
    s.sunDiscScale = 9.0f;
    s.starsEnabled = false;
    s.planetEnabled = true;
    sun.enabled = true;
    sun.pitch = 110.0f;

    s.clouds = false;
    s.cloudsCoverage = 0.85f;
    s.cirrusEnabled = true;
    s.godRays = false;
    s.lightShafts = false;
    s.fogEnabled = true;
    s.fogDensity = 0.42f;
}

bool IsGlobalDomainBaseline(const EditorRenderSettings &s, const EditorRenderSettings &base)
{
    return Near(s.brightness, base.brightness) && s.restirGi == base.restirGi &&
           s.ssdo == base.ssdo && Near(s.tonemapWhite, base.tonemapWhite) &&
           Near(s.hdrPeakNits, base.hdrPeakNits);
}

bool IsGlobalDomainMutated(const EditorRenderSettings &s)
{
    return Near(s.brightness, 2.2f) && s.restirGi && !s.ssdo &&
           Near(s.tonemapWhite, 12.0f) && Near(s.hdrPeakNits, 1600.0f);
}

bool IsSkySunDomainBaseline(const EditorRenderSettings &s, const EditorRenderSettings &base,
                            const EditorSunState &sun, const EditorSunState &baseSun)
{
    return s.skyType == base.skyType && Near(s.skyScale, base.skyScale) &&
           Near(s.sunDiscScale, base.sunDiscScale) && s.starsEnabled == base.starsEnabled &&
           s.planetEnabled == base.planetEnabled && sun == baseSun;
}

bool IsSkySunDomainMutated(const EditorRenderSettings &s, const EditorSunState &sun)
{
    return s.skyType == QR_SKY_TYPE_CUBEMAP && Near(s.skyScale, 3.5f) &&
           Near(s.sunDiscScale, 9.0f) && !s.starsEnabled && s.planetEnabled &&
           sun.enabled && Near(sun.pitch, 110.0f);
}

bool IsCloudsFogDomainBaseline(const EditorRenderSettings &s, const EditorRenderSettings &base)
{
    return s.clouds == base.clouds && Near(s.cloudsCoverage, base.cloudsCoverage) &&
           s.cirrusEnabled == base.cirrusEnabled && s.godRays == base.godRays &&
           s.lightShafts == base.lightShafts && s.fogEnabled == base.fogEnabled &&
           Near(s.fogDensity, base.fogDensity);
}

bool IsCloudsFogDomainMutated(const EditorRenderSettings &s)
{
    return !s.clouds && Near(s.cloudsCoverage, 0.85f) && s.cirrusEnabled && !s.godRays &&
           !s.lightShafts && s.fogEnabled && Near(s.fogDensity, 0.42f);
}

bool VerifyScopedLightTabResets()
{
    const EditorRenderSettings base;
    const EditorSunState baseSun;

    EditorRenderSettings s = base;
    EditorSunState sun = baseSun;
    MutateAllLightTabDomains(s, sun);
    ResetEditorGlobalLightingSettings(s, base);
    const bool globalResetOk =
        Check(IsGlobalDomainBaseline(s, base), "Global reset failed") &&
        Check(IsSkySunDomainMutated(s, sun), "Global reset clobbered Sky & Sun") &&
        Check(IsCloudsFogDomainMutated(s), "Global reset clobbered Clouds & Fog");

    s = base;
    sun = baseSun;
    MutateAllLightTabDomains(s, sun);
    ResetEditorSkySunSettings(s, base, sun, baseSun);
    const bool skySunResetOk =
        Check(IsSkySunDomainBaseline(s, base, sun, baseSun), "Sky & Sun reset failed") &&
        Check(IsGlobalDomainMutated(s), "Sky & Sun reset clobbered Global") &&
        Check(IsCloudsFogDomainMutated(s), "Sky & Sun reset clobbered Clouds & Fog");

    s = base;
    sun = baseSun;
    MutateAllLightTabDomains(s, sun);
    ResetEditorCloudsFogSettings(s, base);
    const bool cloudsFogResetOk =
        Check(IsCloudsFogDomainBaseline(s, base), "Clouds & Fog reset failed") &&
        Check(IsGlobalDomainMutated(s), "Clouds & Fog reset clobbered Global") &&
        Check(IsSkySunDomainMutated(s, sun), "Clouds & Fog reset clobbered Sky & Sun");

    return globalResetOk && skySunResetOk && cloudsFogResetOk;
}

bool TestLightEditorTabsAndScopedReset()
{
    if (!VerifyLightTabPredicates() || !VerifyScopedLightTabResets())
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    return VerifyLightTabBarLayoutAtResolution(1280.0f, 720.0f) &&
           VerifyLightTabBarLayoutAtResolution(1920.0f, 1080.0f) &&
           VerifyLightTabBarLayoutAtResolution(2560.0f, 1440.0f) &&
           VerifyLightTabBarLayoutAtResolution(3840.0f, 2160.0f);
}

void FillSolidRgbaTexture(EditorTexture &tex, uint32_t w, uint32_t h, const uint8_t rgba[4])
{
    tex.width = w;
    tex.height = h;
    tex.rgba.resize(size_t(w) * size_t(h) * 4u);
    for (size_t i = 0; i < size_t(w) * size_t(h); i++)
    {
        tex.rgba[i * 4u + 0u] = rgba[0];
        tex.rgba[i * 4u + 1u] = rgba[1];
        tex.rgba[i * 4u + 2u] = rgba[2];
        tex.rgba[i * 4u + 3u] = rgba[3];
    }
}

bool TestCompositeOverlayBaseTextureAndUvOverride()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorScene scene;
    EditorOverlayStage stage;
    stage.map = "textures/decals/scannersquare";
    stage.blended = true;
    stage.filter = true;
    stage.blendSrc = QR_BLEND_FACTOR_DST_COLOR;
    stage.blendDst = QR_BLEND_FACTOR_ZERO;

    EditorTexture decalTex;
    decalTex.name = "textures/decals/scannersquare";
    decalTex.isNonTracedOverlay = true;
    decalTex.baseStageIndex = 0u;
    decalTex.shaderStages.push_back(stage);
    const uint8_t lowColor[4] = { 200u, 10u, 10u, 255u };
    FillSolidRgbaTexture(decalTex, 2u, 2u, lowColor);
    scene.textures.push_back(std::move(decalTex));

    EditorTexture upscaledTex;
    upscaledTex.name = "textures/upscaled/decals/scannersquare_upscaled.tga";
    const uint8_t upColor[4] = { 10u, 220u, 30u, 255u };
    FillSolidRgbaTexture(upscaledTex, 4u, 4u, upColor);
    scene.textures.push_back(std::move(upscaledTex));

    EditorOverlaySurface surf;
    surf.shaderName = "textures/decals/scannersquare";
    surf.baseStageIndex = 0u;
    surf.firstOverlayStage = 0u;
    surf.endOverlayStage = 1u;
    surf.stages.push_back(stage);
    surf.vertices.resize(4u);
    for (size_t i = 0; i < 4u; i++)
    {
        surf.vertices[i].normal[2] = 1.0f;
        surf.vertices[i].packedColor = 0xFFFFFFFFu;
    }
    surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    scene.overlaySurfaces.push_back(std::move(surf));

    EditorMaterialTable mats;
    const int32_t idx = mats.Ensure("textures/decals/scannersquare");
    if (!Check(idx >= 0, "Ensure overlay decal material"))
    {
        return false;
    }
    EditorMaterialParams &params = mats.At(size_t(idx));
    params.baseTexture = "textures/upscaled/decals/scannersquare_upscaled.tga";
    params.textureScaleU = 2.0f;
    params.textureScaleV = 0.5f;
    params.textureOffsetU = 0.25f;
    params.textureOffsetV = -0.10f;

    EditorAssetSource assets;
    EditorCameraBasis cam;
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;

    EditorOverlaySceneUploadOptions opts;
    opts.scene = &scene;
    opts.materials = &mats;
    opts.assets = &assets;
    opts.camera = &cam;

    EditorOverlayCache cache;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    ResetRuntimeUploadLog(true);
    g_lastBakedAlbedo.clear();
    g_lastBakedWidth = 0u;
    g_lastBakedHeight = 0u;

    UploadEditorOverlaySurfaces(dummyInstance, opts, cache);
    cache.Destroy(dummyInstance);

    if (!Check(g_recordedRasterUploads.size() == 1u,
               "composite overlay must upload overridden base stage once"))
    {
        return false;
    }
    const RecordedRasterUpload &rec = g_recordedRasterUploads[0];
    return Check(rec.blendFuncSrc == QR_BLEND_FACTOR_DST_COLOR &&
                     rec.blendFuncDst == QR_BLEND_FACTOR_ZERO,
                 "overlay stage blend mode preserved when overriding Base Texture") &&
           Check((rec.pipelineState & QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM) != 0u,
                 "overlay stage sets TEXCOORD_TRANSFORM for UV scale/offset") &&
           Check(Near(rec.texCoordScale[0], 2.0f) && Near(rec.texCoordScale[1], 0.5f) &&
                     Near(rec.texCoordOffset[0], 0.25f) && Near(rec.texCoordOffset[1], -0.10f),
                 "overlay stage carries UV scale/offset from EditorMaterialParams") &&
           Check(g_lastBakedWidth == 4u && g_lastBakedHeight == 4u &&
                     g_lastBakedAlbedo.size() == 64u && g_lastBakedAlbedo[1] == 220u,
                 "overlay base stage resolves overridden upscaled texture pixels");
}

bool TestOverlayCacheInvalidateImage()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorScene scene;
    EditorTexture upTex;
    upTex.name = "textures/upscaled/decals/scannersquare_upscaled.tga";
    const uint8_t upColor[4] = { 30u, 180u, 90u, 255u };
    FillSolidRgbaTexture(upTex, 4u, 4u, upColor);
    scene.textures.push_back(std::move(upTex));

    EditorTexture otherTex;
    otherTex.name = "textures/other/panel.png";
    const uint8_t otherColor[4] = { 100u, 110u, 120u, 255u };
    FillSolidRgbaTexture(otherTex, 2u, 2u, otherColor);
    scene.textures.push_back(std::move(otherTex));

    EditorAssetSource assets;
    EditorOverlayCache cache;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    ResetRuntimeUploadLog(true);

    EditorOverlayMaterialRequest upReq;
    upReq.imageName = "textures/upscaled/decals/scannersquare_upscaled.tga";
    EditorOverlayMaterialRequest otherReq;
    otherReq.imageName = "textures/other/panel.png";

    const QrMaterial matUp1 = cache.GetOverlayStageMaterial(dummyInstance, assets, scene, upReq);
    const QrMaterial matOther1 =
        cache.GetOverlayStageMaterial(dummyInstance, assets, scene, otherReq);
    const uint32_t createsAfterWarm = g_testBakeCreateCount;
    const QrMaterial matUpCached =
        cache.GetOverlayStageMaterial(dummyInstance, assets, scene, upReq);
    const uint32_t createsAfterCached = g_testBakeCreateCount;

    const bool invalidated = cache.InvalidateImage(
        dummyInstance, "/textures/upscaled/decals/scannersquare_upscaled.png");
    const bool missInvalidated = cache.InvalidateImage(dummyInstance, "textures/missing/none.tga");

    const QrMaterial matUp2 = cache.GetOverlayStageMaterial(dummyInstance, assets, scene, upReq);
    const QrMaterial matOther2 =
        cache.GetOverlayStageMaterial(dummyInstance, assets, scene, otherReq);

    const bool destroyedUp =
        std::find(g_destroyedTestMaterials.begin(), g_destroyedTestMaterials.end(), matUp1) !=
        g_destroyedTestMaterials.end();
    const bool destroyedOther =
        std::find(g_destroyedTestMaterials.begin(), g_destroyedTestMaterials.end(), matOther1) !=
        g_destroyedTestMaterials.end();

    cache.Destroy(dummyInstance);

    return Check(matUp1 != QR_NO_MATERIAL && matOther1 != QR_NO_MATERIAL,
                 "overlay cache created initial stage materials") &&
           Check(matUpCached == matUp1 && createsAfterCached == createsAfterWarm,
                 "overlay cache reuses cached material handle") &&
           Check(invalidated && !missInvalidated,
                 "InvalidateImage matches normalized path stem and ignores missing key") &&
           Check(destroyedUp && !destroyedOther,
                 "InvalidateImage destroys only matching image handle") &&
           Check(matUp2 != matUp1 && matOther2 == matOther1,
                 "InvalidateImage rebuilds invalidated entry while keeping unrelated entry");
}

bool TestAutoExposureBoundsInBuildEditorFrameParams()
{
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 0.0f };

    EditorRenderSettings autoSettings;
    autoSettings.autoExposure = true;
    EditorFrameParams autoParams;
    BuildEditorFrameParams(autoSettings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr, autoParams);

    EditorRenderSettings manualSettings;
    manualSettings.autoExposure = false;
    EditorFrameParams manualParams;
    BuildEditorFrameParams(manualSettings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr,
                           manualParams);

    return Check(Near(autoParams.tonemap.minAdaptedLuminance, 0.08f, 1e-4f) &&
                     Near(autoParams.tonemap.maxAdaptedLuminance, 0.85f, 1e-4f) &&
                     Near(autoParams.tonemap.exposureLowPercentile, 25.0f, 1e-4f) &&
                     Near(autoParams.tonemap.exposureHighPercentile, 70.0f, 1e-4f),
                 "autoExposure bounds prevent bright lamps from crushing dimmer room lamps") &&
           Check(Near(manualParams.tonemap.minAdaptedLuminance, 0.25f, 1e-4f) &&
                     Near(manualParams.tonemap.maxAdaptedLuminance, 0.25f, 1e-4f),
                 "manual exposure keeps adapted luminance pinned at 0.25");
}

QrDrawFrameIlluminationParams BuildTestGiLevelIllum(float giLevel)
{
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 0.0f };

    EditorRenderSettings settings;
    settings.giLevel = giLevel;
    settings.restirGi = true;
    settings.lightVolume = true;
    settings.radianceCache = true;
    settings.finalGather = true;
    settings.finalGatherQuality = 0;

    EditorFrameParams frameParams;
    BuildEditorFrameParams(settings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr, frameParams);
    return frameParams.illumination;
}

struct GiQualityExpectation
{
    float level;
    uint32_t fgEnabled;
    uint32_t fgQuality;
    uint32_t lvEnabled;
    uint32_t wrcEnabled;
    uint32_t restirGiEnabled;
    uint32_t secondBounce;
    const char *message;
};

bool VerifyGiQualityTier(const GiQualityExpectation &exp)
{
    const QrDrawFrameIlluminationParams illum = BuildTestGiLevelIllum(exp.level);
    const bool ok = illum.idTech8Configured == QR_TRUE &&
                    illum.lightGridEnabled == 1u &&
                    illum.finalGatherEnabled == exp.fgEnabled &&
                    illum.finalGatherQuality == exp.fgQuality &&
                    illum.lightVolumeEnabled == exp.lvEnabled &&
                    illum.radianceCacheEnabled == exp.wrcEnabled &&
                    illum.restirGiEnabled == exp.restirGiEnabled &&
                    illum.enableSecondBounceForIndirect == exp.secondBounce &&
                    Near(illum.giBounceRays, exp.level, 1e-4f);
    return Check(ok, exp.message);
}

bool TestGiQualityLevelsMapToWave3IllumParams()
{
    static constexpr GiQualityExpectation kCases[] = {
        { 0.0f, 0u, 1u, 0u, 0u, 0u, 0u,
          "GI Quality off disables Wave 3 FG/LightVolume/WRC/ReSTIR-GI while keeping LightGrid" },
        { 0.5f, 1u, 1u, 1u, 0u, 1u, 0u,
          "GI Quality low uses 1/4-res Final Gather + LightVolume without WRC" },
        { 1.0f, 1u, 1u, 1u, 1u, 1u, 0u,
          "GI Quality medium enables 1/4-res Final Gather + LightVolume + WRC" },
        { 2.0f, 1u, 0u, 1u, 1u, 1u, 1u,
          "GI Quality high enables full-tier 1/2-res Final Gather + WRC + second bounce" },
    };
    for (const GiQualityExpectation &c : kCases)
    {
        if (!VerifyGiQualityTier(c))
        {
            return false;
        }
    }
    return true;
}

bool VerifyAdaptiveRestirSettingsAndCatalog()
{
    const EditorRenderSettings defaults;
    if (!Check(defaults.restirAdaptive, "Adaptive ReSTIR defaults to enabled"))
    {
        return false;
    }

    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 0.0f };
    EditorRenderSettings settings;
    EditorSunState sun;
    EditorFrameParams onParams;
    BuildEditorFrameParams(settings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr, onParams);
    if (!Check(onParams.illumination.restirAdaptive == 1u,
               "BuildEditorFrameParams sets restirAdaptive = 1 when enabled"))
    {
        return false;
    }

    if (!Check(ApplyEditorConfigText("rt_restir_adaptive \"0\"\n", settings, sun) == 1 &&
                   !settings.restirAdaptive,
               "ApplyEditorConfigText disables restirAdaptive cleanly"))
    {
        return false;
    }

    EditorFrameParams offParams;
    BuildEditorFrameParams(settings, sunDir, moonDir, 0.0f, 0.0f, viewer, nullptr, offParams);
    if (!Check(offParams.illumination.restirAdaptive == 0u,
               "BuildEditorFrameParams sets restirAdaptive = 0 when disabled"))
    {
        return false;
    }

    ResetEditorGlobalLightingSettings(settings, defaults);
    const char *label = EditorFieldDisplayName("rt_restir_adaptive");
    const char *desc = EditorFieldDescription("rt_restir_adaptive");
    return Check(settings.restirAdaptive, "ResetEditorGlobalLightingSettings restores restirAdaptive") &&
           Check(label != nullptr && std::string(label) == "Adaptive ReSTIR",
                 "EditorFieldCatalog exposes Adaptive ReSTIR display name") &&
           Check(desc != nullptr && std::strlen(desc) > 20,
                 "EditorFieldCatalog provides concise tooltip description for Adaptive ReSTIR");
}

bool VerifyScreenshotPathAndRightAlignedButton()
{
    const std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / "qray_editor_screenshot_test";
    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    const std::filesystem::path matYaml = tempRoot / "base" / "qray.materials.yaml";
    const std::string p1 = BuildEditorScreenshotOutputPath(
        matYaml.string(), "", "maps/mars_city1.map", "20261216_143000");
    std::filesystem::create_directories(std::filesystem::path(p1).parent_path(), ec);
    {
        std::ofstream f(p1, std::ios::binary);
        f << "png";
    }
    const std::string p2 = BuildEditorScreenshotOutputPath(
        matYaml.string(), "", "maps/mars_city1.map", "20261216_143000");
    std::filesystem::remove_all(tempRoot, ec);
    if (!Check(p1.find("/screenshots/quakeray_mars_city1_20261216_143000.png") != std::string::npos &&
                   p2.find("/screenshots/quakeray_mars_city1_20261216_143000_2.png") != std::string::npos,
               "BuildEditorScreenshotOutputPath places non-colliding PNG paths in screenshots/"))
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(1280.0f, 720.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));
    EditorGuiApplyStyle(1280.0f, 720.0f);

    bool torchMode = false;
    float expectedRightEdge = 0.0f;
    float camSize = 0.0f;
    ImVec2 camMin{};
    ImVec2 camMax{};
    ImVec2 saveMax{};

    ImGui::NewFrame();
    EditorGuiBeginPanel("MATERIAL EDITOR", 1280.0f, 720.0f);
    const float rowStartX = ImGui::GetCursorPosX();
    const float rowAvailW = EditorGuiRowAvailWidth();
    expectedRightEdge = ImGui::GetWindowPos().x + rowStartX + rowAvailW;
    EditorGuiCheckbox("editor.torch_mode", &torchMode, { torchMode, true });
    camSize = EditorGuiIconButtonSize();
    ImGui::SameLine(rowStartX + rowAvailW - camSize);
    EditorGuiCameraButton("##editor_screenshot", "Save PNG screenshot", true);
    camMin = ImGui::GetItemRectMin();
    camMax = ImGui::GetItemRectMax();
    ImGui::Button("Exit", ImVec2(rowAvailW, 0.0f));
    saveMax = ImGui::GetItemRectMax();
    EditorGuiEndPanel();
    ImGui::Render();

    const float camW = camMax.x - camMin.x;
    const float camH = camMax.y - camMin.y;
    return Check(Near(camW, camSize, 1.0f) && Near(camH, camSize, 1.0f) && Near(camW, camH, 1.0f),
                 "Screenshot camera icon button must be square and DPI-scaled") &&
           Check(Near(camMax.x, expectedRightEdge, 1.5f) && Near(camMax.x, saveMax.x, 1.5f),
                 "Screenshot camera icon button must align flush-right on the Torch Mode row");
}

bool VerifyEditorUiEndFrameSuppressesSwapchainUploads()
{
    struct UiAndUploadResetGuard
    {
        EditorUi &ui;
        ~UiAndUploadResetGuard()
        {
            ui.Shutdown();
            ResetRuntimeUploadLog(false);
        }
    };

    const auto dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    EditorUi ui;
    UiAndUploadResetGuard guard{ ui };
    std::string initError;
    if (!Check(ui.Initialize(nullptr, dummyInstance, "", initError),
               ("EditorUi::Initialize failed in test: " + initError).c_str()))
    {
        return false;
    }

    auto renderSampleUiFrame = [&](bool submitToRenderer) {
        ui.BeginFrame(1.0f / 60.0f, 1280u, 720u);
        EditorGuiApplyStyle(1280.0f, 720.0f);
        EditorGuiBeginPanel("MATERIAL EDITOR", 1280.0f, 720.0f);
        EditorGuiCameraButton("##editor_screenshot", "Save PNG screenshot", true);
        EditorGuiEndPanel();
        return ui.EndFrame(dummyInstance, 1280u, 720u, submitToRenderer);
    };

    ResetRuntimeUploadLog(true);
    const bool okNormal = renderSampleUiFrame(true);
    const bool hasNormalSwapchainDraws =
        !g_recordedRasterUploads.empty() &&
        std::all_of(g_recordedRasterUploads.begin(), g_recordedRasterUploads.end(),
                    [](const RecordedRasterUpload &rec) {
                        return rec.renderType == QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN;
                    });
    if (!Check(okNormal && hasNormalSwapchainDraws,
               "EditorUi::EndFrame(submitToRenderer=true) must upload swapchain UI draws"))
    {
        return false;
    }

    g_recordedRasterUploads.clear();
    const bool okSuppressed = renderSampleUiFrame(false);
    if (!Check(okSuppressed && g_recordedRasterUploads.empty(),
               "EditorUi::EndFrame(submitToRenderer=false) must emit zero swapchain UI draws"))
    {
        return false;
    }

    g_recordedRasterUploads.clear();
    const bool okResumed = renderSampleUiFrame(true);
    return Check(okResumed && !g_recordedRasterUploads.empty(),
                 "EditorUi::EndFrame must resume swapchain UI draws on the next frame");
}

bool TestAdaptiveRestirSettingsAndScreenshotUi()
{
    return VerifyAdaptiveRestirSettingsAndCatalog() &&
           VerifyScreenshotPathAndRightAlignedButton() &&
           VerifyEditorUiEndFrameSuppressesSwapchainUploads();
}

bool VerifyBlackAlphaMatteAndBleed()
{
    std::vector<uint8_t> blackImg = {
        4u,   4u,   4u,   255u, // near-black backdrop -> alpha 0 + bled from (160,150,140)
        45u,  22u,  10u,  255u, // dark orange anti-aliased edge -> smooth alpha + un-premultiplied RGB
        160u, 150u, 140u, 255u, // opaque UAC armor pixel -> preserved RGB, alpha 255
        0u,   0u,   0u,   255u, // backdrop corner
    };
    ApplyEditorAlphaMatteRgba(blackImg, EditorAlphaMatteMode::Black, 0.04f, 0.30f);
    BleedEditorTransparentCutoutRgb(blackImg, 2u, 2u);
    return Check(blackImg[3] == 0u && blackImg[15] == 0u,
                 "Black matte zeroes alpha on black background pixels") &&
           Check(blackImg[7] > 20u && blackImg[7] < 230u && blackImg[4] > 45u &&
                     blackImg[4] > blackImg[5] && blackImg[5] > blackImg[6],
                 "Black matte produces smooth alpha and un-premultiplied RGB on edge pixels") &&
           Check(blackImg[8] == 160u && blackImg[9] == 150u && blackImg[10] == 140u &&
                     blackImg[11] == 255u,
                 "Black matte keeps bright interior foreground pixels exact") &&
           Check(blackImg[0] > 20u,
                 "Neighbor RGB bleed fills transparent pixels to avoid dark bilinear halos");
}

bool VerifyWhiteAlphaMatte()
{
    std::vector<uint8_t> whiteImg = {
        252u, 252u, 252u, 255u, // near-white backdrop
        235u, 210u, 210u, 255u, // soft red transition edge
        25u,  20u,  20u,  255u, // opaque dark emblem ink
    };
    ApplyEditorAlphaMatteRgba(whiteImg, EditorAlphaMatteMode::White, 0.04f, 0.30f);
    return Check(whiteImg[3] == 0u, "White matte zeroes alpha on near-white background pixels") &&
           Check(whiteImg[7] > 20u && whiteImg[7] < 230u && whiteImg[4] > whiteImg[5] &&
                     whiteImg[5] <= 210u,
                 "White matte un-premultiplies white edge tint smoothly") &&
           Check(whiteImg[8] == 25u && whiteImg[9] == 20u && whiteImg[10] == 20u &&
                     whiteImg[11] == 255u,
                 "White matte keeps dark interior foreground pixels exact");
}

bool VerifyAlphaMattePixelMathAndBleed()
{
    return VerifyBlackAlphaMatteAndBleed() && VerifyWhiteAlphaMatte();
}

bool VerifyAlphaMatteMaterialsYamlRoundTrip()
{
    EditorMaterialsDocument doc;
    EditorMaterialEntry entry;
    entry.name = "textures/decals/uac_logo";
    entry.params.baseTexture = "textures/upscaled/uac_logo.png";
    entry.params.alphaMatteMode = EditorAlphaMatteMode::Black;
    entry.params.alphaMatteThreshold = 0.08f;
    entry.params.alphaMatteSoftness = 0.42f;
    const std::string merged = doc.WriteMerged({entry});
    doc.LoadFromText(merged);
    EditorMaterialParams readBack;
    if (!Check(doc.ReadMaterial(entry.name, readBack) &&
                   readBack.alphaMatteMode == EditorAlphaMatteMode::Black &&
                   Near(readBack.alphaMatteThreshold, 0.08f, 1.0e-3f) &&
                   Near(readBack.alphaMatteSoftness, 0.42f, 1.0e-3f),
               "qray.materials.yaml must round-trip alpha_matte keys"))
    {
        return false;
    }

    entry.params.alphaMatteMode = EditorAlphaMatteMode::None;
    const std::string clearedText = doc.WriteMerged({entry});
    doc.LoadFromText(clearedText);
    EditorMaterialParams clearedBack;
    return Check(clearedText.find("alpha_matte") == std::string::npos &&
                     doc.ReadMaterial(entry.name, clearedBack) &&
                     clearedBack.alphaMatteMode == EditorAlphaMatteMode::None,
                 "Resetting alphaMatteMode to None must remove stale alpha_matte YAML lines");
}

bool VerifyAlphaMatteAndScreenOverlayUploads()
{
    struct LogResetGuard
    {
        ~LogResetGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorScene scene;
    EditorOverlayStage stage;
    stage.map = "textures/decals/uac_logo";
    stage.blended = true;
    stage.blendSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    stage.blendDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    EditorTexture uacTex;
    uacTex.name = "textures/decals/uac_logo";
    uacTex.isNonTracedOverlay = true;
    uacTex.baseStageIndex = 0u;
    uacTex.shaderStages.push_back(stage);
    uacTex.width = 2u;
    uacTex.height = 1u;
    uacTex.rgba = { 2u, 2u, 2u, 255u, 200u, 90u, 40u, 255u };
    scene.textures.push_back(uacTex);

    EditorOverlaySurface surf;
    surf.shaderName = "textures/decals/uac_logo";
    surf.instanceKey = "uac_0";
    surf.baseStageIndex = 0u;
    surf.firstOverlayStage = 0u;
    surf.endOverlayStage = 1u;
    surf.stages.push_back(stage);
    surf.vertices.resize(4u);
    for (QrVertex &v : surf.vertices)
    {
        v.normal[2] = 1.0f;
        v.packedColor = 0xFFFFFFFFu;
    }
    surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    scene.overlaySurfaces.push_back(std::move(surf));

    EditorMaterialTable mats;
    const int32_t matIdx = mats.Ensure("textures/decals/uac_logo");
    if (!Check(matIdx >= 0, "Ensure uac_logo material"))
    {
        return false;
    }
    mats.At(size_t(matIdx)).alphaMatteMode = EditorAlphaMatteMode::Black;

    EditorAssetSource assets;
    EditorCameraBasis cam;
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;

    EditorOverlaySceneUploadOptions opts;
    opts.scene = &scene;
    opts.materials = &mats;
    opts.assets = &assets;
    opts.camera = &cam;

    EditorOverlayCache cache;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    ResetRuntimeUploadLog(true);
    g_lastBakedAlbedo.clear();
    UploadEditorOverlaySurfaces(dummyInstance, opts, cache);
    if (!Check(g_recordedRasterUploads.size() == 1u &&
                   g_recordedRasterUploads[0].blendFuncSrc == QR_BLEND_FACTOR_SRC_ALPHA &&
                   g_recordedRasterUploads[0].blendFuncDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA &&
                   g_lastBakedAlbedo.size() == 8u && g_lastBakedAlbedo[3] == 0u &&
                   g_lastBakedAlbedo[7] == 255u,
               "Black matte overlay upload must unmatte backdrop alpha while keeping logo opaque"))
    {
        cache.Destroy(dummyInstance);
        return false;
    }

    mats.At(size_t(matIdx)).alphaMatteMode = EditorAlphaMatteMode::None;
    EditorOverlayLevelState ovState;
    EditorOverlayInstanceOverride ov;
    ov.key = "uac_0";
    ov.blendMode = EditorOverlayBlendMode::Screen;
    ovState.overrides.push_back(ov);
    opts.overlayState = &ovState;
    g_recordedRasterUploads.clear();
    UploadEditorOverlaySurfaces(dummyInstance, opts, cache);
    const bool screenOk =
        Check(g_recordedRasterUploads.size() == 1u &&
                  g_recordedRasterUploads[0].blendFuncSrc == QR_BLEND_FACTOR_ONE &&
                  g_recordedRasterUploads[0].blendFuncDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
              "Screen overlay blend mode must use ONE / ONE_MINUS_SRC_COLOR");

    cache.Destroy(dummyInstance);
    return screenOk;
}

bool VerifyAlphaMatteTracedBakeAndPassThrough()
{
    EditorScene scene;
    EditorTexture tex;
    tex.name = "textures/decals/uac_traced";
    tex.width = 2u;
    tex.height = 1u;
    tex.rgba = { 3u, 3u, 3u, 255u, 180u, 80u, 30u, 255u };
    scene.textures.push_back(tex);

    std::vector<QrMaterial> pool = { 10u };
    EditorMaterialParams params;
    params.alphaMatteMode = EditorAlphaMatteMode::Black;

    EditorMaterialBakes bakes;
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    g_lastBakedAlbedo.clear();
    const QrMaterial baked =
        bakes.Get(dummyInstance, tex.name, params, scene, pool,
                  [](const std::string &n) {
                      return (n == "textures/decals/uac_traced") ? 0 : -1;
                  });
    QrGeometryUploadInfo upload = {};
    ApplyEditorMaterial(params, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upload);
    bakes.Destroy(dummyInstance);

    return Check(baked != QR_NO_MATERIAL &&
                     upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,
                 "Traced opaque surface with alphaMatteMode upgrades passThrough to ALPHA_TESTED") &&
           Check(g_lastBakedAlbedo.size() == 8u && g_lastBakedAlbedo[3] == 0u &&
                     g_lastBakedAlbedo[7] == 255u,
                 "Traced material bake applies alphaMatteMode cleanly into albedo alpha");
}

bool TestSubtractiveAlphaMatteAndOverlayBlendModes()
{
    return VerifyAlphaMattePixelMathAndBleed() && VerifyAlphaMatteMaterialsYamlRoundTrip() &&
           VerifyAlphaMatteAndScreenOverlayUploads() && VerifyAlphaMatteTracedBakeAndPassThrough();
}

struct OverlayTestVertexDesc
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 1.0f;
};

struct OverlayTestQuadDesc
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float z0 = 0.0f;
    float sizeX = 0.0f;
    float sizeY = 0.0f;
    float nx = 0.0f;
    float ny = 0.0f;
    float nz = 1.0f;
    float zBias = 0.0f;
};

QrVertex MakeOverlayTestVertex(const OverlayTestVertexDesc &d)
{
    QrVertex vert{};
    vert.position[0] = d.x;
    vert.position[1] = d.y;
    vert.position[2] = d.z;
    vert.normal[0] = d.nx;
    vert.normal[1] = d.ny;
    vert.normal[2] = d.nz;
    vert.texCoord[0] = d.u;
    vert.texCoord[1] = d.v;
    vert.cluster = 1u;
    return vert;
}

void AppendQuadToOverlaySurface(EditorOverlaySurface &surf, const OverlayTestQuadDesc &q)
{
    const uint32_t base = uint32_t(surf.vertices.size());
    surf.vertices.push_back(
        MakeOverlayTestVertex({ q.x0, q.y0, q.z0, 0.0f, 0.0f, q.nx, q.ny, q.nz }));
    surf.vertices.push_back(MakeOverlayTestVertex(
        { q.x0 + q.sizeX, q.y0, q.z0 + q.zBias, 1.0f, 0.0f, q.nx, q.ny, q.nz }));
    surf.vertices.push_back(MakeOverlayTestVertex(
        { q.x0 + q.sizeX, q.y0 + q.sizeY, q.z0 + q.zBias, 1.0f, 1.0f, q.nx, q.ny, q.nz }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ q.x0, q.y0 + q.sizeY, q.z0, 0.0f, 1.0f, q.nx, q.ny, q.nz }));
    surf.indices.push_back(base + 0u);
    surf.indices.push_back(base + 1u);
    surf.indices.push_back(base + 2u);
    surf.indices.push_back(base + 0u);
    surf.indices.push_back(base + 2u);
    surf.indices.push_back(base + 3u);
}

void AppendCrossedBillboardPair(EditorOverlaySurface &surf, float cx, float cy, float cz,
                                float halfExtent)
{
    const uint32_t b0 = uint32_t(surf.vertices.size());
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx - halfExtent, cy, cz - halfExtent, 0.0f, 0.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx + halfExtent, cy, cz - halfExtent, 1.0f, 0.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx + halfExtent, cy, cz + halfExtent, 1.0f, 1.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx - halfExtent, cy, cz + halfExtent, 0.0f, 1.0f }));
    surf.indices.insert(surf.indices.end(), { b0, b0 + 1u, b0 + 2u, b0, b0 + 2u, b0 + 3u });

    const uint32_t b1 = uint32_t(surf.vertices.size());
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx, cy - halfExtent, cz - halfExtent, 0.0f, 0.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx, cy + halfExtent, cz - halfExtent, 1.0f, 0.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx, cy + halfExtent, cz + halfExtent, 1.0f, 1.0f }));
    surf.vertices.push_back(
        MakeOverlayTestVertex({ cx, cy - halfExtent, cz + halfExtent, 0.0f, 1.0f }));
    surf.indices.insert(surf.indices.end(), { b1, b1 + 1u, b1 + 2u, b1, b1 + 2u, b1 + 3u });
}

bool VerifyOverlayCategoryEnumRoundTrips()
{
    for (size_t i = 0; i < size_t(EditorOverlayCategory::Count); i++)
    {
        const EditorOverlayCategory cat = EditorOverlayCategory(i);
        EditorOverlayCategory parsed = EditorOverlayCategory::Decal;
        if (!Check(ParseEditorOverlayCategory(EditorOverlayCategoryKey(cat), parsed) &&
                       parsed == cat && EditorOverlayCategoryLabel(cat)[0] != '\0',
                   "Overlay category key/parse/label round-trip failed"))
        {
            return false;
        }
    }
    for (size_t i = 0; i < size_t(EditorOverlayBlendMode::Count); i++)
    {
        const EditorOverlayBlendMode bm = EditorOverlayBlendMode(i);
        EditorOverlayBlendMode parsed = EditorOverlayBlendMode::Inherit;
        if (!Check(ParseEditorOverlayBlendMode(EditorOverlayBlendModeKey(bm), parsed) &&
                       parsed == bm,
                   "Overlay blend mode key/parse round-trip failed"))
        {
            return false;
        }
    }
    EditorOverlayVisibility visParsed = EditorOverlayVisibility::Inherit;
    return Check(ParseEditorOverlayVisibility(
                     EditorOverlayVisibilityKey(EditorOverlayVisibility::Deleted), visParsed) &&
                     visParsed == EditorOverlayVisibility::Deleted,
                 "Overlay visibility key/parse round-trip failed");
}

bool TestOverlayCategoryContractAndDefaults()
{
    const EditorTexture defaultTex;
    const EditorOverlaySurface defaultSurf;
    const EditorPreviewModelSection defaultSec;
    const bool defaultsMatch = !defaultTex.hasOverlayCategory && !defaultSurf.hasExplicitCategory &&
                               !defaultSec.hasOverlayCategory &&
                               defaultTex.overlayCategory == EditorOverlayCategory::Decal &&
                               defaultSurf.category == EditorOverlayCategory::Decal &&
                               defaultSec.overlayCategory == EditorOverlayCategory::Decal;
    if (!Check(defaultsMatch,
               "Default overlay categories must initialize to Decal with explicit flags false"))
    {
        return false;
    }

    EditorScene scene;
    EditorTexture texSign;
    texSign.name = "textures/sign01";
    texSign.overlayCategory = EditorOverlayCategory::Signage;
    texSign.hasOverlayCategory = true;
    scene.textures.push_back(texSign);

    EditorOverlaySurface sInherit;
    sInherit.shaderName = "textures/sign01";
    if (!Check(ResolveEditorOverlaySurfaceCategory(scene, sInherit) ==
                   EditorOverlayCategory::Signage,
               "Non-explicit surface must inherit texture overlayCategory"))
    {
        return false;
    }

    sInherit.hasExplicitCategory = true;
    sInherit.category = EditorOverlayCategory::FakeShadow;
    if (!Check(ResolveEditorOverlaySurfaceCategory(scene, sInherit) ==
                   EditorOverlayCategory::FakeShadow,
               "Explicit surface category must override texture overlayCategory"))
    {
        return false;
    }
    return VerifyOverlayCategoryEnumRoundTrips();
}

bool TestOverlayInstanceSplittingAndKeys()
{
    EditorScene scene;
    EditorOverlaySurface multiDecal;
    multiDecal.shaderName = "decals/splat";
    multiDecal.category = EditorOverlayCategory::Decal;
    multiDecal.hasExplicitCategory = true;
    AppendQuadToOverlaySurface(multiDecal, { 0.0f, 0.0f, 10.0f, 16.0f, 16.0f });
    AppendQuadToOverlaySurface(multiDecal, { 200.0f, 0.0f, 10.0f, 16.0f, 16.0f });
    scene.overlaySurfaces.push_back(std::move(multiDecal));

    EditorOverlaySurface billboards;
    billboards.shaderName = "sprites/glow";
    billboards.category = EditorOverlayCategory::FakeFlare;
    billboards.hasExplicitCategory = true;
    AppendCrossedBillboardPair(billboards, 50.0f, 50.0f, 12.0f, 6.0f);
    AppendCrossedBillboardPair(billboards, 300.0f, 50.0f, 12.0f, 6.0f);
    scene.overlaySurfaces.push_back(std::move(billboards));

    SplitEditorSceneOverlayInstances(scene);
    if (!Check(scene.overlaySurfaces.size() == 4u,
               "Expected 2 split decal islands + 2 crossed-quad clusters (total 4)"))
    {
        return false;
    }

    const std::string key0 = scene.overlaySurfaces[0].instanceKey;
    const std::string key1 = scene.overlaySurfaces[1].instanceKey;
    if (!Check(!key0.empty() && !key1.empty() && key0 != key1 &&
                   scene.overlaySurfaces[0].hasBounds && scene.overlaySurfaces[1].hasBounds &&
                   scene.overlaySurfaces[2].hasBounds && scene.overlaySurfaces[3].hasBounds,
               "Split instances must have distinct non-empty instanceKeys and valid bounds"))
    {
        return false;
    }

    const float c0[3] = {
        scene.overlaySurfaces[0].center[0],
        scene.overlaySurfaces[0].center[1],
        scene.overlaySurfaces[0].center[2],
    };
    SplitEditorSceneOverlayInstances(scene);
    return Check(scene.overlaySurfaces.size() == 4u &&
                     scene.overlaySurfaces[0].instanceKey == key0 &&
                     Near(scene.overlaySurfaces[0].center[0], c0[0]),
                 "Re-running SplitEditorSceneOverlayInstances must be idempotent");
}

bool TestOverlayPickingAndMarqueeSelection()
{
    EditorScene scene;
    EditorOverlaySurface nearOv;
    nearOv.shaderName = "decals/a";
    AppendQuadToOverlaySurface(nearOv, { 99.0f, -10.0f, -10.0f, 2.0f, 20.0f, -1.0f, 0.0f, 0.0f });
    nearOv.vertices[0] = MakeOverlayTestVertex({ 100.0f, -10.0f, -10.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f });
    nearOv.vertices[1] = MakeOverlayTestVertex({ 100.0f, 10.0f, -10.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f });
    nearOv.vertices[2] = MakeOverlayTestVertex({ 100.0f, 10.0f, 10.0f, 1.0f, 1.0f, -1.0f, 0.0f, 0.0f });
    nearOv.vertices[3] = MakeOverlayTestVertex({ 100.0f, -10.0f, 10.0f, 0.0f, 1.0f, -1.0f, 0.0f, 0.0f });

    EditorOverlaySurface farOv;
    farOv.shaderName = "decals/b";
    farOv.vertices = nearOv.vertices;
    farOv.indices = nearOv.indices;
    for (QrVertex &v : farOv.vertices)
    {
        v.position[0] = 200.0f;
        v.position[1] += 40.0f;
    }

    scene.overlaySurfaces.push_back(std::move(nearOv));
    scene.overlaySurfaces.push_back(std::move(farOv));
    SplitEditorSceneOverlayInstances(scene);

    EditorOverlayLevelState state;
    EditorAuthoredDecal dec;
    dec.name = "auth_1";
    dec.texture = "decals/custom";
    std::copy_n(std::array<float, 3>{ 150.0f, -40.0f, 0.0f }.data(), 3, dec.origin);
    std::copy_n(std::array<float, 3>{ -1.0f, 0.0f, 0.0f }.data(), 3, dec.normal);
    std::copy_n(std::array<float, 3>{ 0.0f, 1.0f, 0.0f }.data(), 3, dec.tangent);
    dec.width = 24.0f;
    dec.height = 24.0f;
    state.authoredDecals.push_back(dec);
    std::vector<EditorAuthoredDecalMesh> meshes(1);
    BuildEditorAuthoredDecalMesh(scene, dec, meshes[0]);

    const float camOrig[3] = { 0.0f, 0.0f, 0.0f };
    const float rayFwd[3] = { 1.0f, 0.0f, 0.0f };
    const EditorOverlayPickResult pick0 =
        PickEditorOverlayInstance(scene, state, meshes, camOrig, rayFwd);
    if (!Check(pick0.hit && !pick0.isAuthored && pick0.index == 0,
               "Ray pick should hit map overlay 0 at x=100"))
    {
        return false;
    }

    const float rayAuthored[3] = { 150.0f, -40.0f, 0.0f };
    const float lenA = std::sqrt(150.0f * 150.0f + 40.0f * 40.0f);
    const float dirA[3] = { rayAuthored[0] / lenA, rayAuthored[1] / lenA, 0.0f };
    const EditorOverlayPickResult pickAuth =
        PickEditorOverlayInstance(scene, state, meshes, camOrig, dirA);
    if (!Check(pickAuth.hit && pickAuth.isAuthored && pickAuth.index == 0,
               "Ray pick should hit authored decal 0"))
    {
        return false;
    }

    GetOrCreateEditorOverlayOverride(scene, state, 0u).visibility =
        EditorOverlayVisibility::Hidden;
    const EditorOverlayPickResult pickHiddenSkip =
        PickEditorOverlayInstance(scene, state, meshes, camOrig, rayFwd);
    const EditorOverlayPickResult pickHiddenIncl = PickEditorOverlayInstance(
        scene, state, meshes, camOrig, rayFwd, { scene.overlaySurfaces.size(), true });
    if (!Check(!pickHiddenSkip.hit && pickHiddenIncl.hit && pickHiddenIncl.index == 0,
               "Hidden map overlay should be skipped unless includeHidden=true"))
    {
        return false;
    }

    const LightProjectionCamera cam = MakeDefaultCam(1280.0f, 0.0f);
    const EditorOverlayMarqueeResult boxVis = SelectVisibleOverlaysInMarquee(
        cam, scene, state, meshes,
        { 0.0f, 0.0f, 1280.0f, 720.0f, false, false, -1, scene.overlaySurfaces.size(), nullptr,
          nullptr });
    const std::vector<int32_t> existingMap = { 0 };
    const EditorOverlayMarqueeResult boxAdd = SelectVisibleOverlaysInMarquee(
        cam, scene, state, meshes,
        { 0.0f, 0.0f, 1280.0f, 720.0f, true, false, -1, scene.overlaySurfaces.size(), &existingMap,
          nullptr });
    return Check(boxVis.mapIndices == std::vector<int32_t>{ 1 } &&
                     boxVis.authoredIndices == std::vector<int32_t>{ 0 } &&
                     boxAdd.mapIndices == std::vector<int32_t>{ 0, 1 },
                 "Marquee selection must filter hidden items and merge additive selections");
}

bool TestOverlayRtCleanupPresetsAndPerInstanceRestore()
{
    EditorScene scene;
    for (int i = 0; i < 4; i++)
    {
        EditorOverlaySurface s;
        s.shaderName = "ov/item_" + std::to_string(i);
        s.hasExplicitCategory = true;
        s.category = (i < 2) ? EditorOverlayCategory::FakeShadow
                             : (i == 2 ? EditorOverlayCategory::FakeFlare
                                       : EditorOverlayCategory::Decal);
        AppendQuadToOverlaySurface(s, { float(i) * 40.0f, 0.0f, 0.0f, 10.0f, 10.0f });
        scene.overlaySurfaces.push_back(std::move(s));
    }
    SplitEditorSceneOverlayInstances(scene);

    EditorOverlayLevelState state;
    state.hiddenCategories[size_t(EditorOverlayCategory::FakeShadow)] = true;
    state.hiddenCategories[size_t(EditorOverlayCategory::FakeFlare)] = true;

    EditorOverlayInstanceOverride &forceVis = GetOrCreateEditorOverlayOverride(scene, state, 1u);
    forceVis.visibility = EditorOverlayVisibility::Visible;

    const EditorResolvedOverlayState r0 = ResolveEditorOverlayInstanceState(scene, state, 0u);
    const EditorResolvedOverlayState r1 = ResolveEditorOverlayInstanceState(scene, state, 1u);
    const EditorResolvedOverlayState r2 = ResolveEditorOverlayInstanceState(scene, state, 2u);
    const EditorResolvedOverlayState r3 = ResolveEditorOverlayInstanceState(scene, state, 3u);
    if (!Check(!r0.effectiveVisible && r1.effectiveVisible && !r2.effectiveVisible &&
                   r3.effectiveVisible,
               "RT preset hide must hide Shadows+Flares while explicit Visible override survives"))
    {
        return false;
    }

    state.hiddenCategories.fill(false);
    GetOrCreateEditorOverlayOverride(scene, state, 1u).visibility =
        EditorOverlayVisibility::Inherit;
    GetOrCreateEditorOverlayOverride(scene, state, 2u).opacity = 0.65f;
    PruneIdentityOverlayOverrides(state);
    return Check(state.overrides.size() == 1u &&
                     state.overrides[0].key == scene.overlaySurfaces[2].instanceKey,
                 "PruneIdentityOverlayOverrides must drop identity entries and keep modified ones");
}

bool VerifyDarkenOpacityAndNormalOffset(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                        const EditorAssetSource &assets,
                                        const EditorCameraBasis &cam,
                                        EditorOverlayInstanceOverride &ov)
{
    ov.opacity = 0.5f;
    ov.normalOffset = 1.5f;

    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool darkenOk =
        g_recordedRasterUploads.size() == 1u &&
        g_recordedRasterUploads[0].blendSrc == QR_BLEND_FACTOR_ZERO &&
        g_recordedRasterUploads[0].blendDst == QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR &&
        Near(g_recordedRasterUploads[0].color.data[0], 0.5f, 1.0e-3f) &&
        !g_recordedRasterUploads[0].vertices.empty() &&
        Near(g_recordedRasterUploads[0].vertices[0].position[2], EditorMetersLength(6.5f), 1.0e-4f);
    return Check(darkenOk,
                 "Darken opacity<1 must convert to ZERO/ONE_MINUS_SRC_COLOR + offset normals");
}

bool VerifySingleDarkenBlendAndPromotion(QrInstance dummyInstance, const EditorAssetSource &assets,
                                         QrMaterial fallbackMat, const EditorCameraBasis &cam)
{
    EditorSceneRuntime rt;
    EditorTexture tex;
    tex.name = "decals/darken";
    tex.width = 2;
    tex.height = 2;
    tex.rgba.assign(16u, 255u);
    tex.isNonTracedOverlay = true;
    rt.scene.textures.push_back(tex);

    EditorOverlaySurface s;
    s.shaderName = "decals/darken";
    AppendQuadToOverlaySurface(s, { 10.0f, 0.0f, 5.0f, 16.0f, 16.0f });
    EditorOverlayStage st;
    st.map = "decals/darken";
    st.blended = true;
    st.darkenDecal = true;
    st.blendSrc = QR_BLEND_FACTOR_DST_COLOR;
    st.blendDst = QR_BLEND_FACTOR_ZERO;
    s.stages.push_back(st);
    s.firstOverlayStage = 0u;
    s.endOverlayStage = 1u;
    rt.scene.overlaySurfaces.push_back(std::move(s));
    SplitEditorSceneOverlayInstances(rt.scene);
    rt.CaptureBaseSceneCounts();
    rt.materials.Ensure("decals/darken");
    rt.CreateTextureMaterials(dummyInstance, assets);

    EditorOverlayInstanceOverride &ov =
        GetOrCreateEditorOverlayOverride(rt.scene, rt.overlayState, 0u);
    if (!VerifyDarkenOpacityAndNormalOffset(rt, dummyInstance, assets, cam, ov))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    ov.opacity = 0.8f;
    ov.blendMode = EditorOverlayBlendMode::Additive;
    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool additiveOk = g_recordedRasterUploads.size() == 1u &&
                            g_recordedRasterUploads[0].blendSrc == QR_BLEND_FACTOR_SRC_ALPHA &&
                            g_recordedRasterUploads[0].blendDst == QR_BLEND_FACTOR_ONE;

    ov.blendMode = EditorOverlayBlendMode::Cutout;
    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool cutoutOk = g_recordedRasterUploads.size() == 1u &&
                          (g_recordedRasterUploads[0].pipelineState &
                           QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST) != 0u;

    ov.promoteToTraced = true;
    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool promotedOk = g_recordedTracedUploads.size() == 1u &&
                            g_recordedTracedUploads[0].uniqueID == 0x200000001ull &&
                            g_recordedRasterUploads.empty();
    rt.DestroyGpuResources(dummyInstance);
    return Check(additiveOk && cutoutOk && promotedOk,
                 "Blend overrides and per-instance Traced PBR promotion failed");
}

bool VerifySiblingOverlayPromotionAfterHide(QrInstance dummyInstance,
                                            const EditorAssetSource &assets, QrMaterial fallbackMat)
{
    EditorSceneRuntime rtProxy;
    EditorTexture matTex;
    matTex.name = "ov/metal";
    matTex.width = 2;
    matTex.height = 2;
    matTex.rgba.assign(16u, 200u);
    matTex.isNonTracedOverlay = true;
    rtProxy.scene.textures.push_back(matTex);

    EditorSurface mergedProxy;
    mergedProxy.textureName = "ov/metal";
    mergedProxy.texture = 0;
    mergedProxy.isOverlayOnly = true;
    mergedProxy.hasAuthoredNormals = true;
    mergedProxy.vertices.push_back(MakeOverlayTestVertex({ 0.0f, 0.0f, 0.0f, 0.0f, 0.0f }));
    mergedProxy.vertices.push_back(MakeOverlayTestVertex({ 10.0f, 0.0f, 0.0f, 1.0f, 0.0f }));
    mergedProxy.vertices.push_back(MakeOverlayTestVertex({ 10.0f, 10.0f, 0.0f, 1.0f, 1.0f }));
    mergedProxy.indices = { 0u, 1u, 2u };
    rtProxy.scene.surfaces.push_back(std::move(mergedProxy));

    EditorOverlaySurface ovPair;
    ovPair.shaderName = "ov/metal";
    AppendQuadToOverlaySurface(ovPair, { 0.0f, 0.0f, 0.0f, 10.0f, 10.0f });
    AppendQuadToOverlaySurface(ovPair, { 200.0f, 0.0f, 0.0f, 10.0f, 10.0f });
    EditorOverlayStage stM;
    stM.map = "ov/metal";
    stM.blended = true;
    ovPair.stages.push_back(stM);
    ovPair.firstOverlayStage = 0u;
    ovPair.endOverlayStage = 1u;
    rtProxy.scene.overlaySurfaces.push_back(std::move(ovPair));
    SplitEditorSceneOverlayInstances(rtProxy.scene);
    rtProxy.CaptureBaseSceneCounts();

    const int32_t mIdx = rtProxy.materials.Ensure("ov/metal");
    rtProxy.materials.At(size_t(mIdx)).mirror = true;
    rtProxy.CreateTextureMaterials(dummyInstance, assets);
    GetOrCreateEditorOverlayOverride(rtProxy.scene, rtProxy.overlayState, 0u).visibility =
        EditorOverlayVisibility::Hidden;

    ResetRuntimeUploadLog(true);
    rtProxy.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const bool siblingPromotedOk = g_recordedTracedUploads.size() == 1u &&
                                   g_recordedTracedUploads[0].uniqueID == 0x200000002ull;
    rtProxy.DestroyGpuResources(dummyInstance);
    return Check(siblingPromotedOk,
                 "Hiding one instance of material-promoted overlay must still upload visible siblings");
}

bool TestOverlayDisplayParamsAndTracedPbrPromotion()
{
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1234));
    const QrMaterial fallbackMat = 1;
    const EditorCameraBasis cam = {
        { 0.0f, 0.0f, 50.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        1.0f, 1.0f, 800.0f, 600.0f,
    };
    return VerifySingleDarkenBlendAndPromotion(dummyInstance, assets, fallbackMat, cam) &&
           VerifySiblingOverlayPromotionAfterHide(dummyInstance, assets, fallbackMat);
}

bool TestAuthoredDecalProjectionAndUpload()
{
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1235));
    const QrMaterial fallbackMat = 1;
    const EditorCameraBasis cam = {
        { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        1.0f, 1.0f, 800.0f, 600.0f,
    };

    EditorSceneRuntime rt;
    EditorTexture decTex;
    decTex.name = "decals/logo";
    decTex.width = 2;
    decTex.height = 2;
    decTex.rgba.assign(16u, 255u);
    rt.scene.textures.push_back(decTex);

    EditorSurface wall;
    wall.textureName = "walls/concrete";
    wall.hasAuthoredNormals = true;
    wall.vertices = {
        MakeOverlayTestVertex({ 100.0f, -100.0f, -100.0f, 0.0f, 0.0f, -1.0f, 0.0f, 0.0f }),
        MakeOverlayTestVertex({ 100.0f, 20.0f, -100.0f, 1.0f, 0.0f, -1.0f, 0.0f, 0.0f }),
        MakeOverlayTestVertex({ 100.0f, 20.0f, 100.0f, 1.0f, 1.0f, -1.0f, 0.0f, 0.0f }),
        MakeOverlayTestVertex({ 100.0f, -100.0f, 100.0f, 0.0f, 1.0f, -1.0f, 0.0f, 0.0f }),
    };
    wall.indices = { 0u, 2u, 1u, 0u, 3u, 2u };
    rt.scene.surfaces.push_back(wall);
    rt.CaptureBaseSceneCounts();
    rt.materials.Ensure("walls/concrete");
    rt.materials.Ensure("decals/logo");
    rt.CreateTextureMaterials(dummyInstance, assets);

    EditorAuthoredDecal dec;
    dec.name = "logo_1";
    dec.texture = "decals/logo";
    std::copy_n(std::array<float, 3>{ 100.0f, 0.0f, 0.0f }.data(), 3, dec.origin);
    std::copy_n(std::array<float, 3>{ -1.0f, 0.0f, 0.0f }.data(), 3, dec.normal);
    std::copy_n(std::array<float, 3>{ 0.0f, 1.0f, 0.0f }.data(), 3, dec.tangent);
    dec.width = 64.0f;
    dec.height = 64.0f;
    dec.depth = 16.0f;
    dec.clipToSurface = true;
    dec.blendMode = EditorOverlayBlendMode::Alpha;

    rt.overlayState.authoredDecals.push_back(dec);
    rt.RebuildAuthoredDecalCache();
    if (!Check(rt.authoredDecalMeshes.size() == 1u && rt.authoredDecalMeshes[0].valid &&
                   !rt.authoredDecalMeshes[0].vertices.empty(),
               "Authored decal clipping on wall failed"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }
    for (const QrVertex &v : rt.authoredDecalMeshes[0].vertices)
    {
        if (!Check(v.position[1] <= 20.001f, "Clipped decal must not overhang past wall y=20 edge"))
        {
            rt.DestroyGpuResources(dummyInstance);
            return false;
        }
    }

    EditorAuthoredDecal fallbackDec = dec;
    fallbackDec.origin[0] = 400.0f;
    EditorAuthoredDecalMesh fallbackMesh;
    BuildEditorAuthoredDecalMesh(rt.scene, fallbackDec, fallbackMesh);
    if (!Check(fallbackMesh.valid && fallbackMesh.indices.size() == 6u,
               "Off-wall authored decal should produce valid 2-triangle fallback quad"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool rasterOnlyOk = g_recordedTracedUploads.size() == 1u &&
                              g_recordedRasterUploads.size() == 1u;

    rt.overlayState.authoredDecals[0].promoteToTraced = true;
    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    bool foundTracedDecal = false;
    for (const RecordedTracedUpload &rec : g_recordedTracedUploads)
    {
        foundTracedDecal |= (rec.uniqueID == 0x280000001ull);
    }
    const bool promotedOk = foundTracedDecal && g_recordedRasterUploads.empty();
    rt.DestroyGpuResources(dummyInstance);
    return Check(rasterOnlyOk && promotedOk,
                 "Authored decal must route cleanly to raster OR traced PBR without duplication");
}

bool TestOverlayLevelYamlPersistenceAndRuntimeParity()
{
    const std::string baseYaml =
        "e1m1:\n"
        "  sky:\n"
        "    scale: 2.0\n"
        "e1m2:\n"
        "  fog:\n"
        "    density: 0.05\n";

    EditorOverlayLevelState state;
    state.hiddenCategories[size_t(EditorOverlayCategory::FakeShadow)] = true;
    state.hiddenCategories[size_t(EditorOverlayCategory::FakeFlare)] = true;
    EditorOverlayInstanceOverride ov;
    ov.key = "decals/blood#1@10_20_30";
    ov.visibility = EditorOverlayVisibility::Visible;
    ov.hasCategoryOverride = true;
    ov.categoryOverride = EditorOverlayCategory::Signage;
    ov.opacity = 0.75f;
    ov.blendMode = EditorOverlayBlendMode::Cutout;
    ov.normalOffset = 1.25f;
    ov.promoteToTraced = true;
    state.overrides.push_back(ov);

    EditorAuthoredDecal dec;
    dec.name = "sign_exit";
    dec.texture = "decals/exit";
    dec.category = EditorOverlayCategory::Signage;
    dec.origin[0] = 12.0f;
    dec.origin[1] = -34.0f;
    dec.origin[2] = 56.0f;
    dec.normal[0] = 1.0f;
    dec.normal[2] = 0.0f;
    dec.tangent[1] = 1.0f;
    dec.tangent[0] = 0.0f;
    dec.width = 40.0f;
    dec.height = 24.0f;
    dec.depth = 10.0f;
    dec.rotationDeg = 15.0f;
    dec.opacity = 0.9f;
    dec.blendMode = EditorOverlayBlendMode::Additive;
    dec.normalOffset = 0.5f;
    dec.promoteToTraced = true;
    dec.clipToSurface = false;
    dec.twoSided = true;
    dec.enabled = false;
    state.authoredDecals.push_back(dec);

    std::string yaml = baseYaml;
    MergeEditorLevelOverlaysYaml(yaml, "e1m1", state);

    EditorOverlayLevelState readBack;
    bool hasBlock = false;
    ReadEditorLevelOverlaysYaml(yaml, "e1m1", readBack, hasBlock);
    if (!Check(hasBlock && readBack == state &&
                   yaml.find("e1m2:\n  fog:\n    density: 0.05\n") != std::string::npos,
               "Level overlays YAML round-trip or sibling level preservation failed"))
    {
        return false;
    }

    EditorLevelDocument doc;
    doc.LoadFromText(yaml);
    EditorSceneRuntime runtime;
    const EditorLevelApplyResult applied = runtime.ApplyLevelDocument(doc, "e1m1");
    if (!Check(applied.hasOverlays && runtime.hasSavedOverlays && runtime.overlayState == state &&
                   runtime.authoredDecalMeshes.size() == 1u && runtime.authoredDecalMeshes[0].valid,
               "ApplyLevelDocument must load overlays state and build authored decal meshes identically"))
    {
        return false;
    }

    MergeEditorLevelOverlaysYaml(yaml, "e1m1", EditorOverlayLevelState{});
    EditorOverlayLevelState emptyRead;
    bool hasAfterClear = true;
    ReadEditorLevelOverlaysYaml(yaml, "e1m1", emptyRead, hasAfterClear);
    return Check(!hasAfterClear && emptyRead.IsEmpty(),
                 "Merging empty overlay state must remove overlays: block");
}

bool VerifyOverlayInitialTabAliases()
{
    struct TabAliasExpect
    {
        const char *name;
        int32_t tabIndex;
    };
    static constexpr TabAliasExpect kCases[4] = {
        { "Decals", 0 },
        { "Overlays", 0 },
        { "DecalsAndOverlays", 0 },
        { "AuthoredDecals", 1 },
    };
    for (const TabAliasExpect &c : kCases)
    {
        const EditorInitialTabResolution r = ResolveEditorInitialTab(c.name);
        if (!Check(r.matched && r.mode == EditorWorkspaceMode::Overlays && r.tabIndex == c.tabIndex,
                   "ResolveEditorInitialTab overlay aliases failed"))
        {
            return false;
        }
    }
    return true;
}

bool TestOverlayUndoRedoAndInitialTab()
{
    EditorMaterialTable mats;
    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    history.Reset(mats, s0);

    EditorUndoSnapshot s1 = s0;
    s1.state.overlayState.hiddenCategories[size_t(EditorOverlayCategory::FakeShadow)] = true;
    EditorAuthoredDecal d;
    d.name = "d_1";
    d.texture = "decals/crack";
    s1.state.overlayState.authoredDecals.push_back(d);
    s1.selection.selectedAuthoredDecal = 0;

    if (!Check(history.CommitIfChanged(s1) && history.NextUndoLabel() == "Overlays",
               "Overlay edit must record an 'Overlays' undo step"))
    {
        return false;
    }
    const EditorUndoSnapshot *undone = history.Undo();
    if (!Check(undone != nullptr && undone->state.overlayState.IsEmpty(),
               "Undo must restore initial overlayState"))
    {
        return false;
    }
    const EditorUndoSnapshot *redone = history.Redo();
    if (!Check(redone != nullptr && redone->state.overlayState == s1.state.overlayState &&
                   redone->selection.selectedAuthoredDecal == 0,
               "Redo must restore mutated overlayState and authored selection"))
    {
        return false;
    }
    return VerifyOverlayInitialTabAliases();
}

namespace
{

EditorSurfaceFace MakeQuadFace(float x0, float y0, float z0, float x1, float y1,
                               const std::string &tag = {}, uint32_t aliasId = 0)
{
    EditorSurfaceFace f;
    f.normal[2] = 1.0f;
    f.cluster = 1;
    f.instanceTag = tag;
    f.aliasInstanceId = aliasId;
    f.positions = {
        QrFloat3D{ { x0, y0, z0 } },
        QrFloat3D{ { x1, y0, z0 } },
        QrFloat3D{ { x1, y1, z0 } },
        QrFloat3D{ { x0, y1, z0 } },
    };
    f.texCoords = {
        QrFloat2D{ { 0.0f, 0.0f } },
        QrFloat2D{ { 1.0f, 0.0f } },
        QrFloat2D{ { 1.0f, 1.0f } },
        QrFloat2D{ { 0.0f, 1.0f } },
    };
    return f;
}

void AppendFaceToSurface(EditorSurface &surf, const EditorSurfaceFace &face)
{
    EditorSurfaceFace copy = face;
    const uint32_t baseVert = uint32_t(surf.vertices.size());
    copy.firstIndex = uint32_t(surf.indices.size());
    copy.indexCount = 6u;
    for (size_t i = 0; i < face.positions.size(); i++)
    {
        QrVertex v = {};
        std::copy_n(face.positions[i].data, 3, v.position);
        std::copy_n(face.normal, 3, v.normal);
        std::copy_n(face.texCoords[i].data, 2, v.texCoord);
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = face.cluster;
        surf.vertices.push_back(v);
    }
    const uint32_t idx[6] = { 0u, 1u, 2u, 0u, 2u, 3u };
    for (uint32_t k : idx)
    {
        surf.indices.push_back(baseVert + k);
    }
    surf.faces.push_back(std::move(copy));
}

EditorTexture MakeSolidTestTexture(const std::string &name, uint8_t r, uint8_t g, uint8_t b,
                                   bool overlay = false)
{
    EditorTexture t;
    t.name = name;
    t.width = 2;
    t.height = 2;
    t.isNonTracedOverlay = overlay;
    for (int i = 0; i < 4; i++)
    {
        t.rgba.push_back(r);
        t.rgba.push_back(g);
        t.rgba.push_back(b);
        t.rgba.push_back(255u);
    }
    return t;
}

} // namespace

EditorScene BuildSurfaceIslandSplitTestScene()
{
    EditorScene s;
    s.textures.push_back(MakeSolidTestTexture("textures/wall", 200, 200, 200));
    EditorSurface surf;
    surf.textureName = "textures/wall";
    surf.texture = 0;
    surf.hasAuthoredNormals = true;
    AppendFaceToSurface(surf, MakeQuadFace(0.0f, 0.0f, 0.0f, 10.0f, 10.0f, "room_a"));
    AppendFaceToSurface(surf, MakeQuadFace(10.0f, 0.0f, 0.0f, 20.0f, 10.0f, "room_a"));
    AppendFaceToSurface(surf, MakeQuadFace(20.0f, 0.0f, 0.0f, 30.0f, 10.0f, "room_b"));
    AppendFaceToSurface(surf, MakeQuadFace(100.0f, 0.0f, 0.0f, 110.0f, 10.0f, "room_a"));
    s.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(s);
    return s;
}

bool CheckSurfaceIslandGroupingDistinct(const EditorScene &a)
{
    const int32_t i0 = a.surfaceFaceToIsland[0][0];
    const int32_t i1 = a.surfaceFaceToIsland[0][1];
    const int32_t i2 = a.surfaceFaceToIsland[0][2];
    const int32_t i3 = a.surfaceFaceToIsland[0][3];
    if (i0 < 0 || i2 < 0 || i3 < 0)
    {
        return false;
    }
    return i0 == i1 && i2 != i0 && i3 != i0 && i3 != i2 &&
           a.surfaceIslands[size_t(i2)].instanceTag == "room_b";
}

bool TestSurfaceIslandSplittingAndFaceKeys()
{
    const EditorScene a = BuildSurfaceIslandSplitTestScene();
    const EditorScene b = BuildSurfaceIslandSplitTestScene();
    if (!Check(a.surfaceIslands.size() == 3u && a.surfaceFaceToIsland.size() == 1u &&
                   a.surfaceFaceToIsland[0].size() == 4u,
               "Expected 3 spatial/tag islands across 4 faces"))
    {
        return false;
    }

    const bool groupingOk = CheckSurfaceIslandGroupingDistinct(a);
    const bool deterministicOk =
        a.surfaceIslands[0].islandKey == b.surfaceIslands[0].islandKey &&
        a.surfaceIslands[1].islandKey == b.surfaceIslands[1].islandKey &&
        a.surfaceIslands[2].islandKey == b.surfaceIslands[2].islandKey;
    const std::string fk0 = BuildEditorSurfaceFaceKey(a, 0u, 0u);
    const std::string fk1 = BuildEditorSurfaceFaceKey(a, 0u, 1u);
    return Check(groupingOk && deterministicOk && !fk0.empty() && fk0 != fk1,
                 "Surface island weld, instanceTag split, deterministic key, or face key mismatch");
}

void BuildSingleLampPairTestRuntime(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                     const EditorAssetSource &assets)
{
    rt.settings.truelight = 1.0f;
    rt.scene.textures.push_back(MakeSolidTestTexture("textures/lamp_tile", 255, 180, 120));
    EditorSurface surf;
    surf.textureName = "textures/lamp_tile";
    surf.texture = 0;
    surf.hasAuthoredNormals = true;
    AppendFaceToSurface(surf, MakeQuadFace(-30.0f, -10.0f, 0.0f, -10.0f, 10.0f));
    AppendFaceToSurface(surf, MakeQuadFace(10.0f, -10.0f, 0.0f, 30.0f, 10.0f));
    rt.scene.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(rt.scene);
    EditorMaterialParams &mp =
        rt.materials.At(size_t(rt.materials.Ensure("textures/lamp_tile")));
    mp.luma = true;
    mp.emissiveFactor = 2.0f;
    mp.lightBrightness = 4.0f;
    rt.CreateTextureMaterials(dummyInstance, assets);
}

bool VerifyDisabledIslandUploadAndRayPick(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                          const EditorAssetSource &assets, QrMaterial fallbackMat,
                                          size_t baseDtalCount)
{
    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const bool uploadFiltered =
        g_recordedTracedUploads.size() == 1u && g_recordedTracedUploads[0].vertices.size() == 4u &&
        g_recordedTracedUploads[0].vertices[0].position[0] > 0.0f &&
        rt.emissiveLights.size() >= 1u && rt.emissiveLights.size() < baseDtalCount &&
        rt.emissiveLights[0].center[0] > 0.0f;

    const float rayOrigin[3] = { -20.0f, 0.0f, 50.0f };
    const float rayDir[3] = { 0.0f, 0.0f, -1.0f };
    const auto skipDisabled = [&](size_t s, size_t f) { return rt.IsFaceRenderEnabled(s, f); };
    const EditorFacePick pickHidden =
        PickSceneFace(rt.scene, rayOrigin, rayDir, &rt.materials, skipDisabled);
    const EditorFacePick pickShown = PickSceneFace(rt.scene, rayOrigin, rayDir, &rt.materials);
    return Check(uploadFiltered, "Disabled island must be omitted from uploaded mesh and DTAL") &&
           Check(pickHidden.surface < 0 && pickShown.surface == 0 && pickShown.face == 0,
                 "Disabled island must be omitted from filtered ray picking");
}

bool TestPerSurfaceDisableExcludesRenderAndDtal()
{
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1235));
    const QrMaterial fallbackMat = 1;

    EditorSceneRuntime rt;
    BuildSingleLampPairTestRuntime(rt, dummyInstance, assets);

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const size_t baseTracedCount = g_recordedTracedUploads.size();
    const size_t baseDtalCount = rt.emissiveLights.size();
    if (!Check(baseTracedCount == 1u && baseDtalCount >= 2u,
               "Expected baseline emissive surface upload and >= 2 DTAL lights"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    const int32_t islLeft = rt.scene.surfaceFaceToIsland[0][0];
    const int32_t islRight = rt.scene.surfaceFaceToIsland[0][1];
    EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
        rt.surfaceState, rt.scene.surfaceIslands[size_t(islLeft)].islandKey,
        EditorSurfaceTargetGranularity::Island);
    ov.hasEnabled = true;
    ov.enabled = false;
    rt.RebuildSurfaceMask();

    const bool maskOk =
        !rt.IsIslandRenderEnabled(size_t(islLeft)) && !rt.IsIslandDtalEnabled(size_t(islLeft)) &&
        rt.IsIslandRenderEnabled(size_t(islRight)) && rt.IsIslandDtalEnabled(size_t(islRight)) &&
        rt.SurfaceHasAnyDisabledFace(0u);
    const bool uploadPickOk =
        VerifyDisabledIslandUploadAndRayPick(rt, dummyInstance, assets, fallbackMat, baseDtalCount);
    rt.DestroyGpuResources(dummyInstance);
    return Check(maskOk, "Surface render/DTAL mask mismatch") && uploadPickOk;
}

bool TestSurfaceGroupsDisableAndYamlParity()
{
    const std::string baseYaml =
        "e1m1:\n"
        "  sky:\n"
        "    scale: 1.5\n"
        "e1m2:\n"
        "  fog:\n"
        "    density: 0.02\n";

    EditorSceneRuntime rt;
    rt.scene.textures.push_back(MakeSolidTestTexture("textures/trim", 180, 180, 180));
    EditorSurface surf;
    surf.textureName = "textures/trim";
    surf.texture = 0;
    AppendFaceToSurface(surf, MakeQuadFace(0.0f, 0.0f, 0.0f, 10.0f, 10.0f));
    AppendFaceToSurface(surf, MakeQuadFace(40.0f, 0.0f, 0.0f, 50.0f, 10.0f));
    AppendFaceToSurface(surf, MakeQuadFace(80.0f, 0.0f, 0.0f, 90.0f, 10.0f));
    rt.scene.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(rt.scene);
    rt.materials.Ensure("textures/trim");

    EditorSurfaceLevelState state;
    EditorSurfaceGroup hidGrp;
    hidGrp.name = "hidden";
    hidGrp.enabled = false;
    hidGrp.allowDtal = false;
    state.groups.push_back(hidGrp);
    for (int f = 0; f < 2; f++)
    {
        const int32_t islIdx = rt.scene.surfaceFaceToIsland[0][size_t(f)];
        EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
            state, rt.scene.surfaceIslands[size_t(islIdx)].islandKey,
            EditorSurfaceTargetGranularity::Island);
        ov.group = "hidden";
    }
    EditorSurfaceOverride &faceOv = GetOrCreateEditorSurfaceOverride(
        state, BuildEditorSurfaceFaceKey(rt.scene, 0u, 2u), EditorSurfaceTargetGranularity::Face);
    faceOv.hasAllowDtal = true;
    faceOv.allowDtal = false;

    std::string yaml = baseYaml;
    MergeEditorLevelSurfacesYaml(yaml, "e1m1", state);
    EditorSurfaceLevelState readBack;
    bool hasBlock = false;
    ReadEditorLevelSurfacesYaml(yaml, "e1m1", readBack, hasBlock);
    if (!Check(hasBlock && readBack == state &&
                   yaml.find("e1m2:\n  fog:\n    density: 0.02\n") != std::string::npos,
               "Surfaces YAML round-trip or sibling level preservation failed"))
    {
        return false;
    }

    EditorLevelDocument doc;
    doc.LoadFromText(yaml);
    const EditorLevelApplyResult applied = rt.ApplyLevelDocument(doc, "e1m1");
    const bool parityOk =
        applied.hasSurfaces && rt.hasSavedSurfaces && rt.surfaceState == state &&
        !rt.IsFaceRenderEnabled(0u, 0u) && !rt.IsFaceDtalEnabled(0u, 0u) &&
        !rt.IsFaceRenderEnabled(0u, 1u) && !rt.IsFaceDtalEnabled(0u, 1u) &&
        rt.IsFaceRenderEnabled(0u, 2u) && !rt.IsFaceDtalEnabled(0u, 2u);

    MergeEditorLevelSurfacesYaml(yaml, "e1m1", EditorSurfaceLevelState{});
    EditorSurfaceLevelState cleared;
    bool hasAfterClear = true;
    ReadEditorLevelSurfacesYaml(yaml, "e1m1", cleared, hasAfterClear);
    return Check(parityOk && !hasAfterClear && cleared.IsEmpty(),
                 "ApplyLevelDocument surface groups parity or empty YAML cleanup failed");
}

EditorOverlaySurface MakeColoredNeonTestOverlay(float r, float g, float b)
{
    EditorOverlaySurface s;
    s.shaderName = "decals/neon";
    AppendQuadToOverlaySurface(s, { 10.0f, 0.0f, 5.0f, 16.0f, 16.0f });
    EditorOverlayStage st;
    st.map = "decals/neon";
    st.blended = true;
    st.additive = true;
    st.blendSrc = QR_BLEND_FACTOR_ONE;
    st.blendDst = QR_BLEND_FACTOR_ONE;
    s.stages.push_back(st);
    s.firstOverlayStage = 0u;
    s.endOverlayStage = 1u;
    s.hasInstanceColor = true;
    s.instanceColor[0] = r;
    s.instanceColor[1] = g;
    s.instanceColor[2] = b;
    return s;
}

bool VerifyHostInstanceColorsAndKeys(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                      const EditorAssetSource &assets, const EditorCameraBasis &cam)
{
    const bool keysOk = rt.scene.overlaySurfaces.size() == 2u &&
                        rt.scene.overlaySurfaces[0].instanceKey.find("@cff0000") !=
                            std::string::npos &&
                        rt.scene.overlaySurfaces[1].instanceKey.find("@c0000ff") !=
                            std::string::npos;

    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool hostColOk = g_recordedRasterUploads.size() == 2u &&
                           Near(g_recordedRasterUploads[0].color.data[0], 1.5f, 0.05f) &&
                           g_recordedRasterUploads[0].color.data[2] < 0.05f &&
                           g_recordedRasterUploads[1].color.data[2] > 1.4f &&
                           g_recordedRasterUploads[1].color.data[0] < 0.05f;
    return Check(keysOk, "Host instanceColor keysOk failed") &&
           Check(hostColOk, "Host instanceColor hostColOk failed");
}

bool IsPromotedYellowOverlay(const RecordedTracedUpload *rec)
{
    return rec != nullptr && Near(rec->layerColor0.data[0], 1.0f, 1e-3f) &&
           Near(rec->layerColor0.data[1], 1.0f, 1e-3f) && rec->layerColor0.data[2] < 0.05f;
}

bool IsStaticBlueEmissiveBatch(const RecordedTracedUpload *rec)
{
    return rec != nullptr && rec->geomType == QR_GEOMETRY_TYPE_STATIC &&
           (rec->flags & QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT) != 0u &&
           rec->layerColor0.data[0] < 0.05f && rec->layerColor0.data[2] > 1.4f;
}

bool VerifyPromotedOverlayAndBatchTint(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                       const EditorAssetSource &assets, QrMaterial fallbackMat)
{
    EditorOverlayInstanceOverride &ov0 = rt.overlayState.overrides[0];
    ov0.hasColor = true;
    ov0.color[0] = 1.0f;
    ov0.color[1] = 1.0f;
    ov0.color[2] = 0.0f;
    ov0.promoteToTraced = true;
    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const RecordedTracedUpload *promotedOverlay = nullptr;
    const RecordedTracedUpload *staticEmissiveBatch = nullptr;
    for (const RecordedTracedUpload &rec : g_recordedTracedUploads)
    {
        if (rec.uniqueID == 0x200000001ull)
        {
            promotedOverlay = &rec;
        }
        else if (rec.uniqueID == 0x300000001ull)
        {
            staticEmissiveBatch = &rec;
        }
    }
    const bool promotedTintOk = g_recordedTracedUploads.size() == 2u &&
                                IsPromotedYellowOverlay(promotedOverlay) &&
                                IsStaticBlueEmissiveBatch(staticEmissiveBatch);
    return Check(promotedTintOk, "Host instanceColor promotedTintOk failed");
}

bool VerifyOverlayGroupDisableAndYamlRoundTrip(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                               const EditorAssetSource &assets,
                                               const EditorCameraBasis &cam)
{
    rt.overlayState.groups[0].enabled = false;
    rt.overlayState.overrides[0].promoteToTraced = false;
    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool groupDisableOk =
        g_recordedRasterUploads.size() == 1u && g_recordedTracedUploads.empty();

    std::string yaml = "e1m1:\n  sky:\n    scale: 1.0\n";
    MergeEditorLevelOverlaysYaml(yaml, "e1m1", rt.overlayState);
    EditorOverlayLevelState roundTrip;
    bool hasOv = false;
    ReadEditorLevelOverlaysYaml(yaml, "e1m1", roundTrip, hasOv);
    const bool yamlRoundTripOk = (roundTrip == rt.overlayState);
    return Check(groupDisableOk, "Host instanceColor groupDisableOk failed") &&
           Check(hasOv, "Host instanceColor hasOv failed") &&
           Check(yamlRoundTripOk, "Host instanceColor roundTrip YAML failed");
}

bool TestOverlayHostInstanceColorAndGroupColorOverrides()
{
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1236));
    const QrMaterial fallbackMat = 1;
    const EditorCameraBasis cam = {
        { 0.0f, 0.0f, 50.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        1.0f, 1.0f, 800.0f, 600.0f,
    };

    EditorSceneRuntime rt;
    rt.scene.textures.push_back(MakeSolidTestTexture("decals/neon", 255, 255, 255, true));
    rt.scene.overlaySurfaces.push_back(MakeColoredNeonTestOverlay(1.0f, 0.0f, 0.0f));
    rt.scene.overlaySurfaces.push_back(MakeColoredNeonTestOverlay(0.0f, 0.0f, 1.0f));
    SplitEditorSceneOverlayInstances(rt.scene);
    rt.CaptureBaseSceneCounts();
    rt.materials.Ensure("decals/neon");
    rt.CreateTextureMaterials(dummyInstance, assets);

    if (!VerifyHostInstanceColorsAndKeys(rt, dummyInstance, assets, cam))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    EditorOverlayGroup grp;
    grp.name = "green_grp";
    grp.hasColor = true;
    grp.color[0] = 0.0f;
    grp.color[1] = 1.0f;
    grp.color[2] = 0.0f;
    grp.emissiveScale = 2.0f;
    rt.overlayState.groups.push_back(grp);
    EditorOverlayInstanceOverride &ov0 =
        GetOrCreateEditorOverlayOverride(rt.scene, rt.overlayState, 0u);
    ov0.group = "green_grp";

    ResetRuntimeUploadLog(true);
    rt.UploadWorldOverlays(dummyInstance, assets, cam, 0.0f);
    const bool groupTintOk = g_recordedRasterUploads.size() == 2u &&
                             g_recordedRasterUploads[0].color.data[1] > 2.5f &&
                             g_recordedRasterUploads[0].color.data[0] < 0.05f;
    const bool ok = Check(groupTintOk, "Host instanceColor groupTintOk failed") &&
                    VerifyPromotedOverlayAndBatchTint(rt, dummyInstance, assets, fallbackMat) &&
                    VerifyOverlayGroupDisableAndYamlRoundTrip(rt, dummyInstance, assets, cam);
    rt.DestroyGpuResources(dummyInstance);
    return ok;
}

bool TestEditorDisabledAndColorFilters()
{
    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    static constexpr float kGray[3] = { 0.45f, 0.46f, 0.45f };
    static constexpr float kRed[3] = { 1.0f, 0.15f, 0.05f };
    static constexpr float kGreen[3] = { 0.2f, 0.95f, 0.15f };
    static constexpr float kBlue[3] = { 0.1f, 0.55f, 1.0f };
    static constexpr float kPurple[3] = { 0.85f, 0.2f, 0.95f };

    const bool hueOk =
        ClassifyEditorColorHue(kWhite) == EditorColorHueBucket::Neutral &&
        ClassifyEditorColorHue(kGray) == EditorColorHueBucket::Neutral &&
        ClassifyEditorColorHue(kRed) == EditorColorHueBucket::Warm &&
        ClassifyEditorColorHue(kGreen) == EditorColorHueBucket::YellowGreen &&
        ClassifyEditorColorHue(kBlue) == EditorColorHueBucket::Cool &&
        ClassifyEditorColorHue(kPurple) == EditorColorHueBucket::Purple;

    EditorMaterialTable mats;
    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    history.Reset(mats, s0);

    EditorUndoSnapshot s1 = s0;
    EditorSurfaceGroup hiddenUndoGrp;
    hiddenUndoGrp.name = "hidden";
    hiddenUndoGrp.enabled = false;
    hiddenUndoGrp.allowDtal = false;
    s1.state.surfaceState.groups.push_back(hiddenUndoGrp);
    EditorSurfaceOverride sov;
    sov.key = "textures/wall#0@0_0_0";
    sov.group = "hidden";
    s1.state.surfaceState.overrides.push_back(sov);
    s1.selection.selectedSurfaceIslands = { 0 };
    history.CommitIfChanged(s1);
    const std::string undoLbl = history.NextUndoLabel();
    const bool lblOk = (undoLbl == "Surfaces & Groups");
    if (!lblOk)
    {
        std::fprintf(stderr, "undoLbl='%s'\n", undoLbl.c_str());
    }
    const EditorUndoSnapshot *undone = history.Undo();
    const bool undoOk = (undone != nullptr && undone->state.surfaceState.IsEmpty());
    const EditorUndoSnapshot *redone = history.Redo();
    const bool redoOk =
        (redone != nullptr && redone->state.surfaceState.groups.size() == 1u &&
         redone->selection.selectedSurfaceIslands == std::vector<int32_t>{ 0 });
    return Check(hueOk, "Color hue classification failed") &&
           Check(lblOk, "Undo label Surfaces & Groups failed") &&
           Check(undoOk, "Undo surfaceState restore failed") &&
           Check(redoOk, "Redo surfaceState restore failed");
}

bool VerifyGreenLightGroupResolution(const EditorMaterialParams &globalStrip)
{
    EditorSurfaceGroup green;
    green.name = "green_lights";
    green.hasLightColor = true;
    green.lightColor[0] = 0.1f;
    green.lightColor[1] = 1.0f;
    green.lightColor[2] = 0.2f;
    green.hasLightBrightness = true;
    green.lightBrightness = 6.0f;
    green.hasEmissiveFactor = true;
    green.emissiveFactor = 4.0f;
    const EditorMaterialParams rg = ApplyEditorSurfaceGroupMaterialOverrides(globalStrip, green);
    const bool flagsOk = green.HasMaterialOverrides() && rg.enabled && rg.emissiveEnabled && rg.luma;
    const bool colorsOk = rg.hasLightColor && Near(rg.lightColor[1], 1.0f) && rg.hasEmissiveTint &&
                          Near(rg.emissiveTint[0], 0.1f) && Near(rg.emissiveTint[1], 1.0f);
    const bool scalarsOk = Near(rg.roughnessOverride, 0.25f) && Near(rg.lightBrightness, 6.0f) &&
                           Near(rg.emissiveFactor, 4.0f);
    return Check(flagsOk && colorsOk && scalarsOk,
                 "Group overrides should merge with inherited fields cleanly");
}

bool VerifySurfaceGroupInheritAndGreenLight(const EditorMaterialParams &globalStrip)
{
    EditorSurfaceGroup empty;
    empty.name = "empty";
    const EditorMaterialParams inherited =
        ApplyEditorSurfaceGroupMaterialOverrides(globalStrip, empty);
    if (!Check(!empty.HasMaterialOverrides() && (inherited == globalStrip),
               "Empty group should inherit global material 1:1"))
    {
        return false;
    }
    return VerifyGreenLightGroupResolution(globalStrip);
}

bool VerifySurfaceGroupEmissivePriority(const EditorMaterialParams &globalStrip)
{
    EditorSurfaceGroup offGrp;
    offGrp.name = "off_lights";
    offGrp.hasEmissiveEnabled = true;
    offGrp.emissiveEnabled = false;
    const EditorMaterialParams resolvedOff =
        ApplyEditorSurfaceGroupMaterialOverrides(globalStrip, offGrp);
    const bool offOk = offGrp.HasMaterialOverrides() && !resolvedOff.emissiveEnabled &&
                       !resolvedOff.luma && globalStrip.emissiveEnabled && globalStrip.luma;

    EditorSurfaceGroup forcedLight = offGrp;
    forcedLight.hasLuma = true;
    forcedLight.luma = true;
    const EditorMaterialParams resolvedForcedLight =
        ApplyEditorSurfaceGroupMaterialOverrides(globalStrip, forcedLight);
    const bool forcedLightOk =
        !resolvedForcedLight.emissiveEnabled && resolvedForcedLight.luma;
    return Check(offOk, "Group emissive=false should override global emissive and DTAL") &&
           Check(forcedLightOk, "Explicit group is_light=true should win over emissive=false");
}

bool VerifySurfaceGroupPbrAndClear(const EditorMaterialParams &globalStrip)
{
    EditorSurfaceGroup pbr;
    pbr.name = "pbr";
    pbr.hasEmissiveColor = true;
    pbr.emissiveColor[0] = 0.0f;
    pbr.emissiveColor[1] = 0.9f;
    pbr.emissiveColor[2] = 0.9f;
    pbr.hasLightColor = true;
    pbr.lightColor[0] = 0.0f;
    pbr.lightColor[1] = 1.0f;
    pbr.lightColor[2] = 0.1f;
    pbr.hasBaseTint = true;
    pbr.baseTint[0] = 0.5f;
    pbr.baseTint[1] = 0.7f;
    pbr.baseTint[2] = 0.9f;
    pbr.hasBaseFactor = true;
    pbr.baseFactor = 1.4f;
    pbr.hasRoughnessOverride = true;
    pbr.roughnessOverride = 0.05f;
    pbr.hasMetalnessFactor = true;
    pbr.metalnessFactor = 0.85f;
    const EditorMaterialParams rp = ApplyEditorSurfaceGroupMaterialOverrides(globalStrip, pbr);
    const bool colOk = rp.hasEmissiveTint && Near(rp.emissiveTint[2], 0.9f) &&
                       rp.hasLightColor && Near(rp.lightColor[1], 1.0f) &&
                       Near(rp.lightColor[2], 0.1f) && rp.hasBaseTint;
    const bool scalarOk = Near(rp.baseTint[0], 0.5f) && Near(rp.baseFactor, 1.4f) &&
                          Near(rp.roughnessOverride, 0.05f) && Near(rp.metalnessFactor, 0.85f);
    pbr.ClearMaterialOverrides();
    const bool clearOk = !pbr.HasMaterialOverrides() && pbr.name == "pbr";
    return Check(colOk && scalarOk, "Independent emissive/light color and PBR overrides failed") &&
           Check(clearOk, "ClearMaterialOverrides failed");
}

bool TestSurfaceGroupMaterialOverridesAndPriority()
{
    EditorMaterialParams globalStrip;
    globalStrip.enabled = true;
    globalStrip.emissiveEnabled = true;
    globalStrip.emissiveFactor = 2.5f;
    globalStrip.luma = true;
    globalStrip.lightBrightness = 3.0f;
    globalStrip.baseFactor = 1.0f;
    globalStrip.glossEnabled = true;
    globalStrip.roughnessOverride = 0.25f;

    return VerifySurfaceGroupInheritAndGreenLight(globalStrip) &&
           VerifySurfaceGroupEmissivePriority(globalStrip) &&
           VerifySurfaceGroupPbrAndClear(globalStrip);
}

bool TestSurfaceGroupEmissiveTintPixelMath()
{
    static constexpr float kGreenTint[3] = { 0.1f, 1.0f, 0.1f };

    uint8_t casing[3] = { 80u, 82u, 85u };
    ApplyEditorEmissiveTintToPixel(kGreenTint, 0.0f, nullptr, false, casing, nullptr);
    const bool casingUntouched = casing[0] == 80u && casing[1] == 82u && casing[2] == 85u;

    uint8_t whiteBulb[3] = { 255u, 255u, 255u };
    ApplyEditorEmissiveTintToPixel(kGreenTint, 1.0f, nullptr, false, whiteBulb, nullptr);
    const bool whiteToGreen = whiteBulb[1] >= 250u && whiteBulb[0] <= 30u && whiteBulb[2] <= 30u;

    uint8_t blueBulb[3] = { 0u, 0u, 255u };
    ApplyEditorEmissiveTintToPixel(kGreenTint, 1.0f, nullptr, false, blueBulb, nullptr);
    const bool blueToBrightGreen = blueBulb[1] >= 250u && blueBulb[0] <= 30u && blueBulb[2] <= 30u;

    uint8_t darkBase[3] = { 10u, 10u, 10u };
    uint8_t emissMap[3] = { 255u, 240u, 220u };
    ApplyEditorEmissiveTintToPixel(kGreenTint, 1.0f, emissMap, true, darkBase, emissMap);
    const bool darkAdditiveGreen =
        darkBase[1] >= 250u && darkBase[0] <= 30u && darkBase[2] <= 30u &&
        emissMap[1] >= 250u && emissMap[0] <= 30u && emissMap[2] <= 30u;

    return Check(casingUntouched, "Non-emissive casing pixels must remain untouched") &&
           Check(whiteToGreen, "White emissive strip should tint bright green") &&
           Check(blueToBrightGreen, "Blue emissive strip should recolor without brightness crush") &&
           Check(darkAdditiveGreen, "Dark diffuse with bright emissive map must tint green");
}

void BuildStripLightMultiGroupRuntime(EditorSceneRuntime &rt, QrInstance dummyInstance,
                                       const EditorAssetSource &assets,
                                       EditorMaterialParams &globalMat)
{
    rt.settings.truelight = 1.0f;

    EditorTexture stripTex;
    stripTex.name = "textures/strip_light";
    stripTex.width = 2;
    stripTex.height = 2;
    stripTex.rgba = {
        255u, 255u, 255u, 255u,  255u, 255u, 255u, 255u,
        90u,  90u,  90u,  255u,  90u,  90u,  90u,  255u,
    };
    stripTex.defaultEmissiveTexture = "textures/strip_light_glow";

    EditorTexture glowTex;
    glowTex.name = "textures/strip_light_glow";
    glowTex.width = 2;
    glowTex.height = 2;
    glowTex.rgba = {
        255u, 255u, 255u, 255u,  255u, 255u, 255u, 255u,
        0u,   0u,   0u,   255u,  0u,   0u,   0u,   255u,
    };

    rt.scene.textures.push_back(stripTex);
    rt.scene.textures.push_back(glowTex);

    EditorSurface surf;
    surf.textureName = "textures/strip_light";
    surf.texture = 0;
    surf.hasAuthoredNormals = true;
    AppendFaceToSurface(surf, MakeQuadFace(-40.0f, -10.0f, 0.0f, -10.0f, 10.0f));
    AppendFaceToSurface(surf, MakeQuadFace(10.0f, -10.0f, 0.0f, 40.0f, 10.0f));
    AppendFaceToSurface(surf, MakeQuadFace(60.0f, -10.0f, 0.0f, 90.0f, 10.0f));
    rt.scene.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(rt.scene);

    EditorMaterialParams &m =
        rt.materials.At(size_t(rt.materials.Ensure("textures/strip_light")));
    m.enabled = true;
    m.emissiveEnabled = true;
    m.emissiveTexture = "textures/strip_light_glow";
    m.emissiveFactor = 2.0f;
    m.luma = true;
    m.lightBrightness = 2.0f;
    globalMat = m;
    rt.CreateTextureMaterials(dummyInstance, assets);

    EditorSurfaceGroup greenGrp;
    greenGrp.name = "green_lights";
    greenGrp.hasLightColor = true;
    greenGrp.lightColor[0] = 0.05f;
    greenGrp.lightColor[1] = 1.0f;
    greenGrp.lightColor[2] = 0.05f;
    greenGrp.hasLightBrightness = true;
    greenGrp.lightBrightness = 5.0f;

    EditorSurfaceGroup offGrp;
    offGrp.name = "off_lights";
    offGrp.hasEmissiveEnabled = true;
    offGrp.emissiveEnabled = false;

    rt.surfaceState.groups = { greenGrp, offGrp };
    const int32_t islGreen = rt.scene.surfaceFaceToIsland[0][1];
    const int32_t islOff = rt.scene.surfaceFaceToIsland[0][2];
    GetOrCreateEditorSurfaceOverride(rt.surfaceState,
                                     rt.scene.surfaceIslands[size_t(islGreen)].islandKey,
                                     EditorSurfaceTargetGranularity::Island)
        .group = "green_lights";
    GetOrCreateEditorSurfaceOverride(rt.surfaceState,
                                     rt.scene.surfaceIslands[size_t(islOff)].islandKey,
                                     EditorSurfaceTargetGranularity::Island)
        .group = "off_lights";
}

bool CheckStripLightDtalPartitions(const std::vector<EditorEmissiveLight> &lights)
{
    bool foundWhiteDtal = false;
    bool foundGreenDtal = false;
    bool foundOffDtal = false;
    for (const EditorEmissiveLight &dl : lights)
    {
        if (dl.center[0] < 0.0f)
        {
            foundWhiteDtal = dl.info.color.data[0] > 0.1f && dl.info.color.data[1] > 0.1f &&
                             dl.info.color.data[2] > 0.1f;
        }
        else if (dl.center[0] < 50.0f)
        {
            foundGreenDtal = dl.info.color.data[1] > dl.info.color.data[0] * 10.0f &&
                             dl.info.color.data[1] > dl.info.color.data[2] * 10.0f;
        }
        else
        {
            foundOffDtal = true;
        }
    }
    return foundWhiteDtal && foundGreenDtal && !foundOffDtal;
}

bool HasZeroEmissionTracedUploadPastX(const std::vector<RecordedTracedUpload> &uploads, float minX)
{
    for (const RecordedTracedUpload &rec : uploads)
    {
        if (!rec.vertices.empty() && rec.vertices[0].position[0] > minX &&
            rec.defaultEmission == 0.0f)
        {
            return true;
        }
    }
    return false;
}

bool VerifyStripMultiGroupSplitAndDtal(const EditorSceneRuntime &rt, bool &foundOffUploadZeroEmit)
{
    const bool maskOk = rt.SurfaceHasMaterialGroups(0u) &&
                        rt.FaceMaterialGroupIndex(0u, 0u) == -1 &&
                        rt.FaceMaterialGroupIndex(0u, 1u) == 0 &&
                        rt.FaceMaterialGroupIndex(0u, 2u) == 1;
    const bool threeBatchesOk =
        g_recordedTracedUploads.size() == 3u &&
        g_recordedTracedUploads[0].uniqueID != g_recordedTracedUploads[1].uniqueID &&
        g_recordedTracedUploads[1].uniqueID != g_recordedTracedUploads[2].uniqueID;

    foundOffUploadZeroEmit = HasZeroEmissionTracedUploadPastX(g_recordedTracedUploads, 1.0f);
    return Check(maskOk, "Per-face group index mask mismatch") &&
           Check(threeBatchesOk, "Expected 3 static sub-batches for 3 group slots on 1 surface") &&
           Check(CheckStripLightDtalPartitions(rt.emissiveLights),
                 "Per-group DTAL splitting failed (white ungrouped, green group, off excluded)");
}

bool VerifyStripGreenBakePixel(EditorSceneRuntime &rt, const EditorMaterialParams &globalMat,
                               const EditorSurfaceGroup &greenGrp, QrInstance dummyInstance,
                               const EditorAssetSource &assets, QrMaterial fallbackMat)
{
    ResetRuntimeUploadLog(true);
    rt.materialBakes.Destroy(dummyInstance);
    const EditorMaterialParams greenMatParams =
        ApplyEditorSurfaceGroupMaterialOverrides(globalMat, greenGrp);
    const QrMaterial greenBaked = rt.SurfaceMaterialWithOverride(
        dummyInstance, assets, rt.scene.surfaces[0], greenMatParams, fallbackMat);
    const size_t stripRow = (size_t(g_lastBakedHeight) / 4u) * size_t(g_lastBakedWidth) * 4u;
    const size_t casingRow =
        ((size_t(g_lastBakedHeight) * 3u) / 4u) * size_t(g_lastBakedWidth) * 4u;
    const bool greenOk = greenBaked != QR_NO_MATERIAL && g_lastBakedWidth > 0u &&
                         g_lastBakedAlbedo.size() >= stripRow + 4u &&
                         g_lastBakedAlbedo[stripRow + 1u] >= 240u &&
                         g_lastBakedAlbedo[stripRow + 0u] <= 20u &&
                         g_lastBakedAlbedo[stripRow + 2u] <= 20u;
    const bool casingOk = g_lastBakedAlbedo.size() >= casingRow + 4u &&
                          std::abs(int(g_lastBakedAlbedo[casingRow + 0u]) -
                                   int(g_lastBakedAlbedo[casingRow + 1u])) <= 3 &&
                          g_lastBakedAlbedo[casingRow + 1u] < 140u;
    return Check(greenOk && casingOk,
                 "Green group bake must tint glowing strip while keeping metal neutral");
}

bool VerifyStripOffBakeAndBlueLumaOnly(EditorSceneRuntime &rt, EditorMaterialParams &globalMat,
                                        const EditorSurfaceGroup &offGrp, QrInstance dummyInstance,
                                        const EditorAssetSource &assets, QrMaterial fallbackMat)
{
    g_lastBakedRme.clear();
    const EditorMaterialParams offMatParams =
        ApplyEditorSurfaceGroupMaterialOverrides(globalMat, offGrp);
    const QrMaterial offMat = rt.SurfaceMaterialWithOverride(
        dummyInstance, assets, rt.scene.surfaces[0], offMatParams, fallbackMat);
    bool offBakeZeroEmission = !rt.MaterialEmissionOf(offMat).valid;
    for (size_t p = 0; p + 3u < g_lastBakedRme.size(); p += 4u)
    {
        if (g_lastBakedRme[p + 2u] != 0u)
        {
            offBakeZeroEmission = false;
            break;
        }
    }
    if (!Check(offBakeZeroEmission, "Off group bake must have zero emission in RME channel"))
    {
        return false;
    }

    globalMat.emissiveEnabled = false;
    globalMat.luma = false;
    rt.materials.At(size_t(rt.materials.Ensure("textures/strip_light"))) = globalMat;
    rt.surfaceState.groups[1].name = "blue_only";
    rt.surfaceState.groups[1].emissiveEnabled = true;
    rt.surfaceState.groups[1].hasLuma = true;
    rt.surfaceState.groups[1].luma = true;
    rt.surfaceState.groups[1].hasLightColor = true;
    rt.surfaceState.groups[1].lightColor[0] = 0.1f;
    rt.surfaceState.groups[1].lightColor[1] = 0.2f;
    rt.surfaceState.groups[1].lightColor[2] = 1.0f;
    rt.surfaceState.overrides.erase(rt.surfaceState.overrides.begin());
    rt.surfaceState.overrides[0].group = "blue_only";
    rt.surfaceState.groups.erase(rt.surfaceState.groups.begin());

    ResetRuntimeUploadLog(true);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);
    const bool onlyBlueDtal =
        rt.emissiveLights.size() >= 1u &&
        std::all_of(rt.emissiveLights.begin(), rt.emissiveLights.end(),
                    [](const EditorEmissiveLight &dl) {
                        return dl.center[0] > 50.0f &&
                               dl.info.color.data[2] > dl.info.color.data[0] * 4.0f &&
                               dl.info.color.data[2] > dl.info.color.data[1] * 2.5f;
                    });
    return Check(onlyBlueDtal,
                 "Group is_light=true should cast DTAL when global material luma=false");
}

bool TestSurfaceGroupPerSlotDtalAndMaskSplit()
{
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1237));
    const QrMaterial fallbackMat = 1;

    EditorSceneRuntime rt;
    EditorMaterialParams globalMat;
    BuildStripLightMultiGroupRuntime(rt, dummyInstance, assets, globalMat);
    const EditorSurfaceGroup greenGrp = rt.surfaceState.groups[0];
    const EditorSurfaceGroup offGrp = rt.surfaceState.groups[1];

    ResetRuntimeUploadLog(true);
    rt.materialBakes.Destroy(dummyInstance);
    rt.UploadStaticGeometry(dummyInstance, assets, fallbackMat);

    bool foundOffUploadZeroEmit = false;
    const bool ok =
        VerifyStripMultiGroupSplitAndDtal(rt, foundOffUploadZeroEmit) &&
        Check(foundOffUploadZeroEmit, "Off group sub-batch upload should have zero emission") &&
        VerifyStripGreenBakePixel(rt, globalMat, greenGrp, dummyInstance, assets, fallbackMat) &&
        VerifyStripOffBakeAndBlueLumaOnly(rt, globalMat, offGrp, dummyInstance, assets,
                                          fallbackMat);

    rt.DestroyGpuResources(dummyInstance);
    return ok;
}

bool TestSurfaceGroupExtendedYamlAndUndoRoundTrip()
{
    EditorSurfaceLevelState state;
    EditorSurfaceGroup hidden;
    hidden.name = "hidden";
    hidden.enabled = false;
    hidden.allowDtal = false;

    EditorSurfaceGroup custom;
    custom.name = "green_lights";
    custom.enabled = true;
    custom.allowDtal = true;
    custom.hasEmissiveEnabled = true;
    custom.emissiveEnabled = true;
    custom.hasEmissiveFactor = true;
    custom.emissiveFactor = 4.25f;
    custom.hasEmissiveColor = true;
    custom.emissiveColor[0] = 0.1f;
    custom.emissiveColor[1] = 0.95f;
    custom.emissiveColor[2] = 0.25f;
    custom.hasLuma = true;
    custom.luma = true;
    custom.hasLightColor = true;
    custom.lightColor[0] = 0.15f;
    custom.lightColor[1] = 1.0f;
    custom.lightColor[2] = 0.3f;
    custom.hasLightBrightness = true;
    custom.lightBrightness = 6.5f;
    custom.hasLightMinArea = true;
    custom.lightMinArea = 128.0f;
    custom.hasLightFocus = true;
    custom.lightFocus = 35.0f;
    custom.hasLightFocusSoft = true;
    custom.lightFocusSoft = 8.5f;
    custom.hasLightProjector = true;
    custom.lightProjector = true;
    custom.hasLightShafts = true;
    custom.lightShafts = true;
    custom.hasLightShaftsPower = true;
    custom.lightShaftsPower = 2.2f;
    custom.hasLightShaftsDistance = true;
    custom.lightShaftsDistance = 14.0f;
    custom.hasLightShaftsFalloff = true;
    custom.lightShaftsFalloff = 1.75f;
    custom.hasBaseTint = true;
    custom.baseTint[0] = 0.8f;
    custom.baseTint[1] = 0.9f;
    custom.baseTint[2] = 1.0f;
    custom.hasBaseFactor = true;
    custom.baseFactor = 1.25f;
    custom.hasGlossEnabled = true;
    custom.glossEnabled = true;
    custom.hasRoughnessOverride = true;
    custom.roughnessOverride = 0.12f;
    custom.hasMetalnessFactor = true;
    custom.metalnessFactor = 0.65f;
    state.groups = { hidden, custom };

    EditorSurfaceOverride ov;
    ov.key = "textures/strip_light#0@25_0_0";
    ov.group = "green_lights";
    state.overrides.push_back(ov);

    std::string yaml = "maps/test:\n  sky:\n    scale: 1\n";
    MergeEditorLevelSurfacesYaml(yaml, "maps/test", state);

    EditorSurfaceLevelState parsed;
    bool hasBlock = false;
    ReadEditorLevelSurfacesYaml(yaml, "maps/test", parsed, hasBlock);
    const bool yamlOk = hasBlock && parsed.groups.size() == 2u &&
                        !parsed.groups[0].HasMaterialOverrides() && !parsed.groups[0].enabled &&
                        !parsed.groups[0].allowDtal && parsed.groups[1] == custom &&
                        parsed.overrides == state.overrides;

    EditorMaterialTable mats;
    EditorUndoHistory history;
    EditorUndoSnapshot s0;
    history.Reset(mats, s0);
    EditorUndoSnapshot s1 = s0;
    s1.state.surfaceState = state;
    history.CommitIfChanged(s1);
    const EditorUndoSnapshot *u = history.Undo();
    const bool undoneEmpty = (u != nullptr && u->state.surfaceState.IsEmpty());
    const EditorUndoSnapshot *r = history.Redo();
    const bool undoOk = undoneEmpty && r != nullptr && r->state.surfaceState == state;
    return Check(yamlOk, "Extended surface group YAML round-trip failed") &&
           Check(undoOk, "Undo/Redo of extended surface group overrides failed");
}

void BuildUniformEmissiveTestRuntime(EditorSceneRuntime &rt)
{
    rt.settings = EditorRenderSettings{};
    rt.settings.truelight = 1.0f;
    rt.settings.emissiveNee = true;
    rt.settings.brightness = 1.0f;
    rt.settings.globalLightMult = 1.0f;
    rt.settings.emissionLightIntensity = 1.0f;
    rt.settings.dtalMinArea = 16.0f;

    EditorTexture brick;
    brick.name = "textures/brick";
    brick.width = 4;
    brick.height = 4;
    brick.rgba.resize(16u * 4u);
    for (size_t i = 0; i < 16u; ++i)
    {
        brick.rgba[i * 4u + 0u] = 200u;
        brick.rgba[i * 4u + 1u] = 100u;
        brick.rgba[i * 4u + 2u] = 50u;
        brick.rgba[i * 4u + 3u] = 255u;
    }
    rt.scene.textures.push_back(std::move(brick));

    EditorTexture norm;
    norm.name = "textures/brick_n";
    norm.width = 4;
    norm.height = 4;
    norm.rgba.resize(16u * 4u);
    for (size_t i = 0; i < 16u; ++i)
    {
        norm.rgba[i * 4u + 0u] = 128u;
        norm.rgba[i * 4u + 1u] = 128u;
        norm.rgba[i * 4u + 2u] = 255u;
        norm.rgba[i * 4u + 3u] = 255u;
    }
    rt.scene.textures.push_back(std::move(norm));

    EditorTexture pbr;
    pbr.name = "textures/pbr_wall";
    pbr.width = 4;
    pbr.height = 4;
    pbr.rgba.assign(16u * 4u, 220u);
    pbr.roughnessMask.assign(16u, 80u);
    rt.scene.textures.push_back(std::move(pbr));

    EditorSurface surf;
    surf.textureName = "textures/brick";
    surf.texture = 0;
    surf.hasAuthoredNormals = true;
    const float coords[4][3] = {
        { 0.0f, 0.0f, 0.0f },
        { 128.0f, 0.0f, 0.0f },
        { 128.0f, 0.0f, 128.0f },
        { 0.0f, 0.0f, 128.0f },
    };
    surf.vertices.clear();
    surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    surf.faces.clear();
    EditorSurfaceFace face;
    face.normal[1] = 1.0f;
    for (int i = 0; i < 4; ++i)
    {
        face.positions.push_back({ coords[i][0], coords[i][1], coords[i][2] });
        face.texCoords.push_back({ (i == 1 || i == 2) ? 1.0f : 0.0f, i >= 2 ? 1.0f : 0.0f });
        QrVertex v = {};
        std::copy_n(coords[i], 3, v.position);
        v.normal[1] = 1.0f;
        v.texCoord[0] = face.texCoords.back().data[0];
        v.texCoord[1] = face.texCoords.back().data[1];
        v.packedColor = 0xFFFFFFFFu;
        v.cluster = 1u;
        surf.vertices.push_back(v);
    }
    surf.faces.push_back(std::move(face));
    rt.scene.surfaces.push_back(std::move(surf));
    rt.materials.Rebuild(rt.scene);
}

bool CheckUniformUploadScale(EditorSceneRuntime &rt, QrInstance instance,
                             const EditorAssetSource &assets, EditorMaterialParams &params,
                             float factor, float expected)
{
    params.emissiveFactor = factor;
    ResetRuntimeUploadLog(true);
    const bool ok = rt.UploadStaticGeometry(instance, assets, QrMaterial(999u));
    return ok && g_recordedTracedUploads.size() == 1u && rt.materialBakes.Count() == 0u &&
           Near(g_recordedTracedUploads[0].defaultEmission, expected, 1e-4f);
}

bool CheckUniformDtalAutoAndCustomTint(EditorSceneRuntime &rt, const EditorDtalMaterialLookup &lookup,
                                      EditorMaterialParams &params)
{
    EditorDtalBuildResult dtal;
    params.emissiveFactor = 1.0f;
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, lookup, dtal);
    if (!Check(dtal.emissiveLights.size() == 1u &&
                   dtal.emissiveLights[0].info.material == QR_NO_MATERIAL &&
                   Near(dtal.emissiveLights[0].info.meanEmiss, 1.0f, 1e-4f) &&
                   dtal.emissiveLights[0].info.color.data[0] >
                       dtal.emissiveLights[0].info.color.data[1] * 1.9f &&
                   dtal.emissiveLights[0].info.color.data[1] >
                       dtal.emissiveLights[0].info.color.data[2] * 1.9f,
               "uniform auto DTAL must use unmasked mean albedo"))
    {
        return false;
    }

    params.luma = true;
    params.lightBrightness = 2.0f;
    params.hasLightColor = false;
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, lookup, dtal);
    if (!Check(dtal.emissiveLights.size() == 1u &&
                   dtal.emissiveLights[0].info.material == QR_NO_MATERIAL &&
                   Near(dtal.emissiveLights[0].info.meanEmiss, 1.0f, 1e-4f) &&
                   dtal.emissiveLights[0].info.color.data[0] >
                       dtal.emissiveLights[0].info.color.data[1] * 1.9f,
               "uniform explicit DTAL with default Light Color must use albedo"))
    {
        return false;
    }

    params.hasLightColor = true;
    params.lightColor[0] = 0.0f;
    params.lightColor[1] = 0.0f;
    params.lightColor[2] = 1.0f;
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, lookup, dtal);
    return Check(dtal.emissiveLights.size() == 1u &&
                     dtal.emissiveLights[0].info.material == QR_NO_MATERIAL &&
                     Near(dtal.emissiveLights[0].info.color.data[0], 0.0f, 1e-4f) &&
                     Near(dtal.emissiveLights[0].info.color.data[1], 0.0f, 1e-4f) &&
                     dtal.emissiveLights[0].info.color.data[2] > 0.01f,
                 "uniform explicit DTAL with Light Color override must use manual tint");
}

bool VerifyUniformEmissiveFastUnbakedPath()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorSceneRuntime rt;
    BuildUniformEmissiveTestRuntime(rt);
    const int32_t brickIdx = rt.materials.IndexOf("textures/brick");
    if (!Check(brickIdx >= 0, "brick material missing"))
    {
        return false;
    }

    EditorAssetSource assets;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    rt.CreateTextureMaterials(dummyInstance, assets);

    EditorMaterialParams &params = rt.materials.At(size_t(brickIdx));
    params.emissiveEnabled = true;
    params.luma = false;

    const bool okUploads = CheckUniformUploadScale(rt, dummyInstance, assets, params, 1.0f, 1.0f) &&
                           CheckUniformUploadScale(rt, dummyInstance, assets, params, 0.5f, 0.5f) &&
                           CheckUniformUploadScale(rt, dummyInstance, assets, params, 2.5f, 2.5f);
    if (!Check(okUploads, "uniform fast unbaked upload must keep 0 bakes and scale defaultEmission"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }

    const EditorDtalMaterialLookup lookup{
        [&](const EditorSurface &s, const EditorMaterialParams &p) {
            return rt.SurfaceMaterialWithOverride(dummyInstance, assets, s, p, QrMaterial(999u));
        },
        [&](QrMaterial m) { return rt.MaterialEmissionOf(m); },
    };
    const bool okDtal = CheckUniformDtalAutoAndCustomTint(rt, lookup, params);
    rt.DestroyGpuResources(dummyInstance);
    return okDtal;
}

int32_t ResolveUniformTestTexture(const std::string &n)
{
    if (n == "textures/brick")
    {
        return 0;
    }
    if (n == "textures/brick_n")
    {
        return 1;
    }
    return (n == "textures/pbr_wall") ? 2 : -1;
}

bool CheckUniformNormalCacheAndDtal(EditorSceneRuntime &rt, EditorMaterialBakes &bakes,
                                    QrInstance instance, const std::vector<QrMaterial> &pool,
                                    EditorMaterialParams &params)
{
    params.emissiveEnabled = true;
    params.emissiveFactor = 1.0f;
    params.normalTexture = "textures/brick_n";

    g_lastBakedRme.clear();
    bakes.BeginPass();
    const QrMaterial normMat1 =
        bakes.Get(instance, "textures/brick", params, rt.scene, pool, ResolveUniformTestTexture);
    const EditorMaterialEmission normEm = bakes.EmissionOf(normMat1);
    const bool okNormBake = normMat1 != QR_NO_MATERIAL && g_lastBakedRme.size() == 64u &&
                            g_lastBakedRme[2] == 255u && normEm.valid && normEm.uniform &&
                            !normEm.hasGlow && Near(normEm.mean, 1.0f, 1e-4f) &&
                            Near(normEm.color[0], 200.0f / 255.0f, 1e-2f);

    params.emissiveFactor = 2.5f;
    const QrMaterial normMat2 =
        bakes.Get(instance, "textures/brick", params, rt.scene, pool, ResolveUniformTestTexture);
    const bool okCacheReuse = (normMat2 == normMat1 && bakes.Count() == 1u);

    const EditorDtalMaterialLookup lookup{
        [&](const EditorSurface &, const EditorMaterialParams &) { return normMat1; },
        [&](QrMaterial m) { return bakes.EmissionOf(m); },
    };
    rt.materials.At(size_t(rt.materials.IndexOf("textures/brick"))) = params;
    EditorDtalBuildResult dtal;
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, lookup, dtal);
    return Check(okNormBake && okCacheReuse && dtal.emissiveLights.size() == 1u &&
                     dtal.emissiveLights[0].info.material == QR_NO_MATERIAL,
                 "uniform normal-baked material must cache across emissive_factor and use unmasked DTAL");
}

bool CheckUniformPbrAndRasterBakes(EditorSceneRuntime &rt, EditorMaterialBakes &bakes,
                                   QrInstance instance, const std::vector<QrMaterial> &pool)
{
    EditorMaterialParams pbrParams;
    pbrParams.emissiveEnabled = true;
    g_lastBakedRme.clear();
    const QrMaterial pbrMat = bakes.Get(instance, "textures/pbr_wall", pbrParams, rt.scene, pool,
                                        ResolveUniformTestTexture);
    const bool okPbr =
        pbrMat != QR_NO_MATERIAL && g_lastBakedRme.size() == 64u && g_lastBakedRme[2] == 255u;

    EditorMaterialParams rasterParams;
    rasterParams.emissiveEnabled = true;
    rasterParams.emissiveFactor = 0.5f;
    rasterParams.forceRasterize = true;
    g_lastBakedRme.clear();
    const QrMaterial rasterMat = bakes.Get(instance, "textures/brick", rasterParams, rt.scene, pool,
                                           ResolveUniformTestTexture);
    const bool okRaster = rasterMat != QR_NO_MATERIAL && g_lastBakedRme.size() == 64u &&
                          (g_lastBakedRme[2] == 127u || g_lastBakedRme[2] == 128u);
    return Check(okPbr && okRaster,
                 "uniform PBR and raster bakes must preserve full-texture emissive");
}

bool CheckUniformMaskTransition(EditorSceneRuntime &rt, EditorMaterialBakes &bakes,
                                QrInstance instance, const std::vector<QrMaterial> &pool,
                                EditorMaterialParams &params)
{
    const int32_t brickIdx = rt.materials.IndexOf("textures/brick");
    EditorEmissiveBlock polyBlk;
    polyBlk.polyUv = { 0.0f, 0.0f, 0.5f, 0.0f, 0.5f, 0.5f, 0.0f, 0.5f };
    params.hasColorEmissive = true;
    params.emissiveBlocks.push_back(polyBlk);
    const QrMaterial maskedMat =
        bakes.Get(instance, "textures/brick", params, rt.scene, pool, ResolveUniformTestTexture);
    const EditorMaterialEmission maskedEm = bakes.EmissionOf(maskedMat);
    const EditorDtalMaterialLookup maskedLookup{
        [&](const EditorSurface &, const EditorMaterialParams &) { return maskedMat; },
        [&](QrMaterial m) { return bakes.EmissionOf(m); },
    };
    rt.materials.At(size_t(brickIdx)) = params;
    EditorDtalBuildResult dtal;
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, maskedLookup, dtal);
    if (!Check(maskedMat != QR_NO_MATERIAL && maskedEm.valid && !maskedEm.uniform &&
                   maskedEm.hasGlow && maskedEm.glowUniform && !dtal.emissiveLights.empty() &&
                   dtal.emissiveLights[0].info.material == QR_NO_MATERIAL &&
                   Near(dtal.emissiveLights[0].info.meanEmiss, maskedEm.glowMean, 1e-4f),
               "adding a uniform mask block must switch to masked material and unbind uniform DTAL"))
    {
        return false;
    }

    params.emissiveBlocks.clear();
    params.hasColorEmissive = false;
    params.normalTexture.clear();
    const QrMaterial revertedMat =
        bakes.Get(instance, "textures/brick", params, rt.scene, pool, ResolveUniformTestTexture);
    rt.materials.At(size_t(brickIdx)) = params;
    const EditorDtalMaterialLookup revertedLookup{
        [&](const EditorSurface &, const EditorMaterialParams &) { return revertedMat; },
        [&](QrMaterial m) { return bakes.EmissionOf(m); },
    };
    BuildEditorSceneEmissiveLights(rt.scene, rt.materials, rt.settings, revertedLookup, dtal);
    return Check(revertedMat == QR_NO_MATERIAL && dtal.emissiveLights.size() == 1u &&
                     dtal.emissiveLights[0].info.material == QR_NO_MATERIAL,
                 "removing the last mask block must revert to unbaked uniform DTAL");
}

bool VerifyUniformEmissiveBakedAndTransitionPath()
{
    EditorSceneRuntime rt;
    BuildUniformEmissiveTestRuntime(rt);
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10u, 11u, 12u };
    EditorMaterialBakes bakes;
    EditorMaterialParams params;
    const bool ok =
        CheckUniformNormalCacheAndDtal(rt, bakes, dummyInstance, pool, params) &&
        CheckUniformPbrAndRasterBakes(rt, bakes, dummyInstance, pool) &&
        CheckUniformMaskTransition(rt, bakes, dummyInstance, pool, params);
    bakes.Destroy(dummyInstance);
    return ok;
}

bool CheckUniformEnabledYamlRoundTrip()
{
    EditorMaterialParams uniform;
    uniform.emissiveEnabled = true;
    uniform.luma = true;
    uniform.hasLightColor = false;

    EditorMaterialEntry entry;
    entry.name = "textures/brick";
    entry.params = uniform;
    EditorMaterialsDocument emptyDoc;
    const std::string saved = emptyDoc.WriteMerged({ entry });
    EditorMaterialsDocument reloaded;
    EditorMaterialParams loaded;
    return Check(saved.find("emissive_enabled: true") != std::string::npos &&
                     saved.find("light_color") == std::string::npos &&
                     saved.find("luma:") == std::string::npos &&
                     reloaded.LoadFromText(saved) &&
                     reloaded.ReadMaterial("textures/brick", loaded) &&
                     loaded.emissiveEnabled && loaded.emissiveBlocks.empty() &&
                     !loaded.hasLightColor,
                 "uniform emissive YAML round-trip failed");
}

bool CheckClearedBlocksAndLegacyNoneYaml()
{
    const std::string blockYaml =
        "qray_materials:\n"
        "  - name: textures/brick\n"
        "    luma:\n"
        "      - color: ff0000\n"
        "        threshold: 0.02\n";
    EditorMaterialsDocument blockDoc;
    EditorMaterialParams clearedBlocks;
    if (!Check(blockDoc.LoadFromText(blockYaml) &&
                   blockDoc.ReadMaterial("textures/brick", clearedBlocks),
               "failed to load initial luma block YAML"))
    {
        return false;
    }
    clearedBlocks.emissiveBlocks.clear();
    clearedBlocks.hasColorEmissive = false;
    clearedBlocks.emissiveEnabled = true;
    EditorMaterialEntry entry;
    entry.name = "textures/brick";
    entry.params = clearedBlocks;
    const std::string mergedCleared = blockDoc.WriteMerged({ entry });
    EditorMaterialsDocument clearedDoc;
    EditorMaterialParams reloadedCleared;
    if (!Check(mergedCleared.find("luma:") == std::string::npos &&
                   mergedCleared.find("emissive_enabled: true") != std::string::npos &&
                   clearedDoc.LoadFromText(mergedCleared) &&
                   clearedDoc.ReadMaterial("textures/brick", reloadedCleared) &&
                   reloadedCleared.emissiveEnabled && reloadedCleared.emissiveBlocks.empty(),
               "clearing luma blocks must preserve uniform emissive_enabled in YAML"))
    {
        return false;
    }

    EditorMaterialsDocument legacyNoneDoc;
    EditorMaterialParams legacyDefault;
    legacyDefault.emissiveEnabled = true;
    legacyDefault.emissiveTexture = "textures/brick_glow";
    return Check(legacyNoneDoc.LoadFromText(
                     "qray_materials:\n  - name: textures/brick\n    texture_emissive: NONE\n") &&
                     legacyNoneDoc.ReadMaterial("textures/brick", legacyDefault) &&
                     legacyDefault.emissiveTexture.empty() && !legacyDefault.emissiveEnabled,
                 "legacy texture_emissive: NONE must disable default emissive");
}

bool CheckCustomLightColorYamlRoundTrip()
{
    EditorMaterialParams customTint;
    customTint.luma = true;
    customTint.hasLightColor = true;
    customTint.lightColor[0] = 0.2f;
    customTint.lightColor[1] = 0.4f;
    customTint.lightColor[2] = 0.8f;
    EditorMaterialEntry entry;
    entry.name = "textures/brick";
    entry.params = customTint;
    EditorMaterialsDocument emptyDoc;
    const std::string savedTint = emptyDoc.WriteMerged({ entry });
    EditorMaterialsDocument tintDoc;
    EditorMaterialParams reloadedTint;
    return Check(savedTint.find("light_color:") != std::string::npos &&
                     tintDoc.LoadFromText(savedTint) &&
                     tintDoc.ReadMaterial("textures/brick", reloadedTint) &&
                     reloadedTint.hasLightColor && Near(reloadedTint.lightColor[2], 0.8f, 0.02f),
                 "custom light_color YAML round-trip failed");
}

bool VerifyUniformEmissiveYamlRoundTrip()
{
    return CheckUniformEnabledYamlRoundTrip() && CheckClearedBlocksAndLegacyNoneYaml() &&
           CheckCustomLightColorYamlRoundTrip();
}

bool TestUniformFullTextureEmissivePipeline()
{
    return VerifyUniformEmissiveFastUnbakedPath() &&
           VerifyUniformEmissiveBakedAndTransitionPath() &&
           VerifyUniformEmissiveYamlRoundTrip();
}

bool TestEditorEscapeDismissesActiveWindowWithoutExiting()
{
    EditorEscapeState stacked;
    stacked.hasOpenPopup = true;
    stacked.hasModalPrompt = true;
    stacked.openLevelDialog = true;
    stacked.openModDialog = true;
    stacked.aiTextureDialog = true;
    stacked.decorBrowseDialog = true;
    stacked.textureBrowser = true;
    stacked.sceneLoaded = true;
    stacked.choosingMode = true;
    stacked.activePlacement = true;
    stacked.activeMarquee = true;
    stacked.activeDrag = true;
    stacked.wantsTextInput = true;
    stacked.showPanel = true;

    struct PeelStep
    {
        bool EditorEscapeState::*field;
        EditorEscapeAction expected;
        const char *label;
    };
    static constexpr PeelStep kPeelSteps[] = {
        { &EditorEscapeState::hasOpenPopup, EditorEscapeAction::CloseTopPopup, "popup over all" },
        { &EditorEscapeState::hasModalPrompt, EditorEscapeAction::DismissModalPrompt,
          "modal prompt over dialogs" },
        { &EditorEscapeState::openLevelDialog, EditorEscapeAction::CloseOpenLevelDialog,
          "open level over open mod/chooser" },
        { &EditorEscapeState::openModDialog, EditorEscapeAction::CloseOpenModDialog,
          "open mod over ai/chooser" },
        { &EditorEscapeState::aiTextureDialog, EditorEscapeAction::CloseAiTextureDialog,
          "ai dialog over decor/chooser" },
        { &EditorEscapeState::decorBrowseDialog, EditorEscapeAction::CloseDecorBrowseDialog,
          "decor browse over tex browser" },
        { &EditorEscapeState::textureBrowser, EditorEscapeAction::CloseTextureBrowser,
          "texture browser over chooser" },
        { &EditorEscapeState::choosingMode, EditorEscapeAction::DismissModeChooser,
          "mode chooser dismissed instead of exiting" },
        { &EditorEscapeState::activePlacement, EditorEscapeAction::CancelPlacement,
          "placement cancelled before marquee/drag" },
        { &EditorEscapeState::activeMarquee, EditorEscapeAction::CancelMarquee,
          "marquee cancelled before drag/panel" },
        { &EditorEscapeState::activeDrag, EditorEscapeAction::CancelActiveDrag,
          "drag cancelled before text input/panel" },
        { &EditorEscapeState::wantsTextInput, EditorEscapeAction::CancelActiveTextInput,
          "text input cancelled before hiding panel" },
        { &EditorEscapeState::showPanel, EditorEscapeAction::HideInspectorPanel,
          "inspector panel hidden cleanly" },
    };

    for (const PeelStep &step : kPeelSteps)
    {
        if (!Check(ResolveEditorEscapeAction(stacked) == step.expected, step.label))
        {
            return false;
        }
        stacked.*(step.field) = false;
    }

    if (!Check(ResolveEditorEscapeAction(stacked) == EditorEscapeAction::None,
               "fly mode with no active windows returns None"))
    {
        return false;
    }

    EditorEscapeState emptyScene;
    emptyScene.sceneLoaded = false;
    emptyScene.emptySceneChooserVisible = true;
    if (!Check(ResolveEditorEscapeAction(emptyScene) ==
                   EditorEscapeAction::DismissEmptySceneChooser,
               "empty scene chooser hides on Escape instead of exiting"))
    {
        return false;
    }
    emptyScene.emptySceneChooserVisible = false;
    return Check(ResolveEditorEscapeAction(emptyScene) == EditorEscapeAction::None,
                 "hidden empty scene chooser returns None on further Escape");
}

bool VerifyUnifiedLightPowerConversionAndYaml()
{
    EditorLight mapLight;
    SetEditorLightPower(mapLight, 3.0f);
    if (!Check(Near(mapLight.intensity, 300.0f, 1e-4f) &&
                   Near(EditorLightPower(mapLight), 3.0f, 1e-5f) &&
                   Near(EditorLightIntensityToPower(EditorLightPowerToIntensity(12.5f)), 12.5f,
                        1e-5f),
               "EditorLightPower conversion round-trip mismatch"))
    {
        return false;
    }

    EditorLevelLight stdEntry;
    stdEntry.className = "light";
    stdEntry.intensity = 3.0f;
    EditorLevelLight customEntry;
    customEntry.className = "custom";
    customEntry.intensity = 3.0f;

    const std::string yaml = RenderEditorLevelSection(
        "e1m1", EditorLevelSky{}, EditorLevelFog{}, { stdEntry, customEntry });
    EditorLevelDocument doc;
    if (!Check(doc.LoadFromText(yaml), "failed to parse rendered level lights YAML"))
    {
        return false;
    }

    EditorSceneRuntime rt;
    const EditorLevelApplyResult applied = rt.ApplyLevelDocument(doc, "e1m1");
    return Check(applied.hasLights && rt.scene.lights.size() == 1u && rt.customLights.size() == 1u,
                 "expected 1 standard and 1 custom light after YAML reload") &&
           Check(Near(EditorLightPower(rt.scene.lights[0]), 3.0f, 1e-4f) &&
                     Near(EditorLightPower(rt.customLights[0]), 3.0f, 1e-4f),
                 "map and custom light power must match YAML intensity 1:1");
}

bool CheckUploadedLightColorNear(const QrFloat3D &c, float r, float g, float b, const char *msg)
{
    return Check(Near(c.data[0], r, 1e-3f) && Near(c.data[1], g, 1e-3f) &&
                     Near(c.data[2], b, 1e-3f),
                 msg);
}

bool CheckUnifiedUploadedTriple(EditorSceneRuntime &rt, QrInstance instance,
                                const float expected[3], const char *stage)
{
    g_uploadedSphericalLights.clear();
    g_uploadedSpotLights.clear();
    const std::string prefix = std::string(stage) + ": ";
    if (!Check(rt.UploadLights(instance, 0.0, false) == QR_SUCCESS,
               (prefix + "UploadLights failed").c_str()) ||
        !Check(g_uploadedSphericalLights.size() == 2u && g_uploadedSpotLights.size() == 1u,
               (prefix + "expected 2 spherical and 1 spot uploaded lights").c_str()))
    {
        return false;
    }
    const bool mapOk = CheckUploadedLightColorNear(
        g_uploadedSphericalLights[0].color, expected[0], expected[1], expected[2],
        (prefix + "map light mismatch").c_str());
    const bool emitterOk = CheckUploadedLightColorNear(
        g_uploadedSphericalLights[1].color, expected[0], expected[1], expected[2],
        (prefix + "emitter light mismatch").c_str());
    const bool customOk = CheckUploadedLightColorNear(
        g_uploadedSpotLights[0].color, expected[0], expected[1], expected[2],
        (prefix + "custom light mismatch").c_str());
    return mapOk && emitterOk && customOk;
}

bool VerifyUnifiedRuntimeUploadAndGlobalScaling()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorSceneRuntime rt;
    const float tint[3] = { 1.0f, 0.5f, 0.25f };

    EditorLight mapLight;
    mapLight.className = "light";
    mapLight.enabled = true;
    SetEditorLightTint(mapLight, tint);
    SetEditorLightPower(mapLight, 3.0f);

    EditorGeneratedLightBase genBase;
    genBase.name = "progs/flame.mdl:frame0";
    genBase.uniqueID = 999u;
    genBase.baseGain = 1.0f;
    std::copy_n(tint, 3, genBase.baseColor);
    EditorEmitterLightOverride genOv;
    genOv.hasIntensity = true;
    genOv.intensity = 3.0f;
    const EditorLight emitterLight =
        ResolveEditorSingleGeneratedLight(genBase, &genOv, rt.settings, rt.scene);
    rt.scene.lights = { mapLight, emitterLight };

    EditorLight customLight;
    customLight.className = "custom";
    customLight.enabled = true;
    customLight.spot = true;
    customLight.direction[2] = -1.0f;
    SetEditorLightTint(customLight, tint);
    SetEditorLightPower(customLight, 3.0f);
    rt.customLights = { customLight };

    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    ResetRuntimeUploadLog(true);
    const float defaultColor[3] = { 30.0f, 15.0f, 7.5f };
    if (!CheckUnifiedUploadedTriple(rt, dummyInstance, defaultColor, "default"))
    {
        return false;
    }

    rt.settings.globalLightMult = 20.0f;
    rt.settings.brightness = 1.5f;
    const float scaledColor[3] = { 90.0f, 45.0f, 22.5f };
    if (!CheckUnifiedUploadedTriple(rt, dummyInstance, scaledColor, "scaled"))
    {
        return false;
    }
    const bool authoredPreserved =
        Near(EditorLightPower(rt.scene.lights[0]), 3.0f, 1e-4f) &&
        Near(EditorLightPower(rt.scene.lights[1]), 3.0f, 1e-4f) &&
        Near(EditorLightPower(rt.customLights[0]), 3.0f, 1e-4f);
    if (!Check(authoredPreserved, "global scaling must not mutate authored EditorLight::intensity"))
    {
        return false;
    }

    rt.settings.brightness = 0.0f;
    const float zeroColor[3] = { 0.0f, 0.0f, 0.0f };
    if (!CheckUnifiedUploadedTriple(rt, dummyInstance, zeroColor, "zero"))
    {
        return false;
    }

    rt.settings.brightness = 1.0f;
    rt.settings.globalLightMult = 10.0f;
    return CheckUnifiedUploadedTriple(rt, dummyInstance, defaultColor, "restored");
}

bool VerifyEmitterColorPreservesGainAndReverseFormula()
{
    EditorScene scene;
    EditorGeneratedLightBase base;
    base.uniqueID = 42u;
    base.name = "progs/flame.mdl:frame0";
    base.baseGain = 0.2f;

    EditorEmitterLightOverride ov;
    ov.hasColor = true;
    ov.color[0] = 1.0f;
    ov.color[1] = 0.8f;
    ov.color[2] = 0.6f;
    ov.hasIntensity = true;
    ov.intensity = 2.0f;

    EditorRenderSettings settings;
    settings.globalLightMult = 25.0f;
    settings.brightness = 2.0f;

    const EditorLight resolved = ResolveEditorSingleGeneratedLight(base, &ov, settings, scene);
    if (!Check(Near(EditorLightPower(resolved), 0.4f, 1e-4f),
               "emitter color override must preserve material baseGain and omit global multipliers"))
    {
        return false;
    }

    base.baseGain = 0.25f;
    settings.brightness = 0.0f;
    const float targetPower = 5.0f;
    ov.intensity = targetPower / base.baseGain;
    const EditorLight batchResolved =
        ResolveEditorSingleGeneratedLight(base, &ov, settings, scene);
    return Check(Near(EditorLightPower(batchResolved), targetPower, 1e-4f),
                 "multi-select inverse emitter formula must round-trip regardless of brightness");
}

bool VerifyDtalAreaLightGlobalScaling()
{
    const float normal[3] = { 0.0f, 0.0f, 1.0f };
    const std::array<QrFloat2D, 4> uvs = {
        QrFloat2D{ { 0.0f, 0.0f } }, QrFloat2D{ { 1.0f, 0.0f } },
        QrFloat2D{ { 1.0f, 1.0f } }, QrFloat2D{ { 0.0f, 1.0f } },
    };
    const EditorSurfaceFace face = MakeRectDtalFace(
        { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 40.0f, 0.0f, 0.0f } },
          QrFloat3D{ { 40.0f, 40.0f, 0.0f } }, QrFloat3D{ { 0.0f, 40.0f, 0.0f } } },
        uvs, normal);

    EditorScene scene;
    EditorMaterialTable mats;
    EditorMaterialParams *params = nullptr;
    BuildCompoundDtalScene({ face }, scene, mats, &params);
    params->lightBrightness = 2.0f;

    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    settings.modelLights = true;
    const EditorDtalMaterialLookup lookup;

    EditorDtalBuildResult defOut;
    BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, defOut);

    std::vector<QrVertex> dynVerts(4);
    for (size_t i = 0; i < 4; ++i)
    {
        std::copy_n(face.positions[i].data, 3, dynVerts[i].position);
        std::copy_n(normal, 3, dynVerts[i].normal);
        std::copy_n(uvs[i].data, 2, dynVerts[i].texCoord);
    }
    const std::vector<uint32_t> dynIndices = { 0u, 1u, 2u };
    const EditorDynamicMeshDtalRequest dynReq{
        &settings, params, QR_NO_MATERIAL, EditorMaterialEmission{},
        &dynVerts, &dynIndices, 0u, nullptr, nullptr,
    };
    std::vector<EditorEmissiveLight> dynDef;
    BuildEditorDynamicMeshAreaLights(dynReq, dynDef);

    settings.globalLightMult = 20.0f;
    settings.brightness = 1.5f;
    EditorDtalBuildResult scaledOut;
    BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, scaledOut);
    std::vector<EditorEmissiveLight> dynScaled;
    BuildEditorDynamicMeshAreaLights(dynReq, dynScaled);

    return Check(defOut.emissiveLights.size() == 1u && scaledOut.emissiveLights.size() == 1u,
                 "expected 1 static DTAL light in global scaling test") &&
           Check(Near(scaledOut.emissiveLights[0].info.color.data[0],
                      defOut.emissiveLights[0].info.color.data[0] * 3.0f, 1e-2f),
                 "static DTAL color must scale linearly with ComputeEditorGlobalLightScale") &&
           Check(dynDef.size() == 1u && dynScaled.size() == 1u,
                 "expected 1 dynamic DTAL light in global scaling test") &&
           Check(Near(dynScaled[0].info.color.data[0],
                      dynDef[0].info.color.data[0] * 3.0f, 1e-2f),
                 "dynamic DTAL color must scale linearly with ComputeEditorGlobalLightScale");
}

bool VerifyUnifiedLightPowerFieldCatalogAndWidget()
{
    const FieldLocaleResetGuard localeGuard("en");
    static constexpr const char *kPowerIds[] = {
        "material.light_brightness",
        "light.power",
        "light.intensity",
        "emitter_light.light_intensity",
    };
    for (const char *id : kPowerIds)
    {
        if (!Check(std::string_view(EditorFieldDisplayName(id)) == "Light Power",
                   (std::string("expected unified Light Power name for ") + id).c_str()))
        {
            return false;
        }
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    static constexpr float kCases[][2] = {
        { 1920.0f, 1080.0f },
        { 3840.0f, 2160.0f },
    };
    for (const auto &dims : kCases)
    {
        io.DisplaySize = ImVec2(dims[0], dims[1]);
        EditorGuiApplyStyle(dims[0], dims[1]);
        ImGui::NewFrame();
        EditorGuiBeginPanel("LIGHT EDITOR TEST", dims[0], dims[1]);
        EditorGuiBeginScroll("##PowerWidgetScroll");
        float p1 = -2.0f;
        float p2 = 3.0f;
        bool rst = false;
        EditorGuiLightPowerSlider("light.power", &p1, { true, true, nullptr, nullptr, &rst });
        EditorGuiLightPowerSlider("material.light_brightness", &p2,
                                  { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                    true });
        EditorGuiEndScroll();
        EditorGuiEndPanel();
        ImGui::Render();
    }
    return true;
}

bool TestUnifiedLightPowerAndGlobalScaling()
{
    return VerifyUnifiedLightPowerConversionAndYaml() &&
           VerifyUnifiedRuntimeUploadAndGlobalScaling() &&
           VerifyEmitterColorPreservesGainAndReverseFormula() &&
           VerifyDtalAreaLightGlobalScaling() &&
           VerifyUnifiedLightPowerFieldCatalogAndWidget();
}

bool CheckParsedEmitterShafts(const EditorEmitterLightOverride &ov)
{
    return ov.hasLightShafts && ov.lightShafts && ov.hasLightShaftsPower &&
           Near(ov.lightShaftsPower, 3.5f) && ov.hasLightShaftsDistance &&
           Near(ov.lightShaftsDistance, 12.5f) && ov.hasLightShaftsFalloff &&
           Near(ov.lightShaftsFalloff, 1.75f);
}

bool CheckParsedEmitterHeatHaze(const EditorEmitterLightOverride &ov)
{
    return ov.hasHeatHaze && ov.heatHaze && ov.hasHeatHazeStrength &&
           Near(ov.heatHazeStrength, 2.25f) && ov.hasHeatHazeRadius &&
           Near(ov.heatHazeRadius, 1.4f) && ov.hasHeatHazeHeight && Near(ov.heatHazeHeight, 2.8f);
}

bool VerifyEmitterOverrideEffectsYamlRoundTrip()
{
    EditorEmitterLightOverride ovOn;
    ovOn.name = "progs/flame.mdl:frame0";
    ovOn.hasLightShafts = true;
    ovOn.lightShafts = true;
    ovOn.hasLightShaftsPower = true;
    ovOn.lightShaftsPower = 3.5f;
    ovOn.hasLightShaftsDistance = true;
    ovOn.lightShaftsDistance = 12.5f;
    ovOn.hasLightShaftsFalloff = true;
    ovOn.lightShaftsFalloff = 1.75f;
    ovOn.hasHeatHaze = true;
    ovOn.heatHaze = true;
    ovOn.hasHeatHazeStrength = true;
    ovOn.heatHazeStrength = 2.25f;
    ovOn.hasHeatHazeRadius = true;
    ovOn.heatHazeRadius = 1.4f;
    ovOn.hasHeatHazeHeight = true;
    ovOn.heatHazeHeight = 2.8f;

    EditorEmitterLightOverride ovOff;
    ovOff.name = "progs/torch.mdl:frame0";
    ovOff.hasLightShafts = true;
    ovOff.lightShafts = false;
    ovOff.hasHeatHaze = true;
    ovOff.heatHaze = false;
    ovOff.hasHeatHazeStrength = true;
    ovOff.heatHazeStrength = 1.0f;
    ovOff.hasHeatHazeRadius = true;
    ovOff.heatHazeRadius = 0.75f;
    ovOff.hasHeatHazeHeight = true;
    ovOff.heatHazeHeight = 1.5f;

    const std::string yaml = RenderEmitterLightsBlock({ ovOn, ovOff });
    const size_t offPos = yaml.find("progs/torch.mdl:frame0");
    if (!Check(yaml.find("light_shafts: true") != std::string::npos &&
                   yaml.find("heat_haze: true") != std::string::npos &&
                   offPos != std::string::npos &&
                   yaml.find("light_shafts: false", offPos) != std::string::npos &&
                   yaml.find("heat_haze", offPos) == std::string::npos,
               "emitter override effects YAML serialization mismatch"))
    {
        return false;
    }

    EditorLevelDocument doc;
    doc.LoadFromText(yaml);
    const std::vector<EditorEmitterLightOverride> parsed = doc.ReadEmitterLights();
    if (!Check(parsed.size() == 2u, "expected 2 parsed emitter overrides"))
    {
        return false;
    }

    const bool onOk =
        CheckParsedEmitterShafts(parsed[0]) && CheckParsedEmitterHeatHaze(parsed[0]);
    const bool offOk =
        parsed[1].hasLightShafts && !parsed[1].lightShafts && !parsed[1].hasHeatHaze;
    return Check(onOk && offOk, "emitter override effects YAML round-trip mismatch");
}

bool VerifySphericalLevelLightShaftsYamlRoundTrip()
{
    EditorLevelLight sphereWithShafts;
    sphereWithShafts.className = "light";
    sphereWithShafts.spot = false;
    sphereWithShafts.lightShafts = true;
    sphereWithShafts.lightShaftsPower = 2.5f;
    sphereWithShafts.lightShaftsDistance = 9.0f;
    sphereWithShafts.lightShaftsFalloff = 1.5f;

    EditorLevelLight plainSphere;
    plainSphere.className = "custom";
    plainSphere.origin[0] = 64.0f;
    plainSphere.spot = false;
    plainSphere.lightShafts = false;

    const std::string text = RenderEditorLevelSection(
        "e1m1", EditorLevelSky{}, EditorLevelFog{}, { sphereWithShafts, plainSphere });
    const size_t secondPos = text.find("class: custom");
    if (!Check(text.find("light_shafts: true") != std::string::npos &&
                   secondPos != std::string::npos &&
                   text.find("light_shafts", secondPos) == std::string::npos,
               "spherical level light shafts serialization mismatch"))
    {
        return false;
    }

    EditorLevelDocument doc;
    doc.LoadFromText(text);
    const EditorLevelDocument::ReadResult read = doc.ReadLevel("e1m1");
    if (!Check(read.hasLights && read.lights.size() == 2u, "expected 2 level lights"))
    {
        return false;
    }
    const EditorLevelLight &a = read.lights[0];
    const EditorLevelLight &b = read.lights[1];
    return Check(!a.spot && a.lightShafts && Near(a.lightShaftsPower, 2.5f) &&
                     Near(a.lightShaftsDistance, 9.0f) && Near(a.lightShaftsFalloff, 1.5f) &&
                     !b.spot && !b.lightShafts,
                 "spherical level light shafts YAML round-trip mismatch");
}

bool AllSphericalLightsHaveShafts(size_t expectedCount)
{
    if (g_uploadedSphericalLights.size() != expectedCount)
    {
        return false;
    }
    for (const QrSphericalLightUploadInfo &info : g_uploadedSphericalLights)
    {
        if (info.lightShafts != 1)
        {
            return false;
        }
    }
    return true;
}

bool AllDistortionsAreHeatHaze(size_t expectedCount)
{
    if (g_uploadedDistortions.size() != expectedCount)
    {
        return false;
    }
    for (const QrDistortionPrimitive &prim : g_uploadedDistortions)
    {
        if (prim.type != QR_DISTORTION_TYPE_HEAT_HAZE)
        {
            return false;
        }
    }
    return true;
}

bool VerifyDlightRuntimeEffectsParity()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorSceneRuntime rt;
    EditorLight mapLight;
    mapLight.className = "light";
    mapLight.enabled = true;
    mapLight.spot = false;
    mapLight.lightShafts = true;
    mapLight.lightShaftsPower = 2.5f;
    mapLight.heatHaze = true;
    mapLight.heatHazeStrength = 2.0f;
    mapLight.heatHazeRadius = 0.8f;
    mapLight.heatHazeHeight = 1.8f;

    EditorGeneratedLightBase genBase;
    genBase.name = "progs/flame.mdl:frame0";
    genBase.uniqueID = 777u;
    genBase.spot = false;
    genBase.lightShafts = true;
    genBase.lightShaftsPower = 4.0f;
    EditorEmitterLightOverride genOv;
    genOv.hasHeatHaze = true;
    genOv.heatHaze = true;
    genOv.hasHeatHazeStrength = true;
    genOv.heatHazeStrength = 3.0f;
    genOv.hasHeatHazeRadius = true;
    genOv.heatHazeRadius = 0.9f;
    genOv.hasHeatHazeHeight = true;
    genOv.heatHazeHeight = 2.0f;
    const EditorLight emitterLight =
        ResolveEditorSingleGeneratedLight(genBase, &genOv, rt.settings, rt.scene);

    EditorEmitterLightOverride ovDisableShafts;
    ovDisableShafts.hasLightShafts = true;
    ovDisableShafts.lightShafts = false;
    const EditorLight disabledShaftEmitter =
        ResolveEditorSingleGeneratedLight(genBase, &ovDisableShafts, rt.settings, rt.scene);
    if (!Check(!disabledShaftEmitter.lightShafts,
               "explicit light_shafts: false override must clear material-inherited shafts"))
    {
        return false;
    }

    EditorLight customLight;
    customLight.className = "custom";
    customLight.enabled = true;
    customLight.spot = false;
    customLight.position[0] = 100.0f;
    customLight.lightShafts = true;
    customLight.lightShaftsPower = 3.0f;
    customLight.heatHaze = true;
    customLight.heatHazeStrength = 1.5f;
    customLight.forceRasterize = true;

    EditorAliasInstance aliasInst;
    aliasInst.aliasInstanceId = 55u;
    aliasInst.origin[0] = 100.0f;
    rt.scene.aliasInstances = { aliasInst };
    rt.scene.lights = { mapLight, emitterLight };
    rt.customLights = { customLight };

    EditorSurface hazeSurf;
    hazeSurf.textureName = "textures/lava1";
    hazeSurf.kind = EditorSurfaceKind::Opaque;
    EditorSurfaceFace hazeFace;
    hazeFace.positions = { QrFloat3D{ { 0.0f, 0.0f, 0.0f } }, QrFloat3D{ { 40.0f, 0.0f, 0.0f } },
                           QrFloat3D{ { 40.0f, 40.0f, 0.0f } } };
    hazeSurf.faces = { hazeFace };
    rt.scene.surfaces = { hazeSurf };
    const size_t matIdx = rt.materials.Ensure("textures/lava1");
    rt.materials.At(matIdx).heatHaze = true;
    rt.materials.At(matIdx).heatHazeStrength = 1.5f;

    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    ResetRuntimeUploadLog(true);
    if (!Check(rt.UploadLights(dummyInstance, 0.0, false) == QR_SUCCESS &&
                   AllSphericalLightsHaveShafts(3u),
               "all three DLIGHT kinds must upload spherical lightShafts identically"))
    {
        return false;
    }
    if (!Check(rt.UploadDistortions(dummyInstance) == QR_SUCCESS && AllDistortionsAreHeatHaze(4u),
               "expected 3 DLIGHT + 1 surface Heat Haze primitives (no surface double-emit)"))
    {
        return false;
    }

    return Check(rt.HasForceRasterizedSetChanged(),
                 "custom light force_rasterize must participate in HasForceRasterizedSetChanged");
}

bool VerifyMultiEmitterEffectAggregation()
{
    EditorEmitterLightOverride a;
    a.name = "flame_a";
    a.hasOffset = false;
    a.lightShafts = false;
    a.lightShaftsPower = 1.0f;
    a.heatHaze = false;
    a.heatHazeStrength = 1.0f;

    EditorEmitterLightOverride b = a;
    b.name = "flame_b";
    b.hasOffset = true;
    b.lightShafts = true;
    b.lightShaftsPower = 3.0f;
    b.lightShaftsDistance = 8.0f;
    b.lightShaftsFalloff = 2.0f;
    b.heatHaze = true;
    b.heatHazeStrength = 2.5f;
    b.heatHazeRadius = 1.2f;
    b.heatHazeHeight = 2.6f;

    const MultiEmitterAggregate agg = AggregateMultiEmitterOverrides({ a, b });
    const bool offsetAndShaftsOk =
        agg.anyHasOffset && agg.mixedHasOffset && agg.anyLightShafts && agg.mixedLightShafts &&
        agg.mixedLightShaftsPower && agg.mixedLightShaftsDistance && agg.mixedLightShaftsFalloff;
    const bool heatHazeOk = agg.anyHeatHaze && agg.mixedHeatHaze && agg.mixedHeatHazeStrength &&
                            agg.mixedHeatHazeRadius && agg.mixedHeatHazeHeight;
    return Check(offsetAndShaftsOk && heatHazeOk,
                 "MultiEmitterAggregate failed to track hasOffset/lightShafts/heatHaze diffs");
}

bool TestUnifiedDlightParity()
{
    return VerifyEmitterOverrideEffectsYamlRoundTrip() &&
           VerifySphericalLevelLightShaftsYamlRoundTrip() &&
           VerifyDlightRuntimeEffectsParity() &&
           VerifyMultiEmitterEffectAggregation();
}

bool VerifyMenuBarFpsInitialAndInvalid()
{
    EditorFpsCounter counter;
    if (!Check(!counter.hasSample && counter.FormatMenuBarText() == "FPS: -- (--.- ms)",
               "initial FPS counter format mismatch"))
    {
        return false;
    }

    const double invalidSamples[] = {
        0.0,
        -0.01,
        std::numeric_limits<double>::quiet_NaN(),
        std::numeric_limits<double>::infinity(),
        2.0,
    };
    for (double dt : invalidSamples)
    {
        counter.Sample(dt);
    }
    return Check(!counter.hasSample && counter.FormatMenuBarText() == "FPS: -- (--.- ms)",
                 "invalid or stall delta should not populate initial FPS sample");
}

bool VerifyMenuBarFpsConvergence(EditorFpsCounter &counter)
{
    counter.Sample(1.0 / 60.0);
    const bool firstOk =
        counter.hasSample && Near(counter.fps, 60.0f, 0.25f) &&
        Near(counter.frameTimeMs, 16.67f, 0.1f) &&
        counter.FormatMenuBarText() == "FPS: 60 (16.7 ms)";
    if (!Check(firstOk, "first valid FPS sample did not populate immediate 60 FPS readout"))
    {
        return false;
    }

    for (int i = 0; i < 64; ++i)
    {
        counter.Sample(1.0 / 120.0);
    }
    const bool windowOk =
        Near(counter.fps, 120.0f, 1.5f) && Near(counter.frameTimeMs, 8.33f, 0.15f) &&
        counter.FormatMenuBarText() == "FPS: 120 (8.3 ms)";
    return Check(windowOk, "rolling 0.25 s window did not converge to 120 FPS");
}

bool VerifyMenuBarFpsSlowAndReset(EditorFpsCounter &counter)
{
    counter.Sample(0.5);
    counter.Sample(0.5);
    const bool slowOk =
        Near(counter.fps, 2.0f, 0.05f) && Near(counter.frameTimeMs, 500.0f, 1.0f) &&
        counter.FormatMenuBarText() == "FPS: 2 (500.0 ms)";
    if (!Check(slowOk, "slow 2 FPS frames were clamped or misreported"))
    {
        return false;
    }

    counter.Sample(2.5);
    if (!Check(Near(counter.fps, 2.0f, 0.05f), "2.5 s hitch altered previous rolling FPS"))
    {
        return false;
    }

    counter.Reset();
    return Check(!counter.hasSample && counter.FormatMenuBarText() == "FPS: -- (--.- ms)",
                 "FPS counter Reset() did not clear state");
}

bool VerifyMenuBarFpsCounterBehavior()
{
    EditorFpsCounter counter;
    return VerifyMenuBarFpsInitialAndInvalid() &&
           VerifyMenuBarFpsConvergence(counter) &&
           VerifyMenuBarFpsSlowAndReset(counter);
}

bool CheckMenuBarLayoutInvariants(const EditorMenuBarStatusLayout &layout, float displayW,
                                  bool requireStatus, EditorMenuBarStatusLayout &baseLayout,
                                  bool &hasBase)
{
    const bool fitsWidth = layout.fpsX >= 0.0f && layout.fpsX + layout.fpsWidth <= displayW + 0.5f;
    const bool statusOk = (!requireStatus || layout.drewStatus) &&
                          (!layout.drewStatus || layout.statusX + layout.statusWidth <= layout.fpsX + 0.5f);
    if (!Check(fitsWidth && statusOk, "menu bar FPS or status rect overflowed or collided"))
    {
        return false;
    }
    if (!hasBase)
    {
        baseLayout = layout;
        hasBase = true;
        return true;
    }
    const bool sameStatusPos = !layout.drewStatus || Near(layout.statusX, baseLayout.statusX, 0.01f);
    return Check(Near(layout.fpsX, baseLayout.fpsX, 0.01f) &&
                     layout.drewStatus == baseLayout.drewStatus && sameStatusPos,
                 "menu bar FPS or status shifted horizontally when FPS digits changed");
}

bool VerifyMenuBarLayoutSample(const char *statusText, bool requireStatus, float displayW,
                               float fpsVal, EditorMenuBarStatusLayout &baseLayout, bool &hasBase)
{
    static constexpr const char *kMenus[] = { "File", "Edit", "Mode", "View" };
    EditorFpsCounter counter;
    counter.fps = fpsVal;
    counter.frameTimeMs = 1000.0f / fpsVal;
    counter.hasSample = true;

    ImGui::NewFrame();
    EditorMenuBarStatusLayout layout;
    bool barOpen = false;
    if (ImGui::BeginMainMenuBar())
    {
        barOpen = true;
        for (const char *menuLabel : kMenus)
        {
            if (ImGui::BeginMenu(menuLabel))
            {
                ImGui::EndMenu();
            }
        }
        layout = EditorGuiDrawMenuBarStatus(statusText, false, counter);
        ImGui::EndMainMenuBar();
    }
    ImGui::Render();

    return Check(barOpen, "failed to open main menu bar in test") &&
           CheckMenuBarLayoutInvariants(layout, displayW, requireStatus, baseLayout, hasBase);
}

bool VerifyFixedMenuBarLayoutAtWidth(float displayW, float displayH, const char *statusText,
                                      bool requireStatus)
{
    static constexpr float kFpsSamples[] = { 9.0f, 60.0f, 144.0f, 999.0f };

    ImGuiIO &io = ImGui::GetIO();
    io.DisplaySize = ImVec2(displayW, displayH);
    EditorGuiApplyStyle(displayW, displayH);

    EditorMenuBarStatusLayout baseLayout;
    bool hasBase = false;
    for (float fpsVal : kFpsSamples)
    {
        if (!VerifyMenuBarLayoutSample(statusText, requireStatus, displayW, fpsVal, baseLayout, hasBase))
        {
            return false;
        }
    }
    return true;
}

bool TestEditorMenuBarFpsCounterAndFixedLayout()
{
    if (!VerifyMenuBarFpsCounterBehavior())
    {
        return false;
    }

    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    static constexpr float kResolutions[][2] = {
        { 1280.0f, 720.0f },
        { 2560.0f, 1440.0f },
        { 3840.0f, 2160.0f },
    };
    for (const auto &res : kResolutions)
    {
        if (!VerifyFixedMenuBarLayoutAtWidth(res[0], res[1], "Mod: id1  |  Level: e1m1 [SP]", true))
        {
            return false;
        }
    }

    return VerifyFixedMenuBarLayoutAtWidth(
        520.0f, 480.0f, "Mod: very_long_mod_directory_name  |  Level: maps/e1m1_custom_name [SP]  [Unsaved]",
        false);
}

bool VerifyLiquidsCameraMediaDetection(EditorFrameParams &fp)
{
    EditorSceneRuntime rt;
    EditorResolvedMediumVolume waterVol;
    waterVol.kind = EditorParticleMediumType::Water;
    waterVol.boundsMinUnits[0] = -10.0f; waterVol.boundsMinUnits[1] = -10.0f; waterVol.boundsMinUnits[2] = -50.0f;
    waterVol.boundsMaxUnits[0] = 10.0f;  waterVol.boundsMaxUnits[1] = 10.0f;  waterVol.boundsMaxUnits[2] = -5.0f;

    EditorResolvedMediumVolume acidVol;
    acidVol.kind = EditorParticleMediumType::Slime;
    acidVol.boundsMinUnits[0] = 20.0f; acidVol.boundsMinUnits[1] = -10.0f; acidVol.boundsMinUnits[2] = -50.0f;
    acidVol.boundsMaxUnits[0] = 40.0f; acidVol.boundsMaxUnits[1] = 10.0f;  acidVol.boundsMaxUnits[2] = -5.0f;

    EditorResolvedMediumVolume lavaVol;
    lavaVol.kind = EditorParticleMediumType::Lava;
    lavaVol.boundsMinUnits[0] = 60.0f; lavaVol.boundsMinUnits[1] = -10.0f; lavaVol.boundsMinUnits[2] = -50.0f;
    lavaVol.boundsMaxUnits[0] = 80.0f; lavaVol.boundsMaxUnits[1] = 10.0f;  lavaVol.boundsMaxUnits[2] = -5.0f;

    rt.resolvedMediumVolumes = { waterVol, acidVol, lavaVol };

    const float inWater[3] = { 0.0f, 0.0f, -20.0f };
    const float inAcid[3] = { 30.0f, 0.0f, -20.0f };
    const float aboveWater[3] = { 0.0f, 0.0f, 10.0f };
    const float inLava[3] = { 70.0f, 0.0f, -20.0f };

    QrDrawFrameInfo draw = {};
    rt.PopulateDrawFrame(nullptr, inWater, 1280u, 720u, fp, draw);
    const QrMediaType mWater = fp.reflectRefract.typeOfMediaAroundCamera;
    rt.PopulateDrawFrame(nullptr, inAcid, 1280u, 720u, fp, draw);
    const QrMediaType mAcid = fp.reflectRefract.typeOfMediaAroundCamera;
    rt.PopulateDrawFrame(nullptr, aboveWater, 1280u, 720u, fp, draw);
    const QrMediaType mAir = fp.reflectRefract.typeOfMediaAroundCamera;
    rt.PopulateDrawFrame(nullptr, inLava, 1280u, 720u, fp, draw);
    const QrMediaType mLava = fp.reflectRefract.typeOfMediaAroundCamera;

    return Check(mWater == QR_MEDIA_TYPE_WATER && mAcid == QR_MEDIA_TYPE_ACID &&
                     mAir == QR_MEDIA_TYPE_VACUUM && mLava == QR_MEDIA_TYPE_VACUUM,
                 "PopulateDrawFrame viewer media detection mismatch");
}

bool TestLiquidsSettingsAndCameraMedia()
{
    EditorRenderSettings s;
    EditorSunState sun;
    const char *cfgText =
        "rt_water_color \"64 128 192\"\n"
        "rt_water_acidcolor \"32 192 48\"\n"
        "rt_underwater \"1\"\n"
        "rt_underwater_murk \"1.4\"\n"
        "rt_underwater_murk_density \"1.8\"\n"
        "rt_underwater_murk_softness \"0.35\"\n"
        "rt_underwater_particles_density \"1.5\"\n"
        "rt_caustics_intensity \"2.1\"\n";
    ApplyEditorConfigText(cfgText, s, sun);

    EditorFrameParams fp;
    const float sunDir[3] = { 0.0f, 0.0f, 1.0f };
    const float moonDir[3] = { 0.0f, 0.0f, -1.0f };
    const float viewer[3] = { 0.0f, 0.0f, 0.0f };
    BuildEditorFrameParams(s, sunDir, moonDir, 0.0f, 1.0f, viewer, nullptr, fp);

    if (!Check(fp.underwater.murkSoftnessConfigured == QR_TRUE &&
                   Near(fp.underwater.murkSoftness, 0.35f, 1e-4f) &&
                   Near(fp.underwater.murkIntensity, 1.4f, 1e-4f) &&
                   Near(fp.underwater.murkDensity, 1.8f, 1e-4f) &&
                   Near(fp.underwater.particleDensity, 1.5f, 1e-4f) &&
                   Near(fp.reflectRefract.causticsIntensity, 2.1f, 1e-4f) &&
                   Near(s.waterColor[0], 64.0f / 255.0f, 1e-4f) &&
                   Near(s.acidColor[1], 192.0f / 255.0f, 1e-4f),
               "liquid config parsing or frame params mismatch"))
    {
        return false;
    }

    const EditorRenderSettings baseline;
    s.fogDensity = 0.25f;
    s.bloomIntensity = 0.9f;
    ResetEditorLiquidsSettings(s, baseline);
    if (!Check(Near(s.underwaterMurkSoftness, baseline.underwaterMurkSoftness, 1e-4f) &&
                   Near(s.underwaterMurkDensity, baseline.underwaterMurkDensity, 1e-4f) &&
                   Near(s.waterColor[0], baseline.waterColor[0], 1e-4f) &&
                   Near(s.acidColor[0], baseline.acidColor[0], 1e-4f) &&
                   Near(s.fogDensity, 0.25f, 1e-4f) && Near(s.bloomIntensity, 0.9f, 1e-4f),
               "ResetEditorLiquidsSettings must scope strictly to liquids settings"))
    {
        return false;
    }

    return VerifyLiquidsCameraMediaDetection(fp);
}

bool VerifyCollisionFieldCatalogEntry()
{
    const EditorFieldSpec *spec = EditorFindFieldSpec("physics.collision_boxes");
    return Check(spec != nullptr && std::string(spec->name) == "Collision Boxes" &&
                     spec->description != nullptr && spec->description[0] != '\0',
                 "physics.collision_boxes catalog entry missing or malformed");
}

bool VerifyConvexHullBuilderCases()
{
    const std::vector<QrFloat3D> cubePts = {
        QrFloat3D{ { -8.0f, -8.0f, -8.0f } }, QrFloat3D{ { +8.0f, -8.0f, -8.0f } },
        QrFloat3D{ { +8.0f, +8.0f, -8.0f } }, QrFloat3D{ { -8.0f, +8.0f, -8.0f } },
        QrFloat3D{ { -8.0f, -8.0f, +8.0f } }, QrFloat3D{ { +8.0f, -8.0f, +8.0f } },
        QrFloat3D{ { +8.0f, +8.0f, +8.0f } }, QrFloat3D{ { -8.0f, +8.0f, +8.0f } },
    };
    const float he[3] = { 8.0f, 8.0f, 8.0f };
    std::vector<std::array<float, 6>> fallbackCubeEdges;
    bool fbBox = true;
    if (!Check(BuildEditorConvexHullWireframeFallback(cubePts, he, fallbackCubeEdges, fbBox) &&
                   !fbBox && fallbackCubeEdges.size() == 12u,
               "Fallback 3D convex hull on cube must suppress coplanar diagonals -> 12 edges"))
    {
        return false;
    }

    const std::vector<QrFloat3D> tetraPts = {
        QrFloat3D{ { 0.0f, 0.0f, 0.0f } },
        QrFloat3D{ { 10.0f, 0.0f, 0.0f } },
        QrFloat3D{ { 0.0f, 10.0f, 0.0f } },
        QrFloat3D{ { 0.0f, 0.0f, 10.0f } },
    };
    std::vector<std::array<float, 6>> tetraEdges;
    bool tetraBox = true;
    if (!Check(BuildEditorConvexHullWireframeFallback(tetraPts, he, tetraEdges, tetraBox) &&
                   !tetraBox && tetraEdges.size() == 6u,
               "Fallback 3D convex hull on tetrahedron must emit 6 edges"))
    {
        return false;
    }

    const std::vector<QrFloat3D> flatPts = {
        QrFloat3D{ { -4.0f, -4.0f, 0.0f } },
        QrFloat3D{ { +4.0f, -4.0f, 0.0f } },
        QrFloat3D{ { +4.0f, +4.0f, 0.0f } },
        QrFloat3D{ { -4.0f, +4.0f, 0.0f } },
    };
    std::vector<std::array<float, 6>> degEdges;
    bool degBox = false;
    if (!Check(BuildEditorConvexHullWireframeFallback(flatPts, he, degEdges, degBox) && degBox &&
                   degEdges.size() == 12u,
               "Coplanar point cloud must fall back to 12-edge box"))
    {
        return false;
    }

    std::vector<std::array<float, 6>> activeHullEdges;
    bool activeBox = true;
    return Check(BuildEditorConvexHullWireframe(cubePts, he, activeHullEdges, activeBox) &&
                     !activeBox && activeHullEdges.size() >= 12u,
                 "BuildEditorConvexHullWireframe must build cube convex hull");
}

bool VerifyDismemberAndPreviewHullCache()
{
    const EditorPreviewModel model = MakeTestHumanMdl();
    EditorDismemberPreset preset;
    preset.modelName = "progs/soldier.mdl";
    preset.refFrame = 0;
    EditorCutPlaneDef cut;
    cut.name = "arm_r";
    cut.pos[1] = 12.0f;
    cut.pos[2] = 15.0f;
    cut.normal[1] = 1.0f;
    cut.halfSize[0] = 8.0f;
    cut.halfSize[1] = 8.0f;
    cut.depth = 20.0f;
    preset.cuts.push_back(cut);

    EditorDismemberEvalResult eval;
    if (!Check(EvaluateDismemberPreview(model, preset, 0, 10.0f,
                                         EditorDismemberPreviewZone::AllCuts, eval) &&
                   eval.pieces.size() == 2u,
               "EvaluateDismemberPreview failed in collision box test"))
    {
        return false;
    }

    for (EditorSlicedPiece &pc : eval.pieces)
    {
        EnsureSlicedPieceColliderWireframe(pc);
        if (!Check(pc.hasColliderBounds && !pc.hullPointsLocal.empty() &&
                       !pc.colliderWireEdgesLocal.empty(),
                   "Sliced piece must carry collider bounds, hull points, and wire edges"))
        {
            return false;
        }
    }

    EditorPreviewModelColliderCache previewCache;
    BuildPreviewModelFrameCollider(model, 0, previewCache);
    return Check(previewCache.valid && !previewCache.hullEdgesLocal.empty(),
                 "BuildPreviewModelFrameCollider must populate valid preview hull cache");
}

bool TestPhysicsCollisionBoxesFieldAndHullBuilder()
{
    return VerifyCollisionFieldCatalogEntry() && VerifyConvexHullBuilderCases() &&
           VerifyDismemberAndPreviewHullCache();
}

bool TestPhysicsCollisionWireframeClippedDraw()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DisplaySize = ImVec2(800.0f, 600.0f);
    io.DeltaTime = 1.0f / 60.0f;
    unsigned char *pixels = nullptr;
    int texW = 0, texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    const EditorCameraBasis cam = {
        { 0.0f, 0.0f, 0.0f }, { 1.0f, 0.0f, 0.0f }, { 0.0f, -1.0f, 0.0f }, { 0.0f, 0.0f, 1.0f },
        1.0f, 1.0f, 800.0f, 600.0f,
    };

    const std::array<EditorCollisionShapeKind, 6> shapes = {
        EditorCollisionShapeKind::Aabb,   EditorCollisionShapeKind::Obb,
        EditorCollisionShapeKind::Sphere, EditorCollisionShapeKind::Capsule,
        EditorCollisionShapeKind::ConvexHull, EditorCollisionShapeKind::WireMesh,
    };

    ImGui::NewFrame();
    ImDrawList *bg = ImGui::GetBackgroundDrawList();

    for (EditorCollisionShapeKind kind : shapes)
    {
        EditorCollisionCollider col;
        col.category = EditorCollisionCategory::DestructionChunk;
        col.shape = kind;
        col.hasBounds = true;
        col.boundsMin[0] = 90.0f;
        col.boundsMin[1] = -8.0f;
        col.boundsMin[2] = -8.0f;
        col.boundsMax[0] = 110.0f;
        col.boundsMax[1] = 8.0f;
        col.boundsMax[2] = 8.0f;
        col.center[0] = 100.0f;
        col.halfExtents[0] = 8.0f;
        col.halfExtents[1] = 8.0f;
        col.halfExtents[2] = 8.0f;
        col.radius = 6.0f;
        col.halfHeight = 10.0f;
        col.vertices = {
            QrFloat3D{ { 92.0f, -6.0f, -6.0f } }, QrFloat3D{ { 108.0f, -6.0f, -6.0f } },
            QrFloat3D{ { 100.0f, 6.0f, -6.0f } }, QrFloat3D{ { 100.0f, 0.0f, 8.0f } },
        };
        if (kind == EditorCollisionShapeKind::WireMesh)
        {
            col.edges = { { 0, 1 }, { 1, 2 }, { 2, 0 }, { 0, 3 }, { 1, 3 }, { 2, 3 } };
        }
        EnsureColliderHullEdges(col);

        const int before = bg->IdxBuffer.Size;
        DrawEditorCollisionCollider(bg, cam, col, 1.0f);
        if (!Check(bg->IdxBuffer.Size > before,
                   "DrawEditorCollisionCollider must emit lines for visible collider"))
        {
            ImGui::Render();
            return false;
        }

        col.boundsMin[0] = -110.0f;
        col.boundsMax[0] = -90.0f;
        col.center[0] = -100.0f;
        for (QrFloat3D &v : col.vertices)
        {
            v.data[0] -= 200.0f;
        }
        const int behindBefore = bg->IdxBuffer.Size;
        DrawEditorCollisionCollider(bg, cam, col, 1.0f);
        if (!Check(bg->IdxBuffer.Size == behindBefore,
                   "DrawEditorCollisionCollider must clip colliders strictly behind camera"))
        {
            ImGui::Render();
            return false;
        }
    }

    const EditorPreviewModel model = MakeTestHumanMdl();
    EditorDismemberPreset preset;
    preset.modelName = "progs/soldier.mdl";
    EditorDismemberEvalResult eval;
    EvaluateDismemberPreview(model, preset, 0, 0.0f, EditorDismemberPreviewZone::AllCuts, eval);
    for (EditorSlicedPiece &pc : eval.pieces)
    {
        EnsureSlicedPieceColliderWireframe(pc);
    }
    const float worldCenter[3] = { 120.0f, 0.0f, 0.0f };
    const float rot[3][3] = { { 1, 0, 0 }, { 0, 1, 0 }, { 0, 0, 1 } };
    std::vector<EditorPhysicsSimPoseRef> simPoses(eval.pieces.size());
    simPoses[0].offset[2] = 4.0f;
    simPoses[0].angles[1] = 0.4f;
    EditorSlicedPieceOverlayPose piecePose{ worldCenter, rot, 1.0f, true, -20.0f, -1, true };
    const int piecesBefore = bg->IdxBuffer.Size;
    DrawEditorSlicedPieceColliders(bg, cam, eval.pieces, simPoses, preset.cuts, piecePose);
    const int piecesAfter = bg->IdxBuffer.Size;

    ImGui::Render();
    return Check(piecesAfter > piecesBefore,
                 "DrawEditorSlicedPieceColliders must draw simulated piece colliders and floor");
}

bool TestPhysicsCollisionHostAdapterAndFallbackProps()
{
    ScopedTempTestDir tmp("qray_test_host_colliders");
    EditorAssetSource assets;
    if (!PrepareMinimalLazyBspAssets(tmp.dir, assets))
    {
        return false;
    }

    const std::string entities =
        "{\n\"classname\" \"worldspawn\"\n}\n"
        "{\n\"classname\" \"misc_model\"\n\"model\" \"progs/test_box.mdl\"\n"
        "\"origin\" \"10 20 30\"\n}\n";
    const std::vector<uint8_t> bspBytes = BuildMinimalTestBsp29WithEntity(entities);

    EditorSceneLoadOptions opts;
    opts.assets = &assets;

    // 1. Without host hook: fallback scene aliasInstances generate MapProp AABB colliders.
    EditorScene fallbackScene;
    std::string error;
    if (!CheckOp(LoadEditorSceneBspMemory(bspBytes, "prop.bsp", nullptr, fallbackScene, error, opts),
                 error, "fallback prop BSP load failed"))
    {
        return false;
    }
    std::vector<EditorCollisionCollider> fbCols;
    CollectScenePropFallbackColliders(fallbackScene, {}, nullptr, fbCols);
    if (!Check(!fallbackScene.hostOwnsMapPropColliders && fbCols.size() == 1u &&
                   fbCols[0].category == EditorCollisionCategory::MapProp,
               "Fallback scene prop collector must emit MapProp AABB for BSP alias instance"))
    {
        return false;
    }

    // 2. With host hook owning map props: host shell replaces aliasInstance fallback, while
    // non-overridden decorations still contribute fallback bounds.
    EditorFormatAdapter adapter;
    adapter.collectSceneColliders = [](const EditorScene &scene, const EditorAssetSource &,
                                       std::vector<EditorCollisionCollider> &outCols) {
        EditorCollisionCollider c;
        c.label = "host_barrel_shell";
        c.category = EditorCollisionCategory::MapProp;
        c.shape = EditorCollisionShapeKind::Obb;
        c.ownerUniqueId = scene.aliasInstances.empty() ? 0u : scene.aliasInstances[0].uniqueID;
        c.hasBounds = true;
        c.boundsMin[0] = -8.0f;
        c.boundsMax[0] = 8.0f;
        outCols.push_back(std::move(c));
        return true;
    };
    ScopedFormatAdapterGuard guard(adapter);

    EditorScene hostScene;
    if (!CheckOp(LoadEditorSceneBspMemory(bspBytes, "prop.bsp", nullptr, hostScene, error, opts),
                 error, "host collider BSP load failed"))
    {
        return false;
    }

    std::vector<EditorModelDecoration> decors(1);
    decors[0].name = "crate_dec";
    decors[0].model = "progs/test_box.mdl";
    decors[0].enabled = true;
    EditorAliasInstance decAlias;
    decAlias.isDecoration = true;
    decAlias.decorationIndex = 0;
    decAlias.uniqueID = 0x4000000000000123ull;
    decAlias.hasBounds = true;
    decAlias.boundsMin[0] = 50.0f;
    decAlias.boundsMax[0] = 70.0f;
    hostScene.aliasInstances.push_back(decAlias);

    std::vector<EditorCollisionCollider> hostFallback;
    CollectScenePropFallbackColliders(hostScene, decors, nullptr, hostFallback);
    return Check(hostScene.hostOwnsMapPropColliders && hostScene.collisionColliders.size() == 1u &&
                     hostScene.collisionColliders[0].label == "host_barrel_shell",
                 "Adapter collectSceneColliders must populate host map prop colliders") &&
           Check(hostFallback.size() == 1u && hostFallback[0].label == "crate_dec",
                 "Host ownership skips base aliasInstances while keeping unowned decorations");
}

struct SuspendResumeHandles
{
    int32_t extIdx = -1;
    QrMaterial extMat = QR_NO_MATERIAL;
    QrMaterial wallMat = QR_NO_MATERIAL;
    QrMaterial flameMat = QR_NO_MATERIAL;
    QrMaterial skySolid = QR_NO_MATERIAL;
    QrMaterial skyAlpha = QR_NO_MATERIAL;
    QrMaterial cutoutBacking = QR_NO_MATERIAL;
    QrVectorField vectorField = QR_EMPTY_VECTOR_FIELD;
};

bool PopulateSuspendResumeTestRuntime(EditorSceneRuntime &rt, const EditorAssetSource &assets,
                                      QrInstance instance, SuspendResumeHandles &out)
{
    BuildForceRasterTestRuntime(rt, true);
    if (const int32_t wallIdx = rt.materials.IndexOf("textures/wall"); wallIdx >= 0)
    {
        EditorMaterialParams &wallParams = rt.materials.At(size_t(wallIdx));
        wallParams.luma = true;
        wallParams.emissiveEnabled = true;
        wallParams.hasColorEmissive = true;
        wallParams.emissiveFactor = 2.0f;
        EditorEmissiveBlock eb;
        eb.brushWidth = 2u;
        eb.brushHeight = 2u;
        eb.brushMask.assign(4u, 255u);
        wallParams.emissiveBlocks.push_back(eb);
    }
    rt.scene.hasScrollingSky = true;
    rt.scene.skyLayerWidth = 2u;
    rt.scene.skyLayerHeight = 2u;
    rt.scene.skySolidRgba.assign(16u, 90u);
    rt.scene.skyAlphaRgba.assign(16u, 45u);
    rt.sun.pitch = 135.0f;

    EditorLight customLight;
    customLight.className = "light_custom";
    customLight.position[0] = 64.0f;
    rt.customLights.push_back(customLight);

    EditorModelDecoration dec;
    dec.model = "progs/flame2.mdl";
    rt.decorations.push_back(dec);

    EditorParticleEmitterDef em;
    em.name = "spark_emitter";
    rt.particleEmitters.push_back(em);

    if (!Check(rt.CreateTextureMaterials(instance, assets), "initial pool material creation"))
    {
        return false;
    }

    EditorTexture extTex;
    extTex.name = "procedural/test_clay";
    extTex.width = 2u;
    extTex.height = 2u;
    extTex.rgba.assign(16u, 128u);
    extTex.isExternal = true;
    out.extIdx = int32_t(rt.scene.textures.size());
    rt.scene.textures.push_back(extTex);
    EditorMaterialEmission extEm;
    EditorSceneRuntime::CreatePoolMaterial(instance, rt.scene.textures.back(), out.extMat, extEm);
    rt.textureMaterials.push_back(out.extMat);
    rt.textureEmissions.push_back(extEm);
    rt.textureIndexByName.emplace("procedural/test_clay", out.extIdx);

    out.cutoutBacking = rt.overlayCache.GetCutoutBackingMaterial(instance);
    QrVectorFieldCreateInfo vfInfo = {};
    qrCreateVectorField(instance, &vfInfo, &out.vectorField);
    rt.vectorFieldCache.emplace("smoke_vf", out.vectorField);

    if (!Check(rt.UploadStaticGeometry(instance, assets, QrMaterial(999u)) &&
                   rt.UploadWorldClusters(instance),
               "initial scene upload"))
    {
        rt.DestroyGpuResources(instance);
        return false;
    }

    out.wallMat = rt.textureMaterials[0];
    out.flameMat = rt.textureMaterials[1];
    out.skySolid = rt.skySolidMaterial;
    out.skyAlpha = rt.skyAlphaMaterial;
    const bool valid = out.wallMat != QR_NO_MATERIAL && out.flameMat != QR_NO_MATERIAL &&
                       out.extMat != QR_NO_MATERIAL && out.skySolid != QR_NO_MATERIAL &&
                       out.skyAlpha != QR_NO_MATERIAL && out.cutoutBacking != QR_NO_MATERIAL &&
                       out.vectorField != QR_EMPTY_VECTOR_FIELD && !rt.emissiveLights.empty();
    if (!Check(valid, "expected live GPU handles before suspend"))
    {
        rt.DestroyGpuResources(instance);
        return false;
    }
    return true;
}

bool AllMaterialsDestroyed(const std::vector<QrMaterial> &materials)
{
    for (const QrMaterial mat : materials)
    {
        if (std::find(g_destroyedTestMaterials.begin(), g_destroyedTestMaterials.end(), mat) ==
            g_destroyedTestMaterials.end())
        {
            return false;
        }
    }
    return true;
}

bool VerifySuspendReleasedGpuHandles(const EditorSceneRuntime &rt,
                                     const SuspendResumeHandles &before)
{
    const std::vector<QrMaterial> expectedDestroyed = {
        before.wallMat,  before.flameMat, before.extMat,
        before.skySolid, before.skyAlpha, before.cutoutBacking,
    };
    if (!Check(AllMaterialsDestroyed(expectedDestroyed),
               "all GPU materials were not destroyed on ReleaseGpuResources"))
    {
        return false;
    }

    const bool vfDestroyed =
        std::find(g_destroyedTestVectorFields.begin(), g_destroyedTestVectorFields.end(),
                  before.vectorField) != g_destroyedTestVectorFields.end();
    if (!Check(vfDestroyed && rt.vectorFieldCache.empty(),
               "vector field handle was not destroyed on ReleaseGpuResources"))
    {
        return false;
    }

    bool slotsCleared = (rt.textureMaterials.size() == 3u &&
                         rt.skySolidMaterial == QR_NO_MATERIAL &&
                         rt.skyAlphaMaterial == QR_NO_MATERIAL);
    for (const QrMaterial mat : rt.textureMaterials)
    {
        slotsCleared = slotsCleared && (mat == QR_NO_MATERIAL);
    }
    return Check(slotsCleared,
                 "GPU handle slots were not cleared to QR_NO_MATERIAL on ReleaseGpuResources");
}

bool VerifySuspendPreservedCpuState(const EditorSceneRuntime &rt,
                                    const SuspendResumeHandles &before)
{
    const bool texturesOk =
        rt.scene.textures.size() == 3u && rt.scene.textures[2].isExternal &&
        rt.TextureIndexByName("procedural/test_clay") == before.extIdx;
    if (!Check(texturesOk, "ReleaseGpuResources mutated CPU textures or external indices"))
    {
        return false;
    }

    const bool collectionsOk = rt.customLights.size() == 1u && rt.decorations.size() == 1u &&
                               rt.particleEmitters.size() == 1u &&
                               rt.materials.IndexOf("textures/wall") >= 0;
    const bool flagsOk =
        Near(rt.sun.pitch, 135.0f) && rt.particlesDirty && rt.mediumVolumesDirty;
    return Check(collectionsOk && flagsOk,
                 "ReleaseGpuResources lost CPU session state or dirty flags");
}

bool VerifyResumeRestoredGpuState(const EditorSceneRuntime &rt, const SuspendResumeHandles &before)
{
    bool poolValid =
        (rt.textureMaterials.size() == 3u && rt.textureMaterials[2] != before.extMat);
    for (const QrMaterial mat : rt.textureMaterials)
    {
        poolValid = poolValid && (mat != QR_NO_MATERIAL);
    }
    if (!Check(poolValid, "restored pool materials invalid or external index shifted"))
    {
        return false;
    }

    if (!Check(rt.skySolidMaterial != QR_NO_MATERIAL && rt.skyAlphaMaterial != QR_NO_MATERIAL,
               "scrolling sky materials not restored"))
    {
        return false;
    }

    return Check(g_recordedTracedUploads.size() >= 2u && !rt.emissiveLights.empty(),
                 "static geometry or DTAL emissive lights not rebuilt on resume");
}

bool TestSceneRuntimeSuspendResumeGpuResources()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorSceneRuntime rt;
    EditorAssetSource assets;
    const QrInstance instance1 = reinterpret_cast<QrInstance>(uintptr_t(1));
    SuspendResumeHandles before;
    if (!PopulateSuspendResumeTestRuntime(rt, assets, instance1, before))
    {
        return false;
    }

    ResetRuntimeUploadLog(true);
    rt.ReleaseGpuResources(instance1);

    if (!VerifySuspendReleasedGpuHandles(rt, before) ||
        !VerifySuspendPreservedCpuState(rt, before))
    {
        return false;
    }

    ResetRuntimeUploadLog(true);
    const QrInstance instance2 = reinterpret_cast<QrInstance>(uintptr_t(2));
    const bool resumed =
        rt.RecreatePoolAndSkyMaterials(instance2, assets) &&
        rt.UploadStaticGeometry(instance2, assets, QrMaterial(999u)) &&
        rt.UploadWorldClusters(instance2);

    const bool restoredOk =
        Check(resumed, "RecreatePoolAndSkyMaterials / UploadStaticGeometry failed") &&
        VerifyResumeRestoredGpuState(rt, before);

    rt.DestroyGpuResources(instance2);
    return restoredOk;
}

bool TestEditorUiSuspendResumeGpuResources()
{
    struct LogGuard
    {
        ~LogGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    EditorUi ui;
    const QrInstance instance1 = reinterpret_cast<QrInstance>(uintptr_t(1));
    std::string error;
    if (!Check(ui.Initialize(nullptr, instance1, "", error),
               ("EditorUi::Initialize failed: " + error).c_str()))
    {
        return false;
    }

    ImGuiContext *ctxBefore = ImGui::GetCurrentContext();
    const ImTextureID texBefore = ImGui::GetIO().Fonts->TexRef.GetTexID();
    if (!Check(ctxBefore != nullptr && texBefore != ImTextureID(0),
               "EditorUi initial font TexID invalid"))
    {
        ui.Shutdown();
        return false;
    }

    ResetRuntimeUploadLog(true);
    ui.ReleaseGpuResources();

    const bool releasedOk =
        Check(g_destroyedTestMaterials.size() == 1u &&
                  uintptr_t(g_destroyedTestMaterials[0]) == uintptr_t(texBefore),
              "EditorUi::ReleaseGpuResources did not destroy font atlas material") &&
        Check(ImGui::GetCurrentContext() == ctxBefore,
              "EditorUi::ReleaseGpuResources destroyed ImGuiContext") &&
        Check(ImGui::GetIO().Fonts->TexRef.GetTexID() == ImTextureID(0),
              "EditorUi::ReleaseGpuResources did not clear font TexID");

    if (!releasedOk)
    {
        ui.Shutdown();
        return false;
    }

    const QrInstance instance2 = reinterpret_cast<QrInstance>(uintptr_t(2));
    const bool recreated = ui.RecreateGpuResources(instance2, error);
    const ImTextureID texAfter = ImGui::GetIO().Fonts->TexRef.GetTexID();

    ui.BeginFrame(1.0f / 60.0f, 1280u, 720u);
    ImGui::SetNextWindowPos(ImVec2(16.0f, 16.0f));
    ImGui::SetNextWindowSize(ImVec2(320.0f, 120.0f));
    ImGui::Begin("SuspendResumeCheck");
    ImGui::TextUnformatted("Resumed UI");
    ImGui::End();
    const bool endOk = ui.EndFrame(instance2, 1280u, 720u);
    const bool drewFont =
        !g_recordedRasterUploads.empty() &&
        g_recordedRasterUploads[0].material == QrMaterial(uintptr_t(texAfter));

    ui.Shutdown();
    return Check(recreated, ("EditorUi::RecreateGpuResources failed: " + error).c_str()) &&
           Check(texAfter != ImTextureID(0) && texAfter != texBefore,
                 "EditorUi::RecreateGpuResources did not allocate new font TexID") &&
           Check(endOk && drewFont, "EditorUi failed to render after RecreateGpuResources");
}

EditorOverlayStage MakePromotedOverlayStage(const char *map, bool isEnv, bool isAdditive)
{
    EditorOverlayStage stage;
    stage.map = map;
    stage.isEnvironment = isEnv;
    stage.blended = true;
    stage.additive = isAdditive;
    stage.alphaBlend = !isAdditive;
    stage.blendSrc = isAdditive ? QR_BLEND_FACTOR_ONE : QR_BLEND_FACTOR_SRC_ALPHA;
    stage.blendDst = isAdditive ? QR_BLEND_FACTOR_ONE : QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;
    return stage;
}

void AddOverlayStageImageTexture(EditorScene &scene, const char *name)
{
    EditorTexture img;
    img.name = name;
    img.width = 2;
    img.height = 2;
    img.rgba.assign(16u, 200u);
    scene.textures.push_back(std::move(img));
}

EditorScene BuildPromotedOverlayTestScene()
{
    EditorScene scene;
    EditorTexture shaderTex;
    shaderTex.name = "textures/doom_glass";
    shaderTex.width = 2;
    shaderTex.height = 2;
    shaderTex.rgba.assign(16u, 200u);
    shaderTex.isNonTracedOverlay = true;
    shaderTex.baseStageIndex = 0u;
    shaderTex.shaderStages = {
        MakePromotedOverlayStage("textures/doom_glass_base", false, false),
        MakePromotedOverlayStage("textures/doom_glass_env", true, true),
        MakePromotedOverlayStage("textures/doom_glass_glow", false, true),
    };
    scene.textures.push_back(shaderTex);
    AddOverlayStageImageTexture(scene, "textures/doom_glass_base");
    AddOverlayStageImageTexture(scene, "textures/doom_glass_env");
    AddOverlayStageImageTexture(scene, "textures/doom_glass_glow");

    EditorOverlaySurface surf;
    surf.shaderName = "textures/doom_glass";
    surf.tracedBase = false;
    surf.baseStageIndex = 0u;
    surf.firstOverlayStage = 0u;
    surf.endOverlayStage = 3u;
    surf.stages = shaderTex.shaderStages;
    for (int i = 0; i < 4; ++i)
    {
        QrVertex v = {};
        v.position[0] = (i == 1 || i == 2) ? 40.0f : 0.0f;
        v.position[1] = (i >= 2) ? 40.0f : 0.0f;
        v.normal[2] = 1.0f;
        v.packedColor = 0xFFFFFFFFu;
        surf.vertices.push_back(v);
    }
    surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
    scene.overlaySurfaces.push_back(std::move(surf));
    return scene;
}

void RunPromotedOverlayPass(const EditorScene &scene, const EditorMaterialTable &materials,
                            size_t &outDynamicTracedCount, size_t &outRasterCount)
{
    QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    EditorAssetSource assets;
    EditorCameraBasis cam;
    cam.origin[2] = 1.0f;
    EditorOverlayCache cache;
    EditorOverlaySceneUploadOptions options;
    options.scene = &scene;
    options.materials = &materials;
    options.assets = &assets;
    options.camera = &cam;

    ResetRuntimeUploadLog(true);
    UploadEditorOverlaySurfaces(dummyInstance, options, cache);

    outDynamicTracedCount = 0u;
    for (const RecordedTracedUpload &rec : g_recordedTracedUploads)
    {
        if (rec.geomType == QR_GEOMETRY_TYPE_DYNAMIC)
        {
            outDynamicTracedCount++;
        }
    }
    outRasterCount = g_recordedRasterUploads.size();
    cache.Destroy(dummyInstance);
    ResetRuntimeUploadLog(false);
}

bool TestPromotedGlassWaterOverlaySuppression()
{
    EditorMaterialParams plain;
    EditorMaterialParams glass;
    glass.type = EditorMaterialType::Glass;
    EditorMaterialParams water;
    water.type = EditorMaterialType::Water;
    EditorMaterialParams waterKeep = water;
    waterKeep.waterKeepOverlays = true;
    EditorMaterialParams mirror;
    mirror.mirror = true;

    if (!Check(!EditorMaterialSuppressesEnvironmentStages(plain), "plain must not suppress env") ||
        !Check(EditorMaterialSuppressesEnvironmentStages(mirror), "mirror must suppress env") ||
        !Check(EditorMaterialSuppressesEnvironmentStages(glass), "glass must suppress env") ||
        !Check(EditorMaterialSuppressesEnvironmentStages(water), "water must suppress env") ||
        !Check(!EditorMaterialSuppressesEnvironmentStages(waterKeep),
               "waterKeepOverlays must retain env"))
    {
        return false;
    }

    const EditorScene scene = BuildPromotedOverlayTestScene();
    EditorMaterialTable materials;
    const int32_t idx = materials.Ensure("textures/doom_glass");
    if (!Check(idx >= 0, "failed to allocate test overlay material"))
    {
        return false;
    }

    size_t dynCount = 0u;
    size_t rasterCount = 0u;
    materials.At(size_t(idx)) = plain;
    RunPromotedOverlayPass(scene, materials, dynCount, rasterCount);
    if (!Check(rasterCount == 3u && dynCount == 1u,
               "unpromoted overlay should draw 3 raster stages and 1 dynamic BLAS"))
    {
        return false;
    }

    materials.At(size_t(idx)) = glass;
    RunPromotedOverlayPass(scene, materials, dynCount, rasterCount);
    if (!Check(rasterCount == 1u && dynCount == 0u,
               "promoted glass should suppress base/env and emit 0 dynamic BLAS"))
    {
        return false;
    }

    materials.At(size_t(idx)) = water;
    RunPromotedOverlayPass(scene, materials, dynCount, rasterCount);
    if (!Check(rasterCount == 1u && dynCount == 0u,
               "promoted water should suppress base/env and emit 0 dynamic BLAS"))
    {
        return false;
    }

    materials.At(size_t(idx)) = waterKeep;
    RunPromotedOverlayPass(scene, materials, dynCount, rasterCount);
    return Check(rasterCount == 3u && dynCount == 1u,
                 "waterKeepOverlays should keep unpromoted overlay behavior");
}

bool TestMaterialDocumentIndexedLookup()
{
    EditorMaterialsDocument doc;
    const std::string yaml =
        "# header\n"
        "qray_materials:\n"
        "  - name: models/monsters/imp/skin0\n"
        "    roughness_override: 0.4\n"
        "  - name: models/weapons/shotgun/barrel\n"
        "    metalness_factor: 0.9\n"
        "  - name: textures/tech/wall1\n"
        "    bump_scale: 1.5\n"
        "  - name: textures/#slime0\n"
        "    emissive_factor: 0.8\n";
    if (!Check(doc.LoadFromText(yaml), "LoadFromText failed"))
    {
        return false;
    }

    const bool foundOk =
        Check(doc.HasMaterial("models/monsters/imp/skin0"), "exact material lookup failed") &&
        Check(doc.HasMaterial("TECH/WALL1"), "case-insensitive textures/ candidate lookup failed") &&
        Check(doc.HasMaterial("*slime0"), "star-to-hash candidate lookup failed") &&
        Check(!doc.HasMaterial("models/monsters/missing"), "unexpected missing material match") &&
        Check(doc.HasMaterialWithPrefix("models/monsters/imp/"), "exact prefix lookup failed") &&
        Check(doc.HasMaterialWithPrefix("MODELS/WEAPONS/"), "case-insensitive prefix lookup failed") &&
        Check(!doc.HasMaterialWithPrefix("models/monsters/zombie/"), "unexpected missing prefix");
    if (!foundOk)
    {
        return false;
    }

    std::string err;
    const bool reloaded = doc.Load("/nonexistent_qray_materials_path.yaml", err);
    return Check(reloaded && !doc.HasMaterial("models/monsters/imp/skin0") &&
                     !doc.HasMaterialWithPrefix("models/"),
                 "indexed lookup did not clear on reload of missing document");
}

struct ComboVirtTestState
{
    int32_t selected = 0;
    int32_t labelCalls = 0;
    ImVec2 comboClickPos{};
};

void RenderComboVirtFrame(ImGuiIO &io, ComboVirtTestState &state,
                          const std::vector<std::string> &labels)
{
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    EditorGuiApplyStyle(1920.0f, 1080.0f);
    ImGui::NewFrame();
    EditorGuiBeginPanel("COMBO VIRT TEST", 1920.0f, 1080.0f);
    EditorGuiBeginScroll("##ComboVirtScroll");

    const ImVec2 cur = ImGui::GetCursorScreenPos();
    state.comboClickPos = ImVec2(cur.x + 240.0f, cur.y + ImGui::GetFrameHeight() * 0.5f);

    EditorGuiComboModel model{
        int32_t(labels.size()),
        [&](int32_t idx) {
            state.labelCalls++;
            return labels[size_t(idx)].c_str();
        },
        [&](int32_t idx) { return labels[size_t(idx)].c_str(); },
    };
    EditorGuiComboFiltered("model_preview.model", &state.selected, model, { false, true });

    EditorGuiEndScroll();
    EditorGuiEndPanel();
    ImGui::Render();
}

bool VerifyComboVirtualizationOverLargeCatalog(ImGuiIO &io)
{
    std::vector<std::string> labels;
    labels.reserve(20000);
    for (int i = 0; i < 20000; ++i)
    {
        labels.push_back("models/env/prop_" + std::to_string(i));
    }

    ComboVirtTestState state;
    RenderComboVirtFrame(io, state, labels);

    io.AddMousePosEvent(state.comboClickPos.x, state.comboClickPos.y);
    RenderComboVirtFrame(io, state, labels);
    io.AddMouseButtonEvent(0, true);
    RenderComboVirtFrame(io, state, labels);
    io.AddMouseButtonEvent(0, false);
    RenderComboVirtFrame(io, state, labels);

    state.labelCalls = 0;
    RenderComboVirtFrame(io, state, labels);
    const int32_t openLabelCalls = state.labelCalls;

    io.AddKeyEvent(ImGuiKey_Escape, true);
    RenderComboVirtFrame(io, state, labels);
    io.AddKeyEvent(ImGuiKey_Escape, false);
    RenderComboVirtFrame(io, state, labels);

    return Check(openLabelCalls > 0 && openLabelCalls < 64,
                 "EditorGuiComboFiltered must virtualize large catalogs via ImGuiListClipper");
}

struct ListTestFrameOut
{
    bool edited = false;
    ImVec2 boxMin{};
    ImVec2 boxMax{};
    ImVec2 filterPos{};
    float rowHeight = 0.0f;
    float padY = 0.0f;
};

ListTestFrameOut RenderListFilteredFrame(ImGuiIO &io, int32_t &selected,
                                         const std::vector<std::string> &items)
{
    io.DisplaySize = ImVec2(1920.0f, 1080.0f);
    EditorGuiApplyStyle(1920.0f, 1080.0f);
    ImGui::NewFrame();
    EditorGuiBeginPanel("LIST FILTER TEST", 1920.0f, 1080.0f);
    EditorGuiBeginScroll("##ListFilterScroll");

    EditorGuiComboModel model{
        int32_t(items.size()),
        [&](int32_t idx) { return items[size_t(idx)].c_str(); },
        [&](int32_t idx) { return items[size_t(idx)].c_str(); },
    };
    ListTestFrameOut out;
    out.rowHeight = ImGui::GetTextLineHeightWithSpacing();
    out.padY = ImGui::GetStyle().WindowPadding.y;
    out.edited = EditorGuiListFiltered("model_preview.surface", &selected, model, 10, { false, true });
    out.boxMin = ImGui::GetItemRectMin();
    out.boxMax = ImGui::GetItemRectMax();
    out.filterPos = ImVec2(out.boxMin.x + 40.0f,
                           out.boxMin.y - ImGui::GetStyle().ItemSpacing.y -
                               ImGui::GetFrameHeight() * 0.5f);

    EditorGuiEndScroll();
    EditorGuiEndPanel();
    ImGui::Render();
    return out;
}

bool VerifyListFilteredTenRowsSearchAndSelect(ImGuiIO &io)
{
    std::vector<std::string> items;
    for (int i = 0; i < 25; ++i)
    {
        if (i == 14)
        {
            items.push_back("arm_left (models/player/arm_l)");
        }
        else
        {
            items.push_back("part_" + std::to_string(i) + " (models/player/part_" +
                            std::to_string(i) + ")");
        }
    }

    int32_t selected = 0;
    const ListTestFrameOut initial = RenderListFilteredFrame(io, selected, items);
    const float boxH = initial.boxMax.y - initial.boxMin.y;
    if (!Check(boxH + 0.5f >= 10.0f * initial.rowHeight,
               "EditorGuiListFiltered must fit at least 10 rows without clipping"))
    {
        return false;
    }

    const float row2Y = initial.boxMin.y + initial.padY + 2.5f * initial.rowHeight;
    io.AddMousePosEvent(initial.boxMin.x + 40.0f, row2Y);
    RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, true);
    const ListTestFrameOut downRow2 = RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, false);
    const ListTestFrameOut upRow2 = RenderListFilteredFrame(io, selected, items);
    if (!Check((downRow2.edited || upRow2.edited) && selected == 2,
               "clicking row 2 in EditorGuiListFiltered did not select index 2"))
    {
        return false;
    }

    io.AddMousePosEvent(initial.filterPos.x, initial.filterPos.y);
    RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, true);
    RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, false);
    RenderListFilteredFrame(io, selected, items);
    io.AddInputCharactersUTF8("arm_left");
    RenderListFilteredFrame(io, selected, items);

    const float row0Y = initial.boxMin.y + initial.padY + 0.5f * initial.rowHeight;
    io.AddMousePosEvent(initial.boxMin.x + 40.0f, row0Y);
    RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, true);
    const ListTestFrameOut downFiltered = RenderListFilteredFrame(io, selected, items);
    io.AddMouseButtonEvent(0, false);
    const ListTestFrameOut upFiltered = RenderListFilteredFrame(io, selected, items);

    return Check((downFiltered.edited || upFiltered.edited) && selected == 14,
                 "searching and clicking filtered row in EditorGuiListFiltered did not select arm_left");
}

bool TestGuiComboFilteredVirtualizationAndListFilteredTenRows()
{
    IMGUI_CHECKVERSION();
    ImGuiTestContextGuard ctxGuard(ImGui::CreateContext());
    ImGuiIO &io = ImGui::GetIO();
    io.IniFilename = nullptr;
    io.DeltaTime = 1.0f / 60.0f;

    unsigned char *pixels = nullptr;
    int texW = 0;
    int texH = 0;
    io.Fonts->AddFontDefault();
    io.Fonts->GetTexDataAsRGBA32(&pixels, &texW, &texH);
    io.Fonts->SetTexID(ImTextureID(uintptr_t(1)));

    return VerifyComboVirtualizationOverLargeCatalog(io) &&
           VerifyListFilteredTenRowsSearchAndSelect(io);
}

bool MockCanLoadLongBeamModel(const std::string &modelPath, const EditorAssetSource &)
{
    return modelPath == "models/test/long_beam.lwo";
}

bool MockLoadLongBeamModel(const std::string &modelPath, const EditorAssetSource &,
                           EditorPreviewModel &outModel, std::string &error)
{
    (void)error;
    outModel = EditorPreviewModel{};
    outModel.path = modelPath;
    outModel.hasMultiSections = true;

    EditorPreviewModelFrame frame;
    frame.name = "pose0";
    frame.radius = 16.0f; // intentionally too small & uncentered [200..1200]

    EditorPreviewModelSection sec;
    sec.surfaceName = "beam_main";
    sec.materialName = "textures/test/beam";
    const float xs[3] = { 200.0f, 1200.0f, 700.0f };
    const float ys[3] = { -20.0f, 20.0f, 0.0f };
    const float zs[3] = { 0.0f, 0.0f, 40.0f };
    for (int i = 0; i < 3; ++i)
    {
        QrVertex v = {};
        v.position[0] = xs[i];
        v.position[1] = ys[i];
        v.position[2] = zs[i];
        v.normal[2] = 1.0f;
        sec.vertices.push_back(v);
        sec.indices.push_back(uint32_t(i));
    }
    frame.sections.push_back(std::move(sec));
    outModel.frames.push_back(std::move(frame));
    return true;
}

bool TestAdapterPreviewModelNormalizationInvariants()
{
    EditorFormatAdapter adapter;
    adapter.canLoadPreviewModel = &MockCanLoadLongBeamModel;
    adapter.loadPreviewModel = &MockLoadLongBeamModel;
    const ScopedFormatAdapterGuard adapterGuard(adapter);

    const EditorAssetSource emptyAssets;
    EditorPreviewModel loaded;
    std::string err;
    if (!Check(LoadEditorPreviewModel("models/test/long_beam.lwo", emptyAssets, nullptr, loaded, err),
               "LoadEditorPreviewModel failed for mock adapter model"))
    {
        return false;
    }

    if (!Check(loaded.frames.size() == 1u && loaded.frames[0].sections.size() == 1u,
               "expected 1 frame and 1 section"))
    {
        return false;
    }

    const EditorPreviewModelFrame &f = loaded.frames[0];
    const auto &verts = f.sections[0].vertices;
    if (!Check(Near(f.center[0], 700.0f, 1e-3f) && Near(f.center[1], 0.0f, 1e-3f) &&
                   Near(f.center[2], 20.0f, 1e-3f) && f.radius >= 500.0f,
               "adapter preview frame center or bounding radius was not normalized"))
    {
        return false;
    }

    return Check(Near(verts[0].position[0] + f.center[0], 200.0f, 1e-3f) &&
                     Near(verts[1].position[0] + f.center[0], 1200.0f, 1e-3f) &&
                     Near(verts[2].position[2] + f.center[2], 40.0f, 1e-3f) &&
                     Near(verts[0].position[0], -500.0f, 1e-3f) &&
                     Near(verts[1].position[0], 500.0f, 1e-3f),
                 "adapter normalization broke (v.position + frame.center) invariant");
}

struct GlowParityQuadSpec
{
    float x0 = 0.0f;
    float y0 = 0.0f;
    float x1 = 0.0f;
    float y1 = 0.0f;
    float z = 0.0f;
    float u0 = 0.0f;
    float v0 = 0.0f;
    float u1 = 0.0f;
    float v1 = 0.0f;
};

void AppendGlowParityQuad(const GlowParityQuadSpec &spec, std::vector<QrVertex> &verts,
                          std::vector<uint32_t> &indices, std::vector<EditorSurfaceFace> &faces)
{
    const float px[4] = { spec.x0, spec.x1, spec.x1, spec.x0 };
    const float py[4] = { spec.y0, spec.y0, spec.y1, spec.y1 };
    const float u[4] = { spec.u0, spec.u1, spec.u1, spec.u0 };
    const float v[4] = { spec.v0, spec.v0, spec.v1, spec.v1 };
    const uint32_t base = uint32_t(verts.size());
    for (int k = 0; k < 4; k++)
    {
        QrVertex q = {};
        q.position[0] = px[k];
        q.position[1] = py[k];
        q.position[2] = spec.z;
        q.normal[2] = 1.0f;
        q.texCoord[0] = u[k];
        q.texCoord[1] = v[k];
        q.packedColor = 0xFFFFFFFFu;
        verts.push_back(q);
    }
    static constexpr uint32_t kTriIdx[2][3] = { { 0, 1, 2 }, { 0, 2, 3 } };
    for (const auto &tri : kTriIdx)
    {
        EditorSurfaceFace face;
        face.normal[2] = 1.0f;
        face.aliasInstanceId = 1u;
        for (uint32_t corner : tri)
        {
            const QrVertex &src = verts[base + corner];
            indices.push_back(base + corner);
            face.positions.push_back({ { src.position[0], src.position[1], src.position[2] } });
            face.texCoords.push_back({ { src.texCoord[0], src.texCoord[1] } });
        }
        faces.push_back(std::move(face));
    }
}

void AppendGlowParityDegenerateDarkTri(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices,
                                       std::vector<EditorSurfaceFace> &faces)
{
    static constexpr float kTriPos[3][3] = {
        { 0.0f, 0.0f, 0.0f },
        { 12.0f, 0.0f, 0.0f },
        { 0.0f, 12.0f, 0.0f },
    };
    const uint32_t base = uint32_t(verts.size());
    EditorSurfaceFace face;
    face.normal[2] = 1.0f;
    face.aliasInstanceId = 1u;
    for (int k = 0; k < 3; k++)
    {
        QrVertex q = {};
        q.position[0] = kTriPos[k][0];
        q.position[1] = kTriPos[k][1];
        q.position[2] = kTriPos[k][2];
        q.normal[2] = 1.0f;
        q.packedColor = 0xFFFFFFFFu;
        verts.push_back(q);
        indices.push_back(base + uint32_t(k));
        face.positions.push_back({ { kTriPos[k][0], kTriPos[k][1], kTriPos[k][2] } });
        face.texCoords.push_back({ { 0.0f, 0.0f } });
    }
    faces.push_back(std::move(face));
}

bool VerifyDynamicVsStaticGlowMode(const std::vector<QrVertex> &verts,
                                   const std::vector<uint32_t> &indices,
                                   const std::vector<EditorSurfaceFace> &faces,
                                   const EditorMaterialEmission &emission, bool projector)
{
    EditorScene scene;
    EditorSurface surf;
    surf.textureName = "models/mapobjects/mcity/bioscanner/bioscanner";
    surf.faces = faces;
    scene.surfaces.push_back(std::move(surf));

    EditorMaterialTable mats;
    const int32_t matIdx = mats.Ensure("models/mapobjects/mcity/bioscanner/bioscanner");
    EditorMaterialParams &params = mats.At(size_t(matIdx));
    params.enabled = true;
    params.luma = true;
    params.lightBrightness = 5.08f;
    params.lightProjector = projector;
    params.lightFocusSoft = 20.0f;

    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    settings.modelLights = true;
    settings.dtalModelBudget = 64;
    settings.dtalModelMaxPolys = 8;

    const QrMaterial kFakeMat = QrMaterial(42);
    EditorDtalMaterialLookup lookup;
    lookup.surfaceMaterial = [kFakeMat](const EditorSurface &, const EditorMaterialParams &) {
        return kFakeMat;
    };
    lookup.materialEmission = [emission](QrMaterial) { return emission; };

    EditorDtalBuildResult staticOut;
    BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, staticOut);

    int32_t budget = settings.dtalModelBudget;
    uint64_t nextId = kEditorFirstEmissiveLightUniqueID;
    EditorDynamicMeshDtalRequest req;
    req.settings = &settings;
    req.params = &params;
    req.lightMaterial = kFakeMat;
    req.emission = emission;
    req.vertices = &verts;
    req.indices = &indices;
    req.cluster = 1u;
    req.budgetRemaining = &budget;
    req.nextUniqueId = &nextId;

    std::vector<EditorEmissiveLight> dynamicOut;
    BuildEditorDynamicMeshAreaLights(req, dynamicOut);

    if (!Check(!staticOut.emissiveLights.empty() &&
                   dynamicOut.size() == staticOut.emissiveLights.size(),
               projector ? "directional dynamic mesh DTAL count must match static glow-clipped count"
                         : "non-directional dynamic mesh DTAL count must match static glow-clipped count"))
    {
        return false;
    }
    if (projector && !Check(dynamicOut.size() == 1u,
                            "directional dynamic mesh slit must merge into 1 area light"))
    {
        return false;
    }

    float staticArea = 0.0f;
    float dynamicArea = 0.0f;
    float staticPower = 0.0f;
    float dynamicPower = 0.0f;
    for (size_t i = 0; i < dynamicOut.size(); i++)
    {
        staticArea += staticOut.emissiveLights[i].info.area;
        dynamicArea += dynamicOut[i].info.area;
        staticPower += staticOut.emissiveLights[i].power;
        dynamicPower += dynamicOut[i].power;
        if (!Check(Near(dynamicOut[i].info.meanEmiss, emission.glowMean, 1e-5f),
                   "dynamic mesh DTAL must preserve emission.glowMean after glow clipping"))
        {
            return false;
        }
    }
    return Check(Near(dynamicArea, 1.2f, 1e-3f) && Near(dynamicArea, staticArea, 1e-3f) &&
                     Near(dynamicPower, staticPower, 1e-3f),
                 "dynamic mesh DTAL area/power must match clipped static slit rather than dark housing");
}

bool TestDynamicMeshDtalGlowClippingParity()
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
    std::vector<EditorSurfaceFace> faces;
    // Large dark housing quad (3600 sq units) in non-glow UV region [0, 0.5], degenerate black-UV
    // triangle, and small 4x1 emissive slit quad overlapping glow box [0.80, 0.90] x [0.82, 0.88].
    AppendGlowParityQuad({ 0.0f, 0.0f, 60.0f, 60.0f, 0.0f, 0.0f, 0.0f, 0.5f, 0.5f }, verts,
                         indices, faces);
    AppendGlowParityDegenerateDarkTri(verts, indices, faces);
    AppendGlowParityQuad({ 28.0f, 28.0f, 32.0f, 29.0f, 0.1f, 0.75f, 0.80f, 0.95f, 0.90f }, verts,
                         indices, faces);

    EditorMaterialEmission emission;
    emission.valid = true;
    emission.hasGlow = true;
    emission.glowUvMin[0] = 0.80f;
    emission.glowUvMin[1] = 0.82f;
    emission.glowUvMax[0] = 0.90f;
    emission.glowUvMax[1] = 0.88f;
    emission.glowMean = 0.65f;
    emission.mean = 0.01f;
    emission.meanBase = 0.01f;
    emission.color[0] = 1.0f;
    emission.color[1] = 0.05f;
    emission.color[2] = 0.05f;

    return VerifyDynamicVsStaticGlowMode(verts, indices, faces, emission, true) &&
           VerifyDynamicVsStaticGlowMode(verts, indices, faces, emission, false);
}

struct MaterialDefaultsProbe
{
    int calls = 0;
    std::string lastMaterial;
    EditorTexture defaults;
};

MaterialDefaultsProbe g_materialDefaultsProbe;

bool MockPopulateMaterialDefaults(const EditorAssetSource *assets, const std::string &materialName,
                                  EditorTexture &outDefaults)
{
    (void)assets;
    g_materialDefaultsProbe.calls++;
    g_materialDefaultsProbe.lastMaterial = materialName;
    if (materialName != "materials/doom3/adapter_only")
    {
        return false;
    }
    outDefaults = g_materialDefaultsProbe.defaults;
    return true;
}

bool VerifyStaticDoom3DefaultParams()
{
    EditorSceneRuntime rt;
    EditorTexture tex;
    tex.name = "textures/doom3_wall";
    tex.defaultNormalTexture = "textures/doom3_wall_local";
    tex.defaultHeightTexture = "textures/doom3_wall_h";
    tex.defaultGlossTexture = "textures/doom3_wall_s";
    tex.defaultEmissiveTexture = "textures/doom3_wall_glow";
    tex.isMirrorShader = true;
    rt.scene.textures.push_back(tex);

    const EditorMaterialParams defaults = rt.DefaultMaterialParamsFor("textures/doom3_wall");
    const bool mirrorOk = Check(defaults.mirror, "Doom3 mirror default lost");
    const bool normalOk = Check(defaults.normalTexture == "textures/doom3_wall_local" &&
                                    Near(defaults.bumpScale, 1.0f),
                                "Doom3 normal default lost");
    const bool heightOk = Check(defaults.heightTexture == "textures/doom3_wall_h" &&
                                    Near(defaults.parallaxScale, 0.0f),
                                "Doom3 height default lost");
    const bool glossOk = Check(defaults.glossTexture == "textures/doom3_wall_s" &&
                                   defaults.glossEnabled,
                               "Doom3 gloss default lost");
    const bool emissiveOk = Check(defaults.emissiveTexture == "textures/doom3_wall_glow" &&
                                      defaults.emissiveEnabled,
                                  "Doom3 emissive default lost");
    return mirrorOk && normalOk && heightOk && glossOk && emissiveOk;
}

bool VerifyExternalLightingGatingForDefaults()
{
    EditorSceneRuntime gated;
    EditorTexture emissiveTex;
    emissiveTex.name = "textures/doom3_light";
    emissiveTex.isEmissiveShader = true;
    gated.scene.textures.push_back(emissiveTex);
    EditorTexture fullbrightTex;
    fullbrightTex.name = "textures/quake_fullbright";
    fullbrightTex.fullbright.assign(4u, 255u);
    gated.scene.textures.push_back(fullbrightTex);
    const EditorMaterialParams q1Emissive = gated.DefaultMaterialParamsFor("textures/doom3_light");
    const EditorMaterialParams q1Fullbright =
        gated.DefaultMaterialParamsFor("textures/quake_fullbright");
    gated.scene.usesExternalLightingModel = true;
    const EditorMaterialParams extEmissive = gated.DefaultMaterialParamsFor("textures/doom3_light");
    const EditorMaterialParams extFullbright =
        gated.DefaultMaterialParamsFor("textures/quake_fullbright");
    return Check(!q1Emissive.emissiveEnabled && !q1Fullbright.emissiveEnabled &&
                     extEmissive.emissiveEnabled && extFullbright.emissiveEnabled,
                 "emissive/fullbright defaults must stay gated by external lighting model");
}

bool VerifyAdapterDefaultsPrecedenceAndApply(EditorSceneRuntime &adapterRuntime,
                                             const EditorAssetSource &assets)
{
    EditorTexture tex;
    tex.name = "textures/doom3_wall";
    tex.defaultNormalTexture = "textures/doom3_wall_local";
    tex.isMirrorShader = true;
    adapterRuntime.scene.textures.push_back(tex);
    g_materialDefaultsProbe.calls = 0;
    const EditorMaterialParams fromScene =
        adapterRuntime.DefaultMaterialParamsFor("textures/doom3_wall", &assets);
    if (!Check(g_materialDefaultsProbe.calls == 0 && fromScene.mirror &&
                   fromScene.normalTexture == "textures/doom3_wall_local",
               "scene texture defaults must take precedence over adapter callback"))
    {
        return false;
    }

    const int32_t idx = adapterRuntime.materials.Ensure("materials/doom3/adapter_only");
    EditorMaterialsDocument emptyDoc;
    g_materialDefaultsProbe.calls = 0;
    adapterRuntime.ApplyMaterialsDocuments(emptyDoc, nullptr, nullptr, nullptr, &assets);
    const EditorMaterialParams applied = adapterRuntime.materials.At(size_t(idx));
    return Check(g_materialDefaultsProbe.calls == 1 &&
                     applied.normalTexture == "textures/adapter_n" && applied.glossEnabled &&
                     applied.glossTexture == "textures/adapter_s",
                 "ApplyMaterialsDocuments must use adapter defaults when assets are given");
}

bool VerifyAdapterCallbackMaterialDefaults()
{
    EditorFormatAdapter adapter;
    adapter.populateMaterialDefaults = MockPopulateMaterialDefaults;
    ScopedFormatAdapterGuard guard(adapter);
    g_materialDefaultsProbe = {};
    g_materialDefaultsProbe.defaults.defaultNormalTexture = "textures/adapter_n";
    g_materialDefaultsProbe.defaults.defaultHeightTexture = "textures/adapter_h";
    g_materialDefaultsProbe.defaults.defaultGlossTexture = "textures/adapter_s";
    g_materialDefaultsProbe.defaults.defaultEmissiveTexture = "textures/adapter_glow";

    EditorSceneRuntime adapterRuntime;
    EditorAssetSource assets;
    const EditorMaterialParams withoutAssets =
        adapterRuntime.DefaultMaterialParamsFor("materials/doom3/adapter_only");
    if (!Check(g_materialDefaultsProbe.calls == 0 && withoutAssets.normalTexture.empty(),
               "populateMaterialDefaults must not run without assets"))
    {
        return false;
    }

    const EditorMaterialParams fromAdapter =
        adapterRuntime.DefaultMaterialParamsFor("materials/doom3/adapter_only", &assets);
    const bool adapterMatched =
        g_materialDefaultsProbe.calls == 1 &&
        g_materialDefaultsProbe.lastMaterial == "materials/doom3/adapter_only" &&
        fromAdapter.normalTexture == "textures/adapter_n" &&
        fromAdapter.heightTexture == "textures/adapter_h" &&
        fromAdapter.glossTexture == "textures/adapter_s" && fromAdapter.glossEnabled &&
        fromAdapter.emissiveTexture == "textures/adapter_glow" && fromAdapter.emissiveEnabled;
    return Check(adapterMatched, "populateMaterialDefaults adapter defaults were not applied") &&
           VerifyAdapterDefaultsPrecedenceAndApply(adapterRuntime, assets);
}

bool TestDefaultMaterialParamsDoom3Defaults()
{
    return VerifyStaticDoom3DefaultParams() && VerifyExternalLightingGatingForDefaults() &&
           VerifyAdapterCallbackMaterialDefaults();
}

bool VerifyClearedDefaultsReload()
{
    EditorMaterialEntry clearedEntry;
    clearedEntry.name = "textures/doom3_wall";
    clearedEntry.clearDefaultNormals = true;
    clearedEntry.clearDefaultHeight = true;
    clearedEntry.clearDefaultGloss = true;
    clearedEntry.clearDefaultGlossEnabled = true;
    EditorMaterialsDocument emptyDoc;
    const std::string saved = emptyDoc.WriteMerged({ clearedEntry });
    const bool emitted = saved.find("texture_normals: NONE") != std::string::npos &&
                         saved.find("texture_height: NONE") != std::string::npos &&
                         saved.find("texture_gloss: NONE") != std::string::npos &&
                         saved.find("gloss_enabled: false") != std::string::npos;
    if (!Check(emitted, "cleared Doom3 defaults must emit NONE and gloss_enabled: false"))
    {
        return false;
    }

    EditorMaterialsDocument reloaded;
    EditorMaterialParams params;
    params.normalTexture = "textures/default_n";
    params.heightTexture = "textures/default_h";
    params.glossTexture = "textures/default_s";
    params.glossEnabled = true;
    if (!Check(reloaded.LoadFromText(saved) &&
                   reloaded.ReadMaterial("textures/doom3_wall", params),
               "failed to reload cleared Doom3 defaults"))
    {
        return false;
    }
    return Check(params.normalTexture.empty() && params.heightTexture.empty() &&
                     params.glossTexture.empty() && !params.glossEnabled,
                 "texture_*: NONE and gloss_enabled: false must clear inherited defaults");
}

bool VerifyGlossPayloadAndDisableOverrides()
{
    EditorMaterialsDocument payloadDoc;
    EditorMaterialParams payloadParams;
    payloadParams.glossTexture = "textures/default_s";
    payloadParams.glossEnabled = true;
    const bool payloadOk =
        payloadDoc.LoadFromText(
            "qray_materials:\n  - name: textures/doom3_wall\n"
            "    texture_gloss: NONE\n    roughness_override: 0.4\n") &&
        payloadDoc.ReadMaterial("textures/doom3_wall", payloadParams) &&
        payloadParams.glossTexture.empty() && payloadParams.glossEnabled &&
        Near(payloadParams.roughnessOverride, 0.4f);

    EditorMaterialsDocument disableDoc;
    EditorMaterialParams disabledDefaults;
    disabledDefaults.glossEnabled = true;
    disabledDefaults.glossTexture = "textures/default_s";
    const bool disableOk =
        disableDoc.LoadFromText(
            "qray_materials:\n  - name: textures/doom3_wall\n    gloss_enabled: false\n") &&
        disableDoc.ReadMaterial("textures/doom3_wall", disabledDefaults) &&
        !disabledDefaults.glossEnabled && disabledDefaults.glossTexture == "textures/default_s";

    return Check(payloadOk, "gloss payload must keep glossEnabled active after NONE") &&
           Check(disableOk, "gloss_enabled: false must disable default glossEnabled");
}

bool VerifyGlossNoneAndTogglePrecedence()
{
    EditorMaterialsDocument legacyNoneDoc;
    EditorMaterialParams glossOnlyNone;
    glossOnlyNone.glossTexture = "textures/default_s";
    glossOnlyNone.glossEnabled = true;
    const bool noneOk =
        legacyNoneDoc.LoadFromText(
            "qray_materials:\n  - name: textures/doom3_wall\n    texture_gloss: NONE\n") &&
        legacyNoneDoc.ReadMaterial("textures/doom3_wall", glossOnlyNone) &&
        glossOnlyNone.glossTexture.empty() && !glossOnlyNone.glossEnabled;

    EditorMaterialsDocument explicitGlossDoc;
    EditorMaterialParams explicitGloss;
    explicitGloss.glossEnabled = true;
    const bool explicitOk =
        explicitGlossDoc.LoadFromText(
            "qray_materials:\n  - name: textures/doom3_wall\n"
            "    texture_gloss: NONE\n    gloss_enabled: true\n") &&
        explicitGlossDoc.ReadMaterial("textures/doom3_wall", explicitGloss) &&
        explicitGloss.glossTexture.empty() && explicitGloss.glossEnabled;

    return Check(noneOk, "texture_gloss: NONE must disable default glossEnabled") &&
           Check(explicitOk, "explicit gloss_enabled: true must win over texture_gloss: NONE") &&
           VerifyGlossPayloadAndDisableOverrides();
}

bool VerifyYamlClearDedupeAndExplicitTextures()
{
    EditorMaterialEntry dedupeEntry;
    dedupeEntry.name = "textures/doom3_wall";
    dedupeEntry.params.glossEnabled = false;
    dedupeEntry.params.roughnessOverride = 0.5f;
    dedupeEntry.clearDefaultGlossEnabled = true;
    EditorMaterialsDocument emptyDoc;
    const std::string dedupeText = emptyDoc.WriteMerged({ dedupeEntry });
    const size_t firstPos = dedupeText.find("gloss_enabled: false");
    const size_t secondPos = firstPos == std::string::npos
                                 ? std::string::npos
                                 : dedupeText.find("gloss_enabled: false", firstPos + 1);
    const bool dedupeOk = firstPos != std::string::npos && secondPos == std::string::npos;

    EditorMaterialEntry explicitEntry;
    explicitEntry.name = "textures/doom3_wall";
    explicitEntry.params.normalTexture = "textures/custom_n";
    explicitEntry.params.heightTexture = "textures/custom_h";
    explicitEntry.params.glossTexture = "textures/custom_s";
    explicitEntry.params.glossEnabled = true;
    explicitEntry.clearDefaultNormals = true;
    explicitEntry.clearDefaultHeight = true;
    explicitEntry.clearDefaultGloss = true;
    explicitEntry.clearDefaultGlossEnabled = true;
    const std::string explicitText = emptyDoc.WriteMerged({ explicitEntry });
    const bool explicitOk =
        explicitText.find("texture_normals: textures/custom_n") != std::string::npos &&
        explicitText.find("texture_height: textures/custom_h") != std::string::npos &&
        explicitText.find("texture_gloss: textures/custom_s") != std::string::npos &&
        explicitText.find("texture_normals: NONE") == std::string::npos &&
        explicitText.find("texture_height: NONE") == std::string::npos &&
        explicitText.find("texture_gloss: NONE") == std::string::npos &&
        explicitText.find("gloss_enabled: false") == std::string::npos;

    return Check(dedupeOk, "gloss_enabled: false must not be duplicated") &&
           Check(explicitOk, "explicit textures must not emit NONE when clear flags are set");
}

bool VerifyRuntimeDefaultsClearRoundTrip()
{
    EditorSceneRuntime rt;
    EditorTexture defaultTex;
    defaultTex.name = "textures/doom3_wall";
    defaultTex.defaultNormalTexture = "textures/default_n";
    defaultTex.defaultHeightTexture = "textures/default_h";
    defaultTex.defaultGlossTexture = "textures/default_s";
    rt.scene.textures.push_back(defaultTex);
    const EditorMaterialParams sceneDefaults = rt.DefaultMaterialParamsFor("textures/doom3_wall");
    const EditorMaterialParams edited;
    EditorMaterialEntry entry;
    entry.name = "textures/doom3_wall";
    entry.params = edited;
    entry.clearDefaultNormals = !sceneDefaults.normalTexture.empty() && edited.normalTexture.empty();
    entry.clearDefaultHeight = !sceneDefaults.heightTexture.empty() && edited.heightTexture.empty();
    entry.clearDefaultGloss = !sceneDefaults.glossTexture.empty() && edited.glossTexture.empty();
    entry.clearDefaultGlossEnabled = sceneDefaults.glossEnabled && !edited.glossEnabled;

    EditorMaterialsDocument emptyDoc;
    EditorMaterialsDocument roundTripDoc;
    EditorMaterialParams reloaded = sceneDefaults;
    const bool ok = roundTripDoc.LoadFromText(emptyDoc.WriteMerged({ entry })) &&
                    roundTripDoc.ReadMaterial("textures/doom3_wall", reloaded) &&
                    reloaded.normalTexture.empty() && reloaded.heightTexture.empty() &&
                    reloaded.glossTexture.empty() && !reloaded.glossEnabled;
    return Check(ok, "Doom3 default clearing save/read round-trip failed");
}

bool TestDefaultMaterialDefaultsYamlRoundTrip()
{
    return VerifyClearedDefaultsReload() && VerifyGlossNoneAndTogglePrecedence() &&
           VerifyYamlClearDedupeAndExplicitTextures() && VerifyRuntimeDefaultsClearRoundTrip();
}

bool TestColoredGlossTextureSamplesMaxRgb()
{
    EditorScene scene;
    EditorTexture albedo;
    albedo.name = "m_colored_albedo";
    albedo.width = 4u;
    albedo.height = 4u;
    albedo.rgba.assign(16u * 4u, 200u);
    scene.textures.push_back(std::move(albedo));

    EditorTexture gloss;
    gloss.name = "m_colored_gloss";
    gloss.width = 4u;
    gloss.height = 4u;
    gloss.rgba.resize(16u * 4u);
    for (uint32_t y = 0; y < 4u; ++y)
    {
        for (uint32_t x = 0; x < 4u; ++x)
        {
            const size_t px = (size_t(y) * 4u + x) * 4u;
            gloss.rgba[px + 0u] = 0u;
            gloss.rgba[px + 1u] = y < 2u ? 255u : 0u;
            gloss.rgba[px + 2u] = y < 2u ? 0u : 255u;
            gloss.rgba[px + 3u] = 255u;
        }
    }
    scene.textures.push_back(std::move(gloss));

    const auto resolve = [](const std::string &n) -> int32_t {
        if (n == "m_colored_albedo")
        {
            return 0;
        }
        return (n == "m_colored_gloss") ? 1 : -1;
    };

    EditorMaterialParams params;
    params.glossEnabled = true;
    params.glossTexture = "m_colored_gloss";
    params.metalnessFactor = 1.0f;

    EditorMaterialBakes bakes;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11 };
    bakes.BeginPass();
    g_lastBakedRme.clear();
    const QrMaterial baked =
        bakes.Get(dummyInstance, "m_colored_albedo", params, scene, pool, resolve);
    bakes.EndPass(dummyInstance);
    bakes.Destroy(dummyInstance);

    bool pixelsOk = baked != QR_NO_MATERIAL && g_lastBakedRme.size() == 16u * 4u;
    if (pixelsOk)
    {
        for (size_t p = 0; p < 16u; ++p)
        {
            pixelsOk = pixelsOk && g_lastBakedRme[p * 4u + 0u] <= 1u &&
                       g_lastBakedRme[p * 4u + 1u] >= 254u;
        }
    }
    return Check(pixelsOk, "colored texture_gloss must sample max(R,G,B) like Doom 3 specular maps");
}

int32_t ResolveEmbeddedMaskTestTexture(const std::string &name)
{
    if (name == "m_orig")
    {
        return 0;
    }
    if (name == "m_base")
    {
        return 1;
    }
    if (name == "m_default_gloss")
    {
        return 2;
    }
    return (name == "m_norm") ? 3 : -1;
}

bool TestDefaultGlossSuppressesEmbeddedPbrMasks()
{
    auto makeTex = [](const char *name) {
        EditorTexture tex;
        tex.name = name;
        tex.width = 4u;
        tex.height = 4u;
        tex.rgba.assign(16u * 4u, 120u);
        return tex;
    };

    EditorScene scene;
    scene.textures.push_back(makeTex("m_orig"));
    EditorTexture base = makeTex("m_base");
    base.defaultGlossTexture = "m_default_gloss";
    base.roughnessMask.assign(16u, 16u);
    base.metallicMask.assign(16u, 32u);
    scene.textures.push_back(std::move(base));
    scene.textures.push_back(makeTex("m_default_gloss"));
    EditorTexture normal = makeTex("m_norm");
    for (size_t i = 0; i < 16u; ++i)
    {
        normal.rgba[i * 4u + 2u] = 255u;
    }
    scene.textures.push_back(std::move(normal));

    EditorMaterialParams params;
    params.baseTexture = "m_base";
    params.normalTexture = "m_norm";
    params.roughnessOverride = -1.0f;
    params.metalnessFactor = 0.0f;
    params.glossEnabled = false;

    EditorMaterialBakes bakes;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(1));
    const std::vector<QrMaterial> pool = { 10, 11, 12, 13 };
    bakes.BeginPass();
    g_lastBakedRme.clear();
    const QrMaterial baked = bakes.Get(dummyInstance, "m_orig", params, scene, pool,
                                       ResolveEmbeddedMaskTestTexture);
    bakes.EndPass(dummyInstance);
    bakes.Destroy(dummyInstance);
    const bool suppressed = baked != QR_NO_MATERIAL && g_lastBakedRme.size() == 16u * 4u &&
                            g_lastBakedRme[0] >= 200u && g_lastBakedRme[1] == 0u;

    EditorTexture poolTex;
    poolTex.name = "pool_default_gloss";
    poolTex.width = 2u;
    poolTex.height = 2u;
    poolTex.rgba.assign(16u, 200u);
    poolTex.roughnessMask.assign(4u, 16u);
    poolTex.metallicMask.assign(4u, 32u);
    poolTex.fullbright.assign(4u, 255u);
    poolTex.defaultGlossTexture = "textures/default_s";
    QrMaterial outMat = QR_NO_MATERIAL;
    EditorMaterialEmission outEm;
    g_lastBakedRme.clear();
    const bool poolCreated =
        EditorSceneRuntime::CreatePoolMaterial(dummyInstance, poolTex, outMat, outEm);
    const bool fullbrightKept = poolCreated && g_lastBakedRme.size() == 16u &&
                                g_lastBakedRme[0] == 204u && g_lastBakedRme[1] == 0u &&
                                g_lastBakedRme[2] == 255u;

    poolTex.fullbright.clear();
    g_lastBakedRme.clear();
    const bool masksSkipped =
        EditorSceneRuntime::CreatePoolMaterial(dummyInstance, poolTex, outMat, outEm) &&
        g_lastBakedRme.empty();

    return Check(suppressed,
                 "defaultGlossTexture must suppress embedded PBR masks during material bake") &&
           Check(fullbrightKept,
                 "CreatePoolMaterial must keep fullbright while skipping embedded masks") &&
           Check(masksSkipped,
                 "CreatePoolMaterial must skip embedded masks when defaultGlossTexture is set");
}

struct ExternalImageProbe
{
    int calls = 0;
};

ExternalImageProbe g_externalImageProbe;

bool MockLoadDoom3ExternalImage(const EditorAssetSource *assets, const std::string &requestedPath,
                                std::vector<uint8_t> &outRgba, uint32_t &outWidth,
                                uint32_t &outHeight, std::string &outResolvedPath)
{
    (void)assets;
    g_externalImageProbe.calls++;
    if (requestedPath != "textures/doom3_base" && requestedPath != "textures/doom3_gloss" &&
        requestedPath != "textures/doom3_height")
    {
        return false;
    }
    outWidth = 2u;
    outHeight = 2u;
    outRgba.assign(16u, 180u);
    outResolvedPath = requestedPath;
    return true;
}

bool IsDeferredPoolSlotPending(const EditorSceneRuntime &rt, int32_t idx)
{
    return idx >= 0 && size_t(idx) < rt.scene.textures.size() &&
           size_t(idx) < rt.textureMaterials.size() &&
           rt.scene.textures[size_t(idx)].gpuPoolDeferred &&
           rt.textureMaterials[size_t(idx)] == QR_NO_MATERIAL;
}

bool IsDeferredPoolSlotMaterialized(const EditorSceneRuntime &rt, int32_t idx)
{
    return idx >= 0 && size_t(idx) < rt.scene.textures.size() &&
           size_t(idx) < rt.textureMaterials.size() &&
           !rt.scene.textures[size_t(idx)].gpuPoolDeferred &&
           rt.textureMaterials[size_t(idx)] != QR_NO_MATERIAL;
}

bool VerifyDeferredPoolLazyAndRecreate(QrInstance instance, const EditorAssetSource &assets)
{
    EditorSceneRuntime rt;
    g_externalImageProbe.calls = 0;
    const uint32_t createsBefore = g_testBakeCreateCount;

    const int32_t baseIdx = rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_base", false);
    const bool deferredOk = baseIdx == 0 && IsDeferredPoolSlotPending(rt, baseIdx) &&
                            g_testBakeCreateCount == createsBefore &&
                            g_externalImageProbe.calls == 1;
    if (!Check(deferredOk, "ResolveOrLoadTexture(false) must defer GPU pool material creation"))
    {
        return false;
    }

    const bool stayDeferred = rt.RecreatePoolAndSkyMaterials(instance, assets) &&
                              IsDeferredPoolSlotPending(rt, baseIdx) &&
                              g_testBakeCreateCount == createsBefore;
    if (!Check(stayDeferred,
               "RecreatePoolAndSkyMaterials must keep deferred pool textures unmaterialized"))
    {
        return false;
    }

    const uint32_t beforeLazy = g_testBakeCreateCount;
    const int32_t existing = rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_base", true);
    const bool lazyOk = existing == baseIdx && IsDeferredPoolSlotMaterialized(rt, baseIdx) &&
                        g_testBakeCreateCount == beforeLazy + 1u && g_externalImageProbe.calls == 1;
    if (!Check(lazyOk, "ResolveOrLoadTexture(true) must lazily materialize deferred texture"))
    {
        return false;
    }

    const uint32_t beforeRepeat = g_testBakeCreateCount;
    rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_base", true);
    return Check(g_testBakeCreateCount == beforeRepeat,
                 "materialized pool texture must not be recreated on repeated resolve");
}

bool VerifyDeferredPoolRestoreWithMixedSlots(QrInstance instance, const EditorAssetSource &assets)
{
    EditorSceneRuntime rt;
    rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_base", true);
    const int32_t glossIdx =
        rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_gloss", false);
    if (!Check(glossIdx == 1 && IsDeferredPoolSlotPending(rt, glossIdx),
               "second deferred texture must remain pending"))
    {
        return false;
    }

    const uint32_t beforeGloss = g_testBakeCreateCount;
    const bool defaultMatOk =
        rt.ResolveOrLoadTexture(instance, assets, "textures/doom3_gloss") == glossIdx &&
        IsDeferredPoolSlotMaterialized(rt, glossIdx) && g_testBakeCreateCount == beforeGloss + 1u;
    if (!Check(defaultMatOk,
               "default ResolveOrLoadTexture must lazily materialize deferred texture"))
    {
        return false;
    }

    const QrInstance instance2 = reinterpret_cast<QrInstance>(uintptr_t(2));
    const int32_t extraIdx =
        rt.ResolveOrLoadTexture(instance2, assets, "textures/doom3_height", false);
    const uint32_t beforeRestore = g_testBakeCreateCount;
    const bool restoreOk = extraIdx == 2 && rt.RecreatePoolAndSkyMaterials(instance2, assets) &&
                           IsDeferredPoolSlotMaterialized(rt, 0) &&
                           IsDeferredPoolSlotMaterialized(rt, 1) &&
                           IsDeferredPoolSlotPending(rt, 2) &&
                           g_testBakeCreateCount == beforeRestore + 2u;
    if (!Check(restoreOk,
               "RecreatePoolAndSkyMaterials must recreate materialized and skip deferred slots"))
    {
        return false;
    }

    const uint32_t beforeHeight = g_testBakeCreateCount;
    return Check(rt.ResolveOrLoadTexture(instance2, assets, "textures/doom3_height", true) ==
                         extraIdx &&
                     IsDeferredPoolSlotMaterialized(rt, extraIdx) &&
                     g_testBakeCreateCount == beforeHeight + 1u,
                 "deferred texture must lazily materialize after pool restore");
}

bool VerifyDeferredPoolFallbackCallers(QrInstance instance, const EditorAssetSource &assets)
{
    EditorSceneRuntime surfaceRt;
    const int32_t surfaceTexIdx =
        surfaceRt.ResolveOrLoadTexture(instance, assets, "textures/doom3_base", false);
    EditorSurface surface;
    surface.textureName = "textures/doom3_base";
    surface.texture = surfaceTexIdx;
    const EditorMaterialParams surfaceParams;
    const QrMaterial surfaceMat = surfaceRt.SurfaceMaterialWithOverride(
        instance, assets, surface, surfaceParams, QrMaterial(999u));
    const bool surfaceFallbackOk =
        surfaceTexIdx == 0 && surfaceMat != QR_NO_MATERIAL && surfaceMat != QrMaterial(999u) &&
        !surfaceRt.scene.textures[0].gpuPoolDeferred;

    EditorSceneRuntime dynamicRt;
    dynamicRt.ResolveDynamicMaterial(instance, assets, "textures/doom3_base", nullptr, nullptr);
    const bool dynamicFallbackOk = !dynamicRt.scene.textures.empty() &&
                                   dynamicRt.scene.textures[0].name == "textures/doom3_base" &&
                                   !dynamicRt.scene.textures[0].gpuPoolDeferred &&
                                   dynamicRt.textureMaterials.size() == 1u &&
                                   dynamicRt.textureMaterials[0] != QR_NO_MATERIAL;

    EditorSceneRuntime decoRt;
    const EditorMaterialParams decoParams;
    const QrMaterial decoMat = decoRt.ResolveDynamicDecorationMaterial(
        instance, assets, "textures/doom3_base", decoParams, QrMaterial(999u));
    const bool decoFallbackOk = decoMat != QR_NO_MATERIAL && decoMat != QrMaterial(999u) &&
                                !decoRt.scene.textures.empty() &&
                                !decoRt.scene.textures[0].gpuPoolDeferred;

    return Check(surfaceFallbackOk, "SurfaceMaterialWithOverride must materialize fallback") &&
           Check(dynamicFallbackOk, "ResolveDynamicMaterial must materialize fallback") &&
           Check(decoFallbackOk, "ResolveDynamicDecorationMaterial must materialize fallback");
}

bool TestDeferredGpuPoolMaterialLifecycle()
{
    EditorFormatAdapter adapter;
    adapter.loadExternalImageRgba = MockLoadDoom3ExternalImage;
    ScopedFormatAdapterGuard guard(adapter);

    EditorAssetSource assets;
    const QrInstance instance = reinterpret_cast<QrInstance>(uintptr_t(1));
    return VerifyDeferredPoolLazyAndRecreate(instance, assets) &&
           VerifyDeferredPoolRestoreWithMixedSlots(instance, assets) &&
           VerifyDeferredPoolFallbackCallers(instance, assets);
}

bool TestChromePassThroughOnlyForAuthoredGlossSignals()
{
    const auto applyOpaque = [](const EditorMaterialParams &params) {
        QrGeometryUploadInfo upload = {};
        ApplyEditorMaterial(params, QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE, upload);
        return upload;
    };
    const auto isChrome = [](const QrGeometryUploadInfo &upload) {
        return upload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR &&
               (upload.flags & QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT) != 0u;
    };

    EditorMaterialParams dielectric;
    dielectric.glossEnabled = true;
    dielectric.glossTexture = "textures/base_wall/skpanelt_s";
    dielectric.metalnessFactor = 0.0f;
    dielectric.roughnessOverride = -1.0f;
    const QrGeometryUploadInfo dielectricUpload = applyOpaque(dielectric);
    bool ok = Check(dielectricUpload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE &&
                        (dielectricUpload.flags &
                         QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT) == 0u,
                    "default dielectric glossTexture must stay OPAQUE without chrome flags");

    EditorMaterialParams mirror = dielectric;
    mirror.mirror = true;
    ok = ok && Check(isChrome(applyOpaque(mirror)),
                     "mirror material must remain chrome-capable");

    EditorMaterialParams mirrorRoughness = dielectric;
    mirrorRoughness.roughnessOverride = 0.01f;
    ok = ok && Check(isChrome(applyOpaque(mirrorRoughness)),
                     "roughnessOverride < 0.02 must remain chrome-capable");

    EditorMaterialParams colorGloss;
    colorGloss.glossEnabled = true;
    colorGloss.hasColorGloss = true;
    colorGloss.glossBlocks.emplace_back();
    ok = ok && Check(isChrome(applyOpaque(colorGloss)),
                     "color-gloss blocks must remain chrome-capable");

    EditorMaterialParams metallicGloss = dielectric;
    metallicGloss.metalnessFactor = 0.5f;
    ok = ok && Check(isChrome(applyOpaque(metallicGloss)),
                     "glossTexture with metalnessFactor > 0 must remain chrome-capable");

    EditorMaterialParams disabledMetallicGloss = metallicGloss;
    disabledMetallicGloss.glossEnabled = false;
    const QrGeometryUploadInfo disabledUpload = applyOpaque(disabledMetallicGloss);
    ok = ok && Check(disabledUpload.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE &&
                         (disabledUpload.flags &
                          QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT) == 0u,
                     "glossEnabled=false must disable chrome promotion");

    return ok;
}

bool TestConfigureEntityEffectsWatchPathsLoadsAndClears()
{
    const std::filesystem::path tempRoot =
        std::filesystem::temp_directory_path() / "qray_entity_fx_watch_paths_test";
    struct TempCleanupGuard
    {
        const std::filesystem::path &root;
        ~TempCleanupGuard()
        {
            std::error_code ec;
            std::filesystem::remove_all(root, ec);
        }
    } guard{ tempRoot };

    std::error_code ec;
    std::filesystem::remove_all(tempRoot, ec);
    std::filesystem::create_directories(tempRoot, ec);

    const auto makeDoc = [](const char *name, const char *match) {
        qray::fx::EntityEffectsDocument doc;
        qray::fx::EffectBinding binding;
        binding.name = name;
        binding.matchType = qray::fx::EffectMatchType::Classname;
        binding.match = match;
        binding.enabled = true;
        binding.slots.push_back(
            qray::fx::MakeDefaultEffectSlot(qray::fx::EffectSlotType::GpuParticles));
        doc.bindings.push_back(std::move(binding));
        return doc;
    };

    const std::filesystem::path basePath = tempRoot / "base_effects.yaml";
    const std::filesystem::path activePath = tempRoot / "active_effects.yaml";
    {
        std::ofstream baseFile(basePath, std::ios::binary);
        baseFile << qray::fx::FormatEntityEffectsYaml(makeDoc("rocket_base", "rocket"));
        std::ofstream activeFile(activePath, std::ios::binary);
        activeFile << qray::fx::FormatEntityEffectsYaml(makeDoc("grenade_override", "grenade"));
    }

    EditorSceneRuntime rt;
    rt.ConfigureEntityEffectsWatchPaths(activePath.string(), basePath.string());
    const bool loadedOk =
        Check(rt.entityEffectsRuntime.Document().bindings.size() == 2u &&
                  rt.entityEffectsRuntime.HasActiveBindings(),
              "ConfigureEntityEffectsWatchPaths must load and merge base/active YAML immediately");

    rt.ConfigureEntityEffectsWatchPaths("", "");
    const bool clearedOk =
        Check(rt.entityEffectsRuntime.Document().bindings.empty() &&
                  !rt.entityEffectsRuntime.HasActiveBindings(),
              "ConfigureEntityEffectsWatchPaths with empty paths must clear loaded bindings");

    return loadedOk && clearedOk;
}

bool TestFinalizeEditorGlowUniformity()
{
    const uint32_t w = 8u;
    const uint32_t h = 8u;
    std::vector<uint8_t> rme(size_t(w) * size_t(h) * 4u, 0u);

    EditorMaterialEmission uniformEm;
    uniformEm.valid = true;
    uniformEm.uniform = true;
    FinalizeEditorGlowUniformity(rme.data(), w, h, uniformEm);
    if (!Check(uniformEm.glowUniform, "uniform emission must set glowUniform=true"))
    {
        return false;
    }

    for (uint32_t y = 2u; y <= 5u; y++)
    {
        for (uint32_t x = 2u; x <= 5u; x++)
        {
            rme[(size_t(y) * w + x) * 4u + 2u] = 200u;
        }
    }
    EditorMaterialEmission solidBox;
    solidBox.valid = true;
    solidBox.mean = (16.0f / 64.0f) * (200.0f / 255.0f);
    solidBox.meanBase = solidBox.mean;
    FinalizeEditorGlowExtents(2, 2, 5, 5, w, h, solidBox);
    FinalizeEditorGlowUniformity(rme.data(), w, h, solidBox);
    if (!Check(solidBox.hasGlow && solidBox.glowUniform,
               "solid glow box must set glowUniform=true"))
    {
        return false;
    }

    for (uint32_t y = 2u; y <= 3u; y++)
    {
        for (uint32_t x = 2u; x <= 5u; x++)
        {
            rme[(size_t(y) * w + x) * 4u + 2u] = 0u;
        }
    }
    EditorMaterialEmission sparseBox = solidBox;
    FinalizeEditorGlowUniformity(rme.data(), w, h, sparseBox);
    if (!Check(!sparseBox.glowUniform, "sparse glow box must keep glowUniform=false"))
    {
        return false;
    }

    for (uint32_t y = 2u; y <= 5u; y++)
    {
        for (uint32_t x = 2u; x <= 5u; x++)
        {
            rme[(size_t(y) * w + x) * 4u + 2u] = ((x + y) % 2u == 0u) ? 40u : 240u;
        }
    }
    EditorMaterialEmission noisyBox = solidBox;
    FinalizeEditorGlowUniformity(rme.data(), w, h, noisyBox);
    if (!Check(!noisyBox.glowUniform, "high-variance glow box must keep glowUniform=false"))
    {
        return false;
    }

    std::vector<uint8_t> fullRme(size_t(w) * size_t(h) * 4u, 0u);
    for (size_t p = 0; p < size_t(w) * size_t(h); p++)
    {
        fullRme[p * 4u + 2u] = 180u;
    }
    EditorMaterialEmission fullUniform;
    fullUniform.valid = true;
    fullUniform.mean = 180.0f / 255.0f;
    fullUniform.meanBase = fullUniform.mean;
    FinalizeEditorGlowExtents(0, 0, int(w) - 1, int(h) - 1, w, h, fullUniform);
    FinalizeEditorGlowUniformity(fullRme.data(), w, h, fullUniform);
    return Check(!fullUniform.hasGlow && fullUniform.glowUniform,
                 "full uniform non-flagged RME must set glowUniform=true");
}

bool TestUniformGlowUnbindingAndEnergyPreservation()
{
    std::vector<QrVertex> verts;
    std::vector<uint32_t> indices;
    std::vector<EditorSurfaceFace> faces;
    AppendGlowParityQuad({ 0.0f, 0.0f, 20.0f, 20.0f, 0.0f, 0.0f, 0.0f, 1.0f, 1.0f }, verts,
                         indices, faces);

    EditorScene scene;
    EditorSurface surf;
    surf.textureName = "textures/uniform_glow_test";
    surf.faces = faces;
    scene.surfaces.push_back(std::move(surf));

    EditorMaterialTable mats;
    const int32_t matIdx = mats.Ensure("textures/uniform_glow_test");
    EditorMaterialParams &params = mats.At(size_t(matIdx));
    params.enabled = true;
    params.luma = true;
    params.lightBrightness = 2.0f;

    EditorRenderSettings settings;
    settings.truelight = 1.0f;
    settings.modelLights = true;
    settings.dtalModelBudget = 32;
    settings.dtalModelMaxPolys = 8;

    EditorMaterialEmission uniformEm;
    uniformEm.valid = true;
    uniformEm.hasGlow = true;
    uniformEm.glowUniform = true;
    uniformEm.glowUvMin[0] = 0.25f;
    uniformEm.glowUvMin[1] = 0.25f;
    uniformEm.glowUvMax[0] = 0.75f;
    uniformEm.glowUvMax[1] = 0.75f;
    uniformEm.glowMean = 0.8f;
    uniformEm.mean = 0.2f;
    uniformEm.meanBase = 0.2f;
    uniformEm.color[0] = 1.0f;
    uniformEm.color[1] = 0.5f;
    uniformEm.color[2] = 0.25f;

    EditorMaterialEmission heteroEm = uniformEm;
    heteroEm.glowUniform = false;

    const QrMaterial kFakeMat = QrMaterial(77);
    auto runStatic = [&](const EditorMaterialEmission &em, bool projector, bool shafts,
                         EditorDtalBuildResult &out) {
        params.lightProjector = projector;
        params.lightShafts = shafts;
        EditorDtalMaterialLookup lookup;
        lookup.surfaceMaterial = [kFakeMat](const EditorSurface &, const EditorMaterialParams &) {
            return kFakeMat;
        };
        lookup.materialEmission = [em](QrMaterial) { return em; };
        BuildEditorSceneEmissiveLights(scene, mats, settings, lookup, out);
    };

    EditorDtalBuildResult unbindRes;
    EditorDtalBuildResult heteroRes;
    EditorDtalBuildResult projRes;
    EditorDtalBuildResult shaftRes;
    runStatic(uniformEm, false, false, unbindRes);
    runStatic(heteroEm, false, false, heteroRes);
    runStatic(uniformEm, true, false, projRes);
    runStatic(uniformEm, false, true, shaftRes);

    if (!Check(unbindRes.emissiveLights.size() == 1u &&
                   unbindRes.emissiveLights[0].info.material == QR_NO_MATERIAL &&
                   Near(unbindRes.emissiveLights[0].info.meanEmiss, uniformEm.glowMean, 1e-5f),
               "uniform glow box must unbind material to QR_NO_MATERIAL and keep glowMean"))
    {
        return false;
    }
    const auto energy = [](const EditorEmissiveLight &l) {
        const float *c = l.info.color.data;
        return l.info.area * l.info.meanEmiss * (c[0] + c[1] + c[2]);
    };
    if (!Check(heteroRes.emissiveLights.size() == 1u &&
                   heteroRes.emissiveLights[0].info.material == kFakeMat &&
                   Near(energy(unbindRes.emissiveLights[0]), energy(heteroRes.emissiveLights[0]),
                        1e-3f),
               "heterogeneous mask must keep material and match uniform glow energy"))
    {
        return false;
    }
    if (!Check(projRes.emissiveLights.size() == 1u &&
                   projRes.emissiveLights[0].info.material == kFakeMat &&
                   shaftRes.emissiveLights.size() == 1u &&
                   shaftRes.emissiveLights[0].info.material == kFakeMat,
               "projectors and light-shaft lights must keep their material handle"))
    {
        return false;
    }

    params.lightProjector = false;
    params.lightShafts = false;
    int32_t budget = 32;
    uint64_t nextId = kEditorFirstEmissiveLightUniqueID;
    EditorDynamicMeshDtalRequest req;
    req.settings = &settings;
    req.params = &params;
    req.lightMaterial = kFakeMat;
    req.emission = uniformEm;
    req.vertices = &verts;
    req.indices = &indices;
    req.budgetRemaining = &budget;
    req.nextUniqueId = &nextId;
    std::vector<EditorEmissiveLight> dynOut;
    BuildEditorDynamicMeshAreaLights(req, dynOut);
    return Check(!dynOut.empty() && dynOut[0].info.material == QR_NO_MATERIAL &&
                     Near(dynOut[0].info.meanEmiss, uniformEm.glowMean, 1e-5f),
                 "dynamic mesh DTAL must unbind uniform glow material while keeping glowMean");
}

EditorEmissiveLight MakeUnitQuadEmissiveLight(uint64_t uniqueID, float cxUnits, float cyUnits,
                                              float colorR, float meanEmiss, float projector)
{
    EditorEmissiveLight entry = {};
    entry.info.uniqueID = uniqueID;
    entry.info.color = { colorR, colorR * 0.5f, colorR * 0.25f };
    entry.info.A = { 8.0f, 0.0f, 0.0f };
    entry.info.B = { 0.0f, 8.0f, 0.0f };
    entry.info.C = { cxUnits, cyUnits, 40.0f };
    entry.info.normal = { 0.0f, 0.0f, 1.0f };
    entry.info.numVerts = 4;
    entry.info.uvVerts[0] = { 0.0f, 0.0f };
    entry.info.uvVerts[1] = { 1.0f, 0.0f };
    entry.info.uvVerts[2] = { 1.0f, 1.0f };
    entry.info.uvVerts[3] = { 0.0f, 1.0f };
    entry.info.area = 64.0f;
    entry.info.meanEmiss = meanEmiss;
    entry.info.material = QR_NO_MATERIAL;
    entry.info.projector = projector;
    entry.cluster = 1u;
    return entry;
}

std::vector<EditorEmissiveLight> MakePreparedBatchGroupingTestLights(uint64_t expectedMinId)
{
    std::vector<EditorEmissiveLight> lights;
    for (int i = 0; i < 12; i++)
    {
        const int gridCol = i % 4;
        const int gridRow = i / 4;
        const float cx = static_cast<float>(gridCol) * 8.0f;
        const float cy = static_cast<float>(gridRow) * 8.0f;
        // Alternate (color, meanEmiss) pairs that share identical effective radiance (4.0).
        const float meanEmiss = (i % 2 == 0) ? 0.5f : 1.0f;
        const float colorR = 4.0f / meanEmiss;
        lights.push_back(
            MakeUnitQuadEmissiveLight(expectedMinId + uint64_t(i), cx, cy, colorR, meanEmiss, 0.0f));
    }
    lights.push_back(MakeUnitQuadEmissiveLight(expectedMinId + 50u, 600.0f, 0.0f, 4.0f, 1.0f, 0.0f));
    lights.push_back(MakeUnitQuadEmissiveLight(expectedMinId + 51u, 0.0f, 0.0f, 4.0f, 1.0f, 1.0f));
    return lights;
}

bool VerifyPreparedBatchGroupMetadata(const EditorPreparedEmissiveBatch &batch,
                                      uint64_t expectedMinId)
{
    if (!Check(batch.groups.size() == 1u && batch.members.size() == 12u &&
                   batch.singletons.size() == 2u && batch.animatedIndices.empty(),
               "12 nearby compatible lights must pack into 1 group, distant+projector stay singletons"))
    {
        return false;
    }

    const QrDtalGroupUploadInfo &grp = batch.groups[0];
    return Check(grp.memberCount == 12u && grp.uniqueID == expectedMinId &&
                     Near(grp.reach, 0.0f, 1e-6f) && grp.boundsRadius <= 0.65f,
                 "DTAL group metadata must preserve min uniqueID, reach==0, and boundsRadius<=0.65m");
}

bool VerifyPreparedBatchAliasProbabilities(const EditorPreparedEmissiveBatch &batch)
{
    const QrDtalGroupUploadInfo &grp = batch.groups[0];
    float probSum = 0.0f;
    for (uint32_t i = 0; i < grp.memberCount; i++)
    {
        const QrDtalMemberUpload &m = batch.members[grp.memberBase + i];
        probSum += m.marginalProb;
        if (!Check(m.prob >= 0.0f && m.prob <= 1.0f && m.aliasIndex < grp.memberCount,
                   "DTAL alias entry must have 0<=prob<=1 and aliasIndex<memberCount"))
        {
            return false;
        }
    }
    return Check(Near(probSum, 1.0f, 1e-4f), "DTAL marginalProb values must sum to 1");
}

bool VerifyPreparedBatchRuntimeUploadCaching(const std::vector<EditorEmissiveLight> &lights)
{
    g_recordedDtalUploads = {};
    EditorSceneRuntime rt;
    rt.settings.dtalMaxGroups = 64;
    rt.emissiveLights = lights;
    const auto fakeInstance = reinterpret_cast<QrInstance>(uintptr_t(0x1));
    if (rt.UploadEmissiveLights(fakeInstance, 0.0f) != QR_SUCCESS)
    {
        return false;
    }
    const QrDtalMemberUpload *firstMembers = g_recordedDtalUploads.lastMembersPtr;
    const QrTexturedAreaLightUploadInfo *firstArea = g_recordedDtalUploads.lastAreaPtr;
    if (rt.UploadEmissiveLights(fakeInstance, 1.0f) != QR_SUCCESS)
    {
        return false;
    }
    if (!Check(g_recordedDtalUploads.groupUploadCalls == 2u &&
                   g_recordedDtalUploads.lastMembersPtr == firstMembers &&
                   g_recordedDtalUploads.lastAreaPtr == firstArea &&
                   g_recordedDtalUploads.lastAreaCount == 2u,
               "cached UploadEmissiveLights must reuse identical group and singleton buffers"))
    {
        return false;
    }

    rt.settings.dtalMaxGroups = 0;
    if (rt.UploadEmissiveLights(fakeInstance, 2.0f) != QR_SUCCESS)
    {
        return false;
    }
    return Check(g_recordedDtalUploads.groupUploadCalls == 2u &&
                     g_recordedDtalUploads.lastAreaCount == 14u,
                 "changing dtalMaxGroups to 0 must invalidate cache and upload all as singletons");
}

bool TestBuildPreparedEditorEmissiveBatchGroupingAndAlias()
{
    EditorScene scene;
    EditorMaterialTable mats;
    const uint64_t expectedMinId = kEditorFirstEmissiveLightUniqueID + 100u;
    const std::vector<EditorEmissiveLight> lights =
        MakePreparedBatchGroupingTestLights(expectedMinId);

    EditorPreparedEmissiveBatch batch;
    BuildPreparedEditorEmissiveBatch(scene, mats, lights, 64, batch);
    return VerifyPreparedBatchGroupMetadata(batch, expectedMinId) &&
           VerifyPreparedBatchAliasProbabilities(batch) &&
           VerifyPreparedBatchRuntimeUploadCaching(lights);
}

bool CheckStrictSplitBatch(const std::vector<EditorEmissiveLight> &lights, size_t expectedSingletons,
                           const char *msg)
{
    EditorScene scene;
    EditorMaterialTable mats;
    EditorPreparedEmissiveBatch batch;
    BuildPreparedEditorEmissiveBatch(scene, mats, lights, 64, batch);
    return Check(batch.groups.empty() && batch.members.empty() &&
                     batch.singletons.size() == expectedSingletons,
                 msg);
}

bool TestBuildPreparedEditorEmissiveBatchStrictFixtureRules()
{
    const uint64_t id0 = kEditorFirstEmissiveLightUniqueID + 500u;

    // 1. Misaligned normals with angleOuter == 0 must stay separate singletons.
    EditorEmissiveLight nUp = MakeUnitQuadEmissiveLight(id0 + 0u, 0.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    EditorEmissiveLight nSide = MakeUnitQuadEmissiveLight(id0 + 1u, 8.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    nSide.info.normal = { 1.0f, 0.0f, 0.0f };
    EditorEmissiveLight nDown = MakeUnitQuadEmissiveLight(id0 + 2u, 0.0f, 8.0f, 4.0f, 1.0f, 0.0f);
    nDown.info.normal = { 0.0f, 0.0f, -1.0f };
    if (!CheckStrictSplitBatch({ nUp, nSide, nDown }, 3u,
                               "misaligned normals with angleOuter==0 must not group"))
    {
        return false;
    }

    // 2. Parallel normals on offset planes (> 0.02 m) must not group.
    EditorEmissiveLight pOff = MakeUnitQuadEmissiveLight(id0 + 3u, 8.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    pOff.info.C.data[2] = 46.0f; // 6 u = 0.15 m offset
    if (!CheckStrictSplitBatch({ nUp, pOff }, 2u,
                               "parallel polygons on offset planes must not group"))
    {
        return false;
    }

    // 3. Coplanar disjoint fixtures with 0.25 m gap (> 0.025 m) must not group.
    EditorEmissiveLight pGap = MakeUnitQuadEmissiveLight(id0 + 4u, 18.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    if (!CheckStrictSplitBatch({ nUp, pGap }, 2u,
                               "coplanar polygons separated by >2.5cm gap must not group"))
    {
        return false;
    }

    // 4. Touching coplanar polygons in different PVS clusters must not group.
    EditorEmissiveLight cA = MakeUnitQuadEmissiveLight(id0 + 5u, 0.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    EditorEmissiveLight cB = MakeUnitQuadEmissiveLight(id0 + 6u, 8.0f, 0.0f, 4.0f, 1.0f, 0.0f);
    cA.cluster = 2u;
    cB.cluster = 3u;
    if (!CheckStrictSplitBatch({ cA, cB }, 2u,
                               "touching coplanar polygons in different clusters must not group"))
    {
        return false;
    }

    // 5. Long coplanar touching strip (20 x 0.2 m = 4.0 m) must split into compact groups <= 0.65 m.
    std::vector<EditorEmissiveLight> strip;
    strip.reserve(20);
    for (int i = 0; i < 20; i++)
    {
        strip.push_back(MakeUnitQuadEmissiveLight(id0 + 100u + uint64_t(i),
                                                  float(i) * 8.0f, 0.0f, 4.0f, 1.0f, 0.0f));
    }
    EditorScene scene;
    EditorMaterialTable mats;
    EditorPreparedEmissiveBatch batch;
    BuildPreparedEditorEmissiveBatch(scene, mats, strip, 64, batch);
    if (!Check(batch.groups.size() >= 2u &&
                   batch.members.size() + batch.singletons.size() == strip.size(),
               "long coplanar strip must split into multiple compact groups preserving count"))
    {
        return false;
    }
    for (const QrDtalGroupUploadInfo &grp : batch.groups)
    {
        if (!Check(grp.boundsRadius <= 0.65f + 1e-3f,
                   "every split DTAL group must respect boundsRadius <= 0.65 m"))
        {
            return false;
        }
    }
    return true;
}

bool TestEditorSurfaceHasAnimatedTcMods()
{
    EditorMaterialTable mats;
    EditorScene scene;
    EditorTexture tex;
    tex.name = "textures/tcmod_test";
    tex.baseStageIndex = 0;
    EditorOverlayStage baseStage;
    tex.shaderStages.push_back(baseStage);
    EditorOverlayStage fxStage;
    tex.shaderStages.push_back(fxStage);
    scene.textures.push_back(tex);

    EditorSurface surf;
    surf.texture = 0;
    surf.textureName = "textures/tcmod_test";
    scene.surfaces.push_back(surf);

    if (!Check(!EditorSurfaceHasAnimatedTcMods(scene, mats, 0u),
               "surface with no tcMods must return false"))
    {
        return false;
    }

    EditorTcMod mod;
    mod.type = EditorTcModType::Scale;
    scene.textures[0].shaderStages[1].tcMods = { mod };
    if (!Check(!EditorSurfaceHasAnimatedTcMods(scene, mats, 0u),
               "Scale-only tcMod must return false"))
    {
        return false;
    }

    const EditorTcModType animatedTypes[] = {
        EditorTcModType::Scroll,
        EditorTcModType::Rotate,
        EditorTcModType::Stretch,
        EditorTcModType::Turb,
    };
    for (EditorTcModType type : animatedTypes)
    {
        mod.type = type;
        scene.textures[0].shaderStages[1].tcMods = { mod };
        if (!Check(EditorSurfaceHasAnimatedTcMods(scene, mats, 0u),
                   "time-varying tcMod must return true"))
        {
            return false;
        }
    }
    return true;
}

using TestFn = bool (*)();
bool VerifySurfaceGenerateAsYamlRoundTrip(EditorSceneRuntime &rt)
{
    EditorSurfaceLevelState state;
    EditorSurfaceGroup dlightGrp;
    dlightGrp.name = "lamp_dlights";
    dlightGrp.SetGenerateMode(EditorSurfaceGenerateMode::Dlight);
    dlightGrp.dlightRadius = 256.0f;
    dlightGrp.hasLightBrightness = true;
    dlightGrp.lightBrightness = 3.0f;
    state.groups.push_back(dlightGrp);

    EditorSurfaceGroup legacyOffGrp;
    legacyOffGrp.name = "legacy_off";
    legacyOffGrp.allowDtal = false;
    state.groups.push_back(legacyOffGrp);

    EditorSurfaceOverride ovDlight;
    ovDlight.key = rt.scene.surfaceIslands[0].islandKey;
    ovDlight.granularity = EditorSurfaceTargetGranularity::Island;
    ovDlight.generateDlight = true;
    ovDlight.hasDlightRadius = true;
    ovDlight.dlightRadius = 192.0f;
    state.overrides.push_back(ovDlight);

    EditorSurfaceOverride ovNone;
    ovNone.key = BuildEditorSurfaceFaceKey(rt.scene, 0u, 1u);
    ovNone.granularity = EditorSurfaceTargetGranularity::Face;
    ovNone.hasAllowDtal = true;
    ovNone.allowDtal = false;
    state.overrides.push_back(ovNone);

    std::string yaml;
    MergeEditorLevelSurfacesYaml(yaml, "q3dm1", state);
    EditorSurfaceLevelState readBack;
    bool hasBlock = false;
    ReadEditorLevelSurfacesYaml(yaml, "q3dm1", readBack, hasBlock);
    const bool roundTripOk =
        hasBlock && readBack == state && !ovDlight.IsIdentity() &&
        yaml.find("generate_as: dlight") != std::string::npos &&
        yaml.find("dlight_radius: 256") != std::string::npos &&
        yaml.find("dlight_radius: 192") != std::string::npos &&
        yaml.find("dtal: false") != std::string::npos;

    dlightGrp.ClearMaterialOverrides();
    const bool clearPreserved = dlightGrp.generateDlight &&
                                Near(dlightGrp.dlightRadius, 256.0f) &&
                                !dlightGrp.hasLightBrightness;
    return Check(roundTripOk, "generate_as / dlight_radius YAML round-trip failed") &&
           Check(clearPreserved,
                 "ClearMaterialOverrides must preserve generateDlight and dlightRadius");
}

bool VerifyLegacySurfaceYamlParsing()
{
    const std::string legacyYaml =
        "q3dm2:\n"
        "  surfaces:\n"
        "    groups:\n"
        "      - name: g_dlight\n"
        "        generate_as: dlight\n"
        "        dlight_radius: -15\n"
        "      - name: g_legacy\n"
        "        dtal: false\n"
        "    overrides:\n"
        "      - key: k_nan\n"
        "        dlight_radius: nan\n"
        "      - key: k_off\n"
        "        dtal: false\n";
    EditorSurfaceLevelState parsed;
    bool hasBlock = false;
    ReadEditorLevelSurfacesYaml(legacyYaml, "q3dm2", parsed, hasBlock);
    const bool groupsOk =
        hasBlock && parsed.groups.size() == 2u &&
        parsed.groups[0].GenerateMode() == EditorSurfaceGenerateMode::Dlight &&
        Near(parsed.groups[0].dlightRadius, 0.0f) &&
        parsed.groups[1].GenerateMode() == EditorSurfaceGenerateMode::None;
    const bool overridesOk =
        parsed.overrides.size() == 2u && !parsed.overrides[0].hasDlightRadius &&
        parsed.overrides[0].IsIdentity() &&
        parsed.overrides[1].GenerateMode() == EditorSurfaceGenerateMode::None;
    return Check(groupsOk && overridesOk,
                 "Legacy dtal:false or invalid dlight_radius YAML parsing failed");
}

bool VerifySurfaceMaskPrecedence(EditorSceneRuntime &rt)
{
    rt.surfaceState = {};
    EditorSurfaceGroup grp;
    grp.name = "grp_dl";
    grp.SetGenerateMode(EditorSurfaceGenerateMode::Dlight);
    grp.dlightRadius = 256.0f;
    rt.surfaceState.groups.push_back(grp);

    const std::string islKey = rt.scene.surfaceIslands[0].islandKey;
    EditorSurfaceOverride &islOv = GetOrCreateEditorSurfaceOverride(
        rt.surfaceState, islKey, EditorSurfaceTargetGranularity::Island);
    islOv.group = "grp_dl";

    EditorSurfaceOverride &f1Ov = GetOrCreateEditorSurfaceOverride(
        rt.surfaceState, BuildEditorSurfaceFaceKey(rt.scene, 0u, 1u),
        EditorSurfaceTargetGranularity::Face);
    f1Ov.hasAllowDtal = true;
    f1Ov.allowDtal = true;

    EditorSurfaceOverride &f2Ov = GetOrCreateEditorSurfaceOverride(
        rt.surfaceState, BuildEditorSurfaceFaceKey(rt.scene, 0u, 2u),
        EditorSurfaceTargetGranularity::Face);
    f2Ov.hasEnabled = true;
    f2Ov.enabled = false;
    rt.RebuildSurfaceMask();

    const bool maskOk =
        rt.FaceGenerateMode(0u, 0u) == EditorSurfaceGenerateMode::Dlight &&
        Near(rt.FaceDlightMergeRadius(0u, 0u), 256.0f) &&
        rt.FaceGenerateMode(0u, 1u) == EditorSurfaceGenerateMode::Dtal &&
        !rt.IsFaceDlightEnabled(0u, 1u) &&
        !rt.IsFaceDtalEnabled(0u, 2u) && !rt.IsFaceDlightEnabled(0u, 2u) &&
        rt.FaceGenerateMode(0u, 2u) == EditorSurfaceGenerateMode::None &&
        rt.IslandGenerateMode(size_t(rt.scene.surfaceFaceToIsland[0][0])) ==
            EditorSurfaceGenerateMode::Dlight;
    return Check(maskOk, "Surface DLIGHT/DTAL/None mask precedence failed");
}

bool VerifySurfaceLegacyAndInvalidRadiusYaml(EditorSceneRuntime &rt)
{
    return VerifyLegacySurfaceYamlParsing() && VerifySurfaceMaskPrecedence(rt);
}

bool TestSurfaceGenerateAsAndDlightRadiusYaml()
{
    EditorSceneRuntime rt;
    rt.scene.textures.push_back(MakeSolidTestTexture("textures/trim_dl", 200, 180, 140));
    EditorSurface surf;
    surf.textureName = "textures/trim_dl";
    surf.texture = 0;
    AppendFaceToSurface(surf, MakeQuadFace(0.0f, 0.0f, 0.0f, 16.0f, 16.0f));
    AppendFaceToSurface(surf, MakeQuadFace(40.0f, 0.0f, 0.0f, 56.0f, 16.0f));
    AppendFaceToSurface(surf, MakeQuadFace(80.0f, 0.0f, 0.0f, 96.0f, 16.0f));
    rt.scene.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(rt.scene);
    rt.materials.Ensure("textures/trim_dl");

    return VerifySurfaceGenerateAsYamlRoundTrip(rt) && VerifySurfaceLegacyAndInvalidRadiusYaml(rt);
}

void BuildDlightTestRuntimeAtCenters(EditorSceneRuntime &rt, const std::vector<float> &centersX,
                                     bool lumaEnabled, float truelightValue, float radiusUnits)
{
    rt.ClearSurfaceRuntimeState();
    rt.scene = {};
    rt.materials = {};
    rt.settings.truelight = truelightValue;
    rt.settings.emissionLightIntensity = 1.0f;
    rt.scene.textures.push_back(MakeSolidTestTexture("textures/lamp_dlight", 255, 200, 120));
    EditorSurface surf;
    surf.textureName = "textures/lamp_dlight";
    surf.texture = 0;
    surf.hasAuthoredNormals = true;
    for (const float cx : centersX)
    {
        AppendFaceToSurface(surf, MakeQuadFace(cx - 8.0f, -8.0f, 0.0f, cx + 8.0f, 8.0f));
    }
    rt.scene.surfaces.push_back(std::move(surf));
    BuildEditorSceneSurfaceIslands(rt.scene);
    EditorMaterialParams &mp =
        rt.materials.At(size_t(rt.materials.Ensure("textures/lamp_dlight")));
    mp.luma = lumaEnabled;
    mp.emissiveFactor = 1.0f;
    mp.lightBrightness = 4.0f;

    for (size_t f = 0; f < centersX.size(); f++)
    {
        EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
            rt.surfaceState, BuildEditorSurfaceFaceKey(rt.scene, 0u, f),
            EditorSurfaceTargetGranularity::Face);
        ov.generateDlight = true;
        ov.hasDlightRadius = true;
        ov.dlightRadius = radiusUnits;
    }
    rt.RebuildSurfaceMask();
}

bool VerifyDlightPairMergeAndOverride()
{
    EditorSceneRuntime rt;
    BuildDlightTestRuntimeAtCenters(rt, { 0.0f, 80.0f, 380.0f }, true, 1.0f, 128.0f);
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x2233));
    rt.CreateTextureMaterials(dummyInstance, assets);
    rt.BuildEmissiveLights(dummyInstance, assets, 1);

    if (!Check(rt.emissiveLights.empty() && rt.generatedLightBases.size() == 2u &&
                   rt.scene.lights.size() == 2u,
               "Expected 0 DTAL and 2 merged DLIGHTs for (0, 80, 380) at radius 128"))
    {
        rt.DestroyGpuResources(dummyInstance);
        return false;
    }
    const EditorGeneratedLightBase &c0 = rt.generatedLightBases[0];
    const EditorGeneratedLightBase &c1 = rt.generatedLightBases[1];
    const bool posOk = Near(c0.position[0], 40.0f, 1e-2f) && c0.position[2] > 0.0f &&
                       Near(c1.position[0], 380.0f, 1e-2f) && c1.position[2] > 0.0f;

    EditorEmitterLightOverride ov;
    ov.name = c0.name + "#" + std::to_string(c0.uniqueID);
    ov.hasColor = true;
    ov.color[0] = 0.25f;
    ov.color[1] = 0.5f;
    ov.color[2] = 1.0f;
    ov.hasIntensity = true;
    ov.intensity = 2.0f;
    rt.emitterLightOverrides.push_back(ov);
    rt.ReapplyGeneratedLights();
    const bool overrideOk =
        rt.scene.lights.size() == 2u &&
        Near(rt.scene.lights[0].tint[2], 1.0f, 1e-3f) &&
        Near(rt.scene.lights[0].intensity,
             EditorLightPowerToIntensity(c0.baseGain * 2.0f), 1e-2f);
    rt.DestroyGpuResources(dummyInstance);
    return Check(posOk, "Merged DLIGHT centroids or normal nudge mismatch") &&
           Check(overrideOk, "emitterLightOverrides did not customize generated centroid DLIGHT");
}

bool VerifyDlightAntiChainingAndZeroTruelight()
{
    EditorSceneRuntime chainRt;
    BuildDlightTestRuntimeAtCenters(chainRt, { 0.0f, 100.0f, 200.0f, 300.0f, 400.0f, 500.0f }, true,
                                    1.0f, 128.0f);
    const EditorAssetSource assets{};
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x2234));
    chainRt.CreateTextureMaterials(dummyInstance, assets);
    chainRt.BuildEmissiveLights(dummyInstance, assets, 1);
    const bool antiChainOk =
        chainRt.emissiveLights.empty() && chainRt.generatedLightBases.size() == 3u &&
        Near(chainRt.generatedLightBases[0].position[0], 50.0f, 1e-2f) &&
        Near(chainRt.generatedLightBases[1].position[0], 250.0f, 1e-2f) &&
        Near(chainRt.generatedLightBases[2].position[0], 450.0f, 1e-2f);

    EditorDtalMaterialLookup indepLookup;
    indepLookup.isFaceDlightEnabled = [](size_t, size_t f) { return f == 0u; };
    indepLookup.faceDlightRadius = [](size_t, size_t) { return 128.0f; };
    EditorDtalBuildResult indepOut;
    BuildEditorSceneEmissiveLights(chainRt.scene, chainRt.materials, chainRt.settings, indepLookup,
                                   indepOut);
    const bool noDupOk = indepOut.generatedLightBases.size() == 1u &&
                         Near(indepOut.generatedLightBases[0].position[0], 0.0f, 1e-2f) &&
                         std::all_of(indepOut.emissiveLights.begin(), indepOut.emissiveLights.end(),
                                     [](const EditorEmissiveLight &l) {
                                         return l.center[0] > 50.0f;
                                     });
    chainRt.DestroyGpuResources(dummyInstance);

    EditorSceneRuntime zeroTlRt;
    BuildDlightTestRuntimeAtCenters(zeroTlRt, { 0.0f, 60.0f }, false, 0.0f, 128.0f);
    zeroTlRt.BuildEmissiveLights(nullptr, assets, QR_NO_MATERIAL);
    const bool zeroTlOk =
        zeroTlRt.emissiveLights.empty() && zeroTlRt.generatedLightBases.size() == 1u &&
        zeroTlRt.scene.lights.size() == 1u && zeroTlRt.generatedLightBases[0].baseGain > 0.05f &&
        Near(zeroTlRt.generatedLightBases[0].position[0], 30.0f, 1e-2f);
    return Check(antiChainOk, "6 collinear DLIGHT lamps chained instead of 3 pairs") &&
           Check(zeroTlOk, "Surface DLIGHT must emit even when truelight == 0 and luma == false") &&
           Check(noDupOk, "Independent isFaceDlightEnabled must suppress DTAL for DLIGHT faces");
}

bool TestSurfaceDlightCentroidClustering()
{
    return VerifyDlightPairMergeAndOverride() && VerifyDlightAntiChainingAndZeroTruelight();
}

bool TestEditorCameraSpeedWheelAdjust()
{
    const float upOne = AdjustEditorCameraSpeedForWheel(450.0f, 1.0f);
    const float upTwo = AdjustEditorCameraSpeedForWheel(450.0f, 2.0f);
    const float downOne = AdjustEditorCameraSpeedForWheel(450.0f, -1.0f);
    const float clampedLow = AdjustEditorCameraSpeedForWheel(20.0f, -50.0f);
    const float clampedHigh = AdjustEditorCameraSpeedForWheel(4000.0f, 50.0f);
    const float unchangedZero = AdjustEditorCameraSpeedForWheel(300.0f, 0.0f);
    const float unchangedNan =
        AdjustEditorCameraSpeedForWheel(300.0f, std::numeric_limits<float>::quiet_NaN());
    return Check(Near(upOne, 450.0f * kEditorCameraSpeedWheelStep, 1e-3f) &&
                     Near(upTwo, 450.0f * std::pow(kEditorCameraSpeedWheelStep, 2.0f), 1e-3f) &&
                     Near(downOne, 450.0f / kEditorCameraSpeedWheelStep, 1e-3f) &&
                     Near(clampedLow, kEditorCameraSpeedMin, 1e-4f) &&
                     Near(clampedHigh, kEditorCameraSpeedMax, 1e-4f) &&
                     Near(unchangedZero, 300.0f, 1e-4f) && Near(unchangedNan, 300.0f, 1e-4f),
                 "AdjustEditorCameraSpeedForWheel scaling or clamping mismatch");
}

bool VerifyEditorParallelBasicRange()
{
    uint32_t emptyCalls = 0u;
    EditorParallelFor(0u, 1u, [&](uint32_t, uint32_t) { ++emptyCalls; });
    uint32_t singleCalls = 0u;
    bool singleRangeOk = false;
    EditorParallelFor(1u, 1u, [&](uint32_t b, uint32_t e) {
        singleRangeOk = (b == 0u && e == 1u);
        ++singleCalls;
    });
    if (!Check(emptyCalls == 0u && singleCalls == 1u && singleRangeOk,
               "EditorParallelFor empty/single edge cases mismatch"))
    {
        return false;
    }

    constexpr uint32_t kItems = 257u;
    std::array<std::atomic<uint32_t>, kItems> itemHits{};
    std::atomic<uint64_t> itemSum{ 0u };
    EditorParallelFor(kItems, 1u, [&](uint32_t b, uint32_t e) {
        uint64_t local = 0u;
        for (uint32_t i = b; i < e; ++i)
        {
            itemHits[i].fetch_add(1u, std::memory_order_relaxed);
            local += i;
        }
        itemSum.fetch_add(local, std::memory_order_relaxed);
    });
    uint32_t badHits = 0u;
    for (uint32_t i = 0u; i < kItems; ++i)
    {
        badHits += (itemHits[i].load(std::memory_order_relaxed) != 1u) ? 1u : 0u;
    }
    constexpr uint64_t kExpectedItemSum = uint64_t(kItems) * uint64_t(kItems - 1u) / 2u;
    return Check(badHits == 0u && itemSum.load(std::memory_order_relaxed) == kExpectedItemSum,
                 "EditorParallelFor must cover every index exactly once");
}

bool VerifyEditorParallelNestedInline()
{
    constexpr uint32_t kOuter = 16u;
    constexpr uint32_t kInner = 12u;
    constexpr size_t kTotalCells = static_cast<size_t>(kOuter) * static_cast<size_t>(kInner);
    std::array<std::atomic<uint32_t>, 192u> nestedHits{};
    static_assert(kTotalCells == 192u, "nestedHits size mismatch");
    std::atomic<bool> nestedInline{ true };
    EditorParallelFor(kOuter, 1u, [&](uint32_t ob, uint32_t oe) {
        const std::thread::id outerTid = std::this_thread::get_id();
        for (uint32_t o = ob; o < oe; ++o)
        {
            EditorParallelFor(kInner, 1u, [&](uint32_t ib, uint32_t ie) {
                if (std::this_thread::get_id() != outerTid)
                {
                    nestedInline.store(false, std::memory_order_relaxed);
                }
                for (uint32_t i = ib; i < ie; ++i)
                {
                    const size_t cell = static_cast<size_t>(o) * static_cast<size_t>(kInner) + static_cast<size_t>(i);
                    nestedHits[cell].fetch_add(1u, std::memory_order_relaxed);
                }
            });
        }
    });
    uint32_t badNested = 0u;
    for (size_t idx = 0u; idx < nestedHits.size(); ++idx)
    {
        badNested += (nestedHits[idx].load(std::memory_order_relaxed) != 1u) ? 1u : 0u;
    }
    std::atomic<uint32_t> postWaveCount{ 0u };
    EditorParallelFor(32u, 1u, [&](uint32_t b, uint32_t e) {
        postWaveCount.fetch_add(e - b, std::memory_order_relaxed);
    });
    return Check(nestedInline.load(std::memory_order_relaxed) && badNested == 0u,
                 "Nested EditorParallelFor must run inline and cover all cells exactly once") &&
           Check(postWaveCount.load(std::memory_order_relaxed) == 32u,
                 "EditorParallelFor must recover cleanly after nested wave");
}

bool TestEditorParallelForAndWorkerCount()
{
    const bool workerCountOk = EditorIsParallelEnabled()
                                   ? (EditorGetParallelWorkerCount() >= 1u)
                                   : (EditorGetParallelWorkerCount() == 0u);
    return Check(workerCountOk,
                 "EditorGetParallelWorkerCount must match EditorIsParallelEnabled") &&
           VerifyEditorParallelBasicRange() &&
           VerifyEditorParallelNestedInline();
}

void BuildParallelOrderTestOverlayScene(EditorScene &scene,
                                        EditorMaterialTable &mats,
                                        const float *depths,
                                        size_t count)
{
    EditorOverlayStage stage;
    stage.map = "textures/decals/par_order";
    stage.blended = true;
    stage.blendSrc = QR_BLEND_FACTOR_SRC_ALPHA;
    stage.blendDst = QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA;

    EditorTexture tex;
    tex.name = "textures/decals/par_order";
    tex.isNonTracedOverlay = true;
    tex.baseStageIndex = 0u;
    tex.shaderStages.push_back(stage);
    tex.width = 2u;
    tex.height = 1u;
    tex.rgba = { 200u, 120u, 60u, 200u, 200u, 120u, 60u, 200u };
    scene.textures.push_back(std::move(tex));
    mats.Ensure("textures/decals/par_order");

    scene.overlaySurfaces.reserve(count);
    for (size_t i = 0u; i < count; ++i)
    {
        EditorOverlaySurface surf;
        surf.shaderName = "textures/decals/par_order";
        surf.instanceKey = "par_" + std::to_string(i);
        surf.baseStageIndex = 0u;
        surf.firstOverlayStage = 0u;
        surf.endOverlayStage = 1u;
        surf.stages.push_back(stage);
        const float y = depths[i];
        surf.vertices.resize(4u);
        const float xs[4] = { -0.5f, 0.5f, 0.5f, -0.5f };
        const float zs[4] = { -0.5f, -0.5f, 0.5f, 0.5f };
        for (size_t v = 0u; v < 4u; ++v)
        {
            surf.vertices[v].position[0] = xs[v] + float(i) * 0.001f;
            surf.vertices[v].position[1] = y;
            surf.vertices[v].position[2] = zs[v];
            surf.vertices[v].normal[1] = -1.0f;
            surf.vertices[v].packedColor = 0xFFFFFFFFu;
        }
        surf.indices = { 0u, 1u, 2u, 0u, 2u, 3u };
        scene.overlaySurfaces.push_back(std::move(surf));
    }
}

bool TestParallelOverlayUploadOrderDeterminism()
{
    struct LogResetGuard
    {
        ~LogResetGuard() { ResetRuntimeUploadLog(false); }
    } guard;

    constexpr size_t kOverlayCount = 12u;
    const float depths[kOverlayCount] = {
        10.0f, 50.0f, 20.0f, 80.0f, 30.0f, 120.0f, 40.0f, 100.0f, 60.0f, 110.0f, 70.0f, 90.0f
    };
    EditorScene scene;
    EditorMaterialTable mats;
    BuildParallelOrderTestOverlayScene(scene, mats, depths, kOverlayCount);

    std::vector<float> expectedOrder(depths, depths + kOverlayCount);
    std::sort(expectedOrder.begin(), expectedOrder.end(), [](float a, float b) { return a > b; });

    EditorAssetSource assets;
    EditorCameraBasis cam;
    cam.forward[1] = 1.0f;
    cam.right[0] = 1.0f;
    cam.up[2] = 1.0f;

    EditorOverlaySceneUploadOptions opts;
    opts.scene = &scene;
    opts.materials = &mats;
    opts.assets = &assets;
    opts.camera = &cam;

    EditorOverlayCache cache;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x3344));
    bool allOk = true;
    for (int iter = 0; iter < 5 && allOk; ++iter)
    {
        ResetRuntimeUploadLog(true);
        UploadEditorOverlaySurfaces(dummyInstance, opts, cache);
        if (g_recordedRasterUploads.size() != kOverlayCount)
        {
            std::fprintf(stderr, "Overlay order test iter=%d size mismatch: got %zu expected %zu\n",
                         iter, g_recordedRasterUploads.size(), kOverlayCount);
            allOk = false;
            break;
        }
        for (size_t i = 0u; i < kOverlayCount; ++i)
        {
            const auto &verts = g_recordedRasterUploads[i].vertices;
            const float expectedMeters = EditorMetersLength(expectedOrder[i]);
            if (verts.empty() || !Near(verts[0].position[1], expectedMeters, 1e-3f))
            {
                const float actualMeters = verts.empty() ? -1.0f : verts[0].position[1];
                std::fprintf(stderr,
                             "Overlay order test iter=%d idx=%zu depth mismatch: got %.4f expected %.4f\n",
                             iter, i, double(actualMeters), double(expectedMeters));
                allOk = false;
                break;
            }
        }
    }
    cache.Destroy(dummyInstance);
    return Check(allOk,
                 "Parallel UploadEditorOverlaySurfaces (>=8) must preserve back-to-front draw order deterministically");
}

bool TestResolveBaseEffectsYamlAndBuiltInCatalogPolicy()
{
    struct AdapterGuard
    {
        ~AdapterGuard() { UnregisterEditorFormatAdapter(); }
    } guard;

    const std::filesystem::path root =
        std::filesystem::temp_directory_path() / "qray_universal_effects_base_test";
    std::error_code ec;
    std::filesystem::remove_all(root, ec);

    const std::filesystem::path dirs[] = {
        root / "base", root / "d3xp", root / "baseq3", root / "missionpack", root / "id1",
    };
    for (const std::filesystem::path &d : dirs)
    {
        std::filesystem::create_directories(d, ec);
        std::ofstream f(d / "qray.effects.yaml", std::ios::binary | std::ios::trunc);
        f << "version: 1\n";
    }

    auto dummyCatalog = [](const EditorAssetSource &, const EditorScene &,
                           std::vector<EditorEffectCatalogEntry> &) {};

    EditorFormatAdapter d3Adapter;
    d3Adapter.extraBaseGameDirs = { "base" };
    d3Adapter.populateEffectCatalog = dummyCatalog;
    RegisterEditorFormatAdapter(d3Adapter);

    const std::string d3Base = ResolveEditorBaseEffectsYamlPath(
        (root / "d3xp" / "qray.effects.yaml").string(), (root / "d3xp").string(),
        root.string());
    const std::string d3Self = ResolveEditorBaseEffectsYamlPath(
        (root / "base" / "qray.effects.yaml").string(), (root / "base").string(),
        (root / "base").string());
    const bool d3SkipBuiltIn = !ShouldAppendEntityFxBuiltInCatalog(GetEditorFormatAdapter());

    EditorFormatAdapter q3Adapter;
    q3Adapter.extraBaseGameDirs = { "baseq3" };
    RegisterEditorFormatAdapter(q3Adapter);
    const std::string q3Base = ResolveEditorBaseEffectsYamlPath(
        (root / "missionpack" / "qray.effects.yaml").string(), (root / "missionpack").string(),
        root.string());
    const bool q3KeepBuiltIn = ShouldAppendEntityFxBuiltInCatalog(GetEditorFormatAdapter());

    UnregisterEditorFormatAdapter();
    const std::string fallbackBase = ResolveEditorBaseEffectsYamlPath(
        (root / "hipnotic" / "qray.effects.yaml").string(), (root / "hipnotic").string(),
        root.string());
    const bool noAdapterKeepBuiltIn = ShouldAppendEntityFxBuiltInCatalog(nullptr);

    std::filesystem::remove_all(root, ec);

    bool ok = true;
    ok &= Check(std::filesystem::path(d3Base) == (root / "base" / "qray.effects.yaml"),
                "d3xp inherits base/qray.effects.yaml via extraBaseGameDirs");
    ok &= Check(d3Self.empty(), "base/qray.effects.yaml does not inherit itself");
    ok &= Check(d3SkipBuiltIn, "adapter with populateEffectCatalog suppresses built-in stubs");
    ok &= Check(std::filesystem::path(q3Base) == (root / "baseq3" / "qray.effects.yaml"),
                "missionpack inherits baseq3/qray.effects.yaml via extraBaseGameDirs");
    ok &= Check(q3KeepBuiltIn, "adapter without populateEffectCatalog keeps built-in stubs");
    ok &= Check(std::filesystem::path(fallbackBase) == (root / "id1" / "qray.effects.yaml"),
                "no adapter falls back to id1/qray.effects.yaml");
    ok &= Check(noAdapterKeepBuiltIn, "null adapter keeps built-in stubs");
    return ok;
}

bool TestRuntimeStepEntityEffectsResolvesParticleTexture()
{
    EditorSceneRuntime rt;
    EditorTexture tex;
    tex.name = "textures/particles/spark";
    tex.width = 4u;
    tex.height = 4u;
    tex.rgba.assign(4u * 4u * 4u, 255u);
    rt.scene.textures.push_back(std::move(tex));
    constexpr QrMaterial kPoolMat = 777u;
    rt.textureMaterials.push_back(kPoolMat);
    rt.textureEmissions.emplace_back();
    rt.textureIndexByName.emplace("textures/particles/spark", 0);

    qray::fx::EntityEffectsDocument doc;
    qray::fx::EffectBinding b;
    b.name = "spark_entity";
    b.matchType = qray::fx::EffectMatchType::Classname;
    b.match = "fx_spark_test";

    qray::fx::EffectSlot texSlot = qray::fx::MakeDefaultEffectSlot(qray::fx::EffectSlotType::GpuParticles);
    texSlot.trigger = qray::fx::EffectSlotTrigger::Continuous;
    texSlot.gpu.emitter.spawnRate = 20.0f;
    texSlot.gpu.texture = "textures/particles/spark";

    qray::fx::EffectSlot plainSlot = qray::fx::MakeDefaultEffectSlot(qray::fx::EffectSlotType::GpuParticles);
    plainSlot.trigger = qray::fx::EffectSlotTrigger::Continuous;
    plainSlot.gpu.emitter.spawnRate = 10.0f;

    b.slots = { texSlot, plainSlot };
    doc.bindings.push_back(b);
    rt.entityEffectsRuntime.SetDocument(doc);

    qray::fx::EntityObservation obs = {};
    obs.instanceId = 101u;
    obs.classname = "fx_spark_test";
    obs.forward[0] = 1.0f;
    obs.left[1] = 1.0f;
    obs.up[2] = 1.0f;
    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x5566));
    const float camUnits[3] = { 0.0f, 0.0f, 0.0f };
    rt.StepEntityEffects(dummyInstance, camUnits, 0.016f, &obs, 1u, nullptr);

    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.entityEffectsRuntime.CollectGpuEmitters(emitters, fields, 16u);

    const char *kFieldIds[] = {
        "entity_fx.gpu_texture",
        "material.extra_selector",
        "entity_fx.original_color_scale",
        "entity_fx.original_emissive_scale",
        "entity_fx.original_light_color_tint",
        "entity_fx.original_light_intensity_scale",
        "entity_fx.original_light_radius_scale",
    };
    bool fieldsOk = true;
    for (const char *id : kFieldIds)
    {
        fieldsOk &= (EditorFindFieldSpec(id) != nullptr);
    }

    return Check(emitters.size() == 2u, "EditorSceneRuntime emits both GPU particle slots") &&
           Check(emitters.size() == 2u && emitters[0].burst.material == kPoolMat,
                 "StepEntityEffects resolves GPU particle texture to pool QrMaterial") &&
           Check(emitters.size() == 2u && emitters[1].burst.material == QR_NO_MATERIAL,
                 "StepEntityEffects leaves empty particle texture as QR_NO_MATERIAL") &&
           Check(fieldsOk, "all new SDK-3/4/5 field catalog IDs are registered");
}

bool TestExtraMaterialCatalogAndYamlPersistence()
{
    struct AdapterGuard
    {
        ~AdapterGuard() { UnregisterEditorFormatAdapter(); }
    } guard;

    EditorFormatAdapter adapter;
    adapter.populateMaterialCatalog = [](const EditorAssetSource &, const EditorScene &,
                                         std::vector<EditorExtraMaterialEntry> &out) {
        out.push_back({ "textures/particles/billow3_glow", "Particle", "", "billow3_glow", "test" });
        out.push_back({ "textures\\decals\\ballburn01", "Decal", "textures/decals/ballburn01.tga", "", "test" });
        out.push_back({ "textures/particles/billow3_glow", "Particle", "textures/particles/billow3.tga", "", "test" });
        out.push_back({ "textures/misc/custom", "", "", "", "test" });
        out.push_back({ "", "Ignored", "", "", "test" });
    };
    RegisterEditorFormatAdapter(adapter);

    EditorAssetSource assets;
    EditorScene scene;
    std::vector<EditorExtraMaterialEntry> entries;
    std::vector<std::string> categories;
    GetEditorFormatAdapter()->populateMaterialCatalog(assets, scene, entries);
    NormalizeAndSortExtraMaterialCatalog(entries, categories);

    const std::filesystem::path tmpYaml =
        std::filesystem::temp_directory_path() / "qray_extra_material_catalog_test.yaml";
    std::error_code ec;
    std::filesystem::remove(tmpYaml, ec);

    EditorMaterialsDocument saveDoc;
    std::string err;
    saveDoc.Load(tmpYaml.string(), err);
    EditorMaterialEntry edited;
    edited.name = entries.size() == 3u ? entries[2].materialName : std::string("textures/particles/billow3_glow");
    edited.params.baseFactor = 1.75f;
    edited.params.emissiveEnabled = true;
    edited.params.emissiveFactor = 3.5f;
    edited.params.baseTexture = "textures/particles/billow3_hd.png";
    const std::string merged = saveDoc.WriteMerged({ edited });
    {
        std::ofstream out(tmpYaml, std::ios::binary | std::ios::trunc);
        out << merged;
    }

    EditorMaterialsDocument loadedDoc;
    const bool loadedOk = loadedDoc.Load(tmpYaml.string(), err);
    EditorMaterialParams readParams;
    const bool readOk = loadedDoc.ReadMaterial("textures/particles/billow3_glow", readParams);
    std::filesystem::remove(tmpYaml, ec);

    bool ok = true;
    ok &= Check(entries.size() == 3u, "extra material catalog deduped to 3 entries");
    if (entries.size() == 3u)
    {
        ok &= Check(entries[0].materialName == "textures/decals/ballburn01", "decal entry sorted first");
        ok &= Check(entries[0].category == "Decal", "decal category preserved");
        ok &= Check(entries[1].materialName == "textures/misc/custom", "custom entry sorted second");
        ok &= Check(entries[1].category == "Extra", "empty category defaults to Extra");
        ok &= Check(entries[2].materialName == "textures/particles/billow3_glow", "particle entry sorted third");
        ok &= Check(entries[2].previewTexture == "textures/particles/billow3.tga", "duplicate preserves non-empty previewTexture");
    }
    ok &= Check(categories.size() == 4u, "categories contain All + 3 unique entries");
    if (categories.size() == 4u)
    {
        ok &= Check(categories[0] == "All", "first category is All");
        ok &= Check(categories[1] == "Decal", "second category is Decal");
        ok &= Check(categories[2] == "Extra", "third category is Extra");
        ok &= Check(categories[3] == "Particle", "fourth category is Particle");
    }
    ok &= Check(loadedOk, "reloaded qray.materials.yaml loads cleanly");
    ok &= Check(readOk, "reloaded extra material entry found");
    ok &= Check(Near(readParams.baseFactor, 1.75f), "reloaded extra material keeps baseFactor");
    ok &= Check(readParams.emissiveEnabled, "reloaded extra material keeps emissiveEnabled");
    ok &= Check(Near(readParams.emissiveFactor, 3.5f),
                "reloaded extra material keeps emissiveFactor");
    ok &= Check(readParams.baseTexture == "textures/particles/billow3_hd.png",
                "reloaded extra material keeps baseTexture");
    return ok;
}

void BuildLevelEntityFxTestFixture(EditorScene &scene, qray::fx::EntityEffectsDocument &doc)
{
    auto setRotZ90 = [](float rot[3][3]) {
        rot[0][0] = 0.0f;  rot[0][1] = -1.0f; rot[0][2] = 0.0f;
        rot[1][0] = 1.0f;  rot[1][1] = 0.0f;  rot[1][2] = 0.0f;
        rot[2][0] = 0.0f;  rot[2][1] = 0.0f;  rot[2][2] = 1.0f;
    };

    EditorLevelEntity staticEnt;
    staticEnt.name = "brazier_1";
    staticEnt.className = "func_static";
    staticEnt.category = EditorEntityCategory::Environment;
    staticEnt.isDynamic = false;
    staticEnt.bakedIntoWorld = true;
    EditorLevelEntityPart p0;
    p0.name = "body";
    p0.modelPath = "models/props/brazier.lwo";
    p0.origin[0] = 80.0f; p0.origin[1] = 0.0f; p0.origin[2] = 40.0f;
    setRotZ90(p0.rotation);
    EditorLevelEntityPart p1;
    p1.name = "tip";
    p1.modelPath = "models/props/flame_tip.lwo";
    p1.origin[0] = 120.0f; p1.origin[1] = 0.0f; p1.origin[2] = 40.0f;
    staticEnt.parts = { p0, p1 };
    scene.levelEntities.push_back(staticEnt);

    EditorLevelEntity monster;
    monster.name = "imp_1";
    monster.className = "monster_imp";
    monster.category = EditorEntityCategory::CharacterMonster;
    monster.isDynamic = true;
    monster.bakedIntoWorld = false;
    EditorLevelEntityPart mp0;
    mp0.name = "hidden_part";
    mp0.modelPath = "models/monsters/imp_hidden.md5mesh";
    mp0.hidden = true;
    EditorLevelEntityPart mp1;
    mp1.name = "visible_part";
    mp1.modelPath = "models/monsters/imp_fireball.md5mesh";
    mp1.origin[0] = 0.0f; mp1.origin[1] = 40.0f; mp1.origin[2] = 80.0f;
    monster.parts = { mp0, mp1 };
    scene.levelEntities.push_back(monster);

    EditorLevelEntity emitter;
    emitter.name = "emitter_1";
    emitter.className = "func_emitter";
    emitter.category = EditorEntityCategory::Environment;
    emitter.isDynamic = false;
    emitter.origin[0] = 40.0f; emitter.origin[1] = 80.0f; emitter.origin[2] = 0.0f;
    scene.levelEntities.push_back(emitter);

    EditorLevelEntity barrel;
    barrel.name = "barrel_1";
    barrel.className = "moveable_barrel";
    barrel.category = EditorEntityCategory::MoveableProp;
    barrel.isDynamic = true;
    EditorLevelEntityPart bp;
    bp.name = "fx";
    bp.modelPath = "fx/barrel_fire.prt";
    bp.origin[0] = 160.0f; bp.origin[1] = 40.0f; bp.origin[2] = 0.0f;
    barrel.parts = { bp };
    scene.levelEntities.push_back(barrel);

    auto addGpuBinding = [&](const char *name, qray::fx::EffectMatchType mt, const char *match) {
        qray::fx::EffectBinding b;
        b.name = name;
        b.matchType = mt;
        b.match = match;
        qray::fx::EffectSlot gpu =
            qray::fx::MakeDefaultEffectSlot(qray::fx::EffectSlotType::GpuParticles);
        gpu.trigger = qray::fx::EffectSlotTrigger::Continuous;
        gpu.gpu.emitter.spawnRate = 12.0f;
        b.slots = { gpu };
        doc.bindings.push_back(b);
    };
    addGpuBinding("b_static", qray::fx::EffectMatchType::Classname, "func_static");
    addGpuBinding("b_tip", qray::fx::EffectMatchType::Model, "flame_tip.lwo");
    addGpuBinding("b_imp", qray::fx::EffectMatchType::Classname, "monster_imp");
    addGpuBinding("b_emitter", qray::fx::EffectMatchType::Classname, "func_emitter");
    addGpuBinding("b_barrel_prt", qray::fx::EffectMatchType::ParticleDecl, "barrel_fire.prt");
}

bool TestCollectLevelEntityFxObservationsAndRuntimeStep()
{
    EditorSceneRuntime rt;
    qray::fx::EntityEffectsDocument doc;
    BuildLevelEntityFxTestFixture(rt.scene, doc);
    rt.entityEffectsRuntime.SetDocument(doc);

    const uint32_t defaultMask = (1u << uint32_t(EditorEntityCategory::LightFixture)) |
                                 (1u << uint32_t(EditorEntityCategory::Environment)) |
                                 (1u << uint32_t(EditorEntityCategory::MoveableProp));
    std::vector<qray::fx::EntityObservation> obsDefault;
    CollectLevelEntityFxObservations(rt.scene, rt.entityEffectsRuntime,
                                     { true, defaultMask }, obsDefault);

    bool ok = Check(obsDefault.size() == 4u, "default mask collects 4 observations (skips monster_imp)");
    const uint64_t idE0P0 = MakeLevelEntityFxInstanceId(0u, 1u);
    const uint64_t idE0P1 = MakeLevelEntityFxInstanceId(0u, 2u);
    const uint64_t idE1P1 = MakeLevelEntityFxInstanceId(1u, 2u);
    const uint64_t idE2 = MakeLevelEntityFxInstanceId(2u, 0u);
    const uint64_t idE3P0 = MakeLevelEntityFxInstanceId(3u, 1u);

    if (obsDefault.size() == 4u)
    {
        const auto &o0 = obsDefault[0];
        ok &= Check(o0.instanceId == idE0P0, "entity 0 part 0 stable instanceId");
        ok &= Check(o0.classname != nullptr && std::string(o0.classname) == "func_static",
                    "entity 0 part 0 carries classname");
        ok &= Check(Near(o0.origin[0], 2.0f) && Near(o0.origin[1], 0.0f) && Near(o0.origin[2], 1.0f),
                    "entity 0 part 0 converts origin to meters");
        ok &= Check(Near(o0.forward[0], 0.0f) && Near(o0.forward[1], 1.0f) && Near(o0.forward[2], 0.0f),
                    "entity 0 part 0 extracts rotated forward axis");
        ok &= Check(Near(o0.left[0], -1.0f) && Near(o0.left[1], 0.0f) && Near(o0.left[2], 0.0f),
                    "entity 0 part 0 extracts rotated left axis");
        ok &= Check(obsDefault[1].instanceId == idE0P1 && obsDefault[1].classname == nullptr,
                    "entity 0 part 1 does not duplicate classname");
        ok &= Check(obsDefault[2].instanceId == idE2 && obsDefault[2].model == nullptr,
                    "partless func_emitter collected");
        ok &= Check(obsDefault[3].instanceId == idE3P0 && obsDefault[3].particleDecl != nullptr,
                    "moveable_barrel .prt exposes particleDecl");
    }

    const uint32_t allMask = defaultMask | (1u << uint32_t(EditorEntityCategory::CharacterMonster));
    std::vector<qray::fx::EntityObservation> obsAll;
    CollectLevelEntityFxObservations(rt.scene, rt.entityEffectsRuntime,
                                     { true, allMask }, obsAll);
    ok &= Check(obsAll.size() == 5u, "enabling CharacterMonster adds monster_imp");
    if (obsAll.size() == 5u)
    {
        ok &= Check(obsAll[0].instanceId == idE0P0 && obsAll[1].instanceId == idE0P1 &&
                        obsAll[3].instanceId == idE2 && obsAll[4].instanceId == idE3P0,
                    "instanceIds stay invariant when category filter changes");
        ok &= Check(obsAll[2].instanceId == idE1P1, "monster_imp skips hidden part 0");
    }

    std::vector<qray::fx::EntityObservation> obsStaticOnly;
    CollectLevelEntityFxObservations(rt.scene, rt.entityEffectsRuntime,
                                     { false, allMask }, obsStaticOnly);
    ok &= Check(obsStaticOnly.size() == 3u, "hiding dynamic entities keeps static/baked only");
    if (obsStaticOnly.size() == 3u)
    {
        ok &= Check(obsStaticOnly[0].instanceId == idE0P0 && obsStaticOnly[1].instanceId == idE0P1 &&
                        obsStaticOnly[2].instanceId == idE2,
                    "static entity instanceIds remain unchanged when dynamics hidden");
    }

    const QrInstance dummyInstance = reinterpret_cast<QrInstance>(uintptr_t(0x7788));
    const float camUnits[3] = { 0.0f, 0.0f, 0.0f };
    rt.StepEntityEffects(dummyInstance, camUnits, 0.016f, obsDefault.data(), obsDefault.size(),
                         nullptr);
    std::vector<QrParticleEmitterInfo> emitters;
    std::vector<QrVectorFieldVolume> fields;
    rt.entityEffectsRuntime.CollectGpuEmitters(emitters, fields, 16u);
    ok &= Check(emitters.size() == 4u, "StepEntityEffects emits 4 live GPU emitters from levelEntities");
    if (!emitters.empty())
    {
        ok &= Check(Near(emitters[0].burst.origin.data[0], 2.0f) &&
                        Near(emitters[0].burst.direction.data[1], 1.0f),
                    "rotated levelEntity emitter inherits metric origin and rotated direction");
    }
    return ok;
}

bool CheckNativeEffectSuppressAndRadius()
{
    bool ok = true;
    EditorNativeEffectFrame nf;
    nf.hasEffect = true;
    qray::fx::EffectBinding b;
    ok &= Check(ShouldSuppressEntityFxPreviewModel(false, nf, true, nullptr, true),
                "suppresses preview model when no wanted model exists");
    ok &= Check(!ShouldSuppressEntityFxPreviewModel(true, nf, true, &b, true),
                "keeps wanted preview model visible by default");
    nf.hidePreviewModel = true;
    ok &= Check(ShouldSuppressEntityFxPreviewModel(true, nf, true, &b, false),
                "suppresses preview model when native frame hides it");
    ok &= Check(!ShouldSuppressEntityFxPreviewModel(true, nf, false, &b, false),
                "ignores native hidePreviewModel when native preview is disabled");
    nf.hidePreviewModel = false;
    b.hideOriginal = true;
    ok &= Check(ShouldSuppressEntityFxPreviewModel(true, nf, true, &b, true),
                "suppresses preview model when hideOriginal and applyHideInPreview are enabled");
    ok &= Check(!ShouldSuppressEntityFxPreviewModel(true, nf, true, &b, false),
                "keeps preview model when applyHideInPreview is disabled");
    b.enabled = false;
    ok &= Check(!ShouldSuppressEntityFxPreviewModel(true, nf, true, &b, true),
                "disabled binding does not suppress preview model even with hideOriginal");
    ok &= Check(Near(ComputeNativeEffectPreviewModifiers(&b, true).lightIntensityScale, 1.0f, 1e-5f),
                "disabled binding restores default identity native modifiers");

    EditorNativeEffectFrame rf;
    EditorNativeEffectSprite s;
    s.origin[0] = 20.0f;
    s.width = 8.0f;
    s.height = 6.0f;
    rf.sprites.push_back(s);
    const float est = EstimateNativeEffectReferenceRadiusUnits(rf);
    ok &= Check(Near(est, 25.0f, 1e-3f),
                "EstimateNativeEffectReferenceRadiusUnits uses local sprite half-diagonal");
    rf.referenceRadiusUnits = 42.0f;
    ok &= Check(Near(EstimateNativeEffectReferenceRadiusUnits(rf), 42.0f, 1e-3f),
                "EstimateNativeEffectReferenceRadiusUnits honors explicit referenceRadiusUnits");
    return ok;
}

bool CheckNativeEffectRasterAndRaytracedGeometry(const EntityFxPreviewFrame &previewFrame,
                                                 const EditorCameraBasis &cam)
{
    bool ok = true;
    EditorNativeEffectFrame nf;
    nf.hasEffect = true;
    EditorNativeEffectSprite nearSp;
    nearSp.materialName = "fx/fire";
    nearSp.origin[1] = 10.0f;
    nearSp.width = 4.0f;
    nearSp.height = 4.0f;
    nearSp.color[0] = 1.0f;
    nearSp.color[1] = 0.5f;
    nearSp.color[2] = 0.0f;
    nearSp.color[3] = 0.8f;
    nearSp.emissive = 2.0f;
    nearSp.blend = EditorNativeEffectBlend::Additive;

    EditorNativeEffectSprite farSp = nearSp;
    farSp.origin[1] = 20.0f;
    farSp.orientation = EditorNativeEffectOrientation::VelocityAligned;
    farSp.axisUp[0] = 1.0f;
    farSp.axisUp[2] = 0.0f;

    EditorNativeEffectSprite customSp;
    customSp.materialName = "fx/ring";
    customSp.orientation = EditorNativeEffectOrientation::CustomQuad;
    customSp.blend = EditorNativeEffectBlend::Alpha;
    customSp.width = 6.0f;
    customSp.height = 6.0f;

    EditorNativeEffectSprite beamSp;
    beamSp.materialName = "fx/beam";
    beamSp.orientation = EditorNativeEffectOrientation::Beam;
    beamSp.origin[0] = -4.0f;
    beamSp.origin[1] = -10.0f;
    beamSp.endOrigin[0] = 12.0f;
    beamSp.endOrigin[1] = -10.0f;
    beamSp.width = 2.0f;
    beamSp.blend = EditorNativeEffectBlend::AdditiveOne;

    nf.sprites = { nearSp, farSp, customSp, beamSp };

    EditorNativeEffectMesh rasterMesh;
    rasterMesh.materialName = "fx/shell";
    rasterMesh.vertices.resize(3u);
    rasterMesh.vertices[0].position[0] = 0.0f;
    rasterMesh.vertices[1].position[0] = 40.0f;
    rasterMesh.vertices[2].position[1] = 40.0f;
    rasterMesh.vertices[0].normal[2] = 1.0f;
    rasterMesh.vertices[1].normal[2] = 1.0f;
    rasterMesh.vertices[2].normal[2] = 1.0f;
    rasterMesh.indices = { 0u, 1u, 2u };
    rasterMesh.blend = EditorNativeEffectBlend::Opaque;
    nf.meshes.push_back(rasterMesh);

    EditorNativeEffectMesh rtMesh = rasterMesh;
    rtMesh.raytraced = true;
    rtMesh.twoSided = true;
    rtMesh.emissive = 1.5f;
    rtMesh.blend = EditorNativeEffectBlend::AlphaTested;
    nf.meshes.push_back(rtMesh);

    NativeEffectPreviewModifiers mods;
    mods.colorScale = 2.0f;
    mods.emissiveScale = 1.5f;
    mods.vertexColorGamma = true;

    std::vector<NativeEffectRasterBatch> batches;
    BuildNativeEffectRasterBatches(nf, previewFrame, cam, mods, batches);
    ok &= Check(batches.size() == 4u,
                "BuildNativeEffectRasterBatches emits opaque mesh before merged/sorted translucent sprites");
    if (batches.size() == 4u)
    {
        ok &= Check(batches[0].materialName == "fx/shell",
                    "opaque raster mesh is emitted before translucent sprites");
        ok &= Check(batches[1].materialName == "fx/fire" && batches[1].vertices.size() == 8u,
                    "adjacent matching additive sprites merge into one batch");
        ok &= Check(batches[2].materialName == "fx/ring" && batches[3].materialName == "fx/beam",
                    "remaining translucent sprites preserve far-to-near order");
        if (batches[1].vertices.size() == 8u)
        {
            const float yFirst = batches[1].vertices[0].position[1];
            const float ySecond = batches[1].vertices[4].position[1];
            ok &= Check(yFirst > ySecond,
                        "translucent sprites sort far-to-near along camera forward");
            ok &= Check(Near(batches[1].color[0], 6.0f, 1e-3f),
                        "HDR batch color captures colorScale * emissive * emissiveScale peak");
            const uint32_t packed = batches[1].vertices[0].packedColor;
            const uint32_t green8 = (packed >> 8u) & 0xFFu;
            const float expectedGamma = std::pow(0.5f, 1.0f / 2.2f) * 255.0f;
            ok &= Check(std::fabs(float(green8) - expectedGamma) <= 1.5f,
                        "packedColor encodes linear RGB with inverse gamma for RsRasterizer.vert");
        }
    }

    mods.hideOriginal = true;
    BuildNativeEffectRasterBatches(nf, previewFrame, cam, mods, batches);
    ok &= Check(batches.empty(),
                "hideOriginal skips affected native sprites and raster meshes");

    mods.hideOriginal = false;
    std::vector<NativeEffectRaytracedMeshUpload> rtOut;
    BuildNativeEffectRaytracedMeshes(nf, previewFrame, mods, rtOut);
    ok &= Check(rtOut.size() == 1u && rtOut[0].vertices.size() == 6u &&
                    rtOut[0].indices.size() == 6u,
                "twoSided raytraced mesh duplicates vertices and reverses backface indices");
    if (rtOut.size() == 1u && rtOut[0].vertices.size() == 6u)
    {
        ok &= Check(Near(rtOut[0].vertices[3].normal[2], -1.0f, 1e-4f) &&
                        rtOut[0].indices[4] == 5u && rtOut[0].indices[5] == 4u,
                    "duplicated raytraced backface negates normals and flips winding");
        ok &= Check(Near(rtOut[0].vertices[1].position[0], 0.5f, 1e-4f),
                    "raytraced mesh converts local units at visualScale to world meters");
    }
    return ok;
}

bool CheckNativeEffectLightsAndDistortions(const EntityFxPreviewFrame &previewFrame)
{
    bool ok = true;
    EditorNativeEffectFrame nf;
    nf.hasEffect = true;
    EditorNativeEffectLight l;
    l.origin[0] = 4.0f;
    l.color[0] = 1.0f;
    l.color[1] = 0.5f;
    l.color[2] = 0.2f;
    l.intensity = 100.0f;
    l.radius = 10.0f;
    l.isSpot = true;
    l.direction[0] = 1.0f;
    l.coneInnerDeg = 20.0f;
    l.coneOuterDeg = 40.0f;
    nf.lights.push_back(l);

    EditorNativeEffectDistortion dShock;
    dShock.type = QR_DISTORTION_TYPE_SHOCKWAVE;
    dShock.origin[0] = 4.0f;
    dShock.radius = 20.0f;
    dShock.height = 8.0f;
    dShock.frequency = 6.0f;
    dShock.speed = 2.0f;
    dShock.seed = 0.75f;
    nf.distortions.push_back(dShock);

    EditorNativeEffectDistortion dBox;
    dBox.type = QR_DISTORTION_TYPE_HEAT_BOX;
    dBox.boxSize[0] = 40.0f;
    dBox.boxSize[1] = 20.0f;
    dBox.boxSize[2] = 10.0f;
    nf.distortions.push_back(dBox);

    qray::fx::EffectBinding binding;
    binding.hideOriginal = true;
    binding.keepOriginalLight = true;
    binding.originalLightColorTint[0] = 0.5f;
    binding.originalLightIntensityScale = 2.0f;
    binding.originalLightRadiusScale = 1.5f;
    const NativeEffectPreviewModifiers modsKeep =
        ComputeNativeEffectPreviewModifiers(&binding, true);

    std::vector<EditorLight> lights;
    BuildNativeEffectPreviewLights(nf, previewFrame, modsKeep, 7u, lights);
    ok &= Check(lights.size() == 1u,
                "keepOriginalLight preserves native light when hideOriginal is set");
    if (lights.size() == 1u)
    {
        ok &= Check(Near(lights[0].position[0], 2.0f, 1e-4f),
                    "local light origin scales by visualScale");
        ok &= Check(Near(lights[0].intensity, 50.0f, 1e-3f),
                    "local light intensity scales by visualScale^2 * originalLightIntensityScale");
        ok &= Check(Near(lights[0].radius, 7.5f, 1e-4f),
                    "local light radius scales by visualScale * originalLightRadiusScale");
        ok &= Check(Near(lights[0].tint[0], 0.5f, 1e-4f) && lights[0].spot &&
                        lights[0].cluster == 7u,
                    "light applies originalLightColorTint, spot flag, and default cluster");
    }

    binding.keepOriginalLight = false;
    const NativeEffectPreviewModifiers modsDrop =
        ComputeNativeEffectPreviewModifiers(&binding, true);
    BuildNativeEffectPreviewLights(nf, previewFrame, modsDrop, 7u, lights);
    ok &= Check(lights.empty(),
                "hideOriginal without keepOriginalLight suppresses native lights");

    std::vector<QrDistortionPrimitive> dist;
    BuildNativeEffectPreviewDistortions(nf, previewFrame, NativeEffectPreviewModifiers{}, dist);
    ok &= Check(dist.size() == 2u, "builds both shockwave and heat box distortion primitives");
    if (dist.size() == 2u)
    {
        ok &= Check(Near(dist[0].position.data[0], 2.0f / kEditorUnitsPerMeter, 1e-4f) &&
                        Near(dist[0].radius, 10.0f / kEditorUnitsPerMeter, 1e-4f) &&
                        Near(dist[0].frequency, 12.0f, 1e-4f) &&
                        Near(dist[0].speed, 1.0f, 1e-4f) &&
                        Near(dist[0].seed, 0.75f, 1e-4f),
                    "shockwave distortion scales position/radius/frequency/speed to world meters");
        ok &= Check(dist[1].type == QR_DISTORTION_TYPE_HEAT_BOX &&
                        Near(dist[1].axis.data[0], 10.0f / kEditorUnitsPerMeter, 1e-4f) &&
                        Near(dist[1].height, 5.0f / kEditorUnitsPerMeter, 1e-4f),
                    "heat box distortion converts boxSize to metric half-extents and height");
    }
    BuildNativeEffectPreviewDistortions(nf, previewFrame, modsDrop, dist);
    ok &= Check(dist.empty(), "hideOriginal suppresses affected native distortions");
    return ok;
}

bool CheckNativeEffectAdapterRoundTrip()
{
    const EditorFormatAdapter *prev = GetEditorFormatAdapter();
    const bool hadPrev = prev != nullptr;
    EditorFormatAdapter saved = hadPrev ? *prev : EditorFormatAdapter{};

    static int s_resetCalls = 0;
    s_resetCalls = 0;
    EditorFormatAdapter adapter;
    adapter.evaluateNativeEffectPreview = [](const EditorNativeEffectEvalRequest &req,
                                             EditorNativeEffectFrame &out) -> bool {
        out.hasEffect = (req.matchKey == "imp_fireball");
        out.isOneShotEvent = (req.eventFilter == "impact");
        return out.hasEffect;
    };
    adapter.resetNativeEffectPreview = []() { ++s_resetCalls; };
    RegisterEditorFormatAdapter(adapter);

    const EditorFormatAdapter *active = GetEditorFormatAdapter();
    bool ok = Check(active != nullptr && active->evaluateNativeEffectPreview != nullptr &&
                        active->resetNativeEffectPreview != nullptr,
                    "EditorFormatAdapter stores native effect preview hooks");
    if (ok)
    {
        EditorNativeEffectEvalRequest req;
        req.matchKey = "imp_fireball";
        req.eventFilter = "impact";
        EditorNativeEffectFrame out;
        ok &= Check(active->evaluateNativeEffectPreview(req, out) && out.hasEffect &&
                        out.isOneShotEvent,
                    "registered evaluateNativeEffectPreview hook returns expected native frame");
        active->resetNativeEffectPreview();
        ok &= Check(s_resetCalls == 1, "registered resetNativeEffectPreview hook invokes callback");
    }

    if (hadPrev)
    {
        RegisterEditorFormatAdapter(saved);
    }
    else
    {
        UnregisterEditorFormatAdapter();
    }
    return ok;
}

bool TestNativeEffectPreviewPipelineAndModifiers()
{
    const EditorCameraBasis cam = MakeEntityFxTestCamera();
    const float centerUnits[3] = { 0.0f, 0.0f, 0.0f };
    const float identityRot[3][3] = {
        { 1.0f, 0.0f, 0.0f },
        { 0.0f, 1.0f, 0.0f },
        { 0.0f, 0.0f, 1.0f },
    };
    const float zeroVec[3] = {};
    const EntityFxPreviewFrame previewFrame =
        BuildEntityFxPreviewFrame(centerUnits, 0.5f, identityRot, zeroVec, zeroVec, false);

    bool ok = Check(Near(previewFrame.visualScale, 0.5f, 1e-5f),
                    "BuildEntityFxPreviewFrame keeps modelScale when hasModel is false");
    ok &= CheckNativeEffectSuppressAndRadius();
    ok &= CheckNativeEffectRasterAndRaytracedGeometry(previewFrame, cam);
    ok &= CheckNativeEffectLightsAndDistortions(previewFrame);
    ok &= CheckNativeEffectAdapterRoundTrip();
    return ok;
}

constexpr TestFn kTests[] = {
    TestMarqueeVisibilityAndSelection,
    TestMixedAggregationAndBatchOverwrite,
    TestEmitterMixedAggregationAndEdgeCases,
    TestGroupEditEmitterDirPreservation,
    TestMixedStyleAggregationAndSteadyVsNone,
    TestImGuiMixedQuestionRenderingAndEdit,
    VerifyEmitterNameCandidatesAndReset,
    VerifyAssetReadIgnoresDirectory,
    TestLevelDocumentStandardAndCustomLightsRoundTrip,
    TestBaselineCustomAndMapLightGuards,
    TestColocatedExtraClaimPrefersClassName,
    TestSmoothGlossFeathering,
    TestStrictLumaFeatherRadius,
    TestBrushStrokeEvaluation,
    TestBrushMaskYamlRoundTrip,
    TestGlossMultiBlockBlendAndBakeInvalidation,
    TestComputeMaskEdgeCases,
    TestEmissiveBrushBake,
    TestEditorUiOverlayAndBrushCanvas,
    TestAiTextureGenerationAndButton,
    TestPickSceneFaceSkipsDisabledMaterials,
    TestEmitClippedAabbOutlineProjects12Edges,
    TestAliasModelWorldBounds,
    TestHighResNormalBakePreservesDetail,
    TestBakeNormalPreservesEmbeddedPbrMasks,
    TestParallaxHeightBakeUploadAndYamlRoundTrip,
    TestBakeInvalidateTexturePreservesUnrelatedMapBakes,
    TestMaterialYamlClearAndDefaultResetRoundTrip,
    TestHeatHazeYamlRoundTrip,
    TestLightClipboardCopy,
    TestLightClipboardPaste,
    TestAiLocalConfigAndUpscaleFit,
    TestAiHeightToNormalAndInvertHeight,
    TestAiGlossAndEmissiveAdjustments,
    TestAiCppLotusPrepAndWorker,
    TestAiWorkerProtocolAndVramBudget,
    TestAiModelDownloadSpecsAndSha256,
    TestLevelEffectsYamlAndLavaClustering,
    TestSpriteEmitterLevelEffectsAndMarkers,
    TestSpriteMarkerEmittersAutoInit,
    TestRealPlksrUpscaleAdjustmentsAndLiveWorker,
    TestPbrFusionBilateralAndSyncedHeightNormal,
    TestPbrFusionPrepDetrendAndLiveWorker,
    TestEditorGuiSpacingAndButtonFitConsistency,
    TestLazyBspLightExtraction,
    TestAutoMapLightExtensionAndExtraction,
    TestAutoMapLightsNewAndOldLevelSession,
    TestAliasTorchDlightAndLevelLightsSwitch,
    TestMapLightClassGroupEdit,
    TestIsLightPreservesTextureAlbedo,
    TestKelvinColorConversionAndWidget,
    TestForceRasterizeAliasModels,
    TestProtectedModelLightsAndRegeneration,
    TestLocalLightVolumesYamlAndAutoGen,
    TestMaterialEmissionScaleByLightBrightness,
    TestMaterialParticleMediumYamlRoundTrip,
    TestSceneMaterialMediumVolumesBspLeaves,
    TestSceneMaterialMediumVolumesFallbackRaycastAndRuntimeSync,
    TestGlossMapMasksMetalnessBake,
    TestAiGeminiCloudClientAndConfig,
    TestUnifiedEffectsVfxModeTabsAndRouting,
    TestEditorCosmicCirrusAndPlanetSettings,
    TestDecorationsLayerEndToEnd,
    TestUndoRedoHistory,
    TestEditorLevelFogEnabledRoundTrip,
    TestDismemberYamlRoundTrip,
    TestBoundedPlaneSingleLimbAndCaps,
    TestClickPickCutPlacement,
    TestConnectedTwoLegsSingleLegCutAndFlipInvariance,
    TestDismemberExplodedParentCutVisualOffset,
    TestSharedEditorTransformGizmo,
    TestCutPlaneEuler3AxisAndBackwardCompat,
    TestRootBodyHangingArmCutKeepsLargerTorso,
    TestDismemberPresetAndCutClipboard,
    TestEditorFieldCatalogAndLocalization,
    TestEditorEscapeDismissesActiveWindowWithoutExiting,
    TestCompoundDtalDirectionalMerge,
    TestDynamicMeshCoplanarAreaLightMerge,
    TestCastAreaLightDisablesNestedDtalSettings,
    TestMapLightGroupEditAllProperties,
    TestSteamDiscoveryAndBrowserLabels,
    TestFormatEditorSwitchModLabels,
    TestLightEditorTabsAndScopedReset,
    TestCompositeOverlayBaseTextureAndUvOverride,
    TestOverlayCacheInvalidateImage,
    TestAutoExposureBoundsInBuildEditorFrameParams,
    TestGiQualityLevelsMapToWave3IllumParams,
    TestAdaptiveRestirSettingsAndScreenshotUi,
    TestSubtractiveAlphaMatteAndOverlayBlendModes,
    TestOverlayCategoryContractAndDefaults,
    TestOverlayInstanceSplittingAndKeys,
    TestOverlayPickingAndMarqueeSelection,
    TestOverlayRtCleanupPresetsAndPerInstanceRestore,
    TestOverlayDisplayParamsAndTracedPbrPromotion,
    TestAuthoredDecalProjectionAndUpload,
    TestOverlayLevelYamlPersistenceAndRuntimeParity,
    TestOverlayUndoRedoAndInitialTab,
    TestSurfaceIslandSplittingAndFaceKeys,
    TestPerSurfaceDisableExcludesRenderAndDtal,
    TestSurfaceGroupsDisableAndYamlParity,
    TestOverlayHostInstanceColorAndGroupColorOverrides,
    TestEditorDisabledAndColorFilters,
    TestSurfaceGroupMaterialOverridesAndPriority,
    TestSurfaceGroupEmissiveTintPixelMath,
    TestSurfaceGroupPerSlotDtalAndMaskSplit,
    TestSurfaceGroupExtendedYamlAndUndoRoundTrip,
    TestUniformFullTextureEmissivePipeline,
    TestUnifiedLightPowerAndGlobalScaling,
    TestUnifiedDlightParity,
    TestEditorMenuBarFpsCounterAndFixedLayout,
    TestPhysicsCollisionBoxesFieldAndHullBuilder,
    TestPhysicsCollisionWireframeClippedDraw,
    TestPhysicsCollisionHostAdapterAndFallbackProps,
    TestSceneRuntimeSuspendResumeGpuResources,
    TestEditorUiSuspendResumeGpuResources,
    TestPromotedGlassWaterOverlaySuppression,
    TestMaterialDocumentIndexedLookup,
    TestGuiComboFilteredVirtualizationAndListFilteredTenRows,
    TestAdapterPreviewModelNormalizationInvariants,
    TestDynamicMeshDtalGlowClippingParity,
    TestDefaultMaterialParamsDoom3Defaults,
    TestDefaultMaterialDefaultsYamlRoundTrip,
    TestColoredGlossTextureSamplesMaxRgb,
    TestDefaultGlossSuppressesEmbeddedPbrMasks,
    TestDeferredGpuPoolMaterialLifecycle,
    TestChromePassThroughOnlyForAuthoredGlossSignals,
    TestLiquidsSettingsAndCameraMedia,
    TestUnifiedEffectsVfxModeTabsAndRouting,
    TestEntityFxPreviewCoordinateBinding,
    TestConfigureEntityEffectsWatchPathsLoadsAndClears,
    TestFinalizeEditorGlowUniformity,
    TestUniformGlowUnbindingAndEnergyPreservation,
    TestBuildPreparedEditorEmissiveBatchGroupingAndAlias,
    TestBuildPreparedEditorEmissiveBatchStrictFixtureRules,
    TestEditorSurfaceHasAnimatedTcMods,
    TestSurfaceGenerateAsAndDlightRadiusYaml,
    TestSurfaceDlightCentroidClustering,
    TestEditorCameraSpeedWheelAdjust,
    TestEditorParallelForAndWorkerCount,
    TestParallelOverlayUploadOrderDeterminism,
    TestResolveBaseEffectsYamlAndBuiltInCatalogPolicy,
    TestRuntimeStepEntityEffectsResolvesParticleTexture,
    TestExtraMaterialCatalogAndYamlPersistence,
    TestCollectLevelEntityFxObservationsAndRuntimeStep,
    TestNativeEffectPreviewPipelineAndModifiers,
};

} // namespace

int main()
{
    for (TestFn test : kTests)
    {
        if (!test())
        {
            return 1;
        }
    }
    std::printf("All EditorMultiSelectTests passed.\n");
    return 0;
}
