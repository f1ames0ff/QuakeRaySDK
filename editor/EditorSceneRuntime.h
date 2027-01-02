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

#include <cstdint>
#include <functional>
#include <string>
#include <string_view>
#include <unordered_map>
#include <unordered_set>
#include <vector>

#include <qray/qray.h>
#include <qray/sprite_effects.h>
#include <qray/entity_effects.h>

#include "Assets.h"
#include "EditorDecorations.h"
#include "EditorDtalPipeline.h"
#include "EditorMaterial.h"
#include "EditorOverlayPipeline.h"
#include "EditorParticles.h"
#include "EditorSession.h"
#include "EditorSettings.h"
#include "Scene.h"

using EditorRuntimeLogFn = std::function<void(const char *)>;

struct EditorDynamicMaterialResult
{
    EditorMaterialParams params;
    QrMaterial surfaceMaterial = QR_NO_MATERIAL;
    QrMaterial lightMaterial = QR_NO_MATERIAL;
    EditorMaterialEmission emission;
    bool hasAuthoredOverride = false;
    bool suppressBaseEmission = false;
    bool emitRayOnly = false;
};

struct EditorLevelApplyResult
{
    bool hasSky = false;
    bool hasFog = false;
    bool hasLights = false;
    bool hasEffects = false;
    bool hasLocalVolumes = false;
    bool hasOverlays = false;
    bool hasSurfaces = false;
    bool replacedStandardLights = false;
    // Sprite emitters created on load for map FX markers that had none in the file.
    size_t generatedMarkerEffects = 0;
    EditorLevelDocument::ReadResult read;
};

struct EditorDecorationBuildContext
{
    QrInstance instance = nullptr;
    const uint8_t *palette768 = nullptr;
    const EditorMaterialsDocument *activeMaterialsDoc = nullptr;
    const EditorMaterialsDocument *baseMaterialsDoc = nullptr;
    EditorRuntimeLogFn log;
};

struct EditorLevelEntityPreviewOptions
{
    uint32_t categoryMask = 0xFFFFFFFFu;
    bool animate = true;
    uint32_t maxGeometries = 512u;
    int32_t maxDtalLights = 64;
    const uint8_t *palette768 = nullptr;
    const EditorMaterialsDocument *activeMaterialsDoc = nullptr;
    const EditorMaterialsDocument *baseMaterialsDoc = nullptr;
    std::vector<EditorEmissiveLight> *outDynamicDtalLights = nullptr;
    EditorRuntimeLogFn log;
};

struct EditorLevelEntityPickHit
{
    bool hit = false;
    int32_t entityIndex = -1;
    int32_t partIndex = -1;
    int32_t sectionIndex = -1;
    float distance = 0.0f;
    std::string materialName;
    std::string linkedLightEntityName;
};

bool ComputeEditorJointDeltaTransform(
    const std::vector<EditorPreviewModelJointPose> &baseJoints,
    const std::vector<EditorPreviewModelJointPose> &animJoints,
    std::string_view jointName,
    const float rootOrigin[3], const float rootRotation[3][3],
    float ioOrigin[3], float ioRotation[3][3]);

struct EditorResolvedMediumVolume
{
    std::string materialName;
    EditorParticleMediumType kind = EditorParticleMediumType::None;
    float boundsMinUnits[3] = {};
    float boundsMaxUnits[3] = {};
    QrMediumVolume gpuVolume = {};
};

enum class EditorMaterialUpdateTier : uint8_t
{
    None = 0,
    GpuOnlyFast,
    GpuWithSecondary,
    FullStaticUpload,
};

struct EditorMaterialUpdatePlan
{
    EditorMaterialUpdateTier tier = EditorMaterialUpdateTier::None;
    bool needsCpuBake = false;
    bool needsDtalRebuild = false;
    bool needsMediumVolumes = false;
    bool needsTexCoordUpdate = false;
    std::vector<size_t> dirtySurfaces;
    std::vector<size_t> dirtyTexCoordSurfaces;
};

struct EditorIncrementalUpdateResult
{
    bool didFullStaticUpload = false;
    bool didDtalRebuild = false;
};

void BuildSceneMaterialMediumVolumes(const EditorScene &scene,
                                     const EditorMaterialTable &materials,
                                     std::vector<EditorResolvedMediumVolume> &outVolumes);

void ApplyEditorResolutionParams(QrInstance instance, const EditorRenderSettings &settings,
                                 uint32_t clientWidth, uint32_t clientHeight,
                                 QrDrawFrameRenderResolutionParams &out);

