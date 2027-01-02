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

// Pure (GPU-free) helpers that turn the sampled vertices of one moving geometry record into the
// dirty AABB entry consumed by the light-volume / radiance-cache / GI-upscaler shaders
// (Source/Shaders/LightVolumeGpu.hlsli, q2LightVolumeDirtyAabbs, two float4 per entry):
//
//   min.xyz  swept world-space bounds (current pose U previous pose) + padding
//   min.w    history mode, matching LightManager EncodeDirtyAabbMode:
//              0 = geometry-only. Read by q2LightVolumeIsPointDirty (CmLightVolumeIntegrate probe
//                  blend alpha 0.08 -> 0.16, CmLightVolumeTrace disables WRC reads for overlapping
//                  probes, CmGiUpscaleTemporal sets surfDirty on overlapping static surfaces) and
//                  q2LightVolumeGetDirtyMinFrame (rejects WRC entries older than this frame).
//              1 = + probe flush. q2LightVolumeIsProbeHistoryStale (w > 0.5): CmLightVolumeIntegrate
//                  uses baseAlpha = 0.65 with smart flash-drop to 1.0 on sharp radiance drops.
//              2 = + screen stale. q2LightVolumeIsScreenHistoryStale (w > 1.5): CmFinalGather and
//                  CmIndirectSpecularSsrRt bypass the tier-1 previous-frame screen radiance cache /
//                  SSR history, LightVolumeShade suppresses multi-bounce radiance, and
//                  RhiRtDirectPass schedules Cascade 0 -> Cascade 1 flushes across screen-stale
//                  frames, so mode 2 is reserved for major flashes and large single-frame jumps.
//   max.xyz  swept bounds + padding
//   max.w    bit pattern 0: geometry entry, never a light tag. q2LightVolumeIsLightDirty requires
//            asuint(max.w) != 0u, so dynamic-surface GI upscaling and muzzle-flash recovery
//            (CmGiUpscaleTemporal isDynamic branch) remain strictly light-driven, while
//            q2LightVolumeGetDirtyMinFrame interprets tag 0 as "dirty since globalUniform.frameId".
//
// Classification (ClassifyDynamicDirtyAabb):
//   * First-person / viewer geometry (PV_FIRST_PERSON, PV_FIRST_PERSON_VIEWER): ignored (never
//     emitted). PV_FIRST_PERSON is excluded from light-volume and world indirect ray masks
//     (getIndirectIlluminationCullMask(0u)) and rejected by fgTryTier1ScreenCache, so it cannot
//     change world probe/WRC/screen radiance; emitting even mode 0 on weapon bob/recoil would
//     falsely dirty nearby probes, WRC cells, and static floor surfaces and waste a shared slot.
//   * Brush movers (CF_STATIC_MOVABLE doors / lifts / platforms whose model != prevModel): large
//     occluders whose motion re-routes light between spaces. Geometry-only alpha 0.16 needs ~13
//     updates (~80 frames across the 6-cascade round-robin) for 90% convergence, so any real move
//     (maxDisplacement >= 0.01 m, covering both sliding and hinged doors) gets mode 1 (probe flush
//     without cascade-0 starvation). A single-frame jump >= 1 cascade-0 cell (1.0 m, e.g. snap or
//     hide/unhide) escalates to mode 2 for that frame.
//   * Skinned / alias / dynamic models (CF_DYNAMIC):
//     - Idle animation (breathing / swaying limbs, bulkTranslation < 0.02 m and aabbShift < 0.25 m):
//       ignored (not emitted) so idle monsters never lose history, evict WRC, or destabilize
//       adjacent floors. Bulk translation is |mean(cur - prev)|, cancelling symmetric limb motion.
//     - Slow walk (0.02..0.05 m/frame, e.g. high-FPS locomotion) or large in-place deformation
//       (aabbShift >= 0.25 m with small bulkTranslation): mode 0 (gentle geometry-only invalidation).
//     - Real locomotion / moving dynamic brush (0.05..1.0 m/frame, matching the 0.05 m world motion
//       threshold): mode 1 (probe flush across swept old U new bounds, without locking cascade 0).
//     - Large discontinuous jump (>= 1.0 m/frame, 1 full cascade-0 cell, e.g. teleport/respawn):
//       mode 2 (1-frame screen-stale + probe flush).
//     - Newly appeared record without previous pose (first frame / vertex-count change): fallback
//       only emits mode 0 if unmatched, never flushing probes or screen history on spawn.

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <vector>

