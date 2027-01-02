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
#include <string>

#include <nvrhi/vulkan.h>

#include "../Common.h"
#include "../VolumetricSmoke.h"

#include "RhiRtPrimaryPass.h"
#include "RhiLiquidWaveBinding.h"
#include "RhiSurfaceStainBinding.h"

namespace qray
{

class Framebuffers;
class RhiRtDirectPass;

namespace rhi
{
class RhiFrameContext;
class RhiTextureTable;
}

// The RHI module of the renderer's reflection/refraction compute pass (`CmReflRefr.comp.spv`,
// Compute + inline `VK_KHR_ray_query`). Dispatched indirectly over the active 8x8 tiles collected
// by `RhiRtPrimaryPass` (`dispatchIndirect` via `GetReflRefrIndirectArgsBuffer`), overwriting the
// G-buffer images for surfaces that reflect or refract.
//
// The host gate is `globalUniform.reflectRefractMaxDepth > 0`. In the frame order this runs after
// `RhiRtPrimaryPass::Render` and the input side of god rays, before their reflected-segment trace
// and before gradient reproject.
//
// Descriptor sets follow the shared compute-RT set order:
//   set 0  TLAS                - the slot's rt::IAccelStruct from RhiAccelStructs::GetTopLevel;
//   set 1  framebuffers        - module-owned set-1 layout (UAVs + sampled SRVs);
//   set 2  global uniform      - own per-slot set over primaryPass's uniformLayout;
//   set 3  vertex data         - own per-slot set over primaryPass's 7-item vertexDataLayout;
//   set 4  textures            - the shared texture table (RhiTextureTable);
//   set 5  particles           - particle proxy / smoke / GPU particle bindings;
//   set 6  light sources       - read-only light set (LightSetConsumer::ReflRefr);
//   set 7  cubemaps            - bindless placeholder cubemap array;
//   set 8  render cubemap      - visible + env cubemaps and samplers (4 items);
//   set 9  portal instances    - ConstantBuffer<PortalInstances_BT>;
//   set 10 tonemapping         - tonemapping params;
//   set 11 ray stats           - primaryPass's ray-stats set;
//   set 12 surface stains      - surface stain binding;
//   set 13 liquid waves        - liquid wave binding;
//   set 14 occluder / tiles    - occluder depth UAV + active-tile list + indirect args buffer.
//
// Specialization constant `maxAlbedoLayerCount` (SpecId 0) is set to `primaryRaysMaxAlbedoLayers`
// (2) via `createShaderSpecialization`.
//
// The image-state contract (a5b §6 risks 4/6): the engine leaves every framebuffer image in
// VK_IMAGE_LAYOUT_GENERAL (= NVRHI's UnorderedAccess) and a native wrap keeps no state between
// command lists (RhiTextureSource.h), so this pass announces that state for all 24 set-1 images
// before its first binding, which turns every automatic barrier into a same-layout UAV barrier or
// an SRV transition that starts from the truth (the primary's contract). After the dispatch the 23
// UAV images end the list in GENERAL already; image 25 was bound as an SRV only, so its
// Texture_SRV requirement left it in VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL
// (vulkan-resource-bindings.cpp:398-435) and this module moves exactly that one image back to
// UnorderedAccess - the next frame's primary pass writes it through its own wrap and the engine's
// present expects GENERAL. The restore list is exactly {25}.
//
// The interface assumption this module is written against: stream S1's fix in `RaygenPrimary.hlsli`
// - the fifteen sampled reads of the conflicting images converted to storage-image reads, the
// legacy twin optionally fixed for source hygiene only. That fix removes the `_Sampled`
// declarations of images 0, 2, 3, 5, 7, 9, 13, 19, 26, 59, 61, 83, 87, 88 and 90 from the Q2
// blob and leaves set 1 at exactly the 24 items the .cpp's table lists; the module's layout
// declares exactly those and nothing else. If the blob in `renderer/Build` is still the pre-fix 39-item
// one, the reflrefr pipeline's set 1 would be refused at dispatch time by the validation device
// (the unfilled pre-fix items) - rebuild the shader before running the pass. The other
// measured facts (SpecId 0, miss 0, four set-8 items, the nine declared sets) do not depend on the
// fix.
//
// Host contract (the skeleton wires the pass, the pass only records):
//  - Create after RhiRtPrimaryPass was created: the pass borrows that module's TLAS, uniform,
//    vertex-data and ray-stats layout handles, its empty layout and empty set, and the shared
//    texture table; all of them have to outlive this object.
//  - SetPortalBuffer once after Create, when the coordinator has wrapped the engine's
//    `PortalList` device-local buffer (4032 B) as a static constant-buffer wrap. `PortalList` owns
//    the buffer; the stream S3 accessors hand the coordinator its staging slot, its device-local
//    buffer and the byte size. The coordinator wraps the device-local buffer with a BufferDesc
//    of at least `PORTAL_MAX_COUNT * sizeof(ShPortalInstance)` bytes, `isConstantBuffer = true`,
//    not volatile, resting in `ResourceStates::ConstantBuffer` with `keepInitialState = true`
//    (the world-uniform wrap's shape, NvrhiFrameSkeleton.cpp:329-342), records the per-frame
//    staging -> device-local copy on the RHI command list before `Render`, and only then calls
//    this setter. The pass takes the raw pointer as its cache key and builds one set per frame
//    slot over the module's set-9 layout; a changed pointer rebuilds the sets through the retire
//    queue, and a null pointer (or a buffer outside the shape above) is refused with a one-shot
//    warning and makes Render skip until a valid buffer arrives. The module does not record the
//    copy itself.
//  - SetRenderCubemaps once after the procedural-sky module (stream S1, RhiProceduralSkyPass) was
//    created and before the first Render (and only again if the cubes are replaced): the real
//    `renderCubemap`/`renderCubemapEnv` pair and the module's LINEAR/REPEAT sampler. Set 8 keeps
//    the black-cleared placeholder pair until then, a null call restores it, and the module's
//    textures have to outlive this pass's use.
//  - Render on the slot's open command list (RhiFrameContext::BeginSlot first), after
//    `RhiRtPrimaryPass::Render` and the input side of the god rays, before the reflected-segment
//    god-rays dispatch (see the ordering paragraph above) and the compose chain's gradient
//    reproject, with the slot's top-level AS, the wrapped global uniform, the
//    same seven vertex-data buffers the primary got (this pass builds its own set over the
//    primary's layout handle), the engine's Framebuffers object and the render resolution. The
//    gate `globalUniform.reflectRefractMaxDepth > 0` is the caller's; this module never looks at
//    the uniform's contents.
//  - Call ReleaseTargets() before Framebuffers::PrepareForSize destroys the framebuffer images.
//
// Must not pull in: the god rays and their shadow map (A5.2), the engine's real cubemaps of set 7
// (A5a - only set 8's procedural-sky content is this module's), the volumetric path (dead in this
// tree), the legacy `RtRaygenReflRefr`, the raster overlay, the
// upscalers, and the portals' *content* - only the set-9 binding of the PortalList buffer is this
// module's, the upload and the copy stay the coordinator's.
//
// The pass is a no-op until Create succeeded and while an input is missing (no TLAS, no
// framebuffers, no uniform, no vertex data, no portal buffer, an image handle the RHI cannot
// wrap); every early return is quiet after the first warning. It is not thread-safe: Render uses
// the per-slot target of the frameIndex it is given, which is the engine's single-threaded per-slot
// frame model (RhiFrameContext).
class RhiRtReflRefrPass final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    RhiRtReflRefrPass();
    ~RhiRtReflRefrPass();

