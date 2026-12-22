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
#include <atomic>
#include <cstdint>
#include <functional>
#include <mutex>
#include <string>
#include <unordered_map>
#include <vector>

#include <nvrhi/vulkan.h>
#include <qray/qray.h>

#include "../Common.h"
#include "RhiAccelStructs.h"

namespace qray
{

class SpatialFrame;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

class RhiGpuParticlePass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    static constexpr uint32_t DEFAULT_MAX_PARTICLES = 65536u;
    static constexpr uint32_t MAX_PARTICLES_LIMIT = 262144u;
    static constexpr uint32_t MAX_SPAWN_CMDS_PER_FRAME = 256u;
    static constexpr uint32_t MAX_SHATTER_EVENTS = 2048u;
    static constexpr uint32_t MAX_SHATTER_POOL = 8192u;
    static constexpr uint32_t MAX_VECTOR_FIELD_SLOTS = QR_MAX_VECTOR_FIELD_VOLUMES;
    static constexpr uint32_t MAX_MEDIUM_VOLUMES = QR_MAX_MEDIUM_VOLUMES;
    static constexpr uint32_t VECTOR_FIELD_BRICK_RES = 32u;
    static constexpr uint32_t VECTOR_FIELD_INTERIOR_RES = 30u;
    static constexpr uint32_t VECTOR_FIELD_ATLAS_DEPTH = MAX_VECTOR_FIELD_SLOTS * VECTOR_FIELD_BRICK_RES;
    static constexpr uint32_t DRAW_BUCKET_COUNT = 7u;
    static constexpr uint32_t STANDARD_BUCKET_COUNT = 6u;
    static constexpr uint32_t MAX_LIQUID_WATER_EVENTS = 16u;
    static constexpr uint32_t SCREEN_HIT_BUFFER_UINTS = 68u;

    struct LiquidWaterEvent
    {
        uint32_t kind = 0u;
        float position[3] = {};
        float size = 0.03f;
        float tint[3] = {};
    };

    struct alignas(16) ShGpuParticle
    {
        float posAndAge[4];
        float velAndLife[4];
        float colorStart[4];
        float colorEnd[4];
        float sizeAndStretch[4];
        float physics[4];
        uint32_t meta[4];
        float spinData[4];
        float mediumResponse[4];
        float stainConfig[4];
    };

    struct alignas(16) ShParticleBurstCmd
    {
        uint32_t spawnRange[4];
        float originAndJitter[4];
        float dirAndCone[4];
        float speedAndSize[4];
        float lifeAndScale[4];
        float physics[4];
        float colorStart[4];
        float colorEnd[4];
        float emissionSpinClusterSeed[4];
        float mediumResponse[4];
        float spawnBoxAndPad[4];
        float stainConfig[4];
    };

    struct alignas(16) ShParticleShatterEvent
    {
        float posAndSize[4];
        float normalAndPhi[4];
        float colorStart[4];
        float colorEnd[4];
        uint32_t meta[4];
    };

    struct alignas(16) ShVectorFieldVolume
    {
        float worldToLocalRow0[4];
        float worldToLocalRow1[4];
        float worldToLocalRow2[4];
        float localToWorldRotRow0[4];
        float localToWorldRotRow1[4];
        float localToWorldRotRow2[4];
        float params0[4];
        float params1[4];
        float axisAndPad[4];
    };

    struct alignas(16) ShMediumVolume
    {
        float worldToLocalRow0[4];
        float worldToLocalRow1[4];
        float worldToLocalRow2[4];
        float flowAndTurb[4];
        float physParams[4];
        float decayAndMeta[4];
    };

    struct alignas(16) SimParams
    {
        float worldUpAndDt[4];
        uint32_t counts[4];
        float timeAndGravity[4];
        uint32_t shatterInfo[4];
        ShVectorFieldVolume volumes[MAX_VECTOR_FIELD_SLOTS];
    };

