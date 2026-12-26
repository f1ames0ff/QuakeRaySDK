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

#include <nvrhi/vulkan.h>

#include "../Common.h"

#include "RhiRtPrimaryPass.h"
#include "RhiCloudShadowBinding.h"
#include "RhiSurfaceStainBinding.h"

namespace qray
{

class Framebuffers;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

class RhiRtDirectPass;

// The RHI module of the renderer's indirect / GI compute pass (`CmQ2Indirect.comp.spv`, Compute +
// inline `VK_KHR_ray_query`). Dispatched after `RhiRtDirectPass` in normal (`width x height`) or
// half-res (`width x ceil(height / 2)`) mode with `maxAlbedoLayerCount = 1`.
//
// Descriptor sets follow the shared compute-RT set order:
//   set 0  TLAS                - RhiAccelStructs::GetTopLevel, raw binding 0;
//   set 1  framebuffers        - module-owned exact set-1 layout (UAVs + sampled SRVs);
//   set 2  global uniform      - own per-slot set over primaryPass's uniformLayout;
//   set 3  vertex data         - own per-slot set over primaryPass's 7-item vertexDataLayout;
//   set 4  textures            - the shared texture table (RhiTextureTable);
//   set 5  random              - blue noise Texture2DArray SRV;
//   set 6  light sources       - directPass's light set (LightSetConsumer::IndirectTrace);
//   set 7  cubemaps            - bindless placeholder cubemap array;
//   set 8  render cubemap      - visible + env cubemaps and samplers (4 items);
//   set 9  GI reservoirs       - ReSTIR GI ping-pong buffer;
//   set 10 GI motion           - motion vector texture SRV;
//   set 11 ray stats           - primaryPass's ray-stats set;
//   set 12 cloud shadows       - cloudShadowBinding;
//   set 13 surface stains      - surfaceStainBinding.
//
// The dispatch is `ceil(width / 8) x ceil(giRows / 8) x 1`, where `giRows` is `height` normally
// and `(height + 1) / 2` when `globalUniform.giBounceRays[0]` is in `[0.25, 0.75)`.
//
// The image-state contract: engine framebuffer images rest in VK_IMAGE_LAYOUT_GENERAL
// (= NVRHI UnorderedAccess), so this pass announces UnorderedAccess before dispatch and restores
// SRV-only images back to UnorderedAccess afterwards. Blue noise rests in NonPixelShaderResource
// (Compute visibility, SHADER_READ_ONLY_OPTIMAL).
//
// Host contract (the skeleton wires the pass, the pass only records):
//  - Create after RhiRtPrimaryPass and RhiRtDirectPass were created: the pass shares the primary's
//    layouts/sets and the direct pass's light layout/set, both of which have to outlive it.
//  - SetBlueNoiseTexture once after Create (and only again if the wrap is replaced): the texture is
//    the coordinator's wrap of the engine's BlueNoise image (stream 2's array-texture helper). The
//    pass takes a reference but does not own the image. A null call clears it; Render then warns
//    once and skips.
//  - SetRenderCubemaps once after the procedural-sky module (stream S1, RhiProceduralSkyPass) was
//    created and before the first Render (and only again if the cubes are replaced): the real
//    `renderCubemap`/`renderCubemapEnv` pair and the module's LINEAR/REPEAT sampler. Set 8 keeps
//    the black-cleared placeholder pair until then, a null call restores it, and the module's
//    textures have to outlive this pass's use.
//  - Render after RhiRtDirectPass::Render on the same list and before the compose chain: the raygen
//    reads the direct pass's 15/23 writes and the primary's G-buffer, and the compose chain's
//    adapter reads the 16-18 this pass writes. Pass the same `frameIndex`, the slot's TLAS, the
//    uniform wrap, the vertex-data buffers and the framebuffers the direct pass got, the render
//    resolution, and the `giBounceRays[0]` of the uniform this frame's raygen reads.
//  - The gradient-sample image 115 follows the engine's switch (A4.5): when
//    `globalUniform.fltEnable[0] >= 0.5` the raygen's gradient path (`q2GetIsGradient`,
//    Q2LightLists.hlsli:141-154) reads image 115, which the host's ordering has the compose module's
//    reproject write before the direct pass; with the switch below 0.5 no reproject runs and the
//    raygen keeps to the non-gradient path.
//  - Call ReleaseTargets() before Framebuffers::PrepareForSize destroys the framebuffer images.
//
// The pass is a no-op until Create succeeded and while an input is missing (no blue-noise texture,
// no direct-pass light set, no TLAS, no framebuffers, no uniform, no vertex data, an image handle
// the RHI cannot wrap); every early return is quiet after the first warning. It is not thread-safe:
// Render uses the per-slot target of the frameIndex it is given, which is the engine's
// single-threaded per-slot frame model (RhiFrameContext).
class RhiRtIndirectPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    RhiRtIndirectPass();
    ~RhiRtIndirectPass();

