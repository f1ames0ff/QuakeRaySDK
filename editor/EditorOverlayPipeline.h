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

#include <array>
#include <cstdint>
#include <functional>
#include <limits>
#include <string>
#include <string_view>
#include <unordered_map>
#include <vector>

#include <qray/qray.h>

#include "Assets.h"
#include "EditorMaterial.h"
#include "Scene.h"

struct LightProjectionCamera;

enum class EditorOverlayVisibility : uint8_t
{
    Inherit = 0,
    Visible = 1,
    Hidden = 2,
    Deleted = 3,
};

struct EditorOverlayGroup
{
    std::string name;
    bool enabled = true;
    bool allowEmissive = true;
    bool hasColor = false;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float emissiveScale = 1.0f;

    bool operator==(const EditorOverlayGroup &) const = default;
};

struct EditorOverlayInstanceOverride
{
    std::string key;
    std::string shaderName;
    float origin[3] = {};
    bool hasOrigin = false;
    std::string group;
    bool enabled = true;
    bool allowEmissive = true;
    bool hasColor = false;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float emissiveScale = 1.0f;
    EditorOverlayVisibility visibility = EditorOverlayVisibility::Inherit;
    bool hasCategoryOverride = false;
    EditorOverlayCategory categoryOverride = EditorOverlayCategory::Decal;
    float opacity = 1.0f;
    EditorOverlayBlendMode blendMode = EditorOverlayBlendMode::Inherit;
    float normalOffset = 0.0f;
    bool promoteToTraced = false;

    bool IsIdentity() const;
    bool operator==(const EditorOverlayInstanceOverride &) const = default;
};

struct EditorAuthoredDecal
{
    std::string name;
    std::string texture;
    std::string group;
    EditorOverlayCategory category = EditorOverlayCategory::Decal;
    float origin[3] = {};
    float normal[3] = { 0.0f, 0.0f, 1.0f };
    float tangent[3] = { 1.0f, 0.0f, 0.0f };
    float width = 48.0f;
    float height = 48.0f;
    float depth = 16.0f;
    float rotationDeg = 0.0f;
    float opacity = 1.0f;
    EditorOverlayBlendMode blendMode = EditorOverlayBlendMode::Alpha;
    float normalOffset = 0.35f;
    bool promoteToTraced = false;
    bool clipToSurface = true;
    bool twoSided = false;
    bool enabled = true;
    bool allowEmissive = true;
    bool hasColor = false;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float emissiveScale = 1.0f;

    bool operator==(const EditorAuthoredDecal &) const = default;
};

struct EditorOverlayLevelState
{
    std::array<bool, size_t(EditorOverlayCategory::Count)> hiddenCategories = {};
    std::vector<EditorOverlayGroup> groups;
    std::vector<EditorOverlayInstanceOverride> overrides;
    std::vector<EditorAuthoredDecal> authoredDecals;

    bool IsEmpty() const;
    bool operator==(const EditorOverlayLevelState &) const = default;
};

struct EditorResolvedOverlayState
{
    EditorOverlayCategory category = EditorOverlayCategory::Decal;
    EditorOverlayVisibility visibility = EditorOverlayVisibility::Inherit;
    bool effectiveVisible = true;
    bool enabled = true;
    bool effectiveAllowEmissive = true;
    float effectiveColor[3] = { 1.0f, 1.0f, 1.0f };
    bool hasEffectiveColor = false;
    float effectiveEmissiveScale = 1.0f;
    std::string groupName;
    float opacity = 1.0f;
    EditorOverlayBlendMode blendMode = EditorOverlayBlendMode::Inherit;
    float normalOffset = 0.0f;
    bool promoteToTraced = false;
    int32_t overrideIndex = -1;
};

struct EditorAuthoredDecalMesh
{
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
    float boundsMin[3] = {};
    float boundsMax[3] = {};
    bool valid = false;
};

struct EditorOverlayPickResult
{
    bool hit = false;
    bool isAuthored = false;
    int32_t index = -1;
    float distance = 0.0f;
    float point[3] = {};
    float normal[3] = { 0.0f, 0.0f, 1.0f };
};

