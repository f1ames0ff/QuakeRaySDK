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
#include <mutex>
#include <string>
#include <vector>

#include <nvrhi/nvrhi.h>
#include <qray/qray.h>

#include "../Common.h"
#include "../LiquidWaveMesh.h"

namespace qray
{

namespace rhi
{
class RhiFrameContext;
}

class RhiLiquidWavePass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t MAX_TILES = 128u;
    static constexpr uint32_t TILE_RES = 64u;
    static constexpr uint32_t MIP_COUNT = 3u;
    static constexpr uint32_t HASH_CAPACITY = 1024u;
    static constexpr uint32_t MAX_CPU_IMPULSES = 128u;
    static constexpr uint32_t MAX_GPU_IMPULSES = 256u;
    static constexpr uint32_t COUNTER_UINTS = 4u;
    static constexpr uint32_t MAX_AUTO_SPLASHES_PER_FRAME = 8u;
    static constexpr uint32_t MAX_RECENT_SPLASH_SPOTS = 64u;
    static constexpr uint32_t MAX_HOST_AUTO_SPLASHES = 32u;

    struct alignas(16) ShLiquidWaveHashEntry
    {
        uint32_t keyLo;
        uint32_t keyHi;
        uint32_t tileIndex;
        uint32_t pad;
    };

    struct alignas(16) ShLiquidWaveTileMeta
    {
        uint32_t keyLo;
        uint32_t keyHi;
        uint32_t allocStep;
        uint32_t lastActiveStep;
        float planeHeight;
        float waveSpeed;
        float damping;
        float maxAmplitude;
        uint32_t mediumKind;
        uint32_t flags;
        uint32_t pad0;
        uint32_t pad1;
    };

    struct alignas(16) ShLiquidWaveImpulse
    {
        float posAndRadius[4];
        float velAndStrength[4];
        uint32_t mediumFlagsAndPad[4];
    };

    struct alignas(16) AllocSimParams
    {
        float worldUpAndScalar[4];
        float axisXAndTime[4];
        float axisYAndCpuCount[4];
        uint32_t stepAndLimits[4];
    };

    struct alignas(16) DisplaceParams
    {
        float worldUpAndRing[4];
        float axisXAndRestCount[4];
        float axisYAndTime[4];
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
        uint32_t staticGeneration = 0u;
        const LiquidWaveBuildResult *pWaveBuild = nullptr;
        const std::vector<LiquidWakeMoverBounds> *pMovers = nullptr;
        const QrLiquidWaveImpulseInfo *pCpuImpulses = nullptr;
        uint32_t cpuImpulseCount = 0u;
        float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
        float cameraPos[3] = {};
        bool hasCameraPos = false;
        float dt = 0.0f;
        float simTime = 0.0f;
        nvrhi::IBuffer *pStaticVertexDataBuffer = nullptr;
        uint32_t activeRing = 0u;
        bool hasActiveGpuParticleImpulses = true;
    };

    static constexpr uint32_t kActiveWaveFramesOnImpulse = 240u;

    RhiLiquidWavePass();
    ~RhiLiquidWavePass();

    RhiLiquidWavePass(const RhiLiquidWavePass &) = delete;
    RhiLiquidWavePass(RhiLiquidWavePass &&) noexcept = delete;
    RhiLiquidWavePass &operator=(const RhiLiquidWavePass &) = delete;
    RhiLiquidWavePass &operator=(RhiLiquidWavePass &&) noexcept = delete;

    bool Create(const CreateInfo &info);
    bool IsCreated() const { return created; }
    bool AreFullResourcesAllocated() const { return fullResourcesAllocated; }
    bool IsReadyForParallel(bool hasPools) const { return created && (!hasPools || fullResourcesAllocated); }
    void SetOnResourcesAllocated(std::function<void()> callback);
    void RequestClear();

