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

#include "EditorAiGeminiClient.h"
#include "EditorAiModelDownload.h"
#include "EditorAiTexture.h"
#include "EditorAiWorkerClient.h"
#include "EditorApp.h"
#include "EditorGui.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

namespace
{

enum AiTabIndex
{
    kTabUpscale = 0,
    kTabDelight = 1,
    kTabPbrFusion = 2,
    kTabEmissive = 3,
    kTabCount = 4,
};

enum PbrFusionTarget
{
    kPbrTargetHeight = 0,
    kPbrTargetNormals = 1,
    kPbrTargetGloss = 2,
};

struct CachedBilateralField
{
    std::vector<float> values;
    float smooth = -1.0f;
    bool seamless = true;
    bool valid = false;
};

struct AiTabData
{
    bool hasGeneratedOnce = false;
    bool hasResult = false;
    uint32_t rawTexW = 0;
    uint32_t rawTexH = 0;
    uint32_t resultWidth = 0;
    uint32_t resultHeight = 0;
    std::vector<float> rawHeight;
    CachedBilateralField heightSmoothCache;
    CachedBilateralField normalSmoothCache;
    std::vector<uint8_t> rawColorRgba;
    std::vector<uint8_t> cloudGlossRgba;
    uint32_t cloudGlossW = 0;
    uint32_t cloudGlossH = 0;
    std::vector<uint8_t> finalHeightRgba;
    std::vector<uint8_t> finalNormalRgba;
    std::vector<uint8_t> finalGlossRgba;
    std::vector<uint8_t> finalRgba;
    std::vector<uint8_t> displayPreviewRgba;
    QrMaterial resultPreviewMat = QR_NO_MATERIAL;

    int32_t viewMode = 0;
    std::string providerBadge;
    std::string appliedRelPath;

    EditorAiPbrHeightParams pbrHeight;
    EditorAiPbrNormalParams pbrNormal;
    EditorAiPbrGlossParams pbrGloss;
    EditorAiDelightParams delightParams;
    EditorAiUpscaleParams upscaleParams;
    EditorAiToneParams emissiveTone;
    bool pbrSeamless = true;
    bool useUpscaledDiffuse = true;
    bool useDelitDiffuse = true;
    int pbrTarget = kPbrTargetHeight;
};

} // namespace

struct EditorAiDialogState
{
    bool open = false;
    bool emissiveOnly = false;
    int32_t materialIndex = -1;
    std::string materialName;
    std::string diffuseName;

    uint32_t width = 0;
    uint32_t height = 0;
    std::vector<uint8_t> diffuseRgba;
    QrMaterial leftPreviewMat = QR_NO_MATERIAL;
    uint32_t leftPreviewWidth = 0;
    uint32_t leftPreviewHeight = 0;
    bool leftPreviewUsesUpscaled = false;
    bool leftPreviewUsesPreprocessed = false;
    bool leftPreviewUsesDelit = false;

    EditorAiLocalConfig localConfig;
    std::string configStatus;
    char promptBuf[2048] = {};
    int32_t selectedPreset = 0;
    EditorAiTextureStyle textureStyle = EditorAiTextureStyle::Realism;
    bool openResetConfirmModal = false;
    bool resetScrollOnOpen = true;

    int activeTab = kTabPbrFusion;
    int pendingSelectTab = -1;
    std::array<AiTabData, kTabCount> tabs;

    int workerTargetTab = kTabPbrFusion;
    bool generating = false;
    std::atomic<bool> cancelRequested{ false };
    std::atomic<bool> workerDone{ false };
    std::thread workerThread;
    std::chrono::steady_clock::time_point generateStart;
    std::string errorMessage;

    bool downloading = false;
    std::atomic<bool> downloadCancelRequested{ false };
    std::atomic<bool> downloadDone{ false };
    std::thread downloadThread;
    std::chrono::steady_clock::time_point downloadStart;
    EditorAiDownloadProgress downloadProgress;
    EditorAiBackend downloadBackend = EditorAiBackend::PbrFusion4;

    std::mutex workerMutex;
    EditorAiInferenceResult workerOutput;
    mutable std::mutex progressMutex;
    int32_t progressPercent = 0;
    std::string progressStage;
    std::mutex downloadMutex;
    EditorAiDownloadResult downloadOutput;
    std::vector<QrMaterial> *deferredDestroyMaterials = nullptr;
};

namespace
{

const char *SlotLabelForAi(EditorApp::EditorTextureSlot slot)
{
    switch (slot)
    {
    case EditorApp::EditorTextureSlot::Base:
        return "texture_base";
    case EditorApp::EditorTextureSlot::Normals:
        return "texture_normals";
    case EditorApp::EditorTextureSlot::Height:
        return "texture_height";
    case EditorApp::EditorTextureSlot::Gloss:
        return "texture_gloss";
    case EditorApp::EditorTextureSlot::Emissive:
        return "texture_emissive";
    default:
        return "texture";
    }
}

EditorApp::EditorTextureSlot TargetSlotForTab(const EditorAiDialogState &state, int tabIdx)
{
    switch (tabIdx)
    {
    case kTabUpscale:
    case kTabDelight:
        return EditorApp::EditorTextureSlot::Base;
    case kTabPbrFusion:
        if (state.tabs[size_t(tabIdx)].pbrTarget == kPbrTargetHeight)
        {
            return EditorApp::EditorTextureSlot::Height;
        }
        return state.tabs[size_t(tabIdx)].pbrTarget == kPbrTargetNormals
                   ? EditorApp::EditorTextureSlot::Normals
                   : EditorApp::EditorTextureSlot::Gloss;
    case kTabEmissive:
        return EditorApp::EditorTextureSlot::Emissive;
    default:
        return EditorApp::EditorTextureSlot::Height;
    }
}

EditorAiMapKind TargetMapKindForTab(const EditorAiDialogState &state, int tabIdx)
{
    switch (tabIdx)
    {
    case kTabUpscale:
        return EditorAiMapKind::Upscale;
    case kTabDelight:
        return EditorAiMapKind::Delight;
    case kTabPbrFusion:
        if (state.tabs[size_t(tabIdx)].pbrTarget == kPbrTargetHeight)
        {
            return EditorAiMapKind::Height;
        }
        return state.tabs[size_t(tabIdx)].pbrTarget == kPbrTargetNormals
                   ? EditorAiMapKind::Normals
                   : EditorAiMapKind::Gloss;
    case kTabEmissive:
        return EditorAiMapKind::Emissive;
    default:
        return EditorAiMapKind::Height;
    }
}

EditorAiBackend ActiveBackendForTab(const EditorAiDialogState &, int tabIdx)
{
    switch (tabIdx)
    {
    case kTabUpscale:
        return EditorAiBackend::RealPlksrPbrify;
    case kTabDelight:
        return EditorAiBackend::StableDelight;
    case kTabPbrFusion:
    default:
        return EditorAiBackend::PbrFusion4;
    }
}

bool TabSupportsCloudProvider(int tabIdx)
{
    return tabIdx == kTabUpscale || tabIdx == kTabPbrFusion;
}

EditorAiProvider EffectiveProviderForTab(const EditorAiDialogState &state, int tabIdx)
{
    return TabSupportsCloudProvider(tabIdx) ? state.localConfig.provider
                                            : EditorAiProvider::LocalGguf;
}

struct SelectedSourceInfo
{
    uint32_t width = 0;
    uint32_t height = 0;
    bool usedUpscaled = false;
    bool usedDelit = false;
    bool usedPreprocessed = false;
};

bool HasReadyTabOutput(const AiTabData &tab)
{
    return tab.hasResult && !tab.finalRgba.empty() && tab.resultWidth > 0u &&
           tab.resultHeight > 0u;
}

const std::vector<uint8_t> &SelectTabSourceDiffuse(const EditorAiDialogState &state, int tabIdx,
                                                   SelectedSourceInfo &outInfo)
{
    outInfo = { state.width, state.height, false, false, false };
    const AiTabData &upscale = state.tabs[kTabUpscale];
    const AiTabData &delight = state.tabs[kTabDelight];
    const AiTabData &tab = state.tabs[size_t(tabIdx)];

    const bool canUseDelit =
        (tabIdx == kTabPbrFusion) && tab.useDelitDiffuse && HasReadyTabOutput(delight);
    if (canUseDelit)
    {
        outInfo.width = delight.resultWidth;
        outInfo.height = delight.resultHeight;
        outInfo.usedDelit = true;
        outInfo.usedUpscaled =
            (delight.resultWidth != state.width || delight.resultHeight != state.height);
        return delight.finalRgba;
    }

    const bool allowUpscaled = (tabIdx == kTabDelight || tabIdx == kTabPbrFusion) &&
                               tab.useUpscaledDiffuse && HasReadyTabOutput(upscale);
    if (allowUpscaled)
    {
        outInfo.width = upscale.resultWidth;
        outInfo.height = upscale.resultHeight;
        outInfo.usedUpscaled = true;
        return upscale.finalRgba;
    }
    return state.diffuseRgba;
}

void DestroyDialogMaterial(QrInstance instance, std::vector<QrMaterial> *deferred, QrMaterial &mat)
{
    if (mat != QR_NO_MATERIAL)
    {
        if (deferred != nullptr)
        {
            deferred->push_back(mat);
        }
        else if (instance != nullptr)
        {
            qrDestroyMaterial(instance, mat);
        }
    }
    mat = QR_NO_MATERIAL;
}

QrMaterial CreatePreviewMaterialFromRgba(QrInstance instance, uint32_t width, uint32_t height,
                                         const std::vector<uint8_t> &rgba)
{
    if (instance == nullptr || width == 0 || height == 0 ||
        rgba.size() != size_t(width) * size_t(height) * 4u)
    {
        return QR_NO_MATERIAL;
    }
    QrMaterialCreateInfo info = {};
    info.size = { width, height };
    info.textures.pDataAlbedoAlpha = rgba.data();
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE;
    QrMaterial created = QR_NO_MATERIAL;
    if (qrCreateMaterial(instance, &info, &created) != QR_SUCCESS)
    {
        return QR_NO_MATERIAL;
    }
    return created;
}

float &ActivePbrPreSmooth(AiTabData &tab)
{
    if (tab.pbrTarget == kPbrTargetNormals)
    {
        return tab.pbrNormal.preSmooth;
    }
    if (tab.pbrTarget == kPbrTargetGloss)
    {
        return tab.pbrGloss.preSmooth;
    }
    return tab.pbrHeight.preSmooth;
}

float ActivePbrPreSmooth(const AiTabData &tab)
{
    if (tab.pbrTarget == kPbrTargetNormals)
    {
        return tab.pbrNormal.preSmooth;
    }
    if (tab.pbrTarget == kPbrTargetGloss)
    {
        return tab.pbrGloss.preSmooth;
    }
    return tab.pbrHeight.preSmooth;
}

void BuildActiveInputRgba(const EditorAiDialogState &state, int tabIdx, std::vector<uint8_t> &out,
                          SelectedSourceInfo &outInfo)
{
    const std::vector<uint8_t> &baseSrc = SelectTabSourceDiffuse(state, tabIdx, outInfo);
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    outInfo.usedPreprocessed = false;
    const float preSmooth = (tabIdx == kTabPbrFusion) ? ActivePbrPreSmooth(tab) : 0.0f;
    if (tabIdx == kTabPbrFusion && preSmooth > 1e-4f)
    {
        outInfo.usedPreprocessed = true;
        const EditorAiDiffusePrepParams prep{ 0.0f, preSmooth, tab.pbrSeamless };
        PreprocessEditorAiDiffuse(baseSrc, outInfo.width, outInfo.height, prep, out);
        return;
    }
    out = baseSrc;
}

void RefreshLeftPreviewForActiveTab(QrInstance instance, EditorAiDialogState &state)
{
    DestroyDialogMaterial(instance, state.deferredDestroyMaterials, state.leftPreviewMat);
    std::vector<uint8_t> inputRgba;
    SelectedSourceInfo info;
    BuildActiveInputRgba(state, state.activeTab, inputRgba, info);
    state.leftPreviewWidth = info.width;
    state.leftPreviewHeight = info.height;
    state.leftPreviewUsesUpscaled = info.usedUpscaled;
    state.leftPreviewUsesDelit = info.usedDelit;
    state.leftPreviewUsesPreprocessed = info.usedPreprocessed;
    state.leftPreviewMat = CreatePreviewMaterialFromRgba(instance, state.leftPreviewWidth,
                                                         state.leftPreviewHeight, inputRgba);
}

void EnsureCachedBilateralSmooth(const std::vector<float> &rawHeight, uint32_t texW,
                                 uint32_t texH, float smooth, bool seamless,
                                 CachedBilateralField &cache)
{
    if (cache.valid && cache.values.size() == rawHeight.size() && cache.smooth == smooth &&
        cache.seamless == seamless)
    {
        return;
    }
    ApplyEditorHeightBilateralSmooth(rawHeight, texW, texH, smooth, seamless, cache.values);
    cache.smooth = smooth;
    cache.seamless = seamless;
    cache.valid = true;
}

void BuildPbrFusionHeightAndNormals(uint32_t texW, uint32_t texH,
                                    const std::vector<uint8_t> &srcDiffuse, AiTabData &tab)
{
    const size_t pixels = size_t(texW) * size_t(texH);
    if (tab.rawHeight.size() != pixels)
    {
        tab.finalHeightRgba.clear();
        tab.finalNormalRgba.clear();
        return;
    }

    EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrHeight.smooth, tab.pbrSeamless,
                                tab.heightSmoothCache);
    std::vector<float> blendedHeight;
    ApplyEditorHeightIntensityBlend(tab.heightSmoothCache.values, srcDiffuse, texW, texH,
                                    tab.pbrHeight.intensityBlend, blendedHeight, tab.pbrSeamless);
    std::vector<float> adjHeight;
    BuildEditorAdjustedHeightFieldAndRgba(blendedHeight, texW, texH, tab.pbrHeight.invert,
                                          tab.pbrHeight.tone, adjHeight, tab.finalHeightRgba);

    EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrNormal.smooth, tab.pbrSeamless,
                                tab.normalSmoothCache);
    std::vector<float> normBlended;
    ApplyEditorHeightIntensityBlend(tab.normalSmoothCache.values, srcDiffuse, texW, texH,
                                    tab.pbrNormal.intensityBlend, normBlended, tab.pbrSeamless);
    std::vector<float> normAdjHeight;
    std::vector<uint8_t> normHeightRgba;
    BuildEditorAdjustedHeightFieldAndRgba(normBlended, texW, texH, tab.pbrNormal.invert,
                                          tab.pbrNormal.tone, normAdjHeight, normHeightRgba);
    EditorAiNormalParams normCfg{
        tab.pbrNormal.strength, tab.pbrNormal.microDetail, false, tab.pbrNormal.invertY,
        tab.pbrSeamless,
    };
    BuildEditorNormalMapFromHeight(normAdjHeight, texW, texH, &srcDiffuse, normCfg,
                                   tab.finalNormalRgba);
}

void BuildPbrFusionGlossRgba(uint32_t texW, uint32_t texH, const std::vector<uint8_t> &srcDiffuse,
                             AiTabData &tab)
{
    const size_t pixels = size_t(texW) * size_t(texH);
    const bool hasCloudGloss = tab.cloudGlossW == texW && tab.cloudGlossH == texH &&
                               tab.cloudGlossRgba.size() == pixels * 4u;
    std::vector<uint8_t> baseGloss;
    const std::vector<uint8_t> *glossSrc = nullptr;
    if (hasCloudGloss)
    {
        glossSrc = &tab.cloudGlossRgba;
    }
    else if (tab.rawHeight.size() == pixels)
    {
        SynthesizeEditorGlossFromDiffuseAndHeight(srcDiffuse, tab.rawHeight, texW, texH,
                                                  baseGloss);
        glossSrc = &baseGloss;
    }
    if (glossSrc == nullptr)
    {
        tab.finalGlossRgba.clear();
        return;
    }
    ApplyEditorGlossPostProcess(*glossSrc, texW, texH, tab.pbrSeamless, tab.pbrGloss,
                                tab.finalGlossRgba);
}

void RebuildPbrFusionTabResult(uint32_t texW, uint32_t texH, const std::vector<uint8_t> &srcDiffuse,
                               AiTabData &tab)
{
    BuildPbrFusionHeightAndNormals(texW, texH, srcDiffuse, tab);
    BuildPbrFusionGlossRgba(texW, texH, srcDiffuse, tab);

    if (tab.pbrTarget == kPbrTargetHeight)
    {
        tab.finalRgba = tab.finalHeightRgba;
    }
    else if (tab.pbrTarget == kPbrTargetNormals)
    {
        tab.finalRgba = tab.finalNormalRgba;
    }
    else
    {
        tab.finalRgba = tab.finalGlossRgba;
    }

    tab.displayPreviewRgba = tab.finalRgba;
}

void RebuildUpscaleTabResult(QrInstance instance, const EditorAiDialogState &state, AiTabData &tab)
{
    if (state.width == 0u || state.height == 0u)
    {
        return;
    }
    const EditorAiUpscaleInput in{
        state.diffuseRgba, state.width, state.height, tab.rawColorRgba, tab.rawTexW, tab.rawTexH,
    };
    ApplyEditorUpscaleAdjustments(in, tab.upscaleParams, tab.finalRgba, tab.resultWidth,
                                  tab.resultHeight);
    if (tab.viewMode == 1)
    {
        BuildEditorUpscaleComparePreviewRgba(state.diffuseRgba, state.width, state.height,
                                             tab.finalRgba, tab.resultWidth, tab.resultHeight,
                                             tab.displayPreviewRgba);
    }
    else if (tab.viewMode == 2)
    {
        BuildEditorUpscaleDetailPreviewRgba(state.diffuseRgba, state.width, state.height,
                                            tab.finalRgba, tab.resultWidth, tab.resultHeight,
                                            tab.displayPreviewRgba);
    }
    else
    {
        tab.displayPreviewRgba = tab.finalRgba;
    }
    DestroyDialogMaterial(instance, state.deferredDestroyMaterials, tab.resultPreviewMat);
    tab.resultPreviewMat = CreatePreviewMaterialFromRgba(instance, tab.resultWidth,
                                                         tab.resultHeight, tab.displayPreviewRgba);
}

void RebuildDelightOrEmissiveTabResult(int tabIdx, uint32_t texW, uint32_t texH,
                                       const std::vector<uint8_t> &srcRgba, AiTabData &tab)
{
    if (tabIdx == kTabDelight)
    {
        ApplyEditorDelightAdjustments(srcRgba, tab.rawColorRgba, texW, texH, tab.delightParams,
                                      tab.finalRgba);
        if (tab.viewMode == 1)
        {
            BuildEditorDelightRemovedGlarePreviewRgba(srcRgba, tab.finalRgba, texW, texH,
                                                      tab.displayPreviewRgba);
        }
        else
        {
            tab.displayPreviewRgba = tab.finalRgba;
        }
        return;
    }

    ApplyEditorEmissiveAdjustments(tab.rawColorRgba, texW, texH, tab.emissiveTone, tab.finalRgba);
    if (tab.viewMode == 1)
    {
        BuildEditorEmissiveCompositePreviewRgba(srcRgba, tab.finalRgba, texW, texH,
                                                tab.displayPreviewRgba);
    }
    else
    {
        tab.displayPreviewRgba = tab.finalRgba;
    }
}

void RebuildTabResultAndPreview(QrInstance instance, EditorAiDialogState &state, int tabIdx)
{
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    if (!tab.hasResult || tab.rawTexW == 0u || tab.rawTexH == 0u)
    {
        return;
    }
    if (tabIdx == kTabUpscale)
    {
        RebuildUpscaleTabResult(instance, state, tab);
        return;
    }

    const uint32_t texW = tab.rawTexW;
    const uint32_t texH = tab.rawTexH;
    tab.resultWidth = texW;
    tab.resultHeight = texH;

    SelectedSourceInfo srcInfo;
    const std::vector<uint8_t> &rawSrc = SelectTabSourceDiffuse(state, tabIdx, srcInfo);
    std::vector<uint8_t> resizedSrc;
    const std::vector<uint8_t> *srcPtr = &rawSrc;
    if (srcInfo.width != texW || srcInfo.height != texH)
    {
        ResizeEditorRgbaBilinear(rawSrc, srcInfo.width, srcInfo.height, texW, texH, resizedSrc);
        srcPtr = &resizedSrc;
    }

    if (tabIdx == kTabPbrFusion)
    {
        RebuildPbrFusionTabResult(texW, texH, *srcPtr, tab);
    }
    else
    {
        RebuildDelightOrEmissiveTabResult(tabIdx, texW, texH, *srcPtr, tab);
    }

    DestroyDialogMaterial(instance, state.deferredDestroyMaterials, tab.resultPreviewMat);
    tab.resultPreviewMat =
        CreatePreviewMaterialFromRgba(instance, texW, texH, tab.displayPreviewRgba);
}

bool ResolveAiOutputDiskPath(const std::filesystem::path &outRoot, const std::string &relPath,
                             std::filesystem::path &outDiskPath, std::string &outError)
{
    if (relPath.empty())
    {
        outError = "Failed resolving AI output filename.";
        return false;
    }
    outDiskPath = outRoot / relPath;
    return true;
}

void JoinAiWorkerIfRunning(EditorAiDialogState &state, bool cancelIfRunning)
{
    if (cancelIfRunning)
    {
        state.cancelRequested.store(true, std::memory_order_relaxed);
        CancelActiveEditorAiWorker();
        CancelActiveEditorAiGeminiRequest();
    }
    if (state.workerThread.joinable())
    {
        state.workerThread.join();
    }
    state.generating = false;
    state.workerDone.store(false, std::memory_order_relaxed);
    state.cancelRequested.store(false, std::memory_order_relaxed);
}

void JoinAiDownloadIfRunning(EditorAiDialogState &state, bool cancelIfRunning)
{
    if (cancelIfRunning)
    {
        state.downloadCancelRequested.store(true, std::memory_order_relaxed);
    }
    if (state.downloadThread.joinable())
    {
        state.downloadThread.join();
    }
    state.downloading = false;
    state.downloadDone.store(false, std::memory_order_relaxed);
    state.downloadCancelRequested.store(false, std::memory_order_relaxed);
}

std::string ResolveAiOutputRootDir(const std::string &gamePath, const std::string &materialsPath,
                                   const std::string &scenePath)
{
    if (!gamePath.empty())
    {
        return gamePath;
    }
    std::string matDir = EditorDirectoryOf(materialsPath);
    if (!matDir.empty())
    {
        return matDir;
    }
    std::string sceneDir = EditorDirectoryOf(scenePath);
    if (!sceneDir.empty())
    {
        return sceneDir;
    }
    return ".";
}

void AssignMaterialSlotTexture(EditorMaterialParams &params, EditorApp::EditorTextureSlot slot,
                               const std::string &relPath)
{
    switch (slot)
    {
    case EditorApp::EditorTextureSlot::Base:
        params.baseTexture = relPath;
        break;
    case EditorApp::EditorTextureSlot::Normals:
        params.normalTexture = relPath;
        break;
    case EditorApp::EditorTextureSlot::Height:
        params.heightTexture = relPath;
        break;
    case EditorApp::EditorTextureSlot::Gloss:
        params.glossTexture = relPath;
        break;
    case EditorApp::EditorTextureSlot::Emissive:
        params.emissiveTexture = relPath;
        break;
    default:
        break;
    }
    if (!relPath.empty())
    {
        EditorApp::AutoEnableMaterialSlot(params, slot);
    }
}

void SaveLocalConfigQuietly(EditorAiDialogState &state)
{
    std::string err;
    if (!SaveEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), state.localConfig, err))
    {
        state.configStatus = err;
    }
    else
    {
        state.configStatus.clear();
    }
}

