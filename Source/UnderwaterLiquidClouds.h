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

#include "VolumetricSmoke.h"

namespace qray
{

enum class LiquidCloudKind : uint8_t
{
    Blood = 1,
    Acid = 2,
};

struct LiquidCloudEvent
{
    LiquidCloudKind kind = LiquidCloudKind::Blood;
    float position[3] = {};
    float size = 0.03f;
    float tint[3] = {};
    uint32_t cluster = 0u;
};

// Manages short-lived underwater diffusing clouds of blood and wizard acid
// constrained strictly inside water QrMediumVolume regions with boundary insets.
class UnderwaterLiquidClouds
{
public:
    static constexpr uint32_t MAX_CLOUDS = 64u;
    static constexpr float kTopSurfaceMarginMeters = 0.16f;
    static constexpr float kWallMarginMeters = 0.10f;

    void Clear();

    void AddEvent(const LiquidCloudEvent &ev,
                  const std::vector<QrMediumVolume> &mediumVolumes,
                  const float worldUp[3]);

    void Step(float dt,
              const std::vector<QrMediumVolume> &mediumVolumes,
              const float worldUp[3],
              std::vector<VolumetricSmokePuff> &outPuffs);

    uint32_t GetActiveCount() const { return static_cast<uint32_t>(clouds.size()); }
    bool HasActiveClouds() const { return !clouds.empty(); }

private:
    struct Cloud
    {
        LiquidCloudKind kind = LiquidCloudKind::Blood;
        float center[3] = {};
        float driftVel[3] = {};
        float age = 0.0f;
        float lifetime = 5.5f;
        float radiusStart = 0.18f;
        float radiusMax = 0.56f;
        float baseAlpha = 0.95f;
        float baseDensity = 4.6f;
        float tint[3] = {};
        float seed = 0.0f;
        uint32_t cluster = 0u;
    };

    std::vector<Cloud> clouds;
    uint32_t nextSeedCounter = 1u;
};

} // namespace qray