    struct alignas(16) ShatterParams
    {
        float worldUpAndPad[4];
        uint32_t shatterRange[4];
        float cameraPosAndPad[4];
    };

    struct DrawPush
    {
        float viewProj[16];
        uint32_t mode;
        uint32_t maxParticles;
        uint32_t renderSize[2];
    };

    struct SpawnSubmission
    {
        QrParticleBurstInfo burst = {};
        uint32_t textureIndex = 0u;
    };

    struct EmitterRuntimeState
    {
        float accumulator = 0.0f;
        float prevLightStyleScale = -1.0f;
        float lightStyleCooldownLeft = 0.0f;
    };

    struct LightStyleTableView
    {
        const float *scales = nullptr;
        uint32_t count = 0u;
    };

    struct VolumeSubmission
    {
        QrVectorFieldVolume volume = {};
        uint32_t atlasSlot = 0u;
    };

    struct SimInputs
    {
        uint32_t frameIndex = 0u;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
        rhi::RhiAccelStructs::VertexDataBuffers vertexData = {};
        const SpawnSubmission *pSpawns = nullptr;
        uint32_t spawnCount = 0u;
        const VolumeSubmission *pVolumes = nullptr;
        uint32_t volumeCount = 0u;
        const QrMediumVolume *pMediumVolumes = nullptr;
        uint32_t mediumVolumeCount = 0u;
        nvrhi::IBuffer *pStainCountersBuffer = nullptr;
        nvrhi::IBuffer *pStainEventBuffer = nullptr;
        nvrhi::IBuffer *pWaveImpulseCounterBuffer = nullptr;
        nvrhi::IBuffer *pWaveImpulseBuffer = nullptr;
        float dt = 0.0f;
        float time = 0.0f;
        float worldUp[3] = { 0.0f, 0.0f, 1.0f };
        float cameraPos[3] = { 0.0f, 0.0f, 0.0f };
        bool enableCollision = true;
    };

    struct RenderInputs
    {
        uint32_t frameIndex = 0u;
        nvrhi::IFramebuffer *pFramebuffer = nullptr;
        nvrhi::ITexture *pDepthTexture = nullptr;
        nvrhi::ITexture *pDepthWorldTexture = nullptr;
        nvrhi::ITexture *pPreFinalTexture = nullptr;
        nvrhi::ITexture *pPingLfShTexture = nullptr;
        nvrhi::ITexture *pPingLfCocgTexture = nullptr;
        nvrhi::ITexture *pPongHfTexture = nullptr;
        nvrhi::ITexture *pQ2GlassFilterTexture = nullptr;
        nvrhi::ITexture *pGiDiffuseTexture = nullptr;
        nvrhi::ITexture *pSsdoTexture = nullptr;
        nvrhi::ITexture *pSkyCubemapTexture = nullptr;
        nvrhi::ISampler *pSkyCubemapSampler = nullptr;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        nvrhi::IBuffer *pTonemappingBuffer = nullptr;
        nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
        nvrhi::IBindingSet *pLightSet = nullptr;
        nvrhi::IBindingSet *pRayStatsSet = nullptr;
        const float *pViewProj = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;
        nvrhi::Format color0Format = nvrhi::Format::UNKNOWN;
        nvrhi::Format color1Format = nvrhi::Format::UNKNOWN;
    };

    struct CreateInfo
    {
        nvrhi::IDevice *pDevice = nullptr;
        rhi::RhiFrameContext *pFrameContext = nullptr;
        rhi::RhiTextureTable *pTextureTable = nullptr;
        const char *pShaderFolderPath = nullptr;
        uint32_t maxParticles = DEFAULT_MAX_PARTICLES;
        PrintFunction pfnPrint = {};
    };

    RhiGpuParticlePass();
    ~RhiGpuParticlePass();

