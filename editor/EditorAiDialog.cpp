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
#include <cctype>
#include <chrono>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <functional>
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

enum class PbrMapSource : uint8_t
{
    None = 0,
    LocalGguf = 1,
    DerivedFromHeight = 2,
    SynthesizedLocal = 3,
    CloudGemini = 4,
};

struct CachedBilateralField
{
    std::vector<float> values;
    float smooth = -1.0f;
    bool wrapX = true;
    bool wrapY = true;
    bool valid = false;
};

struct AiRefCandidate
{
    std::string name;
    bool hasAuthored = false;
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
    uint32_t rawHeightW = 0;
    uint32_t rawHeightH = 0;
    CachedBilateralField heightSmoothCache;
    CachedBilateralField normalSmoothCache;
    std::vector<uint8_t> rawColorRgba;
    std::vector<uint8_t> cloudNormalRgba;
    uint32_t cloudNormalW = 0;
    uint32_t cloudNormalH = 0;
    std::vector<uint8_t> cloudGlossRgba;
    uint32_t cloudGlossW = 0;
    uint32_t cloudGlossH = 0;
    std::vector<uint8_t> finalHeightRgba;
    std::vector<uint8_t> finalNormalRgba;
    std::vector<uint8_t> finalGlossRgba;
    std::vector<uint8_t> finalRgba;
    std::vector<uint8_t> displayPreviewRgba;
    uint32_t displayPreviewWidth = 0;
    uint32_t displayPreviewHeight = 0;
    QrMaterial resultPreviewMat = QR_NO_MATERIAL;

    PbrMapSource heightSource = PbrMapSource::None;
    PbrMapSource normalSource = PbrMapSource::None;
    PbrMapSource glossSource = PbrMapSource::None;

    uint8_t generatedCardinalMask = 0;
    std::array<EditorAiStripOutput, 4> refStrips;
    EditorAiToneCalibration heightCalib;
    EditorAiToneCalibration normalCalib;
    EditorAiToneCalibration glossCalib;
    bool matchRefTone = true;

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
    bool pbrGenerateHeight = true;
    bool pbrGenerateNormals = true;
    bool pbrGenerateGloss = true;
    bool generatedWithoutReference = false;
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

    std::vector<AiRefCandidate> refCandidates;
    char refFilterBuf[64] = {};
    std::vector<std::string> recentAppliedMaterials;
    std::array<std::string, 9> neighborNames;
    std::array<EditorAiRefTextureBuffers, 9> neighborBuffers;
    std::array<QrMaterial, 9> neighborThumbMats{ {
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
        QR_NO_MATERIAL,
    } };
    std::vector<std::string> styleRefNames;
    std::vector<EditorAiRefTextureBuffers> styleRefBuffers;
    std::vector<QrMaterial> styleRefThumbMats;
    bool bridgeCenterFromNeighbors = false;
    bool showSeamPreview3x3 = false;
    int pickerSlot = -1;
    bool refDirty = false;

    EditorAiLocalConfig localConfig;
    std::string configStatus;
    char promptBuf[2048] = {};
    char heightPromptBuf[2048] = {};
    char normalPromptBuf[2048] = {};
    char glossPromptBuf[2048] = {};
    int32_t selectedPreset = 0;
    EditorAiTextureStyle textureStyle = EditorAiTextureStyle::Realism;
    bool useReference = true;
    bool openResetConfirmModal = false;
    bool resetScrollOnOpen = true;

    int activeTab = kTabPbrFusion;
    int pendingSelectTab = -1;
    std::array<AiTabData, kTabCount> tabs;

    int workerTargetTab = kTabPbrFusion;
    EditorAiProvider workerProvider = EditorAiProvider::LocalGguf;
    bool workerUsedReference = true;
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
    EditorAiBatchResult workerOutput;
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

bool TabSupportsReferenceToggle(int tabIdx)
{
    return tabIdx == kTabUpscale;
}

bool CanDisableReferenceForTab(const EditorAiDialogState &state, int tabIdx)
{
    return TabSupportsReferenceToggle(tabIdx) &&
           EditorAiProviderSupportsGenerationWithoutReference(
               EffectiveProviderForTab(state, tabIdx));
}

bool IsTabGeneratingWithoutReference(const EditorAiDialogState &state, int tabIdx)
{
    return CanDisableReferenceForTab(state, tabIdx) && !state.useReference;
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
                                 uint32_t texH, float smooth, bool wrapX, bool wrapY,
                                 CachedBilateralField &cache)
{
    if (cache.valid && cache.values.size() == rawHeight.size() && cache.smooth == smooth &&
        cache.wrapX == wrapX && cache.wrapY == wrapY)
    {
        return;
    }
    ApplyEditorHeightBilateralSmoothAxes(rawHeight, texW, texH, smooth, wrapX, wrapY,
                                         cache.values);
    cache.smooth = smooth;
    cache.wrapX = wrapX;
    cache.wrapY = wrapY;
    cache.valid = true;
}

struct PbrCalibSpec
{
    float smooth = 0.0f;
    float intensityBlend = 0.0f;
    bool invert = false;
    EditorAiToneParams tone;
};

struct PbrGlossSourceBuffers
{
    std::vector<uint8_t> localTarget;
    std::array<std::vector<uint8_t>, 4> localStrips;
    const std::vector<uint8_t> *target = nullptr;
    std::array<const std::vector<uint8_t> *, 4> strips{};
};

struct PbrHeightBuildInput
{
    uint32_t texW = 0;
    uint32_t texH = 0;
    bool wrapX = true;
    bool wrapY = true;
    float intensityBlend = 0.0f;
    bool invert = false;
    EditorAiToneParams tone;
    bool applyCalib = false;
    bool emitRgba = true;
    const EditorAiToneCalibration &calib;
};

void DestroyRefThumbMaterials(QrInstance instance, EditorAiDialogState &state)
{
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter)
        {
            DestroyDialogMaterial(instance, state.deferredDestroyMaterials,
                                  state.neighborThumbMats[size_t(cell)]);
        }
    }
    for (QrMaterial &mat : state.styleRefThumbMats)
    {
        DestroyDialogMaterial(instance, state.deferredDestroyMaterials, mat);
    }
    state.styleRefThumbMats.clear();
}

bool HasAnyNeighborDiffuse(const EditorAiDialogState &state)
{
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter && state.neighborBuffers[size_t(cell)].HasDiffuse())
        {
            return true;
        }
    }
    return false;
}

bool HasAnyCardinalNeighborDiffuse(const EditorAiDialogState &state)
{
    static constexpr int kCards[4] = { kEditorAiGridLeft, kEditorAiGridRight,
                                       kEditorAiGridTop, kEditorAiGridBottom };
    for (int cell : kCards)
    {
        if (state.neighborBuffers[size_t(cell)].HasDiffuse())
        {
            return true;
        }
    }
    return false;
}

bool HasAnyAssignedRefName(const EditorAiDialogState &state)
{
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter && !state.neighborNames[size_t(cell)].empty())
        {
            return true;
        }
    }
    return !state.styleRefNames.empty();
}

QrMaterial CreateThumb64Material(QrInstance instance, const std::vector<uint8_t> &rgba,
                                   uint32_t w, uint32_t h)
{
    if (w == 0u || h == 0u || rgba.size() != size_t(w) * size_t(h) * 4u)
    {
        return QR_NO_MATERIAL;
    }
    if (w <= 64u && h <= 64u)
    {
        return CreatePreviewMaterialFromRgba(instance, w, h, rgba);
    }
    std::vector<uint8_t> smallRgba;
    ResizeEditorRgbaBilinear(rgba, w, h, 64u, 64u, smallRgba);
    return CreatePreviewMaterialFromRgba(instance, 64u, 64u, smallRgba);
}

const EditorAiRefTextureBuffers *FindFallbackHeightRef(const EditorAiDialogState &state)
{
    static constexpr int kOrder[8] = {
        kEditorAiGridLeft,    kEditorAiGridRight,    kEditorAiGridTop,      kEditorAiGridBottom,
        kEditorAiGridTopLeft, kEditorAiGridTopRight, kEditorAiGridBottomLeft, kEditorAiGridBottomRight,
    };
    for (int cell : kOrder)
    {
        if (state.neighborBuffers[size_t(cell)].HasHeight())
        {
            return &state.neighborBuffers[size_t(cell)];
        }
    }
    for (const EditorAiRefTextureBuffers &s : state.styleRefBuffers)
    {
        if (s.HasHeight())
        {
            return &s;
        }
    }
    return nullptr;
}

const EditorAiRefTextureBuffers *FindFallbackGlossRef(const EditorAiDialogState &state)
{
    static constexpr int kOrder[8] = {
        kEditorAiGridLeft,    kEditorAiGridRight,    kEditorAiGridTop,      kEditorAiGridBottom,
        kEditorAiGridTopLeft, kEditorAiGridTopRight, kEditorAiGridBottomLeft, kEditorAiGridBottomRight,
    };
    for (int cell : kOrder)
    {
        if (state.neighborBuffers[size_t(cell)].HasGloss())
        {
            return &state.neighborBuffers[size_t(cell)];
        }
    }
    for (const EditorAiRefTextureBuffers &s : state.styleRefBuffers)
    {
        if (s.HasGloss())
        {
            return &s;
        }
    }
    return nullptr;
}

bool IsValidStripOutput(const EditorAiStripOutput &st)
{
    return st.present && st.edge != EditorAiReferenceEdge::None && st.gridCell >= 0 &&
           st.gridCell < 9 && st.width > 0u && st.height > 0u &&
           st.heightField.size() == size_t(st.width) * size_t(st.height);
}

struct HeightCalibWorkspace
{
    std::array<std::vector<float>, 4> preds;
    std::array<std::vector<float>, 4> refs;
    std::vector<EditorAiCalibrationSamplePair> pairs;
};

struct CalibWrapAxes
{
    bool x = false;
    bool y = false;
};

void BuildOneStitchedHeightCalibPair(const EditorAiDialogState &state, const AiTabData &tab,
                                     size_t k, const PbrCalibSpec &spec, CalibWrapAxes wrap,
                                     HeightCalibWorkspace &ws)
{
    const EditorAiStripOutput &st = tab.refStrips[k];
    if (!IsValidStripOutput(st))
    {
        return;
    }
    const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(st.gridCell)];
    if (!nb.HasHeight())
    {
        return;
    }
    const float uvRect[4] = { st.cropU0, st.cropV0, st.cropU1, st.cropV1 };
    ExtractEditorSubRectHeight01(nb.heightRgba, nb.heightWidth, nb.heightHeight, uvRect,
                                 st.width, st.height, ws.refs[k]);
    std::vector<float> procStrip;
    ApplyEditorHeightBilateralSmoothAxes(st.heightField, st.width, st.height, spec.smooth, wrap.x,
                                         wrap.y, procStrip);
    if (spec.intensityBlend > 1e-4f && nb.HasDiffuse())
    {
        std::vector<uint8_t> refStripDiffuse;
        ExtractEditorSubRectRgba(nb.diffuseRgba, nb.diffuseWidth, nb.diffuseHeight, uvRect,
                                 st.width, st.height, refStripDiffuse);
        std::vector<float> blendedStrip;
        ApplyEditorHeightIntensityBlendConfigured(procStrip, refStripDiffuse, st.width, st.height,
                                                  { spec.intensityBlend, wrap.x, wrap.y, true },
                                                  blendedStrip);
        if (!blendedStrip.empty())
        {
            procStrip = std::move(blendedStrip);
        }
    }
    std::vector<uint8_t> dummyRgba;
    BuildEditorAdjustedHeightFieldAndRgba(procStrip, st.width, st.height, spec.invert, spec.tone,
                                          ws.preds[k], dummyRgba);
    ws.pairs.push_back({ &ws.preds[k], &ws.refs[k], st.width, st.height, st.edge });
}

EditorAiToneCalibration FitPbrHeightCalibForTarget(const EditorAiDialogState &state,
                                                   const AiTabData &tab, const PbrCalibSpec &spec,
                                                   const std::vector<float> &targetSmoothed,
                                                   const std::vector<uint8_t> &srcDiffuse)
{
    CalibWrapAxes wrap;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrap.x, wrap.y);

    HeightCalibWorkspace ws;
    ws.pairs.reserve(4u);
    for (size_t k = 0u; k < 4u; k++)
    {
        BuildOneStitchedHeightCalibPair(state, tab, k, spec, wrap, ws);
    }
    if (!ws.pairs.empty())
    {
        return FitEditorMultiStripCalibration(ws.pairs);
    }

    const EditorAiRefTextureBuffers *fb = FindFallbackHeightRef(state);
    if (fb == nullptr || targetSmoothed.empty() || tab.rawTexW == 0u || tab.rawTexH == 0u)
    {
        return {};
    }
    std::vector<float> procTarget;
    ApplyEditorHeightIntensityBlendConfigured(
        targetSmoothed, srcDiffuse, tab.rawTexW, tab.rawTexH,
        { spec.intensityBlend, tab.pbrSeamless, tab.pbrSeamless, true }, procTarget);
    std::vector<float> adjTarget;
    std::vector<uint8_t> dummyRgba;
    BuildEditorAdjustedHeightFieldAndRgba(procTarget, tab.rawTexW, tab.rawTexH, spec.invert,
                                          spec.tone, adjTarget, dummyRgba);
    const float fullUv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    std::vector<float> savedFull;
    ExtractEditorSubRectHeight01(fb->heightRgba, fb->heightWidth, fb->heightHeight, fullUv,
                                 fb->heightWidth, fb->heightHeight, savedFull);
    return FitEditorScalarCalibration(adjTarget, savedFull, 0u, 0u, EditorAiReferenceEdge::None);
}

void SynthesizeLocalGlossWithActiveStrips(const EditorAiDialogState &state, const AiTabData &tab,
                                          const std::vector<uint8_t> &srcDiffuse,
                                          PbrGlossSourceBuffers &out)
{
    std::array<std::vector<uint8_t>, 4> stripDiffuses;
    std::vector<size_t> activeCardIndices;
    for (size_t k = 0u; k < 4u; k++)
    {
        const EditorAiStripOutput &st = tab.refStrips[k];
        if (!IsValidStripOutput(st) || !state.neighborBuffers[size_t(st.gridCell)].HasDiffuse())
        {
            continue;
        }
        const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(st.gridCell)];
        const float uvRect[4] = { st.cropU0, st.cropV0, st.cropU1, st.cropV1 };
        ExtractEditorSubRectRgba(nb.diffuseRgba, nb.diffuseWidth, nb.diffuseHeight, uvRect,
                                 st.width, st.height, stripDiffuses[k]);
        activeCardIndices.push_back(k);
    }
    if (activeCardIndices.empty())
    {
        SynthesizeEditorGlossFromDiffuseAndHeight(srcDiffuse, tab.rawHeight, tab.rawTexW,
                                                  tab.rawTexH, out.localTarget);
        out.target = &out.localTarget;
        return;
    }

    std::vector<EditorAiGlossStripSlice> slices;
    slices.reserve(activeCardIndices.size());
    for (size_t k : activeCardIndices)
    {
        const EditorAiStripOutput &st = tab.refStrips[k];
        slices.push_back({ &stripDiffuses[k], &st.heightField, st.width, st.height });
    }
    std::vector<std::vector<uint8_t>> groupGlosses;
    SynthesizeEditorGlossGroupFromDiffuseAndHeight(
        { &srcDiffuse, &tab.rawHeight, tab.rawTexW, tab.rawTexH }, slices, out.localTarget,
        groupGlosses);
    out.target = &out.localTarget;
    for (size_t idx = 0u; idx < activeCardIndices.size() && idx < groupGlosses.size(); idx++)
    {
        const size_t k = activeCardIndices[idx];
        out.localStrips[k] = std::move(groupGlosses[idx]);
        out.strips[k] = &out.localStrips[k];
    }
}

void PopulatePbrGlossSourceBuffers(const EditorAiDialogState &state, const AiTabData &tab,
                                   const std::vector<uint8_t> &srcDiffuse,
                                   PbrGlossSourceBuffers &out)
{
    const uint32_t texW = tab.rawTexW;
    const uint32_t texH = tab.rawTexH;
    const size_t pixels = size_t(texW) * size_t(texH);
    const bool hasCloudGloss = (tab.cloudGlossW == texW && tab.cloudGlossH == texH &&
                                tab.cloudGlossRgba.size() == pixels * 4u);
    if (hasCloudGloss)
    {
        out.target = &tab.cloudGlossRgba;
        for (size_t k = 0u; k < 4u; k++)
        {
            const EditorAiStripOutput &st = tab.refStrips[k];
            if (st.present && st.width > 0u && st.height > 0u &&
                st.colorRgba.size() == size_t(st.width) * size_t(st.height) * 4u)
            {
                out.strips[k] = &st.colorRgba;
            }
        }
        return;
    }
    if (tab.rawHeight.size() == pixels && srcDiffuse.size() == pixels * 4u)
    {
        SynthesizeLocalGlossWithActiveStrips(state, tab, srcDiffuse, out);
    }
}