void CaptureDialogParamsFromState(const EditorAiDialogState &state, EditorAiDialogSavedParams &outSaved)
{
    const std::vector<EditorAiPromptPreset> &presets = GetEditorAiPromptPresets();
    const size_t presetIdx = size_t(std::clamp(state.selectedPreset, 0, int(presets.size()) - 1));
    outSaved.prompt = state.promptBuf;
    outSaved.presetId = presets[presetIdx].id;
    outSaved.textureStyle = state.textureStyle;
    outSaved.upscale = state.tabs[kTabUpscale].upscaleParams;
    outSaved.delight = state.tabs[kTabDelight].delightParams;
    outSaved.delightUseUpscaled = state.tabs[kTabDelight].useUpscaledDiffuse;
    const AiTabData &pbr = state.tabs[kTabPbrFusion];
    outSaved.pbrSeamless = pbr.pbrSeamless;
    outSaved.pbrUseUpscaled = pbr.useUpscaledDiffuse;
    outSaved.pbrUseDelit = pbr.useDelitDiffuse;
    outSaved.pbrHeight = pbr.pbrHeight;
    outSaved.pbrNormal = pbr.pbrNormal;
    outSaved.pbrGloss = pbr.pbrGloss;
    outSaved.emissiveTone = state.tabs[kTabEmissive].emissiveTone;
}

void PersistDialogParamsQuietly(EditorAiDialogState &state)
{
    CaptureDialogParamsFromState(state, state.localConfig.dialogParams);
    SaveLocalConfigQuietly(state);
}

void ApplySavedDialogParamsToState(const EditorAiDialogSavedParams &saved, EditorAiDialogState &state)
{
    std::snprintf(state.promptBuf, sizeof(state.promptBuf), "%s", saved.prompt.c_str());
    state.selectedPreset = 0;
    const std::vector<EditorAiPromptPreset> &presets = GetEditorAiPromptPresets();
    for (size_t i = 0; i < presets.size(); i++)
    {
        if (saved.presetId == presets[i].id)
        {
            state.selectedPreset = int32_t(i);
            break;
        }
    }
    state.textureStyle = saved.textureStyle;
    state.tabs[kTabUpscale].upscaleParams = saved.upscale;
    state.tabs[kTabDelight].delightParams = saved.delight;
    state.tabs[kTabDelight].useUpscaledDiffuse = saved.delightUseUpscaled;
    AiTabData &pbr = state.tabs[kTabPbrFusion];
    pbr.pbrSeamless = saved.pbrSeamless;
    pbr.useUpscaledDiffuse = saved.pbrUseUpscaled;
    pbr.useDelitDiffuse = saved.pbrUseDelit;
    pbr.pbrHeight = saved.pbrHeight;
    pbr.pbrNormal = saved.pbrNormal;
    pbr.pbrGloss = saved.pbrGloss;
    state.tabs[kTabEmissive].emissiveTone = saved.emissiveTone;
}

int32_t UpscaleIndexForResolution(uint32_t processingRes)
{
    if (processingRes <= 576u)
    {
        return 0;
    }
    if (processingRes >= 896u)
    {
        return 2;
    }
    return 1;
}

bool CheckTabModelAndRuntimeReady(const EditorAiDialogState &state, int tabIdx,
                                    bool &outMissingModelOnly, std::string &outMissingHint)
{
    outMissingModelOnly = false;
    outMissingHint.clear();
    if (tabIdx == kTabEmissive)
    {
        return true;
    }
    if (EffectiveProviderForTab(state, tabIdx) == EditorAiProvider::GeminiApi)
    {
        if (ResolveEffectiveGeminiApiKey(state.localConfig).empty())
        {
            outMissingHint =
                "Configure Gemini API key in System -> AI Providers -> Google Gemini (or set GEMINI_API_KEY).";
            return false;
        }
        return true;
    }
    const std::string exeDir = EditorExecutableDirectory();
    if (!IsEditorAiWorkerAvailable(exeDir))
    {
        outMissingHint = "AI worker missing (expected quakeray_ai_worker next to quakerayeditor)";
        return false;
    }
    const EditorAiBackend backend = ActiveBackendForTab(state, tabIdx);
    if (ResolveEditorAiModelPath(backend, exeDir, state.localConfig.modelsDir).empty())
    {
        outMissingModelOnly = true;
        outMissingHint = std::string("Model missing: ") +
                         (DefaultEditorAiModelsDir() / EditorAiBackendModelFilename(backend)).string();
        return false;
    }
    return true;
}

void LaunchGenerationWorker(EditorAiDialogState &state)
{
    JoinAiWorkerIfRunning(state, true);
    JoinAiDownloadIfRunning(state, true);
    state.errorMessage.clear();

    const int tabIdx = state.activeTab;
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    const EditorAiProvider provider = EffectiveProviderForTab(state, tabIdx);
    const std::string effectiveKey = ResolveEffectiveGeminiApiKey(state.localConfig);
    if (provider == EditorAiProvider::GeminiApi && effectiveKey.empty())
    {
        state.errorMessage =
            "Missing Gemini API key. Configure it in System -> AI Providers -> Google Gemini (or set GEMINI_API_KEY).";
        return;
    }

    {
        std::lock_guard<std::mutex> lock(state.progressMutex);
        state.progressPercent = 0;
        state.progressStage = (provider == EditorAiProvider::GeminiApi) ? "Preparing Gemini API..."
                                                                        : "Starting AI worker...";
    }

    PersistDialogParamsQuietly(state);

    SelectedSourceInfo srcInfo;
    EditorAiInferenceRequest req;
    req.provider = provider;
    req.backend = ActiveBackendForTab(state, tabIdx);
    req.mapKind = TargetMapKindForTab(state, tabIdx);
    req.diffuseRgba = SelectTabSourceDiffuse(state, tabIdx, srcInfo);
    req.width = srcInfo.width;
    req.height = srcInfo.height;
    req.processingRes = std::max<uint32_t>(512u, state.localConfig.processingRes);
    if (tabIdx == kTabUpscale)
    {
        req.seamless = tab.upscaleParams.seamless;
    }
    else if (tabIdx == kTabDelight)
    {
        req.seamless = tab.delightParams.seamless;
    }
    else
    {
        req.seamless = tab.pbrSeamless;
    }
    req.flattenLighting = 0.0f;
    req.preSmooth = (tabIdx == kTabPbrFusion) ? ActivePbrPreSmooth(tab) : 0.0f;
    req.modelsDir = state.localConfig.modelsDir;
    req.exeDir = EditorExecutableDirectory();
    req.geminiApiKey = effectiveKey;
    req.geminiModel = state.localConfig.geminiModel;
    req.geminiImageSize = state.localConfig.geminiImageSize;
    req.userPrompt = state.promptBuf;
    req.textureStyle = state.textureStyle;
    req.preservePixelArt = (state.textureStyle == EditorAiTextureStyle::PixelArt);
    req.upscaleScale = 4;
    req.progressCb = [&state](int32_t pct, const std::string &stage) {
        std::lock_guard<std::mutex> lock(state.progressMutex);
        state.progressPercent = std::clamp(pct, 0, 100);
        state.progressStage = stage;
    };

    state.workerTargetTab = tabIdx;
    state.generating = true;
    state.cancelRequested.store(false, std::memory_order_relaxed);
    state.workerDone.store(false, std::memory_order_relaxed);
    state.generateStart = std::chrono::steady_clock::now();

    state.workerThread = std::thread([&state, req = std::move(req)]() {
        EditorAiInferenceResult res = RunEditorAiTextureInference(req, &state.cancelRequested);
        {
            std::lock_guard<std::mutex> lock(state.workerMutex);
            state.workerOutput = std::move(res);
        }
        state.workerDone.store(true, std::memory_order_release);
    });
}

void LaunchModelDownloadWorker(EditorAiDialogState &state)
{
    JoinAiWorkerIfRunning(state, true);
    JoinAiDownloadIfRunning(state, true);
    state.errorMessage.clear();

    const EditorAiBackend backend = ActiveBackendForTab(state, state.activeTab);
    const EditorAiModelDownloadSpec spec = GetEditorAiModelDownloadSpec(backend);
    const std::filesystem::path targetDir = state.localConfig.modelsDir.empty()
                                                ? DefaultEditorAiModelsDir()
                                                : std::filesystem::path(state.localConfig.modelsDir);

    state.downloadBackend = backend;
    state.downloadProgress.bytesDownloaded.store(0u, std::memory_order_relaxed);
    state.downloadProgress.bytesTotal.store(spec.expectedBytes, std::memory_order_relaxed);
    state.downloading = true;
    state.downloadCancelRequested.store(false, std::memory_order_relaxed);
    state.downloadDone.store(false, std::memory_order_relaxed);
    state.downloadStart = std::chrono::steady_clock::now();

    state.downloadThread = std::thread([&state, backend, targetDir]() {
        EditorAiDownloadResult res = DownloadEditorAiBackendModel(
            backend, targetDir, &state.downloadProgress, &state.downloadCancelRequested);
        {
            std::lock_guard<std::mutex> lock(state.downloadMutex);
            state.downloadOutput = std::move(res);
        }
        state.downloadDone.store(true, std::memory_order_release);
    });
}

void DrawMissingModelPrompt(const EditorAiDialogState &state, int tabIdx, bool &outTriggerDownload)
{
    bool missingModelOnly = false;
    std::string missingHint;
    if (state.downloading ||
        CheckTabModelAndRuntimeReady(state, tabIdx, missingModelOnly, missingHint))
    {
        return;
    }
    if (missingModelOnly)
    {
        const EditorAiBackend backend = ActiveBackendForTab(state, tabIdx);
        const EditorAiModelDownloadSpec spec = GetEditorAiModelDownloadSpec(backend);
        const double sizeMb = double(spec.expectedBytes) / (1024.0 * 1024.0);
        char btnLabel[96] = {};
        if (sizeMb >= 1024.0)
        {
            std::snprintf(btnLabel, sizeof(btnLabel), "Download Model (%.2f GB)", sizeMb / 1024.0);
        }
        else
        {
            std::snprintf(btnLabel, sizeof(btnLabel), "Download Model (%.1f MB)", sizeMb);
        }
        ImGui::BeginDisabled(state.generating);
        if (ImGui::Button(btnLabel, ImVec2(EditorGuiFitButtonWidth(btnLabel), 0.0f)))
        {
            outTriggerDownload = true;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::AlignTextToFramePadding();
    }
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.28f, 1.0f));
    ImGui::TextWrapped("%s", missingHint.c_str());
    ImGui::PopStyleColor();
}

struct AiFormGrid
{
    float startX = 0.0f;
    float availW = 0.0f;
    float colGap = 0.0f;
    float halfW = 0.0f;
    float labelW = 0.0f;
    float ctrlW = 0.0f;
    float rightColX = 0.0f;
    float fullCtrlW = 0.0f;
};

struct AiSliderField
{
    const char *label = nullptr;
    const char *id = nullptr;
    float *value = nullptr;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    const char *format = "%.2f";
    const char *tooltip = nullptr;
};

struct AiCheckboxField
{
    const char *label = nullptr;
    const char *id = nullptr;
    bool *value = nullptr;
    const char *tooltip = nullptr;
};

AiFormGrid ComputeAiFormGrid()
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float scale = EditorGuiScale();
    AiFormGrid g;
    g.startX = ImGui::GetCursorPosX();
    g.availW = EditorGuiRowAvailWidth();
    g.colGap = std::round(16.0f * scale);
    g.halfW = std::max(180.0f * scale, (g.availW - g.colGap) * 0.5f);
    const float minTextW = std::max({
        ImGui::CalcTextSize("Material Prompt").x,
        ImGui::CalcTextSize("Bias / Threshold").x,
        ImGui::CalcTextSize("Delight Strength").x,
    });
    const float desiredLabelW =
        std::max(std::round(122.0f * scale), std::ceil(minTextW) + style.ItemSpacing.x + 6.0f * scale);
    const float maxLabelW = std::max(88.0f * scale, g.halfW - 110.0f * scale);
    g.labelW = std::clamp(desiredLabelW, 88.0f * scale, maxLabelW);
    g.ctrlW = std::max(100.0f * scale, g.halfW - g.labelW);
    g.rightColX = g.startX + g.halfW + g.colGap;
    g.fullCtrlW = std::max(120.0f * scale, g.availW - g.labelW);
    return g;
}

