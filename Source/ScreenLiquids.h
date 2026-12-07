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

#include <qray/qray.h>

#include <array>
#include <cstdint>

namespace qray
{

class ScreenLiquids final
{
public:
    static constexpr uint32_t kMaxDrops = QR_MAX_SCREEN_LIQUID_DROPS;
    static constexpr uint32_t kBloodMaxActiveDefault = 12u;
    static constexpr uint32_t kAcidMaxActiveDefault = 12u;
    static constexpr uint32_t kMaxPendingEvents = 64u;

    static constexpr float kWaterDefaultDuration = 4.5f;
    static constexpr float kBloodDefaultDuration = 9.0f;
    static constexpr float kAcidDefaultDuration = 4.5f;
    static constexpr float kAcidHitDefaultDuration = 1.2f;
    static constexpr float kAcidSuppressBloodWindow = 0.20f;
    static constexpr float kMaxFrameDt = 0.10f;
    static constexpr double kMaxClockGapSec = 0.5;

    enum class Media : uint8_t
    {
        None = 0,
        Water = 1,
        Slime = 2,
    };

    struct FrameInput
    {
        QrPostEffectsScreenLiquidsParams config = {};
        QrMediaType cameraMedia = QR_MEDIA_TYPE_VACUUM;
        float gravX = 0.0f;
        float gravY = 1.0f;
        float aspect = 16.0f / 9.0f;
        double currentTime = 0.0;
        bool useExplicitDt = false;
        float explicitDt = 0.0f;
        uint32_t gpuBloodHits = 0u;
        uint32_t gpuAcidHits = 0u;
    };

    struct FrameOutput
    {
        QrPostEffectsWaterDropsParams water = {};
        QrPostEffectsWaterDropsParams acidEmerge = {};
        QrPostEffectsScreenDropsParams screenDrops = {};
    };

    ScreenLiquids() = default;

    void Reset();
    void QueueSplash(const QrScreenLiquidSplashInfo &info);
    void QueueEmerge(QrScreenLiquidEmergeKind kind);
    QrScreenLiquidsStatus GetStatus() const;
    void StepFrame(const FrameInput &input, FrameOutput &out);

    static void ComputeScreenGravityFromInvView(const float invView[16],
                                                const float worldUp[3],
                                                float &outGravX,
                                                float &outGravY);

private:
    struct ChannelState
    {
        float wetness = 0.0f;
        float flowElapsed = 0.0f;
        float duration = 0.0f;
    };

    struct DropState
    {
        float x = 0.0f;
        float y = 0.0f;
        float startY = 0.0f;
        float radius = 0.0f;
        float maxTrail = 0.0f;
        float trailLength = 0.0f;
        float speed = 0.0f;
        float clingDelay = 0.0f;
        float age = 0.0f;
        float seed = 0.0f;
        float surge = 0.0f;
        float wiggleAmp = 0.0f;
        QrScreenLiquidDropKind kind = QR_SCREEN_LIQUID_DROP_BLOOD;
    };

    struct ResolvedConfig
    {
        bool waterEnabled = false;
        float waterIntensity = 0.0f;
        float waterDuration = kWaterDefaultDuration;
        float waterDensity = 1.0f;
        QrFloat3D waterTint = { { 1.0f, 1.0f, 1.0f } };

        bool bloodEnabled = false;
        float bloodIntensity = 0.0f;
        float bloodDuration = kBloodDefaultDuration;
        float bloodDensity = 1.0f;
        QrFloat3D bloodTint = { { 0.85f, 0.032f, 0.018f } };

        bool acidEnabled = false;
        float acidIntensity = 0.0f;
        float acidDuration = kAcidDefaultDuration;
        float acidHitDuration = kAcidHitDefaultDuration;
        float acidDensity = 1.0f;
        QrFloat3D acidTint = { { 0.1946f, 0.2747f, 0.0075f } };

        bool frozen = false;
        bool ignoreCameraMedia = false;
        bool disableGpuParticleHits = false;
    };

    float NextRand01();
    void EnsureBasis();
    float SetGravity(float gravX,
                     float gravY,
                     float aspectRatio,
                     float dt,
                     bool snap,
                     float *outAngleDelta);
    uint32_t CountDrops(QrScreenLiquidDropKind kind) const;
    uint32_t AllocDropSlot();
    uint32_t AllocKindSlot(QrScreenLiquidDropKind kind, uint32_t maxOfKind);
    void ComputeEdgeSpawnPos(float side, float latNorm, float insetAlong, float &outX, float &outY) const;
    void TriggerWaterEmerge(float duration);
    void TriggerAcidEmerge(float duration);
    void AddBloodDrops(int count, float sizeScale, float bloodDuration, float densityScale);
    void AddBloodDropsPaced(int count,
                            float sizeScale,
                            float bloodDuration,
                            float densityScale,
                            float cooldownSec);
    void AddAcidDrops(int count, float hitDuration, float densityScale);
    void AddAcidDropsPaced(int count, float hitDuration, float densityScale, float cooldownSec);
    void StepDrops(float dt,
                   float gravMag,
                   float angleDelta,
                   bool bloodEnabled,
                   bool acidEnabled);

    float ResolveFrameDt(const FrameInput &input, bool frozen);
    void UpdateTimers(float dt);
    bool HandleSubmerged(Media effectiveMedia, const ResolvedConfig &cfg);
    void HandleAutoEmerge(const ResolvedConfig &cfg);
    void ProcessPendingEmerges(const ResolvedConfig &cfg);
    void ProcessPendingSplashes(const ResolvedConfig &cfg);
    void ApplySplashKind(const ResolvedConfig &cfg, QrScreenLiquidDropKind targetKind);
    void ApplyGpuParticleHits(const ResolvedConfig &cfg, uint32_t bloodHits, uint32_t acidHits);
    void BuildOutput(const ResolvedConfig &cfg, FrameOutput &out) const;

    ChannelState water;
    ChannelState acidEmerge;
    uint32_t dropCount = 0u;
    std::array<DropState, kMaxDrops> drops{};

    Media prevMedia = Media::None;
    float acidSuppressBloodTimer = 0.0f;
    float bloodSplashCooldown = 0.0f;
    float acidSplashCooldown = 0.0f;
    float flowDirX = 0.0f;
    float flowDirY = 1.0f;
    float aspect = 16.0f / 9.0f;
    uint32_t rngState = 0x9E3779B9u;

    bool hasPrevTime = false;
    double prevTime = 0.0;

    uint32_t pendingSplashCount = 0u;
    std::array<QrScreenLiquidSplashInfo, kMaxPendingEvents> pendingSplashes{};
    uint32_t pendingEmergeCount = 0u;
    std::array<QrScreenLiquidEmergeKind, kMaxPendingEvents> pendingEmerges{};
};

} // namespace qray