    RhiRtReflRefrPass(const RhiRtReflRefrPass &other) = delete;
    RhiRtReflRefrPass(RhiRtReflRefrPass &&other) noexcept = delete;
    RhiRtReflRefrPass &operator=(const RhiRtReflRefrPass &other) = delete;
    RhiRtReflRefrPass &operator=(RhiRtReflRefrPass &&other) noexcept = delete;

    // 'pDevice' is the RHI device; 'pFrameContext' is the host's frame model (RHI/RhiFrameContext.h)
    // that owns the per-slot command lists and the retire queue every replaced wrap and set goes
    // through; 'pTextureTable' is the host's shared bindless table (RHI/RhiTextureTable.h), whose
    // layout becomes set 4 and whose table is bound with it; 'pPrimaryPass' is the created
    // primary-visibility pass (RHI/RhiRtPrimaryPass.h), which owns the shared set layouts and sets
    // this pipeline and its states use. None of the arguments is owned; all have to outlive this
    // object, and a null or unusable one makes Create fail. 'pShaderFolderPath' is the folder
    // ShaderManager loads the engine blobs from, with the trailing separator; the four RT blobs
    // above are read from it. The pass logs through 'pfnPrint'. Returns false and leaves the pass
    // unusable if a shader, a layout, a resource, the pipeline or the shader table cannot be
    // created.
    bool Create(nvrhi::IDevice *pDevice,
                rhi::RhiFrameContext *pFrameContext,
                rhi::RhiTextureTable *pTextureTable,
                const RhiRtPrimaryPass *pPrimaryPass,
                const RhiRtDirectPass *pDirectPass,
                const char *pShaderFolderPath,
                PrintFunction pfnPrint);