    RhiRtIndirectPass(const RhiRtIndirectPass &other) = delete;
    RhiRtIndirectPass(RhiRtIndirectPass &&other) noexcept = delete;
    RhiRtIndirectPass &operator=(const RhiRtIndirectPass &other) = delete;
    RhiRtIndirectPass &operator=(RhiRtIndirectPass &&other) noexcept = delete;

    // 'pDevice' is the RHI device; 'pFrameContext' is the host's frame model (RHI/RhiFrameContext.h)
    // that owns the per-slot command lists and the retire queue every replaced wrap and set goes
    // through; 'pTextureTable' is the host's shared bindless table (RHI/RhiTextureTable.h), whose
    // layout becomes set 4 and whose table is bound with it; 'pPrimaryPass' is the created
    // primary-visibility pass (RHI/RhiRtPrimaryPass.h), which owns the shared set layouts, the empty
    // set and the ray-stats set this pipeline and its states use; 'pDirectPass' is the created
    // direct-lighting pass (RHI/RhiRtDirectPass.h), whose set-6 light layout and per-slot light sets
    // this pass binds instead of wrapping the engine's light buffers a second time.
    // There is no LightManager argument: the light data path stays single-consumer - the direct pass
    // wraps the buffers, records the four copies and consumes the copy flags, and this module only
    // reads through the same NVRHI objects (a43_recon.md §6.2).
    // None of the arguments is owned; all have to outlive this object, and a null or unusable one
    // makes Create fail. 'pShaderFolderPath' is the folder ShaderManager loads the engine blobs
    // from, with the trailing separator; the five RT blobs above are read from it. The pass logs
    // through 'pfnPrint'. Returns false and leaves the pass unusable if a shader, a layout, a
    // resource, the pipeline or the shader table cannot be created.
    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                rhi::RhiTextureTable *pTextureTable,
                const RhiRtPrimaryPass *pPrimaryPass,
                const RhiRtDirectPass *pDirectPass,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    void SetCloudShadow(nvrhi::ITexture *texture, nvrhi::ISampler *sampler)
    {
        cloudShadowBinding.SetTexture(texture, sampler);
    }

    void SetSurfaceStains(nvrhi::IBuffer *pCounters,
                          nvrhi::IBuffer *pHashTable,
                          nvrhi::ITexture *pAlbedo,
                          nvrhi::ITexture *pSurface,
                          nvrhi::ISampler *pSampler,
                          nvrhi::IBuffer *pWaterWetVolumes = nullptr,
                          nvrhi::IBuffer *pTracedDecals = nullptr)
    {
        surfaceStainBinding.SetResources(
            pCounters, pHashTable, pAlbedo, pSurface, pSampler, pWaterWetVolumes, pTracedDecals);
    }