class EditorSceneRuntime
{
public:
    EditorScene scene;
    EditorMaterialTable materials;
    EditorMaterialBakes materialBakes;
    EditorMaterialBakes dynamicMaterialBakes;
    EditorRenderSettings settings;
    EditorSunState sun;
    double celestialClockSeconds = 0.0;
    std::vector<EditorLight> customLights;
    std::vector<EditorLevelEffect> levelEffects;
    bool hasSavedEffects = false;
    qray::fx::Runtime levelEffectsRuntime;
    double levelEffectsSimTime = 0.0;
    std::vector<EditorLevelEffect> syncedLevelEffects;
    bool levelEffectsCallbacksBound = false;
    qray::fx::EntityEffectsRuntime entityEffectsRuntime;
    double entityEffectsSimTime = 0.0;
    bool entityEffectsCallbacksBound = false;
    std::vector<qray::fx::EntityEffectLightOutput> entityEffectLightsScratch;
    std::vector<QrParticleEmitterInfo> extraPreviewEmitters;
    std::vector<QrVectorFieldVolume> extraPreviewVectorFields;
    std::vector<EditorLocalLightVolume> localLightVolumes;
    bool hasSavedLocalVolumes = false;
    EditorOverlayLevelState overlayState;
    bool hasSavedOverlays = false;
    std::vector<EditorAuthoredDecalMesh> authoredDecalMeshes;
    EditorSurfaceLevelState surfaceState;
    bool hasSavedSurfaces = false;
    std::vector<EditorEmissiveLight> emissiveLights;
    std::vector<EditorGeneratedLightBase> generatedLightBases;
    std::vector<EditorEmitterLightOverride> emitterLightOverrides;
    std::vector<EditorParticleEmitterDef> particleEmitters;
    std::vector<EditorEffectBindingDef> levelEffectBindings;
    std::vector<EditorVectorFieldDef> vectorFields;
    std::unordered_map<std::string, QrVectorField> vectorFieldCache;
    bool particlesDirty = true;
    std::vector<EditorResolvedMediumVolume> resolvedMediumVolumes;
    bool mediumVolumesDirty = true;
    std::vector<EditorModelDecoration> decorations;
    bool hasSavedDecorations = false;
    std::unordered_map<std::string, EditorPreviewModel> decorationModelCache;
    int32_t liveDynamicDecorationIndex = -1;
    std::vector<QrMaterial> textureMaterials;
    std::vector<EditorMaterialEmission> textureEmissions;
    std::unordered_map<std::string, int32_t> textureIndexByName;
    std::unordered_set<std::string> missingExternalTextures;
    EditorOverlayCache overlayCache;
    QrMaterial skySolidMaterial = QR_NO_MATERIAL;
    QrMaterial skyAlphaMaterial = QR_NO_MATERIAL;
    QrMaterial skyboxMaterials[6] = {
        QR_NO_MATERIAL, QR_NO_MATERIAL, QR_NO_MATERIAL,
        QR_NO_MATERIAL, QR_NO_MATERIAL, QR_NO_MATERIAL,
    };
    uint32_t skyboxWidths[6] = {};
    uint32_t skyboxHeights[6] = {};
    bool hasSkybox = false;

    bool LoadBspSceneMemory(const std::vector<uint8_t> &bytes, const std::string &sourceName,
                            const uint8_t *palette768, const EditorSceneLoadOptions &options,
                            std::string &error);
    bool ExtractBspLightsMemory(const std::vector<uint8_t> &bytes, const std::string &sourceName,
                                const EditorSceneLoadOptions &options, std::string &error);

    void ApplySceneRenderDefaults();
    EditorMaterialParams DefaultMaterialParamsFor(const std::string &name,
                                                  const EditorAssetSource *assets = nullptr) const;
    void ApplyMaterialsDocuments(const EditorMaterialsDocument &activeDoc,
                                 const EditorMaterialsDocument *baseDoc,
                                 size_t *outLoaded = nullptr, size_t *outInherited = nullptr,
                                 const EditorAssetSource *assets = nullptr);
    int ApplyConfigText(const std::string &text);
    EditorLevelApplyResult ApplyLevelDocument(const EditorLevelDocument &levelDoc,
                                              const std::string &levelKey);
    void ReapplyGeneratedLights();

    static bool BuildPoolMaterialCreateInfo(const EditorTexture &texture,
                                            std::vector<uint8_t> &outRme,
                                            EditorMaterialEmission &outEmission,
                                            QrMaterialCreateInfo &outInfo);
    static bool CreatePoolMaterial(QrInstance instance, const EditorTexture &texture,
                                   QrMaterial &outMaterial, EditorMaterialEmission &outEmission);
    static QrGeometryPassThroughType PassThroughTypeForSurface(EditorSurfaceKind kind);