    bool IsCreated() const { return created; }

    // Set 9's one buffer: the coordinator's static constant-buffer wrap of the engine's PortalList
    // device-local array (63 x 64 B); see the class comment's host contract for how and when the
    // wrap and the per-frame copy are made. The handle has to satisfy the shader's contract
    // (`ConstantBuffer<PortalInstances_BT>`, 63 `ShPortalInstance` records), so the setter enforces
    //   desc.isConstantBuffer, !desc.isVolatile, desc.byteSize >= 63 * 64,
    // and a desc outside it is refused with a one-shot warning - the pass then keeps skipping until
    // a valid buffer arrives. The pass holds no reference to the buffer (the per-slot sets do); it
    // keeps the raw pointer only as the sets' cache key, exactly as the primary pass keeps its
    // uniform pointer. Calling the method again with a different buffer rebuilds the per-slot sets
    // through the retire queue, and passing null clears the key (Render then warns once and skips).
    void SetPortalBuffer(nvrhi::IBuffer *pPortalBuffer);

    // Set 8's real content: the coordinator's `renderCubemap`/`renderCubemapEnv` pair and their
    // sampler - stream S1's RhiProceduralSkyPass objects, handed over as bare pointers (its
    // `GetCubemapTexture()`, `GetEnvironmentTexture()` and `GetCubemapSampler()`). The blob
    // declares all four items (measured over CmReflRefr.comp), so both cubes are required;
    // one sampler fills both sampler positions, exactly as the placeholder pair and the engine's
    // set do (both engine SAMPLER bindings name the same LINEAR/REPEAT sampler,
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

    void SetLiquidWaves(nvrhi::IBuffer *pCounters,
                        nvrhi::IBuffer *pHashTable,
                        nvrhi::IBuffer *pTileMeta,
                        nvrhi::ITexture *pAtlas0,
                        nvrhi::ITexture *pAtlas1,
                        nvrhi::ISampler *pSampler)
    {
        liquidWaveBinding.SetResources(pCounters, pHashTable, pTileMeta, pAtlas0, pAtlas1, pSampler);
    }

    void SetLiquidWaveActiveAtlas(uint32_t idx) { liquidWaveActiveAtlas = idx & 1u; }