    // Set 5's one texture: the coordinator's wrap of the engine's BlueNoise image, mirroring
    // RhiSkyPass::SetGeometryBuffers. The handle has to satisfy the shader's contract
    // (`Texture2DArray<float4>`, `blueNoiseTextures.Load(int4(x, y, layer, 0))` with
    // `layer = (texIndex + salt) % BLUE_NOISE_TEXTURE_COUNT`, Random.hlsli:257-266); the shape the
    // setter enforces is
    //   dimension Texture2DArray, format RGBA8_UNORM, width/height >= BLUE_NOISE_TEXTURE_SIZE (128),
    //   arraySize >= BLUE_NOISE_TEXTURE_COUNT (128),
    // and a desc outside it is refused with a one-shot warning - the pass then keeps skipping until a
    // valid texture arrives. `isShaderResource` (which the RHI's array-texture helper sets) is not
    // checked: on a native wrap the flag is descriptive and the validation device does not consult it
    // for an SRV binding.
    // The wrap must be in (or claim) the engine's resting
    // VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL and must not be used by another pass with a different
    // state: this module announces NonPixelShaderResource for it before binding set 5 on every list,
    // which is the state a Compute-visibility Texture_SRV binding requires and the NVRHI name
    // of that layout. The pass holds a reference to the handle but does not own the image; calling
    // the method again with a different texture replaces the set-5 set (the replaced one goes through
    // the retire queue), and passing null clears it.
    void SetBlueNoiseTexture(nvrhi::ITexture *pTexture);

    // Set 8's real content: the coordinator's `renderCubemap`/`renderCubemapEnv` pair and their
    // sampler - stream S1's RhiProceduralSkyPass objects, handed over as bare pointers (its
    // `GetCubemapTexture()`, `GetEnvironmentTexture()` and `GetCubemapSampler()`). The blob
    // declares all four items (measured over CmQ2Indirect.comp), so both cubes are required;
    // one sampler fills both sampler positions, exactly as the placeholder pair does and as the
    // engine's set does (both engine SAMPLER bindings name the same LINEAR/REPEAT sampler,
    // RenderCubemap.cpp:696-697).
    //
    // The coordinator calls it once after RhiProceduralSkyPass was created and after this pass's
    // Create, before the first Render; the module owns the objects and they have to outlive this
    // pass's use (the pass keeps references but does not own the images), and the module's cubes
    // keep NonPixelShaderResource as their initial state (RhiProceduralSkyPass), which is the
    // state this set's Texture_SRV bindings require, so they issue no texture transition. Both
    // cubes have to satisfy the shader's `renderCubemap`/`renderCubemapEnv` `SampleLevel(..., lod)`
    // contracts and the engine render cubemap's shape (RenderCubemap.cpp:34-37, :489-503), so the
    // setter enforces, for each,
    //   dimension TextureCube, format RGBA16_FLOAT (R16G16B16A16_SFLOAT), arraySize 6,
    //   width == height > 0,
    //   mipLevels >= 11 (the SKY_MIP_COUNT chain `getSkyFiltered` scales its lod against;
    //   RaygenCommon.hlsli:390-417)
    // and refuses a cube outside it with a one-shot warning - the black-cleared 1x1 placeholder
    // pair then stays in place. The sampler is expected to be the module's LINEAR/REPEAT one; a
    // deviation is reported once and the sampler is used as given. A null cube (either one) or a
    // null sampler restores the placeholder pair.
    // The set-8 set over the pair is rebuilt on the next Render and the replaced set goes through
    // the frame context's retire queue; the real cubes are not framebuffer images, so they and the
    // set survive ReleaseTargets exactly like the placeholder's.
    void SetRenderCubemaps(nvrhi::ITexture *pCubemap, nvrhi::ITexture *pEnvCubemap, nvrhi::ISampler *pSampler);

    bool PrepareCubemapSets(nvrhi::ICommandList *pCommandList);
    nvrhi::BindingLayoutHandle GetCubemapLayout() const { return cubemapLayout; }
    nvrhi::BindingSetHandle GetCubemapTable() const { return cubemapTable; }
    nvrhi::BindingLayoutHandle GetRenderCubemapLayout() const { return renderCubemapLayout; }
    nvrhi::BindingSetHandle GetRenderCubemapSet() const { return renderCubemapSet; }
    bool EnsureBlueNoiseSet(nvrhi::ICommandList *pCommandList) { return PrepareBlueNoiseSet(pCommandList); }
    nvrhi::BindingLayoutHandle GetBlueNoiseLayout() const { return blueNoiseLayout; }
    nvrhi::BindingSetHandle GetBlueNoiseSet() const { return blueNoiseSet; }