namespace qray::rhi
{

constexpr float kDynamicDirtyModeGeometry = 0.0f;
constexpr float kDynamicDirtyModeProbeFlush = 1.0f;
constexpr float kDynamicDirtyModeScreenStale = 2.0f;

// Cascade-0 light-volume cell size in metres: Q2_LIGHT_VOLUME_BASE_BOUNDS (16) / Q2_LIGHT_VOLUME_DIM (16).
constexpr float kDynamicDirtyCascade0Cell = 1.0f;
// A brush mover counts as moving when some sampled vertex moved at least this far this frame.
constexpr float kDynamicDirtyMoverMinDisplacement = 0.01f;
// Dynamic models: thresholds in metres per frame.
constexpr float kDynamicDirtyDynamicMinTranslation = 0.02f;
constexpr float kDynamicDirtyInPlaceAabbShift = 0.25f;
constexpr float kDynamicDirtyProbeFlushTranslation = 0.05f;
constexpr float kDynamicDirtyScreenStaleTranslation = kDynamicDirtyCascade0Cell;
// Minimum largest bounding-box face area (e1 * e2, m^2) for a non-brush dynamic mesh to act
// as a world GI occluder (~0.35 m x 0.35 m). Smaller projectiles (nails, rockets, grenades,
// casings/gibs) cannot meaningfully shadow 1 m LightVolume probes and must not evict WRC or
// flush probes along their flight path.
constexpr float kDynamicDirtyMinOccluderFaceArea = 0.12f;
// Padding added to the swept bounds (metres).
constexpr float kDynamicDirtyAabbPad = 0.5f;
// Defensive half-extent used when a brush mover has no staging vertex data available (metres).
constexpr float kDynamicDirtyOriginFallbackExtent = 1.0f;
// Upper bound of vertices sampled per record.
constexpr uint32_t kDynamicDirtySampleBudget = 256u;

enum class DynamicDirtyKind : uint8_t
{
    Dynamic,
    BrushMover,
    FirstPerson,
};

struct DynamicDirtyMotion
{
    DynamicDirtyKind kind = DynamicDirtyKind::Dynamic;
    bool hasPrevPose = false;
    // |mean displacement| of the sampled vertices, metres (cancels symmetric idle limb swing).
    float bulkTranslation = 0.0f;
    // max |displacement| of the sampled vertices, metres (catches hinged/rotating doors).
    float maxDisplacement = 0.0f;
    // max change of any of the 6 AABB face coordinates between previous and current pose, metres.
    float aabbShift = 0.0f;
    // Largest bounding-box face area (e1 * e2) of the current pose, m^2 (defaults to 1.0 when constructed directly).
    float maxFaceArea = 1.0f;
};

struct DynamicDirtyDecision
{
    bool emit = false;
    float mode = kDynamicDirtyModeGeometry;
};

inline DynamicDirtyDecision ClassifyMovedDynamicDirtyAabb(const DynamicDirtyMotion &motion)
{
    if (motion.kind == DynamicDirtyKind::BrushMover)
    {
        if (motion.maxDisplacement >= kDynamicDirtyScreenStaleTranslation)
        {
            return { true, kDynamicDirtyModeScreenStale };
        }
        if (motion.maxDisplacement >= kDynamicDirtyMoverMinDisplacement)
        {
            return { true, kDynamicDirtyModeProbeFlush };
        }
        return {};
    }
    if (motion.bulkTranslation >= kDynamicDirtyScreenStaleTranslation)
    {
        return { true, kDynamicDirtyModeScreenStale };
    }
    if (motion.bulkTranslation >= kDynamicDirtyProbeFlushTranslation)
    {
        return { true, kDynamicDirtyModeProbeFlush };
    }
    if (motion.bulkTranslation >= kDynamicDirtyDynamicMinTranslation ||
        motion.aabbShift >= kDynamicDirtyInPlaceAabbShift)
    {
        return { true, kDynamicDirtyModeGeometry };
    }
    return {};
}

inline DynamicDirtyDecision ClassifyDynamicDirtyAabb(const DynamicDirtyMotion &motion, bool unmatchedFallback)
{
    if (motion.kind == DynamicDirtyKind::FirstPerson)
    {
        return {};
    }
    if (!std::isfinite(motion.bulkTranslation) || !std::isfinite(motion.maxDisplacement) ||
        !std::isfinite(motion.aabbShift) || !std::isfinite(motion.maxFaceArea))
    {
        return {};
    }
    if (motion.kind == DynamicDirtyKind::Dynamic &&
        motion.maxFaceArea < kDynamicDirtyMinOccluderFaceArea)
    {
        return {};
    }
    if (!motion.hasPrevPose)
    {
        return { unmatchedFallback, kDynamicDirtyModeGeometry };
    }
    return ClassifyMovedDynamicDirtyAabb(motion);
}

inline float ClassifyDynamicDirtyAabbMode(const DynamicDirtyMotion &motion)
{
    return ClassifyDynamicDirtyAabb(motion, false).mode;
}

// The sampling stride for a record of vertexCount vertices.
inline uint32_t DynamicDirtySampleStep(uint32_t vertexCount)
{
    return std::max(1u, (vertexCount + kDynamicDirtySampleBudget - 1u) / kDynamicDirtySampleBudget);
}

// Column-major 4x4 (ShGeometryInstance::model layout): translation in m[12..14].
inline void DynamicDirtyTransformPoint(const float m[16], const float p[3], float out[3])
{
    out[0] = m[0] * p[0] + m[4] * p[1] + m[8] * p[2] + m[12];
    out[1] = m[1] * p[0] + m[5] * p[1] + m[9] * p[2] + m[13];
    out[2] = m[2] * p[0] + m[6] * p[1] + m[10] * p[2] + m[14];
}

// Local-space bounds + sampled vertex centroid cached in system RAM during geometry upload, so
// UpdateDirtyDynamicAabbs never reads back from uncached write-combined GPU staging buffers.
struct DynamicDirtyLocalBounds
{
    float min[3] = { 1e30f, 1e30f, 1e30f };
    float max[3] = { -1e30f, -1e30f, -1e30f };
    float centroid[3] = { 0.0f, 0.0f, 0.0f };
    bool  valid = false;
};

template <typename VertexT>
inline DynamicDirtyLocalBounds ComputeDynamicDirtyLocalBounds(const VertexT *pVertices, uint32_t vertexCount)
{
    DynamicDirtyLocalBounds out;
    if (pVertices == nullptr || vertexCount == 0u)
    {
        return out;
    }

    double sum[3] = { 0.0, 0.0, 0.0 };
    uint32_t accepted = 0u;
    auto visit = [&](uint32_t idx) {
        const float *p = pVertices[idx].position;
        if (!std::isfinite(p[0]) || !std::isfinite(p[1]) || !std::isfinite(p[2]))
        {
            return;
        }
        for (int k = 0; k < 3; k++)
        {
            out.min[k] = std::min(out.min[k], p[k]);
            out.max[k] = std::max(out.max[k], p[k]);
            sum[k] += double(p[k]);
        }
        accepted++;
    };

    const uint32_t step = DynamicDirtySampleStep(vertexCount);
    uint32_t v = 0u;
    for (; v < vertexCount; v += step)
    {
        visit(v);
    }
    if (v - step != vertexCount - 1u)
    {
        visit(vertexCount - 1u);
    }

    if (accepted > 0u)
    {
        const double inv = 1.0 / double(accepted);
        out.centroid[0] = float(sum[0] * inv);
        out.centroid[1] = float(sum[1] * inv);
        out.centroid[2] = float(sum[2] * inv);
        out.valid = true;
    }
    return out;
}

// Accumulates the sampled vertices of one record.
class DynamicDirtyAccumulator
{
public:
    DynamicDirtyAccumulator()
    {
        for (int k = 0; k < 3; k++)
        {
            poseMin[k] = prevPoseMin[k] = sweptMin[k] = 1e30f;
            poseMax[k] = prevPoseMax[k] = sweptMax[k] = -1e30f;
        }
    }