void RecomputePbrGlossCalibration(const EditorAiDialogState &state, AiTabData &tab,
                                  const std::vector<uint8_t> &srcDiffuse)
{
    tab.glossCalib = {};
    if (tab.rawTexW == 0u || tab.rawTexH == 0u)
    {
        return;
    }
    const uint32_t texW = tab.rawTexW;
    const uint32_t texH = tab.rawTexH;
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrapX, wrapY);

    PbrGlossSourceBuffers sources;
    PopulatePbrGlossSourceBuffers(state, tab, srcDiffuse, sources);

    std::array<std::vector<float>, 4> preds;
    std::array<std::vector<float>, 4> refs;
    std::vector<EditorAiCalibrationSamplePair> pairs;
    pairs.reserve(4u);
    for (size_t k = 0u; k < 4u; k++)
    {
        const EditorAiStripOutput &st = tab.refStrips[k];
        if (!st.present || st.gridCell < 0 || st.gridCell >= 9 || sources.strips[k] == nullptr ||
            sources.strips[k]->empty())
        {
            continue;
        }
        const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(st.gridCell)];
        if (!nb.HasGloss())
        {
            continue;
        }
        const float uvRect[4] = { st.cropU0, st.cropV0, st.cropU1, st.cropV1 };
        ExtractEditorSubRectHeight01(nb.glossRgba, nb.glossWidth, nb.glossHeight, uvRect, st.width,
                                     st.height, refs[k]);
        std::vector<uint8_t> procRefRgba;
        ApplyEditorGlossPostProcessAxes(*sources.strips[k], st.width, st.height, wrapX, wrapY,
                                        tab.pbrGloss, procRefRgba);
        ExtractEditorHeightFromRgba(procRefRgba, st.width, st.height, st.width, st.height,
                                    preds[k]);
        pairs.push_back({ &preds[k], &refs[k], st.width, st.height, st.edge });
    }
    if (!pairs.empty())
    {
        tab.glossCalib = FitEditorMultiStripCalibration(pairs);
        return;
    }

    const EditorAiRefTextureBuffers *fb = FindFallbackGlossRef(state);
    if (fb != nullptr && sources.target != nullptr && !sources.target->empty())
    {
        const float fullUv[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
        std::vector<float> savedFull;
        ExtractEditorSubRectHeight01(fb->glossRgba, fb->glossWidth, fb->glossHeight, fullUv,
                                     fb->glossWidth, fb->glossHeight, savedFull);
        std::vector<uint8_t> procRgba;
        ApplyEditorGlossPostProcessAxes(*sources.target, texW, texH, wrapX, wrapY, tab.pbrGloss,
                                        procRgba);
        std::vector<float> procField;
        ExtractEditorHeightFromRgba(procRgba, texW, texH, texW, texH, procField);
        tab.glossCalib = FitEditorScalarCalibration(procField, savedFull, 0u, 0u,
                                                    EditorAiReferenceEdge::None);
    }
}

void RecomputePbrReferenceCalibrations(const EditorAiDialogState &state, AiTabData &tab,
                                       const std::vector<uint8_t> &srcDiffuse, bool glossOnly)
{
    if (!glossOnly)
    {
        tab.heightCalib = {};
        tab.normalCalib = {};
    }
    tab.glossCalib = {};
    if (!HasAnyAssignedRefName(state) || tab.rawTexW == 0u || tab.rawTexH == 0u)
    {
        return;
    }

    const uint32_t texW = tab.rawTexW;
    const uint32_t texH = tab.rawTexH;
    const size_t pixels = size_t(texW) * size_t(texH);
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrapX, wrapY);

    if (!glossOnly && tab.rawHeight.size() == pixels)
    {
        EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrHeight.smooth, wrapX, wrapY,
                                    tab.heightSmoothCache);
        const PbrCalibSpec hSpec{ tab.pbrHeight.smooth, tab.pbrHeight.intensityBlend,
                                  tab.pbrHeight.invert, tab.pbrHeight.tone };
        tab.heightCalib = FitPbrHeightCalibForTarget(state, tab, hSpec,
                                                     tab.heightSmoothCache.values, srcDiffuse);

        EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrNormal.smooth, wrapX, wrapY,
                                    tab.normalSmoothCache);
        const PbrCalibSpec nSpec{ tab.pbrNormal.smooth, tab.pbrNormal.intensityBlend,
                                  tab.pbrNormal.invert, tab.pbrNormal.tone };
        tab.normalCalib = FitPbrHeightCalibForTarget(state, tab, nSpec,
                                                     tab.normalSmoothCache.values, srcDiffuse);
    }
    RecomputePbrGlossCalibration(state, tab, srcDiffuse);
}

void RecomputePbrReferenceCalibrationsForState(EditorAiDialogState &state, bool glossOnly = false)
{
    AiTabData &tab = state.tabs[size_t(kTabPbrFusion)];
    if (tab.rawTexW == 0u || tab.rawTexH == 0u)
    {
        return;
    }
    SelectedSourceInfo srcInfo;
    const std::vector<uint8_t> &rawSrc = SelectTabSourceDiffuse(state, kTabPbrFusion, srcInfo);
    std::vector<uint8_t> resizedSrc;
    const std::vector<uint8_t> *srcPtr = &rawSrc;
    if (srcInfo.width != tab.rawTexW || srcInfo.height != tab.rawTexH)
    {
        ResizeEditorRgbaBilinear(rawSrc, srcInfo.width, srcInfo.height, tab.rawTexW, tab.rawTexH,
                                 resizedSrc);
        srcPtr = &resizedSrc;
    }
    RecomputePbrReferenceCalibrations(state, tab, *srcPtr, glossOnly);
}

void FillOneNormalBorderFromGridOrStrip(const EditorAiDialogState &state, const AiTabData &tab,
                                        size_t k, uint32_t borderLen, bool &outHas,
                                        std::vector<float> &outBorder)
{
    static constexpr int kCardCells[4] = { kEditorAiGridLeft, kEditorAiGridRight,
                                           kEditorAiGridTop, kEditorAiGridBottom };
    static constexpr EditorAiReferenceEdge kCardEdges[4] = {
        EditorAiReferenceEdge::Left, EditorAiReferenceEdge::Right,
        EditorAiReferenceEdge::Top, EditorAiReferenceEdge::Bottom
    };
    outHas = false;
    outBorder.clear();
    const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(kCardCells[k])];
    if (nb.HasHeight())
    {
        ExtractEditorRefSeamBorderHeight(nb.heightRgba, nb.heightWidth, nb.heightHeight,
                                         kCardEdges[k], borderLen, outBorder);
        outHas = (outBorder.size() == borderLen);
        return;
    }
    const EditorAiStripOutput &st = tab.refStrips[k];
    if (!IsValidStripOutput(st))
    {
        return;
    }
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrapX, wrapY);
    std::vector<float> smoothed;
    ApplyEditorHeightBilateralSmoothAxes(st.heightField, st.width, st.height, tab.pbrNormal.smooth,
                                         wrapX, wrapY, smoothed);
    std::vector<float> adjStrip;
    std::vector<uint8_t> dummyRgba;
    BuildEditorAdjustedHeightFieldAndRgba(smoothed, st.width, st.height, tab.pbrNormal.invert,
                                          tab.pbrNormal.tone, adjStrip, dummyRgba);
    if (tab.matchRefTone && tab.normalCalib.valid)
    {
        ApplyEditorToneCalibrationToField(tab.normalCalib, adjStrip);
    }
    ExtractEditorRefStripSeamBorderHeight(adjStrip, st.width, st.height, st.edge, outBorder);
    outHas = (outBorder.size() == borderLen);
    if (!outHas)
    {
        outBorder.clear();
    }
}

void ExtractCornerTouchingHeight(const EditorAiRefTextureBuffers &nb, int cornerCell, bool &outHas,
                                 float &outVal)
{
    outHas = false;
    outVal = 0.0f;
    if (!nb.HasHeight())
    {
        return;
    }
    const uint32_t sx = (cornerCell == kEditorAiGridTopLeft ||
                         cornerCell == kEditorAiGridBottomLeft)
                            ? (nb.heightWidth - 1u)
                            : 0u;
    const uint32_t sy = (cornerCell == kEditorAiGridTopLeft ||
                         cornerCell == kEditorAiGridTopRight)
                            ? (nb.heightHeight - 1u)
                            : 0u;
    const uint8_t *p = nb.heightRgba.data() + (size_t(sy) * nb.heightWidth + sx) * 4u;
    outVal = (0.2126f * float(p[0]) + 0.7152f * float(p[1]) + 0.0722f * float(p[2])) / 255.0f;
    outHas = true;
}

void PopulateSeamRefBordersForNormals(const EditorAiDialogState &state, const AiTabData &tab,
                                      uint32_t texW, uint32_t texH,
                                      EditorAiSeamBorders &outBorders)
{
    outBorders = {};
    FillOneNormalBorderFromGridOrStrip(state, tab, 0u, texH, outBorders.hasLeft, outBorders.left);
    FillOneNormalBorderFromGridOrStrip(state, tab, 1u, texH, outBorders.hasRight, outBorders.right);
    FillOneNormalBorderFromGridOrStrip(state, tab, 2u, texW, outBorders.hasTop, outBorders.top);
    FillOneNormalBorderFromGridOrStrip(state, tab, 3u, texW, outBorders.hasBottom,
                                       outBorders.bottom);
    ExtractCornerTouchingHeight(state.neighborBuffers[kEditorAiGridTopLeft],
                                kEditorAiGridTopLeft, outBorders.hasCornerTL, outBorders.cornerTL);
    ExtractCornerTouchingHeight(state.neighborBuffers[kEditorAiGridTopRight],
                                kEditorAiGridTopRight, outBorders.hasCornerTR, outBorders.cornerTR);
    ExtractCornerTouchingHeight(state.neighborBuffers[kEditorAiGridBottomLeft],
                                kEditorAiGridBottomLeft, outBorders.hasCornerBL,
                                outBorders.cornerBL);
    ExtractCornerTouchingHeight(state.neighborBuffers[kEditorAiGridBottomRight],
                                kEditorAiGridBottomRight, outBorders.hasCornerBR,
                                outBorders.cornerBR);
}

void BuildCalibratedPbrHeightField(const std::vector<float> &smoothed,
                                   const std::vector<uint8_t> &srcDiffuse,
                                   const PbrHeightBuildInput &in, std::vector<float> &outField,
                                   std::vector<uint8_t> &outRgba)
{
    std::vector<float> blended;
    ApplyEditorHeightIntensityBlendConfigured(
        smoothed, srcDiffuse, in.texW, in.texH,
        { in.intensityBlend, in.wrapX, in.wrapY, in.applyCalib }, blended);
    BuildEditorAdjustedHeightFieldAndRgba(blended, in.texW, in.texH, in.invert, in.tone, outField,
                                          outRgba);
    if (in.applyCalib)
    {
        ApplyEditorToneCalibrationToField(in.calib, outField);
        if (in.emitRgba)
        {
            BuildEditorHeightPreviewRgba(outField, in.texW, in.texH, false, outRgba);
        }
    }
}

void BuildPbrFusionHeightAndNormals(const EditorAiDialogState &state, uint32_t texW, uint32_t texH,
                                    const std::vector<uint8_t> &srcDiffuse, AiTabData &tab)
{
    const size_t pixels = size_t(texW) * size_t(texH);
    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrapX, wrapY);

    const bool hasRawHeight = (tab.rawHeight.size() == pixels && pixels > 0u);
    if (hasRawHeight)
    {
        EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrHeight.smooth, wrapX, wrapY,
                                    tab.heightSmoothCache);
        std::vector<float> adjHeight;
        const PbrHeightBuildInput hIn{
            texW,
            texH,
            wrapX,
            wrapY,
            tab.pbrHeight.intensityBlend,
            tab.pbrHeight.invert,
            tab.pbrHeight.tone,
            tab.matchRefTone && tab.heightCalib.valid,
            true,
            tab.heightCalib,
        };
        BuildCalibratedPbrHeightField(tab.heightSmoothCache.values, srcDiffuse, hIn, adjHeight,
                                      tab.finalHeightRgba);
    }
    else
    {
        tab.finalHeightRgba.clear();
        tab.heightSource = PbrMapSource::None;
    }

    const bool hasCloudNormal = (tab.cloudNormalW == texW && tab.cloudNormalH == texH &&
                                 tab.cloudNormalRgba.size() == pixels * 4u && pixels > 0u);
    if (hasCloudNormal)
    {
        ApplyEditorNormalPostProcessAxes(
            { tab.cloudNormalRgba, texW, texH, &srcDiffuse, wrapX, wrapY, tab.pbrNormal },
            tab.finalNormalRgba);
        tab.normalSource = PbrMapSource::CloudGemini;
        return;
    }

    if (!hasRawHeight)
    {
        tab.finalNormalRgba.clear();
        tab.normalSource = PbrMapSource::None;
        return;
    }

    EnsureCachedBilateralSmooth(tab.rawHeight, texW, texH, tab.pbrNormal.smooth, wrapX, wrapY,
                                tab.normalSmoothCache);
    std::vector<float> normAdjHeight;
    std::vector<uint8_t> normHeightRgba;
    const PbrHeightBuildInput nIn{
        texW,
        texH,
        wrapX,
        wrapY,
        tab.pbrNormal.intensityBlend,
        tab.pbrNormal.invert,
        tab.pbrNormal.tone,
        tab.matchRefTone && tab.normalCalib.valid,
        false,
        tab.normalCalib,
    };
    BuildCalibratedPbrHeightField(tab.normalSmoothCache.values, srcDiffuse, nIn, normAdjHeight,
                                  normHeightRgba);
    EditorAiNormalParams normCfg{
        tab.pbrNormal.strength, tab.pbrNormal.microDetail, false, tab.pbrNormal.invertY,
        tab.pbrSeamless,        EditorAiReferenceEdge::None, {}, {},
    };
    PopulateSeamRefBordersForNormals(state, tab, texW, texH, normCfg.seamBorders);
    BuildEditorNormalMapFromHeight(normAdjHeight, texW, texH, &srcDiffuse, normCfg,
                                   tab.finalNormalRgba);
    tab.normalSource = PbrMapSource::DerivedFromHeight;
}

void BuildPbrFusionGlossRgba(const EditorAiDialogState &state, uint32_t texW, uint32_t texH,
                             const std::vector<uint8_t> &srcDiffuse, AiTabData &tab)
{
    const size_t pixels = size_t(texW) * size_t(texH);
    const bool hasCloudGloss = (tab.cloudGlossW == texW && tab.cloudGlossH == texH &&
                                tab.cloudGlossRgba.size() == pixels * 4u && pixels > 0u);
    PbrGlossSourceBuffers sources;
    PopulatePbrGlossSourceBuffers(state, tab, srcDiffuse, sources);
    if (sources.target == nullptr)
    {
        tab.finalGlossRgba.clear();
        tab.glossSource = PbrMapSource::None;
        return;
    }

    bool wrapX = false;
    bool wrapY = false;
    ResolveEditorAiSeamlessAxesMask(tab.pbrSeamless, tab.generatedCardinalMask, wrapX, wrapY);
    ApplyEditorGlossPostProcessAxes(*sources.target, texW, texH, wrapX, wrapY, tab.pbrGloss,
                                    tab.finalGlossRgba);
    if (tab.matchRefTone && tab.glossCalib.valid && !tab.finalGlossRgba.empty())
    {
        std::vector<float> glossField;
        ExtractEditorHeightFromRgba(tab.finalGlossRgba, texW, texH, texW, texH, glossField);
        ApplyEditorToneCalibrationToField(tab.glossCalib, glossField);
        BuildEditorHeightPreviewRgba(glossField, texW, texH, false, tab.finalGlossRgba);
    }
    tab.glossSource = hasCloudGloss ? PbrMapSource::CloudGemini : PbrMapSource::SynthesizedLocal;
}

void FinalizeDisplayPreviewAndGpuMat(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                    AiTabData &tab)
{
    tab.displayPreviewWidth = tab.resultWidth;
    tab.displayPreviewHeight = tab.resultHeight;
    const bool allow3x3 = state.showSeamPreview3x3 && HasAnyNeighborDiffuse(state) &&
                          ((tabIdx == kTabUpscale &&
                            (tab.viewMode == 0 || tab.generatedWithoutReference)) ||
                           tabIdx == kTabPbrFusion);
    if (allow3x3)
    {
        std::vector<uint8_t> seamRgba;
        uint32_t seamW = 0u;
        uint32_t seamH = 0u;
        const EditorAiMapKind kind =
            (tabIdx == kTabUpscale)
                ? EditorAiMapKind::Upscale
                : (tab.pbrTarget == kPbrTargetHeight
                       ? EditorAiMapKind::Height
                       : (tab.pbrTarget == kPbrTargetNormals ? EditorAiMapKind::Normals
                                                             : EditorAiMapKind::Gloss));
        if (BuildEditor3x3SeamPreviewRgba(
                { tab.finalRgba, tab.resultWidth, tab.resultHeight, state.neighborBuffers, kind },
                seamRgba, seamW, seamH))
        {
            tab.displayPreviewRgba = std::move(seamRgba);
            tab.displayPreviewWidth = seamW;
            tab.displayPreviewHeight = seamH;
        }
    }
    DestroyDialogMaterial(instance, state.deferredDestroyMaterials, tab.resultPreviewMat);
    tab.resultPreviewMat = CreatePreviewMaterialFromRgba(
        instance, tab.displayPreviewWidth, tab.displayPreviewHeight, tab.displayPreviewRgba);
}

