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
#include <mutex>
#include <string>

#include <nvrhi/vulkan.h>

#include "../Common.h"

#include "RhiRtPrimaryPass.h"
#include "RhiAccelStructs.h"
#include "RhiCloudShadowBinding.h"
#include "RhiLightSetAccess.h"
#include "RhiSubpassTimers.h"

namespace qray
{

class Framebuffers;
class LightManager;
class RhiRtIndirectPass;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

// The RHI module of the renderer's direct-lighting compute passes (`CmDirect.comp.spv` and
// `CmDirectInitial.comp.spv`, Compute + inline `VK_KHR_ray_query`). Writes UNFILTERED_DIRECT /
// UNFILTERED_SPECULAR / VIEW_DIRECTION from the primary G-buffer and shared light buffers.
//
// Descriptor sets follow the shared compute-RT set order:
//   set 0  TLAS                - RhiAccelStructs::GetTopLevel, raw binding 0;
//   set 1  framebuffers        - module-owned exact set-1 layout (UAVs + sampled G-buffer SRVs);
//   set 2  global uniform      - own per-slot set over primaryPass's uniformLayout;
//   set 3  vertex data         - own per-slot set over primaryPass's 7-item vertexDataLayout (used
//                                inline by AlphaTestInline.hlsli during shadow queries);
//   set 4  textures            - the shared texture table itself;
//   set 5  (random)            - primaryPass's empty set;
//   set 6  light sources       - module-owned profile set (LightSetAccess::DirectRestir);
//   set 7  cubemaps            - primaryPass's empty set;
//   set 8  render cubemap      - primaryPass's empty set;
//   set 9  (portals)           - primaryPass's empty set;
//   set 10 (volumetric)        - primaryPass's empty set;
//   set 11 ray stats           - primaryPass's ray-stats set;
//   set 12 cloud shadows       - cloudShadowBinding.
//
// Light data (a42_recon.md §2, §5): the engine runs its host-side light composition every frame but
// under `rhiframe` skips the device copies that used to publish it (`LightManager::CopyFromStaging`
// is only called from `Scene::SubmitForFrame`, which `RenderThroughRhi` bypasses,
// VulkanDevice.cpp:1234-1347), so this pass records them itself, on the same list and before its
// dispatch: the light-array prefix (always, including the sun slot at index 0), the cluster
// sky-visibility table while its update is pending, and active light-grid / DTAL buffers.
// `LightManager::GetBuffers()` hands over the device-local engine buffers and
// `LightManager::GetFrameCopies(frameIndex)` the frame's staging handles and byte counts
// (`Copy::size == 0` means nothing to copy). Once the copies are recorded the pass consumes the
// pending flags through `LightManager::ConsumeFrameCopies(frameIndex)`.
//
// Host contract (the skeleton wires the pass, the pass only records):
//  - Record after the primary pass on the same list: the raygen reads the G-buffer the primary
//    wrote into the same slot's images, and the NVRHI barriers between the two dispatches are what
//    orders the writes before the reads.
//  - Pass the frame's `frameId` (`ShGlobalUniform::frameId`).
//  - The gradient-sample image 115 follows the engine's switch (A4.5): when
//    `globalUniform.fltEnable[0] >= 0.5` the direct raygen's gradient path reads image 115,
//    which the host's ordering has the compose module's reproject write before this pass.
//  - Call ReleaseTargets() before Framebuffers::PrepareForSize destroys the framebuffer images.
//
// The pass is a no-op until Create succeeded and while an input is missing (no TLAS, no
// framebuffers, no uniform, no vertex data, no light buffers); every early return is quiet after
// the first warning. It is not thread-safe: Render uses the per-slot target of the frameIndex it is
// given, which is the engine's single-threaded per-slot frame model (RhiFrameContext).
class RhiRtDirectPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    RhiRtDirectPass();
    ~RhiRtDirectPass();