    // One call per frame, on the frame context's open command list of 'frameIndex', after
    // RhiRtDirectPass::Render and before the compose chain of the same slot. 'numBounceRays' is
    // `ShGlobalUniform::giBounceRays[0]` exactly as the host wrote it into this frame's uniform
    // (sky.uniform->GetData()->giBounceRays[0]) - the pass halves the dispatch height exactly when
    // it is in (0.25, 0.75), the condition of PathTracer.cpp:203-210, and the shader's own
    // half-res/zero behavior keys off the same uniform member. 'pTopLevel' is the slot's top-level
    // structure, 'pUniformBuffer' the engine's global uniform as a static constant-buffer wrap (the
    // same wrap the primary and direct passes take), 'vertexData' the seven set 3 buffers
    // ('RhiRtPrimaryPass::VertexData'; this pass builds its own set over the primary's layout
    // handle), and 'pFramebuffers' the engine's framebuffer registry. 'width'/'height' are the
    // render resolution the images are sized to; the pass resolves every image extent through
    // Framebuffers::GetImageHandles' 4-tuple form, so the one set-1 image that is not render-sized
    // (Q2_GRAD_SMPL_POS, 1/3) is wrapped at its own extent.
    //
    // What is recorded: the wraps of the 14 set-1 images (created on first use, re-created when the
    // engine re-created an image or the size changed; the replaced wraps and the sets over them go
    // through the frame context's retire queue), the per-slot sets 0-3, the set-5 set if the
    // blue-noise texture changed, the set-8 set if the render-cubemap pair changed, the clear of the
    // placeholder cube on the first list that binds the placeholder (the real cubes skip it), then
    // one `dispatch(ceil(width / 8), ceil((halfRes ? (height + 1) / 2 : height) / 8), 1)` over the direct pass's set-6
    // set and the primary's sets 9/10/11. The five UAV images end the list in
    // UnorderedAccess; the 9 SRV-only images are moved back there after the dispatch, so the next
    // frame's writers (and this pass's own UAVs) find the layout the engine knows.
    //
    // No-op when the pass is not created, the frame index is out of range, the size is zero, the
    // blue-noise texture is not set, the direct pass has no light set for the slot, the TLAS or the
    // framebuffers are missing, or the uniform/vertex-data inputs are missing or in a shape NVRHI's
    // validation refuses.
    // Creates or resizes the ReSTIR GI history buffer outside the frame's command list. The
    // skeleton calls it with the render size before Render; when disabled it keeps a 1x1 stand-in
    // so Set 9 stays bound without wasting 48-99 MiB.
    bool ConfigureGiReservoirs(uint32_t width, uint32_t height, bool halfRes, bool enabled);

    void InvalidateHistory();

    void Render(nvrhi::ICommandList *pCommandList,
                uint32_t frameIndex,
                float numBounceRays,
                nvrhi::rt::IAccelStruct *pTopLevel,
                nvrhi::IBuffer *pUniformBuffer,
                const RhiRtPrimaryPass::VertexData &vertexData,
                const Framebuffers *pFramebuffers,
                uint32_t width,
                uint32_t height);