void RebuildPbrFusionTabResult(const EditorAiDialogState &state, uint32_t texW, uint32_t texH,
                               const std::vector<uint8_t> &srcDiffuse, AiTabData &tab)
{
    BuildPbrFusionHeightAndNormals(state, texW, texH, srcDiffuse, tab);
    BuildPbrFusionGlossRgba(state, texW, texH, srcDiffuse, tab);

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

void RebuildUpscaleTabResult(QrInstance instance, EditorAiDialogState &state, AiTabData &tab)
{
    if (tab.generatedWithoutReference)
    {
        EditorAiUpscaleParams genParams = tab.upscaleParams;
        genParams.outputScale = 4;
        genParams.strength = 1.0f;
        const std::vector<uint8_t> emptyOrig;
        const EditorAiUpscaleInput in{
            emptyOrig, 0u, 0u, tab.rawColorRgba, tab.rawTexW, tab.rawTexH,
        };
        ApplyEditorUpscaleAdjustments(in, genParams, tab.finalRgba, tab.resultWidth,
                                      tab.resultHeight);
        tab.displayPreviewRgba = tab.finalRgba;
        FinalizeDisplayPreviewAndGpuMat(instance, state, kTabUpscale, tab);
        return;
    }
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
    FinalizeDisplayPreviewAndGpuMat(instance, state, kTabUpscale, tab);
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
        RebuildPbrFusionTabResult(state, texW, texH, *srcPtr, tab);
    }
    else
    {
        RebuildDelightOrEmissiveTabResult(tabIdx, texW, texH, *srcPtr, tab);
    }

    FinalizeDisplayPreviewAndGpuMat(instance, state, tabIdx, tab);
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
    outSaved.heightPrompt = state.heightPromptBuf;
    outSaved.normalPrompt = state.normalPromptBuf;
    outSaved.glossPrompt = state.glossPromptBuf;
    outSaved.presetId = presets[presetIdx].id;
    outSaved.textureStyle = state.textureStyle;
    outSaved.useReference = state.useReference;
    outSaved.upscale = state.tabs[kTabUpscale].upscaleParams;
    outSaved.delight = state.tabs[kTabDelight].delightParams;
    outSaved.delightUseUpscaled = state.tabs[kTabDelight].useUpscaledDiffuse;
    const AiTabData &pbr = state.tabs[kTabPbrFusion];
    outSaved.pbrSeamless = pbr.pbrSeamless;
    outSaved.pbrUseUpscaled = pbr.useUpscaledDiffuse;
    outSaved.pbrUseDelit = pbr.useDelitDiffuse;
    outSaved.pbrGenerateHeight = pbr.pbrGenerateHeight;
    outSaved.pbrGenerateNormals = pbr.pbrGenerateNormals;
    outSaved.pbrGenerateGloss = pbr.pbrGenerateGloss;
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
    std::snprintf(state.heightPromptBuf, sizeof(state.heightPromptBuf), "%s",
                  saved.heightPrompt.c_str());
    std::snprintf(state.normalPromptBuf, sizeof(state.normalPromptBuf), "%s",
                  saved.normalPrompt.c_str());
    std::snprintf(state.glossPromptBuf, sizeof(state.glossPromptBuf), "%s",
                  saved.glossPrompt.c_str());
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
    state.useReference = saved.useReference;
    state.tabs[kTabUpscale].upscaleParams = saved.upscale;
    state.tabs[kTabDelight].delightParams = saved.delight;
    state.tabs[kTabDelight].useUpscaledDiffuse = saved.delightUseUpscaled;
    AiTabData &pbr = state.tabs[kTabPbrFusion];
    pbr.pbrSeamless = saved.pbrSeamless;
    pbr.useUpscaledDiffuse = saved.pbrUseUpscaled;
    pbr.useDelitDiffuse = saved.pbrUseDelit;
    pbr.pbrGenerateHeight = saved.pbrGenerateHeight;
    pbr.pbrGenerateNormals = saved.pbrGenerateNormals;
    pbr.pbrGenerateGloss = saved.pbrGenerateGloss;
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

EditorAiInferenceRequest BuildBaseInferenceRequestForTab(EditorAiDialogState &state, int tabIdx,
                                                        EditorAiProvider provider,
                                                        const std::string &effectiveKey)
{
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    const bool effectiveUseRef = !IsTabGeneratingWithoutReference(state, tabIdx);
    SelectedSourceInfo srcInfo;
    EditorAiInferenceRequest req;
    req.provider = provider;
    req.backend = ActiveBackendForTab(state, tabIdx);
    req.mapKind = (tabIdx == kTabPbrFusion && provider == EditorAiProvider::LocalGguf)
                      ? EditorAiMapKind::Height
                      : TargetMapKindForTab(state, tabIdx);
    req.useReference = effectiveUseRef;
    state.workerUsedReference = effectiveUseRef;
    if (effectiveUseRef)
    {
        req.diffuseRgba = SelectTabSourceDiffuse(state, tabIdx, srcInfo);
        req.width = srcInfo.width;
        req.height = srcInfo.height;
    }
    else
    {
        req.diffuseRgba.clear();
        req.width = state.width;
        req.height = state.height;
    }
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
    if (TabSupportsCloudProvider(tabIdx))
    {
        req.neighborGrid = state.neighborBuffers;
        req.styleRefs = state.styleRefBuffers;
        req.bridgeCenterFromNeighbors =
            (tabIdx == kTabUpscale && effectiveUseRef && state.bridgeCenterFromNeighbors &&
             HasAnyCardinalNeighborDiffuse(state));
    }
    return req;
}

std::vector<EditorAiInferenceRequest> BuildPbrCloudBatchRequests(
    const EditorAiDialogState &state, const EditorAiInferenceRequest &baseReq)
{
    const AiTabData &pbr = state.tabs[kTabPbrFusion];
    std::vector<EditorAiInferenceRequest> out;
    auto pushPass = [&](bool enabled, EditorAiMapKind kind, const char *promptBuf, float preSmooth) {
        if (!enabled)
        {
            return;
        }
        EditorAiInferenceRequest pass = baseReq;
        pass.mapKind = kind;
        pass.mapPrompt = promptBuf;
        pass.preSmooth = preSmooth;
        out.push_back(std::move(pass));
    };
    pushPass(pbr.pbrGenerateHeight, EditorAiMapKind::Height, state.heightPromptBuf,
             pbr.pbrHeight.preSmooth);
    pushPass(pbr.pbrGenerateNormals, EditorAiMapKind::Normals, state.normalPromptBuf,
             pbr.pbrNormal.preSmooth);
    pushPass(pbr.pbrGenerateGloss, EditorAiMapKind::Gloss, state.glossPromptBuf,
             pbr.pbrGloss.preSmooth);
    return out;
}

void LaunchGenerationWorker(EditorAiDialogState &state)
{
    JoinAiWorkerIfRunning(state, true);
    JoinAiDownloadIfRunning(state, true);
    state.errorMessage.clear();

    const int tabIdx = state.activeTab;
    const EditorAiProvider provider = EffectiveProviderForTab(state, tabIdx);
    const std::string effectiveKey = ResolveEffectiveGeminiApiKey(state.localConfig);
    if (provider == EditorAiProvider::GeminiApi && effectiveKey.empty())
    {
        state.errorMessage =
            "Missing Gemini API key. Configure it in System -> AI Providers -> Google Gemini (or set GEMINI_API_KEY).";
        return;
    }

    PersistDialogParamsQuietly(state);
    EditorAiInferenceRequest baseReq =
        BuildBaseInferenceRequestForTab(state, tabIdx, provider, effectiveKey);
    std::vector<EditorAiInferenceRequest> batchReqs;
    if (tabIdx == kTabPbrFusion && provider == EditorAiProvider::GeminiApi)
    {
        batchReqs = BuildPbrCloudBatchRequests(state, baseReq);
        if (batchReqs.empty())
        {
            state.errorMessage = "Select at least one map (Height, Normals, or Gloss) to generate.";
            return;
        }
    }
    else
    {
        batchReqs.push_back(std::move(baseReq));
    }

    {
        std::lock_guard<std::mutex> lock(state.progressMutex);
        state.progressPercent = 0;
        state.progressStage = (provider == EditorAiProvider::GeminiApi) ? "Preparing Gemini API..."
                                                                        : "Starting AI worker...";
    }

    EditorAiProgressCallback progressCb = [&state](int32_t pct, const std::string &stage) {
        std::lock_guard<std::mutex> lock(state.progressMutex);
        state.progressPercent = std::clamp(pct, 0, 100);
        state.progressStage = stage;
    };

    state.workerTargetTab = tabIdx;
    state.workerProvider = provider;
    state.generating = true;
    state.cancelRequested.store(false, std::memory_order_relaxed);
    state.workerDone.store(false, std::memory_order_relaxed);
    state.generateStart = std::chrono::steady_clock::now();

    state.workerThread = std::thread(
        [&state, batchReqs = std::move(batchReqs), progressCb = std::move(progressCb)]() {
            EditorAiBatchResult res =
                RunEditorAiInferenceBatch(batchReqs, progressCb, &state.cancelRequested);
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
        ImGui::CalcTextSize("Texture Prompt").x,
        ImGui::CalcTextSize("Normals Prompt").x,
        ImGui::CalcTextSize("Preview / Apply").x,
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

bool DrawWrappedRadioRow(const char *const *labels, int32_t count, float maxRowW, int32_t &value,
                         float wrapStartX = -1.0f)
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
            if (i > 0 && wrapStartX >= 0.0f)
            {
                ImGui::SetCursorPosX(wrapStartX);
            }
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
    const bool canDisableRef = CanDisableReferenceForTab(state, kTabUpscale);
    bool forcedRefOn = true;
    const char *refTooltip =
        canDisableRef
            ? "Use the current material diffuse texture as a 1:1 reference. Uncheck to "
              "generate a new texture from scratch at the selected Size (1K/2K)."
            : "Local (GGUF) upscaler always requires a diffuse reference. Switch Provider to "
              "Cloud (Gemini API) to generate from scratch.";
    ImGui::BeginDisabled(!canDisableRef);
    const bool refChanged = DrawFormCheckboxCell(
        g, g.rightColX, true,
        { "Reference", "##ai_use_reference",
          canDisableRef ? &state.useReference : &forcedRefOn, refTooltip });
    ImGui::EndDisabled();
    if (refChanged && canDisableRef)
    {
        PersistDialogParamsQuietly(state);
    }

    DrawFormFieldLabel(g, g.startX, "Output");
    ImGui::AlignTextToFramePadding();
    if (IsTabGeneratingWithoutReference(state, kTabUpscale))
    {
        uint32_t outW = 0u;
        uint32_t outH = 0u;
        ComputeEditorAiGeminiTargetDimensions(state.width, state.height,
                                              state.localConfig.geminiImageSize, outW, outH);
        const char *szTag = (state.localConfig.geminiImageSize == "2K") ? "2K" : "1K";
        char outText[96] = {};
        std::snprintf(outText, sizeof(outText), "%ux%u (%s, no reference)", outW, outH, szTag);
        const std::string shownOut = EditorGuiEllipsize(outText, g.ctrlW);
        ImGui::TextDisabled("%s", shownOut.c_str());
        if (shownOut != outText && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", outText);
        }
        return;
    }

    char outText[64] = {};
    std::snprintf(outText, sizeof(outText), "%ux%u -> %ux%u", state.width, state.height,
                  state.width * uint32_t(tab.upscaleParams.outputScale),
                  state.height * uint32_t(tab.upscaleParams.outputScale));
    const std::string shownOut = EditorGuiEllipsize(outText, g.ctrlW);
    ImGui::TextDisabled("%s", shownOut.c_str());
    if (shownOut != outText && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", outText);
    }

    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(g, g.rightColX, "Scale");
    static constexpr const char *kScaleLabels[] = { "4x (Native)", "2x" };
    int32_t scaleIdx = (tab.upscaleParams.outputScale == 2) ? 1 : 0;
    if (DrawWrappedRadioRow(kScaleLabels, 2, g.ctrlW, scaleIdx, g.rightColX + g.labelW))
    {
        tab.upscaleParams.outputScale = (scaleIdx == 1) ? 2 : 4;
        needResultRebuild = tab.hasResult;
        PersistDialogParamsQuietly(state);
    }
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

void DrawPbrSourceAndTargetRows(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                                const AiFormGrid &g, bool &needResultRebuild)
{
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    const bool hasUpscaled = HasReadyTabOutput(state.tabs[kTabUpscale]);
    const bool hasDelit = HasReadyTabOutput(state.tabs[kTabDelight]);
    if (hasDelit || hasUpscaled)
    {
        DrawFormFieldLabel(g, g.startX, "Source");
        bool firstSource = true;
        if (hasDelit)
        {
            needResultRebuild |= ToggleUpstreamSourceCheckbox(
                instance, state, tabIdx, "Use De-lit diffuse", tab.useDelitDiffuse);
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

    DrawFormFieldLabel(
        g, g.startX, "Preview / Apply",
        "Switches which map is previewed, adjusted by the sliders below, and written by the "
        "single-slot Apply button. Does NOT change which maps Gemini generates.");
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

    DrawPbrSourceAndTargetRows(instance, state, tabIdx, g, needResultRebuild);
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

    static constexpr const char *kSizeLabels[] = { "1K (1024)", "2K (2048)" };
    static constexpr const char *kSizeValues[] = { "1K", "2K" };
    int32_t sizeIdx = (state.localConfig.geminiImageSize == "2K") ? 1 : 0;
    ImGui::SameLine(g.rightColX);
    DrawFormFieldLabel(g, g.rightColX, "Size");
    ImGui::SetNextItemWidth(g.ctrlW);
    if (ImGui::Combo("##gemini_size", &sizeIdx, kSizeLabels, 2))
    {
        state.localConfig.geminiImageSize = kSizeValues[std::clamp(sizeIdx, 0, 1)];
        SaveLocalConfigQuietly(state);
    }
}

void DrawGeminiPromptStatusHints(const EditorAiDialogState &state, const AiFormGrid &g)
{
    if (IsTabGeneratingWithoutReference(state, state.activeTab) && state.promptBuf[0] == '\0' &&
        !HasAnyAssignedRefName(state))
    {
        ImGui::SetCursorPosX(g.startX + g.labelW);
        ImGui::PushTextWrapPos(g.startX + g.availW);
        ImGui::TextDisabled("Reference is off: describe the texture to generate from scratch.");
        ImGui::PopTextWrapPos();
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

void ClearPixelArtPresetPromptsIfMatched(EditorAiDialogState &state,
                                           const std::vector<EditorAiPromptPreset> &presets)
{
    const size_t selIdx = size_t(std::clamp(state.selectedPreset, 0, int(presets.size()) - 1));
    bool clearPixelPrompt = presets[selIdx].preservePixelArt;
    for (const EditorAiPromptPreset &p : presets)
    {
        if (p.preservePixelArt &&
            (std::strcmp(state.promptBuf, p.prompt) == 0 ||
             std::strcmp(state.heightPromptBuf, p.heightPrompt) == 0 ||
             std::strcmp(state.normalPromptBuf, p.normalPrompt) == 0 ||
             std::strcmp(state.glossPromptBuf, p.glossPrompt) == 0))
        {
            clearPixelPrompt = true;
        }
    }
    if (!clearPixelPrompt)
    {
        return;
    }
    state.selectedPreset = 0;
    state.promptBuf[0] = '\0';
    state.heightPromptBuf[0] = '\0';
    state.normalPromptBuf[0] = '\0';
    state.glossPromptBuf[0] = '\0';
}

bool DrawGeminiPromptMultilineRow(const AiFormGrid &g, const char *label, const char *id,
                                 const char *tooltip, char *buf, size_t bufSize, float height)
{
    DrawFormFieldLabel(g, g.startX, label, tooltip);
    ImGui::InputTextMultiline(id, buf, bufSize, ImVec2(g.fullCtrlW, height));
    return ImGui::IsItemDeactivatedAfterEdit();
}

void DrawGeminiPbrTargetsAndPrompts(EditorAiDialogState &state, const AiFormGrid &g)
{
    AiTabData &pbr = state.tabs[kTabPbrFusion];
    DrawFormFieldLabel(
        g, g.startX, "Generate",
        "Choose which PBR maps Gemini generates when clicking Generate / Regenerate. Unchecked "
        "maps keep prior Gemini output or fall back to local derivation.");
    bool genChanged = false;
    genChanged |= ImGui::Checkbox("Height##pbr_gen_h", &pbr.pbrGenerateHeight);
    ImGui::SameLine();
    genChanged |= ImGui::Checkbox("Normals##pbr_gen_n", &pbr.pbrGenerateNormals);
    ImGui::SameLine();
    genChanged |= ImGui::Checkbox("Gloss##pbr_gen_g", &pbr.pbrGenerateGloss);
    if (genChanged)
    {
        PersistDialogParamsQuietly(state);
    }

    if (!pbr.pbrGenerateHeight && !pbr.pbrGenerateNormals && !pbr.pbrGenerateGloss)
    {
        ImGui::SetCursorPosX(g.startX + g.labelW);
        ImGui::PushTextWrapPos(g.startX + g.availW);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.28f, 1.0f));
        ImGui::TextUnformatted("Select at least one map to generate.");
        ImGui::PopStyleColor();
        ImGui::PopTextWrapPos();
        return;
    }

    const float mapPromptH = ImGui::GetFrameHeight() * 1.9f;
    bool edited = false;
    if (pbr.pbrGenerateHeight)
    {
        edited |= DrawGeminiPromptMultilineRow(
            g, "Height Prompt", "##gemini_height_prompt",
            "Extra height/displacement instructions (e.g., flat plates, deep seams, raised "
            "bolts). Combined with Texture Prompt.",
            state.heightPromptBuf, sizeof(state.heightPromptBuf), mapPromptH);
    }
    if (pbr.pbrGenerateNormals)
    {
        edited |= DrawGeminiPromptMultilineRow(
            g, "Normals Prompt", "##gemini_normal_prompt",
            "Extra tangent-space normal instructions (e.g., sharp 45-degree bevels, brushed "
            "grain, neutral flat plates). Combined with Texture Prompt.",
            state.normalPromptBuf, sizeof(state.normalPromptBuf), mapPromptH);
    }
    if (pbr.pbrGenerateGloss)
    {
        edited |= DrawGeminiPromptMultilineRow(
            g, "Gloss Prompt", "##gemini_gloss_prompt",
            "Extra gloss/smoothness instructions (e.g., matte rough rust and paint, bright "
            "polished metal edges). Combined with Texture Prompt.",
            state.glossPromptBuf, sizeof(state.glossPromptBuf), mapPromptH);
    }
    if (edited)
    {
        PersistDialogParamsQuietly(state);
    }
}

void DrawGeminiPromptControls(EditorAiDialogState &state, int tabIdx, const AiFormGrid &g)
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
        std::snprintf(state.heightPromptBuf, sizeof(state.heightPromptBuf), "%s",
                      presets[idx].heightPrompt);
        std::snprintf(state.normalPromptBuf, sizeof(state.normalPromptBuf), "%s",
                      presets[idx].normalPrompt);
        std::snprintf(state.glossPromptBuf, sizeof(state.glossPromptBuf), "%s",
                      presets[idx].glossPrompt);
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
            ClearPixelArtPresetPromptsIfMatched(state, presets);
        }
        PersistDialogParamsQuietly(state);
    }

    const float promptH = ImGui::GetFrameHeight() * 2.2f;
    if (DrawGeminiPromptMultilineRow(
            g, "Texture Prompt", "##gemini_prompt",
            "Shared description of what this texture depicts (material, structure, paint, wear). "
            "Sent to Gemini for Upscale/Generate and all enabled PBR maps.",
            state.promptBuf, sizeof(state.promptBuf), promptH))
    {
        PersistDialogParamsQuietly(state);
    }

    if (tabIdx == kTabPbrFusion)
    {
        DrawGeminiPbrTargetsAndPrompts(state, g);
    }

    DrawGeminiPromptStatusHints(state, g);
}

bool ContainsAsciiCaseInsensitive(std::string_view haystack, std::string_view needle)
{
    if (needle.empty())
    {
        return true;
    }
    auto eq = [](char a, char b) {
        return std::tolower(static_cast<unsigned char>(a)) ==
               std::tolower(static_cast<unsigned char>(b));
    };
    return std::search(haystack.begin(), haystack.end(), needle.begin(), needle.end(), eq) !=
           haystack.end();
}

void AssignRefPickerSelection(EditorAiDialogState &state, const std::string &matName)
{
    if (state.pickerSlot >= 0 && state.pickerSlot < 9 && state.pickerSlot != kEditorAiGridCenter)
    {
        if (state.neighborNames[size_t(state.pickerSlot)] != matName)
        {
            state.neighborNames[size_t(state.pickerSlot)] = matName;
            state.refDirty = true;
        }
        return;
    }
    if (state.pickerSlot == 100 && !matName.empty() && state.styleRefNames.size() < 4u)
    {
        if (std::find(state.styleRefNames.begin(), state.styleRefNames.end(), matName) ==
            state.styleRefNames.end())
        {
            state.styleRefNames.push_back(matName);
            state.refDirty = true;
        }
    }
}

using ResolvePreviewMatFn = std::function<QrMaterial(const std::string &, int32_t &)>;

struct PickerTileSpec
{
    std::string name;
    QrMaterial mat = QR_NO_MATERIAL;
    bool hasAuthored = false;
    bool selected = false;
    bool isRecent = false;
};

struct PickerLayoutMetrics
{
    float tileSz = 64.0f;
    float gapX = 10.0f;
    float gapY = 8.0f;
    float stepX = 74.0f;
    float stepY = 88.0f;
};

void DrawPickerCornerBadge(ImDrawList *dl, const ImVec2 &tileMin, const ImVec2 &tileMax,
                           const char *tag, ImU32 textCol)
{
    const float scale = EditorGuiScale();
    const ImVec2 sz = ImGui::CalcTextSize(tag);
    const float padX = 3.0f * scale;
    const float padY = 1.0f * scale;
    const ImVec2 badgeMax(tileMax.x - 2.0f * scale, tileMin.y + 2.0f * scale + sz.y + padY * 2.0f);
    const ImVec2 badgeMin(badgeMax.x - sz.x - padX * 2.0f, tileMin.y + 2.0f * scale);
    dl->AddRectFilled(badgeMin, badgeMax, IM_COL32(18, 20, 26, 205), 3.0f * scale);
    dl->AddText(ImVec2(badgeMin.x + padX, badgeMin.y + padY), textCol, tag);
}

bool DrawPickerPreviewTile(const PickerTileSpec &spec, float tileSz)
{
    const float scale = EditorGuiScale();
    ImGui::BeginGroup();
    ImGui::InvisibleButton("##tile", ImVec2(tileSz, tileSz));
    const bool clicked = ImGui::IsItemClicked(ImGuiMouseButton_Left);
    const bool hovered = ImGui::IsItemHovered();
    if (hovered)
    {
        if (spec.hasAuthored)
        {
            ImGui::SetTooltip("%s [PBR]", spec.name.c_str());
        }
        else if (spec.isRecent)
        {
            ImGui::SetTooltip("%s [Recent]", spec.name.c_str());
        }
        else
        {
            ImGui::SetTooltip("%s", spec.name.c_str());
        }
    }

    const ImVec2 p0 = ImGui::GetItemRectMin();
    const ImVec2 p1 = ImGui::GetItemRectMax();
    ImDrawList *dl = ImGui::GetWindowDrawList();
    if (spec.mat != QR_NO_MATERIAL)
    {
        dl->AddImage(ImTextureRef(ImTextureID(uintptr_t(spec.mat))), p0, p1);
    }
    else
    {
        dl->AddRectFilled(p0, p1, IM_COL32(28, 30, 36, 255));
        dl->AddText(ImVec2(p0.x + 6.0f * scale, p0.y + 6.0f * scale),
                    IM_COL32(140, 145, 158, 255), "...");
    }

    if (spec.selected)
    {
        dl->AddRect(p0, p1, IM_COL32(255, 180, 60, 255), 0.0f, 0, 2.5f * scale);
    }
    else if (hovered)
    {
        dl->AddRect(p0, p1, IM_COL32(210, 215, 230, 255), 0.0f, 0, 1.5f * scale);
    }
    else
    {
        dl->AddRect(p0, p1, IM_COL32(65, 70, 82, 255), 0.0f, 0, 1.0f);
    }

    if (spec.isRecent)
    {
        DrawPickerCornerBadge(dl, p0, p1, "Rec", IM_COL32(140, 210, 255, 255));
    }
    else if (spec.hasAuthored)
    {
        DrawPickerCornerBadge(dl, p0, p1, "PBR", IM_COL32(255, 210, 110, 255));
    }

    const std::string caption = EditorGuiEllipsize(spec.name.c_str(), tileSz);
    ImGui::TextUnformatted(caption.c_str());
    ImGui::EndGroup();
    return clicked;
}

bool DrawPickerRecentStrip(EditorAiDialogState &state, const PickerLayoutMetrics &lm, int cols,
                           const ResolvePreviewMatFn &resolvePreview, int32_t &loadsBudget)
{
    const std::string_view filter(state.refFilterBuf);
    std::vector<const std::string *> shown;
    for (const std::string &rec : state.recentAppliedMaterials)
    {
        if (ContainsAsciiCaseInsensitive(rec, filter))
        {
            shown.push_back(&rec);
        }
    }
    if (shown.empty())
    {
        return false;
    }

    ImGui::Separator();
    ImGui::TextDisabled("Recent:");
    const float startX = ImGui::GetCursorPosX();
    const bool forGridCell =
        (state.pickerSlot >= 0 && state.pickerSlot < 9 && state.pickerSlot != kEditorAiGridCenter);
    bool picked = false;
    ImGui::PushID("recent");
    for (size_t i = 0; i < shown.size(); i++)
    {
        const int col = int(i) % std::max(1, cols);
        if (col > 0)
        {
            ImGui::SameLine(startX + float(col) * lm.stepX);
        }
        const std::string &rec = *shown[i];
        ImGui::PushID(int(i));
        PickerTileSpec spec;
        spec.name = rec;
        spec.mat = resolvePreview ? resolvePreview(rec, loadsBudget) : QR_NO_MATERIAL;
        spec.selected = forGridCell && (rec == state.neighborNames[size_t(state.pickerSlot)]);
        spec.isRecent = true;
        if (DrawPickerPreviewTile(spec, lm.tileSz))
        {
            AssignRefPickerSelection(state, rec);
            picked = true;
        }
        ImGui::PopID();
    }
    ImGui::PopID();
    return picked;
}

bool DrawPickerCandidateGrid(EditorAiDialogState &state, const PickerLayoutMetrics &lm,
                             float gridW, const ResolvePreviewMatFn &resolvePreview,
                             int32_t &loadsBudget)
{
    const float scale = EditorGuiScale();
    const std::string_view filter(state.refFilterBuf);
    std::vector<size_t> filtered;
    filtered.reserve(state.refCandidates.size());
    for (size_t i = 0; i < state.refCandidates.size(); i++)
    {
        if (ContainsAsciiCaseInsensitive(state.refCandidates[i].name, filter))
        {
            filtered.push_back(i);
        }
    }

    bool picked = false;
    const bool forGridCell =
        (state.pickerSlot >= 0 && state.pickerSlot < 9 && state.pickerSlot != kEditorAiGridCenter);
    if (ImGui::BeginChild("AiRefPickerGrid", ImVec2(gridW, 280.0f * scale), ImGuiChildFlags_None))
    {
        if (filtered.empty())
        {
            ImGui::TextDisabled("No matching materials.");
        }
        else
        {
            const float availW = std::max(lm.tileSz, ImGui::GetContentRegionAvail().x);
            const int cols = std::max(1, int(std::floor((availW + lm.gapX) / lm.stepX)));
            const int totalRows = (int(filtered.size()) + cols - 1) / cols;
            const float totalH = std::max(0.0f, float(totalRows) * lm.stepY - lm.gapY);
            const float viewH = ImGui::GetWindowHeight();
            float scrollY = ImGui::GetScrollY();
            if (scrollY > totalH)
            {
                scrollY = std::max(0.0f, totalH - viewH);
                ImGui::SetScrollY(scrollY);
            }
            const int firstRow = std::max(0, int(std::floor(scrollY / lm.stepY)) - 1);
            const int lastRow = std::min(totalRows - 1, int(std::ceil((scrollY + viewH) / lm.stepY)));
            const ImVec2 origin = ImGui::GetCursorPos();

            ImGui::PushID("grid");
            for (int row = firstRow; row <= lastRow; row++)
            {
                for (int col = 0; col < cols; col++)
                {
                    const int idx = row * cols + col;
                    if (idx >= int(filtered.size()))
                    {
                        break;
                    }
                    const AiRefCandidate &cand = state.refCandidates[filtered[size_t(idx)]];
                    ImGui::SetCursorPos(
                        ImVec2(origin.x + float(col) * lm.stepX, origin.y + float(row) * lm.stepY));
                    ImGui::PushID(int(filtered[size_t(idx)]));
                    PickerTileSpec spec;
                    spec.name = cand.name;
                    spec.mat =
                        resolvePreview ? resolvePreview(cand.name, loadsBudget) : QR_NO_MATERIAL;
                    spec.hasAuthored = cand.hasAuthored;
                    spec.selected =
                        forGridCell && (cand.name == state.neighborNames[size_t(state.pickerSlot)]);
                    if (DrawPickerPreviewTile(spec, lm.tileSz))
                    {
                        AssignRefPickerSelection(state, cand.name);
                        picked = true;
                    }
                    ImGui::PopID();
                }
            }
            ImGui::PopID();
            ImGui::SetCursorPos(ImVec2(origin.x, origin.y + totalH));
            ImGui::Dummy(ImVec2(1.0f, 1.0f));
        }
    }
    ImGui::EndChild();
    return picked;
}

void DrawReferencePickerPopup(EditorAiDialogState &state, const ResolvePreviewMatFn &resolvePreview)
{
    if (!ImGui::BeginPopup("AiRefPickerPopup"))
    {
        return;
    }
    const float scale = EditorGuiScale();
    if (ImGui::IsWindowAppearing())
    {
        ImGui::SetKeyboardFocusHere();
    }

    const float gridW = 460.0f * scale;
    const float clearBtnW = 26.0f * scale;
    ImGui::SetNextItemWidth(std::max(140.0f * scale, gridW - clearBtnW - ImGui::GetStyle().ItemSpacing.x));
    ImGui::InputTextWithHint("##ai_ref_filter", "Search material...", state.refFilterBuf,
                             sizeof(state.refFilterBuf));
    ImGui::SameLine();
    ImGui::BeginDisabled(state.refFilterBuf[0] == '\0');
    if (ImGui::SmallButton("x##clear_ref_filter"))
    {
        state.refFilterBuf[0] = '\0';
    }
    ImGui::EndDisabled();
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Clear search filter");
    }

    const bool forGridCell =
        (state.pickerSlot >= 0 && state.pickerSlot < 9 && state.pickerSlot != kEditorAiGridCenter);
    if (forGridCell)
    {
        ImGui::Spacing();
        const bool isNone = state.neighborNames[size_t(state.pickerSlot)].empty();
        if (ImGui::Button(isNone ? "[ (None) ]" : "(None)"))
        {
            AssignRefPickerSelection(state, "");
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        ImGui::SameLine();
        const std::string selfText = "Self (" + state.materialName + ")";
        const std::string selfShown = EditorGuiEllipsize(selfText.c_str(), gridW - 95.0f * scale);
        if (ImGui::Button(selfShown.c_str()))
        {
            AssignRefPickerSelection(state, state.materialName);
            ImGui::CloseCurrentPopup();
            ImGui::EndPopup();
            return;
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", selfText.c_str());
        }
    }

    PickerLayoutMetrics lm;
    lm.tileSz = 64.0f * scale;
    lm.gapX = 10.0f * scale;
    lm.gapY = 8.0f * scale;
    lm.stepX = lm.tileSz + lm.gapX;
    lm.stepY = lm.tileSz + 3.0f * scale + ImGui::GetTextLineHeight() + lm.gapY;

    const int recentCols = std::max(1, int(std::floor((gridW + lm.gapX) / lm.stepX)));
    int32_t loadsBudget = 8;
    if (DrawPickerRecentStrip(state, lm, recentCols, resolvePreview, loadsBudget))
    {
        ImGui::CloseCurrentPopup();
        ImGui::EndPopup();
        return;
    }

    ImGui::Separator();
    if (DrawPickerCandidateGrid(state, lm, gridW, resolvePreview, loadsBudget))
    {
        ImGui::CloseCurrentPopup();
    }
    ImGui::EndPopup();
}

void DrawGridCellTooltip(const EditorAiDialogState &state, int cell)
{
    if (!ImGui::IsItemHovered())
    {
        return;
    }
    const int digit = EditorAiNumpadDigitForCell(cell);
    if (cell == kEditorAiGridCenter)
    {
        if (IsTabGeneratingWithoutReference(state, state.activeTab))
        {
            ImGui::SetTooltip("Center 5: %s (generated from scratch, no reference)",
                              state.materialName.c_str());
            return;
        }
        ImGui::SetTooltip("Center 5: %s (%ux%u, target)", state.materialName.c_str(), state.width,
                          state.height);
        return;
    }
    const std::string &name = state.neighborNames[size_t(cell)];
    if (name.empty())
    {
        ImGui::SetTooltip("Numpad %d (%s): Left-click to assign neighbor", digit,
                          EditorAiCellShortLabel(cell));
        return;
    }
    const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(cell)];
    std::string maps = nb.HasDiffuse() ? ("Albedo " + std::to_string(nb.diffuseWidth) + "x" +
                                          std::to_string(nb.diffuseHeight))
                                       : "Diffuse missing";
    if (nb.HasHeight())
        maps += ", Height";
    if (nb.HasNormal())
        maps += ", Normal";
    if (nb.HasGloss())
        maps += ", Gloss";
    ImGui::SetTooltip("Numpad %d (%s): %s\n%s\nLeft-click: change | Right-click: clear", digit,
                      EditorAiCellShortLabel(cell), name.c_str(), maps.c_str());
}

void DrawGridCellButton(EditorAiDialogState &state, int cell, float cellSz, bool &outOpenPicker)
{
    const float scale = EditorGuiScale();
    ImGui::PushID(cell);
    ImGui::InvisibleButton("##grid_cell", ImVec2(cellSz, cellSz));
    const ImVec2 p0 = ImGui::GetItemRectMin();
    const ImVec2 p1 = ImGui::GetItemRectMax();
    const bool hovered = ImGui::IsItemHovered();
    ImDrawList *dl = ImGui::GetWindowDrawList();

    if (cell == kEditorAiGridCenter)
    {
        const bool noRef = IsTabGeneratingWithoutReference(state, state.activeTab);
        dl->AddRectFilled(p0, p1, IM_COL32(34, 42, 54, 255), 3.0f);
        if (!noRef && state.leftPreviewMat != QR_NO_MATERIAL)
        {
            dl->AddImage(ImTextureRef(ImTextureID(uintptr_t(state.leftPreviewMat))), p0, p1);
        }
        else if (noRef)
        {
            const ImVec2 newSz = ImGui::CalcTextSize("New");
            dl->AddText(ImVec2(p0.x + 0.5f * (cellSz - newSz.x), p0.y + 0.5f * (cellSz - newSz.y)),
                        IM_COL32(160, 175, 198, 255), "New");
        }
        dl->AddRectFilled(ImVec2(p0.x, p0.y), ImVec2(p0.x + 14.0f * scale, p0.y + 14.0f * scale),
                          IM_COL32(18, 22, 30, 210));
        dl->AddText(ImVec2(p0.x + 3.0f * scale, p0.y + 1.0f * scale),
                    IM_COL32(130, 200, 255, 255), "5");
        dl->AddRect(p0, p1, IM_COL32(100, 180, 255, 255), 3.0f, 0, 2.0f);
        DrawGridCellTooltip(state, cell);
        ImGui::PopID();
        return;
    }

    if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
    {
        state.pickerSlot = cell;
        outOpenPicker = true;
    }
    if (ImGui::IsItemClicked(ImGuiMouseButton_Right) && !state.neighborNames[size_t(cell)].empty())
    {
        state.neighborNames[size_t(cell)].clear();
        state.refDirty = true;
    }

    const bool assigned = !state.neighborNames[size_t(cell)].empty();
    const QrMaterial thumb = state.neighborThumbMats[size_t(cell)];
    dl->AddRectFilled(p0, p1, hovered ? IM_COL32(42, 48, 58, 255) : IM_COL32(28, 32, 38, 255),
                      3.0f);
    if (thumb != QR_NO_MATERIAL)
    {
        dl->AddImage(ImTextureRef(ImTextureID(uintptr_t(thumb))), p0, p1);
        char digitStr[8] = {};
        std::snprintf(digitStr, sizeof(digitStr), "%d", EditorAiNumpadDigitForCell(cell));
        dl->AddRectFilled(p0, ImVec2(p0.x + 14.0f * scale, p0.y + 14.0f * scale),
                          IM_COL32(16, 20, 26, 210));
        dl->AddText(ImVec2(p0.x + 3.0f * scale, p0.y + 1.0f * scale),
                    IM_COL32(165, 235, 175, 255), digitStr);
    }
    else
    {
        const char *lbl = EditorAiCellShortLabel(cell);
        const ImVec2 tsz = ImGui::CalcTextSize(lbl);
        dl->AddText(ImVec2(p0.x + 0.5f * (cellSz - tsz.x), p0.y + 0.5f * (cellSz - tsz.y)),
                    assigned ? IM_COL32(240, 170, 80, 255) : IM_COL32(138, 146, 160, 255), lbl);
    }
    const ImU32 borderCol =
        assigned ? (thumb != QR_NO_MATERIAL ? IM_COL32(110, 195, 130, 255)
                                            : IM_COL32(235, 155, 75, 255))
                 : (hovered ? IM_COL32(120, 134, 154, 255) : IM_COL32(64, 72, 84, 255));
    dl->AddRect(p0, p1, borderCol, 3.0f, 0, assigned ? 1.5f : 1.0f);
    DrawGridCellTooltip(state, cell);
    ImGui::PopID();
}

std::string SummarizeActiveSeamsAndCalib(const EditorAiDialogState &state)
{
    static constexpr int kCards[4] = { kEditorAiGridLeft, kEditorAiGridRight,
                                       kEditorAiGridTop, kEditorAiGridBottom };
    static constexpr const char *kTag[4] = { "L(4)", "R(6)", "T(8)", "B(2)" };
    std::string seams;
    bool hasH = false;
    bool hasN = false;
    bool hasG = false;
    for (size_t k = 0; k < 4u; k++)
    {
        const EditorAiRefTextureBuffers &nb = state.neighborBuffers[size_t(kCards[k])];
        if (nb.HasDiffuse())
        {
            seams += seams.empty() ? kTag[k] : (std::string(",") + kTag[k]);
        }
        hasH |= nb.HasHeight();
        hasN |= nb.HasNormal();
        hasG |= nb.HasGloss();
    }
    for (const EditorAiRefTextureBuffers &sr : state.styleRefBuffers)
    {
        hasH |= sr.HasHeight();
        hasN |= sr.HasNormal();
        hasG |= sr.HasGloss();
    }
    if (seams.empty() && state.styleRefBuffers.empty())
    {
        return "No neighbors or style refs selected";
    }
    std::string out = seams.empty() ? "Seams: Style Only" : ("Seams: " + seams);
    if (hasH || hasN || hasG)
    {
        out += " | Ref maps:";
        if (hasH)
            out += " H";
        if (hasN)
            out += " N";
        if (hasG)
            out += " G";
    }
    return out;
}

void DrawStyleRefListEntries(EditorAiDialogState &state, const AiFormGrid &g)
{
    if (state.styleRefNames.empty())
    {
        ImGui::TextDisabled("Up to 4 non-adjacent room textures");
        return;
    }
    const float scale = EditorGuiScale();
    int removeIdx = -1;
    const float thumbSz = 18.0f * scale;
    const float nameMaxW = std::max(60.0f * scale, g.halfW - thumbSz - 36.0f * scale);
    for (size_t i = 0; i < state.styleRefNames.size(); i++)
    {
        ImGui::PushID(int(i));
        const QrMaterial tMat =
            (i < state.styleRefThumbMats.size()) ? state.styleRefThumbMats[i] : QR_NO_MATERIAL;
        if (tMat != QR_NO_MATERIAL)
        {
            ImGui::Image(ImTextureRef(ImTextureID(uintptr_t(tMat))), ImVec2(thumbSz, thumbSz));
            ImGui::SameLine();
        }
        const std::string shown = EditorGuiEllipsize(state.styleRefNames[i].c_str(), nameMaxW);
        ImGui::TextUnformatted(shown.c_str());
        if (shown != state.styleRefNames[i] && ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", state.styleRefNames[i].c_str());
        }
        ImGui::SameLine();
        if (ImGui::SmallButton("x##rm_style"))
        {
            removeIdx = int(i);
        }
        ImGui::PopID();
    }
    if (removeIdx >= 0)
    {
        state.styleRefNames.erase(state.styleRefNames.begin() + removeIdx);
        state.refDirty = true;
    }
}

void DrawStyleRefsColumn(EditorAiDialogState &state, const AiFormGrid &g, int tabIdx,
                         bool &outOpenPicker)
{
    ImGui::BeginGroup();
    ImGui::TextUnformatted("Style Refs");
    ImGui::SameLine();
    ImGui::BeginDisabled(state.styleRefNames.size() >= 4u);
    if (ImGui::SmallButton("+ Add##style_ref"))
    {
        state.pickerSlot = 100;
        outOpenPicker = true;
    }
    const bool hasLast = !state.recentAppliedMaterials.empty() &&
                         state.styleRefNames.size() < 4u &&
                         std::find(state.styleRefNames.begin(), state.styleRefNames.end(),
                                   state.recentAppliedMaterials[0]) == state.styleRefNames.end();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasLast);
    if (ImGui::SmallButton("+ Last##style_ref"))
    {
        state.styleRefNames.push_back(state.recentAppliedMaterials[0]);
        state.refDirty = true;
    }
    ImGui::EndDisabled();
    ImGui::EndDisabled();

    DrawStyleRefListEntries(state, g);

    const std::string summary = SummarizeActiveSeamsAndCalib(state);
    ImGui::TextDisabled("%s", summary.c_str());

    if (tabIdx == kTabUpscale && EffectiveProviderForTab(state, tabIdx) == EditorAiProvider::GeminiApi &&
        !IsTabGeneratingWithoutReference(state, tabIdx) && HasAnyCardinalNeighborDiffuse(state))
    {
        ImGui::Checkbox("Bridge center from neighbors", &state.bridgeCenterFromNeighbors);
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip(
                "Synthesize a new seamless transition in cell 5 between neighbors instead of "
                "keeping cell 5's old layout.");
        }
    }
    ImGui::EndGroup();
}