    bool CreateTextureMaterials(QrInstance instance, const EditorAssetSource &assets,
                                const EditorRuntimeLogFn &log = {});
    int32_t TextureIndexByName(const std::string &name) const;
    int32_t ResolveOrLoadTexture(QrInstance instance, const EditorAssetSource &assets,
                                 const std::string &name, bool createGpuPoolMaterial = true);
    QrMaterial SurfaceMaterial(const EditorSurface &surface, QrMaterial fallbackMaterial) const;
    EditorMaterialEmission MaterialEmissionOf(QrMaterial material) const;
    QrMaterial SurfaceMaterialWithOverride(QrInstance instance, const EditorAssetSource &assets,
                                           const EditorSurface &surface,
                                           const EditorMaterialParams &params,
                                           QrMaterial fallbackMaterial);
    EditorDynamicMaterialResult ResolveDynamicMaterial(QrInstance instance,
                                                       const EditorAssetSource &assets,
                                                       const std::string &shaderName,
                                                       const EditorMaterialsDocument *activeDoc,
                                                       const EditorMaterialsDocument *baseDoc,
                                                       bool forceEnvBase = false);
    // Non-copying cached lookup returning a pointer valid until the next cache clear/mutation or unload.
    const EditorDynamicMaterialResult *ResolveDynamicMaterialRef(
        QrInstance instance, const EditorAssetSource &assets, const std::string &shaderName,
        const EditorMaterialsDocument *activeDoc, const EditorMaterialsDocument *baseDoc,
        bool forceEnvBase = false);

    bool UploadStaticGeometry(QrInstance instance, const EditorAssetSource &assets,
                              QrMaterial fallbackMaterial, const EditorRuntimeLogFn &log = {});
    void MarkTextureContentReplaced(int32_t textureIndex);
    bool HasDirtyTextures() const { return !m_dirtyTextureIndices.empty(); }
    EditorMaterialUpdatePlan ClassifyMaterialChanges(bool decorationsChanged = false) const;
    bool ApplyIncrementalMaterialUpdates(QrInstance instance, const EditorAssetSource &assets,
                                         QrMaterial fallbackMaterial,
                                         std::vector<QrMaterial> &outDeferredDestroy,
                                         EditorIncrementalUpdateResult &outResult,
                                         const EditorRuntimeLogFn &log = {});
    bool HasForceRasterizedSurfaces() const;
    bool HasForceRasterizedSetChanged() const;
    void UploadForceRasterizedSurfaces(QrInstance instance) const;
    void BuildEmissiveLights(QrInstance instance, const EditorAssetSource &assets,
                             QrMaterial fallbackMaterial, const EditorRuntimeLogFn &log = {});
    bool UploadWorldClusters(QrInstance instance, const EditorRuntimeLogFn &log = {});

    void CreateSkyboxMaterials(QrInstance instance, const EditorAssetSource &assets,
                               const EditorRuntimeLogFn &log = {});
    void CreateScrollingSkyMaterials(QrInstance instance, const EditorAssetSource &assets,
                                     const EditorRuntimeLogFn &log = {});
    void UploadSky(QrInstance instance, const float cameraOrigin[3], double timeSeconds,
                   float skyDistance) const;
    void UploadWorldOverlays(
        QrInstance instance, const EditorAssetSource &assets, const EditorCameraBasis &cam,
        float timeSeconds,
        const std::vector<const std::vector<EditorTexture> *> *extraTextureLists = nullptr);

    void AdvanceCelestialClock(float deltaSeconds);
    void UploadSun(QrInstance instance, const EditorRuntimeLogFn &log = {}) const;
    static QrResult UploadSingleLight(QrInstance instance, const EditorLight &light,
                                      uint64_t uniqueID, float styleScale = 1.0f);
    QrResult UploadLights(QrInstance instance, double timeSeconds, bool animateLightStyles,
                          const EditorRuntimeLogFn &log = {},
                          bool skipDynamicEntityLights = false) const;
    QrResult UploadEmissiveLights(
        QrInstance instance, float timeSeconds,
        const std::vector<EditorEmissiveLight> *extraDynamicLights = nullptr,
        const EditorRuntimeLogFn &log = {}) const;
    QrResult UploadDistortions(QrInstance instance,
                               const std::vector<QrDistortionPrimitive> *extraPrimitives = nullptr) const;

    void SyncLevelEffectsRuntime();
    void StepAndUploadLevelEffects(QrInstance instance, const float cameraUnits[3],
                                     float deltaSeconds);
    void SyncEntityEffectsCallbacks();
    void ConfigureEntityEffectsWatchPaths(const std::string &activePath,
                                          const std::string &basePath = {});
    bool PollEntityEffectsHotReload(double nowSeconds, float intervalSeconds = 0.25f,
                                    std::string *outSummary = nullptr);
    bool ReloadEntityEffectsNow(std::string *outSummary = nullptr);
    void StepEntityEffects(QrInstance instance, const float cameraUnits[3], float deltaSeconds,
                           const qray::fx::EntityObservation *entities = nullptr,
                           size_t entityCount = 0);
    void UploadParticleSystems(QrInstance instance, const EditorAssetSource &assets,
                               bool force = false, const EditorRuntimeLogFn &log = {});
    void UploadMediumVolumes(QrInstance instance,
                             const std::vector<QrMediumVolume> *extraMeterVolumes = nullptr,
                             const EditorRuntimeLogFn &log = {});
    void SpawnPresetBurst(QrInstance instance, EditorParticlePreset preset,
                          const float originUnits[3], const float normal[3],
                          float scale = 1.0f, float emissionScale = 1.0f,
                          float impactEnergy = 1.0f) const;
    void SpawnLiquidSplash(QrInstance instance, EditorParticleMediumType liquid,
                           const float originUnits[3], const float normal[3],
                           float sizeScale, float impactEnergy = 1.0f) const;
    void DestroyVectorFields(QrInstance instance);