    // A sample with its current world position and, when the record has a previous pose, the same
    // vertex's previous world position. Non-finite samples are ignored.
    void AddSample(const float cur[3], const float *prev)
    {
        if (!IsFinite3(cur) || (prev != nullptr && !IsFinite3(prev)))
        {
            return;
        }
        Expand(poseMin, poseMax, cur);
        Expand(sweptMin, sweptMax, cur);
        sampleCount++;
        if (prev == nullptr)
        {
            return;
        }
        Expand(prevPoseMin, prevPoseMax, prev);
        Expand(sweptMin, sweptMax, prev);
        float dispSq = 0.0f;
        for (int k = 0; k < 3; k++)
        {
            const double d = double(cur[k]) - double(prev[k]);
            displacementSum[k] += d;
            dispSq += float(d * d);
        }
        maxDisplacementSq = std::max(maxDisplacementSq, dispSq);
        prevSampleCount++;
    }

    // Fallback when staging vertices are unavailable for a brush mover: synthesize a conservative
    // box around the current and previous origins so swept bounds and displacement stay valid.
    void AddOriginFallback(const float curOrigin[3], const float prevOrigin[3])
    {
        const float r = kDynamicDirtyOriginFallbackExtent;
        const float curLo[3] = { curOrigin[0] - r, curOrigin[1] - r, curOrigin[2] - r };
        const float curHi[3] = { curOrigin[0] + r, curOrigin[1] + r, curOrigin[2] + r };
        const float prevLo[3] = { prevOrigin[0] - r, prevOrigin[1] - r, prevOrigin[2] - r };
        const float prevHi[3] = { prevOrigin[0] + r, prevOrigin[1] + r, prevOrigin[2] + r };
        AddSample(curLo, prevLo);
        AddSample(curHi, prevHi);
    }