struct EditorOverlayPickOptions
{
    size_t mapOverlayCount = (std::numeric_limits<size_t>::max)();
    bool includeHidden = false;
};

struct EditorOverlayMarqueeQuery
{
    float startX = 0.0f;
    float startY = 0.0f;
    float endX = 0.0f;
    float endY = 0.0f;
    bool additive = false;
    bool includeHidden = false;
    int32_t categoryFilter = -1;
    size_t mapOverlayCount = (std::numeric_limits<size_t>::max)();
    const std::vector<int32_t> *existingMap = nullptr;
    const std::vector<int32_t> *existingAuthored = nullptr;
};

struct EditorOverlayMarqueeResult
{
    std::vector<int32_t> mapIndices;
    std::vector<int32_t> authoredIndices;
};

struct EditorWaveDeformParams
{
    EditorWaveType wave = EditorWaveType::None;
    float spread = 0.0f;
    float base = 0.0f;
    float amplitude = 0.0f;
    float phase = 0.0f;
    float frequency = 0.0f;
};

struct EditorSurfaceEmissionUploadMode
{
    bool suppressBaseSurfaceEmission = false;
    bool emitRayOnly = false;
};

struct EditorOverlayUploadInput
{
    bool cutoutUnderlay = false;
    bool tracedBase = false;
    bool metallicEnvBase = false;
    bool suppressEnvironmentStages = false;
    bool promotedOverlayToTraced = false;
    bool isDtalLight = false;
    bool hasAnimatedEmissiveStage = false;
    bool twoSided = false;
    float surfaceLight = 0.0f;
    float colorScale = 1.0f;
    float alphaScale = 1.0f;
    float emissiveScale = 1.0f;
    float tintColor[3] = { 1.0f, 1.0f, 1.0f };
    bool allowEmissive = true;
    int32_t explicitEmissiveStage = -1;
    uint32_t disabledStagesMask = 0;
    size_t overlaySurfaceIndex = (std::numeric_limits<size_t>::max)();
    std::string defaultEmissiveTexture;
    std::string emissiveTextureOverride;
    std::string baseTextureOverride;
    float texCoordScale[2] = { 1.0f, 1.0f };
    float texCoordOffset[2] = { 0.0f, 0.0f };
    size_t baseStageIndex = (std::numeric_limits<size_t>::max)();
    size_t firstStage = 0u;
    size_t endStage = 0u;
    const std::vector<EditorOverlayStage> *stages = nullptr;
    const std::vector<QrVertex> *vertices = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
    EditorOverlayBlendMode blendModeOverride = EditorOverlayBlendMode::Inherit;
    EditorAlphaMatteMode alphaMatteMode = EditorAlphaMatteMode::None;
    float alphaMatteThreshold = kEditorDefaultAlphaMatteThreshold;
    float alphaMatteSoftness = kEditorDefaultAlphaMatteSoftness;
    float normalOffsetUnits = 0.0f;
    bool skipAllRasterStages = false;
};

struct EditorOverlayMaterialRequest
{
    std::string imageName;
    bool clampMap = false;
    bool cleanAdditiveBlack = false;
    bool addScreenEmission = false;
    const std::vector<const std::vector<EditorTexture> *> *extraTextureLists = nullptr;
    bool invertForDarken = false;
    EditorAlphaMatteMode alphaMatteMode = EditorAlphaMatteMode::None;
    float alphaMatteThreshold = kEditorDefaultAlphaMatteThreshold;
    float alphaMatteSoftness = kEditorDefaultAlphaMatteSoftness;
};

struct EditorOverlaySceneUploadOptions
{
    const EditorScene *scene = nullptr;
    const EditorMaterialTable *materials = nullptr;
    const EditorAssetSource *assets = nullptr;
    const EditorCameraBasis *camera = nullptr;
    bool truelightEnabled = false;
    bool emissiveNee = false;
    float timeSeconds = 0.0f;
    const std::vector<const std::vector<EditorTexture> *> *extraTextureLists = nullptr;
    const EditorOverlayLevelState *overlayState = nullptr;
    const std::vector<EditorAuthoredDecalMesh> *authoredMeshes = nullptr;
    size_t mapOverlayCount = (std::numeric_limits<size_t>::max)();
};

