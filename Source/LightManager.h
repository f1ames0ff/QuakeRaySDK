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
#include <cmath>
#include <cstdint>
#include <mutex>
#include <vector>

#include "qray/qray.h"
#include "Common.h"
#include "Containers.h"
#include "AutoBuffer.h"
#include "DeferredLightUploads.h"
#include "FlatUidTable.h"
#include "LightDefs.h"
#include "LightGrid.h"
#include "VisibilityChunkGraph.h"

namespace qray
{

struct DirtyLightDecision;
struct ShDtalMember;
struct ShLightEncoded;

constexpr uint64_t kLightUidHole = ~0ull;
constexpr float kGlobalLightReachMeters = 200.0f;
constexpr float kLightChunkPadMeters = 0.5f;
constexpr double kLightMathPi = 3.1415926535897932384626433;

inline float SafePositiveLightFloat(float value) noexcept
{
    return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
}

inline float ComputePlanarAreaLightPower(const float color[3],
                                         float rawArea,
                                         float rawMeanEmiss,
                                         float radius) noexcept
{
    const float lum = std::max(0.0f, 0.2126f * std::fabs(color[0]) +
                                     0.7152f * std::fabs(color[1]) +
                                     0.0722f * std::fabs(color[2]));
    const float area = SafePositiveLightFloat(rawArea);
    const float effectiveArea =
        area > 0.0f ? area : std::max(static_cast<float>(kLightMathPi) * radius * radius, 1.0e-4f);
    const float meanEmiss = SafePositiveLightFloat(rawMeanEmiss);
    const float effectiveEmiss = meanEmiss > 0.0f ? meanEmiss : 1.0f;
    return lum * effectiveArea * effectiveEmiss;
}

inline float EstimatePlanarAreaLightReach(float power, float radius,
                                          float whitePoint = 20.0f,
                                          bool sdrMode = false) noexcept
{
    if (!(power > 0.0f))
    {
        return std::max(4.0f, radius * 2.0f);
    }
    const float safeWhite = std::clamp(
        (std::isfinite(whitePoint) && whitePoint > 0.0f) ? whitePoint : 20.0f,
        4.0f, 40.0f);
    if (sdrMode)
    {
        const float denom = static_cast<float>(kLightMathPi) * 0.0020f;
        return std::clamp(std::sqrt(power / denom) + radius, 11.0f, 64.0f);
    }
    const float whiteScale = std::sqrt(safeWhite / 20.0f);
    const float denom = static_cast<float>(kLightMathPi) * 0.0040f * whiteScale;
    return std::clamp(std::sqrt(power / denom) + radius, 8.0f, 64.0f);
}

inline float ResolveDtalGroupReachForEncoding(const QrDtalGroupUploadInfo &info,
                                              float whitePoint = 20.0f,
                                              bool sdrMode = false) noexcept
{
    if (std::isfinite(info.reach) && info.reach > 0.0f)
    {
        return info.reach;
    }
    const float radius = SafePositiveLightFloat(info.boundsRadius);
    const float metricPower =
        ComputePlanarAreaLightPower(info.color.data, info.area, info.meanEmiss, radius);
    const float power = metricPower > 0.0f
                            ? metricPower
                            : std::max(SafePositiveLightFloat(info.estimatedPower), 1.0e-6f);
    return EstimatePlanarAreaLightReach(power, radius, whitePoint, sdrMode) + radius;
}

namespace light_chunk_detail
{

inline VisibilityMask512 MakeAllOnesVisibilityMask() noexcept
{
    VisibilityMask512 mask;
    for (uint32_t i = 0u; i < kVisibilityChunkMaskQwords; ++i)
    {
        mask.words[i] = ~uint64_t(0u);
    }
    return mask;
}

inline bool ShouldBypassLightChunkMask(const VisibilityChunkSnapshot &snapshot,
                                       const float origin[3],
                                       float reach,
                                       bool isGlobalLight) noexcept
{
    if (isGlobalLight || !std::isfinite(reach) || reach >= kGlobalLightReachMeters)
    {
        return true;
    }
    if (!snapshot.cullingActive || snapshot.chunkCount == 0u || snapshot.chunks == nullptr || origin == nullptr)
    {
        return true;
    }
    return !std::isfinite(origin[0]) || !std::isfinite(origin[1]) || !std::isfinite(origin[2]);
}

inline float PointAabbDistSqAndHome(const float origin[3],
                                    const VisibilityChunkDesc &chunk,
                                    float pad,
                                    bool &outInExpanded) noexcept
{
    float distSq = 0.0f;
    outInExpanded = true;
    for (int k = 0; k < 3; ++k)
    {
        const float lo = chunk.aabbMin[k];
        const float hi = chunk.aabbMax[k];
        const float d = (origin[k] < lo) ? (lo - origin[k]) : ((origin[k] > hi) ? (origin[k] - hi) : 0.0f);
        distSq += d * d;
        if (origin[k] < lo - pad || origin[k] > hi + pad)
        {
            outInExpanded = false;
        }
    }
    return distSq;
}

} // namespace light_chunk_detail

inline VisibilityMask512 ComputeLightChunkReachMask(const VisibilityChunkSnapshot &snapshot,
                                                    const float origin[3],
                                                    float reach,
                                                    bool isGlobalLight)
{
    if (light_chunk_detail::ShouldBypassLightChunkMask(snapshot, origin, reach, isGlobalLight))
    {
        return light_chunk_detail::MakeAllOnesVisibilityMask();
    }

    const uint32_t count = std::min(snapshot.chunkCount, kMaxVisibilityChunks);
    const float radius = std::max(reach, 0.0f) + kLightChunkPadMeters;
    const float radiusSq = radius * radius;
    VisibilityMask512 sphereMask;
    VisibilityMask512 homeMask;
    for (uint32_t c = 0u; c < count; ++c)
    {
        bool inExpanded = false;
        const float distSq = light_chunk_detail::PointAabbDistSqAndHome(
            origin, snapshot.chunks[c], kLightChunkPadMeters, inExpanded);
        if (distSq <= radiusSq)
        {
            sphereMask.Set(c);
        }
        if (inExpanded)
        {
            homeMask.Set(c);
        }
    }

    if (!homeMask.Any() && !sphereMask.Any())
    {
        // Light lies outside all static chunks and does not reach any static chunk
        // (e.g., dynamic-only room or exterior); static chunk visibility cannot prove occlusion.
        return light_chunk_detail::MakeAllOnesVisibilityMask();
    }

    if (homeMask.Any() && snapshot.connectivity != nullptr)
    {
        VisibilityMask512 connMask;
        for (uint32_t h = 0u; h < count; ++h)
        {
            if (homeMask.Test(h))
            {
                connMask.OrWith(snapshot.connectivity[h]);
            }
        }
        sphereMask.AndWith(connMask);
        sphereMask.OrWith(homeMask);
    }
    return sphereMask;
}

class LightManager
{
public:
    static constexpr uint32_t LIGHT_ARRAY_ENTRY_COUNT = 4096;
    static constexpr uint32_t DTAL_MEMBER_CAPACITY = QR_DTAL_MAX_UPLOAD_MEMBERS;