void DrawReferenceGridAndStylePanel(EditorAiDialogState &state, const AiFormGrid &g, int tabIdx,
                                     const ResolvePreviewMatFn &resolvePreview)
{
    const float scale = EditorGuiScale();
    const float rowStartY = ImGui::GetCursorPosY();
    bool openPicker = false;

    ImGui::BeginGroup();
    ImGui::TextUnformatted("Seam Grid");
    bool anyCellSet = false;
    for (int i = 0; i < 9; i++)
    {
        anyCellSet |= (i != kEditorAiGridCenter && !state.neighborNames[size_t(i)].empty());
    }
    ImGui::BeginDisabled(!anyCellSet);
    if (ImGui::SmallButton("Clear##seam_grid"))
    {
        for (int i = 0; i < 9; i++)
        {
            state.neighborNames[size_t(i)].clear();
        }
        state.refDirty = true;
    }
    ImGui::EndDisabled();

    const float cellSz = 40.0f * scale;
    const float gap = 4.0f * scale;
    const float gridX = g.startX + g.labelW;
    ImGui::SetCursorPos(ImVec2(gridX, rowStartY));
    ImGui::BeginGroup();
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            if (c > 0)
            {
                ImGui::SameLine(0.0f, gap);
            }
            DrawGridCellButton(state, r * 3 + c, cellSz, openPicker);
        }
    }
    ImGui::EndGroup();
    ImGui::EndGroup();

    ImGui::SameLine(g.rightColX);
    DrawStyleRefsColumn(state, g, tabIdx, openPicker);
    ImGui::Spacing();

    if (openPicker)
    {
        ImGui::OpenPopup("AiRefPickerPopup");
    }
    DrawReferencePickerPopup(state, resolvePreview);
}