struct EditorStaticEmissiveOverlayEntry
{
    QrMaterial material = QR_NO_MATERIAL;
    QrGeometryPassThroughType passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    float emissionScale = 0.0f;
    float tintColor[3] = { 1.0f, 1.0f, 1.0f };
    float texCoordScale[2] = { 1.0f, 1.0f };
    float texCoordOffset[2] = { 0.0f, 0.0f };
};

struct EditorOverlayOrderItem
{
    int group = 0;
    float distSq = 0.0f;
    size_t index = 0;
};

struct EditorOverlayScratch
{
    std::vector<QrVertex> deformedVerts;
    std::vector<uint32_t> deformedIndices;
    std::vector<QrVertex> stageVertices;
    std::vector<QrVertex> modVertices;
    std::vector<QrVertex> rayVerts;
    std::vector<uint32_t> rayIndices;
    std::vector<EditorOverlayOrderItem> order;
    std::string lookupKey;
    std::string materialKey;
    std::string pathScratchA;
    std::string pathScratchB;
};

struct EditorOverlayParallelStage
{
    size_t stageIndex = 0u;
    QrMaterial material = QR_NO_MATERIAL;
    QrBlendFactor blendSrc = QR_BLEND_FACTOR_ONE;
    QrBlendFactor blendDst = QR_BLEND_FACTOR_ZERO;
    uint32_t pipelineState = QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST;
    bool useDarkenStrength = false;
    bool uploadDynamicEmissive = false;
    bool duplicateBackfaces = false;
    QrGeometryPassThroughType emissivePassThrough = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    float rgbScale = 1.0f;
    float effectiveAlpha = 1.0f;
    float emissiveEmissionScale = 0.0f;
    float emissiveTint[3] = { 1.0f, 1.0f, 1.0f };
    std::vector<QrVertex> stageVertices;
    std::vector<QrVertex> rayVertices;
    std::vector<uint32_t> rayIndices;
};

struct EditorOverlayParallelSlot
{
    const EditorOverlaySurface *surface = nullptr;
    EditorOverlayUploadInput input;
    std::vector<QrVertex> deformedVerts;
    std::vector<uint32_t> deformedIndices;
    std::vector<QrVertex> modVertices;
    std::vector<EditorOverlayParallelStage> stages;
    size_t stageCount = 0u;
    bool active = false;
};

class EditorOverlayCache
{
public:
    void Destroy(QrInstance instance);
    void ResetHandlesOnly();
    bool InvalidateImage(QrInstance instance, const std::string &imageName);
    void InvalidateSceneTextureIndex();
    void InvalidateOverlayGeometryCaches();
    void ClearStaticEmissiveOverlays();
    void RegisterStaticEmissiveOverlay(size_t overlaySurfaceIndex, size_t stageIndex,
                                       const EditorStaticEmissiveOverlayEntry &entry);
    bool IsStaticEmissiveOverlayUploaded(size_t overlaySurfaceIndex, size_t stageIndex,
                                         const EditorStaticEmissiveOverlayEntry &entry) const;

    const EditorTexture *FindSceneTexture(const EditorScene &scene, std::string_view shaderName);
    float GetOverlayCentroidDistSq(const std::vector<EditorOverlaySurface> &surfaces, size_t index,
                                   const EditorCameraBasis &cam);
    bool GetOverlayBounds(const std::vector<EditorOverlaySurface> &surfaces, size_t index,
                          float outMin[3], float outMax[3]);
    EditorOverlayScratch &Scratch() { return m_scratch; }
    std::vector<EditorOverlayParallelSlot> &ParallelSlots() { return m_parallelSlots; }
    void InvalidateTexture(const std::string &normalizedKey,
                           std::vector<QrMaterial> &outDeferredDestroy);

    QrMaterial GetCutoutBackingMaterial(QrInstance instance);
    QrMaterial GetOverlayStageMaterial(QrInstance instance, const EditorAssetSource &assets,
                                       const EditorScene &scene,
                                       const EditorOverlayMaterialRequest &request);

private:
    struct CachedCentroid
    {
        float pos[3] = {};
        float min[3] = {};
        float max[3] = {};
        bool valid = false;
        bool boundsValid = false;
    };