    // Drops every slot's image wraps and the set over them and the per-slot TLAS/uniform/vertex
    // sets, and retires them through the frame context's queue. The caller has to call it before the
    // engine destroys its framebuffer images (the Framebuffers::PrepareForSize path) - otherwise the
    // wraps reference destroyed VkImages. The module-owned placeholders (the blue-noise set, the two
    // cubemap dummies and their sets) and the set-8 set over the real cubes after SetRenderCubemaps
    // do not reference framebuffer images and survive: the blue-noise asset, the dummies and the
    // procedural-sky cubes live across a resize. The next Render re-reads the handles and re-wraps,
    // so the pass survives a resize without a second Create.
    void ReleaseTargets();

private:
    rhi::RhiCloudShadowBinding cloudShadowBinding;
    rhi::RhiSurfaceStainBinding surfaceStainBinding;
    // One entry per engine frame slot: every framebuffer image is a per-slot (swapped) image and the
    // vertex-data buffers are the slot's RHI copies, so neither the sets over them can be shared
    // across slots. Set 6 is not stored: its set belongs to the direct pass and is fetched per
    // frame, because that pass may replace it (a light-buffer handle change) and the RHI list has to
    // bind whatever set the direct pass's own dispatch used.
    struct Target
    {
        // Set 1: the 24 engine images (the .cpp's FRAMEBUFFER_BINDINGS table) the slot currently
        // wraps and the set over them. The handles are kept in the form Render received them, not as
        // VkImages, because they are what the change detection compares; a change in any of them or
        // in the size means the engine re-created the framebuffers and the wraps and the set have to
        // follow.
        uint64_t imageHandles[24] = {};
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::TextureHandle framebufferTextures[24];
        nvrhi::BindingSetHandle framebufferSet;

        // Set 10: the engine's screen-space motion vectors, wrapped separately so set 1 keeps its
        // own interface.
        nvrhi::TextureHandle motionTexture;
        nvrhi::BindingSetHandle motionSet;

        // Set 0: the pointer is only the cache key that tells whether the set still addresses the
        // current AS; the set itself holds the reference that keeps the AS alive.
        nvrhi::rt::IAccelStruct *topLevel = nullptr;
        nvrhi::BindingSetHandle tlasSet;

        // Set 2: the engine's global uniform never changes, but it is a Render argument here, so the
        // set follows the pointer the same way.
        nvrhi::IBuffer *uniformBuffer = nullptr;
        nvrhi::BindingSetHandle uniformSet;

        // Set 3: the seven buffers of this slot (the host's RHI copies can be re-created when a
        // later frame needs more room, so the pointers are the key).
        nvrhi::IBuffer *vertexBuffers[7] = {};
        nvrhi::BindingSetHandle vertexDataSet;
    };