    static constexpr uint32_t MAX_CLUSTERS = 8192;
    static constexpr uint32_t MAX_LIGHT_SHAFTS = 64;
    static constexpr uint32_t MAX_LIGHT_SHAFT_CANDIDATES = 512;

    struct LightShaft
    {
        float position[4];
        float direction[4];
        float color[4];
        float cone[4];
        float tangentU[4];
        float tangentV[4];
        float surface[4];
        float emission[4];
        float source[4];
    };

    uint32_t CollectLightShafts(LightShaft *out, uint32_t max);
    uint32_t CollectLightShafts(LightShaft *out, uint32_t max, const float cameraPos[3], float volumeFar);
    static constexpr float    kLightMinColorSum = 0.0001f;

    static constexpr uint32_t CLUSTER_SKY_VIS_WORD_COUNT = MAX_CLUSTERS / 32;

    LightManager(VkDevice device, std::shared_ptr<MemoryAllocator> &allocator, VkBuffer talCdfBuffer);
    ~LightManager();

    LightManager(const LightManager &other) = delete;
    LightManager(LightManager &&other) noexcept = delete;
    LightManager &operator=(const LightManager &other) = delete;
    LightManager &operator=(LightManager &&other) noexcept = delete;

    void PrepareForFrame(VkCommandBuffer cmd, uint32_t frameIndex);
    void Reset();