void DrawFormFieldLabel(const AiFormGrid &g, float colX, const char *label,
                        const char *tooltip = nullptr)
{
    ImGui::SetCursorPosX(colX);
    ImGui::AlignTextToFramePadding();
    const float maxLabelW =
        std::max(24.0f * EditorGuiScale(), g.labelW - ImGui::GetStyle().ItemSpacing.x);
    const std::string shown = EditorGuiEllipsize(label, maxLabelW);
    ImGui::TextUnformatted(shown.c_str());
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        const bool truncated = (label != nullptr && shown != label);
        if (truncated && tooltip != nullptr && tooltip[0] != '\0')
        {
            ImGui::SetTooltip("%s\n%s", label, tooltip);
        }
        else if (truncated)
        {
            ImGui::SetTooltip("%s", label);
        }
        else if (tooltip != nullptr && tooltip[0] != '\0')
        {
            ImGui::SetTooltip("%s", tooltip);
        }
    }
    ImGui::SameLine(colX + g.labelW);
}

bool DrawFormCheckboxCell(const AiFormGrid &g, float colX, bool sameLine,
                          const AiCheckboxField &field)
{
    if (sameLine)
    {
        ImGui::SameLine(colX);
    }
    DrawFormFieldLabel(g, colX, field.label, field.tooltip);
    const bool changed = ImGui::Checkbox(field.id, field.value);
    if (field.tooltip != nullptr && field.tooltip[0] != '\0' &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", field.tooltip);
    }
    return changed;
}

bool DrawFormSliderCell(const AiFormGrid &g, float colX, bool sameLine, const AiSliderField &field)
{
    if (sameLine)
    {
        ImGui::SameLine(colX);
    }
    DrawFormFieldLabel(g, colX, field.label, field.tooltip);
    ImGui::SetNextItemWidth(g.ctrlW);
    ImGui::SliderFloat(field.id, field.value, field.minVal, field.maxVal, field.format);
    const bool committed = ImGui::IsItemDeactivatedAfterEdit();
    if (field.tooltip != nullptr && field.tooltip[0] != '\0' &&
        ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", field.tooltip);
    }
    return committed;
}

bool DrawFormSliderPair(const AiFormGrid &g, const AiSliderField &left, const AiSliderField &right)
{
    bool committed = DrawFormSliderCell(g, g.startX, false, left);
    committed |= DrawFormSliderCell(g, g.rightColX, true, right);
    return committed;
}

void DrawUpscaleResolutionCombo(EditorAiDialogState &state, const AiFormGrid &g)
{
    static constexpr const char *kUpscaleItems[] = {
        "512 px",
        "768 px (Default)",
        "1024 px",
    };
    static constexpr uint32_t kUpscaleValues[] = { 512u, 768u, 1024u };

    DrawFormFieldLabel(g, g.startX, "Working Res");
    ImGui::SetNextItemWidth(g.ctrlW);
    int32_t resIdx = UpscaleIndexForResolution(state.localConfig.processingRes);
    if (ImGui::Combo("##ai_upscale", &resIdx, kUpscaleItems, 3))
    {
        state.localConfig.processingRes = kUpscaleValues[std::clamp(resIdx, 0, 2)];
        SaveLocalConfigQuietly(state);
    }

    const uint32_t srcW = state.leftPreviewWidth > 0 ? state.leftPreviewWidth : state.width;
    const uint32_t srcH = state.leftPreviewHeight > 0 ? state.leftPreviewHeight : state.height;
    uint32_t fitW = 0;
    uint32_t fitH = 0;
    ComputeEditorAiUpscaleFitDimensions(srcW, srcH, state.localConfig.processingRes, fitW, fitH);
    const bool delightSeamless =
        (state.activeTab == kTabDelight) && state.tabs[kTabDelight].delightParams.seamless;
    const uint32_t halo = delightSeamless ? (std::min({ 64u, fitW, fitH }) / 32u) * 32u : 0u;
    const uint32_t ctxW = fitW + 2u * halo;
    const uint32_t ctxH = fitH + 2u * halo;
    char fitText[96] = {};
    if (halo > 0u)
    {
        std::snprintf(fitText, sizeof(fitText), "%ux%u -> %ux%u (ctx %ux%u)", srcW, srcH, fitW, fitH,
                      ctxW, ctxH);
    }
    else
    {
        std::snprintf(fitText, sizeof(fitText), "%ux%u -> %ux%u", srcW, srcH, fitW, fitH);
    }

    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(g, g.rightColX, "Canvas Fit");
    const std::string shownFit = EditorGuiEllipsize(fitText, g.ctrlW);
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", shownFit.c_str());
    if (shownFit != fitText && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", fitText);
    }
}

void DrawModelHeaderRow(EditorAiDialogState &state, int tabIdx, const AiFormGrid &g)
{
    const EditorAiBackend activeBackend = ActiveBackendForTab(state, tabIdx);
    const AiTabData &tab = state.tabs[size_t(tabIdx)];

    DrawFormFieldLabel(g, g.startX, "Model");
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(EditorAiBackendDisplayName(activeBackend));

    ImGui::SameLine();
    ImGui::AlignTextToFramePadding();
    const std::string badge =
        "GGUF (" +
        (!tab.providerBadge.empty() ? tab.providerBadge
                                    : std::string(EditorAiBackendModelFilename(activeBackend))) +
        ")";
    const float maxBadgeW = std::max(40.0f * EditorGuiScale(), (g.startX + g.availW) - ImGui::GetCursorPosX());
    const std::string shownBadge = EditorGuiEllipsize(badge.c_str(), maxBadgeW);
    ImGui::TextDisabled("%s", shownBadge.c_str());
    if (shownBadge != badge && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", badge.c_str());
    }
}

bool DrawWrappedRadioRow(const char *const *labels, int32_t count, float maxRowW, int32_t &value)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float radioChrome = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x;
    const float spacingX = style.ItemSpacing.x;
    bool changed = false;
    float lineUsed = 0.0f;

    for (int32_t i = 0; i < count; ++i)
    {
        const float itemW = ImGui::CalcTextSize(labels[i], nullptr, true).x + radioChrome;
        if (i > 0 && lineUsed + spacingX + itemW <= maxRowW)
        {
            ImGui::SameLine();
            lineUsed += spacingX + itemW;
        }
        else
        {
            lineUsed = itemW;
        }
        changed |= ImGui::RadioButton(labels[i], &value, i);
    }
    return changed;
}

bool ShouldRebuildAfterSeamlessToggle(const AiTabData &tab, int tabIdx)
{
    if (!tab.hasResult)
    {
        return false;
    }
    return (tabIdx == kTabUpscale && tab.upscaleParams.sharpen > 1e-4f) ||
           tabIdx == kTabPbrFusion ||
           (tabIdx == kTabDelight && tab.delightParams.detailPreserve > 1e-4f);
}

void DrawUpscaleScaleControls(EditorAiDialogState &state, AiTabData &tab, const AiFormGrid &g,
                              bool &needResultRebuild)
{
    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(g, g.rightColX, "Scale");
    static constexpr const char *kScaleLabels[] = { "4x (Native)", "2x" };
    int32_t scaleIdx = (tab.upscaleParams.outputScale == 2) ? 1 : 0;
    if (DrawWrappedRadioRow(kScaleLabels, 2, g.ctrlW, scaleIdx))
    {
        tab.upscaleParams.outputScale = (scaleIdx == 1) ? 2 : 4;
        needResultRebuild = tab.hasResult;
        PersistDialogParamsQuietly(state);
    }
    DrawFormFieldLabel(g, g.startX, "Output");
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%ux%u -> %ux%u", state.width, state.height,
                        state.width * uint32_t(tab.upscaleParams.outputScale),
                        state.height * uint32_t(tab.upscaleParams.outputScale));
}

bool ToggleUpstreamSourceCheckbox(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                  const char *label, bool &value)
{
    if (!ImGui::Checkbox(label, &value))
    {
        return false;
    }
    RefreshLeftPreviewForActiveTab(instance, state);
    if (tabIdx == kTabPbrFusion)
    {
        state.tabs[size_t(tabIdx)].rawColorRgba.clear();
    }
    PersistDialogParamsQuietly(state);
    return state.tabs[size_t(tabIdx)].hasResult;
}

void DrawPbrFusionInputControls(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                const AiFormGrid &g, bool inputChanged, bool &needResultRebuild)
{
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    float &preSmooth = ActivePbrPreSmooth(tab);
    ImGui::PushID(tab.pbrTarget);
    const bool smoothCommitted = DrawFormSliderCell(
        g, g.rightColX, true,
        { "Pre-smooth", "##pbr_presmooth", &preSmooth, 0.0f, 1.0f, "%.2f",
          "Optional pre-blur applied to the input diffuse (updates when slider is released)." });
    ImGui::PopID();
    if (smoothCommitted || (inputChanged && preSmooth > 1e-4f))
    {
        RefreshLeftPreviewForActiveTab(instance, state);
    }
    if (smoothCommitted)
    {
        PersistDialogParamsQuietly(state);
    }

    const bool hasUpscaled = HasReadyTabOutput(state.tabs[kTabUpscale]);
    const bool hasDelit = HasReadyTabOutput(state.tabs[kTabDelight]);
    if (hasDelit || hasUpscaled)
    {
        DrawFormFieldLabel(g, g.startX, "Source");
        bool firstSource = true;
        if (hasDelit)
        {
            needResultRebuild |= ToggleUpstreamSourceCheckbox(instance, state, tabIdx,
                                                              "Use De-lit diffuse", tab.useDelitDiffuse);
            firstSource = false;
        }
        if (hasUpscaled && (!hasDelit || !tab.useDelitDiffuse))
        {
            if (!firstSource)
            {
                ImGui::SameLine();
            }
            needResultRebuild |= ToggleUpstreamSourceCheckbox(
                instance, state, tabIdx, "Use Upscaled diffuse", tab.useUpscaledDiffuse);
        }
    }

    DrawFormFieldLabel(g, g.startX, "Apply to");
    static constexpr const char *kPbrTargetLabels[] = {
        "Height",
        "Normals",
        "Gloss",
    };
    int32_t targetMode = tab.pbrTarget;
    if (DrawWrappedRadioRow(kPbrTargetLabels, 3, g.fullCtrlW, targetMode))
    {
        tab.pbrTarget = targetMode;
        tab.viewMode = targetMode;
        RefreshLeftPreviewForActiveTab(instance, state);
        needResultRebuild = tab.hasResult;
    }
}

void DrawUseDelitAndPreSmoothControls(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                      const AiFormGrid &g)
{
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    bool *seamlessPtr = &tab.pbrSeamless;
    if (tabIdx == kTabUpscale)
    {
        seamlessPtr = &tab.upscaleParams.seamless;
    }
    else if (tabIdx == kTabDelight)
    {
        seamlessPtr = &tab.delightParams.seamless;
    }

    const bool inputChanged = DrawFormCheckboxCell(
        g, g.startX, false,
        { "Seamless", "##ai_seamless", seamlessPtr,
          "Wrap borders for tiling wall/floor textures; disable for character/weapon UV atlases." });
    if (inputChanged)
    {
        PersistDialogParamsQuietly(state);
    }

    bool needResultRebuild = inputChanged && ShouldRebuildAfterSeamlessToggle(tab, tabIdx);
    const bool hasUpscaled = HasReadyTabOutput(state.tabs[kTabUpscale]);

    if (tabIdx == kTabUpscale)
    {
        DrawUpscaleScaleControls(state, tab, g, needResultRebuild);
    }
    else if (tabIdx == kTabDelight && hasUpscaled)
    {
        if (DrawFormCheckboxCell(g, g.rightColX, true,
                                 { "Use Upscaled", "##use_upscaled_delight",
                                   &tab.useUpscaledDiffuse, "Feed upscaled output into De-lighting." }))
        {
            RefreshLeftPreviewForActiveTab(instance, state);
            PersistDialogParamsQuietly(state);
            needResultRebuild = tab.hasResult;
        }
    }
    else if (tabIdx == kTabPbrFusion)
    {
        DrawPbrFusionInputControls(instance, state, tabIdx, g, inputChanged, needResultRebuild);
    }

    if (needResultRebuild && tab.hasResult)
    {
        RebuildTabResultAndPreview(instance, state, tabIdx);
    }
}