    RhiGpuParticlePass(const RhiGpuParticlePass &) = delete;
    RhiGpuParticlePass(RhiGpuParticlePass &&) noexcept = delete;
    RhiGpuParticlePass &operator=(const RhiGpuParticlePass &) = delete;
    RhiGpuParticlePass &operator=(RhiGpuParticlePass &&) noexcept = delete;

    bool Create(const CreateInfo &info);
    void SetBorrowedLayouts(nvrhi::IBindingLayout *pLightLayout,
                            nvrhi::IBindingLayout *pRayStatsLayout);
    bool IsCreated() const { return created; }

    static void ResampleVectorFieldToBrick(const QrVectorFieldCreateInfo &src,
                                           const SpatialFrame &spatial,
                                           std::vector<uint16_t> &outHalfRgba);
    static void StepEmitterSpawns(const QrParticleEmitterInfo &emitter,
                                  uint32_t textureIndex,
                                  float dt,
                                  const LightStyleTableView &lightStyles,
                                  EmitterRuntimeState &ioState,
                                  std::vector<SpawnSubmission> &outSpawns);
    uint32_t AllocateVectorFieldSlot(const std::vector<uint16_t> &brickHalfRgba);
    void FreeVectorFieldSlot(uint32_t slot);
    void RequestReset();
    void NotifyStaticGeometryChanged();
    void ConsumeScreenHits(uint32_t &outBloodHits, uint32_t &outAcidHits);
    void ConsumeLiquidWaterEvents(std::vector<LiquidWaterEvent> &outEvents);

    bool Simulate(nvrhi::ICommandList *pCommandList, const SimInputs &inputs);
    bool Render(nvrhi::ICommandList *pCommandList, const RenderInputs &inputs);
    void ReleaseScreenTargets();
    void ReleaseTargets();