    RhiRtDirectPass(const RhiRtDirectPass &other) = delete;
    RhiRtDirectPass(RhiRtDirectPass &&other) noexcept = delete;
    RhiRtDirectPass &operator=(const RhiRtDirectPass &other) = delete;
    RhiRtDirectPass &operator=(RhiRtDirectPass &&other) noexcept = delete;

    // 'pDevice' is the RHI device; 'pFrameContext' is the host's frame model (RHI/RhiFrameContext.h)
    // that owns the per-slot command lists and the retire queue every replaced wrap and set goes
    // through; 'pTextureTable' is the host's shared bindless table (RHI/RhiTextureTable.h), whose
    // layout becomes set 4 and whose table is bound with it; 'pLightManager' is the engine's light
    // registry (LightManager.h), the source of the set-6 buffers and of the frame's light copies -
    // the pass consumes the pending copies it records, so it is taken non-const (the call site does
    // not change: Scene::GetLightManager().get() is already non-const); 'pPrimaryPass' is the
    // created primary-visibility pass (RHI/RhiRtPrimaryPass.h), which owns the shared set layouts,
    // the empty set and the ray-stats set this pipeline and its states use.
    // None of them is owned; all have to outlive this object, and a null or unusable one makes
    // Create fail. 'pShaderFolderPath' is the folder ShaderManager loads the engine blobs from,
    // with the trailing separator; the five RT blobs above are read from it. The pass logs through
    // 'pfnPrint'. Returns false and leaves the pass unusable if a shader, a layout, a resource, the
    // pipeline or the shader table cannot be created.
    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                rhi::RhiTextureTable *pTextureTable,
                LightManager *pLightManager,
                const RhiRtPrimaryPass *pPrimaryPass,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }
    bool IsVolumeSplitReady() const
    {
        return volumeTracePipeline != nullptr && volumePrepareIndirectPipeline != nullptr &&
               volumeShadePipeline != nullptr && volumeIntegratePipeline != nullptr;
    }

    void SetCubemapSource(RhiRtIndirectPass *pIndirectPass);
    void SetLocalLightVolumes(uint32_t count, const QrLightVolumeLocal *pVolumes);
    bool HasStagedLocalLightVolumes() const { return hasStagedLocalLightVolumes; }
    uint32_t SetDirtyDynamicAabbs(const rhi::RhiAccelStructs::DirtyDynamicAabb *pAabbs, uint32_t count);
    void GetLightVolumeAtlasParams(uint32_t outParams[4]) const;

    void SetCloudShadow(nvrhi::ITexture *texture, nvrhi::ISampler *sampler)
    {
        cloudShadowBinding.SetTexture(texture, sampler);
    }

    nvrhi::IBindingLayout *GetCloudShadowLayout() const { return cloudShadowBinding.GetLayout(); }
    nvrhi::IBindingSet *GetCloudShadowSet() const { return cloudShadowBinding.GetSet(); }
    void BarrierRadianceCache(nvrhi::ICommandList *pCommandList) const;
    void BarrierTransparencyFroxels(nvrhi::ICommandList *pCommandList) const;

    // The module's set-6 layout and one slot's light set, handed over read-only to the
    // indirect-lighting sibling (RhiRtIndirectPass, A4.3): that pass declares the same layout handle
    // at its own position 6 and binds the set below instead of wrapping the engine's light buffers a
    // second time. The five wraps, the four light copies and the statistics fill stay this module's,
    // single-consumer work - the copies must be consumed once, and a second consumer would record
    // them twice. NVRHI accepts the shared set only because its layout is the very handle returned
    // here (validation-commandlist.cpp:509-520). Both handles are owned here and stay valid while
    // this object is created; GetLightSet returns null for a slot this pass has not rendered yet or
    // whose light wraps were just released (a light-buffer handle change, ReleaseTargets), which the
    // caller has to treat as "no light data for this frame" instead of binding it.
    //
    // Each consumer names its access profile (RhiLightSetAccess.h): a binding is a UAV only in the
    // profiles that write it and an SRV / sampled image everywhere else, so a reader pass carries
    // no RW view of the light set and NVRHI records UAV -> ShaderResource transitions (the
    // write-to-read barrier) before the first reader and back before the next writer. All
    // profiles share the same wraps and buffers; the per-profile sets are rebuilt together with
    // the writer set (LightVolumeWriter, the historical all-UAV set this module itself binds).
    nvrhi::BindingLayoutHandle GetLightLayout(rhi::LightSetAccess access) const
    {
        const uint32_t index = static_cast<uint32_t>(access);
        return index < rhi::LIGHT_SET_ACCESS_COUNT ? lightLayouts[index] : nullptr;
    }
    nvrhi::BindingSetHandle GetLightSet(uint32_t frameIndex, rhi::LightSetAccess access) const
    {
        std::lock_guard<std::mutex> lock(lightSetMutex);
        const uint32_t index = static_cast<uint32_t>(access);
        if (frameIndex >= MAX_FRAMES_IN_FLIGHT || index >= rhi::LIGHT_SET_ACCESS_COUNT ||
            targets[frameIndex].lightSet == nullptr)
        {
            return nullptr;
        }
        return targets[frameIndex].lightSets[index];
    }

    // Prepares this frame's light set early, for the reflect/refract sibling, which records before
    // this pass in the frame and borrows the set at its own position 6 (the same shared-layout
    // contract the indirect pass uses). Returns false when the light buffers or a pending copy
    // source are missing - the caller treats it as "no light data for this frame".
    bool EnsureLightSet(nvrhi::ICommandList *pCommandList, uint32_t frameIndex, uint32_t frameId,
                        nvrhi::IBuffer *pUniformBuffer = nullptr);
    bool PrepareLightBuffersForFrame(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                     uint32_t frameId, nvrhi::IBuffer *pUniformBuffer);
    void DispatchLightGridIfDirty(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                  uint32_t frameId);
    void SetSubpassTimerSink(const rhi::SubpassTimerSink &sink) { subpassTimers = sink; }

    bool ConfigureRestir(uint32_t width, uint32_t height, bool enabled);

    bool ConfigureLightVolume(bool enabled, const float cameraPosition[3],
                              uint32_t localVolumeCount, const float *localVolumeParams,
                              uint32_t raysPerProbe, bool split);

    void ConfigureRadianceCache(bool enabled, float cellSize, float lodDistance);

    void ConfigureTransparencyFroxels(bool enabled, uint32_t probeCount);

    void InvalidateScreenHistory();
    void InvalidateWorldCaches();

    void DispatchLightVolume(nvrhi::ICommandList *pCommandList,
                             uint32_t frameIndex,
                             nvrhi::rt::IAccelStruct *pTopLevel,
                             nvrhi::IBuffer *pUniformBuffer,
                             const RhiRtPrimaryPass::VertexData &vertexData);
    bool DispatchLightVolumeTrace(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  nvrhi::rt::IAccelStruct *pTopLevel,
                                  nvrhi::IBuffer *pUniformBuffer,
                                  const RhiRtPrimaryPass::VertexData &vertexData);
    void DispatchLightVolumeShadeAndIntegrate(nvrhi::ICommandList *pCommandList,
                                              uint32_t frameIndex,
                                              nvrhi::rt::IAccelStruct *pTopLevel,
                                              nvrhi::IBuffer *pUniformBuffer,
                                              const RhiRtPrimaryPass::VertexData &vertexData);
    bool PreTransitionGbuffersForAsyncOverlap(nvrhi::ICommandList *pCommandList,
                                              uint32_t frameIndex,
                                              const Framebuffers *pFramebuffers,
                                              uint32_t width,
                                              uint32_t height);
    void RestoreGbuffersAfterAsyncOverlap(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);

    // One call per frame, on the frame context's open command list of 'frameIndex', after
    // RhiRtPrimaryPass::Render of the same slot. 'frameId' is the engine counter
    // (`ShGlobalUniform::frameId`). 'pTopLevel' is the slot's
    // top-level structure, 'pUniformBuffer' the engine's global uniform as a static constant-buffer
    // wrap (the same wrap the primary takes), 'vertexData' the seven set 3 buffers
    // ('RhiRtPrimaryPass::VertexData', the type is reused because the list is the same one the
    // primary binds; this pass builds its own set over the primary's layout handle), and
    // 'pFramebuffers' the engine's framebuffer registry.
    // 'width'/'height' are the render resolution the images are sized to; the pass resolves every
    // image extent through Framebuffers::GetImageHandles' 4-tuple form, so the one set-1 image that
    // is not render-sized (Q2_GRAD_SMPL_POS, 1/3) is wrapped at its own extent.
    //
    // What is recorded: the wraps of the 12 set-1 images (created on first use, re-created when the
    // engine re-created an image or the size changed; the replaced wraps and the sets over them go
    // through the frame context's retire queue), the per-slot sets 0-3 and 6, the four light copies
    // and the light-statistics fill of the slots the frame needs while the mode is not disabled
    // (both before the state, so the automatic barriers order them before the dispatch), then
    // compute dispatches over `(ceil(width/8), ceil(height/4), 1)` matching `[numthreads(8, 4, 1)]`.
    // Each invocation covers one checkerboard-packed texel directly.
    //
    // The image-state contract: the engine leaves every framebuffer image in VK_IMAGE_LAYOUT_GENERAL
    // (= NVRHI's UnorderedAccess), and a native wrap keeps no state between command lists, so the
    // pass announces that state for all 12 images before its first use on every list
    // (beginTrackingTextureState, exactly RhiRtPrimaryPass's contract). After the dispatch the 9
    // images that are bound as SRVs and by no UAV are moved back to UnorderedAccess: their
    // Texture_SRV requirement left them in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
    // (vulkan-resource-bindings.cpp:398-435), and the next frame's primary pass writes them as
    // storage images (a42_recon.md §0.1.3). The 3 UAV images end the list in GENERAL already.
    //
    // No-op when the pass is not created, the frame index is out of range, the size is zero, the
    // TLAS or the framebuffers are missing, the uniform/vertex-data inputs are missing or in a
    // shape NVRHI's validation refuses, or a light buffer (or a staging buffer of a pending copy)
    // is missing.
    struct RenderInputs
    {
        nvrhi::ICommandList *pCommandList = nullptr;
        uint32_t frameIndex = 0u;
        uint32_t frameId = 0u;
        nvrhi::rt::IAccelStruct *pTopLevel = nullptr;
        nvrhi::IBuffer *pUniformBuffer = nullptr;
        const RhiRtPrimaryPass::VertexData *pVertexData = nullptr;
        const Framebuffers *pFramebuffers = nullptr;
        uint32_t width = 0u;
        uint32_t height = 0u;
        uint32_t restirMode = 2u;
        uint32_t sceneFeatureFlags = 0xFFFFFFFFu;
    };

    void Render(const RenderInputs &inputs);

    // Drops every slot's image wraps and the sets over them, the per-slot TLAS/uniform/vertex sets
    // and the set-6 wraps and set, and retires them through the frame context's queue. The caller
    // has to call it before the engine destroys its framebuffer images (the
    // Framebuffers::PrepareForSize path) - otherwise the wraps reference destroyed VkImages. The
    // next Render re-reads the handles and re-wraps both the images and the engine's light buffers,
    // so the pass survives a resize without a second Create.
    void ReleaseTargets();

    uint64_t GetGridBuildDispatchCount() const { return gridBuildDispatchCount; }
    uint64_t GetLightVolumeProbesByteSize() const
    {
        return lightVolumeProbes != nullptr ? lightVolumeProbes->getDesc().byteSize : 0u;
    }