    bool LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result);
    bool CreateRtPipeline();
    bool EnsureLegacyPipelineCreated();

    bool ValidateCreateBaseInputs();
    bool ValidateCreatePassDependencies();
    bool CreatePassLayouts();
    bool CreateGiLayouts();
    bool RebuildGiReservoirs(uint32_t targetWidth, uint32_t targetHeight, bool targetHalfRes, bool enabled);
    bool ValidateRenderInputs(nvrhi::rt::IAccelStruct *pTopLevel,
                              const Framebuffers *pFramebuffers,
                              nvrhi::IBuffer *pUniformBuffer,
                              const RhiRtPrimaryPass::VertexData &vertexData);

    // Retires the slot's image wraps and the framebuffer set over them (the framebuffer re-create
    // path), and the slot's TLAS/uniform/vertex-data sets (ReleaseTargets).
    void ReleaseFramebufferTarget(Target &target);
    void ReleaseTarget(Target &target);

    // The per-slot sets 0-3, rebuilt when their key changed. Return false when the input is unusable
    // for this frame (the caller skips the dispatch).
    bool PrepareFramebufferTarget(Target &target, uint32_t frameIndex, const Framebuffers *pFramebuffers,
                                  uint32_t width, uint32_t height);
    bool PrepareMotionSet(Target &target, uint32_t frameIndex, const Framebuffers *pFramebuffers,
                          uint32_t width, uint32_t height);
    bool PrepareGiDispatchState(nvrhi::ICommandList *pCommandList, const Target &target,
                                uint32_t width, uint32_t giRows);
    bool PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData);

    // Set 5: builds (or rebuilds, when the texture pointer changed) the one-item set over the
    // blue-noise wrap and announces the state the binding requires on 'pCommandList'. Returns false
    // when no valid texture was set.
    bool PrepareBlueNoiseSet(nvrhi::ICommandList *pCommandList);

    // Set 8: builds (or rebuilds, when a key changed) the four-item set over the coordinator's
    // render-cubemap pair, or over the placeholder pair when none was set. Returns false when the
    // set cannot be created.
    bool PrepareRenderCubemapSet();

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    // Not owned: the host's frame model and shared texture table, the primary and direct passes, all
    // outlive this object.
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    const RhiRtPrimaryPass *primaryPass = nullptr;
    const RhiRtDirectPass *directPass = nullptr;

    // The indirect lighting compute shader with SpecId 0 set to indirectIlluminationMaxAlbedoLayers (1).
    nvrhi::ShaderHandle raygenShader;
    nvrhi::ShaderHandle specializedRaygenShader;

    // The three layouts this module owns: set 1 (the exact 14 items above), set 5 (the blue-noise
    // array) and set 8 (the four render-cubemap items). Set 7 also needs its own bindless layout,
    // because the primary's is private; it is a placeholder like the primary's.
    nvrhi::BindingLayoutHandle framebufferLayout;
    nvrhi::BindingLayoutHandle blueNoiseLayout;
    nvrhi::BindingLayoutHandle cubemapLayout;
    nvrhi::BindingLayoutHandle renderCubemapLayout;

    // Set 5's texture and set. 'blueNoiseSetTexture' is the raw pointer the set was built over, so a
    // replaced wrap re-creates the set; the handle keeps the texture alive and the replaced set goes
    // through the retire queue.
    nvrhi::TextureHandle blueNoiseTexture;
    nvrhi::ITexture *blueNoiseSetTexture = nullptr;
    nvrhi::BindingSetHandle blueNoiseSet;

    // ReSTIR GI: two history slots over the render width and full/half height (48 bytes per pixel).
    // Disabled paths keep a 1x1 stand-in so Set 9 stays bound without wasting memory.
    nvrhi::BindingLayoutHandle giReservoirLayout;
    nvrhi::BindingLayoutHandle giMotionLayout;
    nvrhi::BufferHandle giReservoirs;
    nvrhi::BindingSetHandle giReservoirSet;
    uint32_t giReservoirWidth = 0;
    uint32_t giReservoirHeight = 0;
    bool     giReservoirHalfRes = false;
    bool     giReservoirEnabled = false;
    bool     giReservoirClearPending = false;

    // The two placeholder cube sets: the 32-slot bindless table for set 7 and the two-cube set for
    // set 8, all backed by the same 1x1 dummy texture (the primary pass's placeholder, until the
    // real cubemaps get RHI accessors - a43_recon.md §8.9). 'dummyCubemapCleared' makes the black
    // clear of the set-8 dummy a one-off; the clear is recorded only while the placeholder pair is
    // the current set (the real cubes need no clear).
    nvrhi::TextureHandle dummyCubemapTexture;
    nvrhi::SamplerHandle dummyCubemapSampler;
    nvrhi::DescriptorTableHandle cubemapTable;

    // Set 8's coordinator keys: the raw handles keep the real cubes and their sampler alive (the
    // coordinator's SetRenderCubemaps stores them), the raw pointers are the coordinator keys the
    // current set was built over, so a replaced key rebuilds it in PrepareRenderCubemapSet. Both
    // texture pointers null mean the placeholder pair is the current set (what the module starts
    // with).
    nvrhi::TextureHandle renderCubemapTexture;
    nvrhi::ITexture *renderCubemapSetTexture = nullptr;
    nvrhi::TextureHandle renderCubemapEnvTexture;
    nvrhi::ITexture *renderCubemapEnvSetTexture = nullptr;
    nvrhi::SamplerHandle renderCubemapSampler;
    nvrhi::ISampler *renderCubemapSetSampler = nullptr;
    nvrhi::BindingSetHandle renderCubemapSet;
    bool dummyCubemapCleared = false;

    // The compute pipeline for indirect lighting (Compute + inline RayQuery).
    nvrhi::ComputePipelineHandle pipeline;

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
    bool warnedMissingBlueNoise = false;
    bool warnedBadBlueNoise = false;
    bool warnedBadRenderCubemap = false;
    bool warnedRenderCubemapSampler = false;
    bool warnedMissingLightSet = false;

    bool created = false;
    bool legacyPipelineFailed = false;
};

}