    void EnsureOverlayGeomCache(const std::vector<EditorOverlaySurface> &surfaces);
    CachedCentroid &GetOrBuildOverlayGeom(const std::vector<EditorOverlaySurface> &surfaces,
                                          size_t index);

    QrMaterial m_cutoutBackingMaterial = QR_NO_MATERIAL;
    std::unordered_map<std::string, QrMaterial> m_overlayMaterials;
    std::unordered_map<std::string, int32_t> m_sceneTextureIndexByLowerName;
    const std::vector<EditorTexture> *m_cachedTexturesOwner = nullptr;
    const EditorTexture *m_cachedTexturesData = nullptr;
    size_t m_cachedTexturesSize = 0;
    bool m_sceneTextureIndexValid = false;
    std::vector<CachedCentroid> m_overlayCentroids;
    const std::vector<EditorOverlaySurface> *m_cachedOverlaysOwner = nullptr;
    const EditorOverlaySurface *m_cachedOverlaysData = nullptr;
    size_t m_cachedOverlaysSize = 0;
    bool m_overlayCentroidsValid = false;
    std::unordered_map<uint64_t, EditorStaticEmissiveOverlayEntry> m_staticEmissiveOverlays;
    EditorOverlayScratch m_scratch;
    std::vector<EditorOverlayParallelSlot> m_parallelSlots;
};

bool LoadEditorExternalImageRgba(const EditorAssetSource &assets, const std::string &key,
                                 uint32_t &outWidth, uint32_t &outHeight,
                                 std::vector<uint8_t> &outRgba);

bool IsEditorShaderStageAdditive(const EditorOverlayStage &stage);
bool IsEditorTextureStageAnimated(const EditorOverlayStage &stage);
bool EditorTextureHasAnimatedEmissiveStage(const EditorTexture &tex, uint32_t disabledStagesMask);
const EditorTexture *FindEditorSceneTextureByName(const EditorScene &scene,
                                                 const std::string &shaderName);
const EditorTexture *FindEditorSurfaceTexture(const EditorScene &scene,
                                              const EditorSurface &surface);
bool EditorTextureHasAutoEmissiveSource(const EditorTexture *tex,
                                        const EditorMaterialParams &params);
bool EditorSurfaceHasAutoEmissiveSource(const EditorScene &scene, const EditorSurface &surface,
                                        const EditorMaterialParams &params);
int32_t FindEditorMatchingStageIndexInTexture(const EditorTexture *tex, const std::string &texRef);
bool EditorSurfaceEmissiveBelongsToOverlayStage(const EditorScene &scene,
                                                const EditorSurface &surface,
                                                const EditorMaterialParams &params);
float ComputeEditorSurfaceEmissiveNormalOffset(const EditorScene &scene,
                                               const EditorSurface &surface,
                                               const EditorMaterialParams &params);
bool EditorSurfaceUsesDtalLighting(float truelight, const EditorMaterialParams &params);
bool EditorMaterialSuppressesEnvironmentStages(const EditorMaterialParams &params);
EditorSurfaceEmissionUploadMode ResolveEditorSurfaceEmissionUploadMode(
    const EditorScene &scene, const EditorSurface &surface, const EditorMaterialParams &params,
    bool truelightEnabled, bool emissiveNee);

void DeformEditorWaveVertices(std::vector<QrVertex> &verts, const EditorWaveDeformParams &deform,
                              float timeSeconds);
void DeformEditorAutoSpriteVertices(std::vector<QrVertex> &verts, std::vector<uint32_t> &indices,
                                    bool autoSprite, bool autoSprite2,
                                    const EditorCameraBasis &cam);

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const std::string &, bool, bool, bool)> &resolveMat);

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> &resolveRequest);

void UploadEditorOverlayStageSet(
    QrInstance instance, const EditorOverlayUploadInput &input, const EditorCameraBasis &cam,
    float timeSeconds,
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> &resolveRequest,
    EditorOverlayScratch *scratch);