private:
    rhi::RhiCloudShadowBinding cloudShadowBinding;
    // One entry per engine frame slot: every framebuffer image is a per-slot (swapped) image and the
    // vertex-data buffers are the slot's RHI copies, so neither the sets over them nor the light
    // staging wraps can be shared across slots. The five device-local light buffers are shared by
    // the engine, but their wraps and the set over them are kept per slot with the rest, under the
    // same handle-change rule.
    struct Target
    {
        // Set 1: the 21 engine images (the .cpp's FRAMEBUFFER_BINDINGS table) the slot currently
        // wraps and the set over them. The handles are kept in the form Render received them, not
        // as VkImages, because they are what the change detection compares; a change in any of them
        // or in the size means the engine re-created the framebuffers and the wraps and the set
        // have to follow.
        uint64_t imageHandles[21] = {};
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::TextureHandle framebufferTextures[21];
        nvrhi::BindingSetHandle framebufferSet;

        // Set 0: the pointer is only the cache key that tells whether the set still addresses the
        // current AS; the set itself holds the reference that keeps the AS alive.
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::BindingSetHandle tlasSet;

        // Set 2: the engine's global uniform never changes, but it is a Render argument here, so
        // the set follows the pointer the same way.
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;

        // Set 3: the seven buffers of this slot (the host's RHI copies can be re-created when a
        // later frame needs more room, so the pointers are the key).
        nvrhi::IBuffer *vertexBuffers[7] = {};
        nvrhi::BindingSetHandle vertexDataSet;

        // Set 6: the ten device-local engine buffers as the slot wraps them (the raw handles
        // are the key) and the set over the wraps, plus the six copy-source wraps of this slot's
        // pending light copies, keyed by their staging handles.
        VkBuffer lightHandles[10] = {};
        nvrhi::BufferHandle lightWraps[10];
        nvrhi::BindingSetHandle lightSet;
        // One set per rhi::LightSetAccess profile over the same resources; lightSet aliases the
        // LightVolumeWriter entry and stays the validity key (null = rebuild every profile).
        nvrhi::BindingSetHandle lightSets[rhi::LIGHT_SET_ACCESS_COUNT];
        VkBuffer lightStagingHandles[6] = {};
        nvrhi::BufferHandle lightStagingWraps[6];

        VkBuffer gridBuildHandles[7] = {};
        nvrhi::BufferHandle gridObbWrap;
        VkBuffer gridObbStagingHandle = VK_NULL_HANDLE;
        nvrhi::BufferHandle gridObbStagingWrap;
        nvrhi::BindingSetHandle gridBuildSet;
    };

    bool LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result);

    bool ValidateCreateBaseInputs();
    bool ValidateCreatePassDependencies();

    // Retires the slot's image wraps and the framebuffer set over them (the framebuffer re-create
    // path), the slot's TLAS/uniform/vertex-data sets (ReleaseTargets), and the slot's set-6 wraps,
    // set and staging wraps (a light-buffer handle change).
    void ReleaseFramebufferTarget(Target &target);
    void ReleaseTarget(Target &target);
    void ReleaseLightTarget(Target &target);

    // The per-slot sets 0-3, rebuilt when their key changed. Return false when the input is
    // unusable for this frame (the caller skips the dispatch).
    bool PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData);

    // Set 6 and this frame's light copies: wraps the engine buffers (re-wrapping
    // when a handle changed), builds the set over the module's light layout, and records one
    // copyBuffer per pending item of LightManager::GetFrameCopies(frameIndex) and consumes the
    // flags it recorded.
    // Returns false when an engine buffer or a pending copy source is missing.
    bool ValidateRenderInputs(nvrhi::rt::IAccelStruct *pTopLevel, const Framebuffers *pFramebuffers,
                              nvrhi::IBuffer *pUniformBuffer,
                              const RhiRtPrimaryPass::VertexData &vertexData);
    void DispatchDirectCompute(nvrhi::ICommandList *pCommandList, nvrhi::ComputeState &state,
                               uint32_t frameIndex, uint32_t width, uint32_t height,
                               uint32_t restirMode, uint32_t sceneFeatureFlags);
    nvrhi::IComputePipeline *GetOrCreateDirectPipeline(uint32_t mode, uint32_t areaMode,
                                                       uint32_t shadowMode, uint32_t hasSss);
    nvrhi::IComputePipeline *GetOrCreateRestirInitialPipeline(uint32_t areaMode,
                                                              uint32_t shadowMode,
                                                              uint32_t hasSss);
    bool PrepareLightSet(nvrhi::ICommandList *pCommandList, Target &target, uint32_t frameIndex);
    bool PrepareLightBuffersForFrameUnlocked(nvrhi::ICommandList *pCommandList, uint32_t frameIndex,
                                             uint32_t frameId, nvrhi::IBuffer *pUniformBuffer);
    bool CreatePassLayouts();
    bool CreateTargetLightSet(Target &target);
    void ReleaseLightSetVariants(Target &target, bool retire);
    bool RecordFrameLightCopies(nvrhi::ICommandList *pCommandList, Target &target, uint32_t frameIndex);
    void RecordFrameGridAuxCopies(nvrhi::ICommandList *pCommandList, Target &target,
                                  VkBuffer obbStaging, uint64_t obbCopySize,
                                  uint32_t frameIndex);
    bool CreateGridBuildPipeline();
    bool PrepareGridBuildSet(Target &target);
    void BuildLightGrid(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);
    bool CreateRestirReservoir(uint64_t elementCount);
    void ReleaseRestirReservoir();
    void InvalidateLightSets();
    bool CreateUavBuffer(uint64_t byteSize, uint32_t stride, const char *pDebugName,
                         nvrhi::BufferHandle &outBuffer);
    bool EnsureLightVolumeHitsCapacity(uint64_t desiredHitCount);
    bool EnsureOctahedralAtlasCapacity(uint32_t localCount);
    bool EnsureTransparencyFroxelsCapacity(uint32_t desiredProbes);
    bool CreateIdTech8PassBuffers();
    bool CreateLightingPipelines();
    bool BuildComputePipeline(const nvrhi::ShaderHandle &shader,
                              nvrhi::IBindingLayout *pSet1Layout,
                              nvrhi::ComputePipelineHandle &outPipeline,
                              const char *pDebugName = "RhiRtDirectPass direct lighting");
    void CreateVolumeComputePipelines();
    void CreateVolumeTracePipeline();
    void CreateVolumeIntegratePipeline();
    bool EnsureFramebufferTarget(Target &target, uint32_t frameIndex,
                                 const Framebuffers *pFramebuffers,
                                 uint32_t width, uint32_t height);
    void ClearLocalLightVolumeProbes(nvrhi::ICommandList *pCommandList);
    void ClearPendingOwnedLightBuffers(nvrhi::ICommandList *pCommandList);
    void UpdateLocalLightVolumes(uint32_t localCount, const float *localVolumeParams);
    uint32_t SelectNextLightVolumeCascade(const float cameraPosition[3]);
    void StreamAndScheduleLightVolumes(const float cameraPosition[3]);
    void CommitLightVolumeFrameSchedule();
    void UpdateLightVolumeOrigin(const float cameraPosition[3]);
    uint32_t GetActiveLightVolumeProbeCount() const;
    bool CanDispatchLightVolume(nvrhi::ICommandList *pCommandList,
                                uint32_t frameIndex,
                                nvrhi::rt::IAccelStruct *pTopLevel,
                                nvrhi::IBuffer *pUniformBuffer,
                                const RhiRtPrimaryPass::VertexData &vertexData) const;
    void BarrierLightVolumeOutputs(nvrhi::ICommandList *pCommandList);
    void BarrierLightVolumeBuffers(nvrhi::ICommandList *pCommandList, uint32_t mask);

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    // Not owned: the host's frame model and shared texture table, the engine's light registry and
    // the primary-visibility pass, all outlive this object. The light registry is non-const because
    // the pass consumes the pending copies it records (LightManager::ConsumeFrameCopies).
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    LightManager *lightManager = nullptr;
    const RhiRtPrimaryPass *primaryPass = nullptr;

    // The two direct lighting compute shaders (main and ReSTIR initial/temporal).
    nvrhi::ShaderHandle raygenShader;
    // Direct ReSTIR dispatch 1 (initial candidates + canonical shadow test + temporal reuse),
    // recorded before raygenShader whenever the reservoirs are allocated.
    nvrhi::ShaderHandle restirInitialShader;

    // The two layouts this module owns: set 1 (the exact 12 items above) and set 6 (the exact 5
    // items). Every other layout is the primary's.
    nvrhi::BindingLayoutHandle framebufferLayout;
    nvrhi::BindingLayoutHandle lightLayout;
    nvrhi::BindingLayoutHandle lightLayouts[rhi::LIGHT_SET_ACCESS_COUNT];
    nvrhi::BindingLayoutHandle gridBuildLayout;
    nvrhi::ComputePipelineHandle gridBuildPipeline;
    uint64_t builtGridRevision = 0;
    uint64_t gridBuildDispatchCount = 0;
    bool     gpuGridDisabledCleared = false;

    nvrhi::BufferHandle restirReservoir;
    uint64_t restirReservoirElements = 0;
    uint32_t restirWidth = 0;
    uint32_t restirHeight = 0;
    bool     restirEnabled = false;
    bool     restirRequested = false;
    bool     restirReservoirClearPending = false;

    RhiRtIndirectPass *cubemapSource = nullptr;

    nvrhi::BufferHandle lightVolumeProbes;
    nvrhi::BufferHandle lightVolumeHits;
    nvrhi::BufferHandle wrcActiveCells;
    nvrhi::BufferHandle wrcIndirectArgs;
    nvrhi::BufferHandle lightVolumeLocalBuf;
    nvrhi::BufferHandle dirtyAabbsBuf;
    nvrhi::TextureHandle lightVolumeOctaColor;
    nvrhi::TextureHandle lightVolumeOctaVis;
    uint64_t lightVolumeHitsByteSize = 0;
    uint32_t lightVolumeOctaLocalSlots = 0;
    uint32_t lightVolumeAtlasWidth = 0;
    uint32_t lightVolumeAtlasHeight = 0;
    uint32_t lightVolumeMaxAllocatedProbes = 0;
    bool     lightVolumeOctaClearPending = false;
    nvrhi::ShaderHandle volumeTraceShader;
    nvrhi::ShaderHandle volumePrepareIndirectShader;
    nvrhi::ShaderHandle volumeShadeShader;
    nvrhi::ShaderHandle volumeIntegrateShader;
    nvrhi::ComputePipelineHandle volumeTracePipeline;
    nvrhi::ComputePipelineHandle volumePrepareIndirectPipeline;
    nvrhi::ComputePipelineHandle volumeShadePipeline;
    nvrhi::ComputePipelineHandle volumeIntegratePipeline;
    struct LocalSlotBox
    {
        float    origin[3] = {};
        float    halfExtents[3] = {};
        uint32_t tagSalt = 0u;
        bool     occupied = false;
    };

    float    lightVolumeTeleportAnchor[3] = {};
    float    lightVolumePrevCamera[3] = {};
    bool     lightVolumePrevCameraValid = false;
    uint32_t lightVolumeCameraCutAge = 1000u;
    uint32_t lightVolumeCascadeTick = 0u;
    uint32_t lightVolumeScreenStaleStreak = 0u;
    uint32_t lightVolumePostStaleRestoreRemaining = 0u;
    uint32_t lightVolumeRestoreCascades[2] = { 0u, 1u };
    float    lightVolumeLastCameraPos[3] = {};
    bool     lightVolumeSchedulePending = false;
    uint32_t lightVolumeLocalRoundRobin = 0u;
    uint32_t lightVolumeLocalCount = 0;
    uint32_t lightVolumeActiveSlotSpan = 0;
    uint32_t lightVolumeRaysPerProbe = 16u;
    QrLightVolumeLocal lightVolumeAuthoredStaging[QR_LIGHT_VOLUME_MAX_LOCAL] = {};
    int32_t  lightVolumeSlotAuthored[QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL] = {};
    uint32_t lightVolumeSlotAge[QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL] = {};
    LocalSlotBox lightVolumeActiveSlots[QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL] = {};
    float    lightVolumeGpuLocalUpload[QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL * 2 + 1][4] = {};
    uint32_t lightVolumeDirtySlotMask = 0u;
    bool     hasStagedLocalLightVolumes = false;
    bool     lightVolumeLocalUploadPending = false;
    rhi::RhiAccelStructs::DirtyDynamicAabb dirtyDynamicAabbs[rhi::RhiAccelStructs::kMaxDirtyDynamicAabbs] = {};
    uint32_t dirtyDynamicAabbCount = 0;
    bool     lightVolumeEnabled = false;
    bool     lightVolumeSplitEnabled = false;
    bool     lightVolumeTeleportAnchorValid = false;
    bool     lightVolumeClearPending = false;
    bool     lightVolumeLocalClearPending = false;
    bool     lightVolumeHitsClearPending = false;

    nvrhi::BufferHandle radianceCache;
    nvrhi::BufferHandle radianceCacheActiveTags;
    bool     radianceCacheClearPending = false;
    bool     radianceCacheActiveTagsClearPending = false;
    bool     radianceCacheParamsInitialized = false;
    float    radianceCacheCellSizePrev = 0.0f;
    float    radianceCacheLodDistancePrev = 0.0f;

    nvrhi::BufferHandle transparencyFroxels;
    uint32_t transparencyFroxelProbeCount = 96u * 54u * 48u;
    uint32_t allocatedFroxelProbes = 0;
    bool     transparencyFroxelsEnabled = false;
    bool     transparencyFroxelsClearPending = false;

    // The frame id each slot's set 6 was prepared for: one preparation per frame, whether
    // EnsureLightSet (the reflect/refract sibling asking early) or Render made it.
    uint32_t lightSetPreparedFrame[MAX_FRAMES_IN_FLIGHT] = {};
    bool lightSetPrepared[MAX_FRAMES_IN_FLIGHT] = {};

    static constexpr uint32_t DIRECT_PIPELINE_VARIANT_COUNT = 54u; // 3 mode * 3 area * 3 shadow * 2 sss
    static constexpr uint32_t RESTIR_INITIAL_VARIANT_COUNT = 18u;  // 3 area * 3 shadow * 2 sss

    // The compute pipelines for direct lighting and its ReSTIR initial/temporal pass, plus lazy
    // specialized variants keyed by ReSTIR mode, active light types, shadow flags, and SSS.
    nvrhi::ComputePipelineHandle pipeline;
    nvrhi::ComputePipelineHandle restirInitialPipeline;
    nvrhi::ShaderHandle directShaders[DIRECT_PIPELINE_VARIANT_COUNT];
    nvrhi::ComputePipelineHandle directPipelines[DIRECT_PIPELINE_VARIANT_COUNT];
    nvrhi::ShaderHandle restirInitialShaders[RESTIR_INITIAL_VARIANT_COUNT];
    nvrhi::ComputePipelineHandle restirInitialPipelines[RESTIR_INITIAL_VARIANT_COUNT];

    // One entry per engine frame slot (MAX_FRAMES_IN_FLIGHT, Common.h:31).
    Target targets[MAX_FRAMES_IN_FLIGHT];

    // One-shot warnings for the inputs that can legitimately be missing for a few frames or are a
    // permanent host-side mistake.
    bool warnedMissingTopLevel = false;
    bool warnedMissingFramebuffers = false;
    bool warnedMissingUniform = false;
    bool warnedBadUniform = false;
    bool warnedMissingVertexData = false;
    bool warnedBadVertexData = false;
    bool warnedMissingLights = false;
    bool warnedMissingLightStaging = false;
    bool warnedRestirUnavailable = false;

    bool created = false;
    bool gbuffersPreTransitioned = false;
    rhi::SubpassTimerSink subpassTimers;
    mutable std::mutex lightSetMutex;
};

}