    uint32_t GetMaxParticles() const { return maxParticles; }
    uint32_t GetPrimaryPoolCapacity() const { return primaryPoolCapacity; }
    uint32_t GetActiveSlotLimit() const { return activeSlotLimit; }
    bool HasStainCapableParticles() const { return ranStainSimThisFrame || remainingStainLifetime > 0.0f; }
    nvrhi::IBuffer *GetParticlePoolBuffer() const { return particlePoolBuffer; }
    nvrhi::IBuffer *GetAabbBuffer() const { return particleAabbBuffer; }
    uint32_t GetLastSimulatedAabbCount() const { return lastSimulatedAabbCount; }

private:
    struct FrameResources
    {
        nvrhi::BufferHandle spawnParamsBuffer;
        nvrhi::BufferHandle spawnCmdBuffer;
        nvrhi::BufferHandle simParamsBuffer;
        nvrhi::BufferHandle indirectArgsBuffer;
        nvrhi::BufferHandle renderIndicesBuffer;
        nvrhi::BufferHandle mediumVolumesBuffer;
        nvrhi::BufferHandle shatterParamsBuffer;
        nvrhi::BufferHandle shatterEventsBuffer;
        nvrhi::BufferHandle screenHitCounterBuffer;
        nvrhi::BufferHandle screenHitReadbackBuffer;
        bool screenHitReadbackValid = false;
        uint32_t screenHitEpoch = 0u;
        nvrhi::BindingSetHandle spawnSet;
        nvrhi::BindingSetHandle simSet;
        nvrhi::BindingSetHandle shatterSet;
        nvrhi::BindingSetHandle simUniformSet;
        nvrhi::BindingSetHandle simTlasSet;
        nvrhi::BindingSetHandle simVertexDataSet;
        nvrhi::BindingSetHandle drawSet;
        nvrhi::BindingSetHandle drawUniformSet;
        nvrhi::BindingSetHandle drawFramebuffersSet;
        nvrhi::BindingSetHandle drawTlasSet;
        nvrhi::BindingSetHandle drawTonemappingSet;
        nvrhi::BindingSetHandle drawGiSet;
        nvrhi::IBuffer *simUniformRef = nullptr;
        nvrhi::rt::IAccelStruct *simTlasRef = nullptr;
        nvrhi::IBuffer *vertexDataRefs[8] = {};
        nvrhi::IBuffer *simStainCountersRef = nullptr;
        nvrhi::IBuffer *simStainEventRef = nullptr;
        nvrhi::IBuffer *simWaveCountersRef = nullptr;
        nvrhi::IBuffer *simWaveImpulsesRef = nullptr;
        nvrhi::IBuffer *drawUniformRef = nullptr;
        nvrhi::rt::IAccelStruct *drawTlasRef = nullptr;
        nvrhi::IBuffer *drawTonemappingRef = nullptr;
        nvrhi::ITexture *depthWorldRef = nullptr;
        nvrhi::ITexture *pingLfShRef = nullptr;
        nvrhi::ITexture *pingLfCocgRef = nullptr;
        nvrhi::ITexture *pongHfRef = nullptr;
        nvrhi::ITexture *drawQ2GlassFilterRef = nullptr;
        nvrhi::ITexture *drawGiDiffuseRef = nullptr;
        nvrhi::ITexture *drawSsdoRef = nullptr;
        nvrhi::ITexture *drawPreFinalRef = nullptr;
        nvrhi::TextureHandle fluidFieldTex;
        nvrhi::TextureHandle fluidGeomTex;
        nvrhi::TextureHandle fluidOpticsTex;
        nvrhi::TextureHandle fluidLightTex;
        nvrhi::FramebufferHandle fluidFramebuffer;
        nvrhi::BindingSetHandle fluidResolveSet;
        nvrhi::BindingSetHandle fluidVertexDataSet;
        uint32_t fluidWidth = 0u;
        uint32_t fluidHeight = 0u;
        nvrhi::ITexture *fluidDepthRef = nullptr;
        nvrhi::ITexture *fluidDepthWorldRef = nullptr;
        nvrhi::ITexture *fluidPreFinalRef = nullptr;
        nvrhi::ITexture *fluidPingLfShRef = nullptr;
        nvrhi::ITexture *fluidPingLfCocgRef = nullptr;
        nvrhi::ITexture *fluidPongHfRef = nullptr;
        nvrhi::ITexture *fluidGiDiffuseRef = nullptr;
        nvrhi::ITexture *fluidSsdoRef = nullptr;
        nvrhi::ITexture *fluidSkyCubemapRef = nullptr;
        nvrhi::ISampler *fluidSkySamplerRef = nullptr;
        nvrhi::IBuffer *fluidVertexDataRefs[8] = {};
    };