    void CaptureBaseSceneCounts();
    size_t BaseOverlaySurfaceCount() const;
    void RebuildAuthoredDecalCache();
    void ClearOverlayRuntimeState();
    void RebuildSurfaceMask();
    void ClearSurfaceRuntimeState();
    bool IsFaceRenderEnabled(size_t surfaceIndex, size_t faceIndex) const;
    bool IsFaceDtalEnabled(size_t surfaceIndex, size_t faceIndex) const;
    bool IsFaceDlightEnabled(size_t surfaceIndex, size_t faceIndex) const;
    bool IsIslandRenderEnabled(size_t islandIndex) const;
    bool IsIslandDtalEnabled(size_t islandIndex) const;
    bool IsIslandDlightEnabled(size_t islandIndex) const;
    float FaceDlightMergeRadius(size_t surfaceIndex, size_t faceIndex) const;
    EditorSurfaceGenerateMode FaceGenerateMode(size_t surfaceIndex, size_t faceIndex) const;
    EditorSurfaceGenerateMode IslandGenerateMode(size_t islandIndex) const;
    bool SurfaceHasAnyDisabledFace(size_t surfaceIndex) const;
    int32_t FaceMaterialGroupIndex(size_t surfaceIndex, size_t faceIndex) const;
    bool SurfaceHasMaterialGroups(size_t surfaceIndex) const;
    const EditorPreviewModel *GetOrLoadDecorationModel(const std::string &modelPath,
                                                       const EditorAssetSource &assets,
                                                       const uint8_t *palette768 = nullptr,
                                                       std::string *outError = nullptr);
    EditorDecorationsDocument::ReadResult ApplyDecorationsDocument(
        const EditorDecorationsDocument &doc, const std::string &levelKey,
        const EditorAssetSource &assets, const EditorDecorationBuildContext &ctx = {});
    void RebuildDecorationSceneGeometry(QrInstance instance, const EditorAssetSource &assets,
                                        const uint8_t *palette768 = nullptr,
                                        const EditorMaterialsDocument *activeMaterialsDoc = nullptr,
                                        const EditorMaterialsDocument *baseMaterialsDoc = nullptr,
                                        const EditorRuntimeLogFn &log = {});
    QrMaterial ResolveDynamicDecorationMaterial(QrInstance instance,
                                              const EditorAssetSource &assets,
                                              const std::string &matName,
                                              const EditorMaterialParams &params,
                                              QrMaterial fallbackMaterial,
                                              bool forceEnvBase = false);
    void UploadDynamicDecorations(QrInstance instance, const EditorAssetSource &assets,
                                  const EditorCameraBasis &cam, float timeSeconds,
                                  QrMaterial fallbackMaterial,
                                  const EditorRuntimeLogFn &log = {},
                                  const uint8_t *palette768 = nullptr);
    uint32_t UploadPreviewLevelEntities(
        QrInstance instance, const EditorAssetSource &assets, const EditorCameraBasis &cam,
        float timeSeconds, QrMaterial fallbackMaterial,
        const EditorLevelEntityPreviewOptions &options);
    EditorLevelEntityPickHit PickPreviewLevelEntity(
        const float origin[3], const float direction[3], const EditorAssetSource &assets,
        uint32_t categoryMask, float timeSeconds, bool animate,
        const uint8_t *palette768 = nullptr);

    void PopulateDrawFrame(QrInstance instance, const float viewerPos[3], uint32_t clientWidth,
                           uint32_t clientHeight, EditorFrameParams &outFrameParams,
                           QrDrawFrameInfo &ioDraw) const;

    void DestroyPoolMaterials(QrInstance instance);
    void DestroySkyMaterials(QrInstance instance);
    void DestroyOverlayMaterials(QrInstance instance);
    void ReleaseGpuResources(QrInstance instance);
    bool RecreatePoolAndSkyMaterials(QrInstance instance, const EditorAssetSource &assets,
                                     const EditorRuntimeLogFn &log = {});
    void DestroyGpuResources(QrInstance instance);
    void ResetGpuHandlesOnly();

private:
    uint32_t PopulatePoolMaterials(QrInstance instance);
    void ClearTransientGpuCaches();
    void ResetDerivedGpuHandles();
    struct ForceRasterizedBatch
    {
        std::vector<QrVertex> meterVertices;
        std::vector<uint32_t> indices;
        QrMaterial material = QR_NO_MATERIAL;
        QrFloat4D color = { 1.0f, 1.0f, 1.0f, 1.0f };
        QrFloat2D texCoordScale = { 1.0f, 1.0f };
        QrFloat2D texCoordOffset = { 0.0f, 0.0f };
        uint32_t pipelineState = 0;
        QrBlendFactor blendFuncSrc = QR_BLEND_FACTOR_ONE;
        QrBlendFactor blendFuncDst = QR_BLEND_FACTOR_ZERO;
    };

