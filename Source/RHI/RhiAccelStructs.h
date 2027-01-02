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
#include <vector>

#include <nvrhi/nvrhi.h>

#include "../Common.h"
#include "../Containers.h"
#include "../Generated/ShaderCommonC.h"
#include "../LiquidWaveMesh.h"
#include "../ParticleProxies.h"
#include "../VisibilityChunkGraph.h"
#include "../VisibilityZoneGraph.h"
#include "../VolumetricSmoke.h"

namespace qray
{
class ASManager;
class GeomInfoManager;
class VertexCollector;
}

namespace qray::rhi
{

class RhiCommandRecorder;
class RhiFrameContext;

// The RHI copy of the engine's acceleration structures, on the RHI side of the `rhiframe` split: one
// NVRHI bottom-level structure (BLAS) per non-empty geometry component of the engine's ASManager and
// one top-level structure (TLAS) per frame slot that references **these** structures.
//
// Coexistence with the legacy AS path - this module removes or changes nothing:
//  - Under `rhiframe` the game still calls its level-load entry points, so ASManager builds its own
//    static BLAS synchronously (ASManager::SubmitStaticGeometry, which waits for its fence) and its
//    own TLAS preparation/build keep running on the legacy command buffer. This module adds a second,
//    parallel set of NVRHI-owned structures over the same engine geometry; GetTopLevel() is what the
//    debug-trace pass binds.
//  - The engine's dynamic components stay stale under `rhiframe` (their geomCount/AS are only
//    written by the legacy SubmitDynamicGeometry, which the RHI path bypasses), which is exactly why
//    the instance records are synthesized here from the collectors and the engine's public attribute
//    rules instead of being translated from the engine's prepared list.
//
// Where the data comes from:
//  - Static BLAS: the geometry descriptors are translated from the static collector's own
//    VkAccelerationStructureGeometryKHR entries (VertexCollector::GetASGeometries): triangles,
//    position at offset 0 with a 52-byte stride (ShVertex), R32_UINT indices, one NVRHI geometry
//    entry per surface, and the surface's row-major 12-float transform (GeometryDesc::setTransform)
//    read from the collector's staging transform array - the same source GetGeometryDrawInfos uses.
//    NVRHI copies that transform into its own upload buffer at build time, so the engine's
//    transforms buffer is never referenced by NVRHI. The addresses in those engine descriptors are
//    absolute device addresses; NVRHI wants offsets into a buffer it has a handle for, which is what
//    the wrap of the collector's vertex and index buffers and the subtraction in the .cpp are for.
//  - Static level changes: ASManager::SubmitStaticGeometry destroys every static component and
//    rebuilds the non-empty ones (and also runs when the new level is empty), so every handle and
//    address this module mirrored is from the previous level. The module samples
//    ASManager::GetStaticGeneration() on every BuildStatic and, when it changed, retires the whole
//    static set and rebuilds from the new components in the same call.
//  - Dynamic BLAS: the dynamic collector's *staging* buffers are what the game fills every frame
//    (VertexCollector::AddGeometry), but they carry VK_BUFFER_USAGE_TRANSFER_SRC_BIT only, so they
//    can never be an acceleration-structure build input themselves. Each slot therefore owns two RHI
//    copy buffers (vertex and index) and the RHI list copies the used prefix of the frame into them
//    before the builds; the engine's shared device-local dynamic buffers are never written by this
//    module. The geometry descriptors are then the same translation as the static ones, with the RHI
//    copy buffers as the NVRHI buffers and the engine's own addresses only used for the offset
//    arithmetic (the copy starts at offset 0 with the same layout).
//  - Instance records: built on the CPU, per instance from ASManager::GetTLASInstanceForFilter - the
//    engine's own mask / custom-index / SBT-offset / flag rules (ASManager.cpp) - plus this module's
//    BLAS handle in the reference field, which that function deliberately leaves alone. A
//    VkAccelerationStructureInstanceKHR and an rt::InstanceDesc are layout-identical and their flag
//    bits agree, but the translation is explicit so the reference becomes setBLAS(handle).
//  - Order: the engine's own traversal. Static components come first, in the order
//    GetStaticBlasComponents() enumerates them (= the filter grid order of
//    VertexCollectorFilterTypeFlags_IterateOverFlags), then the slot's dynamic filters in the same
//    grid order. Every instance the module adds is one the engine would add if its own dynamic
//    components were live: the same filters, the same cull decisions, the same order. That order is
//    also what the engine's per-instance uniform arrays index by (WriteInstanceGeomInfo), so
//    instanceGeomInfoOffset[i] describes instance i of the TLAS this module builds.
//  - Vertex data (RT set 3): the eight buffers the traced passes fetch geometry from. The static
//    vertex and index buffers are the collector's device-local buffers, which the engine's
//    SubmitStaticGeometry fills even under `rhiframe`; this module wraps them a second time with the
//    stride a StructuredBuffer binding needs, and leaves the dedicated AS-input wraps untouched.
//    The dynamic vertex and index data is this module's per-slot copy buffers - under `rhiframe` the
//    engine's shared device-local dynamic buffers are written only by SubmitDynamicGeometry, which
//    the RHI path bypasses, and the per-slot copies are what the dynamic BLAS are built from, so the
//    AS and the vertex fetch describe the same bytes. The remaining four buffers are RHI copies as
//    well: the geometry records (geometryInstances), the previous-frame match table
//    (geomIndexPrevToCur) and the previous-frame dynamic vertices and indices. The engine's copies of
//    the first two live in GeomInfoManager::CopyFromStaging, which the RHI path never calls (only the
//    level-load submission does, and only for slot 0), and its previous-frame buffers are fed from
//    the never-filled device-local dynamic buffers, so all four would be stale under `rhiframe`.
//    GetVertexDataBuffers() is the per-frame answer: the geometry records are copied for the ranges
//    this frame's instances can read, and the previous-frame dynamic data is copied from the other
//    slot's dynamic copy - the only source that still holds the previous frame's bytes. The
//    per-instance geometry ranges the uniform needs are GetInstanceGeometryInfo().
//  - Dynamic vertex normals: the game uploads the dynamic geometry (entities, water) with zero
//    normals plus QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT, and the engine's vertex-preprocessing
//    pass (VertexPreprocessing::Preprocess, CmVertexPreprocess.comp) is what fills ShVertex::normal.
//    Under `rhiframe` that pass writes the engine's own device-local dynamic buffers, which the
//    traced passes never read - they read this module's per-slot copies - so the normals would stay
//    zero. CreateVertexPreprocessing loads the same engine blob and creates that pass's pipeline on
//    the RHI side (the engine's set 0 uniform, its set 1 vertex-data buffers with the two vertex
//    buffers as UAVs, and its push constant, specialized to the dynamic-only mode) and
//    RecordVertexPreprocessing dispatches it over those copies after the frame's uniform upload, so
//    the bytes the TLAS and the traced passes read carry the generated normals. The static world's
//    normals keep coming from the engine's own pass on the legacy command buffer (the committed
//    half), because the RHI's static vertex buffer *is* the engine's static device-local buffer.
//    The previous-frame dynamic copies need no such pass: no shader reads a normal out of them (the
//    traced passes take only their positions, VertexData.hlsli:182-185).
//  - Two-frame warm-up: none. The records are host-side and NVRHI copies them into its own upload
//    buffer inside buildTopLevelAccelStruct, so the slot's TLAS of frame N describes frame N. The
//    one-frame lag the A3.0 instance-buffer path documented came from reading the engine's
//    device-local instance buffer, which is no longer used.
//
// Dynamic BLAS sizing and replacement:
//  - NVRHI sizes each rt::IAccelStruct from the descriptors given to createAccelStruct and errors at
//    build time if the allocation is smaller than the build requires, and neither rt::IAccelStruct
//    nor the pinned NVRHI exposes the data buffer, its size, or the native VkDevice needed to query
//    the requirement (there is no ASManager size wrapper either). The create-time size covers any
//    later build whose per-geometry primitive counts and vertex counts are at most the create-time
//    ones, whose stride, vertex format, indexedness and transform presence are unchanged, and whose
//    geometry count does not grow, with equal geometry and build flags
//    (vkGetAccelerationStructureBuildSizesKHR). The handle is therefore reused while every build
//    fits its envelope and is recreated only when a build no longer does; a recreated handle
//    retires the old one through RhiFrameContext::Retire and adopts a new envelope. Geometry flags,
//    the vertex format and the build flags are invariants of the filter key (VertexCollector) and
//    of MakeGeometryDesc, so the remaining equalities hold by construction.
//  - `rt_dyn_blas_headroom` (percent, default 25; 0 restores the exact create-time envelope) makes
//    the adopted envelope larger than the shape that created it: the create descriptors pad every
//    geometry's primitive count (and vertex count) by the percentage with small floors, and the
//    same percentage of extra geometry slots is appended, sized from the list's mean counts and
//    carrying its most common stride/indexedness/transform triple, so a list that fluctuates within
//    that padding reuses the handle and its allocation. The padded shape is built once, at create,
//    by the same helper that pads the descriptors, so the envelope and the allocation cannot
//    disagree, and no build is recorded for a shape the envelope rejected - i.e. every build fits
//    the allocation and the build-time size guard inside NVRHI is only a last-resort safety net.
//    The allocation cost of the padding is what DynamicFilterCounters::envelopePrimitives reports
//    against listPrimitives (the same counters the as.filter bench row averages).
//  - A dynamic filter that is empty in a frame records nothing and produces no instance, but its
//    handle stays alive: a TLAS of an earlier frame may still reference it while the queue has not
//    finished. The next frame that brings geometry either rebuilds it, while the frame's shape fits
//    the create-time envelope, or replaces it when it does not.
//  - NVRHI never holds a reference to the BLAS an instance points at (it only transitions its state
//    when the TLAS is recorded), so a replaced BLAS is protected from release solely by this module's
//    retire call - every replaced handle goes through RhiFrameContext::Retire.
//
// Call order per frame, on the slot's open command list (RhiFrameContext::BeginSlot first):
//   1. BuildStatic(commandList)                          - every frame; rebuilds after a level change,
//                                                          a no-op while the set is current;
//   2. BuildTopLevel(commandList, frameIndex, rayCullMaskWorld, allowGeometryWithSkyFlag,
//      disableRayTracedGeometry)                         - every frame the TLAS is wanted.
//   3. RecordVertexPreprocessing(commandList, frameIndex, uniformBuffer)
//                                                       - once the frame's uniform upload - the one
//                                                         NvrhiFrameSkeleton::Render records after
//                                                         BuildTopLevel - has made this frame's
//                                                         per-instance ranges visible.
// The one-time summary line (static figures as in A3.0, plus the dynamic BLAS/geometry/triangle
// figures, the frame's dynamic and vertex-data copy volumes and the total TLAS instance count) is
// printed on the first BuildTopLevel after the static decision, with a grace period of 300 frames
// for a scene that never brings static geometry. A filter that has geometry but no RHI BLAS (a
// failed create) is reported once as well.
class RhiAccelStructs final
{
public:
    using PrintFunction = std::function<void(const char *)>;

