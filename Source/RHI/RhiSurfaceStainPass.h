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
#include <vector>

#include <nvrhi/vulkan.h>
#include <qray/qray.h>

#include "../Common.h"

namespace qray
{

struct ShTracedDecal;

namespace rhi
{
class RhiFrameContext;
}

class RhiSurfaceStainPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_TILES = 1024u;
    static constexpr uint32_t TILE_RES = 64u;
    static constexpr uint32_t TILE_GUTTER = 4u;
    static constexpr uint32_t TILE_INTERIOR = 56u;
    static constexpr uint32_t MIP_COUNT = 3u;
    static constexpr uint32_t HASH_CAPACITY = 16384u;
    static constexpr uint32_t MAX_GPU_EVENTS = 1024u;
    static constexpr uint32_t MAX_CPU_EVENTS = 128u;
    static constexpr uint32_t MAX_TILE_STAMPS = 4096u;
    static constexpr uint32_t COUNTER_UINTS = 16u;
    static constexpr uint32_t BRUSH_ATLAS_RES = 256u;
    static constexpr uint32_t DECAY_TILES_PER_FRAME = 256u;
    static constexpr uint32_t MAX_WATER_WET_VOLUMES = QR_MAX_MEDIUM_VOLUMES;
    static constexpr uint32_t MAX_TRACED_DECALS = 1024u;

    struct alignas(16) ShWaterWetVolume
    {
        float invRow0[4];
        float invRow1[4];
        float invRow2[4];
        float aabbMin[4];
        float aabbMax[4];
    };

    struct alignas(16) ShStainHashEntry
    {
        uint32_t keyLo;
        uint32_t keyHi;
        uint32_t tileIndex;
        uint32_t pad;
    };

    struct alignas(16) ShSurfaceStainEvent
    {
        float posAndRadius[4];
        float normalAndSeed[4];
        float velAndKind[4];
        float colorAndOpacity[4];
        float surfaceProps[4];
    };

    struct alignas(16) ShExpandedTileStamp
    {
        uint32_t keyAndLink[4];
        float centerAndInvRad[4];
        float axisAndSurf[4];
        float colorAndOpacity[4];
    };

    struct alignas(16) ShStainTileMeta
    {
        uint32_t keyLo;
        uint32_t keyHi;
        uint32_t flags;
        uint32_t lastUsedSeq;
        float lastDecayTime;
        uint32_t dirtyStampMark;
        float lastHeatDecayTime;
        uint32_t pad1;
    };

    struct alignas(16) UpdateParams
    {
        uint32_t cpuEventCount;
        uint32_t decayCursor;
        uint32_t decayTileCount;
        float simTime;
        float wetDecayRate;
        float heatDecayRate;
        float minDecayStepSec;
        float minHeatDecayStepSec;
    };

    struct CreateInfo
    {
        nvrhi::IDevice *pDevice = nullptr;
        rhi::RhiFrameContext *pFrameContext = nullptr;
        const char *pShaderFolderPath = nullptr;
        PrintFunction pfnPrint = {};
    };

    struct UpdateInputs
    {
        uint32_t frameIndex = 0u;
        float dt = 0.0f;
        bool hasGpuStainCandidates = false;
        const QrSurfaceStainInfo *pCpuStains = nullptr;
        uint32_t cpuStainCount = 0u;
        float wetDecayRate = 0.018f;
        float heatDecayRate = 0.11f;
        float minDecayStepSec = 0.28f;
        float minHeatDecayStepSec = 0.045f;
        uint32_t decayTilesPerFrame = DECAY_TILES_PER_FRAME;
    };

    RhiSurfaceStainPass();
    ~RhiSurfaceStainPass();

    RhiSurfaceStainPass(const RhiSurfaceStainPass &) = delete;
    RhiSurfaceStainPass(RhiSurfaceStainPass &&) noexcept = delete;
    RhiSurfaceStainPass &operator=(const RhiSurfaceStainPass &) = delete;
    RhiSurfaceStainPass &operator=(RhiSurfaceStainPass &&) noexcept = delete;

    static void GenerateBrushAtlas(std::vector<uint8_t> &outRgba);

    bool Create(const CreateInfo &info);
    bool IsCreated() const { return created; }
    bool AreFullResourcesAllocated() const { return fullResourcesAllocated; }
    void SetOnResourcesAllocated(std::function<void()> callback);
    void RequestClear();
    QrSurfaceStainStats GetStats() const { return cachedStats; }
    uint32_t GetDirtyTilesLastFrame() const { return cachedDirtyTilesLastFrame; }
    bool DidLastFrameDispatchWork() const { return lastFrameDispatchedWork; }

    void PrepareForFrame(nvrhi::ICommandList *pCommandList);
    bool Update(nvrhi::ICommandList *pCommandList, const UpdateInputs &inputs);
    void UpdateWaterWetVolumes(nvrhi::ICommandList *pCommandList,
                               const QrMediumVolume *pVolumes,
                               uint32_t count,
                               const float worldUp[3],
                               uint64_t version);
    void UpdateTracedDecals(nvrhi::ICommandList *pCommandList,
                            const ShTracedDecal *pDecals,
                            uint32_t count);
    void ReleaseTargets();