    uint32_t GetLightCount() const;
    uint32_t GetLightCountPrev() const;
    uint32_t DoesDirectionalLightExist() const;

    bool GetLastDirectionalLight(float outColor[3], float outDirection[3], float *outAngularRadius) const;

    uint32_t GetLightIndexIgnoreFPVShadows(uint32_t frameIndex, uint64_t *pLightUniqueId) const;

    void AddSphericalLight(uint32_t frameIndex, const QrSphericalLightUploadInfo &info);
    void AddPolygonalLight(uint32_t frameIndex, const QrPolygonalLightUploadInfo &info);
    void AddTexturedAreaLight(uint32_t frameIndex, const QrTexturedAreaLightUploadInfo &info, uint32_t textureIndex);
    void AddDirectionalLight(uint32_t frameIndex, const QrDirectionalLightUploadInfo &info);
    void AddSpotlight(uint32_t frameIndex, const QrSpotLightUploadInfo &info);

    void BeginDeferredUploads(uint32_t slot);
    void EndDeferredUploads();
    void FlushDeferredUploads();
    bool AddDtalGroups(uint32_t frameIndex, const QrDtalGroupUploadBatch &batch, const uint32_t *pTextureIndices);

    struct DirtyLightAabb
    {
        float min[4];
        float max[4];
    };

    void SetGridReachOverrides(const uint64_t *pUids, const float *pReaches, uint32_t count);
    void FinalizeLightGrid(uint32_t frameIndex,
                           bool enabled,
                           const float viewOrigin[3],
                           uint32_t frameId,
                           const VisibilityChunkSnapshot *pVisibilityChunks = nullptr,
                           float luminanceWhitePoint = 20.0f,
                           bool sdrLightingMode = false);
    uint32_t GetLastCulledGridLightCount() const;
    bool IsFinalizedGridEnabled() const { return finalizedGridEnabled; }
    uint64_t GetFinalizedGridRevision() const { return finalizedGridRevision; }
    uint32_t GetDirtyLightAabbs(DirtyLightAabb *outAabbs, uint32_t maxCount) const;
    void ClearDirtyLightAabbs();

    void GetLightGridStats(QrLightGridStats *pStats) const;
    void GetLightGridList(uint32_t cell, uint64_t *pUniqueIds, uint32_t maxCount, uint32_t *pCount) const;
    void GetLightGridTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                          uint32_t maxCount, uint32_t *pCount) const;

    void SetClusterSkyVisibility(const uint8_t *pBits, uint32_t numClusters);

    VkDeviceSize GetLightGridIdsDeviceBytes() const;

    struct Buffers
    {
        VkBuffer lights;
        VkBuffer prevToCur;
        VkBuffer clusterSkyVis;
        VkBuffer dtalMembers;
        VkBuffer gridOffsets;
        VkBuffer gridIds;
        VkBuffer gridHeader;
        VkBuffer gridSources;
        VkBuffer gridObbs;
        VkBuffer gridSourceChunkMasks;
        VkBuffer gridChunkAabbs;
        VkBuffer gridCounts;
        VkBuffer gridTail;
        // The grid ids carry the per-cell fast lists plus the tail pool (Q2_LIGHT_GRID_TAIL_POOL_*).
        VkDeviceSize gridIdsBytes;
    };

    struct Copy
    {
        VkBuffer staging;
        VkDeviceSize size;
        // Capacity of 'staging' when it is not the fixed binding size, else 0.
        VkDeviceSize bufferSize = 0;
        VkDeviceSize offset = 0;
    };

    struct FrameCopies
    {
        Copy lights;
        Copy prevToCur;
        Copy clusterSkyVis;
        Copy dtalMembers;
        Copy gridHeader;
        Copy gridSources;
        Copy gridObbs;
        Copy gridSourceChunkMasks;
        Copy gridChunkAabbs;
    };