    // Evaluates one record from cached local-space bounds + sampled vertex centroid (zero WC
    // staging-buffer reads). Transforming the 8 box corners bounds max vertex displacement for
    // sliding/rotating brush movers, and transforming cur/prev centroids reproduces exact bulk
    // translation by linearity.
    void AddLocalBounds(const float curModel[16], const DynamicDirtyLocalBounds &curBounds,
                        const float *prevModel, const DynamicDirtyLocalBounds *prevBounds)
    {
        if (!IsValidBounds(curBounds))
        {
            return;
        }
        float curMin[3] = { 1e30f, 1e30f, 1e30f };
        float curMax[3] = { -1e30f, -1e30f, -1e30f };
        float curCorners[8][3] = {};
        if (!TransformBoxCorners(curModel, curBounds, curCorners, curMin, curMax))
        {
            return;
        }

        const bool hasPrev = prevModel != nullptr && prevBounds != nullptr && IsValidBounds(*prevBounds);
        float prevMin[3] = { 1e30f, 1e30f, 1e30f };
        float prevMax[3] = { -1e30f, -1e30f, -1e30f };
        float prevCorners[8][3] = {};
        float curCent[3] = {};
        float prevCent[3] = {};
        if (hasPrev)
        {
            DynamicDirtyTransformPoint(curModel, curBounds.centroid, curCent);
            DynamicDirtyTransformPoint(prevModel, prevBounds->centroid, prevCent);
            if (!TransformBoxCorners(prevModel, *prevBounds, prevCorners, prevMin, prevMax) ||
                !IsFinite3(curCent) || !IsFinite3(prevCent))
            {
                return;
            }
        }

        Expand(poseMin, poseMax, curMin);
        Expand(poseMin, poseMax, curMax);
        Expand(sweptMin, sweptMax, curMin);
        Expand(sweptMin, sweptMax, curMax);
        sampleCount += 1u;

        if (hasPrev)
        {
            Expand(prevPoseMin, prevPoseMax, prevMin);
            Expand(prevPoseMin, prevPoseMax, prevMax);
            Expand(sweptMin, sweptMax, prevMin);
            Expand(sweptMin, sweptMax, prevMax);
            for (uint32_t c = 0u; c < 8u; c++)
            {
                const float dx = curCorners[c][0] - prevCorners[c][0];
                const float dy = curCorners[c][1] - prevCorners[c][1];
                const float dz = curCorners[c][2] - prevCorners[c][2];
                maxDisplacementSq = std::max(maxDisplacementSq, dx * dx + dy * dy + dz * dz);
            }
            for (int k = 0; k < 3; k++)
            {
                displacementSum[k] += double(curCent[k]) - double(prevCent[k]);
            }
            prevSampleCount += 1u;
        }
    }

    bool HasSamples() const { return sampleCount > 0u; }

    // Motion is measured only when every accepted sample also had a previous position.
    DynamicDirtyMotion Motion(DynamicDirtyKind kind) const
    {
        DynamicDirtyMotion motion = {};
        motion.kind = kind;
        motion.hasPrevPose = sampleCount > 0u && prevSampleCount == sampleCount;
        if (motion.hasPrevPose)
        {
            const double inv = 1.0 / double(prevSampleCount);
            const double mx = displacementSum[0] * inv;
            const double my = displacementSum[1] * inv;
            const double mz = displacementSum[2] * inv;
            motion.bulkTranslation = float(std::sqrt(mx * mx + my * my + mz * mz));
            motion.maxDisplacement = std::sqrt(maxDisplacementSq);
            float shift = 0.0f;
            for (int k = 0; k < 3; k++)
            {
                shift = std::max(shift, std::fabs(poseMin[k] - prevPoseMin[k]));
                shift = std::max(shift, std::fabs(poseMax[k] - prevPoseMax[k]));
            }
            motion.aabbShift = shift;
        }
        if (sampleCount > 0u)
        {
            float e[3] = {
                std::max(0.0f, poseMax[0] - poseMin[0]),
                std::max(0.0f, poseMax[1] - poseMin[1]),
                std::max(0.0f, poseMax[2] - poseMin[2]),
            };
            std::sort(e, e + 3);
            if (e[2] > 1e-4f)
            {
                motion.maxFaceArea = e[1] * e[2];
            }
        }
        return motion;
    }