    struct TracedUploadSlice
    {
        const QrVertex *verts = nullptr;
        uint32_t vertCount = 0;
        const uint32_t *indices = nullptr;
        uint32_t indexCount = 0;
        bool hasTraced = false;
    };

    std::vector<uint32_t> CollectForceRasterizedAliasInstances() const;
    bool HasActiveEntityEffectsForUpload() const;
    void AppendEntityEffectEmitters(std::vector<QrParticleEmitterInfo> &gpuEmitters,
                                    std::vector<QrVectorFieldVolume> &fxVolumes) const;
    TracedUploadSlice PartitionSurfaceForUpload(size_t surfaceIndex, const EditorSurface &surface,
                                                const EditorMaterialParams &params,
                                                QrMaterial material,
                                                std::vector<QrVertex> &tracedVertsScratch,
                                                std::vector<uint32_t> &tracedIndicesScratch,
                                                const std::vector<uint8_t> *overrideFaceMask = nullptr);
    static ForceRasterizedBatch MakeForceRasterizedBatch(const EditorSurface &surface,
                                                         const EditorMaterialParams &params,
                                                         QrMaterial material,
                                                         std::vector<QrVertex> &&verts,
                                                         std::vector<uint32_t> &&indices);
    struct SurfaceSlotUploadContext;
    struct StaticSceneUploadArgs;
    bool UploadSurfaceGeometrySlot(SurfaceSlotUploadContext &ctx, int32_t slot,
                                   const EditorMaterialParams &slotParams,
                                   const std::vector<uint8_t> *slotFaceMask);
    bool UploadStaticSurfaces(const StaticSceneUploadArgs &args, uint32_t &outUploadedSurfaces);
    bool UploadSurfaceGeometry(QrInstance instance, const EditorAssetSource &assets,
                               size_t surfaceIndex, QrMaterial fallbackMaterial,
                               std::vector<QrVertex> &meterVertices,
                               const EditorRuntimeLogFn &log);
    bool ShouldSkipMergedOverlayProxySurface(const EditorSurface &surface) const;
    QrMaterial ResolvePromotedTracedMaterial(QrInstance instance, const EditorAssetSource &assets,
                                             const std::string &matName,
                                             const std::string &fallbackImage,
                                             const EditorMaterialParams &params,
                                             int32_t &outTexIdx);
    void UploadPromotedSingleMapOverlay(QrInstance instance, const EditorAssetSource &assets,
                                        QrMaterial fallbackMaterial, size_t overlayIndex,
                                        const EditorResolvedOverlayState &resolved,
                                        std::vector<QrVertex> &meterVertices);
    void UploadPromotedSingleAuthoredDecal(QrInstance instance, const EditorAssetSource &assets,
                                            QrMaterial fallbackMaterial, size_t decalIndex,
                                            std::vector<QrVertex> &meterVertices);
    void UploadPromotedOverlayGeometries(QrInstance instance, const EditorAssetSource &assets,
                                         QrMaterial fallbackMaterial,
                                         std::vector<QrVertex> &meterVertices);

    struct StaticDecorationBatchContext;
    struct DynamicDecorationFrameContext;
    struct DynamicDecorationSectionReq;

    struct DynamicDecorationPreparedSection
    {
        size_t sectionIndex = 0u;
        uint32_t cluster = 0u;
        const EditorPreviewModelSection *section = nullptr;
        std::string matName;
        EditorMaterialParams params;
        bool promoteToTraced = false;
        bool uploadTraced = false;
        bool uploadBacking = false;
        bool uploadOverlay = false;
        bool deformOverlayAutoSprite = false;
        std::vector<QrVertex> worldVerts;
        std::vector<uint32_t> worldIndices;
        std::vector<QrVertex> tracedVerts;
        std::vector<uint32_t> tracedIndices;
        std::vector<QrVertex> backingVerts;
        std::vector<QrVertex> overlayVerts;
        std::vector<uint32_t> overlayIndices;
    };

    struct DynamicDecorationPreparedSlot
    {
        size_t decorationIndex = 0u;
        const EditorModelDecoration *dec = nullptr;
        const EditorPreviewModel *model = nullptr;
        EditorDecorationPoseRef pose;
        uint32_t cluster = 0u;
        uint32_t aliasInstanceId = 0u;
        bool isMultiSection = false;
        bool singleActive = false;
        std::string singleMatName;
        EditorMaterialParams singleParams;
        std::vector<QrVertex> singleVerts;
        std::vector<DynamicDecorationPreparedSection> sections;
        size_t sectionCount = 0u;
    };