void DrawProviderToggleRow(EditorAiDialogState &state, const AiFormGrid &g)
{
    static constexpr const char *kProviderLabels[] = {
        "Local (GGUF)",
        "Cloud (Gemini API)",
    };
    DrawFormFieldLabel(g, g.startX, "Provider");
    int32_t provIdx = (state.localConfig.provider == EditorAiProvider::GeminiApi) ? 1 : 0;
    if (DrawWrappedRadioRow(kProviderLabels, 2, g.fullCtrlW, provIdx))
    {
        state.localConfig.provider =
            (provIdx == 1) ? EditorAiProvider::GeminiApi : EditorAiProvider::LocalGguf;
        state.errorMessage.clear();
        SaveLocalConfigQuietly(state);
    }
}

void DrawGeminiModelAndSizeRow(EditorAiDialogState &state, const AiFormGrid &g)
{
    const std::vector<std::string> &models = GetEditorAiGeminiModelPresets();
    std::vector<const char *> modelItems;
    modelItems.reserve(models.size());
    int32_t modelIdx = 0;
    for (size_t i = 0; i < models.size(); i++)
    {
        modelItems.push_back(models[i].c_str());
        if (models[i] == state.localConfig.geminiModel)
        {
            modelIdx = int32_t(i);
        }
    }

    DrawFormFieldLabel(g, g.startX, "Model");
    ImGui::SetNextItemWidth(g.ctrlW);
    if (ImGui::Combo("##gemini_model", &modelIdx, modelItems.data(), int(modelItems.size())))
    {
        state.localConfig.geminiModel =
            models[size_t(std::clamp(modelIdx, 0, int(models.size()) - 1))];
        SaveLocalConfigQuietly(state);
    }

    static constexpr const char *kSizes[] = { "1K", "2K" };
    int32_t sizeIdx = (state.localConfig.geminiImageSize == "2K") ? 1 : 0;
    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(g, g.rightColX, "Size");
    ImGui::SetNextItemWidth(g.ctrlW);
    if (ImGui::Combo("##gemini_size", &sizeIdx, kSizes, 2))
    {
        state.localConfig.geminiImageSize = kSizes[std::clamp(sizeIdx, 0, 1)];
        SaveLocalConfigQuietly(state);
    }
}

void DrawGeminiPromptControls(EditorAiDialogState &state, const AiFormGrid &g)
{
    const std::vector<EditorAiPromptPreset> &presets = GetEditorAiPromptPresets();
    std::vector<const char *> labels;
    labels.reserve(presets.size());
    for (const EditorAiPromptPreset &p : presets)
    {
        labels.push_back(p.label);
    }

    DrawFormFieldLabel(g, g.startX, "Preset");
    ImGui::SetNextItemWidth(g.ctrlW);
    if (ImGui::Combo("##gemini_preset", &state.selectedPreset, labels.data(), int(labels.size())))
    {
        const size_t idx = size_t(std::clamp(state.selectedPreset, 0, int(presets.size()) - 1));
        std::snprintf(state.promptBuf, sizeof(state.promptBuf), "%s", presets[idx].prompt);
        state.textureStyle = presets[idx].defaultStyle;
        PersistDialogParamsQuietly(state);
    }

    static constexpr std::array<EditorAiTextureStyle, 4> kStyles = {
        EditorAiTextureStyle::RetroGame,
        EditorAiTextureStyle::PixelArt,
        EditorAiTextureStyle::CartoonComic,
        EditorAiTextureStyle::Realism,
    };
    const std::array<const char *, 4> styleLabels = {
        EditorAiTextureStyleLabel(kStyles[0]),
        EditorAiTextureStyleLabel(kStyles[1]),
        EditorAiTextureStyleLabel(kStyles[2]),
        EditorAiTextureStyleLabel(kStyles[3]),
    };
    int32_t styleIdx = int32_t(kStyles.size() - 1u);
    for (size_t i = 0; i < kStyles.size(); i++)
    {
        if (kStyles[i] == state.textureStyle)
        {
            styleIdx = int32_t(i);
            break;
        }
    }

    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(
        g, g.rightColX, "Style",
        "Target texture aesthetic: Retro Game, Pixel Art, Cartoon/Comic, or Realism.");
    ImGui::SetNextItemWidth(g.ctrlW);
    if (ImGui::Combo("##gemini_style", &styleIdx, styleLabels.data(), int(styleLabels.size())))
    {
        state.textureStyle = kStyles[size_t(std::clamp(styleIdx, 0, int(kStyles.size()) - 1))];
        if (state.textureStyle != EditorAiTextureStyle::PixelArt)
        {
            const size_t selIdx =
                size_t(std::clamp(state.selectedPreset, 0, int(presets.size()) - 1));
            bool clearPixelPrompt = presets[selIdx].preservePixelArt;
            for (const EditorAiPromptPreset &p : presets)
            {
                if (p.preservePixelArt && std::strcmp(state.promptBuf, p.prompt) == 0)
                {
                    clearPixelPrompt = true;
                }
            }
            if (clearPixelPrompt)
            {
                state.selectedPreset = 0;
                state.promptBuf[0] = '\0';
            }
        }
        PersistDialogParamsQuietly(state);
    }

    DrawFormFieldLabel(
        g, g.startX, "Material Prompt",
        "Describe surface materials (e.g., flat plates, matte recessed rust, polished metal edges).");
    const float promptH = ImGui::GetFrameHeight() * 2.5f;
    ImGui::InputTextMultiline("##gemini_prompt", state.promptBuf, sizeof(state.promptBuf),
                              ImVec2(g.fullCtrlW, promptH));
    if (ImGui::IsItemDeactivatedAfterEdit())
    {
        PersistDialogParamsQuietly(state);
    }

    if (ResolveEffectiveGeminiApiKey(state.localConfig).empty())
    {
        ImGui::SetCursorPosX(g.startX + g.labelW);
        ImGui::PushTextWrapPos(g.startX + g.availW);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.28f, 1.0f));
        ImGui::TextUnformatted(
            "Gemini API key not configured. Set it in System -> AI Providers -> Google Gemini (or GEMINI_API_KEY).");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
    }
}

void DrawTabConfigBar(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                      bool &outTriggerDownload)
{
    if (tabIdx == kTabEmissive)
    {
        ImGui::TextDisabled("Local luminance/saturation extraction -> texture_emissive");
        return;
    }

    const AiFormGrid g = ComputeAiFormGrid();
    const EditorAiProvider effectiveProvider = EffectiveProviderForTab(state, tabIdx);
    ImGui::BeginDisabled(state.generating || state.downloading);
    if (TabSupportsCloudProvider(tabIdx))
    {
        DrawProviderToggleRow(state, g);
    }
    if (effectiveProvider == EditorAiProvider::LocalGguf)
    {
        DrawModelHeaderRow(state, tabIdx, g);
        if (IsEditorAiDiffusionBackend(ActiveBackendForTab(state, tabIdx)))
        {
            DrawUpscaleResolutionCombo(state, g);
        }
    }
    else
    {
        DrawGeminiModelAndSizeRow(state, g);
        DrawGeminiPromptControls(state, g);
    }
    DrawUseDelitAndPreSmoothControls(instance, state, tabIdx, g);
    ImGui::EndDisabled();

    if (effectiveProvider == EditorAiProvider::LocalGguf)
    {
        DrawMissingModelPrompt(state, tabIdx, outTriggerDownload);
    }
    if (!state.configStatus.empty())
    {
        ImGui::TextColored(ImVec4(0.95f, 0.62f, 0.30f, 1.0f), "%s", state.configStatus.c_str());
    }
}

void DrawPreviewImageBox(const char *title, QrMaterial mat, uint32_t texW, uint32_t texH,
                         ImVec2 boxSize, const char *placeholder)
{
    ImGui::BeginGroup();
    const std::string shownTitle = EditorGuiEllipsize(title, boxSize.x);
    ImGui::TextUnformatted(shownTitle.c_str());
    if (title != nullptr && shownTitle != title && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", title);
    }
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const ImVec2 boxMax(pos.x + boxSize.x, pos.y + boxSize.y);
    ImGui::Dummy(boxSize);
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(pos, boxMax, IM_COL32(24, 26, 30, 255));

    if (mat != QR_NO_MATERIAL && texW > 0 && texH > 0)
    {
        const float aspect = float(texW) / float(texH);
        const float boxAspect = boxSize.x / std::max(1.0f, boxSize.y);
        const float drawW = (aspect >= boxAspect) ? boxSize.x : (boxSize.y * aspect);
        const float drawH = (aspect >= boxAspect) ? (boxSize.x / aspect) : boxSize.y;
        const float ox = pos.x + 0.5f * (boxSize.x - drawW);
        const float oy = pos.y + 0.5f * (boxSize.y - drawH);
        dl->AddImage(ImTextureRef(ImTextureID(uintptr_t(mat))), ImVec2(ox, oy),
                     ImVec2(ox + drawW, oy + drawH));
    }
    else
    {
        const ImVec2 txtSz = ImGui::CalcTextSize(placeholder);
        const ImVec2 txtPos(
            pos.x + std::max(8.0f * EditorGuiScale(), 0.5f * (boxSize.x - txtSz.x)),
            pos.y + 0.5f * (boxSize.y - txtSz.y));
        dl->PushClipRect(pos, boxMax, true);
        dl->AddText(txtPos, IM_COL32(140, 146, 158, 255), placeholder);
        dl->PopClipRect();
    }
    dl->AddRect(pos, boxMax, IM_COL32(72, 82, 96, 255), 0.0f, 0, 1.0f);
    ImGui::EndGroup();
}

void DrawRightPreviewModeSelector(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                  float boxW)
{
    if (tabIdx == kTabPbrFusion)
    {
        return;
    }
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    bool changed = false;

    if (tabIdx == kTabUpscale)
    {
        static constexpr const char *kLabels[] = { "Upscaled", "Split Compare", "Added Detail" };
        changed |= DrawWrappedRadioRow(kLabels, 3, boxW, tab.viewMode);
    }
    else if (tabIdx == kTabDelight)
    {
        static constexpr const char *kLabels[] = { "De-lit", "Removed Glare" };
        changed |= DrawWrappedRadioRow(kLabels, 2, boxW, tab.viewMode);
    }
    else
    {
        static constexpr const char *kLabels[] = { "Emissive", "Composite" };
        changed |= DrawWrappedRadioRow(kLabels, 2, boxW, tab.viewMode);
    }

    if (changed && tab.hasResult)
    {
        RebuildTabResultAndPreview(instance, state, tabIdx);
    }
}

const char *DescribeLeftPreviewHeader(const EditorAiDialogState &state)
{
    static constexpr const char *kHeaders[8] = {
        "Diffuse",
        "Upscaled Diffuse",
        "De-lit Diffuse",
        "Upscaled De-lit Diffuse",
        "AI Input (pre-smoothed)",
        "AI Input (upscaled + smoothed)",
        "AI Input (de-lit + smoothed)",
        "AI Input (upscaled + de-lit + smoothed)",
    };
    const int idx = (state.leftPreviewUsesUpscaled ? 1 : 0) |
                    (state.leftPreviewUsesDelit ? 2 : 0) |
                    (state.leftPreviewUsesPreprocessed ? 4 : 0);
    return kHeaders[idx];
}