    // One call per frame, on the frame context's open command list of 'frameIndex', after
    // RhiRtPrimaryPass::Render and the input side of the god rays, before the reflected-segment
    // god-rays dispatch and the compose chain's gradient reproject. The caller applies the legacy
    // gate itself: `globalUniform.reflectRefractMaxDepth > 0` (VulkanDevice.cpp:1011-1014).
    // 'pTopLevel' is the slot's top-level structure, 'pUniformBuffer' the engine's global uniform
    // as a static constant-buffer wrap (the same wrap the primary takes), 'vertexData' the seven
    // set 3 buffers ('RhiRtPrimaryPass::VertexData'; this pass builds its own set over the
    // primary's layout handle), and 'pFramebuffers' the engine's framebuffer registry.
    // 'width'/'height' are the render resolution the images are sized to and the dispatch extents
    // (one ray per pixel, never halved).
    //
    // What is recorded: the wraps of the 24 set-1 images (created on first use, re-created when the
    // engine re-created an image or the size changed; the replaced wraps and the sets over them go
    // through the frame context's retire queue), the per-slot sets 0-3 and 9, the set-8 set if the
    // render-cubemap pair changed, the clear of the placeholder cube on the first list that binds
    // the placeholder (the real cubes skip it), then one `dispatchIndirect(0u)`.
    //
    // The image state contract, spelled out on the class: UnorderedAccess is announced for all 24
    // images before the first binding, and after the dispatch exactly image 25 - the only SRV-only
    // image - is moved back to UnorderedAccess; the 23 UAV images end the list in GENERAL.
    //
    // No-op when the pass is not created, the frame index is out of range, the size is zero, the
    // portal buffer was not set, the TLAS or the framebuffers are missing, or the uniform or
    // vertex-data inputs are missing or in a shape NVRHI's validation refuses.
    // 'pParticleProxies' is the slot's traced particle proxy buffer
    // (RhiAccelStructs::GetParticleProxyBuffer, the frame's sprites), bound at this pass's set 5;
    // it may be null, the set then keeps the last real buffer (or the module's dummy) - the shader
    // only reads it when the frame's TLAS really carries the proxy instance, which the caller's
    // uniform gate already ties to the same condition. 'pLightSet' is this frame's set 6
    // (RhiRtDirectPass::GetLightSet, prepared early through EnsureLightSet): the raygen lights the
    // particle stand-ins with the same sun/cluster data the raster particles use.
    // 'pTonemappingBuffer' is the frame's `ShTonemapping` array as the overlay binds it
    // (Tonemapping::GetBuffer, wrapped by the skeleton): the unlit traced particle stand-ins
    // reproduce the world fragment's exposure factor from its `avgLuminance`, so the raygen reads
    // it at this pass's set 10. A null handle binds the module's one-element placeholder, whose
    // zero average luminance makes the factor 1 (the stand-ins then differ from the raster copies
    // by that factor only in the pathological case the wrap failed).
    struct VolumetricSmokeInput
    {
        nvrhi::IBuffer *paramsBuffer = nullptr;
        nvrhi::IBuffer *puffBuffer = nullptr;
        nvrhi::IBuffer *litBuffer = nullptr;
        nvrhi::ITexture *noise3D = nullptr;
        nvrhi::ISampler *noiseSampler = nullptr;
        uint32_t puffCount = 0;
    };

    void SetVolumetricSmoke(const VolumetricSmokeInput &input) { volumetricSmokeInput = input; }
    void SetGpuParticlePool(nvrhi::IBuffer *pBuffer);
    void SetParticlesAndSmokeActive(bool active) { particlesAndSmokeActive = active; }
    void SetSceneFeatureFlags(bool hasWater, bool hasGlass, bool hasPortals)
    {
        waterActive = hasWater;
        glassActive = hasGlass;
        portalsActive = hasPortals;
    }