    int32_t EnsureDecorationTexture(QrInstance instance, const EditorTexture &tex);
    void EnsureDecorationMaterial(const std::string &matName,
                                  const EditorMaterialsDocument *activeMaterialsDoc,
                                  const EditorMaterialsDocument *baseMaterialsDoc,
                                  const EditorAssetSource *assets = nullptr);
    void RegisterDecorationModelAssets(const EditorPreviewModel &model,
                                       const StaticDecorationBatchContext &ctx);
    void PopulateDecorationAliasTexture(const EditorModelDecoration &dec,
                                      const EditorPreviewModel &model,
                                      const EditorDecorationPoseRef &staticPose,
                                      const StaticDecorationBatchContext &ctx,
                                      EditorAliasInstance &alias);
    bool ResolveEnabledDecorationMaterial(const EditorPreviewModel &model,
                                          const std::string &matName,
                                          EditorMaterialParams &outParams) const;
    int32_t FindDecorationSectionTextureIndex(const std::string &matName) const;
    void AppendStaticMultiSectionEntry(const EditorModelDecoration &dec,
                                       const EditorPreviewModel &model,
                                       const EditorPreviewModelSection &sec,
                                       StaticDecorationBatchContext &ctx);
    void AppendStaticSingleSkinDecoration(const EditorModelDecoration &dec,
                                          const EditorPreviewModel &model,
                                          const EditorDecorationPoseRef &staticPose,
                                          StaticDecorationBatchContext &ctx);
    void AppendStaticDecorationInstance(const EditorModelDecoration &dec, size_t index,
                                        StaticDecorationBatchContext &ctx);
    void UploadDynamicDecorationSectionGeometry(const DynamicDecorationFrameContext &frame,
                                                const DynamicDecorationSectionReq &req,
                                                std::vector<QrVertex> &meterVertices);
    void UploadDynamicDecorationCutoutBacking(QrInstance instance, uint64_t backingUid,
                                              bool hasAuthoredNormals,
                                              const std::vector<QrVertex> &tracedVerts,
                                              const std::vector<uint32_t> &tracedIndices,
                                              std::vector<QrVertex> &meterVertices);
    void SubmitDynamicDecorationCutoutBacking(QrInstance instance, uint64_t backingUid,
                                              bool hasAuthoredNormals,
                                              const std::vector<QrVertex> &backingVerts,
                                              const std::vector<uint32_t> &tracedIndices);
    void UploadDynamicMultiSectionTracedAndBacking(DynamicDecorationFrameContext &frame,
                                                   const EditorPreviewModelSection &sec,
                                                   const std::string &matName,
                                                   const EditorMaterialParams &params,
                                                   size_t sectionIndex, bool promoteToTraced);
    void UploadDynamicMultiSectionOverlay(const DynamicDecorationFrameContext &frame,
                                          const EditorPreviewModel &model,
                                          const EditorPreviewModelSection &sec,
                                          const EditorMaterialParams &params,
                                          bool promoteToTraced);
    void UploadDynamicMultiSectionEntry(DynamicDecorationFrameContext &frame,
                                        const EditorPreviewModel &model,
                                        const EditorModelDecoration &dec,
                                        const EditorPreviewModelSection &sec,
                                        size_t sectionIndex, const float poseCenter[3]);
    void UploadDynamicSingleSkinDecoration(DynamicDecorationFrameContext &frame,
                                           const EditorModelDecoration &dec,
                                           const EditorPreviewModel &model,
                                           const EditorDecorationPoseRef &pose);
    void UploadDynamicDecorationInstance(DynamicDecorationFrameContext &frame,
                                         const EditorModelDecoration &dec, size_t index);
    size_t CollectActiveDynamicDecorations(float timeSeconds, const EditorAssetSource &assets,
                                           const uint8_t *palette768);
    void PopulateDynamicMultiSectionMetadata(DynamicDecorationPreparedSlot &slot) const;
    void PrepareDynamicDecorationSlotMetadata(DynamicDecorationPreparedSlot &slot) const;
    static void PrepareDynamicDecorationSectionCpu(float timeSeconds, const EditorCameraBasis &cam,
                                                   const EditorModelDecoration &dec,
                                                   const float poseCenter[3],
                                                   DynamicDecorationPreparedSection &prep);
    static void PrepareDynamicDecorationSlotCpu(float timeSeconds, const EditorCameraBasis &cam,
                                                DynamicDecorationPreparedSlot &slot);
    void UploadDynamicDecorationFromSlot(DynamicDecorationFrameContext &frame,
                                         const DynamicDecorationPreparedSlot &slot);
    void SubmitPreparedDynamicOverlay(const DynamicDecorationFrameContext &frame,
                                      const EditorPreviewModel &model,
                                      const DynamicDecorationPreparedSection &prep);
    void SubmitPreparedDynamicMultiSection(DynamicDecorationFrameContext &frame,
                                           const DynamicDecorationPreparedSlot &slot,
                                           const DynamicDecorationPreparedSection &prep);
    void SubmitPreparedDynamicDecoration(DynamicDecorationFrameContext &frame,
                                         const DynamicDecorationPreparedSlot &slot);
    void ResolveUnbakedDynamicMaterial(QrInstance instance, const EditorAssetSource &assets,
                                       const std::string &shaderName,
                                       EditorDynamicMaterialResult &result);
    void InvalidateHeatHazeCache() const;
    void RebuildHeatHazeCache() const;

