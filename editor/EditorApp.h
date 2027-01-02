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

#include <algorithm>
#include <chrono>
#include <cmath>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

#include <qray/qray.h>

#include "Assets.h"
#include "EditorDismember.h"
#include "EditorDecorations.h"
#include "EditorEntityFxMath.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorLightSelection.h"
#include "EditorMaterial.h"
#include "EditorModes.h"
#include "EditorPhysicsDebug.h"
#include "EditorPlatform.h"
#include "EditorSceneRuntime.h"
#include "EditorSession.h"
#include "EditorSettings.h"
#include "EditorUi.h"
#include "EditorUndoHistory.h"
#include "EditorViewport.h"
#include "Scene.h"

struct ImDrawList;
struct EditorAiDialogState;

struct EditorAiDialogDeleter
{
    void operator()(EditorAiDialogState *ptr) const;
};

inline constexpr float kEditorCameraSpeedMin = 16.0f;
inline constexpr float kEditorCameraSpeedMax = 8192.0f;
inline constexpr float kEditorCameraSpeedWheelStep = 1.15f;

inline float AdjustEditorCameraSpeedForWheel(float currentSpeed, float wheelY)
{
    if (!std::isfinite(currentSpeed))
    {
        currentSpeed = 450.0f;
    }
    if (!std::isfinite(wheelY) || wheelY == 0.0f)
    {
        return std::clamp(currentSpeed, kEditorCameraSpeedMin, kEditorCameraSpeedMax);
    }
    return std::clamp(currentSpeed * std::pow(kEditorCameraSpeedWheelStep, wheelY),
                      kEditorCameraSpeedMin, kEditorCameraSpeedMax);
}

class EditorApp
{
public:
    explicit EditorApp(void *nativeInstance = nullptr);
    ~EditorApp();

    EditorApp(const EditorApp &) = delete;
    EditorApp &operator=(const EditorApp &) = delete;

    int Run(const std::vector<std::string> &args, int showCommand = 0);

    using EditorMode = EditorWorkspaceMode;

    enum class EditorTextureSlot
    {
        Base,
        Normals,
        Height,
        Emissive,
        Overlay,
        Gloss,
        Subsurface,
    };

    enum class TextureBrowserTarget : uint8_t
    {
        MaterialSlot = 0,
        AuthoredDecalNew = 1,
        AuthoredDecalSelected = 2,
        EntityFxGpuSlot = 3,
        EntityFxRecipeGpuSlot = 4,
    };

    static void AutoEnableMaterialSlot(EditorMaterialParams &params, EditorTextureSlot slot);

    enum class GizmoPart
    {
        None,
        Center,
        Axis,
        SpotArc,
    };

    enum class ParticleGizmoTarget : uint8_t
    {
        None = 0,
        Emitter,
        VectorField,
        BurstAim,
    };
    enum class ParticleGizmoHandle : uint8_t
    {
        None = 0,
        MoveAxis,
        RotateRing,
    };
    enum class ParticleGizmoTool : uint8_t
    {
        TranslateAndRotate = 0,
        RotateOnly = 1,
        TranslateOnly = 2,
    };
    struct ParticleGizmoState
    {
        ParticleGizmoTarget activeTarget = ParticleGizmoTarget::None;
        ParticleGizmoTool tool = ParticleGizmoTool::TranslateAndRotate;
        ParticleGizmoHandle hoverHandle = ParticleGizmoHandle::None;
        int32_t hoverAxis = -1;
        bool dragging = false;
        ParticleGizmoHandle dragHandle = ParticleGizmoHandle::None;
        int32_t dragAxis = -1;
        float startCursor[2] = {};
        float screenTangent[2] = {};
        float pixelsPerUnit = 1.0f;
        float worldAxis[3] = {};
        float backupPos[3] = {};
        float backupDir[3] = {};
        float backupAnglesDeg[3] = {};
    };

    enum class PendingSessionAction
    {
        None,
        Exit,
        CloseScene,
        ReloadScene,
        OpenScene,
        OpenMod,
        UnloadMod,
        PlayLevel,
    };

    struct MapCatalogItem
    {
        std::string levelKey;
        std::string path;
        std::string source;
        bool isBrushSubmodel = false;
        bool hasSavedSettings = false;
    };

    struct TextureBrowserItem
    {
        std::string name;
        std::string source;
        std::string tree;
        int32_t folderIndex = -1;
    };

    struct TextureBrowserFolder
    {
        std::string path;
        std::string label;
        int32_t parent = -1;
        std::vector<int32_t> children;
    };

    struct EntityFxCatalogItem
    {
        std::string displayName;
        std::string category;
        std::string matchKey;
        qray::fx::EffectMatchType matchType = qray::fx::EffectMatchType::Classname;
        qray::fx::EffectBindingSection section = qray::fx::EffectBindingSection::EntityFx;
        std::string defaultEvent;
        std::string previewModel;
        std::string source;
    };

private:
    friend struct EditorParticleBridge;


    static void PrintMessage(const char *message, void *userData);
    // Logs the last ImGui item's screen rectangle as "panel rect: <name> x0,y0 x1,y1" whenever it
    // moves, which is how the scripted GUI checks find a control.
    void LogRect(const char *name);
    static void OpenFile(const char *path, void *userData, const void **data, uint32_t *size,
                         void **fileHandle);
    static void CloseFile(void *fileHandle, void *userData);

    bool CreateWindowInstance(int showCommand);
    bool CreateRenderer();
    bool CreateMaterial();
    bool CreateTextureMaterials();
    bool CreateUi();
    bool LoadScene();
    bool UploadScene();
    bool UploadStaticGeometry();
    bool UploadWorldClusters();
    QrMaterial SurfaceMaterial(const EditorSurface &surface) const;
    // The image a material's texture_base names, or -1 when the value is empty or names a
    // texture this scene does not carry.
    int32_t TextureIndexByName(const std::string &name) const;
    // Resolves a scene texture or loads an external PNG/TGA/JPG on demand from m_assets.
    int32_t ResolveOrLoadTexture(const std::string &name);
    EditorMaterialEmission MaterialEmissionOf(QrMaterial material) const;
    void DestroyPoolMaterials();
    void UploadScrollingSky(double timeSeconds, float skyDistance);
    // The surface's own material, replaced by the one texture_base names where it resolves, or by
    // a bake of the parameters that only a packed material texture can carry.
    QrMaterial SurfaceMaterialWithOverride(const EditorSurface &surface,
                                           const EditorMaterialParams &params);
    static QrGeometryPassThroughType PassThroughTypeForSurface(EditorSurfaceKind kind);
    void ResetCameraToScene();
    void UpdateCamera(float deltaSeconds);
    void AdvanceCelestialClock(float deltaSeconds);
    void UploadSun();
    void SunDirection(float direction[3]) const;
    void UploadLights();
    // Builds one textured area light per polygon of every surface whose material casts light.
    // Called from the static geometry pass, which is where the material bakes a light reads its
    // mask from are alive.
    void BuildEmissiveLights();
    // Re-uploads that list, which the per-frame light registry asks for: LightManager forgets
    // every registered source at the start of a frame, exactly as RT_UploadAllWorldModelLights
    // uploads the game's own area lights anew each frame.
    void UploadEmissiveLights();
    // Uploads one light under the ID the light lists know it by: a spot when its cone is on,
    // a sphere otherwise, which is the branch RT_LIGHT_Emit takes.
    void UploadLight(const EditorLight &light, uint64_t uniqueID, QrResult &lastResult);
    const EditorEmitterLightOverride *FindEmitterOverride(const std::string &name,
                                                          uint64_t uniqueID) const;
    EditorEmitterLightOverride EffectiveEmitterOverride(int32_t lightIndex) const;
    bool HasOwnEmitterInstanceOverride(int32_t lightIndex) const;
    void ApplyEntityEmitterEdit(int32_t lightIndex, const EditorEmitterLightOverride &edited,
                                bool reapply = true);
    void SetEntityLightGroupEdit(int32_t lightIndex, bool groupEdit);
    void ResetEntityEmitterLight(int32_t lightIndex);
    void ReapplyGeneratedLights();
    void RestoreSceneLightsAfterSessionReload();
    void ClearDirtyFlagIfClean();
    void RefreshGeneratedLightsIfSettingsChanged();
    void DrawPanel(float deltaSeconds);
    void DrawGlobalSettings();
    void DrawMaterials();
    // The game editor's texture browser: the scene's and game archives' images as a searchable,
    // folder-browsed grid of previews, opened from any texture_* row of a material.
    void RebuildTextureBrowserCatalog();
    void SelectTextureBrowserCatalogTarget(const std::string &target);
    void OpenAuthoredDecalTextureBrowser();
    void OpenTextureBrowserIfRequested();
    int32_t DrawTextureBrowserGrid(const std::vector<int32_t> &visible, float height);
    void DrawTextureBrowser();
    // The session of the game editor: what the panel authored since the last Apply, the file it
    // writes and the prompt an exit with unsaved changes opens.
    void LoadMaterialsSession();
    // The level scope of the session: the `sky:`, `fog:` and `lights:` blocks of one level in
    // qray.lights.yaml, read into the sky controls, the fog settings and the custom lights, and
    // written back only for the blocks the live state no longer matches.
    void LoadLightsSession();
    void LoadModelsSession();
    void LoadEffectsSession();
    // The global set the panel starts from: the `name "value"` lines of the game's config.cfg,
    // which is where the cvars the Global tab drives are archived. Reads the file once, before
    // the first level scope, because after that the panel's own values are the live state.
    void LoadGameConfigGlobals();
    EditorLevelFog LevelFog() const;
    // The `sky:` block the live state stands for: the level's own overrides while the panel edits
    // the level scope, and no block at all in the global scope, which is how
    // RT_SkySettings_CommitSession drops it.
    EditorLevelSky LevelSky() const;
    // Rewrites the active scope's text from the live controls. A level key whose text matches the
    // global one is dropped rather than written, the comparison RT_SkySettings_CaptureScope makes,
    // so a scope switch does not pin a copy of the config into the level.
    void CaptureSky();
    void SetSkyScope(bool global);
    // Takes the scope and the level's keys from a section read out of the file, which is what a
    // load and a save both have to leave the panel agreeing with.
    void AdoptSkyScope(const EditorLevelDocument::ReadResult &read);
    EditorLevelLight LevelLight(const EditorLight &light, bool isCustom) const;
    std::vector<EditorLevelLight> LevelLights() const;
    bool ShouldWriteEmptyLightsBlock() const;
    bool ShouldWriteEmptyEffectsBlock() const;
    bool ShouldWriteEmptyModelsBlock() const;
    // Renders the section the live state stands for, which is both what a save writes and how an
    // edit is noticed: a frame whose section differs from the loaded one is unsaved level work.
    std::string LevelFingerprint() const;
    std::string ModelsFingerprint() const;
    bool IsMaterialInActiveMod(const std::string &name) const;
    bool IsMaterialFromBaseMod(const std::string &name) const;
    bool IsModelCatalogEntryInActiveMod(const EditorAssetCatalogEntry &entry) const;
    bool IsModelCatalogEntryFromBaseMod(const EditorAssetCatalogEntry &entry) const;
    bool IsPreviewPresetInActiveMod(int32_t skinIndex) const;
    bool IsPreviewPresetFromBaseMod(int32_t skinIndex) const;
    std::string FormatMaterialListLabel(const std::string &name) const;
    void TouchMaterial(const std::string &name);
    void SyncNewDecorationMaterialsToBaseline();
    void MarkDecorationsEdited(bool rebuildNow = false);
    bool SaveMaterialsSession();
    bool SaveLevelLightsSession();
    bool SaveModelsSession();
    bool SaveEffectsSession();
    bool HasUnsavedEffectsChanges() const;
    std::string EffectsFingerprint() const;
    bool SaveModifiedSessionFiles(bool writeMaterials, bool levelChanged, bool modelsChanged,
                                  bool systemChanged, bool dismemberChanged,
                                  bool effectsChanged = false);
    bool ApplySession();
    void DiscardSession();
    void RequestExit();
    // QRE_ResetAll for a standalone session: removes the files the session saved and puts every
    // panel back to its default, without touching anything the session did not write.
    void ResetSession();
    void DrawSessionBar();
    void DrawSessionPrompt();
    void DrawResetPrompt();
    // Confirmation prompt that extracts predefined map lights on demand and writes them to
    // qray.lights.yaml.
    void DrawRegenPrompt();
    void RegenerateLightModels();
    std::vector<std::string> ActiveLightModels() const;
    void ResetLightModelsToDefault();
    bool EnsureBspLightsExtracted();
    const EditorAliasInstance *FindSelectedAliasInstance() const;
    void EnableEmitterLightsByUniqueIds(const std::vector<uint64_t> &uids);
    void GenerateOrRestoreLightForAliasInstance(uint32_t aliasInstanceId,
                                                bool switchToLightMode = true);
    void RegenerateConfiguredModelLights();
    void DrawSelectedModelLightAction(const std::string *expectedMaterialName = nullptr);
    void HandleEntityLightActionButton(EditorLight &light, int32_t action, bool isProtected);
    void DrawSelectedMapEntityLightSection(EditorLight &light, const EditorLight *base);
    void DrawNotification();
    void Notify(const std::string &text);
    // The Entity tab of the game editor: every light the frame uploads, map lights first, and
    // the buttons that add, duplicate and remove the ones the level does not have.
    void DrawLightList();