void DrawTabConfigBar(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                      bool &outTriggerDownload, const ResolvePreviewMatFn &resolvePreview)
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
        DrawGeminiPromptControls(state, tabIdx, g);
    }
    if (TabSupportsCloudProvider(tabIdx))
    {
        DrawReferenceGridAndStylePanel(state, g, tabIdx, resolvePreview);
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
        const bool noRef = tab.hasResult ? tab.generatedWithoutReference
                                         : IsTabGeneratingWithoutReference(state, tabIdx);
        if (noRef)
        {
            return;
        }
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

void FormatLeftPreviewHeader(const EditorAiDialogState &state, int tabIdx, uint32_t leftW,
                             uint32_t leftH, char *outBuf, size_t outBufSize)
{
    int gridRefCount = 0;
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell != kEditorAiGridCenter && !state.neighborNames[size_t(cell)].empty())
        {
            gridRefCount++;
        }
    }
    if (IsTabGeneratingWithoutReference(state, tabIdx))
    {
        if (gridRefCount > 0 || !state.styleRefNames.empty())
        {
            std::snprintf(outBuf, outBufSize, "Reference: Off [Grid: %d, Style: %zu]", gridRefCount,
                          state.styleRefNames.size());
            return;
        }
        std::snprintf(outBuf, outBufSize, "Reference: Off");
        return;
    }
    if (TabSupportsCloudProvider(tabIdx) && (gridRefCount > 0 || !state.styleRefNames.empty()))
    {
        std::snprintf(outBuf, outBufSize, "%s (%ux%u) [Grid: %d, Style: %zu]",
                      DescribeLeftPreviewHeader(state), leftW, leftH, gridRefCount,
                      state.styleRefNames.size());
        return;
    }
    std::snprintf(outBuf, outBufSize, "%s (%ux%u)", DescribeLeftPreviewHeader(state), leftW, leftH);
}

const char *PbrMapSourceLabel(PbrMapSource src)
{
    switch (src)
    {
    case PbrMapSource::LocalGguf:
        return "Local GGUF";
    case PbrMapSource::DerivedFromHeight:
        return "Derived from Height";
    case PbrMapSource::SynthesizedLocal:
        return "Local fallback";
    case PbrMapSource::CloudGemini:
        return "Gemini";
    case PbrMapSource::None:
    default:
        return "Not generated";
    }
}

ImVec4 PbrMapSourceColor(PbrMapSource src)
{
    switch (src)
    {
    case PbrMapSource::CloudGemini:
        return ImVec4(0.45f, 0.90f, 0.52f, 1.0f);
    case PbrMapSource::LocalGguf:
        return ImVec4(0.55f, 0.84f, 0.98f, 1.0f);
    case PbrMapSource::DerivedFromHeight:
    case PbrMapSource::SynthesizedLocal:
        return ImVec4(0.96f, 0.74f, 0.30f, 1.0f);
    case PbrMapSource::None:
    default:
        return ImVec4(0.60f, 0.63f, 0.70f, 1.0f);
    }
}

const char *PbrTargetDisplayName(int pbrTarget)
{
    if (pbrTarget == kPbrTargetNormals)
        return "Normals";
    if (pbrTarget == kPbrTargetGloss)
        return "Gloss";
    return "Height";
}

PbrMapSource ActivePbrMapSource(const AiTabData &tab)
{
    if (tab.pbrTarget == kPbrTargetNormals)
        return tab.normalSource;
    if (tab.pbrTarget == kPbrTargetGloss)
        return tab.glossSource;
    return tab.heightSource;
}

void FormatRightPreviewHeader(const AiTabData &tab, int tabIdx, char *outBuf, size_t outBufSize)
{
    if (tabIdx == kTabPbrFusion && tab.hasResult)
    {
        const char *mapName = PbrTargetDisplayName(tab.pbrTarget);
        const PbrMapSource src = ActivePbrMapSource(tab);
        if (src != PbrMapSource::None && !tab.finalRgba.empty() && tab.resultWidth > 0u &&
            tab.resultHeight > 0u)
        {
            std::snprintf(outBuf, outBufSize, "Generated %s (%ux%u) [%s]", mapName,
                          tab.resultWidth, tab.resultHeight, PbrMapSourceLabel(src));
        }
        else
        {
            std::snprintf(outBuf, outBufSize, "Generated %s [%s]", mapName,
                          PbrMapSourceLabel(src));
        }
        return;
    }
    if (tab.hasResult && tab.resultWidth > 0u && tab.resultHeight > 0u)
    {
        std::snprintf(outBuf, outBufSize, "Generated Preview (%ux%u)", tab.resultWidth,
                      tab.resultHeight);
    }
    else
    {
        std::snprintf(outBuf, outBufSize, "Generated Preview");
    }
}

void DrawPbrProvenanceBadge(const char *mapLabel, PbrMapSource src)
{
    ImGui::TextDisabled("%s:", mapLabel);
    ImGui::SameLine(0.0f, 4.0f * EditorGuiScale());
    ImGui::TextColored(PbrMapSourceColor(src), "%s", PbrMapSourceLabel(src));
}