    struct DocumentNameIndex
    {
        std::unordered_map<std::string, std::string> exact;
        std::unordered_map<std::string, std::string> stem;
    };

    struct TransparentStringHash
    {
        using is_transparent = void;
        size_t operator()(std::string_view sv) const noexcept
        {
            return std::hash<std::string_view>{}(sv);
        }
        size_t operator()(const std::string &s) const noexcept
        {
            return std::hash<std::string_view>{}(s);
        }
    };

    struct LevelEntityUploadState;
    struct LevelEntityPartTransform;
    struct LevelEntityPickState;
    void UploadLevelEntityPart(LevelEntityUploadState &state, size_t entIdx, size_t partIdx);
    void UploadLevelEntitySection(LevelEntityUploadState &state, size_t entIdx, size_t partIdx,
                                  size_t secIdx, const LevelEntityPartTransform &xf);
    void UploadLevelEntityTracedSection(LevelEntityUploadState &state, size_t entIdx,
                                        size_t partIdx, const LevelEntityPartTransform &xf);
    void UploadLevelEntitySectionOverlay(LevelEntityUploadState &state,
                                         const EditorPreviewModel &model, bool promoteToTraced);
    void UploadLevelEntitySimplePart(LevelEntityUploadState &state, size_t entIdx, size_t partIdx,
                                     const LevelEntityPartTransform &xf);
    void TryBuildLevelEntitySectionDtal(LevelEntityUploadState &state,
                                        const LevelEntityPartTransform &xf,
                                        bool forceEnvBase, EditorSurfaceKind kind,
                                        bool hasAuthoredNormals);
    struct RootJointLookup
    {
        const EditorLevelEntity *ent = nullptr;
        const EditorAssetSource *assets = nullptr;
        float timeSeconds = 0.0f;
        bool animate = false;
        const uint8_t *palette768 = nullptr;
    };
    void ResolveLevelEntityRootJoints(const RootJointLookup &lookup,
                                      const std::vector<EditorPreviewModelJointPose> *&outBase,
                                      const std::vector<EditorPreviewModelJointPose> *&outAnim);
    void PickLevelEntityPart(LevelEntityPickState &state, size_t entIdx, size_t partIdx);
    void PickLevelEntitySections(LevelEntityPickState &state, size_t entIdx, size_t partIdx,
                                 const LevelEntityPartTransform &xf);
    void PickLevelEntitySimpleMesh(LevelEntityPickState &state, size_t entIdx, size_t partIdx,
                                   const LevelEntityPartTransform &xf);
    void ClearDynamicMaterialCache();
    void InvalidatePreparedEmissiveCache();
    void ClearPreparedEmissiveCache();

    struct UploadedSurfaceState
    {
        bool uploaded = false;
        bool hasCutoutBacking = false;
        bool isLiquidWaveSubdivided = false;
        bool hasMaterialGroups = false;
        bool isChunkSplit = false;
        bool skipProxy = false;
        QrGeometryPassThroughType passThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
        QrMaterial boundMaterial = QR_NO_MATERIAL;
        EditorMaterialParams rawParams;
        EditorMaterialParams effectiveParams;
        bool emitRayOnly = false;
        bool suppressBaseEmission = false;
        bool hasActiveBake = false;
        std::vector<uint64_t> uploadedUniqueIds;
    };

    struct SurfaceUploadStateRecord;
    struct SurfacePlanDeltaInput;
    struct IncrementalUpdateBatchContext;