    nvrhi::IBuffer *GetCountersBuffer() const { return countersBuffer.Get(); }
    nvrhi::IBuffer *GetHashTableBuffer() const { return hashTableBuffer.Get(); }
    nvrhi::IBuffer *GetGpuEventBuffer() const { return gpuEventBuffer.Get(); }
    nvrhi::IBuffer *GetTileMetaBuffer() const { return tileMetaBuffer.Get(); }
    nvrhi::IBuffer *GetWaterWetVolumesBuffer() const { return waterWetVolumesBuffer.Get(); }
    nvrhi::IBuffer *GetTracedDecalsBuffer() const { return tracedDecalsBuffer.Get(); }
    nvrhi::ITexture *GetAlbedoTexture() const { return stainAlbedoTex.Get(); }
    nvrhi::ITexture *GetSurfaceTexture() const { return stainSurfaceTex.Get(); }
    nvrhi::ISampler *GetSampler() const { return stainSampler.Get(); }

private:
    bool LoadShaders();
    bool CreateLayouts();
    bool CreatePlaceholderResources();
    bool CreateResources();
    bool EnsureFullResourcesAllocated(nvrhi::ICommandList *pCommandList);
    bool CreateSlotResources();
    bool CreatePipelines();
    bool CreateBindingSets();
    void InitializePlaceholderResources(nvrhi::ICommandList *pCommandList);
    void ReadCompletedStats(uint32_t slotIndex);
    void FlushPendingStatsReadback(nvrhi::ICommandList *pCommandList, uint32_t slot);
    bool EvaluateDecayRun(const UpdateInputs &inputs, uint32_t cpuCount, bool cpuHasDynamic,
                          float dtClamped, uint32_t &outTilesPerFrame);
    void DispatchStainWork(nvrhi::ICommandList *pCommandList,
                           uint32_t slot,
                           bool hasNewEventsPossible,
                           bool runDecay,
                           uint32_t tilesPerFrame,
                           float dtClamped);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    std::string shaderFolderPath;
    PrintFunction print;
    std::function<void()> onResourcesAllocated;
    bool created = false;
    bool fullResourcesAllocated = false;
    bool placeholderInitialized = false;
    bool initialized = false;
    bool pendingClear = false;
    bool lastFrameDispatchedWork = false;
    bool cachedHasAnyStains = false;

    double stainClockSeconds = 0.0;
    uint32_t decayCursor = 0u;
    uint32_t seedCounter = 1u;
    float decayGraceSeconds = 0.0f;
    uint32_t remainingDecaySweepFrames = 0u;
    uint32_t pendingStatsFrames = 0u;
    uint32_t cachedDirtyTilesLastFrame = 0u;
    QrSurfaceStainStats cachedStats = { 0u, MAX_TILES };

    nvrhi::ShaderHandle expandShader;
    nvrhi::ShaderHandle decayShader;
    nvrhi::ShaderHandle allocShader;
    nvrhi::ShaderHandle stampShader;
    nvrhi::ShaderHandle mipGenShader;

    nvrhi::BindingLayoutHandle expandLayout;
    nvrhi::BindingLayoutHandle decayLayout;
    nvrhi::BindingLayoutHandle allocLayout;
    nvrhi::BindingLayoutHandle stampLayout;
    nvrhi::BindingLayoutHandle mipGenLayout;

    nvrhi::ComputePipelineHandle expandPipeline;
    nvrhi::ComputePipelineHandle decayPipeline;
    nvrhi::ComputePipelineHandle allocPipeline;
    nvrhi::ComputePipelineHandle stampPipeline;
    nvrhi::ComputePipelineHandle mipGenPipeline;

    nvrhi::TextureHandle stainAlbedoTex;
    nvrhi::TextureHandle stainSurfaceTex;
    nvrhi::TextureHandle stainBrushAtlasTex;
    nvrhi::SamplerHandle stainSampler;

    nvrhi::BufferHandle countersBuffer;
    nvrhi::BufferHandle hashTableBuffer;
    nvrhi::BufferHandle gpuEventBuffer;
    nvrhi::BufferHandle expandedStampsBuffer;
    nvrhi::BufferHandle tileMetaBuffer;
    nvrhi::BufferHandle tileHeadBuffer;
    nvrhi::BufferHandle dirtyTileListBuffer;
    nvrhi::BufferHandle pendingFreeListBuffer;
    nvrhi::BufferHandle freeTileStackBuffer;
    nvrhi::BufferHandle dispatchArgsBuffer;
    nvrhi::BufferHandle waterWetVolumesBuffer;
    nvrhi::BufferHandle tracedDecalsBuffer;

    bool hasUploadedWaterWet = false;
    uint64_t uploadedWaterWetVersion = 0u;
    float uploadedWaterWetWorldUp[3] = { 0.0f, 0.0f, 1.0f };
    uint32_t lastUploadedTracedDecalCount = 0u;

    nvrhi::BufferHandle updateParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle cpuEventBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle statsReadbackBuffers[MAX_FRAMES_IN_FLIGHT];
    bool statsReadbackPending[MAX_FRAMES_IN_FLIGHT] = {};

    nvrhi::BindingSetHandle expandSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle decaySets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle allocSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle stampSet;
    nvrhi::BindingSetHandle mipGenSet;
};

static_assert(sizeof(RhiSurfaceStainPass::ShStainHashEntry) == 16, "ShStainHashEntry must be 16 bytes");
static_assert(sizeof(RhiSurfaceStainPass::ShSurfaceStainEvent) == 80, "ShSurfaceStainEvent must be 80 bytes");
static_assert(sizeof(RhiSurfaceStainPass::ShExpandedTileStamp) == 64, "ShExpandedTileStamp must be 64 bytes");
static_assert(sizeof(RhiSurfaceStainPass::ShStainTileMeta) == 32, "ShStainTileMeta must be 32 bytes");
static_assert(sizeof(RhiSurfaceStainPass::UpdateParams) == 32, "UpdateParams must be 32 bytes");
static_assert(sizeof(RhiSurfaceStainPass::ShWaterWetVolume) == 80, "ShWaterWetVolume must be 80 bytes");

} // namespace qray