    void Update(nvrhi::ICommandList *pCommandList, const UpdateInputs &inputs);
    void ConsumeAutoSplashEvents(std::vector<LiquidAutoSplashEvent> &outEvents);
    void ConsumeHostAutoSplashEvents(std::vector<LiquidAutoSplashEvent> &outEvents);
    void ReleaseTargets();
    bool DidUpdateLastFrame() const { return updatedLastFrame; }

    uint32_t GetActiveAtlasIndex() const { return pingPongIndex; }
    nvrhi::IBuffer *GetCountersBuffer() const { return countersBuffer.Get(); }
    nvrhi::IBuffer *GetHashTableBuffer() const { return hashTableBuffer.Get(); }
    nvrhi::IBuffer *GetTileMetaBuffer() const { return tileMetaBuffer.Get(); }
    nvrhi::ITexture *GetAtlasTexture(uint32_t idx) const { return waveAtlas[idx & 1u].Get(); }
    nvrhi::ISampler *GetSampler() const { return waveSampler.Get(); }
    nvrhi::IBuffer *GetGpuImpulseCounterBuffer() const { return gpuImpulseCounterBuffer.Get(); }
    nvrhi::IBuffer *GetGpuImpulseBuffer() const { return gpuImpulseBuffer.Get(); }

private:
    bool LoadShaders();
    bool CreateLayouts();
    bool CreatePlaceholderResources();
    bool CreatePlaceholderBuffers();
    bool CreatePlaceholderPerFrameResources();
    bool CreateResources();
    bool EnsureFullResourcesAllocated();
    bool CreatePerFrameResources();
    bool CreatePipelines();
    bool CreateStaticBindingSets();
    void RecordPlaceholderInit(nvrhi::ICommandList *pCommandList);
    void RecordClearState(nvrhi::ICommandList *pCommandList);
    bool UploadStaticMeshDataIfChanged(nvrhi::ICommandList *pCommandList,
                                       uint32_t staticGeneration,
                                       const LiquidWaveBuildResult *pWaveBuild);
    bool EnsureDisplaceSet(uint32_t slot, uint32_t atlasIdx, nvrhi::IBuffer *pStaticVertexDataBuffer);
    void BuildGpuImpulseList(const UpdateInputs &inputs,
                             const LiquidWaveBuildResult *pBuild,
                             std::vector<ShLiquidWaveImpulse> &outImpulses);
    void DispatchWaveSimulation(nvrhi::ICommandList *pCommandList, uint32_t slot, bool hasPoolsOrImpulses);
    void DispatchVertexDisplacement(nvrhi::ICommandList *pCommandList,
                                    uint32_t slot,
                                    const UpdateInputs &inputs,
                                    const AllocSimParams &ap);
    bool EnsureReadyForUpdate(nvrhi::ICommandList *pCommandList, const UpdateInputs &inputs);
    bool PrepareWaveImpulsesForUpdate(nvrhi::ICommandList *pCommandList,
                                      const UpdateInputs &inputs,
                                      bool clearedOrRebuilt,
                                      uint32_t &outCpuImpulseCount);
    AllocSimParams BuildWaveAllocSimParams(const UpdateInputs &inputs, uint32_t cpuImpulseCount);
    void DispatchWaveStep(nvrhi::ICommandList *pCommandList,
                          const UpdateInputs &inputs,
                          uint32_t cpuImpulseCount);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    std::string shaderFolderPath;
    PrintFunction print;
    std::function<void()> onResourcesAllocated;
    bool created = false;
    bool fullResourcesAllocated = false;
    bool placeholderNeedGpuInit = true;
    bool needGpuInit = true;
    bool pendingClear = false;
    uint32_t pingPongIndex = 0u;
    uint32_t simStepSeq = 0u;
    uint32_t lastUploadedStaticGeneration = 0u;
    uint32_t uploadedRestVertexCount = 0u;
    uint32_t activeWaveFramesRemaining = 0u;
    bool updatedLastFrame = false;
    LiquidWakeCameraState cameraState = {};