void DrawPbrProvenanceBadgeRow(const AiTabData &tab)
{
    DrawPbrProvenanceBadge("Height", tab.heightSource);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    DrawPbrProvenanceBadge("Normals", tab.normalSource);
    ImGui::SameLine();
    ImGui::TextDisabled("|");
    ImGui::SameLine();
    DrawPbrProvenanceBadge("Gloss", tab.glossSource);
}

bool CanUseHeightDerivedNormals(const AiTabData &tab)
{
    if (tab.pbrTarget != kPbrTargetNormals || tab.normalSource != PbrMapSource::CloudGemini)
    {
        return false;
    }
    return !tab.rawHeight.empty() && tab.rawHeightW == tab.rawTexW && tab.rawHeightH == tab.rawTexH;
}

void DrawPbrUseHeightDerivedButton(QrInstance instance, EditorAiDialogState &state)
{
    AiTabData &tab = state.tabs[kTabPbrFusion];
    if (!CanUseHeightDerivedNormals(tab))
    {
        return;
    }
    ImGui::SameLine();
    if (ImGui::SmallButton("Use Height-derived"))
    {
        tab.cloudNormalRgba.clear();
        tab.cloudNormalW = 0u;
        tab.cloudNormalH = 0u;
        for (EditorAiStripOutput &s : tab.refStrips)
        {
            s.normalRgba.clear();
        }
        RebuildTabResultAndPreview(instance, state, kTabPbrFusion);
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip(
            "Discard direct Gemini normals and derive normals locally from Height (useful for "
            "strict Relief POM alignment).");
    }
}

void DrawPbrCloudFallbackWarning(const AiTabData &tab)
{
    const PbrMapSource activeSrc = ActivePbrMapSource(tab);
    if (tab.pbrTarget == kPbrTargetGloss && activeSrc == PbrMapSource::SynthesizedLocal)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, PbrMapSourceColor(activeSrc));
        ImGui::TextWrapped(
            "Gloss is a synthesized local fallback (not generated by Gemini). Check Gloss in "
            "Generate above and click Regenerate to generate with Gemini.");
        ImGui::PopStyleColor();
        return;
    }
    if (tab.pbrTarget == kPbrTargetNormals && activeSrc == PbrMapSource::DerivedFromHeight)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, PbrMapSourceColor(activeSrc));
        ImGui::TextWrapped(
            "Normals are derived locally from Height (not generated directly by Gemini). "
            "Check Normals in Generate above and click Regenerate for direct Gemini normals.");
        ImGui::PopStyleColor();
        return;
    }
    if (activeSrc == PbrMapSource::None)
    {
        const char *name = PbrTargetDisplayName(tab.pbrTarget);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.72f, 0.28f, 1.0f));
        ImGui::TextWrapped("%s has not been generated yet. Check %s in Generate above and "
                           "click Generate.",
                           name, name);
        ImGui::PopStyleColor();
    }
}

void DrawPbrMapProvenanceBanner(QrInstance instance, EditorAiDialogState &state)
{
    AiTabData &tab = state.tabs[kTabPbrFusion];
    if (state.activeTab != kTabPbrFusion || !tab.hasResult)
    {
        return;
    }
    DrawPbrProvenanceBadgeRow(tab);
    DrawPbrUseHeightDerivedButton(instance, state);
    if (EffectiveProviderForTab(state, kTabPbrFusion) == EditorAiProvider::GeminiApi)
    {
        DrawPbrCloudFallbackWarning(tab);
    }
    ImGui::Spacing();
}

void DrawRightPreviewColumn(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                            ImVec2 boxSize, uint32_t leftW, uint32_t leftH)
{
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    ImGui::BeginGroup();
    const bool activeGenerating = state.generating && state.workerTargetTab == tabIdx;
    const char *placeholder = activeGenerating ? "Generating..." : "Click Generate to preview";
    char rightHeader[128] = {};
    FormatRightPreviewHeader(tab, tabIdx, rightHeader, sizeof(rightHeader));
    const uint32_t rightW = tab.displayPreviewWidth > 0u
                                ? tab.displayPreviewWidth
                                : (tab.resultWidth > 0u ? tab.resultWidth : leftW);
    const uint32_t rightH = tab.displayPreviewHeight > 0u
                                ? tab.displayPreviewHeight
                                : (tab.resultHeight > 0u ? tab.resultHeight : leftH);
    DrawPreviewImageBox(rightHeader, tab.resultPreviewMat, rightW, rightH, boxSize, placeholder);
    if (HasAnyNeighborDiffuse(state) && (tabIdx == kTabUpscale || tabIdx == kTabPbrFusion))
    {
        if (ImGui::Checkbox("3x3 Preview", &state.showSeamPreview3x3) && tab.hasResult)
        {
            RebuildTabResultAndPreview(instance, state, tabIdx);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("Show target (5) surrounded by active neighbor seam strips.");
        }
    }
    if (tabIdx != kTabPbrFusion)
    {
        ImGui::Spacing();
        DrawRightPreviewModeSelector(instance, state, tabIdx, boxSize.x);
    }
    ImGui::EndGroup();
}

void DrawDualPreviewSection(QrInstance instance, EditorAiDialogState &state, int tabIdx,
                            float dialogHeight)
{
    const float scale = EditorGuiScale();
    const AiFormGrid g = ComputeAiFormGrid();
    const float boxW = g.halfW;
    const float maxBoxH = std::max(180.0f * scale, dialogHeight * 0.46f);
    const ImVec2 boxSize(boxW, std::min(boxW, maxBoxH));

    const bool noRef = IsTabGeneratingWithoutReference(state, tabIdx);
    const uint32_t leftW = state.leftPreviewWidth > 0u ? state.leftPreviewWidth : state.width;
    const uint32_t leftH = state.leftPreviewHeight > 0u ? state.leftPreviewHeight : state.height;
    char leftHeader[256] = {};
    FormatLeftPreviewHeader(state, tabIdx, leftW, leftH, leftHeader, sizeof(leftHeader));
    DrawPreviewImageBox(leftHeader, noRef ? QR_NO_MATERIAL : state.leftPreviewMat, leftW, leftH,
                        boxSize,
                        noRef ? "Reference disabled (generate from scratch)" : "No diffuse");

    ImGui::SameLine(g.rightColX);
    DrawRightPreviewColumn(instance, state, tabIdx, boxSize, leftW, leftH);
}

bool DrawPbrNormalAdjustmentControls(AiTabData &tab, const AiFormGrid &g)
{
    bool committed = false;
    committed |=
        DrawFormCheckboxCell(g, g.startX, false, { "Invert", "##pbr_n_invert", &tab.pbrNormal.invert });
    committed |=
        DrawFormCheckboxCell(g, g.rightColX, true, { "Invert Y", "##pbr_n_inverty", &tab.pbrNormal.invertY });

    if (tab.normalSource == PbrMapSource::CloudGemini)
    {
        committed |= DrawFormSliderCell(
            g, g.startX, false,
            { "Smooth", "##pbr_n_dir_smooth", &tab.pbrNormal.directSmooth, 0.0f, 1.0f, "%.2f" });
        committed |= DrawFormSliderPair(
            g, { "Strength", "##pbr_n_strength", &tab.pbrNormal.strength, 0.2f, 3.0f, "%.2f" },
            { "Micro-detail", "##pbr_n_dir_micro", &tab.pbrNormal.directMicroDetail, 0.0f, 0.5f,
              "%.2f" });
        return committed;
    }

    if (tab.normalCalib.valid)
    {
        committed |= DrawFormCheckboxCell(
            g, g.startX, false,
            { "Match Ref Tone", "##pbr_n_match_ref", &tab.matchRefTone,
              "Calibrate normal slope height scale and seam level to the Reference map." });
    }
    committed |= DrawFormSliderPair(
        g, { "Smooth", "##pbr_n_smooth", &tab.pbrNormal.smooth, 0.0f, 1.0f, "%.2f" },
        { "Intensity Blend", "##pbr_n_blend", &tab.pbrNormal.intensityBlend, 0.0f, 0.6f, "%.2f" });
    committed |= DrawFormSliderPair(
        g, { "Contrast / Gain", "##pbr_n_gain", &tab.pbrNormal.tone.contrastGain, 0.2f, 3.0f, "%.2f" },
        { "Bias / Threshold", "##pbr_n_bias", &tab.pbrNormal.tone.biasThreshold, -0.5f, 0.8f,
          "%.2f" });
    committed |= DrawFormSliderPair(
        g, { "Strength", "##pbr_n_strength", &tab.pbrNormal.strength, 0.2f, 3.0f, "%.2f" },
        { "Micro-detail", "##pbr_n_micro", &tab.pbrNormal.microDetail, 0.0f, 0.5f, "%.2f" });
    return committed;
}