    void RecordSkippedSurfaceState(size_t surfaceIndex, int32_t slot,
                                   const SurfaceUploadStateRecord &rec);
    void RecordUploadedSurfaceState(size_t surfaceIndex, int32_t slot,
                                    const EditorSurface &surface,
                                    SurfaceUploadStateRecord rec);
    bool ShouldEscalateSplitSurfaceUv(size_t surfaceIndex, const EditorSurface &surface,
                                      const EditorMaterialParams &params,
                                      const UploadedSurfaceState &prev) const;
    static bool HasSurfaceMaterialChanged(const UploadedSurfaceState &prev,
                                          const EditorMaterialParams &params,
                                          const EditorMaterialParams &nextEffective,
                                          const EditorSurfaceEmissionUploadMode &nextMode,
                                          bool dirtyTex);
    bool ClassifySingleSurfaceMaterialChange(size_t surfaceIndex,
                                             EditorMaterialUpdatePlan &plan) const;
    void RecordSurfacePlanDelta(size_t surfaceIndex, const EditorSurface &surface,
                                const SurfacePlanDeltaInput &delta,
                                EditorMaterialUpdatePlan &plan) const;
    void CountActiveBakeMaterialRefs(const std::vector<size_t> &dirtySurfaces,
                                     std::unordered_map<QrMaterial, uint32_t> &totalRefs,
                                     std::unordered_map<QrMaterial, uint32_t> &dirtyRefs) const;
    QrMaterial ResolveSurfacePoolFallback(QrInstance instance, const EditorAssetSource &assets,
                                          const EditorSurface &surface,
                                          const EditorMaterialParams &effectiveParams,
                                          const std::string &effectiveName,
                                          QrMaterial fallbackMaterial);
    void BuildSingleIncrementalSurfaceUpdate(IncrementalUpdateBatchContext &ctx, size_t surfIdx);

    bool SurfaceUsesDirtyTexture(const EditorSurface &surface,
                                 const EditorMaterialParams &params) const;
    void BuildSurfaceGeometryProps(const EditorSurface &surface,
                                   const EditorMaterialParams &effectiveParams,
                                   const EditorSurfaceEmissionUploadMode &emissionMode,
                                   QrMaterial material,
                                   QrGeometryUploadInfo &ioUpload) const;
    bool ApplyDirtyTextureRebakes(QrInstance instance, const EditorAssetSource &assets,
                                  std::vector<QrMaterial> &outDeferredDestroy);
    bool BuildIncrementalSurfaceUpdates(QrInstance instance, const EditorAssetSource &assets,
                                        const EditorMaterialUpdatePlan &plan,
                                        QrMaterial fallbackMaterial,
                                        std::vector<QrGeometryMaterialUpdateInfo> &outUpdates,
                                        std::vector<UploadedSurfaceState> &outNextStates);
    bool ApplyDirtyTexCoordUpdates(QrInstance instance, const EditorMaterialUpdatePlan &plan);
    void SweepUnusedMaterialBakesDeferred(std::vector<QrMaterial> &outDeferredDestroy);

    DocumentNameIndex m_activeDocIndex;
    DocumentNameIndex m_baseDocIndex;
    std::unordered_map<std::string, EditorDynamicMaterialResult> m_dynamicMaterialCache;
    std::unordered_map<std::string, const EditorDynamicMaterialResult *,
                       TransparentStringHash, std::equal_to<>>
        m_dynamicMaterialRawCache[2];
    mutable EditorPreparedEmissiveBatch m_preparedEmissiveCache;
    mutable bool m_preparedEmissiveCacheValid = false;
    mutable std::vector<QrTexturedAreaLightUploadInfo> m_emissiveUploadScratch;
    mutable std::vector<QrVertex> m_cachedScrollingSkyVerts;
    mutable float m_cachedScrollingSkyHalfExtent = -1.0f;
    std::vector<uint32_t> m_uploadedForceRasterizedAliasIds;
    std::vector<ForceRasterizedBatch> m_forceRasterizedBatches;
    std::vector<DynamicDecorationPreparedSlot> m_dynDecorationSlots;
    std::unordered_set<std::string> m_registeredLevelEntityModels;
    mutable std::vector<QrDistortionPrimitive> m_cachedHeatHazePrimitives;
    mutable std::vector<QrDistortionPrimitive> m_distortionScratch;
    mutable const EditorSurface *m_heatHazeCachedSurfacesData = nullptr;
    mutable size_t m_heatHazeCachedSurfacesSize = 0;
    mutable uint64_t m_heatHazeMaterialsHash = 0;
    mutable bool m_heatHazeCacheValid = false;
    std::vector<std::vector<uint8_t>> m_faceRenderMask;
    std::vector<std::vector<uint8_t>> m_faceDtalMask;
    std::vector<std::vector<uint8_t>> m_faceDlightMask;
    std::vector<std::vector<float>> m_faceDlightRadius;
    std::vector<std::vector<int32_t>> m_faceGroupIndex;
    std::vector<UploadedSurfaceState> m_uploadedSurfaces;
    std::unordered_set<int32_t> m_dirtyTextureIndices;
    bool m_staticGeometryUploaded = false;
    float m_uploadedTruelight = 0.0f;
    bool m_uploadedEmissiveNee = false;
    size_t m_baseSurfaceCount = 0;
    size_t m_baseOverlaySurfaceCount = 0;
    size_t m_baseAliasInstanceCount = 0;
    uint32_t m_baseMaxAliasInstanceId = 0;
    bool m_baseSceneCountsCaptured = false;
};