    // Casts a ray through the cursor the way QRE_DoPick resolves a click against the world:
    // the nearest surface polygon along the ray wins, and a light in front of that surface wins.
    bool TryHandleModeSpecificPick(const EditorFacePick &facePick, const float direction[3]);
    void Pick();
    void ApplyMaterialPickIslandSelection(int32_t islandIdx, const EditorFacePick &facePick);
    void ApplyMaterialPickFaceSelection(const EditorFacePick &facePick);
    void ApplyMaterialModePickTarget(const EditorFacePick &facePick);
    void LogMaterialModePickResult();
    void ResolveMaterialModePick(const EditorFacePick &facePick);
    void UpdateHoverPick();
    void AdvancePreviewEffects(float deltaSeconds);
    void SetCursorMode(bool panelOpen);
    void HandleFlyMouseButton(const EditorEvent &event);
    void HandleFocusEvent(bool focused);
    bool HasModalOpen() const;
    EditorCameraBasis CameraBasis() const;
    void ViewBasis(float side[3], float up[3], float forward[3]) const;
    // The vertical field of view the frame is drawn with, so the picking and the overlay
    // invert exactly the projection the renderer used instead of a constant of their own.
    float FovYRadians() const;
    int32_t PickLight(const float origin[3], const float direction[3], float &outDistance,
                      bool &outCustom) const;
    void DrawSelectionOverlay();
    void DrawCustomLightGizmoAndLog(ImDrawList *drawList, const EditorCameraBasis &cam);
    // The game's viewport overlay: the crosshair a look-mode click picks from, the hint block
    // that says what the keys do, and the line a drag in flight shows.
    void DrawViewportOverlay();
    void DrawViewportMarquee(ImDrawList *draw, float width, float height) const;
    void ClearSelection();
    void ClearLightSelection();

    // Projects a world point the way ViewBasis casts a ray, so an overlay marker or a gizmo grab
    // lands on the geometry the click resolved. False when the point is behind the camera.
    bool ProjectPoint(const float point[3], float &outX, float &outY) const;

    // The axis gizmo of the selected custom light. The press freezes the axis' screen direction,
    // the way QRE_GizmoAxisScreen does, so the drag slides the light along one axis instead of
    // re-aiming it at the cursor every frame.
    bool BeginGizmoDrag(float cursorX, float cursorY);
    void UpdateGizmoDrag(float cursorX, float cursorY);
    void FinishGizmoDrag(bool kept);

    // The direction of the ray the author aims with: the centre of the viewport while the camera
    // is captured and the cursor otherwise. Shared by picking and by every drag, so a drag lands
    // where a click would.
    bool CursorDirection(float outDirection[3]) const;

    // Grabbing the light itself, the way QRE_UpdateLightDrag moves one: the light follows the
    // surface under the ray, 8 units in front of it, and hangs 128 units ahead of the camera when
    // the ray hits nothing. A press that does not travel stays a selection.
    bool BeginLightGrab();
    bool IsCursorNearProjectedLight(const EditorLight &light) const;
    bool ResolveGrabTargetLight(int32_t &outIndex, bool &outCustom) const;
    void UpdateLightGrab();
    void FinishLightGrab(bool kept);
    bool TryBeginEffectsViewportManipulator();
    bool TryBeginLightViewportManipulator();
    bool TryBeginOverlayViewportManipulator();
    bool TryBeginModeViewportManipulator(bool additive);
    void UpdateParticleGizmoHover(float cursorX, float cursorY, bool uiWantsMouse);
    bool BeginParticleGizmoDrag(float cursorX, float cursorY);
    void UpdateParticleGizmoDrag(float cursorX, float cursorY);
    void FinishParticleGizmoDrag(bool kept);
    bool TryPickParticleViewportItem(float cursorX, float cursorY);

    // One luma block copied from the panel, the way the game keeps a block clipboard; valid only
    // while the flag is set, because a default block is a legitimate clipboard entry.
    EditorEmissiveBlock m_lumaClipboard;
    bool m_lumaClipboardValid = false;
    EditorGlossBlock m_glossClipboard;
    bool m_glossClipboardValid = false;
    EditorSssBlock m_sssClipboard;
    bool m_sssClipboardValid = false;

    // The light the panel edits: the map light or the custom one, whichever was picked last.
    // Null when the selection is a surface or nothing at all.
    EditorLight *SelectedLight();
    // "light 8" for one the level carries, "custom 0" for one the editor authored.
    std::string SelectedLightLabel() const;
    // The ID the cluster light lists know the selected light by.
    uint64_t SelectedLightUniqueID() const;
    // Selects one light and makes its origin the pick point, the way a click on its gizmo does.
    void SelectLight(int32_t index, bool custom);
    size_t TotalSelectedLights() const;
    bool HasMultiLightSelection() const;
    bool IsLightSelected(int32_t index, bool custom) const;
    LightProjectionCamera MarqueeCamera() const;
    void CancelMarqueeSelection();
    void CommitMarqueeSelection();
    void SyncPrimaryLightSelection();
    void ResetMultiSelectedLightsToBaseline();

    // How a light the editor invents is placed: the game editor's Add, Duplicate and Clone
    // differ only in where the copy starts.
    enum class LightSpawn
    {
        // In front of the camera, for Add light.
        Camera,
        // One step above the light being copied, so the two are told apart at once.
        Duplicate,
        // At the pick point, aimed down the pick ray: Clone drops it where the author looks.
        Clone,
    };

    // Appends `source`, or a default light when it is null, to the custom list and selects it:
    // the game editor's Add, Clone (from a map light) and Duplicate (from a custom one).
    void AddCustomLight(const EditorLight *source, LightSpawn spawn);
    void DuplicateSelectedLight();
    void CloneSelectedLight();
    void CopySelectedLights();
    void PasteCopiedLights();
    void RemoveSelectedLights();
    void RemoveAllMapLights();
    void RemoveSelectedCustomLight();
    void HandleEffectsDeleteKey();
    void HandleOverlaysUnmodifiedKey(EditorKey key);
    void HandleMaterialUnmodifiedKey(EditorKey key);
    void HandleUnmodifiedEditorKey(EditorKey key);

    void UpdatePendingUndoResetOrCommit();
    void Frame();
    void RenderSceneFrameContents(float deltaSeconds);
    void SubmitSceneFrame();
    void RequestInteractiveScreenshot();
    bool ShouldSuppressUiForScreenshot() const;
    void ClearInteractiveScreenshotState();
    void TryRequestScreenshot();
    void TryCompleteScreenshot();
    void AdvanceRenderedFrameCount();
    void Shutdown();
    QrMaterial GetCutoutBackingMaterial();
    QrMaterial GetOverlayStageMaterial(const std::string &imageName, bool clampMap,
                                       bool cleanAdditiveBlack, bool addScreenEmission = false);
    QrMaterial GetOverlayStageMaterial(const EditorOverlayMaterialRequest &request);
    void DestroyOverlayMaterials();
    void UploadOverlayGeometry(float timeSeconds);

    void FlushPendingSceneUpdates();
    void MaintainFlyLookCapture();
    bool HandlePlayProcessEvent(const EditorEvent &event);
    void RestoreFocusFromInputEvent(const EditorEvent &event);
    void HandleEvent(const EditorEvent &event);
    void HandleMouseMoveEvent(const EditorEvent &event);
    void HandleMouseButtonEvent(const EditorEvent &event);
    void HandleViewportLeftPress(const EditorEvent &event);
    void HandleViewportLeftRelease(const EditorEvent &event);
    bool TryHandleCameraSpeedWheel(const EditorEvent &event);
    void HandleMouseWheelEvent(const EditorEvent &event);
    void UpdatePreviewOrbitDrag(int32_t x, int32_t y);
    void UpdatePreviewPanDrag(int32_t x, int32_t y);
    void HandlePreviewOrbitMouseButton(const EditorEvent &event);
    void HandleKeyEvent(const EditorEvent &event);
    bool CanDispatchCtrlShortcut(bool ctrl, bool alt) const;
    void HandleModeCopyShortcut();
    void HandleModePasteShortcut();
    void HandleModeCtrlShortcut(EditorKey key);
    bool HasActiveViewportDrag() const;
    bool HasActiveGizmoDrag() const;
    void HandleUndoRedoShortcut(bool shift);
    bool HandlePerfOverlayShortcut(EditorKey key, bool shift);
    bool HandleEffectsCopyPasteShortcut(EditorKey key, bool shift);
    void HandleCtrlShortcut(EditorKey key, bool shift);
    void HandleFocusLost();
    bool HasPickableSceneContent() const;
    bool TryPickDecorationMaterial(const EditorFacePick &facePick, const float direction[3]);
    const char *ResolveActiveViewportDragHint() const;
    void LatchSessionFingerprints();
    std::string FormatSessionBarState() const;
    void DrawSessionPromptDirtyFiles();