void DrawDualPreviewSection(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                            float dialogHeight)
{
    const float scale = EditorGuiScale();
    const AiFormGrid g = ComputeAiFormGrid();
    const float boxW = g.halfW;
    const float maxBoxH = std::max(180.0f * scale, dialogHeight * 0.46f);
    const float boxH = std::min(boxW, maxBoxH);
    const ImVec2 boxSize(boxW, boxH);
    const AiTabData &tab = state.tabs[size_t(tabIdx)];

    char leftHeader[192] = {};
    const uint32_t leftW = state.leftPreviewWidth > 0u ? state.leftPreviewWidth : state.width;
    const uint32_t leftH = state.leftPreviewHeight > 0u ? state.leftPreviewHeight : state.height;
    std::snprintf(leftHeader, sizeof(leftHeader), "%s (%ux%u)", DescribeLeftPreviewHeader(state),
                  leftW, leftH);
    DrawPreviewImageBox(leftHeader, state.leftPreviewMat, leftW, leftH, boxSize, "No diffuse");

    ImGui::SameLine(g.rightColX);
    ImGui::BeginGroup();
    const bool activeGenerating = state.generating && state.workerTargetTab == tabIdx;
    const char *placeholder = activeGenerating ? "Generating..." : "Click Generate to preview";
    char rightHeader[96] = {};
    if (tab.hasResult && tab.resultWidth > 0u && tab.resultHeight > 0u)
    {
        std::snprintf(rightHeader, sizeof(rightHeader), "Generated Preview (%ux%u)",
                      tab.resultWidth, tab.resultHeight);
    }
    else
    {
        std::snprintf(rightHeader, sizeof(rightHeader), "Generated Preview");
    }
    const uint32_t rightW = tab.resultWidth > 0u ? tab.resultWidth : leftW;
    const uint32_t rightH = tab.resultHeight > 0u ? tab.resultHeight : leftH;
    DrawPreviewImageBox(rightHeader, tab.resultPreviewMat, rightW, rightH, boxSize, placeholder);
    if (tabIdx != kTabPbrFusion)
    {
        ImGui::Spacing();
        DrawRightPreviewModeSelector(instance, state, tabIdx, boxW);
    }
    ImGui::EndGroup();
}

bool DrawPbrFusionAdjustmentControls(AiTabData &tab, const AiFormGrid &g)
{
    bool committed = false;
    ImGui::PushID(tab.pbrTarget);
    if (tab.pbrTarget == kPbrTargetHeight)
    {
        committed |= DrawFormCheckboxCell(g, g.startX, false,
                                          { "Invert", "##pbr_h_invert", &tab.pbrHeight.invert });
        committed |= DrawFormSliderPair(
            g, { "Smooth", "##pbr_h_smooth", &tab.pbrHeight.smooth, 0.0f, 1.0f, "%.2f" },
            { "Intensity Blend", "##pbr_h_blend", &tab.pbrHeight.intensityBlend, 0.0f, 0.6f,
              "%.2f" });
        committed |= DrawFormSliderPair(
            g,
            { "Contrast / Gain", "##pbr_h_gain", &tab.pbrHeight.tone.contrastGain, 0.2f, 3.0f,
              "%.2f" },
            { "Bias / Threshold", "##pbr_h_bias", &tab.pbrHeight.tone.biasThreshold, -0.5f, 0.8f,
              "%.2f" });
    }
    else if (tab.pbrTarget == kPbrTargetNormals)
    {
        committed |= DrawFormCheckboxCell(g, g.startX, false,
                                          { "Invert", "##pbr_n_invert", &tab.pbrNormal.invert });
        committed |= DrawFormCheckboxCell(g, g.rightColX, true,
                                          { "Invert Y", "##pbr_n_inverty", &tab.pbrNormal.invertY });
        committed |= DrawFormSliderPair(
            g, { "Smooth", "##pbr_n_smooth", &tab.pbrNormal.smooth, 0.0f, 1.0f, "%.2f" },
            { "Intensity Blend", "##pbr_n_blend", &tab.pbrNormal.intensityBlend, 0.0f, 0.6f,
              "%.2f" });
        committed |= DrawFormSliderPair(
            g,
            { "Contrast / Gain", "##pbr_n_gain", &tab.pbrNormal.tone.contrastGain, 0.2f, 3.0f,
              "%.2f" },
            { "Bias / Threshold", "##pbr_n_bias", &tab.pbrNormal.tone.biasThreshold, -0.5f, 0.8f,
              "%.2f" });
        committed |= DrawFormSliderPair(
            g, { "Strength", "##pbr_n_strength", &tab.pbrNormal.strength, 0.2f, 3.0f, "%.2f" },
            { "Micro-detail", "##pbr_n_micro", &tab.pbrNormal.microDetail, 0.0f, 0.5f, "%.2f" });
    }
    else
    {
        committed |= DrawFormCheckboxCell(g, g.startX, false,
                                          { "Invert", "##pbr_g_invert", &tab.pbrGloss.invert });
        committed |= DrawFormSliderCell(
            g, g.rightColX, true,
            { "Smooth", "##pbr_g_smooth", &tab.pbrGloss.smooth, 0.0f, 1.0f, "%.2f" });
        committed |= DrawFormSliderPair(
            g,
            { "Contrast / Gain", "##pbr_g_gain", &tab.pbrGloss.tone.contrastGain, 0.2f, 3.0f,
              "%.2f" },
            { "Bias / Threshold", "##pbr_g_bias", &tab.pbrGloss.tone.biasThreshold, -0.5f, 0.8f,
              "%.2f" });
    }
    ImGui::PopID();
    return committed;
}

void DrawInstantAdjustmentsSection(QrInstance instance, EditorAiDialogState &state, int tabIdx)
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const AiFormGrid g = ComputeAiFormGrid();
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    bool committed = false;

    if (tabIdx == kTabUpscale)
    {
        committed = DrawFormSliderPair(
            g, { "Strength", "##upscale_strength", &tab.upscaleParams.strength, 0.0f, 1.0f, "%.2f" },
            { "Sharpen", "##upscale_sharpen", &tab.upscaleParams.sharpen, 0.0f, 1.0f, "%.2f" });
    }
    else if (tabIdx == kTabDelight)
    {
        committed = DrawFormSliderPair(
            g,
            { "Delight Strength", "##delight_strength", &tab.delightParams.strength, 0.0f, 1.0f,
              "%.2f" },
            { "Detail Preserve", "##delight_preserve", &tab.delightParams.detailPreserve, 0.0f,
              1.0f, "%.2f" });
    }
    else if (tabIdx == kTabPbrFusion)
    {
        committed = DrawPbrFusionAdjustmentControls(tab, g);
    }
    else
    {
        committed = DrawFormSliderPair(
            g,
            { "Contrast / Gain", "##emissive_gain", &tab.emissiveTone.contrastGain, 0.2f, 3.0f,
              "%.2f" },
            { "Bias / Threshold", "##emissive_bias", &tab.emissiveTone.biasThreshold, -0.5f, 0.8f,
              "%.2f" });
    }

    if (committed)
    {
        if (tab.hasResult)
        {
            RebuildTabResultAndPreview(instance, state, tabIdx);
        }
        PersistDialogParamsQuietly(state);
    }
}

void PollGenerationWorkerCompletion(QrInstance instance, EditorAiDialogState &state)
{
    if (!state.generating || !state.workerDone.load(std::memory_order_acquire))
    {
        return;
    }

    if (state.workerThread.joinable())
    {
        state.workerThread.join();
    }
    state.generating = false;
    state.workerDone.store(false, std::memory_order_relaxed);

    EditorAiInferenceResult res;
    {
        std::lock_guard<std::mutex> lock(state.workerMutex);
        res = std::move(state.workerOutput);
    }

    if (res.cancelled)
    {
        state.errorMessage.clear();
        return;
    }
    if (!res.ok)
    {
        state.errorMessage =
            res.errorMessage.empty() ? "AI worker inference failed." : res.errorMessage;
        return;
    }

    const int tabIdx = std::clamp(state.workerTargetTab, 0, kTabCount - 1);
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    tab.rawTexW = res.outputWidth > 0u ? res.outputWidth : state.width;
    tab.rawTexH = res.outputHeight > 0u ? res.outputHeight : state.height;
    tab.providerBadge = std::move(res.providerLabel);
    if (tabIdx == kTabPbrFusion)
    {
        if (!res.rawHeight.empty())
        {
            tab.rawHeight = std::move(res.rawHeight);
            tab.heightSmoothCache.valid = false;
            tab.heightSmoothCache.values.clear();
            tab.normalSmoothCache.valid = false;
            tab.normalSmoothCache.values.clear();
            tab.finalHeightRgba.clear();
            tab.finalNormalRgba.clear();
            tab.finalGlossRgba.clear();
            if (tab.cloudGlossW != tab.rawTexW || tab.cloudGlossH != tab.rawTexH)
            {
                tab.cloudGlossRgba.clear();
                tab.cloudGlossW = 0u;
                tab.cloudGlossH = 0u;
            }
        }
        else if (!res.rawColorRgba.empty())
        {
            tab.cloudGlossRgba = std::move(res.rawColorRgba);
            tab.cloudGlossW = tab.rawTexW;
            tab.cloudGlossH = tab.rawTexH;
        }
    }
    else
    {
        tab.rawHeight = std::move(res.rawHeight);
        tab.rawColorRgba = std::move(res.rawColorRgba);
    }
    tab.hasGeneratedOnce = true;
    tab.hasResult = true;
    tab.appliedRelPath.clear();
    RebuildTabResultAndPreview(instance, state, tabIdx);
}

void PollModelDownloadCompletion(EditorAiDialogState &state)
{
    if (!state.downloading || !state.downloadDone.load(std::memory_order_acquire))
    {
        return;
    }

    if (state.downloadThread.joinable())
    {
        state.downloadThread.join();
    }
    state.downloading = false;
    state.downloadDone.store(false, std::memory_order_relaxed);

    EditorAiDownloadResult res;
    {
        std::lock_guard<std::mutex> lock(state.downloadMutex);
        res = std::move(state.downloadOutput);
    }

    if (res.cancelled)
    {
        return;
    }
    if (!res.ok)
    {
        state.errorMessage = res.errorMessage.empty() ? "Model download failed." : res.errorMessage;
        return;
    }

    state.errorMessage.clear();
}

void DrawGenerationStatusAndErrors(const EditorAiDialogState &state, int tabIdx)
{
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    if (state.downloading)
    {
        const uint64_t dl = state.downloadProgress.bytesDownloaded.load(std::memory_order_relaxed);
        const uint64_t tot = state.downloadProgress.bytesTotal.load(std::memory_order_relaxed);
        const float frac =
            tot > 0u ? std::clamp(float(double(dl) / double(tot)), 0.0f, 1.0f) : 0.0f;
        const double dlMb = double(dl) / (1024.0 * 1024.0);
        const double totMb = double(tot) / (1024.0 * 1024.0);
        char overlay[160] = {};
        if (tot > 0u)
        {
            std::snprintf(overlay, sizeof(overlay), "Downloading %s: %.1f / %.1f MB (%.0f%%)",
                          EditorAiBackendModelFilename(state.downloadBackend), dlMb, totMb,
                          double(frac) * 100.0);
        }
        else
        {
            std::snprintf(overlay, sizeof(overlay), "Downloading %s...",
                          EditorAiBackendModelFilename(state.downloadBackend));
        }
        ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), overlay);
    }
    else if (state.generating)
    {
        int32_t pct = 0;
        std::string stage;
        {
            std::lock_guard<std::mutex> lock(state.progressMutex);
            pct = state.progressPercent;
            stage = state.progressStage;
        }
        const auto elapsed = std::chrono::duration<float>(
                                 std::chrono::steady_clock::now() - state.generateStart)
                                 .count();
        const float frac = std::clamp(float(pct) / 100.0f, 0.0f, 1.0f);
        char overlay[192] = {};
        std::snprintf(overlay, sizeof(overlay), "%d%% - %s (%.1fs)", pct,
                      stage.empty() ? "Generating..." : stage.c_str(), elapsed);
        ImGui::ProgressBar(frac, ImVec2(-1.0f, 0.0f), overlay);
    }
    else if (!state.errorMessage.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.96f, 0.42f, 0.36f, 1.0f));
        ImGui::TextWrapped("%s", state.errorMessage.c_str());
        ImGui::PopStyleColor();
    }
    else if (!tab.appliedRelPath.empty())
    {
        const std::string line = "Applied override: " + tab.appliedRelPath;
        const std::string shown = EditorGuiEllipsize(line.c_str(), ImGui::GetContentRegionAvail().x);
        ImGui::TextColored(ImVec4(0.45f, 0.90f, 0.52f, 1.0f), "%s", shown.c_str());
        if (shown != line && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", line.c_str());
        }
    }
}