    RhiAccelStructs();
    ~RhiAccelStructs();

    RhiAccelStructs(const RhiAccelStructs &other) = delete;
    RhiAccelStructs(RhiAccelStructs &&other) noexcept = delete;
    RhiAccelStructs &operator=(const RhiAccelStructs &other) = delete;
    RhiAccelStructs &operator=(RhiAccelStructs &&other) noexcept = delete;

    // 'pDevice' is the RHI device (only the Vulkan backend is used, but nothing here is backend
    // specific). 'pFrameContext' is the host's frame model (RHI/RhiFrameContext.h): it owns the
    // retire queues every replaced structure and copy buffer goes through, and it is not owned.
    // 'pAsManager' is the engine's AS registry (ASManager.h), reachable from the host through
    // Scene::GetASManager(): it provides the collectors, the static geometry component set, the
    // TLAS instance attribute rules and the static generation counter; it is not owned either and
    // has to outlive this object (the host's device does). 'pfnPrint' is the host's log callback
    // (NvrhiFrameSkeleton::PrintFunction), used once for the summary and for warnings.
    //
    // Wraps the static collector's device-local vertex and index buffers and the per-slot dynamic
    // collectors' staging vertex and index buffers, so that the engine's VkBuffers can be referenced
    // by the NVRHI builds and copies; the static BLAS themselves are created on the first
    // BuildStatic that sees static geometry (at this point the geometry that the create-time
    // descriptors are sized from must be the geometry that is built, and at host-creation time the
    // static collector is normally still empty).
    //
    // Returns false and leaves the object empty if the device, the frame context or the AS manager
    // is null, or if one of the wraps fails; the host then keeps the legacy path only. Calling it
    // again on a created object is a no-op that returns true.
    bool Create(nvrhi::IDevice *pDevice,
                RhiFrameContext *pFrameContext,
                ASManager *pAsManager,
                PrintFunction pfnPrint);

    bool IsCreated() const { return device != nullptr; }

    // Prepares the RHI-side run of the engine's vertex-preprocessing pass over the slot's dynamic
    // copy buffers (see the class comment, "Dynamic vertex normals"). 'pShaderFolderPath' is the
    // folder ShaderManager loads the engine blobs from, with the trailing separator; the pass loads
    // `CmVertexPreprocess.comp.spv` (ShaderManager.cpp:66) from it, so the RHI pass and the legacy
    // pass run the same shader. Call it after Create and before the first BuildTopLevel; calling it
    // on a prepared object is a no-op that returns true. Returns false and prints one warning when
    // the shader, a layout or the pipeline cannot be created: the module then keeps its existing
    // behaviour and the dynamic geometry keeps the uploaded normals (zero for the surfaces the game
    // uploads with QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT). Unlike a Create failure this is not
    // fatal for the frame - only the generated normals are lost.
    bool CreateVertexPreprocessing(const char *pShaderFolderPath);
    bool CreateVisibilityProbe(const char *pShaderFolderPath, nvrhi::IBindingLayout *pRayStatsLayout);
    void RecordVisibilityProbe(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               nvrhi::IBuffer *pUniformBuffer,
                               nvrhi::IBindingSet *pRayStatsSet);
    void UpdateFrameChunkVisibility(uint32_t frameIndex,
                                    const float cameraPos[3],
                                    const float viewProjColMajor[16],
                                    const uint32_t gpuVisWords[16],
                                    bool hasValidGpuFeedback,
                                    uint32_t frameId);
    VisibilityChunkSnapshot GetVisibilityChunkSnapshot() const;
    uint32_t GetStaticVisibilityChunkCount() const;
    uint32_t GetActiveStaticChunkCount() const;
    uint32_t GetCulledStaticChunkCount() const;
    uint32_t GetCulledInstancedDrawCount() const;
    uint32_t GetCulledDynamicGeomCount() const noexcept;
    void ResetCulledDynamicGeomCount() noexcept;
    void IncrementCulledDynamicGeomCount() noexcept;
    bool ShouldKeepDynamicWorldAabb(uint32_t filterFlags,
                                    const float worldMin[3],
                                    const float worldMax[3]) const;

    void SetVisibilityZoneGraph(const VisibilityZoneGraph *pGraph);
    void SetFrameVisibilityZoneState(const VisibilityZoneFrameState &state);
    void CollectOpaqueDoorBlockerAabbs(uint32_t frameIndex,
                                       std::vector<std::array<float, 6>> &outBlockers) const;

    // Records the static BLAS of the current static geometry: one rt::IAccelStruct per non-empty
    // static component, one NVRHI geometry per surface. Retires and recreates the whole set when
    // ASManager::GetStaticGeneration changes (a level load, including one that leaves the static
    // geometry empty); otherwise does nothing after the first successful recording, and does nothing
    // (but stays ready) on a frame whose static collector has no geometry yet, so the build happens
    // on the first frame that follows a level load. Must be called on the slot's open command list,
    // before BuildTopLevel.
    // Records the static BLAS of the current static geometry and consumes any pending instanced
    // mesh uploads into the static vertex/index pool.
    using DynamicLiquidWakeMover = LiquidWakeMoverBounds;

    bool HasLiquidWaveBlases() const { return !liquidWaveBlas.empty(); }
    uint32_t AdvanceLiquidWaveRing();
    uint32_t GetActiveLiquidWaveRing() const { return activeLiquidWaveRing; }
    void RefitLiquidBlases(nvrhi::ICommandList *pCommandList, uint32_t activeRing);
    nvrhi::IBuffer *GetStaticVertexDataBuffer() const { return staticVertexDataBuffer.Get(); }
    uint32_t GetStaticGeneration() const { return staticGeneration; }
    void CollectDynamicLiquidWakeMovers(uint32_t frameIndex,
                                        std::vector<DynamicLiquidWakeMover> &outMovers) const;

    void BuildStatic(nvrhi::ICommandList *pCommandList, uint32_t frameIndex = 0);

    // Records the slot's dynamic geometry and TLAS build for this frame:
    //  - copies the used prefix of the slot's dynamic vertex and index staging into the slot's RHI
    //    copy buffers (growing them on demand through Retire) and records one PreferFastBuild BLAS
    //    per non-empty dynamic filter from them;
    //  - synthesizes the instance array: the static components first, then the dynamic filters, each
    //    from ASManager::GetTLASInstanceForFilter with this module's BLAS handle, in the engine's
    //    filter-grid order (see the class comment);
    //  - creates (and, when a later frame needs more, grows once) the slot's TLAS and records the
    //    build with ICommandList::buildTopLevelAccelStruct from that host array.
    // 'rayCullMaskWorld', 'allowGeometryWithSkyFlag' and 'disableRayTracedGeometry' are the frame
    // inputs the host passes to ASManager::PrepareForBuildingTLAS, so the culling decisions match
    // the legacy path; 'disableRayTracedGeometry' skips all instance work and records nothing,
    // leaving the slot's previous TLAS in place (as a zero instance count always has). A frame whose
    // instances were all culled does the same. Must be called on the same open command list as
    // BuildStatic.
    // 'pParticleProxies'/'particleProxyCount' are the frame's traced particle stand-ins
    // (ParticleProxies.h, collected by the host). A non-empty list appends one extra TLAS instance
    // after the engine's own - the reserved last slot - whose BLAS holds one AABB per proxy and
    // whose instance mask carries INSTANCE_MASK_PARTICLE alone, so no scene TraceRay can address
    // it: only the reflect/refract raygen's inline query opts in. The reserved slot gets a {0, 0}
    // geometry range (it has no engine geometries) and its BLAS is rebuilt each frame from the
    // frame's records. An empty list, a list over MAX_PARTICLE_PROXY_COUNT or
    // 'disableRayTracedGeometry' records nothing and leaves the slot's previous TLAS in place.
    void SetVolumetricSmokePuffs(const VolumetricSmokePuff *pPuffs, uint32_t count);

    void BuildTopLevel(nvrhi::ICommandList *pCommandList,
                       uint32_t frameIndex,
                       uint32_t rayCullMaskWorld,
                       bool allowGeometryWithSkyFlag,
                       bool disableRayTracedGeometry,
                       const ParticleProxy *pParticleProxies,
                       uint32_t particleProxyCount);