    Buffers GetBuffers() const;
    uint64_t GetBufferByteSizeOverride(uint32_t binding, const Buffers &buffers) const;
    FrameCopies GetFrameCopies(uint32_t frame) const;
    void ConsumeFrameCopies(uint32_t frame);

private:
    struct RegistryEntry
    {
        uint32_t generation;
        uint32_t arrayIndex;
        uint64_t uniqueID;
    };

    static constexpr uint32_t LIGHT_REGISTRY_SIZE = 2 * LIGHT_ARRAY_ENTRY_COUNT;
    static constexpr uint32_t LIGHT_REGISTRY_MASK = LIGHT_REGISTRY_SIZE - 1;

    static uint32_t GetRegistrySlot(const RegistryEntry *entries, uint32_t generation, uint64_t uniqueID, bool &found);

    bool FindRegisteredLight(uint32_t frameIndex, uint64_t uniqueID, uint32_t &outArrayIndex) const;

    LightArrayIndex GetIndex(const ShLightEncoded &encodedLight) const;
    void IncrementCount(const ShLightEncoded &encodedLight);
    bool AddLight(uint32_t frameIndex, uint64_t uniqueId, const ShLightEncoded &encodedLight);
    bool AddLightUnlocked(uint32_t frameIndex, uint64_t uniqueId, const ShLightEncoded &encodedLight);
    void AddLightWithGrid(uint32_t frameIndex, uint64_t uniqueId, const ShLightEncoded &encodedLight,
                          const LightGridSource &gridSource, bool autoPlanarReach = false);
    void AddLightWithGridUnlocked(uint32_t frameIndex, uint64_t uniqueId, const ShLightEncoded &encodedLight,
                                  const LightGridSource &gridSource, bool autoPlanarReach = false);
    void AddLightShaft(const LightShaft &shaft);
    void AddLightShaftUnlocked(const LightShaft &shaft);
    void AddDtalGroupLightShaftsUnlocked(const QrDtalGroupUploadInfo &info, const QrDtalMemberUpload *pMembers,
                                         uint32_t textureIndex);
    void InvalidateDtalRangeCachesLocked(uint32_t diffBegin, uint32_t diffEnd);
    void UpdateDtalMembersCpuAndCurrentSlotLocked(uint32_t frameIndex, const QrDtalMemberUpload *pMembers,
                                                  uint32_t memberCount);
    float GetOrComputeDtalGroupNormalSpreadLocked(const QrDtalGroupUploadInfo &info);
    struct LightGridBuildContext;
    bool TryLookupCachedLightGridGeomLocked(const ShLightEncoded &encoded,
                                            const LightGridSource &source,
                                            const uint32_t dtalRange[2],
                                            LightGridObb &outObb,
                                            uint32_t &outDirBits) const;
    void ResolveCachedLightGridGeomLocked(const ShLightEncoded &encoded, const LightGridSource &source,
                                          const ShDtalMember *pDtalMembers, uint32_t dtalCount,
                                          LightGridObb &outObb, uint32_t &outDirBits);
    uint32_t PopulateFinalizedGridSourcesLocked(const LightGridBuildContext &ctx);
    void PublishFinalizedLightGridLocked(const LightGridBuildContext &ctx,
                                         uint32_t emittedCount,
                                         uint32_t frameId,
                                         uint32_t chunkCount);
    VisibilityMask512 ResolveCachedLightChunkMaskLocked(const VisibilityChunkSnapshot &snapshot,
                                                        const LightGridSource &source,
                                                        bool isGlobal);
    uint32_t UpdateChunkAabbStagingLocked(uint32_t frameIndex,
                                          bool chunkCullActive,
                                          const VisibilityChunkSnapshot *pVisibilityChunks);
    void FlushPrevToCurStagingLocked(uint32_t frameIndex) const;

    void CreateLightGridBuffers(const std::shared_ptr<MemoryAllocator> &allocator);
    void BeginLightGridFrame();
    void ResetLightGridState();
    void FillGridFrameCopies(uint32_t frame, FrameCopies &copies) const;
    void EnsureLightGridOracle() const;

