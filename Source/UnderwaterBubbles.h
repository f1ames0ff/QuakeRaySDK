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
#include <vector>

#include <qray/qray.h>

#include "LiquidWaveMesh.h"

namespace qray
{

struct UnderwaterSmokeEvent
{
    float position[3] = {};
    float radius = 0.0f;
    float age01 = 0.0f;
    float seed = 0.0f;
    float alpha = 1.0f;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_WATER;
    uint32_t cluster = 0u;
};

struct UnderwaterBubbleFrameContext
{
    float dt = 0.0f;
    float simTime = 0.0f;
    float worldUp[3] = { 0.0f, 0.0f, 1.0f };
    const QrMediumVolume *pMediumVolumes = nullptr;
    uint32_t mediumVolumeCount = 0u;
};

QrParticleMediumKind FindWaterOrSlimeMediumAt(const std::vector<QrMediumVolume> &volumes,
                                              const float worldPos[3]);

bool FilterUnderwaterSmokeUpload(const QrRasterizedGeometryUploadInfo &info,
                                 const std::vector<QrMediumVolume> &volumes,
                                 std::vector<QrVertex> &outFilteredVertices,
                                 std::vector<uint32_t> &outFilteredIndices,
                                 std::vector<UnderwaterSmokeEvent> &outEvents);

class UnderwaterBubbleEmitter
{
public:
    void Clear();

    void EmitFromSmokeEvents(const UnderwaterBubbleFrameContext &ctx,
                             const std::vector<UnderwaterSmokeEvent> &events,
                             std::vector<QrParticleBurstInfo> &outBursts);

    void EmitFromSubmergedMovers(const UnderwaterBubbleFrameContext &ctx,
                                 const std::vector<LiquidWakeMoverBounds> &movers,
                                 std::vector<QrParticleBurstInfo> &outBursts);

private:
    struct TrackedSmokePuff
    {
        uint64_t key = 0u;
        float lastAge01 = 0.0f;
        float cooldown = 0.0f;
        float lastSeenTime = 0.0f;
    };

    struct TrackedSubmergedMover
    {
        float lastCenter[3] = {};
        float emitAccumulator = 0.0f;
        float lastSeenTime = 0.0f;
        bool matchedThisFrame = false;
    };

    TrackedSmokePuff &AcquireSmokeSlot(uint64_t key, bool &outExisted);
    TrackedSubmergedMover &AcquireMoverSlot(const float prevCenter[3],
                                            float downSpeed,
                                            bool &outExisted);

    std::vector<TrackedSmokePuff> trackedSmoke;
    std::vector<TrackedSubmergedMover> trackedMovers;
    uint32_t frameCounter = 0u;
};

} // namespace qray