bool DrawPbrFusionAdjustmentControls(AiTabData &tab, const AiFormGrid &g)
{
    bool committed = false;
    ImGui::PushID(tab.pbrTarget);
    if (tab.pbrTarget == kPbrTargetHeight)
    {
        committed |= DrawFormCheckboxCell(g, g.startX, false,
                                          { "Invert", "##pbr_h_invert", &tab.pbrHeight.invert });
        if (tab.heightCalib.valid)
        {
            committed |= DrawFormCheckboxCell(
                g, g.rightColX, true,
                { "Match Ref Tone", "##pbr_h_match_ref", &tab.matchRefTone,
                  "Calibrate height brightness, contrast, and seam level to the Reference map." });
        }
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
        committed = DrawPbrNormalAdjustmentControls(tab, g);
    }
    else
    {
        committed |= DrawFormCheckboxCell(g, g.startX, false,
                                          { "Invert", "##pbr_g_invert", &tab.pbrGloss.invert });
        committed |= DrawFormSliderCell(
            g, g.rightColX, true,
            { "Smooth", "##pbr_g_smooth", &tab.pbrGloss.smooth, 0.0f, 1.0f, "%.2f" });
        if (tab.glossCalib.valid)
        {
            committed |= DrawFormCheckboxCell(
                g, g.startX, false,
                { "Match Ref Tone", "##pbr_g_match_ref", &tab.matchRefTone,
                  "Calibrate gloss brightness, contrast, and seam level to the Reference map." });
        }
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
        const bool noRef = tab.hasResult ? tab.generatedWithoutReference
                                         : IsTabGeneratingWithoutReference(state, tabIdx);
        ImGui::BeginDisabled(noRef);
        committed |= DrawFormSliderCell(
            g, g.startX, false,
            { "Strength", "##upscale_strength", &tab.upscaleParams.strength, 0.0f, 1.0f, "%.2f",
              noRef ? "Disabled when generated without a diffuse reference." : nullptr });
        ImGui::EndDisabled();
        committed |= DrawFormSliderCell(
            g, g.rightColX, true,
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

void ClearPbrFusionRawState(AiTabData &tab)
{
    tab.rawHeight.clear();
    tab.rawHeightW = 0u;
    tab.rawHeightH = 0u;
    tab.cloudNormalRgba.clear();
    tab.cloudNormalW = 0u;
    tab.cloudNormalH = 0u;
    tab.cloudGlossRgba.clear();
    tab.cloudGlossW = 0u;
    tab.cloudGlossH = 0u;
    tab.heightSmoothCache.valid = false;
    tab.heightSmoothCache.values.clear();
    tab.normalSmoothCache.valid = false;
    tab.normalSmoothCache.values.clear();
    tab.finalHeightRgba.clear();
    tab.finalNormalRgba.clear();
    tab.finalGlossRgba.clear();
    tab.heightSource = PbrMapSource::None;
    tab.normalSource = PbrMapSource::None;
    tab.glossSource = PbrMapSource::None;
    tab.refStrips = {};
}

void CopyStripMeta(EditorAiStripOutput &dst, const EditorAiStripOutput &src)
{
    dst.present = true;
    dst.edge = src.edge;
    dst.gridCell = src.gridCell;
    dst.width = src.width;
    dst.height = src.height;
    dst.cropU0 = src.cropU0;
    dst.cropV0 = src.cropV0;
    dst.cropU1 = src.cropU1;
    dst.cropV1 = src.cropV1;
}

void ApplyPbrFusionHeightWorkerResult(AiTabData &tab, EditorAiInferenceResult &res, bool isCloud)
{
    tab.rawHeight = std::move(res.rawHeight);
    tab.rawHeightW = tab.rawTexW;
    tab.rawHeightH = tab.rawTexH;
    tab.heightSource = isCloud ? PbrMapSource::CloudGemini : PbrMapSource::LocalGguf;
    tab.heightSmoothCache.valid = false;
    tab.heightSmoothCache.values.clear();
    tab.normalSmoothCache.valid = false;
    tab.normalSmoothCache.values.clear();
    tab.finalHeightRgba.clear();
    tab.finalNormalRgba.clear();
    tab.finalGlossRgba.clear();

    if (!isCloud)
    {
        tab.cloudNormalRgba.clear();
        tab.cloudNormalW = 0u;
        tab.cloudNormalH = 0u;
        tab.cloudGlossRgba.clear();
        tab.cloudGlossW = 0u;
        tab.cloudGlossH = 0u;
        tab.normalSource = PbrMapSource::DerivedFromHeight;
        tab.glossSource = PbrMapSource::SynthesizedLocal;
    }

    for (size_t k = 0u; k < 4u; k++)
    {
        std::vector<uint8_t> prevColor = std::move(tab.refStrips[k].colorRgba);
        std::vector<uint8_t> prevNormal = std::move(tab.refStrips[k].normalRgba);
        tab.refStrips[k] = std::move(res.refStrips[k]);
        if (isCloud && tab.refStrips[k].present)
        {
            tab.refStrips[k].colorRgba = std::move(prevColor);
            tab.refStrips[k].normalRgba = std::move(prevNormal);
        }
    }
}

void ApplyPbrFusionCloudNormalWorkerResult(AiTabData &tab, EditorAiInferenceResult &res)
{
    tab.cloudNormalRgba = std::move(res.rawColorRgba);
    tab.cloudNormalW = tab.rawTexW;
    tab.cloudNormalH = tab.rawTexH;
    tab.normalSource = PbrMapSource::CloudGemini;
    for (size_t k = 0u; k < 4u; k++)
    {
        if (res.refStrips[k].present)
        {
            CopyStripMeta(tab.refStrips[k], res.refStrips[k]);
            tab.refStrips[k].normalRgba = std::move(res.refStrips[k].normalRgba);
        }
        else
        {
            tab.refStrips[k].normalRgba.clear();
        }
    }
}

void ApplyPbrFusionCloudGlossWorkerResult(AiTabData &tab, EditorAiInferenceResult &res)
{
    tab.cloudGlossRgba = std::move(res.rawColorRgba);
    tab.cloudGlossW = tab.rawTexW;
    tab.cloudGlossH = tab.rawTexH;
    tab.glossSource = PbrMapSource::CloudGemini;
    for (size_t k = 0u; k < 4u; k++)
    {
        if (res.refStrips[k].present)
        {
            CopyStripMeta(tab.refStrips[k], res.refStrips[k]);
            tab.refStrips[k].colorRgba = std::move(res.refStrips[k].colorRgba);
        }
        else
        {
            tab.refStrips[k].colorRgba.clear();
        }
    }
}

int PbrTargetForMapKind(EditorAiMapKind kind)
{
    if (kind == EditorAiMapKind::Normals)
        return kPbrTargetNormals;
    if (kind == EditorAiMapKind::Gloss)
        return kPbrTargetGloss;
    return kPbrTargetHeight;
}

bool DidPbrResultLayoutChange(const AiTabData &tab, int tabIdx, uint32_t newW, uint32_t newH,
                              const EditorAiInferenceResult &res)
{
    if (tabIdx != kTabPbrFusion)
    {
        return false;
    }
    return tab.rawTexW != newW || tab.rawTexH != newH ||
           tab.generatedCardinalMask != res.activeCardinalMask;
}

void ApplyPbrFusionWorkerResultKind(AiTabData &tab, EditorAiInferenceResult &res, bool isCloud)
{
    if (res.mapKind == EditorAiMapKind::Height && !res.rawHeight.empty())
    {
        ApplyPbrFusionHeightWorkerResult(tab, res, isCloud);
        return;
    }
    if (res.mapKind == EditorAiMapKind::Normals && !res.rawColorRgba.empty())
    {
        ApplyPbrFusionCloudNormalWorkerResult(tab, res);
        return;
    }
    if (res.mapKind == EditorAiMapKind::Gloss && !res.rawColorRgba.empty())
    {
        ApplyPbrFusionCloudGlossWorkerResult(tab, res);
    }
}

void ApplyCompletedWorkerResultToTab(QrInstance instance, EditorAiDialogState &state,
                                     EditorAiInferenceResult &res, bool rebuildNow = true)
{
    const int tabIdx = std::clamp(state.workerTargetTab, 0, kTabCount - 1);
    AiTabData &tab = state.tabs[size_t(tabIdx)];
    const uint32_t newW = res.outputWidth > 0u ? res.outputWidth : state.width;
    const uint32_t newH = res.outputHeight > 0u ? res.outputHeight : state.height;
    const bool layoutChanged = DidPbrResultLayoutChange(tab, tabIdx, newW, newH, res);
    tab.rawTexW = newW;
    tab.rawTexH = newH;
    tab.providerBadge = std::move(res.providerLabel);
    tab.generatedWithoutReference = (tabIdx == kTabUpscale) && !state.workerUsedReference;
    if (tab.generatedWithoutReference)
    {
        tab.viewMode = 0;
    }
    tab.hasGeneratedOnce = true;
    tab.hasResult = true;
    tab.appliedRelPath.clear();

    if (tabIdx == kTabPbrFusion)
    {
        if (layoutChanged)
        {
            ClearPbrFusionRawState(tab);
        }
        tab.generatedCardinalMask = res.activeCardinalMask;
        ApplyPbrFusionWorkerResultKind(tab, res,
                                       state.workerProvider == EditorAiProvider::GeminiApi);
        if (rebuildNow)
        {
            RecomputePbrReferenceCalibrationsForState(state,
                                                      res.mapKind != EditorAiMapKind::Height);
            RebuildTabResultAndPreview(instance, state, tabIdx);
        }
        return;
    }

    tab.rawHeight = std::move(res.rawHeight);
    tab.rawColorRgba = std::move(res.rawColorRgba);
    if (rebuildNow)
    {
        RebuildTabResultAndPreview(instance, state, tabIdx);
    }
}

struct PbrBatchApplySummary
{
    std::vector<int> appliedPbrTargets;
    bool sawHeight = false;
};

PbrBatchApplySummary ApplyCompletedBatchItems(QrInstance instance, EditorAiDialogState &state,
                                              EditorAiBatchResult &batch)
{
    PbrBatchApplySummary summary;
    for (EditorAiInferenceResult &item : batch.items)
    {
        if (!item.ok)
        {
            continue;
        }
        const bool isPbr = (state.workerTargetTab == kTabPbrFusion);
        if (isPbr)
        {
            summary.appliedPbrTargets.push_back(PbrTargetForMapKind(item.mapKind));
            summary.sawHeight |= (item.mapKind == EditorAiMapKind::Height);
        }
        ApplyCompletedWorkerResultToTab(instance, state, item, !isPbr);
    }
    return summary;
}

void ApplyCompletedPbrBatchToTab(QrInstance instance, EditorAiDialogState &state,
                                 const std::vector<int> &appliedPbrTargets, bool sawHeight)
{
    AiTabData &tab = state.tabs[kTabPbrFusion];
    if (state.workerProvider == EditorAiProvider::GeminiApi)
    {
        const bool currentIncluded =
            std::find(appliedPbrTargets.begin(), appliedPbrTargets.end(), tab.pbrTarget) !=
            appliedPbrTargets.end();
        if (appliedPbrTargets.size() == 1u || !currentIncluded)
        {
            tab.pbrTarget = appliedPbrTargets[0];
            tab.viewMode = tab.pbrTarget;
            if (state.activeTab == kTabPbrFusion)
            {
                RefreshLeftPreviewForActiveTab(instance, state);
            }
        }
    }
    RecomputePbrReferenceCalibrationsForState(state, !sawHeight);
    RebuildTabResultAndPreview(instance, state, kTabPbrFusion);
}

void UpdateErrorAfterBatch(EditorAiDialogState &state, const EditorAiBatchResult &batch,
                           const std::vector<int> &appliedPbrTargets)
{
    if (batch.cancelled)
    {
        state.errorMessage.clear();
    }
    else if (!batch.errorMessage.empty())
    {
        state.errorMessage = batch.errorMessage;
    }
    else if (appliedPbrTargets.empty() && batch.items.empty())
    {
        state.errorMessage = "AI worker inference failed.";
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

    EditorAiBatchResult batch;
    {
        std::lock_guard<std::mutex> lock(state.workerMutex);
        batch = std::move(state.workerOutput);
    }

    const PbrBatchApplySummary summary = ApplyCompletedBatchItems(instance, state, batch);
    if (state.workerTargetTab == kTabPbrFusion && !summary.appliedPbrTargets.empty())
    {
        ApplyCompletedPbrBatchToTab(instance, state, summary.appliedPbrTargets, summary.sawHeight);
    }
    UpdateErrorAfterBatch(state, batch, summary.appliedPbrTargets);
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

struct AiDialogFooterActions
{
    bool generate = false;
    bool apply = false;
    bool applyAll = false;
    bool cancel = false;
    bool resetAll = false;
};

void BuildGenerateButtonInfo(const EditorAiDialogState &state, int tabIdx, std::string &outLabel,
                             std::string &outTooltip, bool &outNoTargetSelected)
{
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    const std::string verb = tab.hasGeneratedOnce ? "Regenerate" : "Generate";
    outNoTargetSelected = false;
    if (tabIdx != kTabPbrFusion || EffectiveProviderForTab(state, tabIdx) != EditorAiProvider::GeminiApi)
    {
        outLabel = verb;
        outTooltip.clear();
        return;
    }

    std::vector<const char *> shortTags;
    std::vector<const char *> fullNames;
    if (tab.pbrGenerateHeight)
    {
        shortTags.push_back("H");
        fullNames.push_back("Height");
    }
    if (tab.pbrGenerateNormals)
    {
        shortTags.push_back("N");
        fullNames.push_back("Normals");
    }
    if (tab.pbrGenerateGloss)
    {
        shortTags.push_back("G");
        fullNames.push_back("Gloss");
    }

    if (fullNames.empty())
    {
        outNoTargetSelected = true;
        outLabel = verb;
        outTooltip = "Select at least one map (Height, Normals, or Gloss) to generate.";
        return;
    }
    if (fullNames.size() == 1u)
    {
        outLabel = verb + " " + fullNames[0];
        outTooltip = std::string("Run Gemini generation for ") + fullNames[0] + " (1 pass).";
        return;
    }
    outLabel = verb + " (";
    outTooltip = "Run Gemini generation in " + std::to_string(fullNames.size()) + " sequential passes: ";
    for (size_t i = 0u; i < shortTags.size(); i++)
    {
        if (i > 0u)
        {
            outLabel += "+";
            outTooltip += ", ";
        }
        outLabel += shortTags[i];
        outTooltip += fullNames[i];
    }
    outLabel += ")";
}

struct PbrReadyMaps
{
    bool hasH = false;
    bool hasN = false;
    bool hasG = false;
    int readyCount = 0;
};

PbrReadyMaps CollectPbrReadyMaps(const AiTabData &tab)
{
    PbrReadyMaps r;
    const size_t expected = size_t(tab.resultWidth) * size_t(tab.resultHeight) * 4u;
    if (expected == 0u)
    {
        return r;
    }
    r.hasH = (tab.finalHeightRgba.size() == expected);
    r.hasN = (tab.finalNormalRgba.size() == expected);
    r.hasG = (tab.finalGlossRgba.size() == expected);
    r.readyCount = (r.hasH ? 1 : 0) + (r.hasN ? 1 : 0) + (r.hasG ? 1 : 0);
    return r;
}

void DrawFooterApplyAllButton(const AiTabData &tab, int tabIdx, bool busy, float btnH,
                              bool &outApplyAll)
{
    if (tabIdx != kTabPbrFusion)
    {
        return;
    }
    const PbrReadyMaps ready = CollectPbrReadyMaps(tab);
    const bool canApplyAll = !busy && tab.hasResult && ready.readyCount >= 2;
    const std::string visibleLbl =
        (ready.readyCount == 2) ? "Apply Ready (2)" : std::string("Apply All");
    const std::string btnId = visibleLbl + "##ai_apply_all";
    ImGui::SameLine();
    ImGui::BeginDisabled(!canApplyAll);
    if (ImGui::Button(btnId.c_str(),
                      ImVec2(EditorGuiFitButtonWidth(visibleLbl.c_str(), 112.0f), btnH)))
    {
        outApplyAll = true;
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Apply ready PBR maps to their material slots:\nHeight: %s\nNormals: %s\n"
                          "Gloss: %s",
                          ready.hasH ? PbrMapSourceLabel(tab.heightSource) : "Not ready",
                          ready.hasN ? PbrMapSourceLabel(tab.normalSource) : "Not ready",
                          ready.hasG ? PbrMapSourceLabel(tab.glossSource) : "Not ready");
    }
    ImGui::EndDisabled();
}

void DrawFooterCancelAndResetButtons(bool busy, float btnH, AiDialogFooterActions &out)
{
    ImGui::SameLine();
    ImGui::BeginDisabled(!busy);
    if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 100.0f), btnH)))
    {
        out.cancel = true;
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
        out.resetAll = true;
    }
    ImGui::PopStyleColor(3);
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("Reset all generation and post-process parameters to defaults.");
    }
    ImGui::EndDisabled();
}

void DrawDialogFooterButtons(const EditorAiDialogState &state, int tabIdx,
                             AiDialogFooterActions &out)
{
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    const AiTabData &tab = state.tabs[size_t(tabIdx)];
    std::string genLabel;
    std::string genTooltip;
    bool noTargetSelected = false;
    BuildGenerateButtonInfo(state, tabIdx, genLabel, genTooltip, noTargetSelected);

    const bool busy = state.generating || state.downloading;
    const float scale = EditorGuiScale();
    const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);

    const std::string genBtnId = genLabel + "##ai_gen_btn";
    ImGui::BeginDisabled(busy || noTargetSelected);
    if (ImGui::Button(genBtnId.c_str(),
                      ImVec2(EditorGuiFitButtonWidth(genLabel.c_str(), 116.0f), btnH)))
    {
        out.generate = true;
    }
    if (!genTooltip.empty() && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        ImGui::SetTooltip("%s", genTooltip.c_str());
    }
    ImGui::EndDisabled();

    const std::string applyLabel =
        (tabIdx == kTabPbrFusion)
            ? (std::string("Apply ") + PbrTargetDisplayName(tab.pbrTarget))
            : std::string("Apply");
    const std::string applyBtnId = applyLabel + "##ai_apply_btn";
    ImGui::SameLine();
    ImGui::BeginDisabled(busy || !tab.hasResult || tab.finalRgba.empty());
    if (ImGui::Button(applyBtnId.c_str(),
                      ImVec2(EditorGuiFitButtonWidth(applyLabel.c_str(), 104.0f), btnH)))
    {
        out.apply = true;
    }
    if (tabIdx == kTabPbrFusion && ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled))
    {
        const PbrMapSource src = ActivePbrMapSource(tab);
        ImGui::SetTooltip("Write %s to %s (%s).", PbrTargetDisplayName(tab.pbrTarget),
                          SlotLabelForAi(TargetSlotForTab(state, tabIdx)),
                          PbrMapSourceLabel(src));
    }
    ImGui::EndDisabled();

    DrawFooterApplyAllButton(tab, tabIdx, busy, btnH, out.applyAll);
    DrawFooterCancelAndResetButtons(busy, btnH, out);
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
        DestroyRefThumbMaterials(instance, state);
        for (int i = 0; i < 9; i++)
        {
            state.neighborNames[size_t(i)].clear();
            state.neighborBuffers[size_t(i)] = {};
        }
        state.styleRefNames.clear();
        state.styleRefBuffers.clear();
        state.bridgeCenterFromNeighbors = false;
        state.showSeamPreview3x3 = false;
        state.pickerSlot = -1;
        state.refFilterBuf[0] = '\0';
        state.refDirty = false;
        AiTabData &pbr = state.tabs[kTabPbrFusion];
        pbr.heightSmoothCache.valid = false;
        pbr.heightSmoothCache.values.clear();
        pbr.normalSmoothCache.valid = false;
        pbr.normalSmoothCache.values.clear();
        pbr.heightCalib = {};
        pbr.normalCalib = {};
        pbr.glossCalib = {};
        pbr.generatedCardinalMask = 0u;
        pbr.refStrips = {};
        pbr.matchRefTone = true;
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
    m_sessionAiRefFilter = m_aiDialog->refFilterBuf;
    JoinAiWorkerIfRunning(*m_aiDialog, true);
    JoinAiDownloadIfRunning(*m_aiDialog, true);
    DestroyDialogMaterial(m_instance, m_aiDialog->deferredDestroyMaterials, m_aiDialog->leftPreviewMat);
    DestroyRefThumbMaterials(m_instance, *m_aiDialog);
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
        "Upscale or Generate",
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
void PopulateAiReferenceCandidates(const EditorMaterialTable &materials,
                                   const std::string &currentMatName,
                                   std::vector<AiRefCandidate> &outCandidates)
{
    outCandidates.clear();
    outCandidates.reserve(materials.Count());
    for (size_t i = 0; i < materials.Count(); i++)
    {
        const std::string &candName = materials.NameAt(i);
        if (candName == currentMatName)
        {
            continue;
        }
        const EditorMaterialParams &candParams = materials.At(i);
        const bool hasAuthored =
            !candParams.baseTexture.empty() || !candParams.normalTexture.empty() ||
            !candParams.heightTexture.empty() || !candParams.glossTexture.empty();
        outCandidates.push_back({ candName, hasAuthored });
    }
    std::sort(outCandidates.begin(), outCandidates.end(),
              [](const AiRefCandidate &a, const AiRefCandidate &b) {
                  if (a.hasAuthored != b.hasAuthored)
                  {
                      return a.hasAuthored;
                  }
                  const size_t n = std::min(a.name.size(), b.name.size());
                  for (size_t i = 0; i < n; i++)
                  {
                      const int ca = std::tolower(static_cast<unsigned char>(a.name[i]));
                      const int cb = std::tolower(static_cast<unsigned char>(b.name[i]));
                      if (ca != cb)
                      {
                          return ca < cb;
                      }
                  }
                  return a.name.size() < b.name.size();
              });
}
void PopulateOpenedDialogSessionRefs(const EditorMaterialTable &materials,
                                     const std::string &matName,
                                     const std::vector<std::string> &recentApplied,
                                     const std::vector<std::string> &sessionStyleRefs,
                                     EditorAiDialogState &state)
{
    for (const std::string &rec : recentApplied)
    {
        if (rec != matName && materials.IndexOf(rec) >= 0)
        {
            state.recentAppliedMaterials.push_back(rec);
        }
    }
    for (const std::string &sr : sessionStyleRefs)
    {
        if (sr != matName && materials.IndexOf(sr) >= 0 && state.styleRefNames.size() < 4u)
        {
            state.styleRefNames.push_back(sr);
        }
    }
}

struct AiSlotBufferOut
{
    uint32_t *width = nullptr;
    uint32_t *height = nullptr;
    std::vector<uint8_t> *rgba = nullptr;
};

struct AiRefLookupCtx
{
    QrInstance instance = nullptr;
    const EditorScene *scene = nullptr;
    const EditorMaterialTable *materials = nullptr;
    std::function<int32_t(const std::string &)> resolveTex;
};

void LoadAiTexSlotBuffer(const AiRefLookupCtx &ctx, const std::string &texPath,
                         const std::string &fallbackName, const AiSlotBufferOut &out)
{
    int32_t idx = !texPath.empty() ? ctx.resolveTex(texPath) : -1;
    if (idx < 0 && !fallbackName.empty())
    {
        idx = ctx.resolveTex(fallbackName);
    }
    if (idx >= 0 && size_t(idx) < ctx.scene->textures.size() &&
        !ctx.scene->textures[size_t(idx)].rgba.empty())
    {
        *out.width = ctx.scene->textures[size_t(idx)].width;
        *out.height = ctx.scene->textures[size_t(idx)].height;
        *out.rgba = ctx.scene->textures[size_t(idx)].rgba;
    }
}

void PopulateOneAiRefBuffer(const AiRefLookupCtx &ctx, const std::string &name,
                            EditorAiRefTextureBuffers &outBuf, QrMaterial &outThumb)
{
    outBuf = {};
    outThumb = QR_NO_MATERIAL;
    if (name.empty())
    {
        return;
    }
    const int32_t refMatIdx = ctx.materials->IndexOf(name);
    if (refMatIdx < 0 || size_t(refMatIdx) >= ctx.materials->Count())
    {
        return;
    }
    outBuf.materialName = name;
    const EditorMaterialParams &refParams = ctx.materials->At(size_t(refMatIdx));
    LoadAiTexSlotBuffer(ctx, refParams.baseTexture, name,
                        { &outBuf.diffuseWidth, &outBuf.diffuseHeight, &outBuf.diffuseRgba });
    if (!refParams.heightTexture.empty())
    {
        LoadAiTexSlotBuffer(ctx, refParams.heightTexture, "",
                            { &outBuf.heightWidth, &outBuf.heightHeight, &outBuf.heightRgba });
    }
    if (!refParams.normalTexture.empty())
    {
        LoadAiTexSlotBuffer(ctx, refParams.normalTexture, "",
                            { &outBuf.normalWidth, &outBuf.normalHeight, &outBuf.normalRgba });
    }
    if (!refParams.glossTexture.empty())
    {
        LoadAiTexSlotBuffer(ctx, refParams.glossTexture, "",
                            { &outBuf.glossWidth, &outBuf.glossHeight, &outBuf.glossRgba });
    }
    if (outBuf.HasDiffuse())
    {
        outThumb = CreateThumb64Material(ctx.instance, outBuf.diffuseRgba, outBuf.diffuseWidth,
                                         outBuf.diffuseHeight);
    }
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
    std::snprintf(state.refFilterBuf, sizeof(state.refFilterBuf), "%s",
                  m_sessionAiRefFilter.c_str());

    PopulateAiReferenceCandidates(m_materials, matName, state.refCandidates);
    PopulateOpenedDialogSessionRefs(m_materials, matName, m_recentAiAppliedMaterials,
                                    m_sessionAiStyleRefs, state);
    if (!state.styleRefNames.empty())
    {
        RefreshAiReferenceMaterialBuffers(state);
    }

    ConfigureInitialDialogTabs(slot, state);
    RefreshLeftPreviewForActiveTab(m_instance, state);
}