    // Runs the engine's vertex preprocessing over the slot's dynamic copies (see the class comment,
    // "Dynamic vertex normals"): one dispatch of `CmVertexPreprocess.comp.spv`, specialized to
    // VERT_PREPROC_MODE_ONLY_DYNAMIC, over the very copies the slot's TLAS and the traced passes
    // use, so the shading normals the game asked for (QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT)
    // exist in the bytes that are traced. It has to be recorded after the frame's uniform upload:
    // the pass reads the per-instance geometry ranges out of that uniform, and the upload is what
    // makes this frame's ranges - the ones BuildTopLevel's instance synthesis filled - visible to
    // the GPU, so a call before it would iterate the previous frame's ranges. 'pUniformBuffer' is
    // that uploaded uniform (NvrhiFrameSkeleton's global-uniform wrap).
    // Does nothing when the pass was never prepared, the frame produced no dynamic instance, the
    // uniform is not a static constant-buffer wrap, or one of the vertex-data buffers is missing.
    void RecordVertexPreprocessing(nvrhi::ICommandList *pCommandList,
                                   uint32_t frameIndex,
                                   nvrhi::IBuffer *pUniformBuffer,
                                   bool includeStatic = false);

    // The slot's TLAS, or null while the slot has never been built. The caller does not own the
    // handle; a re-created TLAS replaces it, and the debug-trace pass has to re-read it.
    nvrhi::rt::IAccelStruct *GetTopLevel(uint32_t frameIndex) const;

    // The eight buffers of the RT vertex-data set (set 3): the same descriptors
    // ASManager::CreateDescriptors lays out, in the raw binding order the shaders spell with
    // [[vk::binding(BINDING_*, DESC_SET_VERTEX_DATA)]] (Generated/ShaderCommonC.h:19-26) - static
    // vertices, dynamic vertices, static indices, dynamic indices, the geometry records, the
    // previous-frame match table, and the previous-frame dynamic vertices and indices. Every one is
    // a structured buffer whose element stride is its shader type's (ShVertex 52 B, uint 4 B,
    // ShGeometryInstance 256 B, int 4 B), so the caller creates the set 3 layout with
    // BindingLayoutItem::StructuredBuffer_SRV(0..7) and the default binding offsets
    // (RhiPipeline.h documents that slot N of a shader-resource item is raw binding N).
    //
    // A null handle means the module could not create that buffer for the slot (Create was never
    // called, or a wrapper/copy buffer could not be created); the caller must not bind the set then.
    // Create() pre-creates all eight with a minimal (for the match table, full) size, so a created
    // module answers with eight non-null handles from the first frame on. Every non-null handle
    // stays valid until the next BuildTopLevel of the same slot, and the per-slot copies keep the
    // previous frame's content while its submission still runs.
    struct VertexDataBuffers
    {
        nvrhi::IBuffer *staticVertices = nullptr;
        nvrhi::IBuffer *dynamicVertices = nullptr;
        nvrhi::IBuffer *staticIndices = nullptr;
        nvrhi::IBuffer *dynamicIndices = nullptr;
        nvrhi::IBuffer *geometryInstances = nullptr;
        nvrhi::IBuffer *geometryInstancesMatchPrev = nullptr;
        nvrhi::IBuffer *previousDynamicVertices = nullptr;
        nvrhi::IBuffer *previousDynamicIndices = nullptr;
    };

    // The slot's vertex-data set as of its last BuildTopLevel. The caller does not own the buffers.
    VertexDataBuffers GetVertexDataBuffers(uint32_t frameIndex) const;

    // The per-instance geometry information the shaders read for the TLAS of the last BuildTopLevel
    // (whichever slot it built): 'pInstanceGeomInfoOffset[i]' and 'pInstanceGeomInfoCount[i]' are
    // exactly the values the engine's WriteInstanceGeomInfo writes into
    // globalUniform.instanceGeomInfoOffset / instanceGeomCount for instance i
    // (ASManager.cpp:1016-1028) - the filter's global-array offset and its geometry count - in the
    // same order: the static components in GetStaticBlasComponents() order, then the slot's dynamic
    // filters in filter-grid order. The caller uses them to patch the uniform's CPU copy after
    // BuildTopLevel and before its upload.
    // Both arrays must hold MAX_TOP_LEVEL_INSTANCE_COUNT (45) int32 values. Returns the number of
    // entries written, i.e. that build's instance count; 0 means this frame's build produced no
    // instance list (disabled, not built yet, or every instance culled), and the caller then leaves
    // the uniform's CPU copy alone.
    uint32_t GetInstanceGeometryInfo(int32_t *pInstanceGeomInfoOffset,
                                      int32_t *pInstanceGeomInfoCount) const;
    struct TopLevelDynamicInputs
    {
        uint32_t frameIndex = 0;
        uint32_t rayCullMaskWorld = 0;
        bool allowGeometryWithSkyFlag = false;
        bool disableRayTracedGeometry = false;
        bool disableDynCollector = false;
        const ParticleProxy *pParticleProxies = nullptr;
        uint32_t particleProxyCount = 0;
        const VolumetricSmokePuff *pSmokePuffs = nullptr;
        uint32_t smokePuffCount = 0;
    };

    static constexpr uint32_t kMaxPreparedDynamicBuckets = 20u;

    struct PreparedDynamicBatch
    {
        struct Entry
        {
            nvrhi::rt::IAccelStruct *handle = nullptr;
            const nvrhi::rt::GeometryDesc *geometries = nullptr;
            uint32_t geometryCount = 0u;
            nvrhi::rt::AccelStructBuildFlags buildFlags = nvrhi::rt::AccelStructBuildFlags{};
        };

        std::array<Entry, kMaxPreparedDynamicBuckets> entries = {};
        uint32_t count = 0u;
    };

    bool PrepareDynamicTopLevelStage(nvrhi::ICommandList *pCommandList, const TopLevelDynamicInputs &inputs);
    bool PrepareDynamicBlasParallel(nvrhi::ICommandList *pPrefixCommandList,
                                    const TopLevelDynamicInputs &inputs,
                                    RhiCommandRecorder *pRecorder,
                                    PreparedDynamicBatch &outBatch);
    void RecordDynamicTopLevelProxies(nvrhi::ICommandList *pCommandList,
                                      const TopLevelDynamicInputs &inputs);
    void RecordDynamicBlasShard(nvrhi::ICommandList *pCommandList,
                                const PreparedDynamicBatch &batch,
                                uint32_t begin,
                                uint32_t end) const;
    bool BuildTopLevelFromPreparedDynamic(nvrhi::ICommandList *pCommandList,
                                          const TopLevelDynamicInputs &inputs,
                                          nvrhi::IBuffer *pUniformBuffer);
    bool IsStaticBuiltAndGenerationCurrent() const;

    struct WorldAabb
    {
        float min[3] = {};
        float max[3] = {};
    };

    static bool IsWorldAabbInFrustum(const float viewProj[16],
                                     const float aabbMin[3],
                                     const float aabbMax[3]);

    bool HasGlassInstances() const { return hasGlassInstances; }
    bool HasReflRefrGeometry(uint32_t frameIndex) const;
    bool HasGlassGeometry(uint32_t frameIndex) const;
    bool HasWaterOrAcidGeometry(uint32_t frameIndex) const;
    bool HasPortalGeometry(uint32_t frameIndex) const;
    bool HasWorld1Geometry(uint32_t frameIndex) const;
    void SetPerformanceTier(uint32_t tier) noexcept { performanceTier = tier; }
    bool IsSecondaryFarChunkSplitActive(uint32_t frameIndex) const;
    bool SupportsOpacityMicromap() const noexcept { return supportsOpacityMicromap; }
    static bool ShouldDropForceNoOpaqueForOmm(uint32_t filterFlags, bool hasAttachedOmm) noexcept;
    bool HasRefractInstances() const { return hasRefractInstances; }
    bool HasLiquidInstances() const { return hasLiquidInstances; }
    bool HasVisibleLiquidInFrustum(const float viewProj[16]) const;
    bool HasVisibleRefractInFrustum(const float viewProj[16]) const;
    bool HasSubsurfaceInstances(uint32_t frameIndex) const;

    struct DirtyDynamicAabb
    {
        float min[4];
        float max[4];
    };
    static constexpr uint32_t kMaxDirtyDynamicAabbs = 16;
    uint32_t GetDirtyDynamicAabbs(DirtyDynamicAabb *outAabbs, uint32_t maxCount) const;

    // The slot's particle proxy records (ShParticleProxy stride, ParticleProxies.h) as the last
    // BuildTopLevel uploaded them, or null while the slot has none. The reflect/refract pass binds
    // it at its set 5; the caller does not own the handle and every non-null one stays valid until
    // the next BuildTopLevel of the same slot.
    nvrhi::IBuffer *GetParticleProxyBuffer(uint32_t frameIndex) const;

    void SetPendingGpuParticleAabbs(nvrhi::IBuffer *pAabbBuffer, uint32_t aabbCount);
    bool AppendAndRebuildGpuParticleAccelStruct(nvrhi::ICommandList *pCommandList,
                                                uint32_t frameIndex,
                                                nvrhi::IBuffer *pAabbBuffer,
                                                uint32_t aabbCount);
    bool IsGpuParticleProxyActive(uint32_t frameIndex) const;
    uint32_t GetIncludedGpuParticleAabbCount(uint32_t frameIndex) const;

    void SetSortedShapeReuse(bool enable);
    void SetShapeRefit(bool enable);
    void SetStaticMovableRefit(bool enable);
    void SetDynamicHeadroom(uint32_t percent);
    void ResetInstancedMeshes();
    const ASManager *GetASManager() const { return asManager; }

