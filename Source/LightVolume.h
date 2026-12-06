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
// The CPU reference for the id Tech 8 cascaded/local irradiance volumes:
//   * 6 cascades x 16^3 probes, nested around the camera origin and snapped to 16 m;
//   * hand-placed local 10^3 volumes for interiors the cascades resolve too coarsely;
//   * one 4-coefficient RGB SH per probe (L0, L1x, L1y, L1z);
//   * interleaved updates: one cascade and one local volume per frame.

#pragma once

#include <cstdint>
#include <vector>

#include "qray/qray.h"

namespace qray
{

struct LightVolumeProbe
{
    // Integrated SH coefficients: L0, L1x, L1y, L1z, one RGB triple per band.
    float sh[4][3];
    // x: validity [0,1], y: mean frontface hit distance (m),
    // z: mean squared frontface hit distance (m^2), w: bit-cast uint32 packed world cell tag.
    float meta[4];
};

static_assert(sizeof(LightVolumeProbe) == 64, "LightVolumeProbe has to keep the 64-byte SH4+meta layout");

class LightVolume
{
public:
    static constexpr uint32_t kCascades = 6;
    static constexpr uint32_t kDim = 16;
    static constexpr uint32_t kProbesPerCascade = kDim * kDim * kDim;
    static constexpr uint32_t kLocalDim = 10;
    static constexpr uint32_t kProbesPerLocalVolume = kLocalDim * kLocalDim * kLocalDim;
    static constexpr uint32_t kMaxLocalVolumes = QR_LIGHT_VOLUME_MAX_LOCAL;
    static constexpr uint32_t kMaxActiveLocalSlots = QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL;
    static constexpr uint32_t kCascadeProbeCount = kCascades * kProbesPerCascade;
    static constexpr uint32_t kProbeCount = kCascadeProbeCount + kMaxLocalVolumes * kProbesPerLocalVolume;
    static constexpr uint32_t kMaxActiveAtlasProbes =
        kCascadeProbeCount + kMaxActiveLocalSlots * kProbesPerLocalVolume;
    // GPU lightVolumeProbes storage covers cascades + streamed active local slots (56,576 probes);
    // every shader addresses local probes by active slot (< 32), never by authored volume id (< 100).
    static constexpr uint32_t kGpuProbeCount = kMaxActiveAtlasProbes;
    static constexpr uint32_t kOctaTileInner = 8;
    static constexpr uint32_t kOctaTileBorder = 1;
    static constexpr uint32_t kOctaTileStride = kOctaTileInner + 2u * kOctaTileBorder;
    static constexpr uint32_t kOctaProbesPerRow = 256;
    static constexpr float kBaseBounds = 16.0f;
    // One-frame camera jump beyond which the RHI wipes every probe (RhiRtDirectPass::
    // UpdateLightVolumeOrigin). The cascades themselves snap per cascade cell, so there is no
    // separate global volume snap.
    static constexpr float kTeleportClearDistance = 128.0f;

    // True on the first frame ('prevCamera' == nullptr) and when the camera moved farther than
    // kTeleportClearDistance since the previous frame.
    static bool IsTeleport(const float *prevCamera, const float *curCamera)
    {
        if (curCamera == nullptr)
        {
            return false;
        }
        if (prevCamera == nullptr)
        {
            return true;
        }
        float distSq = 0.0f;
        for (int axis = 0; axis < 3; axis++)
        {
            const float d = curCamera[axis] - prevCamera[axis];
            distSq += d * d;
        }
        return !(distSq <= kTeleportClearDistance * kTeleportClearDistance);
    }

    struct Cascade
    {
        float origin[3];
        float bounds;
        float cellSize;
    };

    struct LocalVolume
    {
        float origin[3];
        float bounds;
        float halfExtents[3];
        bool enabled;
    };