QrMaterial EditorApp::ResolveAiCandidatePreviewMat(const std::string &matName, int32_t &loadsBudget)
{
    if (matName.empty())
    {
        return QR_NO_MATERIAL;
    }
    std::string texName = matName;
    const int32_t matIdx = m_materials.IndexOf(matName);
    if (matIdx >= 0 && size_t(matIdx) < m_materials.Count())
    {
        const EditorMaterialParams &mat = m_materials.At(size_t(matIdx));
        if (!mat.baseTexture.empty())
        {
            texName = mat.baseTexture;
        }
    }
    int32_t texIdx = TextureIndexByName(texName);
    if (texIdx < 0 && loadsBudget > 0)
    {
        --loadsBudget;
        texIdx = ResolveOrLoadTexture(texName);
    }
    if (texIdx < 0 && texName != matName)
    {
        texIdx = TextureIndexByName(matName);
        if (texIdx < 0 && loadsBudget > 0)
        {
            --loadsBudget;
            texIdx = ResolveOrLoadTexture(matName);
        }
    }
    if (texIdx >= 0 && size_t(texIdx) < m_textureMaterials.size())
    {
        return m_textureMaterials[size_t(texIdx)];
    }
    return QR_NO_MATERIAL;
}

void EditorApp::RefreshAiReferenceMaterialBuffers(EditorAiDialogState &state)
{
    DestroyRefThumbMaterials(m_instance, state);
    m_sessionAiStyleRefs.clear();
    for (const std::string &sr : state.styleRefNames)
    {
        if (!sr.empty() && m_sessionAiStyleRefs.size() < 4u)
        {
            m_sessionAiStyleRefs.push_back(sr);
        }
    }

    const AiRefLookupCtx ctx{
        m_instance,
        &m_scene,
        &m_materials,
        [this](const std::string &n) { return ResolveOrLoadTexture(n); },
    };
    for (int cell = 0; cell < 9; cell++)
    {
        if (cell == kEditorAiGridCenter)
        {
            state.neighborBuffers[size_t(cell)] = {};
            state.neighborThumbMats[size_t(cell)] = QR_NO_MATERIAL;
            continue;
        }
        PopulateOneAiRefBuffer(ctx, state.neighborNames[size_t(cell)],
                               state.neighborBuffers[size_t(cell)],
                               state.neighborThumbMats[size_t(cell)]);
    }

    state.styleRefBuffers.resize(state.styleRefNames.size());
    state.styleRefThumbMats.assign(state.styleRefNames.size(), QR_NO_MATERIAL);
    for (size_t i = 0u; i < state.styleRefNames.size(); i++)
    {
        PopulateOneAiRefBuffer(ctx, state.styleRefNames[i], state.styleRefBuffers[i],
                               state.styleRefThumbMats[i]);
    }
}

namespace
{
void ResetTabGeneratedResultKeepAppliedPath(QrInstance instance, EditorAiDialogState &state,
                                            int tabIdx)
{
    AiTabData &t = state.tabs[size_t(tabIdx)];
    DestroyDialogMaterial(instance, state.deferredDestroyMaterials, t.resultPreviewMat);
    t.hasGeneratedOnce = false;
    t.hasResult = false;
    t.generatedWithoutReference = false;
    t.rawTexW = 0u;
    t.rawTexH = 0u;
    t.resultWidth = 0u;
    t.resultHeight = 0u;
    t.displayPreviewWidth = 0u;
    t.displayPreviewHeight = 0u;
    t.rawColorRgba.clear();
    t.finalRgba.clear();
    t.displayPreviewRgba.clear();
}

bool HasAnySelfReference(const EditorAiDialogState &state)
{
    for (int i = 0; i < 9; i++)
    {
        if (i != kEditorAiGridCenter && state.neighborNames[size_t(i)] == state.materialName)
        {
            return true;
        }
    }
    return std::find(state.styleRefNames.begin(), state.styleRefNames.end(),
                     state.materialName) != state.styleRefNames.end();
}

bool SyncDialogBaseFromAppliedOverride(QrInstance instance, EditorAiDialogState &state,
                                       const std::string &relPath, uint32_t outW, uint32_t outH,
                                       std::vector<uint8_t> appliedRgba)
{
    if (outW == 0u || outH == 0u || appliedRgba.size() != size_t(outW) * size_t(outH) * 4u)
    {
        return false;
    }
    state.diffuseName = relPath;
    state.width = outW;
    state.height = outH;
    state.diffuseRgba = std::move(appliedRgba);
    ResetTabGeneratedResultKeepAppliedPath(instance, state, kTabUpscale);
    ResetTabGeneratedResultKeepAppliedPath(instance, state, kTabDelight);
    RefreshLeftPreviewForActiveTab(instance, state);
    return HasAnySelfReference(state);
}
} // namespace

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
    auto pushRecent = [&](const std::string &name) {
        if (name.empty())
            return;
        m_recentAiAppliedMaterials.erase(
            std::remove(m_recentAiAppliedMaterials.begin(), m_recentAiAppliedMaterials.end(), name),
            m_recentAiAppliedMaterials.end());
        m_recentAiAppliedMaterials.insert(m_recentAiAppliedMaterials.begin(), name);
        if (m_recentAiAppliedMaterials.size() > 6u)
            m_recentAiAppliedMaterials.resize(6u);
    };
    pushRecent(state.materialName);
    PrintMessage(("ai texture applied: " + state.materialName + " -> " + relPath).c_str(), this);
    Notify("AI generated " + relPath);
    tab.appliedRelPath = relPath;
    if (outSlot == EditorTextureSlot::Base &&
        SyncDialogBaseFromAppliedOverride(m_instance, state, relPath, outW, outH, tab.finalRgba))
    {
        RefreshAiReferenceMaterialBuffers(state);
    }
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

namespace
{
void PushRecentAiAppliedMaterial(std::vector<std::string> &recent, const std::string &name)
{
    if (name.empty())
    {
        return;
    }
    recent.erase(std::remove(recent.begin(), recent.end(), name), recent.end());
    recent.insert(recent.begin(), name);
    if (recent.size() > 6u)
    {
        recent.resize(6u);
    }
}

struct PbrApplyEntry
{
    EditorAiMapKind kind = EditorAiMapKind::Height;
    EditorApp::EditorTextureSlot slot = EditorApp::EditorTextureSlot::Height;
    const std::vector<uint8_t> *rgba = nullptr;
    std::string relPath;
};

std::vector<PbrApplyEntry *> CollectReadyPbrApplyEntries(AiTabData &tab,
                                                         const std::string &materialName,
                                                         uint32_t outW, uint32_t outH,
                                                         std::array<PbrApplyEntry, 3> &candidates)
{
    const size_t expectedBytes = size_t(outW) * size_t(outH) * 4u;
    candidates = { {
        { EditorAiMapKind::Height, EditorApp::EditorTextureSlot::Height, &tab.finalHeightRgba,
          {} },
        { EditorAiMapKind::Normals, EditorApp::EditorTextureSlot::Normals, &tab.finalNormalRgba,
          {} },
        { EditorAiMapKind::Gloss, EditorApp::EditorTextureSlot::Gloss, &tab.finalGlossRgba,
          {} },
    } };
    std::vector<PbrApplyEntry *> ready;
    if (expectedBytes == 0u)
    {
        return ready;
    }
    for (PbrApplyEntry &c : candidates)
    {
        if (c.rgba->size() == expectedBytes)
        {
            c.relPath = BuildGeneratedTextureRelativePath(materialName, c.kind);
            ready.push_back(&c);
        }
    }
    return ready;
}

std::string JoinPbrRelPaths(const std::vector<PbrApplyEntry *> &ready)
{
    std::string combined;
    for (size_t i = 0u; i < ready.size(); i++)
    {
        if (i > 0u)
        {
            combined += " + ";
        }
        combined += ready[i]->relPath;
    }
    return combined;
}
} // namespace

void EditorApp::ApplyGeneratedAiAllPbrMapsToMaterial(EditorAiDialogState &state)
{
    PersistDialogParamsQuietly(state);
    AiTabData &tab = state.tabs[kTabPbrFusion];
    const uint32_t outW = tab.resultWidth > 0u ? tab.resultWidth : state.width;
    const uint32_t outH = tab.resultHeight > 0u ? tab.resultHeight : state.height;

    std::array<PbrApplyEntry, 3> candidates{};
    const std::vector<PbrApplyEntry *> ready =
        CollectReadyPbrApplyEntries(tab, state.materialName, outW, outH, candidates);
    if (ready.empty())
    {
        state.errorMessage = "No PBR maps are ready to apply.";
        return;
    }

    const std::string outRoot =
        ResolveAiOutputRootDir(m_gamePath, m_sessionPaths.materials, m_scenePath);
    for (const PbrApplyEntry *e : ready)
    {
        if (!WriteSingleAiTga(outRoot, e->relPath, outW, outH, *e->rgba, state.errorMessage))
        {
            return;
        }
    }

    m_assets.AddDirectory(outRoot);
    for (const PbrApplyEntry *e : ready)
    {
        RegisterOrUpdateGeneratedTexture(e->relPath, outW, outH, *e->rgba);
    }

    if (state.materialIndex >= 0 && size_t(state.materialIndex) < m_materials.Count())
    {
        EditorMaterialParams &matParams = m_materials.At(size_t(state.materialIndex));
        for (const PbrApplyEntry *e : ready)
        {
            AssignMaterialSlotTexture(matParams, e->slot, e->relPath);
        }
        MarkMaterialEdited(state.materialIndex);
    }

    PushRecentAiAppliedMaterial(m_recentAiAppliedMaterials, state.materialName);
    const std::string combined = JoinPbrRelPaths(ready);
    PrintMessage(("ai texture applied: " + state.materialName + " -> " + combined).c_str(), this);
    Notify("AI generated " + combined);
    tab.appliedRelPath = combined;
}

namespace
{
void SetupAiDialogWindowLayout()
{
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
}

void ApplyAiDialogResetScroll(EditorAiDialogState &state)
{
    if (state.resetScrollOnOpen)
    {
        ImGui::SetScrollY(0.0f);
        state.resetScrollOnOpen = false;
    }
}

void ArmResetAllConfirmIfRequested(EditorAiDialogState &state, bool requested)
{
    if (requested && !state.generating && !state.downloading)
    {
        state.openResetConfirmModal = true;
    }
}

void HandleAiDialogRefDirty(QrInstance instance, EditorAiDialogState &state,
                            const std::function<void()> &refreshRefs)
{
    if (!state.refDirty)
    {
        return;
    }
    state.refDirty = false;
    refreshRefs();
    if (state.tabs[kTabPbrFusion].hasResult)
    {
        RecomputePbrReferenceCalibrationsForState(state);
        RebuildTabResultAndPreview(instance, state, kTabPbrFusion);
    }
    if (state.showSeamPreview3x3 && state.tabs[kTabUpscale].hasResult)
    {
        RebuildTabResultAndPreview(instance, state, kTabUpscale);
    }
}

void CancelAiDialogActiveJobs(EditorAiDialogState &state)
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

void PersistSystemGeminiApiKey(const char *keyBuf, std::string &savedKey, std::string &outNotice,
                               std::string &outError, EditorAiDialogState *openDialog)
{
    EditorAiLocalConfig freshCfg;
    std::string loadErr;
    LoadEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), freshCfg, loadErr);
    freshCfg.geminiApiKey = keyBuf;
    std::string saveErr;
    if (!SaveEditorAiLocalConfig(DefaultEditorAiLocalConfigPath(), freshCfg, saveErr))
    {
        outError = saveErr;
        outNotice.clear();
        return;
    }
    savedKey = freshCfg.geminiApiKey;
    outError.clear();
    outNotice = freshCfg.geminiApiKey.empty() ? "Cleared saved API key" : "Saved locally";
    if (openDialog != nullptr)
    {
        openDialog->localConfig.geminiApiKey = freshCfg.geminiApiKey;
        openDialog->errorMessage.clear();
    }
}

void RenderSystemAiProviderStatus(const std::string &error, const std::string &notice,
                                  const std::string &savedKey)
{
    EditorAiLocalConfig envCfg;
    envCfg.geminiApiKey = savedKey;
    if (!error.empty())
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.95f, 0.45f, 0.35f, 1.0f));
        ImGui::TextUnformatted(error.c_str());
        ImGui::PopStyleColor();
    }
    else if (!notice.empty())
    {
        ImGui::TextDisabled("%s (%s)", notice.c_str(),
                            DefaultEditorAiLocalConfigPath().string().c_str());
    }
    else if (savedKey.empty() && !ResolveEffectiveGeminiApiKey(envCfg).empty())
    {
        ImGui::TextDisabled("Using GEMINI_API_KEY environment variable.");
    }
    else
    {
        ImGui::TextDisabled("Stored only in your local user config.");
    }
}
} // namespace

void EditorApp::DrawAiTextureGeneratorDialog()
{
    if (!IsAiTextureDialogOpen())
    {
        return;
    }
    EditorAiDialogState &state = *m_aiDialog;
    PollModelDownloadCompletion(state);
    PollGenerationWorkerCompletion(m_instance, state);
    SetupAiDialogWindowLayout();

    const float scale = EditorGuiScale();
    bool windowOpen = true;
    bool triggerDownload = false;
    AiDialogFooterActions actions;

    if (ImGui::Begin("AI Texture Generator", &windowOpen,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        const float dialogHeight = ImGui::GetWindowHeight();
        const EditorTextureSlot curSlot = TargetSlotForTab(state, state.activeTab);
        const char *slotPrefix = (state.activeTab == kTabPbrFusion) ? "Active Slot" : "Target";
        ImGui::TextDisabled("Material: %s  |  %s: %s", state.materialName.c_str(), slotPrefix,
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
            ApplyAiDialogResetScroll(state);
            DrawTabConfigBar(m_instance, state, state.activeTab, triggerDownload,
                             [this](const std::string &name, int32_t &budget) {
                                 return ResolveAiCandidatePreviewMat(name, budget);
                             });
            m_sessionAiRefFilter = state.refFilterBuf;
            HandleAiDialogRefDirty(
                m_instance, state, [this, &state]() { RefreshAiReferenceMaterialBuffers(state); });
            ImGui::Spacing();
            ImGui::Separator();
            ImGui::Spacing();
            DrawPbrMapProvenanceBanner(m_instance, state);
            DrawDualPreviewSection(m_instance, state, state.activeTab, dialogHeight);
            DrawInstantAdjustmentsSection(m_instance, state, state.activeTab);
        }
        ImGui::EndChild();
        DrawGenerationStatusAndErrors(state, state.activeTab);
        DrawDialogFooterButtons(state, state.activeTab, actions);
        ArmResetAllConfirmIfRequested(state, actions.resetAll);
        DrawResetConfirmModal(m_instance, state);
    }
    ImGui::End();

    if (!windowOpen)
    {
        ShutdownAiTextureGeneratorDialog();
    }
    else if (actions.cancel)
    {
        CancelAiDialogActiveJobs(state);
    }
    else if (triggerDownload)
    {
        LaunchModelDownloadWorker(state);
    }
    else if (actions.generate)
    {
        LaunchGenerationWorker(state);
    }
    else if (actions.applyAll && state.activeTab == kTabPbrFusion &&
             state.tabs[kTabPbrFusion].hasResult)
    {
        ApplyGeneratedAiAllPbrMapsToMaterial(state);
    }
    else if (actions.apply && state.tabs[size_t(state.activeTab)].hasResult)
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
    if (ImGui::Button("Save", ImVec2(saveW, 0.0f)) || deactivatedSave)
    {
        PersistSystemGeminiApiKey(m_sysGeminiApiKeyBuf, m_sysGeminiApiKeySaved,
                                  m_sysAiProviderNotice, m_sysAiProviderError, m_aiDialog.get());
    }

    ImGui::SetCursorPosX(startX + labelW);
    ImGui::PushTextWrapPos(startX + availW);
    RenderSystemAiProviderStatus(m_sysAiProviderError, m_sysAiProviderNotice,
                                 m_sysGeminiApiKeySaved);
    ImGui::PopTextWrapPos();
    ImGui::Spacing();
}