    bool LoadShaders();
    bool CreateDrawLayouts();
    bool CreateFluidLayout();
    bool CreateLayouts();
    bool CreateSharedBuffers();
    bool CreatePipelines(nvrhi::Format color0Format, nvrhi::Format color1Format);
    bool CreateFluidPipelines(nvrhi::Format color0Format, nvrhi::Format color1Format);
    void RetireFrameResources(FrameResources &slot);
    bool AllocateSlotBuffers(FrameResources &slot, uint32_t frameIndex);
    bool CreateSlotBindingSets(FrameResources &slot);
    bool EnsureFrameBuffers(FrameResources &slot, uint32_t frameIndex);
    bool EnsureSimBindingSets(FrameResources &slot, const SimInputs &inputs);
    bool EnsureSimMainSet(FrameResources &slot, const SimInputs &inputs);
    bool EnsureSimVertexDataSet(FrameResources &slot, const SimInputs &inputs);
    void ResetPoolIfPending(nvrhi::ICommandList *pCommandList);
    void DispatchSpawnBatch(nvrhi::ICommandList *pCommandList, FrameResources &slot,
                            const std::vector<ShParticleBurstCmd> &cmds, uint32_t totalSpawn);
    bool EnsureDrawUniformAndTlasSets(FrameResources &slot, const RenderInputs &inputs);
    bool EnsureDrawTonemappingSet(FrameResources &slot, const RenderInputs &inputs);
    bool EnsureFluidTextures(FrameResources &slot, const RenderInputs &inputs);
    void EnsureFluidFramebuffer(FrameResources &slot, const RenderInputs &inputs);
    void EnsureFluidResolveSet(FrameResources &slot, const RenderInputs &inputs);
    void EnsureFluidVertexDataSet(FrameResources &slot);
    bool EnsureFluidTargets(FrameResources &slot, const RenderInputs &inputs);
    void RenderFluidPass(nvrhi::ICommandList *pCommandList, FrameResources &slot,
                         const RenderInputs &inputs, const nvrhi::Viewport &viewport,
                         const nvrhi::Rect &scissor);
    bool HasValidRenderInputs(const RenderInputs &inputs) const;
    bool EnsureDrawFramebuffersSet(FrameResources &slot, const RenderInputs &inputs);
    bool EnsureDrawGiSet(FrameResources &slot, const RenderInputs &inputs);
    bool EnsureDrawBindingSets(FrameResources &slot, const RenderInputs &inputs);
    void BuildSpawnCommands(const SpawnSubmission *pSpawns, uint32_t spawnCount,
                            std::vector<ShParticleBurstCmd> &outCmds, uint32_t &outTotalSpawn);
    void BuildSimParams(const SimInputs &inputs, uint32_t activeLimit, SimParams &outParams) const;
    static void BuildMediumVolumes(const QrMediumVolume *pVolumes, uint32_t count,
                                   std::vector<ShMediumVolume> &outGpu);
    void ConsumePendingScreenHitReadback(FrameResources &slot);
    void DispatchSimulation(nvrhi::ICommandList *pCommandList, FrameResources &slot,
                            const SimInputs &inputs);
    void UploadDirtyAtlas(nvrhi::ICommandList *pCommandList);

    nvrhi::IDevice *device = nullptr;
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    nvrhi::BindingLayoutHandle borrowedLightLayout;
    nvrhi::BindingLayoutHandle borrowedRayStatsLayout;
    std::string shaderFolderPath;
    PrintFunction print;
    uint32_t maxParticles = DEFAULT_MAX_PARTICLES;
    uint32_t primaryPoolCapacity = DEFAULT_MAX_PARTICLES;
    uint32_t shatterPoolCapacity = 0u;
    bool created = false;

    nvrhi::ShaderHandle spawnShader;
    nvrhi::ShaderHandle simShader;
    nvrhi::ShaderHandle shatterShader;
    nvrhi::ShaderHandle drawVertShader;
    nvrhi::ShaderHandle drawFragShader;
    nvrhi::ShaderHandle fluidFieldVertShader;
    nvrhi::ShaderHandle fluidFieldFragShader;
    nvrhi::ShaderHandle fullscreenQuadVertShader;
    nvrhi::ShaderHandle fluidResolveFragShader;

    nvrhi::BindingLayoutHandle spawnLayout;
    nvrhi::BindingLayoutHandle simLayout;
    nvrhi::BindingLayoutHandle shatterLayout;
    nvrhi::BindingLayoutHandle simUniformLayout;
    nvrhi::BindingLayoutHandle simTlasLayout;
    nvrhi::BindingLayoutHandle simVertexDataLayout;
    nvrhi::BindingLayoutHandle drawSetLayout;
    nvrhi::BindingLayoutHandle drawUniformLayout;
    nvrhi::BindingLayoutHandle drawFramebuffersLayout;
    nvrhi::BindingLayoutHandle drawTlasLayout;
    nvrhi::BindingLayoutHandle drawTonemappingLayout;
    nvrhi::BindingLayoutHandle drawGiLayout;
    nvrhi::BindingLayoutHandle fluidResolveLayout;
    nvrhi::BindingLayoutHandle fluidVertexDataLayout;