    void GetDynamicFrameCounters(uint32_t *builds, uint32_t *recreations, float *createMs) const;
    void GetStaticFrameCounters(uint32_t *worldRebuilds,
                                uint32_t *movableRebuilds,
                                uint32_t *movableRefits,
                                uint32_t *instancedMeshesCount,
                                uint32_t *instancedInstancesCount,
                                uint32_t *tlasRecreations) const;

    struct DynamicFilterCounters
    {
        uint32_t filter = 0;
        uint32_t builds = 0;
        uint32_t recreates = 0;
        uint32_t positionalFails = 0;
        uint32_t sortedPassPositionalFails = 0;
        uint32_t sortedFails = 0;
        uint32_t sortedCountFails = 0;
        uint32_t sortedShapeFails = 0;
        uint32_t geometryCount = 0;
        uint32_t envelopeCount = 0;
        uint32_t envelopePrimitives = 0;
        uint32_t listPrimitives = 0;
        int64_t  failDeltaSum = 0;
        int32_t  failDeltaMin = 0;
        int32_t  failDeltaMax = 0;
    };

    const DynamicFilterCounters *GetDynamicFilterCounters(uint32_t *count) const;
    void ResetDynamicFrameCounters();

private:
    DynamicFilterCounters &FilterCountersFor(uint32_t filter);

    struct StaticBlas
    {
        // The engine filter this structure mirrors (VertexCollectorFilterTypeFlags): the mapping
        // between the engine's component grid and this module's structures, which the debug name
        // also carries as its index.
        uint32_t filter = 0;
        std::string debugName;
        nvrhi::rt::AccelStructHandle handle;

        // Double-buffered movable static BLAS per in-flight slot so in-place PerformUpdate
        // never mutates a BLAS still referenced by the other slot's submitted command list.
        nvrhi::rt::AccelStructHandle movableHandles[MAX_FRAMES_IN_FLIGHT];
        std::vector<nvrhi::rt::GeometryDesc> movableGeometries[MAX_FRAMES_IN_FLIGHT];
        bool movableBuilt[MAX_FRAMES_IN_FLIGHT] = {};
        uint32_t movableBuiltRevision[MAX_FRAMES_IN_FLIGHT] = {};

        // The descriptors the structure was created and is built with. createAccelStruct copies
        // them but nulls the buffer pointers in its own copy (vulkan-raytracing.cpp:406-427), so
        // the build call needs this original vector, which therefore has to stay alive.
        std::vector<nvrhi::rt::GeometryDesc> geometries;

        // The topology identity of the last build. When a movable rebuild brings the same
        // identity, the structure is refit with PerformUpdate instead of recreated and rebuilt.
        std::vector<uint64_t> lastBuildId;
        std::vector<uint32_t> nonLiquidOrigGeomIndices;
        bool hasAttachedOmm = false;
    };

    struct LiquidWaveBlas
    {
        uint32_t filter = 0;
        std::string debugName;
        nvrhi::rt::AccelStructHandle handles[3];
        std::vector<nvrhi::rt::GeometryDesc> ringGeometries[3];
        std::vector<uint32_t> originalGeomIndices;
        std::vector<LiquidWaveGeomSlotMeta> slotMetas;
        bool ringBuilt[3] = {};
        uint32_t refitsSinceFullBuild[3] = {};
    };

    struct CachedInstancedBlas
    {
        nvrhi::rt::AccelStructHandle handle;
        float localMin[3] = {};
        float localMax[3] = {};
        bool boundsValid = false;
    };

    struct StaticChunkBlas
    {
        uint32_t filter = 0;
        uint32_t chunkId = 0;
        uint32_t globalGeomBase = 0;
        uint32_t geomCount = 0;
        uint32_t filterId = 0;
        std::vector<uint32_t> origGeomIndices;
        nvrhi::rt::AccelStructHandle handle;
        bool hasAttachedOmm = false;
        bool hasZoneAssignment = false;
        bool zoneAlwaysActive = false;
        std::vector<uint32_t> zoneIds;
    };

    struct ChunkZoneMeta
    {
        bool alwaysActive = false;
        std::vector<uint32_t> zoneIds;
    };

    struct ChunkOrderEntry
    {
        uint32_t origGeomIndex = 0;
        uint32_t chunkId = 0;
    };

    struct ChunkedFilterLayout
    {
        uint32_t filter = 0;
        uint32_t filterId = 0;
        uint32_t bucketOffset = 0;
        uint32_t nonLiquidCount = 0;
        bool isChunked = false;
        std::vector<ChunkOrderEntry> entries;
    };

    struct DynamicBlas
    {
        uint32_t filter = 0;
        std::string debugName;
        nvrhi::rt::AccelStructHandle handle;

        // The descriptors of the last recorded build (the build call needs the buffer pointers,
        // which the copy inside createAccelStruct nulls).
        std::vector<nvrhi::rt::GeometryDesc> geometries;

        // The create-time shape envelope of the current handle (see the class comment): the
        // per-geometry primitive count and vertex count maxima, stride, indexedness and transform
        // presence. The handle is reused while every build fits these maxima and is recreated,
        // adopting the current shape as the new envelope, when it does not.
        std::vector<uint32_t> shape;
        std::vector<uint32_t> sortedEnvelopeCounts;
        std::vector<uint32_t> shapeScratch;
        std::vector<uint32_t> sortedShapeScratch;
        std::vector<uint32_t> peakPrims;
        std::vector<uint32_t> peakVerts;
        std::vector<uint32_t> peakVertScratch;

        // The topology identity of the last build and the current frame's scratch copy: equal,
        // the frame refits this structure with PerformUpdate instead of a full build.
        std::vector<uint64_t> lastBuildId;
        std::vector<uint64_t> buildIdScratch;
        std::vector<uint8_t> keptMaskScratch;

        // Whether this filter's BLAS was built in the slot's current frame; only an active entry is
        // added to the TLAS. Empty filters keep the handle but stay inactive.
        bool active = false;
    };

    // The slot's copies of the used dynamic vertex/index prefix: the NVRHI buffers an NVRHI build
    // may read (isAccelStructBuildInput), the vertex-data set binds (they carry structStride for
    // that), and their byte capacities. 'vertexBytes'/'indexBytes' are the used prefixes of the
    // slot's last frame, i.e. what the next frame's previous-frame copies read.
    struct DynamicCopies
    {
        nvrhi::BufferHandle vertex;
        nvrhi::BufferHandle index;
        uint64_t vertexCapacity = 0;
        uint64_t indexCapacity = 0;
        uint64_t vertexBytes = 0;
        uint64_t indexBytes = 0;
    };

    // The per-slot vertex-data copies the engine cannot supply under `rhiframe` (see the class
    // comment): the geometry records and, per slot, the previous-frame match table. The
    // previous-frame dynamic vertices and indices are a single shared pair, mirroring the engine's
    // own shared previousDynamicPositions/Indices buffers: they are written and read by the same
    // frame's list, so no slot needs its own pair.
    struct VertexDataCopies
    {
        nvrhi::BufferHandle geometryInstances;
        uint64_t geometryInstancesCapacity = 0;

        nvrhi::BufferHandle matchPrev;
        uint64_t matchPrevCapacity = 0;

        uint32_t uploadedStaticGeneration = UINT32_MAX;
        uint64_t uploadedStaticContentRevision = UINT64_MAX;
        uint64_t uploadedStaticFilterMask = 0;
        uint64_t uploadedMatchPrevStaticRevision = UINT64_MAX;
        uint32_t uploadedChunkMatchPrevGeneration = UINT32_MAX;
        uint64_t matchPrevWrittenMask = 0;
        bool     matchPrevInitialized = false;
    };

    // The buffers of the shader's set 1 (Generated/ShaderCommonC.h:19-27) that the RHI
    // vertex-preprocessing pass binds: the two vertex buffers as UAVs, the two index buffers plus
    // the geometry-instance buffer as SRVs, and the dedicated smooth-normal accumulator buffer as
    // a UAV at binding 8. Bindings 5..7 of the engine's own layout are not statically referenced by
    // the compiled blob.
    static constexpr uint32_t VERTEX_PREPROCESS_BUFFER_COUNT = 6;

    // The per-slot set 1 of the vertex-preprocessing pass, over the buffers above. The pointers are
    // the keys: a copy buffer is replaced when it grows, and the set has to follow it. A replaced set
    // goes through the frame context's retire queue - a submission may still be reading its
    // descriptors.
    struct VertexPreprocessTarget
    {
        nvrhi::IBuffer *buffers[VERTEX_PREPROCESS_BUFFER_COUNT] = {};
        nvrhi::BindingSetHandle set;
    };

    // One instance's values for globalUniform.instanceGeomInfoOffset/Count: the filter's offset in
    // the global geometry array (VertexCollectorFilterTypeFlags_GetOffsetInGlobalArray) and the
    // number of geometries in its BLAS, exactly what WriteInstanceGeomInfo writes.
    struct InstanceGeomInfo
    {
        int32_t  offset = 0;
        int32_t  count = 0;
        uint32_t filterId = 0;
        uint32_t filter = 0;
        bool     movable = false;
        bool     isStatic = false;
        // PV_FIRST_PERSON / PV_FIRST_PERSON_VIEWER filter: ignored for dirty AABB invalidation.
        bool     firstPerson = false;
        bool     isPartitionedNonLiquid = false;
        bool     isPartitionedLiquid = false;
        bool     isChunkedStatic = false;
    };

    struct StaticCollectorMemory
    {
        VkDeviceAddress vertexBufferAddress = 0;
        VkDeviceAddress indexBufferAddress = 0;
        VkDeviceAddress transformsBufferAddress = 0;
        const VkTransformMatrixKHR *transforms = nullptr;
    };