    void FillMatchPrev(uint32_t curFrameIndex, LightArrayIndex lightIndexInCurFrame, UniqueLightID uniqueID, uint32_t ordinal);

private:
    VkDevice device;
    VkBuffer talCdf;

    mutable std::mutex registryMutex;

    std::shared_ptr<AutoBuffer> lightsBuffer;
    Buffer lightsBuffer_Prev;

    std::shared_ptr<AutoBuffer> clusterSkyVis;
    bool                        clusterSkyVisCopyPending[MAX_FRAMES_IN_FLIGHT] = {};

    std::shared_ptr<AutoBuffer> dtalMembersBuffer;
    std::vector<ShDtalMember>   dtalMembersCpu;
    std::vector<LightShaft>     lightShafts;
    uint32_t                    dtalMemberCount = 0;
    uint64_t                    dtalGeneration = 1;
    uint64_t                    dtalUploadedGeneration[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    dtalDirtyBegin[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    dtalDirtyEnd[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    dtalMembersCopyBegin[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    dtalMembersCopyEnd[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        dtalMembersCopyPending[MAX_FRAMES_IN_FLIGHT] = {};

    struct CachedDtalSpread
    {
        uint32_t memberBase = 0;
        uint32_t memberCount = 0;
        float    center[3] = {};
        float    normal[3] = {};
        float    normalSpread = 1.0f;
    };
    robin_hood::unordered_flat_map<uint64_t, CachedDtalSpread> cachedDtalSpread;

    struct CachedLightGridGeom
    {
        uint32_t     lightType = 0;
        uint32_t     memberBase = 0;
        uint32_t     memberCount = 0;
        float        origin[3] = {};
        float        reach = 0.0f;
        float        radius = 0.0f;
        float        coneCosOuter = 0.0f;
        float        data[8][4] = {};
        uint32_t     dirBits = 0;
        LightGridObb obb = {};
    };
    robin_hood::unordered_flat_map<uint64_t, CachedLightGridGeom> cachedLightGridGeom;

    struct CachedLightChunkMask
    {
        uint32_t          staticGeneration = 0u;
        float             origin[3] = {};
        float             reach = 0.0f;
        bool              isGlobal = false;
        VisibilityMask512 mask = {};
    };
    robin_hood::unordered_flat_map<uint64_t, CachedLightChunkMask> cachedLightChunkMasks;
    uint32_t lastCulledGridLightCount = 0u;

    Buffer                      lightGridOffsets;
    Buffer                      lightGridIds;
    std::shared_ptr<AutoBuffer> lightGridHeader;
    std::shared_ptr<AutoBuffer> lightGridSources;
    std::shared_ptr<AutoBuffer> lightGridObbs;
    std::shared_ptr<AutoBuffer> lightGridSourceChunkMasks;
    std::shared_ptr<AutoBuffer> lightGridChunkAabbs;
    Buffer                      lightGridCounts;
    Buffer                      lightGridTail;
    bool                        gridHeaderCopyPending[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        gridSourcesCopyPending[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        gridChunkAabbsCopyPending[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    publishedGridSources[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    publishedChunkCount[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    uploadedChunkAabbGeneration[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    uploadedChunkAabbCount[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        chunkAabbGenerationValid[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    pendingChunkAabbGeneration[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    pendingChunkAabbCount[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        pendingChunkAabbValid[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    deviceChunkAabbGeneration = 0u;
    uint32_t                    deviceChunkAabbCount = 0u;
    bool                        deviceChunkAabbGenerationValid = false;
    uint64_t                    pendingSlotGridHash[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        pendingSlotGridHashValid[MAX_FRAMES_IN_FLIGHT] = {};
    uint32_t                    pendingSlotGridSeed[MAX_FRAMES_IN_FLIGHT] = {};
    bool                        pendingSlotGridSeedValid[MAX_FRAMES_IN_FLIGHT] = {};
    uint64_t                    deviceGridHash = 0;
    bool                        deviceGridHashValid = false;
    uint32_t                    deviceGridSeed = 0;
    bool                        deviceGridSeedValid = false;
    std::vector<LightGridSource> nativeGridSources;
    std::vector<uint8_t>         nativeGridAutoPlanarReach;
    robin_hood::unordered_flat_map<uint64_t, float> gridReachOverrides;
    bool                        gridReachOverridesActive = false;
    std::vector<LightGridSource> finalizedGridSources;
    std::vector<LightGridSource> currentDirtyGridSources;
    std::vector<LightGridSource> prevFinalizedGridSources;
    static constexpr uint32_t kPrevGridSourceTableCapacity = 8192u;
    FlatUidTable<kPrevGridSourceTableCapacity> prevGridSourceTable;
    std::vector<uint8_t>        prevGridSourceMatched;
    bool                        prevFinalizedGridSourcesValid = false;
    bool                        lastGridEnabled = false;
    struct PeakLightState
    {
        float peakPower;
        float peakReach;
        float lifetimePeakPower = 0.0f;
    };
    robin_hood::unordered_flat_map<uint64_t, PeakLightState> peakGridSources;
    struct ActiveDirtyLightAabb
    {
        float    min[4];
        float    max[4];
        uint32_t ttlFrames;
        uint32_t screenStaleFrames;
        uint32_t probeStaleFrames;
        uint32_t postScreenStaleRestoreFrames = 0u;
        uint32_t lastFrameId = 0u;
        float    sameFrameDeltaPower = 0.0f;
    };
    static constexpr uint32_t   kDirtyLightTtlFrames = 8u;
    static constexpr uint32_t   kMaxActiveDirtyLightAabbs = 8u;
    std::vector<ActiveDirtyLightAabb> activeDirtyLightAabbs;
    void AddOrMergeDirtyLightAabb(const float bmin[3], const float bmax[3],
                                  uint32_t frameId, const DirtyLightDecision &dec,
                                  float deltaPower, bool isPowerDrop);
    void AgeDirtyLightAabbs(uint32_t frameId);
    void RecordDynamicLightDeltaAabb(const LightGridSource &cur, const LightGridSource &prev, uint32_t frameId);
    void UpdateDirtyLightAabbs(uint32_t frameId);
    float                       finalizedGridViewOrigin[3] = {};
    bool                        finalizedGridEnabled = false;
    uint64_t                    finalizedGridHash = 0;
    bool                        finalizedGridHashValid = false;
    uint64_t                    finalizedGridRevision = 1;
    mutable LightGrid           lightGridOracle;
    mutable QrLightGridStats    lightGridStats{};
    mutable bool                lightGridOracleDirty = false;

    struct ResolveCacheEntry
    {
        uint64_t uid = 0;
        uint32_t index = 0;
        uint32_t generation = 0;
    };

    static constexpr uint32_t kResolveCacheSize = 2048;

    uint32_t BeginResolveCache(std::vector<ResolveCacheEntry> &cache, uint32_t &generation);
    uint32_t ResolveLightUid(uint32_t frameIndex, uint64_t uid, ResolveCacheEntry *pCache, uint32_t generation);

    std::vector<ResolveCacheEntry> resolveCache;
    uint32_t resolveCacheGeneration = 0;

    DeferredLightUploadQueue deferredQueue;

    bool TryDeferUpload(uint32_t frameIndex, DeferredLightKind kind, const void *pPayload, size_t payloadSize,
                        uint32_t textureIndex);

    std::shared_ptr<AutoBuffer> prevToCurIndex;
    std::vector<uint32_t>       prevToCurCpu[MAX_FRAMES_IN_FLIGHT];
    mutable bool                prevToCurStagingDirty[MAX_FRAMES_IN_FLIGHT] = {};

    RegistryEntry registry[MAX_FRAMES_IN_FLIGHT][LIGHT_REGISTRY_SIZE] = {};
    uint32_t registryGeneration[MAX_FRAMES_IN_FLIGHT] = {};

    std::vector<uint64_t> registeredLightOrder[MAX_FRAMES_IN_FLIGHT];
    std::vector<uint32_t> registeredLightIndex[MAX_FRAMES_IN_FLIGHT];

    uint32_t regLightCount;
    uint32_t regLightCount_Prev;
    uint32_t dirLightCount;
    uint32_t dirLightCount_Prev;

    float lastDirLightColor[3];
    float lastDirLightDirection[3];
    float lastDirLightAngularRadius;
};

}