    void Render(nvrhi::ICommandList *pCommandList,
                uint32_t frameIndex,
                nvrhi::IBuffer *pParticleProxies,
                nvrhi::IBuffer *pTonemappingBuffer,
                const nvrhi::BindingSetHandle &pLightSet,
                nvrhi::rt::IAccelStruct *pTopLevel,
                nvrhi::IBuffer *pUniformBuffer,
                const RhiRtPrimaryPass::VertexData &vertexData,
                const Framebuffers *pFramebuffers,
                uint32_t width,
                uint32_t height);

    // Drops every slot's image wraps and the sets over them, the per-slot TLAS/uniform/vertex-data
    // sets and the per-slot set-9 sets, and retires them through the frame context's queue. The
    // caller has to call it before the engine destroys its framebuffer images (the
    // Framebuffers::PrepareForSize path) - otherwise the wraps reference destroyed VkImages. The
    // next Render re-reads the handles and re-wraps, so the pass survives a resize without a second
    // Create; the set-9 sets are rebuilt over the same buffer pointer. The module-owned placeholder
    // cubes and the set-8 set (over the real render cubemaps after SetRenderCubemaps) do not
    // reference framebuffer images and survive.
    void ClearParticleLayerIfNeeded(nvrhi::ICommandList *pCommandList,
                                    uint32_t frameIndex,
                                    const Framebuffers *pFramebuffers,
                                    uint32_t width,
                                    uint32_t height);

    void ReleaseTargets();

private:
    rhi::RhiSurfaceStainBinding surfaceStainBinding;
    rhi::RhiLiquidWaveBinding liquidWaveBinding;
    uint32_t liquidWaveActiveAtlas = 0u;

    // One entry per engine frame slot: every framebuffer image is a per-slot (swapped) image and
    // the vertex-data buffers are the slot's RHI copies, so neither the sets over them can be
    // shared across slots. Set 9's set follows the portal buffer pointer the way the primary's
    // uniform set follows the uniform pointer.
    struct Target
    {
        // Set 1: the 25 engine images (the .cpp's FRAMEBUFFER_BINDINGS table) the slot currently
        // wraps and the set over them. The handles are kept in the form Render received them, not
        // as VkImages, because they are what the change detection compares; a change in any of them
        // or in the size means the engine re-created the framebuffers and the wraps and the set
        // have to follow.
        uint64_t imageHandles[28] = {};
        uint32_t width = 0;
        uint32_t height = 0;
        nvrhi::TextureHandle framebufferTextures[28];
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

        // Set 9: the portal buffer the set was built over (the module's SetPortalBuffer pointer is
        // the key) and the set itself.
        nvrhi::IBuffer *portalBuffer = nullptr;
        nvrhi::BindingSetHandle portalSet;

        // Set 5: the particle proxy buffer the set was built over (the caller's pointer is the
        // key; the buffer it names is rewritten every frame, so only a replaced handle rebuilds
        // it) and the set itself.
        nvrhi::IBuffer *particleProxyBuffer = nullptr;
        nvrhi::IBuffer *boundSmokeParamsBuffer = nullptr;
        nvrhi::IBuffer *boundSmokePuffBuffer = nullptr;
        nvrhi::IBuffer *boundSmokeLitBuffer = nullptr;
        nvrhi::ITexture *boundSmokeNoise3D = nullptr;
        nvrhi::ISampler *boundSmokeSampler = nullptr;
        nvrhi::IBuffer *boundGpuParticlePoolBuffer = nullptr;
        nvrhi::BindingSetHandle particleSet;

        // Set 10: the tonemapping buffer the set was built over, the same pointer-keyed shape.
        nvrhi::IBuffer *tonemappingBuffer = nullptr;
        nvrhi::BindingSetHandle tonemappingSet;

        // Lightweight wrap used when RtQ2ReflectRefract is skipped so Q2_PARTICLE_LAYER is cleared
        // once per idle streak without building full pass wraps/sets.
        nvrhi::TextureHandle particleLayerClearTexture;
        uint64_t particleLayerClearHandle = 0;
        bool particleLayerCleared = false;
    };