    struct StaticBlasCounts
    {
        uint32_t geometryCount = 0;
        uint64_t vertexCount = 0;
        uint64_t primitiveCount = 0;
    };

    // Retires and clears the whole static set (a level change, or teardown before the handles are
    // dropped directly).
    void RetireStaticSet();
    void ResetStaticBuildStateForGeneration(uint32_t generation);
    bool AnyStaticMovableNeedsUpdate(uint32_t frameIndex, uint32_t movableRevision) const;
    void MarkStaticMovableRefitRevision(uint32_t frameIndex, uint32_t movableRevision);

    // The static structure that mirrors 'filter', or null.
    const StaticBlas *FindStaticBlas(uint32_t filter) const;
    StaticBlas *FindMutableStaticBlas(uint32_t filter);
    const LiquidWaveBlas *FindLiquidWaveBlas(uint32_t filter) const;
    bool CanRefitStaticMovableInPlace(uint32_t frameIndex,
                                      const VertexCollector &collector,
                                      const StaticCollectorMemory &mem) const;
    uint32_t RefitStaticMovableInPlace(nvrhi::ICommandList *pCommandList,
                                       uint32_t frameIndex,
                                       const VertexCollector &collector,
                                       const StaticCollectorMemory &mem);
    void GatherStaticBlasCandidates(const VertexCollector &collector,
                                    const StaticCollectorMemory &mem,
                                    bool rebuildMovable,
                                    std::vector<StaticBlas> &candidates,
                                    std::vector<LiquidWaveBlas> &liquidCandidates,
                                    StaticBlasCounts &counts) const;
    bool TryAppendLiquidWaveBlasGeometry(const VertexCollector &collector,
                                         uint32_t filter,
                                         uint32_t geomIndex,
                                         bool allowLiquidWave,
                                         const nvrhi::rt::GeometryDesc &gdesc,
                                         LiquidWaveBlas &liqBlas) const;
    void FinalizeStaticBlasCandidate(bool allowLiquidWave,
                                     StaticBlas &blas,
                                     LiquidWaveBlas &liqBlas,
                                     std::vector<StaticBlas> &candidates,
                                     std::vector<LiquidWaveBlas> &liquidCandidates) const;
    bool BuildStaticCandidates(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               uint32_t movableRevision,
                               bool rebuildMovable,
                               std::vector<StaticBlas> &candidates);
    bool GatherStaticChunkInputs(const VertexCollector &collector,
                                 const std::vector<StaticBlas> &candidates,
                                 std::vector<VisibilityChunkInputGeom> &outInputs,
                                 std::vector<std::array<float, 9>> &outOccluders,
                                 std::vector<std::vector<size_t>> &outSlices) const;
    bool BuildStaticChunkVisibility(nvrhi::ICommandList *pCommandList,
                                    const VertexCollector &collector,
                                    std::vector<StaticBlas> &candidates);
    static void AssignHostZoneChunkBuckets(const VisibilityZoneGraph &zoneGraph,
                                           const std::vector<VisibilityChunkInputGeom> &chunkInputs,
                                           std::vector<ChunkZoneMeta> &outZoneMetas,
                                           std::vector<uint32_t> &outGeomChunkIds);
    bool BuildHostZoneChunkVisibility(nvrhi::ICommandList *pCommandList,
                                      const std::vector<VisibilityChunkInputGeom> &chunkInputs,
                                      const std::vector<std::vector<size_t>> &inputSlices,
                                      std::vector<StaticBlas> &candidates);
    bool TryBuildChunkedBlasForFilter(nvrhi::ICommandList *pCommandList,
                                      const StaticBlas &srcBlas,
                                      const std::vector<uint32_t> &chunkIds,
                                      uint32_t chunkCount,
                                      const std::vector<ChunkZoneMeta> *pZoneMetas = nullptr);
    bool UploadChunkAabbBuffer(nvrhi::ICommandList *pCommandList);
    void RegisterChunkedStaticPreprocessSlots();
    void AppendStaticChunkInstances(uint32_t frameIndex,
                                    uint32_t rayCullMaskWorld,
                                    bool allowGeometryWithSkyFlag,
                                    bool disableRayTracedGeometry,
                                    std::vector<nvrhi::rt::InstanceDesc> &instances);
    void WriteChunkedStaticMatchPrev(nvrhi::ICommandList *pCommandList,
                                     nvrhi::IBuffer *dstBuffer) const;
    bool ShouldKeepInstancedDraw(uint32_t filterFlags,
                                 const QrTransform &transform,
                                 const CachedInstancedBlas &cached) const;
    bool EnsureVisibilityProbeBindingSets(uint32_t frameIndex,
                                          nvrhi::IBuffer *pUniformBuffer,
                                          nvrhi::IBuffer *pGeomInstances);
    bool IsVisibilityProbeReady() const;
    bool CanRecordVisibilityProbe(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  nvrhi::IBuffer *pUniformBuffer,
                                  nvrhi::IBindingSet *pRayStatsSet) const;
    bool BuildStaticLiquidWaveBlasList(nvrhi::ICommandList *pCommandList,
                                       bool rebuildMovable,
                                       std::vector<LiquidWaveBlas> &liquidCandidates);
    bool BuildInitialLiquidWaveBlas(nvrhi::ICommandList *pCommandList, LiquidWaveBlas &candidate);
    nvrhi::rt::IAccelStruct *ResolveStaticBlasHandle(const StaticBlas *blas,
                                                     bool isMovable,
                                                     uint32_t frameIndex,
                                                     uint32_t &outGeomCount) const;
    void RecordStaticInstanceSlot(uint32_t instanceIndex,
                                  const InstanceGeomInfo &geomMeta);
    void AppendPartitionedStaticInstances(const VkAccelerationStructureInstanceKHR &record,
                                          uint32_t filter,
                                          uint32_t frameIndex,
                                          const StaticBlas *blas,
                                          std::vector<nvrhi::rt::InstanceDesc> &instances);
    bool TryCopyPartitionedInstance(nvrhi::ICommandList *pCommandList,
                                    VertexDataCopies &copies,
                                    const ShGeometryInstance *stagingRecords,
                                    const InstanceGeomInfo &info,
                                    uint64_t copyBytes);
    void CollectDynamicCollectorWakeMovers(uint32_t frameIndex,
                                           const ShGeometryInstance *stagingRecords,
                                           std::vector<DynamicLiquidWakeMover> &outMovers) const;
    void CollectStaticMovableWakeMovers(const ShGeometryInstance *stagingRecords,
                                        std::vector<DynamicLiquidWakeMover> &outMovers) const;
    void CollectInstancedWakeMovers(uint32_t frameIndex,
                                    const ShGeometryInstance *stagingRecords,
                                    std::vector<DynamicLiquidWakeMover> &outMovers) const;
    void WritePartitionedGeometryInstances(nvrhi::ICommandList *pCommandList,
                                           nvrhi::IBuffer *dstBuffer,
                                           const ShGeometryInstance *stagingRecords,
                                           const InstanceGeomInfo &info) const;
    void AppendLiquidPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                          const InstanceGeomInfo &info,
                                          uint32_t bucketOffset) const;
    void AppendChunkedPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                           const InstanceGeomInfo &info,
                                           uint32_t bucketOffset) const;
    void AppendNonLiquidPartitionedInstances(const ShGeometryInstance *stagingRecords,
                                             const InstanceGeomInfo &info,
                                             uint32_t bucketOffset) const;
    void SyncAndBuildInstancedBlas(nvrhi::ICommandList *pCommandList);
    bool BuildOrUpdateMovableCandidate(nvrhi::ICommandList *pCommandList,
                                       uint32_t frameIndex,
                                       uint32_t movableRevision,
                                       bool rebuildMovable,
                                       nvrhi::rt::AccelStructBuildFlags buildFlags,
                                       StaticBlas &candidate,
                                       StaticBlas *existing);
    bool BuildOrUpdateStaticWorldCandidate(nvrhi::ICommandList *pCommandList,
                                           nvrhi::rt::AccelStructBuildFlags buildFlags,
                                           StaticBlas &candidate,
                                           StaticBlas *existing);
    struct InstancedDrawAppendContext
    {
        uint32_t frameIndex = 0u;
        uint32_t rayCullMaskWorld = 0u;
        bool allowGeometryWithSkyFlag = false;
        const ShGeometryInstance *stagingRecords = nullptr;
        uint32_t stagingCapacity = 0u;
    };
    void AppendSingleInstancedTlasInstance(const InstancedDrawAppendContext &ctx,
                                           uint32_t filterFlags,
                                           uint32_t slotIndex,
                                           const QrTransform &transform,
                                           const CachedInstancedBlas &cached,
                                           std::vector<nvrhi::rt::InstanceDesc> &instances);
    void AppendInstancedTlasInstances(uint32_t frameIndex,
                                      uint32_t rayCullMaskWorld,
                                      bool allowGeometryWithSkyFlag,
                                      bool disableRayTracedGeometry,
                                      std::vector<nvrhi::rt::InstanceDesc> &instances);
    void TryAppendParticleProxyInstance(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        bool disableRayTracedGeometry,
                                        const ParticleProxy *pParticleProxies,
                                        uint32_t particleProxyCount,
                                        std::vector<nvrhi::rt::InstanceDesc> &instances);
    void BuildOrGrowTopLevelAccelStruct(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        const std::vector<nvrhi::rt::InstanceDesc> &instances,
                                        uint32_t reserveHeadroom = 0u);
    void EvaluateInstancedDirtyAabbs(uint32_t frameIndex,
                                     const ShGeometryInstance *stagingRecords,
                                     std::vector<DirtyDynamicAabb> &currentAabbs);
    bool CopyDynamicPrefixBuffers(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const VertexCollector &collector,
                                  DynamicCopies &copies);

    // Appends the static instances, in GetStaticBlasComponents() order.
    void AppendStaticInstances(uint32_t frameIndex,
                               uint32_t rayCullMaskWorld,
                               bool allowGeometryWithSkyFlag,
                               std::vector<nvrhi::rt::InstanceDesc> &instances);

    // Does this slot's dynamic work: marks the slot's entries inactive, copies the used
    // vertex/index prefixes, records one BLAS build per non-empty dynamic filter (creating or
    // replacing the handle under the shape policy) and appends the dynamic instances in filter-grid
    // order. Fills this frame's dynamic figures for the summary.
    void AppendDynamicSlot(nvrhi::ICommandList *pCommandList,
                           uint32_t frameIndex,
                           uint32_t rayCullMaskWorld,
                           bool allowGeometryWithSkyFlag,
                           std::vector<nvrhi::rt::InstanceDesc> &instances);

    struct DynamicFilterBuildContext
    {
        const VertexCollector &collector;
        const DynamicCopies &copies;
        VkDeviceAddress vertexBufferAddress = 0;
        VkDeviceAddress indexBufferAddress = 0;
        VkDeviceAddress transformsBufferAddress = 0;
        const VkTransformMatrixKHR *transforms = nullptr;
        uint32_t rayCullMaskWorld = 0;
        bool allowGeometryWithSkyFlag = false;
    };

    struct DynamicCopyStageInfo
    {
        const VertexCollector *collector = nullptr;
        VkDeviceAddress vertexBufferAddress = 0;
        VkDeviceAddress indexBufferAddress = 0;
        VkDeviceAddress transformsBufferAddress = 0;
        const VkTransformMatrixKHR *transforms = nullptr;
    };

    struct DynamicBucketPrep
    {
        uint32_t filter = 0u;
        DynamicBlas *blas = nullptr;
        const std::vector<VkAccelerationStructureGeometryKHR> *geoms = nullptr;
        const std::vector<VkAccelerationStructureBuildRangeInfoKHR> *ranges = nullptr;
        uint32_t listPrimitives = 0u;
        uint64_t vertexCount = 0u;
        uint64_t primitiveCount = 0u;
        bool hasReflRefr = false;
        bool hasGlass = false;
        bool hasWaterOrAcid = false;
        bool hasPortal = false;
        bool hasWorld1 = false;
    };

    struct DynamicParallelPrepContext
    {
        const DynamicFilterBuildContext *buildCtx = nullptr;
        const ShGeometryInstance *stagingRecords = nullptr;
        uint32_t stagingCapacity = 0u;
    };

    void ResetDynamicPrepareState(uint32_t frameIndex);
    bool PrepareDynamicCopyStage(nvrhi::ICommandList *pCommandList,
                                 const TopLevelDynamicInputs &inputs,
                                 DynamicCopyStageInfo &outInfo);
    uint32_t GatherDynamicBucketPreps(uint32_t frameIndex,
                                      const DynamicFilterBuildContext &ctx,
                                      std::array<DynamicBucketPrep, kMaxPreparedDynamicBuckets> &outPreps);
    void PrepareDynamicBucketCpu(DynamicBucketPrep &prep, const DynamicParallelPrepContext &prepCtx);
    void ExecuteDynamicBucketsParallel(RhiCommandRecorder *pRecorder,
                                       DynamicBucketPrep *preps,
                                       uint32_t prepCount,
                                       const DynamicParallelPrepContext &prepCtx);
    nvrhi::rt::AccelStructBuildFlags SelectDynamicBuildFlagsAndCommitId(bool createdThisFrame,
                                                                        DynamicBlas &blas) const;
    void AddDynamicBuiltCounters(const DynamicBlas &blas,
                                 uint64_t vertexCount,
                                 uint64_t primitiveCount);
    bool FinalizePreparedDynamicBucket(const DynamicBucketPrep &prep,
                                       uint32_t frameIndex,
                                       PreparedDynamicBatch &outBatch);

    void PrepareDynamicSlotBlas(nvrhi::ICommandList *pCommandList, const TopLevelDynamicInputs &inputs);
    DynamicBlas *FindOrCreateDynamicBlas(uint32_t frameIndex, uint32_t filter);
    uint32_t PopulateDynamicBlasGeometry(DynamicBlas &blas,
                                         const std::vector<VkAccelerationStructureGeometryKHR> &geoms,
                                         const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges,
                                         const DynamicFilterBuildContext &ctx);
    bool EnsureDynamicBlasReady(DynamicBlas &blas,
                                const std::vector<uint32_t> &shape,
                                uint32_t listPrimitives,
                                bool &createdThisFrame);
    void RecordDynamicBlasBuiltStats(DynamicBlas &blas,
                                     const std::vector<VkAccelerationStructureGeometryKHR> &geoms,
                                     const std::vector<VkAccelerationStructureBuildRangeInfoKHR> &ranges);
    void BuildOrUpdateDynamicFilterBlas(nvrhi::ICommandList *pCommandList,
                                        uint32_t frameIndex,
                                        uint32_t filter,
                                        const DynamicFilterBuildContext &ctx);
    void RecordDynamicShapeFailure(DynamicBlas &blas, const std::vector<uint32_t> &shape);
    bool RecreateDynamicBlasHandle(DynamicBlas &blas, const std::vector<uint32_t> &shape);
    void AppendPreparedDynamicInstances(uint32_t frameIndex,
                                        uint32_t rayCullMaskWorld,
                                        bool allowGeometryWithSkyFlag,
                                        std::vector<nvrhi::rt::InstanceDesc> &instances);
    void AppendBuiltParticleProxyInstance(uint32_t frameIndex, std::vector<nvrhi::rt::InstanceDesc> &instances);
    void AppendBuiltVolumetricSmokeInstance(uint32_t frameIndex, std::vector<nvrhi::rt::InstanceDesc> &instances);
    void FinalizeTopLevelBuild(nvrhi::ICommandList *pCommandList,
                               uint32_t frameIndex,
                               uint32_t rayCullMaskWorld,
                               bool allowGeometryWithSkyFlag,
                               bool disableRayTracedGeometry,
                               std::vector<nvrhi::rt::InstanceDesc> &instances,
                               bool summaryDue);

    // Uploads the frame's particle proxies: the records to the slot's proxy buffer (set 5's SRV),
    // the world-space AABBs to the slot's AABB buffer and the AABB BLAS rebuild from it. Creates
    // the buffers and the BLAS on first use; the BLAS is created once with room for
    // MAX_PARTICLE_PROXY_COUNT boxes and rebuilt per frame with the frame's count. Returns false
    // without touching the TLAS when the records or the buffers cannot be produced.
    bool BuildParticleProxies(nvrhi::ICommandList *pCommandList,
                              uint32_t frameIndex,
                              const ParticleProxy *pProxies,
                              uint32_t proxyCount);

    bool BuildVolumetricSmokeProxies(nvrhi::ICommandList *pCommandList,
                                    uint32_t frameIndex,
                                    const VolumetricSmokePuff *pPuffs,
                                    uint32_t puffCount);

    void TryAppendVolumetricSmokeInstance(nvrhi::ICommandList *pCommandList,
                                          uint32_t frameIndex,
                                          bool disableRayTracedGeometry,
                                          std::vector<nvrhi::rt::InstanceDesc> &instances);

    // Makes 'buffer' at least 'needed' bytes large: creates a new buffer sized to the doubled
    // capacity (capped at 'maxCapacity', the collector's staging size) and retires the replaced one.
    // The buffer carries 'structStride' and the build-input flag, so it serves the BLAS build and the
    // vertex-data set (bindings 1 and 3) at once, and the vertex/index flags so the RHI shadow-map
    // pass can draw the dynamic geometry from the same copies (the flags add the matching Vulkan
    // usage bits to an RHI-created buffer, vulkan-buffer.cpp:51-55, which the vertex/index bindings
    // require). Returns false if the new buffer could not be created.
    bool EnsureDynamicCopyBuffer(nvrhi::BufferHandle &buffer,
                                 uint64_t &capacity,
                                 uint64_t needed,
                                 uint64_t maxCapacity,
                                 uint32_t structStride,
                                 bool isVertexBuffer,
                                 bool isIndexBuffer,
                                 uint32_t frameIndex,
                                 const char *kind);

    // Same growth policy for a buffer only the RT shaders read (the vertex-data copies of the
    // geometry records, the match table and the previous-frame dynamic data): no build-input flag,
    // 'structStride' only, and the same doubled-capacity growth capped at 'maxCapacity'. Returns
    // false if the new buffer could not be created.
    bool EnsureVertexDataCopyBuffer(nvrhi::BufferHandle &buffer,
                                    uint64_t &capacity,
                                    uint64_t needed,
                                    uint64_t maxCapacity,
                                    uint32_t structStride,
                                    uint32_t frameIndex,
                                    const char *kind);

    // Records this frame's vertex-data copies on the open list, after the instance synthesis of
    // BuildTopLevel: one copy of the geometry-instance ranges the frame's instances can read (from
    // the slot's geometry staging buffer) and, when the frame has a dynamic instance, the
    // previous-frame dynamic vertices and indices (from the other slot's dynamic copy, the only
    // source that still holds the previous frame's bytes under `rhiframe`). Does nothing when the
    // frame produced no instance.
    void RecordVertexDataCopies(nvrhi::ICommandList *pCommandList, uint32_t frameIndex);
    void RecordStaticTexCoordUpdates(nvrhi::ICommandList *pCommandList);
    void RecordGeometryInstanceCopies(nvrhi::ICommandList *pCommandList,
                                      uint32_t frameIndex,
                                      GeomInfoManager &geomInfoMgr,
                                      VertexDataCopies &copies,
                                      uint64_t geometryInstancesNeeded);
    void SyncStaticGeomInstanceCache(uint32_t frameIndex,
                                     const GeomInfoManager &geomInfoMgr,
                                     VertexDataCopies &copies);
    void CopySlotGeometryInstance(nvrhi::ICommandList *pCommandList,
                                  uint32_t frameIndex,
                                  const ShGeometryInstance *stagingRecords,
                                  VertexDataCopies &copies,
                                  const InstanceGeomInfo &info);
    void RecordMatchPrevUpdates(nvrhi::ICommandList *pCommandList,
                                uint32_t frameIndex,
                                const GeomInfoManager &geomInfoMgr,
                                VertexDataCopies &copies);
    void InitializeMatchPrevBuffer(nvrhi::ICommandList *pCommandList,
                                   const int32_t *matchPrev,
                                   VkDeviceSize matchPrevSize,
                                   uint64_t staticMatchRev,
                                   VertexDataCopies &copies);
    void UpdateIncrementalMatchPrevSlices(nvrhi::ICommandList *pCommandList,
                                          const GeomInfoManager &geomInfoMgr,
                                          const int32_t *matchPrev,
                                          uint64_t staticMatchRev,
                                          VertexDataCopies &copies);
    bool EnsureVertexPreprocessUniformSet(nvrhi::IBuffer *pUniformBuffer);
    bool EnsureVertexPreprocessTargetSet(uint32_t frameIndex,
                                         nvrhi::IBuffer *const buffers[VERTEX_PREPROCESS_BUFFER_COUNT]);
    void DispatchVertexPreprocessPass(nvrhi::ICommandList *pCommandList,
                                      nvrhi::IBindingSet *pTargetSet,
                                      const ShVertPreprocessing &push,
                                      bool includeStatic,
                                      bool splitDynamicAndStatic);
    bool EnsureVertexNormalAccumBuffer(uint32_t requiredVerts);
    bool EnsureTexCoordStagingBuffer(uint64_t neededBytes);

    // The one-shot warning for a non-empty filter that has no RHI BLAS ('filter' is its grid filter).
    void WarnUnresolvedFilter(uint32_t filter);

    // Decides whether the one-time summary prints on this frame (see the class comment). Sets the
    // 'summaryPrinted' flag when it does.
    bool IsSummaryDue();

    // Prints the summary from the current static/dynamic figures and the frame's TLAS instance count.
    void PrintSummary();

    nvrhi::IDevice *device = nullptr;
    PrintFunction print;

    // Not owned: the host's frame model and the engine's AS registry, both outlive this object.
    RhiFrameContext *frameContext = nullptr;
    ASManager *asManager = nullptr;

    // Unified wraps of the engine's static collector device-local vertex and index buffers
    // (StructuredBuffer SRVs + UAV + AS build input + shadow-map Vertex/Index bindings).
    nvrhi::BufferHandle staticVertexDataBuffer;
    nvrhi::BufferHandle staticIndexDataBuffer;
    nvrhi::BufferHandle stagingVertexBuffer[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle stagingIndexBuffer[MAX_FRAMES_IN_FLIGHT];

    // The per-slot dynamic copy buffers (the dynamic BLAS build inputs and vertex-data bindings 1
    // and 3).
    DynamicCopies dynamicCopies[MAX_FRAMES_IN_FLIGHT];

    nvrhi::BufferHandle geometryStagingBuffer[MAX_FRAMES_IN_FLIGHT];
    VertexDataCopies vertexDataCopies[MAX_FRAMES_IN_FLIGHT];
    nvrhi::BufferHandle previousVertexBuffer;
    uint64_t previousVertexCapacity = 0;
    nvrhi::BufferHandle previousIndexBuffer;
    uint64_t previousIndexCapacity = 0;
    nvrhi::BufferHandle vertexNormalAccumBuffer;
    uint64_t vertexNormalAccumCapacity = 0;
    nvrhi::BufferHandle texCoordStagingBuffer;
    uint64_t texCoordStagingCapacity = 0;
    std::vector<float> texCoordUploadScratch;
    std::vector<VkBufferCopy> texCoordCopyRegions;

    // The engine's vertex-preprocessing pass, RHI side (CreateVertexPreprocessing): the blob and its
    // dynamic-only specialization, the three binding layouts (set 0 the global uniform, set 1 the
    // vertex-data buffers, a descriptor-less push-constant layout) and the pipeline. All null until
    // that call succeeds.
    nvrhi::ShaderHandle vertexPreprocessShader;
    nvrhi::ShaderHandle vertexPreprocessSpecializedShader;
    nvrhi::ShaderHandle vertexPreprocessAllSpecializedShader;
    nvrhi::BindingLayoutHandle vertexPreprocessUniformLayout;
    nvrhi::BindingLayoutHandle vertexPreprocessVertexDataLayout;
    nvrhi::BindingLayoutHandle vertexPreprocessPushLayout;
    nvrhi::ComputePipelineHandle vertexPreprocessPipeline;
    nvrhi::ComputePipelineHandle vertexPreprocessAllPipeline;

    // Set 0 of the pass: the host's global-uniform wrap. The wrap is created once by the frame
    // skeleton and never replaced, so one set serves every slot and the pointer is only the key.
    nvrhi::IBuffer *vertexPreprocessUniformBuffer = nullptr;
    nvrhi::BindingSetHandle vertexPreprocessUniformSet;

    // Set 1 of the pass, one per slot (see VertexPreprocessTarget).
    VertexPreprocessTarget vertexPreprocessTargets[MAX_FRAMES_IN_FLIGHT];

    // The push constant of the slot's last BuildTopLevel: the instance count and the dynamic-instance
    // mask the shader reads (word index / 32, bit index % 32 - the packing the compiled blob uses).
    // Reset at the top of every BuildTopLevel, so a frame that records no instance list leaves a zero
    // count and RecordVertexPreprocessing does nothing.
    ShVertPreprocessing vertexPreprocessPush[MAX_FRAMES_IN_FLIGHT] = {};

    // Set after a failed CreateVertexPreprocessing and after a failed binding-set creation inside
    // RecordVertexPreprocessing (a device-level failure): the module keeps its warning once and the
    // pass records nothing.
    bool vertexPreprocessCreationFailed = false;

    // The one-shot warning for a uniform wrap the pass cannot bind.
    bool warnedBadVertexPreprocessUniform = false;

    // The per-instance geometry information of the slot's last BuildTopLevel, in instance order
    // (see GetInstanceGeometryInfo). Entries beyond tlasInstanceCount are stale.
    InstanceGeomInfo instanceGeomInfo[MAX_TOP_LEVEL_INSTANCE_COUNT];

    // Set after a failure that makes the vertex-data set unavailable (a failed wrap or copy buffer):
    // the module stops its vertex-data work instead of logging the same failure every frame.
    bool vertexDataCreationFailed = false;

    struct ParticleAabb
    {
        float min[3];
        float max[3];
    };

    // Per-frame scratch vectors reused across BuildParticleProxies / BuildVolumetricSmokeProxies.
    std::vector<ParticleAabb> particleAabbScratch;
    std::vector<ParticleAabb> smokeAabbScratch;
    const VolumetricSmokePuff *pendingSmokePuffs = nullptr;
    uint32_t pendingSmokePuffCount = 0;

    // The static structures, one per non-empty static component of the current generation.
    std::vector<StaticBlas> staticBlas;
    std::vector<LiquidWaveBlas> liquidWaveBlas;
    uint32_t activeLiquidWaveRing = 0;
    uint32_t prevLiquidWaveRing = 0;
    bool hasPrevLiquidWaveRing = false;
    bool staticBuilt = false;
    std::atomic<bool> staticCreationFailed{ false };
    uint32_t staticGeneration = 0;

    rgl::unordered_map<uint64_t, CachedInstancedBlas> instancedBlas;
    uint32_t instancedGeneration = 0;

    // The ASManager::GetStaticMovableRevision() value the movable components were last rebuilt for.
    uint32_t staticMovableRevision = 0;

    // The dynamic structures, up to one per dynamic filter per slot (a filter that is empty in a
    // frame keeps its handle but is not active).
    std::vector<DynamicBlas> dynamicBlas[MAX_FRAMES_IN_FLIGHT];
    // Set after a permanent failure inside the dynamic path (a buffer or BLAS that could not be
    // created): the module stops the per-frame work and logs nothing further.
    bool dynamicCreationFailed = false;

    // The per-slot top-level structures and the instance counts they were created for. A TLAS is
    // created with exactly the count of its first build and grown to the maximum when a later frame
    // needs more, so it is sized to what it is used for instead of to the engine cap.
    nvrhi::rt::AccelStructHandle topLevel[MAX_FRAMES_IN_FLIGHT];
    uint32_t topLevelCapacity[MAX_FRAMES_IN_FLIGHT] = {};

    // The per-slot traced particle stand-ins: the proxy records the reflect/refract pass reads
    // (set 5), the AABB build input and the one bottom-level structure the TLAS's masked particle
    // instance references. The buffers grow through the same doubled-capacity policy, the BLAS is
    // created once with room for MAX_PARTICLE_PROXY_COUNT boxes and only rebuilt afterwards. The
    // AABB records are derived from the proxies every frame, so the buffers stay in the frames'
    // rotate-and-retire discipline with everything else here.
    nvrhi::BufferHandle particleProxyBuffer[MAX_FRAMES_IN_FLIGHT];
    uint64_t particleProxyCapacity[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::BufferHandle particleAabbBuffer[MAX_FRAMES_IN_FLIGHT];
    uint64_t particleAabbCapacity[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::rt::AccelStructHandle particleBlas[MAX_FRAMES_IN_FLIGHT];

    // Whether the slot's last BuildTopLevel put the particle instance into the TLAS. Only then does
    // the proxy buffer describe this frame's sprites, which is what the caller's uniform gate and
    // the reflect/refract pass read.
    bool particleProxyActive[MAX_FRAMES_IN_FLIGHT] = {};

    bool EnsureGpuParticleBlas(uint32_t frameIndex, nvrhi::IBuffer *pAabbBuffer, uint32_t aabbCount);
    void TryAppendPendingGpuParticleInstance(nvrhi::ICommandList *pCommandList,
                                             uint32_t frameIndex,
                                             bool disableRayTracedGeometry,
                                             std::vector<nvrhi::rt::InstanceDesc> &instances);

    nvrhi::BufferHandle smokeAabbBuffer[MAX_FRAMES_IN_FLIGHT];
    uint64_t smokeAabbCapacity[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::rt::AccelStructHandle smokeBlas[MAX_FRAMES_IN_FLIGHT];
    bool smokeProxyActive[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::IBuffer *pendingGpuParticleAabbBuffer = nullptr;
    uint32_t pendingGpuParticleAabbCount = 0u;
    nvrhi::rt::AccelStructHandle gpuParticleBlas[MAX_FRAMES_IN_FLIGHT];
    uint32_t gpuParticleBlasCapacity[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t includedGpuParticleAabbCount[MAX_FRAMES_IN_FLIGHT] = {};
    bool gpuParticleProxyActive[MAX_FRAMES_IN_FLIGHT] = {};
    std::vector<nvrhi::rt::InstanceDesc> lastTlasInstances[MAX_FRAMES_IN_FLIGHT];
    bool preparedDynamicReady[MAX_FRAMES_IN_FLIGHT] = {};
    bool preparedParticleReady[MAX_FRAMES_IN_FLIGHT] = {};
    bool preparedSmokeReady[MAX_FRAMES_IN_FLIGHT] = {};

    // The one-time evidence line: printed after the static decision so that its figures are final,
    // with a grace period for a scene that never brings static geometry.
    bool summaryPrinted = false;
    uint32_t summaryFrameGrace = 300;

    // The static BLAS figures of the summary: what the built structures cover.
    uint32_t staticGeometryCount = 0;
    uint64_t staticVertexCount = 0;
    uint64_t staticPrimitiveCount = 0;

    // The current frame's dynamic figures, for the summary: the BLAS built and the non-empty
    // dynamic filters / geometries / triangles / vertices they cover, and the copied bytes.
    uint32_t dynamicBlasCount = 0;
    uint32_t dynamicActiveFilterCount = 0;
    uint32_t dynamicGeometryCount = 0;
    uint32_t dynamicFrameBuilds = 0;
    uint32_t dynamicFrameRecreations = 0;
    double   dynamicFrameCreateMs = 0.0;
    bool     sortedShapeReuse = false;
    bool     shapeRefit = false;
    bool     staticMovableRefit = true;
    uint32_t dynamicHeadroomPercent = 25;
    static constexpr uint32_t MAX_DYNAMIC_FILTER_COUNTERS = 20;
    DynamicFilterCounters dynamicFrameFilters[MAX_DYNAMIC_FILTER_COUNTERS];
    DynamicFilterCounters dynamicFrameFilterOverflow;
    uint32_t dynamicFrameFilterCount = 0;
    uint64_t dynamicVertexCount = 0;
    uint64_t dynamicPrimitiveCount = 0;
    uint64_t dynamicCopyBytes = 0;
    // The current frame's vertex-data copy volume, for the summary: the RHI copies of the geometry
    // records and of the previous-frame dynamic data (set 3).
    uint64_t vertexDataCopyBytes = 0;

    uint32_t frameStaticWorldRebuilds = 0;
    uint32_t frameStaticMovableRebuilds = 0;
    uint32_t frameStaticMovableRefits = 0;
    uint32_t frameInstancedMeshCount = 0;
    uint32_t frameInstancedInstanceCount = 0;
    uint32_t frameTlasRecreations = 0;

    // The instance count of the last BuildTopLevel: filterInstanceCount covers filter-grid
    // instances [0..filterInstanceCount) (uniform offsets & preprocessing), while tlasInstanceCount
    // includes appended DIRECT_GEOM instanced draws.
    struct SceneFeatureFlags
    {
        bool hasReflRefr = false;
        bool hasGlass = false;
        bool hasWaterOrAcid = false;
        bool hasPortal = false;
        bool hasWorld1 = false;
    };

    void RefreshStaticSceneFeatures(uint32_t frameIndex, bool refreshNonMovable, bool refreshMovable);
    void UpdateCombinedSceneFeatures(uint32_t frameIndex);

    uint32_t filterInstanceCount = 0;
    uint32_t preprocessSlotCount = 0;
    uint32_t tlasInstanceCount = 0;
    uint32_t frameCulledInstancedDrawCount = 0;
    std::atomic<uint32_t> frameCulledDynamicGeomCount{ 0u };
    mutable std::mutex visibilitySnapshotMutex;
    bool hasGlassInstances = false;
    bool supportsOpacityMicromap = false;
    std::vector<nvrhi::rt::OpacityMicromapHandle> staticOmms;
    uint32_t performanceTier = 0u;
    bool secondaryFarChunkSplitActive[MAX_FRAMES_IN_FLIGHT] = {};
    SceneFeatureFlags staticNonMovableFeatures;
    SceneFeatureFlags staticMovableFeatures;
    SceneFeatureFlags dynamicFeatures[MAX_FRAMES_IN_FLIGHT];
    SceneFeatureFlags instancedFeatures[MAX_FRAMES_IN_FLIGHT];
    SceneFeatureFlags sceneFeatures[MAX_FRAMES_IN_FLIGHT];
    uint64_t cachedStaticFeaturesRevision = UINT64_MAX;
    uint32_t cachedStaticFeaturesGeneration = UINT32_MAX;
    bool hasRefractInstances = false;
    bool hasLiquidInstances = false;
    bool hasDynamicRefractInstances = false;
    bool hasDynamicLiquidInstances = false;
    bool hasStaticMovableLiquid = false;
    bool hasStaticMovableRefract = false;
    std::vector<WorldAabb> staticLiquidAabbs;
    std::vector<WorldAabb> staticRefractAabbs;

    void CollectStaticRefractAabbs(const VertexCollector &collector,
                                   const StaticCollectorMemory &mem);

    void UpdateDirtyDynamicAabbs(uint32_t frameIndex, const ShGeometryInstance *stagingRecords);

    // The one-time warning for a non-empty filter without an RHI BLAS.
    bool warnedUnresolvedInstance = false;
    // The one-time warning for a TLAS build that would need more instances than the module's bound.
    bool warnedInstanceOverflow = false;

    std::vector<DirtyDynamicAabb> dirtyDynamicAabbs;
    std::vector<DirtyDynamicAabb> prevDynamicFrameAabbs;
    std::vector<std::array<float, 6>> prevDirtyDynamicAabbs;
    mutable std::vector<ShGeometryInstance> partitionedGeomInstScratch;
    mutable std::vector<int32_t> chunkMatchPrevScratch;

    VisibilityChunkGraph visibilityChunkGraph;
    std::vector<StaticChunkBlas> staticChunkBlas;
    std::array<ChunkedFilterLayout, MAX_TOP_LEVEL_INSTANCE_COUNT> chunkOrderByFilter;
    nvrhi::BufferHandle chunkAabbBuffer;
    uint32_t chunkAabbCount = 0u;
    uint32_t lastVisibilityStaticGeneration = UINT32_MAX;
    std::array<uint32_t, MAX_FRAMES_IN_FLIGHT> gpuFeedbackSlotStaticGeneration;
    uint32_t lastVisibilityFrameId = 0u;
    float lastCameraPos[3] = {};
    FrustumPlanes lastFrustum;
    bool hasLastVisibilityCamera = false;

    const VisibilityZoneGraph *pZoneGraph = nullptr;
    uint64_t builtZoneTopologyGeneration = 0u;
    VisibilityZoneFrameState frameZoneState;
    uint32_t frameCulledStaticChunkCount = 0u;

    nvrhi::ShaderHandle visibilityProbeShader;
    nvrhi::BindingLayoutHandle visibilityProbeTlasLayout;
    nvrhi::BindingLayoutHandle visibilityProbeUniformLayout;
    nvrhi::BindingLayoutHandle visibilityProbeGeomLayout;
    nvrhi::BindingLayoutHandle visibilityProbeChunkLayout;
    nvrhi::BindingLayoutHandle visibilityProbePushLayout;
    nvrhi::IBindingLayout *visibilityProbeRayStatsLayout = nullptr;
    nvrhi::ComputePipelineHandle visibilityProbePipeline;
    nvrhi::IBuffer *visibilityProbeUniformKey = nullptr;
    nvrhi::BindingSetHandle visibilityProbeUniformSet;
    nvrhi::IBuffer *visibilityProbeChunkKey = nullptr;
    nvrhi::BindingSetHandle visibilityProbeChunkSet;
    nvrhi::rt::IAccelStruct *visibilityProbeTlasKey[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::BindingSetHandle visibilityProbeTlasSet[MAX_FRAMES_IN_FLIGHT];
    nvrhi::IBuffer *visibilityProbeGeomKey[MAX_FRAMES_IN_FLIGHT] = {};
    nvrhi::BindingSetHandle visibilityProbeGeomSet[MAX_FRAMES_IN_FLIGHT];
    bool visibilityProbeCreationFailed = false;
    uint32_t visibilityProbeSeed = 1u;
};

}