bool IsOverlayAabbVisibleToCamera(const float aabbMin[3], const float aabbMax[3],
                                  const EditorCameraBasis &cam, float padding = 0.0f);

void UploadEditorStaticEmissiveOverlays(QrInstance instance,
                                        const EditorOverlaySceneUploadOptions &options,
                                        EditorOverlayCache &cache);

void UploadEditorOverlaySurfaces(QrInstance instance,
                                 const EditorOverlaySceneUploadOptions &options,
                                 EditorOverlayCache &cache);

const char *EditorOverlayCategoryKey(EditorOverlayCategory category);
const char *EditorOverlayCategoryLabel(EditorOverlayCategory category);
bool ParseEditorOverlayCategory(std::string_view text, EditorOverlayCategory &outCategory);

const char *EditorOverlayBlendModeKey(EditorOverlayBlendMode mode);
const char *EditorOverlayBlendModeLabel(EditorOverlayBlendMode mode);
bool ParseEditorOverlayBlendMode(std::string_view text, EditorOverlayBlendMode &outMode);

const char *EditorOverlayVisibilityKey(EditorOverlayVisibility visibility);
bool ParseEditorOverlayVisibility(std::string_view text, EditorOverlayVisibility &outVisibility);

EditorOverlayCategory ResolveEditorOverlaySurfaceCategory(const EditorScene &scene,
                                                          const EditorOverlaySurface &surface);

void ComputeEditorOverlaySurfaceBounds(EditorOverlaySurface &surface);
void SplitEditorSceneOverlayInstances(EditorScene &scene);

std::vector<int32_t> MatchEditorOverlayOverrides(
    const EditorScene &scene, const std::vector<EditorOverlayInstanceOverride> &overrides,
    size_t maxOverlayCount = (std::numeric_limits<size_t>::max)());

int32_t FindEditorOverlayGroupIndex(const EditorOverlayLevelState &state, std::string_view name);

EditorResolvedOverlayState ResolveEditorOverlayInstanceState(
    const EditorScene &scene, const EditorOverlayLevelState &state, size_t instanceIndex,
    int32_t matchedOverrideIndex = -2);

EditorResolvedOverlayState ResolveEditorAuthoredDecalState(const EditorOverlayLevelState &state,
                                                           size_t decalIndex);

EditorOverlayInstanceOverride &GetOrCreateEditorOverlayOverride(const EditorScene &scene,
                                                                EditorOverlayLevelState &state,
                                                                size_t instanceIndex);
void PruneIdentityOverlayOverrides(EditorOverlayLevelState &state);

void ComputeDefaultDecalTangent(const float normal[3], const float cameraRight[3],
                                float outTangent[3]);
void BuildEditorAuthoredDecalBasis(const float normal[3], const float tangentHint[3],
                                   float rotationDeg, float outU[3], float outV[3], float outN[3]);
void BuildEditorAuthoredDecalMesh(const EditorScene &scene, const EditorAuthoredDecal &decal,
                                  EditorAuthoredDecalMesh &outMesh);

EditorOverlayPickResult PickEditorOverlayInstance(
    const EditorScene &scene, const EditorOverlayLevelState &state,
    const std::vector<EditorAuthoredDecalMesh> &authoredMeshes, const float origin[3],
    const float direction[3], const EditorOverlayPickOptions &options = {});

EditorOverlayMarqueeResult SelectVisibleOverlaysInMarquee(
    const LightProjectionCamera &cam, const EditorScene &scene,
    const EditorOverlayLevelState &state,
    const std::vector<EditorAuthoredDecalMesh> &authoredMeshes,
    const EditorOverlayMarqueeQuery &query);

void ReadEditorLevelOverlaysYaml(std::string_view yamlText, const std::string &levelKey,
                                 EditorOverlayLevelState &outState, bool &outHasBlock);
std::string RenderEditorLevelOverlaysYaml(const EditorOverlayLevelState &state);
void MergeEditorLevelOverlaysYaml(std::string &ioYamlText, const std::string &levelKey,
                                  const EditorOverlayLevelState &state);