void DrawDialogFooterButtons(const EditorAiDialogState &state, int tabIdx, bool &outGenerate,
                             bool &outApply, bool &outApplyAll, bool &outCancel,
                             bool &outResetAll)
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    const char *genLabel = tab.hasGeneratedOnce ? "Regenerate" : "Generate";
    const bool busy = state.generating || state.downloading;
    const float scale = EditorGuiScale();
    const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);

    ImGui::BeginDisabled(busy);
    if (ImGui::Button(genLabel, ImVec2(EditorGuiFitButtonWidth(genLabel, 116.0f), btnH)))
    {
        outGenerate = true;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(busy || !tab.hasResult || tab.finalRgba.empty());
    if (ImGui::Button("Apply", ImVec2(EditorGuiFitButtonWidth("Apply", 104.0f), btnH)))
    {
        outApply = true;
    }
    ImGui::EndDisabled();

    if (tabIdx == kTabPbrFusion)
    {
        const bool canApplyAll = !busy && tab.hasResult && !tab.finalHeightRgba.empty() &&
                                 !tab.finalNormalRgba.empty() && !tab.finalGlossRgba.empty();
        ImGui::SameLine();
        ImGui::BeginDisabled(!canApplyAll);
        if (ImGui::Button("Apply All", ImVec2(EditorGuiFitButtonWidth("Apply All", 112.0f), btnH)))
        {
            outApplyAll = true;
        }
        if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
        {
            ImGui::SetTooltip("Apply Height, Normals, and Gloss maps to their material slots.");
        }
        ImGui::EndDisabled();
    }

    ImGui::SameLine();
    ImGui::BeginDisabled(!busy);
    if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 100.0f), btnH)))
    {
        outCancel = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Stop active generation or download. Use the window X button to close.");
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(busy);
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.16f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.76f, 0.22f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.48f, 0.12f, 0.12f, 1.0f));
    if (ImGui::Button("Reset All", ImVec2(EditorGuiFitButtonWidth("Reset All", 104.0f), btnH)))
    {
        outResetAll = true;
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Reset all generation and post-process parameters to defaults.");
    }
    ImGui::EndDisabled();
}

void DrawResetConfirmModal(QrInstance instance, EditorAiDialogState &state)
{
    if (state.openResetConfirmModal)
    {
        ImGui::OpenPopup("Reset Parameters");
        state.openResetConfirmModal = false;
    }

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(vp->GetCenter(), ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    if (!ImGui::BeginPopupModal("Reset Parameters", nullptr,
                                ImGuiWindowFlags_AlwaysAutoResize | ImGuiWindowFlags_NoMove))
    {
        return;
    }

    ImGui::TextUnformatted("All generation parameters will be reset to their default values.");
    ImGui::Spacing();
    ImGui::TextUnformatted("Are you sure you want to do this?");
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    const float scale = EditorGuiScale();
    const float btnW = 104.0f * scale;
    ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.62f, 0.16f, 0.16f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ImVec4(0.76f, 0.22f, 0.22f, 1.0f));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ImVec4(0.48f, 0.12f, 0.12f, 1.0f));
    if (ImGui::Button("Yes", ImVec2(btnW, 0.0f)))
    {
        state.localConfig.dialogParams = EditorAiDialogSavedParams{};
        ApplySavedDialogParamsToState(state.localConfig.dialogParams, state);
        AiTabData &pbr = state.tabs[kTabPbrFusion];
        pbr.heightSmoothCache.valid = false;
        pbr.heightSmoothCache.values.clear();
        pbr.normalSmoothCache.valid = false;
        pbr.normalSmoothCache.values.clear();
        SaveLocalConfigQuietly(state);
        RefreshLeftPreviewForActiveTab(instance, state);
        if (state.tabs[size_t(state.activeTab)].hasResult)
        {
            RebuildTabResultAndPreview(instance, state, state.activeTab);
        }
        ImGui::CloseCurrentPopup();
    }
    ImGui::PopStyleColor(3);
    ImGui::SameLine();
    if (ImGui::Button("No", ImVec2(btnW, 0.0f)))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

} // namespace

bool EditorApp::IsAiTextureDialogOpen() const
{
    return m_aiDialog != nullptr && m_aiDialog->open;
}

void EditorAiDialogDeleter::operator()(EditorAiDialogState *ptr) const
{
    delete ptr;
}

bool EditorApp::CancelAiTextureGeneratorDialog()
{
    if (!IsAiTextureDialogOpen())
    {
        return false;
    }
    ShutdownAiTextureGeneratorDialog();
    return true;
}

void EditorApp::ShutdownAiTextureGeneratorDialog()
{
    if (!m_aiDialog)
    {
        return;
    }
    PersistDialogParamsQuietly(*m_aiDialog);
    JoinAiWorkerIfRunning(*m_aiDialog, true);
    JoinAiDownloadIfRunning(*m_aiDialog, true);
    DestroyDialogMaterial(m_instance, m_aiDialog->deferredDestroyMaterials, m_aiDialog->leftPreviewMat);
    for (AiTabData &tab : m_aiDialog->tabs)
    {
        DestroyDialogMaterial(m_instance, m_aiDialog->deferredDestroyMaterials, tab.resultPreviewMat);
    }
    m_aiDialog->open = false;
    m_aiDialog.reset();
}

namespace
{
bool IsSupportedAiSlot(EditorApp::EditorTextureSlot slot)
{
    return slot == EditorApp::EditorTextureSlot::Base ||
           slot == EditorApp::EditorTextureSlot::Normals ||
           slot == EditorApp::EditorTextureSlot::Height ||
           slot == EditorApp::EditorTextureSlot::Gloss ||
           slot == EditorApp::EditorTextureSlot::Emissive;
}

void ConfigureInitialDialogTabs(EditorApp::EditorTextureSlot slot, EditorAiDialogState &state)
{
    AiTabData &pbrTab = state.tabs[kTabPbrFusion];
    if (slot == EditorApp::EditorTextureSlot::Base)
    {
        state.activeTab = kTabUpscale;
    }
    else if (slot == EditorApp::EditorTextureSlot::Height)
    {
        state.activeTab = kTabPbrFusion;
        pbrTab.pbrTarget = kPbrTargetHeight;
        pbrTab.viewMode = 0; // Height preview
    }
    else if (slot == EditorApp::EditorTextureSlot::Normals)
    {
        state.activeTab = kTabPbrFusion;
        pbrTab.pbrTarget = kPbrTargetNormals;
        pbrTab.viewMode = 1; // Normal preview
    }
    else if (slot == EditorApp::EditorTextureSlot::Gloss)
    {
        state.activeTab = kTabPbrFusion;
        pbrTab.pbrTarget = kPbrTargetGloss;
        pbrTab.viewMode = 2; // Gloss preview
    }
    else
    {
        state.activeTab = kTabEmissive;
    }
    state.pendingSelectTab = state.emissiveOnly ? -1 : state.activeTab;
}

void DrawAiGeneratorTabs(QrInstance instance, EditorAiDialogState &state)
{
    if (state.emissiveOnly)
    {
        return;
    }
    static constexpr std::array<const char *, 3> kTabLabels = {
        "Upscale",
        "De-lighting",
        "PBR Fusion",
    };
    const bool busy = state.generating || state.downloading;
    ImGui::BeginDisabled(busy);
    if (ImGui::BeginTabBar("##ai_pbr_tabs"))
    {
        for (int tabIdx = 0; tabIdx < 3; tabIdx++)
        {
            ImGuiTabItemFlags flags =
                (state.pendingSelectTab == tabIdx) ? ImGuiTabItemFlags_SetSelected : 0;
            if (ImGui::BeginTabItem(kTabLabels[size_t(tabIdx)], nullptr, flags))
            {
                if (state.activeTab != tabIdx)
                {
                    state.activeTab = tabIdx;
                    RefreshLeftPreviewForActiveTab(instance, state);
                }
                ImGui::EndTabItem();
            }
        }
        ImGui::EndTabBar();
        state.pendingSelectTab = -1;
    }
    ImGui::EndDisabled();
    ImGui::Spacing();
}
} // namespace

void EditorApp::OpenAiTextureGeneratorDialog(int32_t materialIndex, EditorTextureSlot slot)
{
    if (materialIndex < 0 || size_t(materialIndex) >= m_materials.Count() ||
        !IsSupportedAiSlot(slot))
    {
        return;
    }

    const std::string &matName = m_materials.NameAt(size_t(materialIndex));
    const EditorMaterialParams &params = m_materials.At(size_t(materialIndex));
    int32_t diffuseIdx = ResolveOrLoadTexture(params.baseTexture);
    if (diffuseIdx < 0)
    {
        diffuseIdx = ResolveOrLoadTexture(matName);
    }
    if (diffuseIdx < 0 || size_t(diffuseIdx) >= m_scene.textures.size() ||
        m_scene.textures[size_t(diffuseIdx)].rgba.empty())
    {
        Notify("No diffuse texture loaded for " + matName);
        return;
    }

    ShutdownAiTextureGeneratorDialog();
    m_aiDialog.reset(new EditorAiDialogState());
    EditorAiDialogState &state = *m_aiDialog;
    state.deferredDestroyMaterials = &m_deferredDestroyMaterials;
    state.open = true;
    state.resetScrollOnOpen = true;
    state.emissiveOnly = (slot == EditorTextureSlot::Emissive);
    state.materialIndex = materialIndex;
    state.materialName = matName;
    state.diffuseName = m_scene.textures[size_t(diffuseIdx)].name;
    state.width = m_scene.textures[size_t(diffuseIdx)].width;
    state.height = m_scene.textures[size_t(diffuseIdx)].height;
    state.leftPreviewWidth = state.width;
    state.leftPreviewHeight = state.height;
    state.diffuseRgba = m_scene.textures[size_t(diffuseIdx)].rgba;

    std::string cfgErr;
    if (!LoadEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), state.localConfig, cfgErr))
    {
        state.configStatus = cfgErr;
    }
    ApplySavedDialogParamsToState(state.localConfig.dialogParams, state);

    ConfigureInitialDialogTabs(slot, state);
    RefreshLeftPreviewForActiveTab(m_instance, state);
}

void EditorApp::ApplyGeneratedAiTextureToMaterial(EditorAiDialogState &state)
{
    PersistDialogParamsQuietly(state);
    AiTabData &tab = state.tabs[size_t(state.activeTab)];
    const EditorAiMapKind outKind = TargetMapKindForTab(state, state.activeTab);
    const EditorTextureSlot outSlot = TargetSlotForTab(state, state.activeTab);
    const std::string outRoot =
        ResolveAiOutputRootDir(m_gamePath, m_sessionPaths.materials, m_scenePath);
    const std::string relPath = BuildGeneratedTextureRelativePath(state.materialName, outKind);
    std::filesystem::path diskPath;
    if (!ResolveAiOutputDiskPath(outRoot, relPath, diskPath, state.errorMessage))
    {
        return;
    }

    const uint32_t outW = tab.resultWidth > 0u ? tab.resultWidth : state.width;
    const uint32_t outH = tab.resultHeight > 0u ? tab.resultHeight : state.height;
    if (!WriteEditorRgbaTga(diskPath, outW, outH, tab.finalRgba))
    {
        state.errorMessage = "Failed writing TGA output to " + diskPath.string();
        return;
    }
    m_assets.AddDirectory(outRoot);
    RegisterOrUpdateGeneratedTexture(relPath, outW, outH, tab.finalRgba);

    if (state.materialIndex >= 0 && size_t(state.materialIndex) < m_materials.Count())
    {
        AssignMaterialSlotTexture(m_materials.At(size_t(state.materialIndex)), outSlot, relPath);
        MarkMaterialEdited(state.materialIndex);
    }
    PrintMessage(("ai texture applied: " + state.materialName + " -> " + relPath).c_str(), this);
    Notify("AI generated " + relPath);
    tab.appliedRelPath = relPath;
    if (state.emissiveOnly)
    {
        ShutdownAiTextureGeneratorDialog();
    }
}