    // Current-pose bounds (padded): what the next frame compares against to detect motion of
    // records that have no previous pose.
    void PoseBounds(float outMin[3], float outMax[3]) const
    {
        for (int k = 0; k < 3; k++)
        {
            outMin[k] = poseMin[k] - kDynamicDirtyAabbPad;
            outMax[k] = poseMax[k] + kDynamicDirtyAabbPad;
        }
    }

    // The shader entry: padded swept bounds, mode in min.w, zero light tag in max.w.
    void Encode(float mode, float outMin[4], float outMax[4]) const
    {
        for (int k = 0; k < 3; k++)
        {
            outMin[k] = sweptMin[k] - kDynamicDirtyAabbPad;
            outMax[k] = sweptMax[k] + kDynamicDirtyAabbPad;
        }
        outMin[3] = mode;
        outMax[3] = 0.0f; // asuint() == 0u: geometry entry, never a light tag.
    }

    static bool ComputeWorldAabb(const float m[16], const DynamicDirtyLocalBounds &b,
                                 float outMin[3], float outMax[3])
    {
        if (!IsValidBounds(b))
        {
            return false;
        }
        outMin[0] = outMin[1] = outMin[2] = 1e30f;
        outMax[0] = outMax[1] = outMax[2] = -1e30f;
        float corners[8][3] = {};
        return TransformBoxCorners(m, b, corners, outMin, outMax);
    }

private:
    static bool IsFinite3(const float p[3])
    {
        return std::isfinite(p[0]) && std::isfinite(p[1]) && std::isfinite(p[2]);
    }

    static bool IsValidBounds(const DynamicDirtyLocalBounds &b)
    {
        return b.valid && IsFinite3(b.min) && IsFinite3(b.max) && IsFinite3(b.centroid);
    }

    static bool TransformBoxCorners(const float m[16], const DynamicDirtyLocalBounds &b,
                                    float outCorners[8][3], float outMin[3], float outMax[3])
    {
        for (uint32_t c = 0u; c < 8u; c++)
        {
            const float local[3] = {
                (c & 1u) ? b.max[0] : b.min[0],
                (c & 2u) ? b.max[1] : b.min[1],
                (c & 4u) ? b.max[2] : b.min[2],
            };
            DynamicDirtyTransformPoint(m, local, outCorners[c]);
            if (!IsFinite3(outCorners[c]))
            {
                return false;
            }
            Expand(outMin, outMax, outCorners[c]);
        }
        return true;
    }

    static void Expand(float bmin[3], float bmax[3], const float p[3])
    {
        for (int k = 0; k < 3; k++)
        {
            bmin[k] = std::min(bmin[k], p[k]);
            bmax[k] = std::max(bmax[k], p[k]);
        }
    }

    float poseMin[3];
    float poseMax[3];
    float prevPoseMin[3];
    float prevPoseMax[3];
    float sweptMin[3];
    float sweptMax[3];
    double displacementSum[3] = { 0.0, 0.0, 0.0 };
    float maxDisplacementSq = 0.0f;
    uint32_t sampleCount = 0u;
    uint32_t prevSampleCount = 0u;
};

// Keeps at most maxCount entries (any type with float min[4]), strongest mode first and, within a
// mode, in submission order: the shared 16-entry shader buffer must not drop a mover's probe-flush
// entry because lower-priority entries were submitted before it.
template <typename Entry>
void KeepStrongestDynamicDirtyAabbs(std::vector<Entry> &entries, size_t maxCount)
{
    std::stable_sort(entries.begin(), entries.end(),
                     [](const Entry &a, const Entry &b) { return a.min[3] > b.min[3]; });
    if (entries.size() > maxCount)
    {
        entries.resize(maxCount);
    }
}

} // namespace qray::rhi