    bool LoadShader(const char *pFileName, nvrhi::ShaderType type, nvrhi::ShaderHandle &result);
    bool BuildComputePipeline(nvrhi::IShader *pShader,
                              const char *pName,
                              nvrhi::ComputePipelineHandle &outPipeline);
    bool CreateRtPipeline();
    nvrhi::IComputePipeline *GetOrCreatePipeline(uint32_t variantMask);
    nvrhi::IComputePipeline *GetOrCreateWaterFastPipeline();

    bool ValidateRenderInputs(nvrhi::IBindingSet *pLightSet,
                              nvrhi::rt::IAccelStruct *pTopLevel,
                              const Framebuffers *pFramebuffers,
                              nvrhi::IBuffer *pUniformBuffer,
                              const RhiRtPrimaryPass::VertexData &vertexData);

    // Retires the slot's image wraps and the framebuffer set over them (the framebuffer re-create
    // path), and the slot's TLAS/uniform/vertex-data/portal sets (ReleaseTargets).
    void ReleaseFramebufferTarget(Target &target);
    void ReleaseTarget(Target &target);

    // The per-slot sets 0-3, rebuilt when their key changed. Return false when the input is
    // unusable for this frame (the caller skips the dispatch).
    bool PrepareTlasSet(Target &target, nvrhi::rt::IAccelStruct *pTopLevel);
    bool PrepareUniformSet(Target &target, nvrhi::IBuffer *pUniformBuffer);
    bool PrepareVertexDataSet(Target &target, const RhiRtPrimaryPass::VertexData &vertexData);

    // Set 9: builds (or rebuilds, when the pointer changed) the one-item set over the module's
    // portal layout. Returns false when no valid buffer was set (a one-shot warning).
    bool PreparePortalSet(Target &target);

    // Set 5 over 'pParticleProxies' (or the module's dummy while the caller has none and the slot
    // never had one): the set follows the buffer pointer, so a replaced handle rebuilds it through
    // the retire queue while the per-frame contents never do.
    struct ResolvedParticleSmokeKeys
    {
        nvrhi::IBuffer *proxyBuffer = nullptr;
        nvrhi::IBuffer *smokeParams = nullptr;
        nvrhi::IBuffer *smokePuffs = nullptr;
        nvrhi::IBuffer *smokeLit = nullptr;
        nvrhi::ITexture *smokeNoise3D = nullptr;
        nvrhi::ISampler *smokeSampler = nullptr;
        nvrhi::IBuffer *gpuParticlePool = nullptr;
    };

    nvrhi::BindingLayoutHandle CreateParticleAndSmokeLayout();
    ResolvedParticleSmokeKeys ResolveParticleSmokeKeys(
        const Target &target, nvrhi::IBuffer *pParticleProxies) const;
    bool AreParticleSmokeKeysEqual(
        const Target &target, const ResolvedParticleSmokeKeys &keys) const;
    bool PrepareParticleSet(nvrhi::ICommandList *pCommandList, Target &target,
                            nvrhi::IBuffer *pParticleProxies);
    bool CreateDummySmokeResources();
    void EnsureDummySmokeResources(nvrhi::ICommandList *pCommandList);

    // Set 10 over 'pTonemappingBuffer' (or the module's placeholder while the caller has none -
    // its one zero record is written on the first list that binds it, so the shader's exposure
    // factor reads a defined 1).
    bool PrepareTonemappingSet(nvrhi::ICommandList *pCommandList, Target &target,
                               nvrhi::IBuffer *pTonemappingBuffer);

    // Set 8: builds (or rebuilds, when a key changed) the four-item set over the coordinator's
    // render-cubemap pair, or over the placeholder pair when none was set. Returns false when the
    // set cannot be created.
    bool PrepareRenderCubemapSet();

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;
    std::string shaderFolderPath;

    // Not owned: the host's frame model, the shared texture table and the primary pass, all
    // outlive this object.
    rhi::RhiFrameContext *frameContext = nullptr;
    rhi::RhiTextureTable *textureTable = nullptr;
    const RhiRtPrimaryPass *primaryPass = nullptr;