    EditorWindow m_window;
    void *m_nativeInstance = nullptr;
    QrInstance m_instance = nullptr;
    QrMaterial m_material = QR_NO_MATERIAL;
    EditorSceneRuntime m_runtime;
    EditorScene &m_scene;
    EditorMaterialTable &m_materials;
    EditorMaterialBakes &m_materialBakes;
    EditorRenderSettings &m_settings;
    EditorSunState &m_sun;
    std::vector<EditorLight> &m_customLights;
    std::vector<EditorLevelEffect> &m_levelEffects;
    std::vector<EditorLocalLightVolume> &m_localLightVolumes;
    std::vector<EditorEmissiveLight> &m_emissiveLights;
    std::vector<EditorGeneratedLightBase> &m_generatedLightBases;
    std::vector<EditorEmitterLightOverride> &m_emitterLightOverrides;
    std::vector<QrMaterial> &m_textureMaterials;
    std::vector<EditorMaterialEmission> &m_textureEmissions;
    std::unordered_map<std::string, int32_t> &m_textureIndexByName;
    std::unordered_set<std::string> &m_missingExternalTextures;
    std::vector<uint8_t> m_palette;
    EditorAssetSource m_assets;
    EditorUi m_ui;

    bool HasLoadedScene() const { return m_sceneLoaded; }
    void RebuildAssetMounts();
    void RebuildMapCatalog();
    void RefreshMapCatalogSavedFlags();
    void RefreshDiscoveredMods();
    void UnloadSceneResources();
    bool OpenSceneNow(const std::string &path);
    void CloseSceneNow();
    bool ReloadSceneNow();
    bool OpenModNow(const std::string &modPath, bool useModYamlPaths);
    void UnloadModNow();
    void RequestSessionAction(PendingSessionAction action, const std::string &path = {},
                              bool flag = false);
    void ExecutePendingSessionAction();
    void ProcessDeferredSessionAction();
    void OpenLevelBrowserDialog();
    void OpenModBrowserDialog();
    void DrawMainMenuBar();
    void DrawFileMenu();
    void DrawEditMenu();
    void DrawLevelsInModSubmenu();
    void DrawSwitchModSubmenu();
    void DrawModeMenu();
    void DrawViewMenu();
    void DrawMenuBarStatus();
    void DrawOpenLevelDialog();
    void DrawOpenLevelModTab(std::string &chosenPath);
    void DrawOpenLevelFsTab(std::string &chosenPath);
    void DrawOpenModDialog();
    void DrawDetectedModsList(std::string &modToLoad);
    void DrawModDirectoryList();
    void DrawEmptySceneOverlay();

    void InitEditorSessionMode();
    void StartEditorMode(EditorMode mode);
    void BackToChooser();
    void DrawEditorOverlay(float deltaSeconds);
    void DrawModeChooser();
    void DrawMaterialEditorPanel();
    bool DrawMaterialOverlayCategoryShortcut(const std::string &matName,
                                             const EditorTexture *matTex);
    void ResetMaterialInspectionIfChanged(int32_t materialIndex);
    void DrawMaterialEditorBody(int32_t materialIndex, bool showFaceHeader);
    void DrawMaterialPbrSectionsTail(const std::string &matName, EditorMaterialParams &params,
                                     const EditorMaterialParams &base, int32_t materialIndex);
    bool DrawMaterialFilterControlsBar();
    bool MatchesMaterialStatusFilter(const std::string &matName,
                                     const EditorMaterialParams &mp) const;
    std::vector<int32_t> CollectFilteredMaterialIndices(int32_t &outComboSel) const;
    void RebuildExtraMaterialCatalog();
    int32_t EnsureExtraMaterial(const EditorExtraMaterialEntry &entry);
    std::string FindExtraMaterialPreviewTexture(const std::string &matName) const;
    int32_t ResolveMaterialTextureWithCatalogFallback(const std::string &name);
    int32_t ResolveMaterialDiffuseTexture(const std::string &matName,
                                          const EditorMaterialParams &params);
    std::vector<int32_t> CollectFilteredExtraMaterials(int32_t &outComboSel) const;
    std::string FormatExtraMaterialListLabel(const EditorExtraMaterialEntry &entry) const;
    void DrawExtraMaterialsTabSection();
    void DrawMaterialLiveTexturePreviewCard(int32_t materialIndex,
                                            const EditorExtraMaterialEntry *extraEntry);
    void DrawMaterialEditorMaterialsTab();
    void DrawMaterialEditorModelsTab();
    void DrawModelTabSkinSelector();
    void DrawModelTabSurfaceSelector();
    void DrawMaterialEditorLumaBlocks(const std::string &name, EditorMaterialParams &params,
                                     int32_t materialIndex);
    void DrawMaterialEditorGlossBlocks(const std::string &name, EditorMaterialParams &params,
                                      int32_t materialIndex);
    bool DrawMaterialEditorShaderStages(const std::string &matName, EditorMaterialParams &params);
    void DrawMaterialEditorSssBlocks(const std::string &name, EditorMaterialParams &params,
                                     int32_t materialIndex);
    void DrawMaterialEditorEntitiesTab();
    void DrawMaterialEditorLiquidsTab();
    void DrawMaterialEditorSystemTab();
    void DrawSystemTab();
    void DrawSystemAiProvidersSection();
    void DrawPostProcessingSection();
    void TriggerTestShockwave();
    void TriggerTestWaterDrops();
    void UploadDistortions();
    void ResetLiquidsTab();
    void ResetSystemTab();
    void ResetActiveLightEditorTab();
    void DrawSelectedLocalVolumeGizmo(ImDrawList *draw, const EditorLocalLightVolume &sel);
    bool TryHitLocalVolumeAxisArrow(const EditorLocalLightVolume &sel, int32_t axis,
                                    const float originScreen[2], const float cursor[2],
                                    float &ioBestDist, float outDir[2],
                                    float &outPixelsPerUnit) const;
    bool TryHitLocalVolumeFaceHandle(const EditorLocalLightVolume &sel, int32_t axis, int32_t sgn,
                                     const float cursor[2], float &ioBestDist, float outDir[2],
                                     float &outPixelsPerUnit) const;
    bool DispatchModeSpecificHover();
    bool HasUnsavedSystemSettings() const;
    std::string ResolveSystemConfigPath() const;
    bool SaveSystemConfigSession();
    void ResetActiveMaterialTab();
    struct MultiLightEditTargets
    {
        std::vector<const EditorLight *> constPtrs;
        std::vector<bool> isCustomFlags;
        std::vector<EditorLight *> directLightPtrs;
        std::vector<int32_t> emitterIndices;
    };