namespace
{
bool WriteSingleAiTga(const std::filesystem::path &outRoot, const std::string &relPath,
                      uint32_t outW, uint32_t outH, const std::vector<uint8_t> &rgba,
                      std::string &outError)
{
    std::filesystem::path diskPath;
    if (!ResolveAiOutputDiskPath(outRoot, relPath, diskPath, outError))
    {
        return false;
    }
    if (!WriteEditorRgbaTga(diskPath, outW, outH, rgba))
    {
        outError = "Failed writing TGA output to " + diskPath.string();
        return false;
    }
    return true;
}
} // namespace

void EditorApp::ApplyGeneratedAiAllPbrMapsToMaterial(EditorAiDialogState &state)
{
    PersistDialogParamsQuietly(state);
    AiTabData &tab = state.tabs[kTabPbrFusion];
    const uint32_t outW = tab.resultWidth > 0u ? tab.resultWidth : state.width;
    const uint32_t outH = tab.resultHeight > 0u ? tab.resultHeight : state.height;
    const size_t expectedBytes = size_t(outW) * size_t(outH) * 4u;
    if (tab.finalHeightRgba.size() != expectedBytes || tab.finalNormalRgba.size() != expectedBytes ||
        tab.finalGlossRgba.size() != expectedBytes)
    {
        state.errorMessage = "Height, Normals, and Gloss maps are not ready.";
        return;
    }

    const std::string outRoot =
        ResolveAiOutputRootDir(m_gamePath, m_sessionPaths.materials, m_scenePath);
    const std::string heightRel =
        BuildGeneratedTextureRelativePath(state.materialName, EditorAiMapKind::Height);
    const std::string normalRel =
        BuildGeneratedTextureRelativePath(state.materialName, EditorAiMapKind::Normals);
    const std::string glossRel =
        BuildGeneratedTextureRelativePath(state.materialName, EditorAiMapKind::Gloss);

    if (!WriteSingleAiTga(outRoot, heightRel, outW, outH, tab.finalHeightRgba, state.errorMessage) ||
        !WriteSingleAiTga(outRoot, normalRel, outW, outH, tab.finalNormalRgba, state.errorMessage) ||
        !WriteSingleAiTga(outRoot, glossRel, outW, outH, tab.finalGlossRgba, state.errorMessage))
    {
        return;
    }

    m_assets.AddDirectory(outRoot);
    RegisterOrUpdateGeneratedTexture(heightRel, outW, outH, tab.finalHeightRgba);
    RegisterOrUpdateGeneratedTexture(normalRel, outW, outH, tab.finalNormalRgba);
    RegisterOrUpdateGeneratedTexture(glossRel, outW, outH, tab.finalGlossRgba);

    if (state.materialIndex >= 0 && size_t(state.materialIndex) < m_materials.Count())
    {
        EditorMaterialParams &matParams = m_materials.At(size_t(state.materialIndex));
        AssignMaterialSlotTexture(matParams, EditorTextureSlot::Height, heightRel);
        AssignMaterialSlotTexture(matParams, EditorTextureSlot::Normals, normalRel);
        AssignMaterialSlotTexture(matParams, EditorTextureSlot::Gloss, glossRel);
        MarkMaterialEdited(state.materialIndex);
    }

    const std::string combined = heightRel + " + " + normalRel + " + " + glossRel;
    PrintMessage(("ai texture applied: " + state.materialName + " -> " + combined).c_str(), this);
    Notify("AI generated " + combined);
    tab.appliedRelPath = combined;
}

void EditorApp::DrawAiTextureGeneratorDialog()
{
    if (!IsAiTextureDialogOpen())
    {
        return;
    }
    EditorAiDialogState &state = *m_aiDialog;
    PollModelDownloadCompletion(state);
    PollGenerationWorkerCompletion(m_instance, state);

    const ImGuiViewport *vp = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    const float targetW = std::min(vp->Size.x - 32.0f * scale, 780.0f * scale);
    const float maxWindowH = std::max(360.0f * scale, vp->Size.y - 24.0f * scale);
    const float targetH = std::min(maxWindowH, 860.0f * scale);
    const float initTopY = vp->Pos.y + std::max(12.0f * scale, (vp->Size.y - targetH) * 0.5f);
    EditorGuiBackdrop(vp->Size.x, vp->Size.y, 0.58f);
    ImGui::SetNextWindowPos(ImVec2(vp->Pos.x + vp->Size.x * 0.5f, initTopY), ImGuiCond_Appearing,
                            ImVec2(0.5f, 0.0f));
    ImGui::SetNextWindowSize(ImVec2(targetW, targetH), ImGuiCond_Appearing);
    ImGui::SetNextWindowSizeConstraints(
        ImVec2(std::min(targetW, 560.0f * scale), std::min(maxWindowH, 460.0f * scale)),
        ImVec2(std::max(targetW, vp->Size.x - 16.0f * scale), maxWindowH));

    bool windowOpen = true;
    bool triggerGen = false;
    bool triggerDownload = false;
    bool triggerApply = false;
    bool triggerApplyAll = false;
    bool triggerCancel = false;
    bool triggerResetAll = false;

    if (ImGui::Begin("AI Texture Generator", &windowOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        const float dialogHeight = ImGui::GetWindowHeight();
        const EditorTextureSlot curSlot = TargetSlotForTab(state, state.activeTab);
        ImGui::TextDisabled("Material: %s  |  Target: %s", state.materialName.c_str(),
                            SlotLabelForAi(curSlot));
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        DrawAiGeneratorTabs(m_instance, state);
        const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);
        const float footerReserveH =
            btnH + ImGui::GetFrameHeightWithSpacing() * 1.5f + ImGui::GetStyle().ItemSpacing.y * 4.0f +
            10.0f * scale;
        if (ImGui::BeginChild("AiBodyScroll", ImVec2(0.0f, -footerReserveH), ImGuiChildFlags_None))
        {
            if (state.resetScrollOnOpen)
            {
                ImGui::SetScrollY(0.0f);
                state.resetScrollOnOpen = false;
            }
            DrawTabConfigBar(m_instance, state, state.activeTab, triggerDownload);
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            DrawDualPreviewSection(m_instance, state, state.activeTab, dialogHeight);
            DrawInstantAdjustmentsSection(m_instance, state, state.activeTab);
        }
        ImGui::EndChild();
        DrawGenerationStatusAndErrors(state, state.activeTab);
        DrawDialogFooterButtons(state, state.activeTab, triggerGen, triggerApply, triggerApplyAll,
                                triggerCancel, triggerResetAll);
        if (triggerResetAll && !state.generating && !state.downloading)
        {
            state.openResetConfirmModal = true;
        }
        DrawResetConfirmModal(m_instance, state);
    }
    ImGui::End();

    if (!windowOpen)
    {
        ShutdownAiTextureGeneratorDialog();
    }
    else if (triggerCancel)
    {
        if (state.generating)
        {
            state.cancelRequested.store(true, std::memory_order_release);
            CancelActiveEditorAiWorker();
            CancelActiveEditorAiGeminiRequest();
            std::lock_guard<std::mutex> lock(state.progressMutex);
            state.progressStage = "Cancelling...";
        }
        if (state.downloading)
        {
            state.downloadCancelRequested.store(true, std::memory_order_release);
        }
    }
    else if (triggerDownload)
    {
        LaunchModelDownloadWorker(state);
    }
    else if (triggerGen)
    {
        LaunchGenerationWorker(state);
    }
    else if (triggerApplyAll && state.activeTab == kTabPbrFusion &&
             state.tabs[kTabPbrFusion].hasResult)
    {
        ApplyGeneratedAiAllPbrMapsToMaterial(state);
    }
    else if (triggerApply && state.tabs[size_t(state.activeTab)].hasResult)
    {
        ApplyGeneratedAiTextureToMaterial(state);
    }
}

void EditorApp::DrawSystemAiProvidersSection()
{
    if (!m_aiProviderConfigLoaded)
    {
        EditorAiLocalConfig cfg;
        std::string loadErr;
        LoadEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), cfg, loadErr);
        m_sysGeminiApiKeySaved = cfg.geminiApiKey;
        std::snprintf(m_sysGeminiApiKeyBuf, sizeof(m_sysGeminiApiKeyBuf), "%s",
                      cfg.geminiApiKey.c_str());
        m_aiProviderConfigLoaded = true;
    }

    EditorGuiSectionHeader(
        "AI Providers",
        "Cloud AI provider API keys stored locally in your user config (never in project YAML).");
    if (!ImGui::CollapsingHeader("Google Gemini"))
    {
        return;
    }

    const float scale = EditorGuiScale();
    const float startX = ImGui::GetCursorPosX();
    const float availW = EditorGuiRowAvailWidth();
    const float labelW = std::round(kEditorGuiLabelWidth * scale);
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    const char *toggleLbl = m_sysShowGeminiApiKey ? "Hide" : "Show";
    const float toggleW = EditorGuiFitButtonWidth(toggleLbl, 54.0f);
    const float saveW = EditorGuiFitButtonWidth("Save", 54.0f);
    const float inputW =
        std::max(80.0f * scale, availW - labelW - toggleW - saveW - spacingX * 2.0f);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted("API Key");
    ImGui::SameLine(startX + labelW);
    ImGui::SetNextItemWidth(inputW);
    const ImGuiInputTextFlags keyFlags =
        m_sysShowGeminiApiKey ? ImGuiInputTextFlags_None : ImGuiInputTextFlags_Password;
    if (ImGui::InputText("##sys_gemini_api_key", m_sysGeminiApiKeyBuf,
                         sizeof(m_sysGeminiApiKeyBuf), keyFlags))
    {
        m_sysAiProviderNotice.clear();
        m_sysAiProviderError.clear();
    }
    const bool deactivatedSave = ImGui::IsItemDeactivatedAfterEdit();

    ImGui::SameLine();
    if (ImGui::Button(toggleLbl, ImVec2(toggleW, 0.0f)))
    {
        m_sysShowGeminiApiKey = !m_sysShowGeminiApiKey;
    }
    ImGui::SameLine();
    const bool clickSave = ImGui::Button("Save", ImVec2(saveW, 0.0f));
    if (clickSave || deactivatedSave)
    {
        EditorAiLocalConfig freshCfg;
        std::string loadErr;
        LoadEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), freshCfg, loadErr);
        freshCfg.geminiApiKey = m_sysGeminiApiKeyBuf;
        std::string saveErr;
        if (SaveEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), freshCfg, saveErr))
        {
            m_sysGeminiApiKeySaved = freshCfg.geminiApiKey;
            m_sysAiProviderError.clear();
            m_sysAiProviderNotice =
                freshCfg.geminiApiKey.empty() ? "Cleared saved API key" : "Saved locally";
            if (m_aiDialog)
            {
                m_aiDialog->localConfig.geminiApiKey = freshCfg.geminiApiKey;
                m_aiDialog->errorMessage.clear();
            }
        }
        else
        {
            m_sysAiProviderError = saveErr;
            m_sysAiProviderNotice.clear();
        }
    }

    ImGui::SetCursorPosX(startX + labelW);
    ImGui::PushTextWrapPos(startX + availW);
    EditorAiLocalConfig envCfg;
    envCfg.geminiApiKey = m_sysGeminiApiKeySaved;
    if (!m_sysAiProviderError.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.35f, 1.0f));
        ImGui::TextUnformatted(m_sysAiProviderError.c_str());
        ImGui::PopStyleColor();
    }
    else if (!m_sysAiProviderNotice.empty())
    {
        ImGui::TextDisabled("%s (%s)", m_sysAiProviderNotice.c_str(),
                            DefaultEditorAiLocalConfigPath().string().c_str());
    }
    else if (m_sysGeminiApiKeySaved.empty() && !ResolveEffectiveGeminiApiKey(envCfg).empty())
    {
        ImGui::TextDisabled("Using GEMINI_API_KEY environment variable.");
    }
    else
    {
        ImGui::TextDisabled("Stored only in your local user config.");
    }
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
}