    std::vector<QrLiquidWaveImpulseInfo> mergedImpulsesScratch;
    std::vector<ShLiquidWaveImpulse> gpuImpulsesScratch;
    std::vector<LiquidAutoSplashEvent> rawAutoSplashesScratch;
    std::vector<LiquidAutoSplashEvent> pendingAutoSplashEvents;
    std::mutex hostSplashMutex;
    std::vector<LiquidAutoSplashEvent> pendingHostAutoSplashes;

    struct RecentSplashSpot
    {
        float pos[3] = {};
        float time = -1e9f;
        float sizeScale = 1.0f;
        bool explicitHost = false;
    };
    std::array<RecentSplashSpot, MAX_RECENT_SPLASH_SPOTS> recentSplashSpots = {};
    uint32_t recentSplashCursor = 0u;
    float lastSplashSimTime = -1e9f;

    void ResetSplashDedupState();
    void RecordRecentSplashSpot(const float pos[3], float simTime, bool explicitHost, float sizeScale);
    bool ShouldSuppressAutoSplash(const LiquidAutoSplashEvent &ev, float simTime) const;

    nvrhi::ShaderHandle allocShader;
    nvrhi::ShaderHandle simShader;
    nvrhi::ShaderHandle mipGenShader;
    nvrhi::ShaderHandle displaceShader;

    nvrhi::BindingLayoutHandle allocLayout;
    nvrhi::BindingLayoutHandle simLayout;
    nvrhi::BindingLayoutHandle mipGenLayout;
    nvrhi::BindingLayoutHandle displaceLayout;

    nvrhi::ComputePipelineHandle allocPipeline;
    nvrhi::ComputePipelineHandle simPipeline;
    nvrhi::ComputePipelineHandle mipGenPipeline;
    nvrhi::ComputePipelineHandle displacePipeline;

    nvrhi::TextureHandle waveAtlas[2];
    nvrhi::SamplerHandle waveSampler;
    nvrhi::BufferHandle countersBuffer;
    nvrhi::BufferHandle hashTableBuffer;
    nvrhi::BufferHandle tileMetaBuffer;
    nvrhi::BufferHandle gpuImpulseCounterBuffer;
    nvrhi::BufferHandle gpuImpulseBuffer;

    nvrhi::BufferHandle restVertexBuffer;
    nvrhi::BufferHandle transformBuffer;
    nvrhi::BufferHandle fallbackRestVertexBuffer;
    nvrhi::BufferHandle fallbackTransformBuffer;

    nvrhi::BufferHandle allocParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle simParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle displaceParamsBuffers[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle cpuImpulseBuffers[MAX_FRAMES_IN_FLIGHT];

    nvrhi::BindingSetHandle allocSets[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BindingSetHandle simSets[MAX_FRAMES_IN_FLIGHT][2];
    nvrhi::BindingSetHandle mipGenSets[2];
    nvrhi::BindingSetHandle displaceSets[MAX_FRAMES_IN_FLIGHT][2];
    nvrhi::IBuffer *displaceVertexRef[MAX_FRAMES_IN_FLIGHT][2] = {};
    nvrhi::IBuffer *displaceRestRef[MAX_FRAMES_IN_FLIGHT][2] = {};
    nvrhi::IBuffer *displaceTransformRef[MAX_FRAMES_IN_FLIGHT][2] = {};
};

static_assert(sizeof(RhiLiquidWavePass::ShLiquidWaveHashEntry) == 16, "ShLiquidWaveHashEntry must be 16 bytes");
static_assert(sizeof(RhiLiquidWavePass::ShLiquidWaveTileMeta) == 48, "ShLiquidWaveTileMeta must be 48 bytes");
static_assert(sizeof(RhiLiquidWavePass::ShLiquidWaveImpulse) == 48, "ShLiquidWaveImpulse must be 48 bytes");
static_assert(sizeof(RhiLiquidWavePass::AllocSimParams) == 64, "AllocSimParams must be 64 bytes");
static_assert(sizeof(RhiLiquidWavePass::DisplaceParams) == 48, "DisplaceParams must be 48 bytes");

} // namespace qray