    struct Stats
    {
        uint32_t cascades;
        uint32_t probesPerCascade;
        uint32_t localVolumes;
        uint32_t activeLocalVolumes;
        float baseBounds;
    };

    explicit LightVolume(bool allocateProbes = true);

    void Reset();

    void SetCameraOrigin(const float origin[3]);
    void GetCameraOrigin(float outOrigin[3]) const;

    void GetCascade(uint32_t cascade, Cascade &outCascade) const;
    void GetCascadeBaseCell(uint32_t cascade, int32_t outBaseCell[3]) const;
    int32_t FindCascade(const float position[3]) const;

    void SetLocalVolume(uint32_t index, const float origin[3], float bounds, bool enabled);
    void SetLocalVolumeBox(uint32_t index, const float origin[3], const float halfExtents[3], bool enabled);
    const LocalVolume &GetLocalVolume(uint32_t index) const;
    int32_t FindLocalVolume(const float position[3]) const;
    uint32_t SelectActiveLocalSlots(const float viewPosition[3], uint32_t maxSlots,
                                    const int32_t *prevAuthoredBySlot, int32_t *outAuthoredBySlot) const;

    static QrResult GenerateLocalVolumes(const QrLocalLightVolumeGenInfo &info,
                                         QrLightVolumeLocal *outVolumes, uint32_t &outCount);

    uint32_t GetCascadeProbeIndex(uint32_t cascade, uint32_t x, uint32_t y, uint32_t z) const;
    uint32_t GetCascadeToroidalProbeIndex(uint32_t cascade, const int32_t worldCell[3]) const;
    uint32_t GetLocalProbeIndex(uint32_t localVolume, uint32_t x, uint32_t y, uint32_t z) const;
    bool GetProbePosition(uint32_t probeIndex, float outPosition[3], float &outCellSize) const;

    static uint32_t PackCellTag(uint32_t volumeId, const int32_t cellCoord[3]);
    static void SetProbeMeta(LightVolumeProbe &probe, float validity, float meanDist,
                             float meanDistSq, uint32_t cellTag);
    static uint32_t GetProbeCellTag(const LightVolumeProbe &probe);

    bool GetCascadeLookup(const float position[3], uint32_t &outCascade,
                          uint32_t &outBaseIndex, float outWeights[2][2][2]) const;
    bool GetLocalLookup(const float position[3], uint32_t &outLocalVolume,
                        uint32_t &outBaseIndex, float outWeights[2][2][2]) const;

    bool SampleIrradiance(const float position[3], const float normal[3], float outRgb[3]) const;

    static void AccumulateRadiance(const float direction[3], const float rgb[3], float sh[4][3]);
    static void NormalizeSh(float sh[4][3], uint32_t sampleCount);
    static void EvaluateIrradiance(const float sh[4][3], const float normal[3], float outRgb[3]);

    static void EncodeOctahedral(const float direction[3], float outUv[2]);
    static void DecodeOctahedral(const float uv[2], float outDirection[3]);
    static void GetProbeAtlasTileOrigin(uint32_t probeIndex, uint32_t &outTexelX, uint32_t &outTexelY);
    static void MapOctaBorderTexel(uint32_t localX, uint32_t localY, uint32_t &outInnerX, uint32_t &outInnerY);
    static void SampleOctahedralTileRgb9E5(const uint32_t tileTexels[kOctaTileStride * kOctaTileStride],
                                            const float direction[3], float outRgb[3]);

    void GetUpdateSchedule(uint32_t frameIndex, uint32_t &outCascade, int32_t &outLocalVolume) const;

    LightVolumeProbe &Probe(uint32_t probeIndex);
    const LightVolumeProbe &Probe(uint32_t probeIndex) const;

    const Stats &GetStats() const { return stats; }

private:
    void RebuildStats();

    float cameraOrigin[3] = {};
    LocalVolume localVolumes[kMaxLocalVolumes] = {};
    std::vector<LightVolumeProbe> probes;
    Stats stats = {};
};

}