    void DrawLightEditorPanel();
    bool DrawEntityLightFilterAndSelector();
    void DrawLightEditorEntityTab();
    void DrawLightEditorLocalVolumesTab();
    void DrawLocalVolumesViewportExtras();
    void UpdateLocalVolumesHover();
    int32_t HitTestLocalVolumeGizmoHandle(float cursorX, float cursorY, float outDir[2],
                                          float &outPixelsPerUnit) const;
    bool BeginLocalVolumeGizmoDrag(float cursorX, float cursorY);
    void UpdateLocalVolumeGizmoDrag(float cursorX, float cursorY);
    void FinishLocalVolumeGizmoDrag(bool kept);
    bool TryPickLocalVolumeViewport(float cursorX, float cursorY);
    bool ShouldWriteLocalVolumesBlock() const;
    void DrawEmitterControlsForSelected();
    void CollectMultiLightEditTargets(MultiLightEditTargets &outTargets);
    void ApplyEmitterFieldBatch(const std::vector<int32_t> &emitterIndices,
                                const std::function<void(EditorEmitterLightOverride &,
                                                         const EditorGeneratedLightBase *)> &mutator);
    void ApplyMultiEmitterOverrideBatch(const std::vector<int32_t> &emitterIndices,
                                      std::vector<EditorEmitterLightOverride> &ovs,
                                      const std::function<void(EditorEmitterLightOverride &)> &mutator);
    bool DrawMultiEmitterBasicFields(const std::vector<int32_t> &emitterIndices,
                                     std::vector<EditorEmitterLightOverride> &ovs,
                                     const MultiEmitterAggregate &agg);
    bool DrawMultiEmitterSpotAndRasterFields(const std::vector<int32_t> &emitterIndices,
                                             std::vector<EditorEmitterLightOverride> &ovs,
                                             const MultiEmitterAggregate &agg);
    bool DrawMultiEmitterEffectsAndRasterFields(const std::vector<int32_t> &emitterIndices,
                                                std::vector<EditorEmitterLightOverride> &ovs,
                                                const MultiEmitterAggregate &agg);
    bool DrawMultiLightBasicFields(const MultiLightAggregate &agg,
                                   const MultiLightEditTargets &targets);
    bool DrawMultiLightColorAndStyleFields(const MultiLightAggregate &agg,
                                           const MultiLightEditTargets &targets);
    bool DrawMultiLightSpotFields(const MultiLightAggregate &agg,
                                  const MultiLightEditTargets &targets);
    bool DrawMultiLightEffectsFields(const MultiLightAggregate &agg,
                                     const MultiLightEditTargets &targets);
    void DrawMultiSelectedLightsInspector();
    void DrawMultiSelectedEmitterFields(const std::vector<int32_t> &emitterIndices);
    void DrawLightEditorCustomTab();
    void DrawSkyScopeOverrideCheckbox();
    void DrawLightEditorGlobalTab();
    void DrawLightEditorSkySunTab();
    void DrawLightEditorCloudsFogTab();
    void DrawEffectsEditorPanel();
    void DrawEffectsEntityFxTab();
    void DrawEntityFxCatalogSection();
    void DrawEntityFxCatalogToolbar();
    void DrawEntityFxCatalogList(const std::string &needle);
    bool EntityFxCatalogMatchesCategory(const EntityFxCatalogItem &item, int32_t filter) const;
    bool EntityFxCatalogMatchesFilter(const EntityFxCatalogItem &item, int32_t filter,
                                      const std::string &needle) const;
    int32_t FindEntityFxCatalogBinding(const EntityFxCatalogItem &item) const;
    int32_t CreateEntityFxBindingFromCatalog(const EntityFxCatalogItem &item);
    void SelectEntityFxCatalogItem(const EntityFxCatalogItem &item);
    void AddEntityFxCatalogItem(const EntityFxCatalogItem &item);
    void AppendEntityFxBuiltInCatalog();
    void AppendEntityFxSceneCatalog();
    void DrawEntityFxPreviewSection();
    void DrawEntityFxBindingInspector();
    void DrawEntityFxBindingMatchFields(qray::fx::EffectBinding &b, bool &edited);
    void DrawEntityFxSlotsSection();
    void DrawEntityFxSlotList(std::vector<qray::fx::EffectSlot> &slots, int32_t &selectedSlot,
                              qray::fx::EffectBindingSection section,
                              const std::vector<qray::fx::EffectSlot> *baseSlots,
                              bool allowRecipePopup, bool &ioEdited);
    void DrawEntityFxSlotToolbar(std::vector<qray::fx::EffectSlot> &slots, int32_t &selectedSlot,
                                 bool &ioEdited);
    void DrawEntityFxRecipePopupMenu(bool &ioEdited);
    void DrawEntityFxSlotActions(std::vector<qray::fx::EffectSlot> &slots, int32_t &selectedSlot,
                                 size_t slotIndex, int32_t &deleteSlot, bool &ioEdited);
    bool DrawEntityFxSlotBody(qray::fx::EffectSlot &slot, const qray::fx::EffectSlot *baseSlot,
                              qray::fx::EffectBindingSection section,
                              bool *outBrowseGpuTexture = nullptr);
    static uint32_t PreviewClusterAtMeters(const float posMeters[3], void *user);
    static bool PreviewPointInSolidMeters(const float posMeters[3], void *user);
    static QrMaterial PreviewResolveTextureMaterial(const char *texturePath, void *user);
    void OpenEntityFxTextureBrowser();
    void DrawEntityFxRecipesSection();
    void DrawEntityFxRecipeCreateButtons();
    void DrawEntityFxRecipeSelector();
    void DrawEntityFxRecipeApplyButtons();
    void DrawEntityFxRecipeEditorFields();
    void DrawEntityFxRecipeEditorActions();
    void SaveWorkingEntityFxRecipe();
    void RevertEntityFxWorkingRecipe(int32_t savedIdx);
    void DeleteEntityFxWorkingRecipeOverride();
    int32_t FindEntityFxRecipeIndex(const std::string &name, bool userOnly) const;
    void ReloadEntityFxMergedRecipes();
    void RebuildEntityFxCatalog();
    void SyncEntityFxRuntime();
    void SyncMapEntityEffectsDocument();
    void StepMapEntityEffects(float deltaSeconds);
    void MarkEntityFxEdited(bool rebuildPreview = true);
    void ResetActiveEntityFx();
    void SelectEntityFxBinding(int32_t idx, bool updatePreviewModel);
    void EnsureEntityFxPreviewModel(const std::string &modelPath);
    std::string ResolveEntityFxWantedModelPath(const std::string &modelPath) const;
    bool TrySelectEntityFxPreviewModel(const std::string &wanted);
    int32_t FindModelCatalogIndexForPath(const std::string &modelPath) const;
    void LoadFallbackEntityFxPreviewModel();
    bool IsEntityFxPreviewActive() const;
    bool IsPreviewStageActive() const;
    bool ShouldRenderEntityFxPreviewModel() const;
    bool IsPreviewAutoRotateEnabled() const;
    bool IsLiveSyncPlayProcess() const;
    void AdvanceEntityFxPreview(float deltaSeconds);
    void ResetNativeEntityFxPreviewState(bool bumpGeneration);
    void EvaluateNativeEntityFxPreview(float dt, const EditorCameraBasis &cam,
                                       const EntityFxPreviewFrame &frame,
                                       const float localVelocityUnits[3]);
    QrMaterial ResolveNativeEffectMaterial(const std::string &materialName,
                                           bool cleanAdditiveBlack, bool addScreenEmission);
    void UploadNativeEffectPreviewGeometry();
    void UploadNativeEffectPreviewLights(QrResult &lastResult);
    void ComputePreviewStageCenterAndRotation(float outCenter[3],
                                              float outRotation[3][3]) const;
    EntityFxPreviewFrame ComputeEntityFxPreviewFrame() const;
    void StepEntityFxPreviewRuntime(float dt, const EditorCameraBasis &cam);
    void RefreshEntityFxPreviewEmitters();
    void TriggerEntityFxPreviewEvent();
    void ApplyEntityFxRecipeToBinding(int32_t recipeIndex, bool replaceSlots);
    void SaveEntityFxRecipesToDisk();
    void ProcessPendingEntityFxAutoSave();
    void DrawEntityFxViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam);
    void HandleEntityFxViewportMouseButton(const EditorEvent &event);
    bool BeginEntityFxGizmoDrag(const EditorEvent &event);
    bool UpdateEntityFxGizmoDrag(float cursorX, float cursorY);
    bool UpdateEntityFxGizmoDragFromEvent(const EditorEvent &event);
    void FinishEntityFxGizmoDrag(bool kept);
    void UpdateEntityFxGizmoHover(float cursorX, float cursorY, bool uiWantsMouse);
    void ResetActiveEffectsTab();
    void DrawEffectsVolumesTab();
    void DrawEffectsVolumeToolbar(bool hasSelection);
    void DrawEffectsVolumeList();
    void DrawMapSpriteMarkersPanel();
    void DrawSpriteFilterPopup(EditorLevelEffect &fx);
    void DrawSpriteEmitterInspector(EditorLevelEffect &fx, const EditorLevelEffect *base);
    void DrawEffectGroupAndClipboardRow(EditorLevelEffect &fx);
    void CopySelectedEffectSettings();
    void PasteEffectSettingsToSelection();
    size_t CountEffectGroupPeers(int32_t index) const;
    bool IsEffectGroupPeer(size_t index) const;
    void PropagateEffectGroupEdit(size_t index, const EditorLevelEffect &before);
    void DrawSelectedEffectInspector();
    void DrawEffectsEditorViewportExtras();
    void DrawSelectedEffectGizmo(ImDrawList *draw);
    void AddLevelEffect(EditorEffectShape shape, bool fromPickPoint);
    int32_t CreateOrSelectReplacementEffect(const EditorSpriteMarker &marker);
    int32_t PickMapSpriteMarker(const float rayOrigin[3], const float rayDir[3],
                                float &outDistance) const;
    void CloneSelectedEffect();
    void CopySelectedEffect();
    void PasteCopiedEffect();
    void RemoveSelectedEffect();
    void FocusSelectedEffect();
    void GenerateLavaEffectsInEditor();
    void HandleEffectsModePick(const float direction[3], float surfaceDistance, bool hitSurface,
                               const EditorFacePick &facePick);
    void UpdateEffectsHover();
    int32_t HitTestEffectGizmoAxis(float cursorX, float cursorY, float outDir[2],
                                   float &outPixelsPerUnit) const;
    bool BeginEffectGizmoDrag(float cursorX, float cursorY);
    void UpdateEffectGizmoDrag(float cursorX, float cursorY);
    void FinishEffectGizmoDrag(bool kept);
    void DrawParticleGizmoToolbarBar();
    void DrawParticleBurstsTab();
    void DrawParticleEmittersTab();
    void DrawParticleVectorFieldsTab();
    void RemoveSelectedParticleEmitter();
    void RemoveSelectedVectorField();
    void DrawParticleEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam,
                                          bool showWorldExtras);
    void HandleParticleModePick(const EditorFacePick &facePick);
    void EnsurePhysicsPreviewReady();
    void EnsurePhysicsEvalFresh();
    void SyncPhysicsPresetForCurrentModel();
    void MarkPhysicsPresetEdited();
    void AdvancePhysicsPreview(float deltaSeconds);
    void EnsurePhysicsJoltInitialized();
    void DrawPhysicsEditorPanel();
    void DrawPhysicsGlobalSystemSection();
    void DrawPhysicsModelBrowserSection();
    void DrawPhysicsPresetPreviewSection();
    void DrawPhysicsCutListSection();
    void DrawSelectedPhysicsCutInspector();
    bool DrawSelectedCutClipboardActions(EditorCutPlaneDef &cut);
    bool DrawSelectedCutParentCombo(EditorCutPlaneDef &cut);
    void DrawGlobalPhysicsCollisionOverlay(ImDrawList *drawList, const EditorCameraBasis &cam);
    void DrawMaterialPreviewCollisionBoxes(ImDrawList *drawList, const EditorCameraBasis &cam);
    void DrawPhysicsEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam);
    bool HandlePhysicsViewportMouseButton(const EditorEvent &event);
    bool TryBeginPhysicsGizmoDrag(const EditorEvent &event);
    bool TryPlaceClickCutAtCursor(const EditorEvent &event);
    bool TrySelectPhysicsCutAtCursor(const EditorEvent &event);
    bool UpdatePhysicsGizmoDrag(float cursorX, float cursorY);
    void FinishPhysicsGizmoDrag(bool kept);
    void UpdatePhysicsGizmoHover(float cursorX, float cursorY, bool uiWantsMouse);
    void UploadPhysicsPreviewModel(const float worldCenter[3], float scale,
                                   const float rotation[3][3], uint32_t cluster);
    void LoadDismemberSession();
    bool SaveDismemberSession();
    bool HasUnsavedDismemberChanges() const;
    void ResetPhysicsRuntimeResources();
    const EditorDismemberPreset *FindActiveOrBaseDismemberPreset(const std::string &modelPath) const;
    void CopyPhysicsPreset();
    void PastePhysicsPreset();
    void ResetCurrentPhysicsPresetToBaseline();
    void TriggerPhysicsDropSimulation();
    void DrawDecorationsEditorPanel();
    void DrawDecorationCatalogSection();
    void DrawDecorationCatalogList();
    void DrawPlacedDecorationsListSection();
    bool DrawSelectedDecorationIdentityFields(EditorModelDecoration &dec,
                                              const EditorModelDecoration *base,
                                              const uint8_t *pal,
                                              const EditorPreviewModel *&model);
    bool DrawSelectedDecorationTransformFields(EditorModelDecoration &dec,
                                               const EditorModelDecoration *base,
                                               int32_t attachedLightIdx);
    bool DrawSelectedDecorationTransformButtons(EditorModelDecoration &dec,
                                                int32_t attachedLightIdx);
    bool DrawSelectedDecorationVariantFields(EditorModelDecoration &dec,
                                             const EditorModelDecoration *base,
                                             const EditorPreviewModel *model);
    bool DrawSelectedDecorationAnimationFields(EditorModelDecoration &dec,
                                               const EditorModelDecoration *base,
                                               const EditorPreviewModel *model);
    void DrawSelectedDecorationSceneLinks(const EditorModelDecoration &dec,
                                          int32_t attachedLightIdx);
    void OpenDecorationBrowseDialog(bool targetSelectedModel);
    void DrawDecorationBrowseDirectoryControls();
    void DrawDecorationBrowseFileList(std::string &outChosenFile);
    void ApplyImportedDecorationFile(const std::string &chosenFile);
    void DrawDecorationBrowseDialog();
    void DrawDecorationViewportMarker(ImDrawList *drawList, const EditorCameraBasis &cam,
                                      const uint8_t *palette768, size_t index);
    void DrawDecorationsEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam);
    void PlaceSelectedCatalogDecoration(const EditorFacePick &facePick, const float direction[3]);
    int32_t PickDecorationFromScene(const EditorFacePick &facePick, const float direction[3]) const;
    void RotateAttachedLightForDecoration(int32_t attachedLightIdx, const float pivotOrigin[3],
                                          const float prevAngles[3], const float nextAngles[3]);
    void UpdateDecorationGizmoHover();
    bool BeginDecorationGizmoDrag(float cursorX, float cursorY);
    void UpdateDecorationGizmoDrag(float cursorX, float cursorY);
    void FinishDecorationGizmoDrag(bool kept);
    bool BeginDecorationGrab();
    void UpdateDecorationGrab();
    void FinishDecorationGrab(bool kept);
    void HandleDecorationsModePick(const EditorFacePick &facePick, const float direction[3]);
    const EditorAliasInstance *FindAliasInstanceForDecoration(int32_t decIdx) const;
    int32_t FindAttachedLightIndexForDecoration(int32_t decIdx) const;
    void TransformAttachedLightForDecoration(int32_t lightIdx, const float oldOrigin[3],
                                             const float newOrigin[3], const float *rotAxis,
                                             float deltaDeg, float scaleRatio);
    bool AddDecorationModel(const std::string &modelPath, const float origin[3],
                            const float angles[3]);
    void DuplicateSelectedDecoration();
    void CopySelectedDecoration();
    void PasteCopiedDecoration();
    void RemoveSelectedDecoration();
    void FocusSelectedDecoration();
    void DrawPanelActionBar(bool isLightEditor);
    void DrawLightEditorViewportExtras();
    void UploadTorchLight(QrResult &lastResult);
    void BuildPreviewLight(EditorLight &outLight) const;
    void UploadPreviewLight(QrResult &lastResult);
    bool HasActiveViewportPlacement() const;
    EditorEscapeState BuildEscapeState() const;
    bool DismissModalOrDialogEscape(EditorEscapeAction action);
    bool DismissViewportOrPanelEscape(EditorEscapeAction action);
    bool DismissActiveEditorWindow(EditorEscapeAction action);
    bool CancelActivePlacementOrDialog();
    bool HandleEditorModeKeyDown(int key);
    void PlaceLightOrSunFromPick(const float direction[3], float surfaceDistance, bool hitSurface);
    void ToggleAdditiveLightSelection(int32_t light, bool lightCustom);
    void SetSingleLightSelection(int32_t light, bool lightCustom);
    void HandleLightModePick(const float direction[3], float surfaceDistance, bool hitSurface);
    void OpenTextureBrowserForSlot(const std::string &materialName, EditorTextureSlot slot);
    void OpenTextureBrowserForAuthoredDecal(bool forSelectedDecal);
    void ApplyEntityFxTextureBrowserSelection(const std::string &chosen);
    void ApplyTextureBrowserSelection();
    void ClearOverlayModeTransientState();
    void DrawOverlaysEditorPanel();
    void DrawOverlaysLevelTab();
    void DrawOverlaysPlaceNewDecalSection();
    void DrawOverlaysAuthoredDecalListSection();
    void DrawOverlaysAuthoredTab();
    void DrawOverlaysEditorViewportExtras(ImDrawList *drawList, const EditorCameraBasis &cam);
    void UpdateAuthoredDecalGizmoHover();
    void UpdateOverlaysViewportHoverPick();
    void UpdateOverlaysHover();
    void HandleOverlaysModePick(const EditorFacePick &facePick, const float direction[3]);
    void CommitOverlayMarqueeSelection();
    bool BeginOverlayGizmoDrag(float cursorX, float cursorY);
    void UpdateOverlayGizmoDrag(float cursorX, float cursorY);
    void FinishOverlayGizmoDrag(bool kept);
    bool BeginOverlayGrab();
    void UpdateOverlayGrab();
    void FinishOverlayGrab(bool kept);
    void CopySelectedAuthoredDecal();
    void PasteCopiedAuthoredDecal();
    void DuplicateSelectedAuthoredDecals();
    void RemoveSelectedOverlaysOrDecals();
    void ToggleHideSelectedOverlaysOrDecals();
    void FocusSelectedOverlayOrDecal();
    void ResetActiveOverlaysTab();
    void MarkOverlaysEdited(bool needsStaticReupload = false);
    void ClearSurfaceSelection();
    void CommitSurfaceMarqueeSelection();
    void MarkSurfacesEdited();
    void ToggleHideSelectedSurfaceIslands();
    void ToggleHideSelectedSurfaceFaces();
    void ToggleHideSelectedSurfaces();
    void DisableSelectedSurfaces();
    void FocusSelectedSurface();
    void DrawMaterialSelectedSurfaceCard();
    void DrawSurfaceGroupCreateAndList(const std::unordered_map<std::string, size_t> &memberCounts);
    void HandleSurfaceGroupMembershipActions();
    void DrawSelectedSurfaceGroupOverridesPanel();
    void SelectSurfaceIslandRow(int32_t idx, bool additive);
    void DrawLevelSurfaceIslandListSection(
        const std::unordered_map<std::string, std::string> &islandGroupMap);
    void DrawMaterialSurfacesAndGroupsTab();
    void OpenAiTextureGeneratorDialog(int32_t materialIndex, EditorTextureSlot slot);
    void RefreshAiReferenceMaterialBuffers(EditorAiDialogState &state);
    QrMaterial ResolveAiCandidatePreviewMat(const std::string &matName, int32_t &loadsBudget);
    void DrawAiTextureGeneratorDialog();
    void ApplyGeneratedAiTextureToMaterial(EditorAiDialogState &state);
    void ApplyGeneratedAiAllPbrMapsToMaterial(EditorAiDialogState &state);
    bool IsAiTextureDialogOpen() const;
    bool CancelAiTextureGeneratorDialog();
    void ShutdownAiTextureGeneratorDialog();
    void DeferDestroyMaterial(QrMaterial &mat);
    void FlushDeferredDestroyMaterials();
    int32_t RegisterOrUpdateGeneratedTexture(const std::string &relPath, uint32_t width,
                                             uint32_t height, const std::vector<uint8_t> &rgba);
    void MarkMaterialsEdited();
    void MarkMaterialEdited(int32_t materialIndex);
    void InvalidateMaterialOverlayCache(const std::string &matName,
                                        const EditorMaterialParams &params,
                                        const EditorTexture *matTex);

    bool IsModelPreviewActive() const;
    bool IsModelOrbitMode() const;
    void RebuildModelCatalog();
    int32_t EnsurePreviewSkinTexture(const EditorTexture &skin);
    int32_t EnsureModelSkinMaterial(const std::string &skinName);
    bool SelectPreviewModel(int32_t catalogIndex);
    bool SelectPreviewModelByPath(const std::string &modelPath, const std::string &skinName = {},
                                  const std::string &animName = {});
    bool LoadStandalonePreviewModel(const std::string &modelPath);
    void ApplyPreviewModelAnimAndSkin(const std::string &animName, const std::string &skinName);
    bool SelectLevelEntityPart(int32_t entityIndex, int32_t partIndex);
    void FocusCameraOnLevelEntity(int32_t entityIndex);
    int32_t FindBoundLightIndexForEntityName(const std::string &entityName);
    bool TryPickLevelEntity(const EditorFacePick &facePick, const float direction[3]);
    bool TrySelectBoundLightFromEntityPick(const std::string &lightEntityName);
    void ClearSceneSelectionForEntityPick();
    void DrawLevelEntityPreviewLayerControls();
    void DrawModelsTabLevelEntityInspector();
    void DrawModelsTabLevelEntityPartSelector(const EditorLevelEntity &ent);
    void DrawModelsTabLevelEntityBoundLightButton(const EditorLevelEntity &ent);
    void DrawModelsTabCatalogSelector();
    void AdvancePreviewModelMotion(float deltaSeconds);
    void AdvancePreviewGroupAnimation(float deltaSeconds);
    void DrawPerfOverlayIfEnabled();
    void SubmitDynamicSceneLayers(double currentTime, float cameraFar, bool isolateModel);
    void UploadPreviewAssemblySiblings(
        float timeSeconds, uint32_t cluster, float scale, const float worldCenter[3],
        const float rotation[3][3], const EditorPreviewModelFrame &rootFrame,
        const std::vector<EditorPreviewModelJointPose> *animJoints);
    struct PreviewSiblingPoseContext;
    static void ComputeAssemblySiblingWorldPose(const EditorLevelEntity &ent,
                                                const EditorLevelEntityPart &sib,
                                                const PreviewSiblingPoseContext &ctx,
                                                bool applyBindJoint, float outCenter[3],
                                                float outRot[3][3], float &outScale);
    void UploadSinglePreviewAssemblySibling(const PreviewSiblingPoseContext &ctx,
                                            const EditorLevelEntity &ent, size_t partIdx);
    struct ActivePreviewFrameState;
    void UploadPreviewMultiSectionModel(const ActivePreviewFrameState &frameState,
                                        float timeSeconds, uint32_t cluster, float scale,
                                        const float worldCenter[3], const float rotation[3][3]);
    void UploadPreviewSingleMeshModel(const ActivePreviewFrameState &frameState, uint32_t cluster,
                                      float scale, const float worldCenter[3],
                                      const float rotation[3][3]);
    void SelectPreviewModelSkin(int32_t skinIndex);
    void SelectPreviewModelSection(int32_t sectionIndex);
    std::string ActivePreviewSectionMaterialName(const EditorPreviewModelSection &section) const;
    int32_t ActivePreviewSkinCount() const;
    const char *ActivePreviewSkinName(int32_t index) const;
    void ResetPreviewView();
    void ComputePreviewPose(float outCenter[3], float &outScale, float outRotation[3][3]) const;
    QrMaterial ResolvePreviewMaterial(const std::string &skinName, const EditorMaterialParams &params,
                                      bool forceEnvBase = false);
    void UploadPreviewModel(float timeSeconds = 0.0f);
    bool SaveSessionToDisk();
    void CancelSessionChanges();
    void RequestEditorExit();
    void DrawFilePlayMenuItem();
    bool CanPlayCurrentLevel() const;
    void RequestPlayLevel();
    bool PreparePlayLevelLaunch(EditorProcessLaunch &outLaunch, std::string &outLogLine,
                                std::string &outError) const;
    bool PlayLevelNow();
    bool PollPlayProcess();
    bool ShouldTickLiveSyncFrame() const;
    void TickLiveSyncPlayFrame();
    void SuspendRendererForPlay();
    bool TryResumeRendererAfterPlay();
    bool ResumeRendererFromPlay();
    bool StepMainLoopIteration();
    void ApplyBaselineCapture();
    bool HasUnsavedEditorChanges() const;
    bool IsUndoGestureInProgress() const;
    void CancelActiveViewportDrags();
    EditorUndoSnapshot CaptureUndoSnapshot() const;
    void ResetUndoHistory();
    void ClearUndoHistory();
    void CommitPendingUndoSnapshotIfNeeded();
    void RestoreUndoSurfaceSelection(const EditorUndoSelection &selection);
    void ClearAllViewportHoverState();
    void RestoreUndoSelectionAndClearHover(const EditorUndoSelection &selection);
    void ApplyUndoSnapshotStateFields(const EditorUndoSnapshot &snapshot);
    void FinalizeUndoSnapshotSceneSync(bool materialsChanged, bool decorationsChanged,
                                       bool overlayStaticChanged, bool surfacesChanged);
    void ApplyUndoSnapshot(const EditorUndoSnapshot &snapshot);
    void RebuildDirtyFlagsAfterUndo();
    void FlushPendingSceneUpdatesIfDirty();
    const EditorUndoSnapshot *StepUndoHistory(int32_t requestedDelta, std::string &outLabel,
                                              int32_t &outStepsDone);
    void RequestUndo();
    void RequestRedo();
    void ProcessPendingUndoRedo();

    bool m_sceneLoaded = false;
    PendingSessionAction m_pendingAction = PendingSessionAction::None;
    std::string m_pendingActionPath;
    bool m_pendingActionFlag = false;
    PendingSessionAction m_deferredAction = PendingSessionAction::None;
    std::string m_deferredActionPath;
    bool m_deferredActionFlag = false;
    bool m_openLevelDialog = false;
    bool m_openModDialog = false;
    int32_t m_openLevelTab = 0;
    char m_openLevelSearch[64] = {};
    bool m_showBrushSubmodels = false;
    int32_t m_selectedCatalogMap = -1;
    std::vector<MapCatalogItem> m_mapCatalog;
    std::string m_fileBrowserDir;
    char m_fileBrowserPathInput[512] = {};
    std::string m_selectedBrowserFile;
    std::string m_modBrowserDir;
    char m_modBrowserPathInput[512] = {};
    std::string m_selectedModSubdir;
    bool m_modUseOwnYaml = true;
    bool m_multiplayerMode = false;
    std::vector<std::string> m_discoveredMods;
    std::string m_defaultGameDir;

    bool m_choosingMode = true;
    bool m_hideEmptySceneChooser = false;
    bool m_escapeForwardedToUi = false;
    EditorMode m_editorMode = EditorMode::Material;
    int32_t m_materialTab = 0;
    int32_t m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
    int32_t m_effectsTab = 0;
    int32_t m_selectedParticleEmitter = -1;
    int32_t m_selectedVectorField = -1;
    bool m_burstTestClickArmed = true;
    EditorParticlePreset m_burstTestPreset = EditorParticlePreset::ExplosionSparks;
    float m_burstTestScale = 1.0f;
    float m_burstTestImpactEnergy = 1.0f;
    float m_burstTestEmissionScale = 1.0f;
    bool m_previewLightStyles = true;
    float m_pickNormal[3] = { 0.0f, 0.0f, 1.0f };
    bool m_torchMode = false;
    bool m_showPerfOverlay = false; // shared qray::profiler overlay (View > Performance Overlay)
    int  m_perfOverlayTab = 0;
    bool m_customPlacing = false;
    int32_t m_customCloning = -1;
    bool m_placingSun = false;
    bool m_effectPlacing = false;
    EditorEffectShape m_effectPlaceShape = EditorEffectShape::HeatBox;
    int32_t m_selectedEffect = -1;
    int32_t m_hoverEffect = -1;
    EditorLevelEffect m_effectClipboard;
    bool m_hasEffectClipboard = false;
    int32_t m_hoverEffectGizmoAxis = -1;
    bool m_effectGizmoDragging = false;
    int32_t m_effectGizmoAxis = 0;
    float m_effectGizmoOrigin[3] = {};
    float m_effectGizmoStart[2] = {};
    float m_effectGizmoDirection[2] = {};
    float m_effectGizmoPixelsPerUnit = 0.0f;
    EditorTransformGizmo m_effectTransformGizmo;
    float m_effectGizmoStartDir[3] = { 0.0f, 0.0f, 1.0f };
    bool m_showMapFxMarkers = true;
    char m_spriteFilterSearch[128] = {};
    bool m_effectGroupEdit = false;
    int32_t m_effectGroupMode = 0; // qray::fx::LevelEffectGroupMode
    EditorLevelEffect m_effectSettingsClipboard;
    bool m_hasEffectSettingsClipboard = false;
    int32_t m_selectedLocalVolume = -1;
    int32_t m_hoverLocalVolume = -1;
    int32_t m_hoverLocalVolumeGizmoHandle = -1;
    bool m_localVolumeGizmoDragging = false;
    int32_t m_localVolumeGizmoHandle = -1;
    float m_localVolumeGizmoBackupOrigin[3] = {};
    float m_localVolumeGizmoBackupHalf[3] = {};
    float m_localVolumeGizmoStart[2] = {};
    float m_localVolumeGizmoDirection[2] = {};
    float m_localVolumeGizmoPixelsPerUnit = 0.0f;
    EditorTextureSlot m_textureBrowserSlot = EditorTextureSlot::Base;
    EditorMaterialParams m_materialClipboard;
    bool m_hasMaterialClipboard = false;
    EditorMaterialTable m_baselineMaterials;
    EditorRenderSettings m_baselineSettings;
    EditorSunState m_baselineSun;
    std::vector<EditorLight> m_baselineCustomLights;
    std::vector<EditorLight> m_baselineMapLights;
    std::vector<EditorLevelEffect> m_baselineEffects;
    std::vector<EditorLocalLightVolume> m_baselineLocalVolumes;
    std::vector<EditorEmitterLightOverride> m_baselineEmitterOverrides;
    std::vector<EditorParticleEmitterDef> m_baselineParticleEmitters;
    std::vector<EditorVectorFieldDef> m_baselineVectorFields;
    std::vector<EditorEffectPresetDef> m_effectPresets;
    std::vector<EditorEffectBindingDef> m_globalEffectBindings;
    std::string m_effectsFingerprint;
    bool m_effectsTouched = false;
    std::vector<EditorModelDecoration> m_baselineDecorations;
    EditorRenderSettings m_lastLightBuildSettings;
    bool m_hasLightBuildSettings = false;
    std::string m_scenePath;
    std::string m_gamePath;
    std::string m_initialGamePath;
    std::string m_gameExecutableOverride;
    std::string m_shaderFolder;
    std::string m_blueNoisePath;
    std::string m_waterNormalPath;
    std::string m_fontPath;
    EditorChildProcess m_playProcess;
    bool m_rendererSuspended = false;
    // --tab opens one panel tab on the first frame. A script cannot click a tab without knowing
    // where ImGui laid it out, so it names the tab it wants instead.
    std::string m_initialTab;
    std::string m_requestedTab;
    bool m_initialTabApplied = false;
    std::chrono::steady_clock::time_point m_startTime;
    std::chrono::steady_clock::time_point m_lastFrameTime;
    bool m_running = true;

    float m_cameraPosition[3] = { 4.0f, -6.0f, 3.0f };
    float m_cameraYaw = 1.0f;
    float m_cameraPitch = 0.0f;
    float m_cameraSpeed = 450.0f;
    bool m_looking = false;
    bool m_hasFocus = true;
    int32_t m_lastMouseX = 0;
    int32_t m_lastMouseY = 0;
    bool m_keys[size_t(EditorKey::Count)] = {};
    bool m_showPanel = true;
    uint32_t m_maxFrames = 0;
    uint32_t m_renderedFrames = 0;
    std::string m_screenshotPath;
    bool m_noPanel = false;
    bool m_screenshotInteractive = false;
    bool m_screenshotHideUi = false;
    bool m_screenshotRequested = false;
    bool m_screenshotWritten = false;
    uint64_t m_screenshotRequestId = 0;
    uint32_t m_screenshotWidth = 0;
    uint32_t m_screenshotHeight = 0;
    uint32_t m_screenshotRowPitch = 0;
    std::vector<uint8_t> m_screenshotPixels;

    // Left edge of the right-docked panel and bottom edge of menu bar so overlays stay inside the 3D view.
    bool m_panelVisible = false;
    float m_panelLeft = 0.0f;
    float m_menuBarBottom = 0.0f;

    // The vertical field of view is rebuilt from m_settings each frame.
    // The sun of the level sits in m_runtime.sun (referenced via m_sun).

    // The two scopes of the sky block. `m_skyGlobals` is the text of the file-wide sky a level
    // without a block inherits, kept only as the baseline the level scope compares against, and
    // `m_skyLevel` carries the keys this level overrides. `m_skyGlobal` picks which one the
    // panel edits: the level scope writes the block, the global one removes it.
    EditorLevelSky m_skyGlobals;
    EditorLevelSky m_skyLevel;
    bool m_skyGlobal = true;
    // The game config has already been read, so a scene reload keeps whatever the panel holds
    // instead of re-asserting the file over edits made since.
    bool m_gameConfigApplied = false;

    // The text the panel's own values render to, taken when the session last matched the file. A
    // key whose text still matches it was not edited and writes back the file's own spelling.
    EditorLevelSky m_skyRendered;

    // The Global tab's frame params live in m_frameParams (populated by m_runtime).
    EditorFrameParams m_frameParams;

    // One material per texture name (in m_runtime.materials); selection indices stay on EditorApp.
    int32_t m_selectedMaterial = -1;
    int32_t m_selectedLumaBlock = 0;
    int32_t m_selectedGlossBlock = 0;
    int32_t m_selectedShaderStage = -1;
    int32_t m_selectedStageAnimFrame = 0;
    int32_t m_selectedSssBlock = 0;
    int32_t m_lastInspectedMaterial = -1;

    std::vector<EditorAssetCatalogEntry> m_modelCatalog;
    int32_t m_selectedModelCatalog = -1;
    std::string m_previewModelPath;
    EditorPreviewModel m_previewModel;
    bool m_previewModelLoaded = false;
    int32_t m_previewModelSkin = 0;
    int32_t m_previewModelFrame = 0;
    int32_t m_previewModelSection = 0;
    int32_t m_previewMaterialIndex = -1;
    float m_previewYaw = -0.35f;
    float m_previewPitch = 0.12f;
    float m_previewZoom = 1.0f;
    float m_previewPan[2] = {};
    bool m_previewModelDragging = false;
    bool m_previewPanDragging = false;
    bool m_previewLight = true;
    bool m_previewAutoRotate = false;
    bool m_previewIsolateModel = false;
    bool m_showDynamicLevelEntities = true;
    uint32_t m_levelEntityCategoryMask =
        (1u << uint32_t(EditorEntityCategory::LightFixture)) |
        (1u << uint32_t(EditorEntityCategory::Environment)) |
        (1u << uint32_t(EditorEntityCategory::MoveableProp));
    int32_t m_selectedLevelEntity = -1;
    int32_t m_selectedLevelEntityPart = 0;
    bool m_modelsTabLevelEntitiesOnly = false;
    int32_t m_modelsEntityCategoryFilter = -1;
    bool m_previewFullAssembly = true;
    bool m_previewAnimate = true;
    int32_t m_previewSubFrame = 0;
    float m_previewAnimTime = 0.0f;
    std::vector<EditorEmissiveLight> m_previewLevelEntityDtalLights;
    EditorMaterialBakes m_previewMaterialBakes;

    // The texture browser: the request the Browse button leaves for the window, which opens on
    // the next frame. The material is named rather than indexed because the list stays clickable
    // while the browser is open, so the target is the one the button was pressed on.
    bool m_textureBrowserRequested = false;
    bool m_textureBrowserFocus = false;
    bool m_textureBrowserCatalogBuilt = false;
    TextureBrowserTarget m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
    std::string m_textureBrowserMaterial;
    int32_t m_textureBrowserSelection = -1;
    int32_t m_textureBrowserFolder = -1;
    char m_textureBrowserSearch[64] = {};
    std::vector<TextureBrowserItem> m_textureBrowserCatalog;
    std::vector<TextureBrowserFolder> m_textureBrowserFolders;
    std::unique_ptr<EditorAiDialogState, EditorAiDialogDeleter> m_aiDialog;
    std::vector<std::string> m_recentAiAppliedMaterials;
    std::vector<std::string> m_sessionAiStyleRefs;
    std::string m_sessionAiRefFilter;
    bool m_aiProviderConfigLoaded = false;
    char m_sysGeminiApiKeyBuf[256] = {};
    bool m_sysShowGeminiApiKey = false;
    std::string m_sysGeminiApiKeySaved;
    std::string m_sysAiProviderNotice;
    std::string m_sysAiProviderError;
    // Set by an edit, cleared once the scene has been re-uploaded with the new values. The
    // rebuild waits for the pointer to leave the control so a drag does not rebuild per frame.
    bool m_materialsChanged = false;
    bool m_decorationsChanged = false;

    // The session. --materials names the target, or the scene's own folder is used; the target is
    // qray.materials.yaml and its previous generation is qray.backup_materials.yaml, the two names
    // the game editor saves under. --lights names qray.lights.yaml the same way, whose level
    // section is qray.backup_lights.yaml's previous generation. --models names qray.models.yaml.
    std::string m_materialsOverride;
    std::string m_lightsOverride;
    std::string m_physicsModelOverride;
    int32_t m_physicsCutOverride = -1;
    std::string m_modelsOverride;
    std::string m_effectsOverride;
    EditorSessionPaths m_sessionPaths;
    EditorMaterialsDocument m_materialsDocument;
    EditorMaterialsDocument m_baseMaterialsDocument;
    std::string m_baseMaterialsPath;
    EditorLevelDocument m_levelDocument;
    EditorDecorationsDocument m_modelsDocument;
    // The level section as the file holds it after the last read or save. A frame whose live fog
    // and custom lights render a different section has unsaved level work.
    std::string m_levelFingerprint;
    std::string m_modelsFingerprint;
    // Latched by the first frame that renders a different section, so the comparison runs until
    // the level is edited and not once per frame after that.
    bool m_levelTouched = false;
    bool m_modelsTouched = false;
    // The materials the panel authored since the last Apply, which are the blocks a save
    // rewrites. Everything else in the file is left exactly as it was.
    std::vector<std::string> m_touchedMaterials;
    bool m_sessionDirty = false;
    // An exit request that found unsaved changes: 1 shows the prompt, 0 means no prompt. Escape
    // and "No" both return to editing, as QRE_RequestExit's prompt does.
    int32_t m_sessionPrompt = 0;
    // The reset question the game's tab bar opens when the open tab is clicked again: 1 shows the
    // prompt, 0 means no prompt, and Escape returns to editing like the game's own dialog.
    int32_t m_resetPrompt = 0;
    // Generate-from-map prompt: 1 shows it, 0 means none. Extracts predefined lights from
    // the map into `m_scene.lights` and writes them to qray.lights.yaml.
    int32_t m_regenPrompt = 0;
    std::string m_lightModelsText;
    bool m_lightModelsInitialized = false;
    // The panel tab that was open last frame: a click that lands on it again is the reset
    // gesture rather than a switch to another tab.
    std::string m_activePanelTab;

    // The toast of the game editor: one line in the corner, gone a few seconds later.
    std::string m_notifyText;
    std::chrono::steady_clock::time_point m_notifyTime;
    bool m_notifyActive = false;

    float m_frameTimeMs = 0.0f;
    EditorFpsCounter m_fpsCounter;
    double m_frameTimeSeconds = 0.0;
    uint32_t m_clientWidth = 0;
    uint32_t m_clientHeight = 0;
    bool m_previewHeatHaze = false;
    bool m_testShockwaveActive = false;
    float m_testShockwaveElapsed = 0.0f;
    float m_testShockwaveOriginMeters[3] = {};
    bool m_testWaterDropsActive = false;
    float m_testWaterDropsElapsed = 0.0f;

    // Selection and live hover state, mirroring the game editor's whole-face and light picks.
    int32_t m_selectedSurface = -1;
    int32_t m_selectedFace = -1;
    int32_t m_selectedLight = -1;
    std::vector<int32_t> m_selectedLights;
    bool m_mapLightGroupEdit = false;
    int32_t m_hoverSurface = -1;
    int32_t m_hoverFace = -1;
    int32_t m_hoverLight = -1;
    int32_t m_hoverCustomLight = -1;
    int32_t m_selectedCustomLight = -1;
    std::vector<int32_t> m_selectedCustomLights;
    EditorLightClipboard m_lightClipboard;
    bool m_marqueePending = false;
    bool m_marqueeDragging = false;
    bool m_marqueeAdditive = false;
    bool m_pendingAdditivePick = false;
    float m_marqueeStart[2] = {};
    float m_marqueeEnd[2] = {};
    float m_pickPoint[3] = {};
    bool m_hasPickPoint = false;
    uint32_t m_pickCluster = 0;

    // Hash of the light field rectangles the panel last logged, so the log carries one line per
    // layout change - including the fields the spot checkbox adds or removes - instead of one per
    // frame. Zero means nothing has been logged yet.
    uint64_t m_loggedLightLayout = 0;
    uint64_t m_loggedLightListLayout = 0;
    // Rectangles the settings panel has already logged, keyed by control name, so a scripted
    // session can click a control without a pixel guess and the log stays one line per change.
    std::unordered_map<std::string, uint64_t> m_loggedRects;
    uint64_t m_loggedTabLayout = 0;
    uint64_t m_loggedSessionLayout = 0;
    bool m_loggedPromptLayout = false;
    // Hash of the reset dialog's rectangles, so a re-opened dialog logs again when its fitted
    // height changes with a longer path.
    uint64_t m_loggedResetLayout = 0;
    uint64_t m_loggedRegenLayout = 0;
    uint64_t m_loggedStyleLayout = 0;
    uint64_t m_loggedGizmoLayout = 0;

    // The axis gizmo drag. The light's position at the press, the axis it moves along, the mouse
    // position and the axis' screen direction are all frozen there: an axis whose screen
    // direction is re-measured per frame turns a straight drag into a curve as the light moves.
    GizmoPart m_hoverGizmoPart = GizmoPart::None;
    int32_t m_hoverGizmoAxis = -1;
    bool m_gizmoDragging = false;
    bool m_gizmoDragDir = false;
    int32_t m_gizmoAxis = 0;
    float m_gizmoOrigin[3] = {};
    float m_gizmoAxisVector[3] = {};
    float m_gizmoDirStart[3] = {};
    EditorSunState m_placingSunBackup;
    float m_gizmoStart[2] = {};
    float m_gizmoDirection[2] = {};
    float m_gizmoPixelsPerUnit = 0.0f;

    // The light grab. The cursor position is frozen at the press so a click that only selects
    // does not also fly the light to the pick point, and the origin is kept so Escape can put the
    // light back the way QRE_CancelLightDrag does.
    bool m_grabDragging = false;
    bool m_grabMoved = false;
    bool m_grabCustom = false;
    int32_t m_grabIndex = -1;
    float m_grabOrigin[3] = {};
    float m_grabStart[2] = {};
    float m_grabLoggedPosition[3] = {};
    ParticleGizmoState m_particleGizmo;
    std::vector<QrMaterial> m_deferredDestroyMaterials;

    struct PhysicsPreviewPose
    {
        const float *worldCenter = nullptr;
        const float (*rotation)[3] = nullptr;
        uint32_t cluster = 0;
        float scale = 1.0f;
    };
    struct PhysicsCutParentTransform
    {
        float pivot[3] = {};
        float angles[3] = {};
        float offset[3] = {};
        bool hasSim = false;
    };
    struct PhysicsSimPiece
    {
        float offset[3] = {};
        float velocity[3] = {};
        float angles[3] = {};
        float angVel[3] = {};
        float localMinZOffset = -4.0f;
        bool sleeping = false;
    };
    void AdvancePhysicsSimPieces(float dt);
    float ComputeSimPieceMinRelZ(const EditorSlicedPiece &pc, const PhysicsSimPiece &sp) const;
    void ResolveSimPieceFloorBounce(const EditorSlicedPiece &pc, float floorZ,
                                    PhysicsSimPiece &sp);
    void EnsurePhysicsPreviewTextures();
    QrMaterial ResolvePhysicsClayMaterial(int32_t texIndex) const;
    void TransformPhysicsPieceVerts(const EditorSlicedPiece &pc, const PhysicsSimPiece *sp,
                                    uint32_t cluster, std::vector<QrVertex> &verts) const;
    void UploadPhysicsPieceSubMeshes(size_t pieceIdx, size_t skinIdx,
                                     const PhysicsPreviewPose &pose,
                                     std::vector<QrVertex> &meterVertices);
    void UploadPhysicsPieceCap(size_t pieceIdx, const PhysicsPreviewPose &pose,
                               std::vector<QrVertex> &meterVertices);
    PhysicsCutParentTransform ResolvePhysicsCutParentTransform(size_t cutIdx) const;
    static void ApplyCutParentPoint(const PhysicsCutParentTransform &xf, const float localPos[3],
                                    float outLocal[3]);
    void DrawPhysicsSelectedCutQuad(ImDrawList *drawList, const EditorCameraBasis &cam,
                                    const PhysicsCutParentTransform &parentXf,
                                    const PhysicsPreviewPose &pose) const;
    void DrawPhysicsSelectedCutSeams(ImDrawList *drawList, const EditorCameraBasis &cam,
                                     const PhysicsCutParentTransform &parentXf,
                                     const PhysicsPreviewPose &pose) const;
    struct PhysicsEditorState
    {
        EditorDismemberDocument baseDoc;
        EditorDismemberDocument activeDoc;
        std::string basePath;
        std::vector<EditorDismemberPreset> baseModPresets;
        std::vector<EditorDismemberPreset> activePresets;
        std::vector<EditorDismemberPreset> baselinePresets;
        EditorDismemberPreset workingPreset;
        EditorDismemberPreset presetClipboard;
        bool hasPresetClipboard = false;
        EditorCutPlaneDef cutClipboard;
        bool hasCutClipboard = false;
        int32_t selectedCut = -1;
        bool gizmoLocalSpace = true;
        char modelSearch[64] = {};
        bool filterCharactersOnly = true;
        bool filterUnconfiguredOnly = false;
        float explodeAmount = 14.0f;
        EditorDismemberPreviewZone previewZone = EditorDismemberPreviewZone::AllCuts;
        bool playAnim = false;
        float animAccumulator = 0.0f;
        bool greyLighting = false;
        bool highlightSelected = true;
        bool clickToCutMode = false;
        bool evalDirty = true;
        std::string evalKey;
        EditorDismemberEvalResult cachedEval;
        EditorTransformGizmo gizmo;
        float dragStartScale = 1.0f;
        float dragStartRotation[3][3] = {};
        float dragStartPos[3] = {};
        float dragStartNormal[3] = {};
        float dragStartRotDeg[3] = {};
        float dragPrevRotDeg[3] = {};
        bool dragStartHasRot = false;
        float dragStartBasisLocal[3][3] = {};
        bool orbitPressWasClick = false;
        float orbitPressCursor[2] = {};
        int32_t meatCapTextureIndex = -1;
        int32_t greyClayTextureIndex = -1;
        bool simActive = false;
        float simElapsed = 0.0f;
        float simFloorZ = -24.0f;
        std::vector<PhysicsSimPiece> simPieces;
        bool showCollisionBoxes = false;
        bool joltInitialized = false;
        EditorPreviewModelColliderCache previewModelColliderCache;
        std::string previewModelColliderKey;
        struct CollisionStats
        {
            uint32_t previewPieceCount = 0;
            uint32_t joltCount = 0;
            uint32_t hostPropCount = 0;
            uint32_t scenePropCount = 0;
        } lastCollisionStats;
        uint64_t loggedPhysicsLayout = 0;
    };
    PhysicsEditorState m_physics;
    int32_t m_selectedDecoration = -1;
    int32_t m_hoverDecoration = -1;
    bool m_decorPlacing = false;
    bool m_decorPlaceAlignToNormal = false;
    float m_decorPlaceNormalOffset = 0.0f;
    int32_t m_decorCatalogSelected = -1;
    char m_decorCatalogSearch[64] = {};
    EditorModelDecoration m_decorClipboard;
    bool m_hasDecorClipboard = false;

    bool m_decorBrowseOpen = false;
    std::string m_decorBrowseDir;
    char m_decorBrowsePathInput[512] = {};
    std::string m_decorBrowseSelectedFile;

    EditorGizmoPart m_hoverDecorGizmoPart = EditorGizmoPart::None;
    int32_t m_hoverDecorGizmoAxis = -1;
    bool m_decorGizmoDragging = false;
    bool m_decorGizmoRotating = false;
    int32_t m_decorGizmoAxis = 0;
    float m_decorGizmoStart[2] = {};
    float m_decorGizmoDir[2] = {};
    float m_decorGizmoPixelsPerUnit = 0.0f;
    float m_decorGizmoAxisVector[3] = {};
    float m_decorGizmoOriginStart[3] = {};
    float m_decorGizmoAnglesStart[3] = {};
    int32_t m_decorGizmoAttachedLightIndex = -1;
    float m_decorGizmoLightStartPos[3] = {};
    float m_decorGizmoLightStartDir[3] = {};

    bool m_decorGrabDragging = false;
    bool m_decorGrabMoved = false;
    int32_t m_decorGrabIndex = -1;
    float m_decorGrabStart[2] = {};
    float m_decorGrabOriginStart[3] = {};
    int32_t m_decorGrabAttachedLightIndex = -1;
    float m_decorGrabLightStartPos[3] = {};

    struct EntityFxEditorState
    {
        qray::fx::EntityEffectsDocument baseDoc;
        qray::fx::EntityEffectsDocument activeDoc;
        std::string baseEffectsPath;
        std::vector<qray::fx::EffectBinding> bindings;
        std::vector<qray::fx::EffectBinding> baselineBindings;
        bool hasLoadedSession = false;

        std::vector<qray::fx::EffectRecipe> builtInRecipes;
        qray::fx::EffectRecipeDocument userRecipesDoc;
        std::vector<qray::fx::EffectRecipe> recipes;
        int32_t selectedRecipe = -1;
        qray::fx::EffectRecipe workingRecipe;
        std::string recipeOriginalName;
        bool recipeEditing = false;
        bool recipeModified = false;
        bool hasRecipeClipboard = false;
        qray::fx::EffectRecipe recipeClipboard;
        std::string recipeMessage;

        std::vector<EntityFxCatalogItem> catalog;
        EntityFxCatalogItem selectedCatalogItem;
        bool hasSelectedCatalogItem = false;
        char searchBuf[64] = {};
        int32_t categoryFilter = 0;
        bool catalogDirty = true;

        int32_t selectedBinding = -1;
        int32_t selectedSlot = -1;
        int32_t textureBrowserSlotIndex = -1;
        qray::fx::EffectBinding bindingClipboard;
        bool hasBindingClipboard = false;
        qray::fx::EffectSlot slotClipboard;
        bool hasSlotClipboard = false;

        bool liveSyncPlayLevel = false;
        bool autoSaveLive = true;
        bool pendingAutoSave = false;
        double pendingAutoSaveTime = 0.0;
        std::string statusNotice;
        double statusNoticeTime = 0.0;

        int32_t motionMode = 0; // 0 Stationary, 1 WindTunnel, 2 OrbitFlight, 3 Oscillate
        float flightSpeed = 6.0f;
        bool applyHideInPreview = true;
        bool showNativePreview = true;
        EditorNativeEffectFrame nativePreview;
        float nativeReferenceRadiusUnits = 16.0f;
        uint64_t nativeSelectionGeneration = 1;
        uint32_t nativeEventTriggerCount = 0;
        double nativeLastEventSimTime = -1.0;
        bool nativeResetRequested = true;
        bool nativeAutoTriggeredForSelection = false;
        bool previewLight = true;
        bool previewAutoRotate = false;
        bool previewPlayAnim = true;
        float animAccumulator = 0.0f;
        float autoPulseInterval = 0.0f;
        double autoPulseTimer = 0.0;
        double previewSimTime = 0.0;
        float previewOrbitPhase = 0.0f;
        qray::fx::EntityEffectsRuntime previewRuntime;
        qray::fx::EntityEffectsDocument syncedPreviewDoc;
        std::string previewFailedModel;
        bool previewDocDirty = true;
        bool mapDocDirty = true;
        bool wasPreviewActive = false;
        bool previewCallbacksBound = false;
        float previewPrevOrigin[3] = {};
        bool previewHasPrevOrigin = false;
        float previewSimulatedTravelMeters = -1.0f;
        float previewOrigin[3] = {};
        float previewVelocity[3] = {};
        float previewForward[3] = { 1.0f, 0.0f, 0.0f };
        float previewLeft[3] = { 0.0f, 1.0f, 0.0f };
        float previewUp[3] = { 0.0f, 0.0f, 1.0f };
        float previewWorldCenter[3] = {};
        float previewEntityOriginUnits[3] = {};
        float previewMotionOffsetUnits[3] = {};
        float previewScale = 1.0f;
        float previewVisualScale = 1.0f;
        float previewRotation[3][3] = {};
        uint32_t previewCluster = 0;

        EditorTransformGizmo gizmo;
        float gizmoStartOffset[3] = {};
        float gizmoStartDirection[3] = { 1.0f, 0.0f, 0.0f };
        float gizmoStartScale = 1.0f;
        qray::fx::EffectOffsetSpace gizmoStartOffsetSpace = qray::fx::EffectOffsetSpace::Local;
        qray::fx::EffectDirectionMode gizmoStartDirMode = qray::fx::EffectDirectionMode::Local;
        float gizmoStartRot[3][3] = {
            { 1.0f, 0.0f, 0.0f },
            { 0.0f, 1.0f, 0.0f },
            { 0.0f, 0.0f, 1.0f },
        };
        bool orbitPressWasClick = false;
        float orbitPressCursor[2] = {};
        uint64_t loggedLayout = 0;
    };
    EntityFxEditorState m_entityFx;

    int32_t m_overlaysTab = 0;
    int32_t m_overlayCategoryFilter = -1;
    char m_overlaySearch[64] = {};
    bool m_overlayShowHidden = true;
    bool m_overlayModifiedOnly = false;
    bool m_overlayShowBounds = true;
    int32_t m_selectedOverlay = -1;
    std::vector<int32_t> m_selectedOverlays;
    int32_t m_hoverOverlay = -1;
    int32_t m_selectedAuthoredDecal = -1;
    std::vector<int32_t> m_selectedAuthoredDecals;
    int32_t m_hoverAuthoredDecal = -1;

    bool m_overlayPlacing = false;
    std::string m_overlayPlaceTexture;
    EditorOverlayCategory m_overlayPlaceCategory = EditorOverlayCategory::Decal;
    EditorOverlayBlendMode m_overlayPlaceBlend = EditorOverlayBlendMode::Alpha;
    float m_overlayPlaceWidth = 48.0f;
    float m_overlayPlaceHeight = 48.0f;
    float m_overlayPlaceNormalOffset = 0.35f;
    bool m_overlayPlaceClip = true;
    bool m_overlayPlacePromote = false;

    EditorAuthoredDecal m_authoredDecalClipboard;
    bool m_hasAuthoredDecalClipboard = false;

    EditorGizmoPart m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    int32_t m_hoverOverlayGizmoAxis = -1;
    bool m_overlayGizmoDragging = false;
    int32_t m_overlayGizmoAxis = 0;
    float m_overlayGizmoStart[2] = {};
    float m_overlayGizmoDir[2] = {};
    float m_overlayGizmoPixelsPerUnit = 0.0f;
    float m_overlayGizmoOriginStart[3] = {};

    bool m_overlayGrabDragging = false;
    bool m_overlayGrabMoved = false;
    float m_overlayGrabStart[2] = {};
    float m_overlayGrabOriginStart[3] = {};
    float m_overlayGrabNormalStart[3] = { 0.0f, 0.0f, 1.0f };
    float m_overlayGrabTangentStart[3] = { 1.0f, 0.0f, 0.0f };

    bool m_overlaysChanged = false;
    bool m_overlaysNeedStaticReupload = false;
    EditorOverlayLevelState m_baselineOverlayState;

    EditorSurfaceTargetGranularity m_surfacePickGranularity =
        EditorSurfaceTargetGranularity::Island;
    bool m_surfaceShowDisabled = false;
    std::vector<int32_t> m_selectedSurfaceIslands;
    std::vector<std::pair<int32_t, int32_t>> m_selectedSurfaceFaces;
    bool m_surfacesChanged = false;
    EditorSurfaceLevelState m_baselineSurfaceState;

    std::unordered_set<std::string> m_levelMaterialNames;
    std::vector<EditorExtraMaterialEntry> m_extraMaterialCatalog;
    std::vector<std::string> m_extraMaterialCategories;
    std::unordered_map<std::string, std::string> m_extraMaterialPreviewByName;
    int32_t m_matSourceMode = 0;
    int32_t m_matExtraCategoryFilter = 0;
    int32_t m_selectedExtraMaterial = -1;
    int32_t m_matStatusFilter = 0;
    bool m_matEmissiveOnly = false;
    bool m_matModifiedOnly = false;
    int32_t m_matColorFilter = 0;
    int32_t m_surfaceStatusFilter = 0;
    int32_t m_surfaceGroupFilter = 0;
    char m_surfaceSearch[64] = {};
    char m_newSurfaceGroupName[64] = {};
    int32_t m_selectedSurfaceGroup = -1;
    EditorLightColorMode m_surfaceGroupLightColorMode = EditorLightColorMode::Rgb;

    int32_t m_lightStatusFilter = 0;
    int32_t m_lightColorFilter = 0;
    int32_t m_lightKindFilter = 0;
    char m_lightSearch[64] = {};

    int32_t m_overlayStatusFilter = 0;
    int32_t m_overlayGroupFilter = 0;
    int32_t m_overlayColorFilter = 0;
    char m_newOverlayGroupName[64] = {};
    int32_t m_selectedOverlayGroup = -1;

    int32_t m_effectsStatusFilter = 0;
    int32_t m_decorStatusFilter = 0;

    EditorUndoHistory m_undoHistory;
    int32_t m_pendingUndoDelta = 0;
    bool m_undoResetPending = false;
};