    // The reflect/refraction compute shader specialized on (particles, water, glass, portals).
    static constexpr uint32_t kPipelineVariantCount = 16u;
    nvrhi::ShaderHandle raygenShader;
    std::array<nvrhi::ShaderHandle, kPipelineVariantCount> specializedShaders;
    nvrhi::ShaderHandle waterFastShader;
    nvrhi::ShaderHandle waterFastSpecializedShader;

    // The four layouts this module owns: set 1 (the exact 24 items above), set 9 (the one portal
    // constant buffer), set 7 (a bindless cube table like the siblings' placeholder) and set 8
    // (the four render-cubemap items, unlike the primary's two). Every other layout is the
    // primary's own handle.
    nvrhi::BindingLayoutHandle framebufferLayout;
    nvrhi::BindingLayoutHandle portalLayout;

    // Set 6: the direct pass's light layout handle (borrowed, kept alive here) and set 5's one-item
    // particle proxy layout, which this module owns. The dummy buffer fills set 5 before the first
    // frame that carries proxies, so the slot's set never has an unfilled item.
    nvrhi::BindingLayoutHandle lightLayout;
    nvrhi::BindingLayoutHandle particleLayout;
    nvrhi::BufferHandle particleDummyBuffer;
    nvrhi::BufferHandle smokeDummyParamsBuffer;
    nvrhi::BufferHandle smokeDummyPuffBuffer;
    nvrhi::BufferHandle smokeDummyLitBuffer;
    nvrhi::BufferHandle gpuParticleDummyBuffer;
    nvrhi::TextureHandle smokeDummyNoise3D;
    nvrhi::SamplerHandle smokeDummySampler;
    bool smokeDummyInitialized = false;
    VolumetricSmokeInput volumetricSmokeInput;
    nvrhi::IBuffer *gpuParticlePoolBuffer = nullptr;

    // Set 10: the one-item `StructuredBuffer<ShTonemapping>` layout the raygen's exposure read
    // uses, and the placeholder buffer for a frame that brought none.
    nvrhi::BindingLayoutHandle tonemappingLayout;
    nvrhi::BufferHandle tonemappingDummyBuffer;
    bool tonemappingDummyInitialized = false;
    nvrhi::BindingLayoutHandle cubemapLayout;
    nvrhi::BindingLayoutHandle renderCubemapLayout;

    // Set 9's key (the coordinator's wrap) and the one-shot warnings of its shape.
    nvrhi::IBuffer *portalBuffer = nullptr;
    bool warnedBadPortalBuffer = false;
    bool warnedMissingPortalBuffer = false;

    // The placeholder cube of sets 7 and 8: one 1x1 RGBA8_UNORM TextureCube, one engine sampler,
    // the 32-slot bindless table and the four-item render-cubemap set, all module-owned (until the
    // real cubemaps get RHI accessors, A5a). 'dummyCubemapCleared' makes the black clear of the
    // set-8 dummy a one-off; the default `rt_physical_sky 1` path samples `renderCubemapEnv` and
    // must not read undefined contents. The clear is recorded only while the placeholder pair is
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

    // Specialized compute pipelines for reflection/refraction (Compute + inline RayQuery),
    // keyed by bitmask: bit0=particles/smoke, bit1=water/acid, bit2=glass, bit3=portals.
    std::array<nvrhi::ComputePipelineHandle, kPipelineVariantCount> pipelines;
    nvrhi::ComputePipelineHandle waterFastPipeline;
    bool particlesAndSmokeActive = true;
    bool waterActive = true;
    bool glassActive = true;
    bool portalsActive = true;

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
    bool warnedUnexpectedSize = false;
    bool warnedBadRenderCubemap = false;
    bool warnedRenderCubemapSampler = false;
    bool warnedMissingLightSet = false;

    bool created = false;
};

}