    nvrhi::ComputePipelineHandle spawnPipeline;
    nvrhi::ComputePipelineHandle simPipeline;
    nvrhi::ComputePipelineHandle shatterPipeline;
    nvrhi::GraphicsPipelineHandle drawPipelines[STANDARD_BUCKET_COUNT];
    nvrhi::GraphicsPipelineHandle fluidFieldPipeline;
    nvrhi::GraphicsPipelineHandle fluidResolvePipeline;
    nvrhi::Format pipelineColor0Format = nvrhi::Format::UNKNOWN;
    nvrhi::Format pipelineColor1Format = nvrhi::Format::UNKNOWN;

    nvrhi::BufferHandle particlePoolBuffer;
    nvrhi::BufferHandle particleAabbBuffer;
    nvrhi::BufferHandle shatterCountersBuffer;
    nvrhi::TextureHandle vectorFieldAtlas;
    nvrhi::SamplerHandle vectorFieldSampler;
    nvrhi::TextureHandle dummyZeroTexture;
    nvrhi::TextureHandle dummyZeroUintTexture;
    nvrhi::TextureHandle dummyZeroCubeTexture;
    nvrhi::SamplerHandle dummySampler;
    nvrhi::BufferHandle dummyTonemappingBuffer;
    nvrhi::BufferHandle dummyStainCountersBuffer;
    nvrhi::BufferHandle dummyStainEventBuffer;
    nvrhi::BufferHandle dummyWaveImpulseCounterBuffer;
    nvrhi::BufferHandle dummyWaveImpulseBuffer;

    mutable std::mutex vectorFieldMutex;
    std::array<bool, MAX_VECTOR_FIELD_SLOTS> slotInUse = {};
    std::vector<uint16_t> atlasCpu;
    bool atlasDirty = true;

    FrameResources frameSlots[MAX_FRAMES_IN_FLIGHT];
    uint32_t ringWriteCursor = 0u;
    uint32_t activeSlotLimit = 0u;
    uint32_t lastSimulatedAabbCount = 0u;
    float remainingMaxLifetime = 0.0f;
    float remainingLiquidLifetime = 0.0f;
    float remainingShatterLifetime = 0.0f;
    float remainingStainLifetime = 0.0f;
    bool ranStainSimThisFrame = false;
    uint32_t frameSeedCounter = 1u;
    bool pendingPoolReset = true;
    bool pendingStaticAttachInvalidate = false;
    std::atomic<uint32_t> pendingBloodHits{ 0u };
    std::atomic<uint32_t> pendingAcidHits{ 0u };
    std::atomic<uint32_t> screenHitResetEpoch{ 1u };
    std::mutex liquidWaterMutex;
    std::vector<LiquidWaterEvent> pendingLiquidWaterEvents;
};

static_assert(sizeof(RhiGpuParticlePass::ShGpuParticle) == 160, "ShGpuParticle must be 160 bytes");
static_assert(sizeof(RhiGpuParticlePass::ShParticleBurstCmd) == 192, "ShParticleBurstCmd must be 192 bytes");
static_assert(sizeof(RhiGpuParticlePass::ShParticleShatterEvent) == 80, "ShParticleShatterEvent must be 80 bytes");
static_assert(sizeof(RhiGpuParticlePass::ShVectorFieldVolume) == 144, "ShVectorFieldVolume must be 144 bytes");
static_assert(sizeof(RhiGpuParticlePass::ShMediumVolume) == 96, "ShMediumVolume must be 96 bytes");
static_assert(sizeof(RhiGpuParticlePass::SimParams) == 64 + 16 * 144, "SimParams layout mismatch");
static_assert(sizeof(RhiGpuParticlePass::ShatterParams) == 48, "ShatterParams must be 48 bytes");
static_assert(sizeof(RhiGpuParticlePass::DrawPush) == 80, "DrawPush must be 80 bytes");

}
