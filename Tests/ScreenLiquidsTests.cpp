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

#include "ScreenLiquids.h"

#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <limits>

namespace
{

using qray::ScreenLiquids;

void Check(bool cond, const char *msg)
{
    if (!cond)
    {
        std::fprintf(stderr, "qray_screen_liquids_tests failed: %s\n", msg);
        std::exit(1);
    }
}

bool Near(float a, float b, float eps = 1e-4f)
{
    return std::fabs(a - b) <= eps;
}

QrPostEffectsScreenLiquidsParams MakeDefaultConfig()
{
    QrPostEffectsScreenLiquidsParams cfg{};
    cfg.waterEnabled = QR_TRUE;
    cfg.waterIntensity = 1.0f;
    cfg.waterDuration = 4.5f;
    cfg.waterDensity = 1.0f;
    cfg.waterTint = { { 1.0f, 1.0f, 1.0f } };

    cfg.bloodEnabled = QR_TRUE;
    cfg.bloodIntensity = 1.0f;
    cfg.bloodDuration = 9.0f;
    cfg.bloodDensity = 1.0f;
    cfg.bloodTint = { { 0.85f, 0.032f, 0.018f } };

    cfg.acidEnabled = QR_TRUE;
    cfg.acidIntensity = 1.0f;
    cfg.acidDuration = 4.5f;
    cfg.acidHitDuration = 1.2f;
    cfg.acidDensity = 1.0f;
    cfg.acidTint = { { 0.1946f, 0.2747f, 0.0075f } };
    return cfg;
}

ScreenLiquids::FrameOutput StepFrames(ScreenLiquids &sl,
                                      QrMediaType media,
                                      int frames,
                                      float dt,
                                      const QrPostEffectsScreenLiquidsParams &cfg = MakeDefaultConfig(),
                                      float gravX = 0.0f,
                                      float gravY = 1.0f)
{
    ScreenLiquids::FrameOutput out{};
    ScreenLiquids::FrameInput in{};
    in.config = cfg;
    in.cameraMedia = media;
    in.gravX = gravX;
    in.gravY = gravY;
    in.aspect = 16.0f / 9.0f;
    in.useExplicitDt = true;
    in.explicitDt = dt;
    for (int i = 0; i < frames; ++i)
    {
        sl.StepFrame(in, out);
    }
    return out;
}

ScreenLiquids::FrameOutput StepOnce(ScreenLiquids &sl,
                                    QrMediaType media = QR_MEDIA_TYPE_VACUUM,
                                    float dt = 0.016f,
                                    const QrPostEffectsScreenLiquidsParams &cfg = MakeDefaultConfig(),
                                    uint32_t gpuBloodHits = 0u,
                                    uint32_t gpuAcidHits = 0u)
{
    ScreenLiquids::FrameOutput out{};
    ScreenLiquids::FrameInput in{};
    in.config = cfg;
    in.cameraMedia = media;
    in.gravX = 0.0f;
    in.gravY = 1.0f;
    in.aspect = 16.0f / 9.0f;
    in.useExplicitDt = true;
    in.explicitDt = dt;
    in.gpuBloodHits = gpuBloodHits;
    in.gpuAcidHits = gpuAcidHits;
    sl.StepFrame(in, out);
    return out;
}

void QueueBlood(ScreenLiquids &sl,
                uint32_t count,
                float sizeScale = 1.0f,
                float cooldownSec = 0.0f,
                QrScreenLiquidSplashFlags flags = 0u)
{
    const QrScreenLiquidSplashInfo info = {
        QR_SCREEN_LIQUID_DROP_BLOOD,
        count,
        sizeScale,
        cooldownSec,
        flags,
    };
    sl.QueueSplash(info);
}

void QueueAcid(ScreenLiquids &sl,
               uint32_t count,
               float cooldownSec = 0.0f,
               QrScreenLiquidSplashFlags flags = 0u)
{
    const QrScreenLiquidSplashInfo info = {
        QR_SCREEN_LIQUID_DROP_ACID,
        count,
        1.0f,
        cooldownSec,
        flags,
    };
    sl.QueueSplash(info);
}

void TestWaterAcidAutoEmergeAndIgnoreMedia()
{
    ScreenLiquids sl;

    // Glass does not trigger any emerge effect.
    StepFrames(sl, QR_MEDIA_TYPE_GLASS, 3, 0.05f);
    auto out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.05f);
    Check(out.water.isActive == QR_FALSE && out.acidEmerge.isActive == QR_FALSE,
          "glass media must not trigger emerge condensation");

    // Water submerge -> dry -> auto-emerge condensation at solid 1.0 wetness until full drain.
    out = StepFrames(sl, QR_MEDIA_TYPE_WATER, 3, 0.05f);
    Check(out.water.isActive == QR_FALSE && out.acidEmerge.isActive == QR_FALSE,
          "submerged water frame hides screen effects");

    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.05f);
    Check(out.water.isActive == QR_TRUE && Near(out.water.wetness, 1.0f),
          "water emerge starts solid 1.0 wetness");

    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 35, 0.1f); // 3.55s
    Check(out.water.isActive == QR_TRUE && Near(out.water.wetness, 1.0f) && out.water.elapsed > 3.4f,
          "water keeps 1.0 wetness mid-drain with zero opacity decay");

    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 12, 0.1f); // 4.75s
    Check(out.water.isActive == QR_FALSE && sl.GetStatus().waterEmergeActive == QR_FALSE,
          "water finishes draining cleanly after 4.5s");

    // Acid submerge -> vacuum auto-emerge activates procedural acid condensation channel.
    StepFrames(sl, QR_MEDIA_TYPE_ACID, 2, 0.05f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.05f);
    Check(out.acidEmerge.isActive == QR_TRUE && Near(out.acidEmerge.wetness, 1.0f),
          "acid emerge starts procedural condensation channel at 1.0 wetness");
    Check(sl.GetStatus().activeAcidDropCount == 0u,
          "acid emerge uses condensation rather than discrete drops");

    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 21, 0.1f); // 2.15s
    Check(out.acidEmerge.isActive == QR_TRUE && Near(out.acidEmerge.wetness, 1.0f) &&
          out.acidEmerge.elapsed > 2.0f,
          "acid emerge condensation persists without opacity fade");

    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 25, 0.1f); // 4.65s
    Check(out.acidEmerge.isActive == QR_FALSE && sl.GetStatus().acidEmergeActive == QR_FALSE,
          "acid emerge finishes draining cleanly after 4.5s");

    // IGNORE_CAMERA_MEDIA_BIT treats camera as dry (lava-as-water / menu preview) and avoids emerge.
    auto ignoreCfg = MakeDefaultConfig();
    ignoreCfg.flags |= QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT;
    QueueBlood(sl, 2);
    out = StepFrames(sl, QR_MEDIA_TYPE_WATER, 3, 0.05f, ignoreCfg);
    Check(out.screenDrops.dropCount == 2u, "ignore-media preserves active drops");
    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 2, 0.05f, ignoreCfg);
    Check(out.water.isActive == QR_FALSE, "ignore-media suppresses water emerge");

    // True submerge clears active drops immediately.
    StepOnce(sl, QR_MEDIA_TYPE_WATER, 0.05f);
    Check(sl.GetStatus().activeBloodDropCount == 0u, "diving into water clears discrete drops");
}

void TestProgressiveBloodAndWizardAcidDrops()
{
    ScreenLiquids sl;

    // Single Wizard acid splash: outer edge, paced cooldown.
    QueueAcid(sl, 1, 0.25f);
    QueueAcid(sl, 1, 0.25f);
    auto out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(sl.GetStatus().activeAcidDropCount == 1u && out.screenDrops.dropCount == 1u,
          "paced wizard acid splash spawns 1 drop and blocks duplicate in cooldown");
    Check(std::fabs(out.screenDrops.drops[0].x) >= 0.21f, "wizard acid drop stays on outer edges");

    StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 22, 0.1f);
    Check(sl.GetStatus().activeAcidDropCount == 0u, "wizard acid drop drains within ~2.2s");

    // Wait out acid-blood suppression then test progressive blood accumulation.
    QueueBlood(sl, 1, 0.65f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(out.screenDrops.dropCount == 1u, "light blood splash spawns literally 1 drop");
    Check(out.screenDrops.drops[0].y <= -0.42f, "first light drop starts near top edge");
    Check(std::fabs(out.screenDrops.drops[0].x) >= 0.36f, "first light drop starts on outer rim");
    Check(out.screenDrops.drops[0].radius <= 0.026f, "first light drop is small");
    const float firstAbsX = std::fabs(out.screenDrops.drops[0].x);
    const float firstY = out.screenDrops.drops[0].y;

    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 10, 0.1f);
    Check(out.screenDrops.drops[0].y > firstY, "existing droplet slides downward monotonically");
    const float yBefore = out.screenDrops.drops[0].y;

    QueueBlood(sl, 4, 1.0f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(out.screenDrops.dropCount == 5u && out.screenDrops.drops[0].y > yBefore - 1e-4f,
          "subsequent blood splash preserves existing droplets");

    QueueBlood(sl, 20, 1.1f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(out.screenDrops.dropCount == ScreenLiquids::kBloodMaxActiveDefault,
          "heavy combat caps active blood droplets cleanly");

    float minAbsX = 1.0f;
    for (uint32_t i = 0u; i < out.screenDrops.dropCount; ++i)
    {
        const float ax = std::fabs(out.screenDrops.drops[i].x);
        Check(ax >= 0.21f, "blood droplets keep aiming center clear");
        minAbsX = std::min(minAbsX, ax);
    }
    Check(minAbsX < firstAbsX, "heavier blood edges inward from initial outer drop");

    // Slow blood persists past water duration and exits completely at bottom edge.
    StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 46, 0.1f);
    Check(sl.GetStatus().activeBloodDropCount > 0u, "blood persists past 4.6s");
    StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 90, 0.1f);
    Check(sl.GetStatus().activeBloodDropCount == 0u, "all blood drops drain off bottom edge");
}

void TestGpuParticleScreenHits()
{
    ScreenLiquids sl;

    // 1..9 blood hits -> 1 drop; cooldown blocks immediate repeat; >=10 hits after cooldown -> 2 drops.
    auto out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, MakeDefaultConfig(), 4u, 0u);
    Check(out.screenDrops.dropCount == 1u, "few GPU blood particle hits spawn 1 drop");
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, MakeDefaultConfig(), 15u, 0u);
    Check(out.screenDrops.dropCount == 1u, "blood hit cooldown suppresses immediate GPU repeat");

    StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 3, 0.1f); // 0.3s
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, MakeDefaultConfig(), 12u, 0u);
    Check(sl.GetStatus().activeBloodDropCount == 3u, "heavy GPU blood particle hit (>=10) spawns 2 drops");

    // Acid GPU particle hit spawns 1 acid drop with 0.25s cooldown and blocks same-frame blood.
    sl.Reset();
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, MakeDefaultConfig(), 5u, 1u);
    Check(sl.GetStatus().activeAcidDropCount == 1u && sl.GetStatus().activeBloodDropCount == 0u,
          "GPU acid hit spawns 1 acid drop and suppresses simultaneous GPU blood hit");

    // DISABLE_GPU_PARTICLE_HITS_BIT opt-out skips GPU hit feeding.
    sl.Reset();
    auto noGpuCfg = MakeDefaultConfig();
    noGpuCfg.flags |= QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT;
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, noGpuCfg, 5u, 2u);
    Check(out.screenDrops.dropCount == 0u, "DISABLE_GPU_PARTICLE_HITS_BIT ignores GPU hit counts");

    // FROZEN_BIT and submerged discard GPU hits without later burst.
    sl.Reset();
    auto frozenCfg = MakeDefaultConfig();
    frozenCfg.flags |= QR_SCREEN_LIQUIDS_FROZEN_BIT;
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, frozenCfg, 10u, 2u);
    Check(sl.GetStatus().activeBloodDropCount == 0u && sl.GetStatus().activeAcidDropCount == 0u,
          "frozen ignores passed GPU particle hits");

    StepOnce(sl, QR_MEDIA_TYPE_WATER, 0.016f, MakeDefaultConfig(), 10u, 2u);
    Check(sl.GetStatus().activeBloodDropCount == 0u && sl.GetStatus().activeAcidDropCount == 0u,
          "submerged discards GPU hits");
}

void TestInvViewGravityComputationAndTilt()
{
    // Z-up Quake upright: right = (0, -1, 0), up = (0, 0, 1), worldUp = (0, 0, 1) -> grav = (0, 1).
    const float invViewQuakeUpright[16] = {
        0.0f, -1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        -1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    const float zUp[3] = { 0.0f, 0.0f, 1.0f };
    float gx = 0.0f;
    float gy = 0.0f;
    ScreenLiquids::ComputeScreenGravityFromInvView(invViewQuakeUpright, zUp, gx, gy);
    Check(Near(gx, 0.0f) && Near(gy, 1.0f), "Quake Z-up upright produces screen gravity (0, +1)");

    // Z-up rolled +90 deg onto right side: camRight = (0, 0, -1), camUp = (0, 1, 0) -> grav = (+1, 0).
    const float invViewQuakeRollRight[16] = {
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        -1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    ScreenLiquids::ComputeScreenGravityFromInvView(invViewQuakeRollRight, zUp, gx, gy);
    Check(Near(gx, 1.0f) && Near(gy, 0.0f), "Quake Z-up +90 deg roll produces screen gravity (+1, 0)");

    // Z-up rolled -90 deg onto left side: camRight = (0, 0, +1), camUp = (0, -1, 0) -> grav = (-1, 0).
    const float invViewQuakeRollLeft[16] = {
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, -1.0f, 0.0f, 0.0f,
        -1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    ScreenLiquids::ComputeScreenGravityFromInvView(invViewQuakeRollLeft, zUp, gx, gy);
    Check(Near(gx, -1.0f) && Near(gy, 0.0f), "Quake Z-up -90 deg roll produces screen gravity (-1, 0)");

    // Y-up camera conventions: identity invView with worldUp = (0, 1, 0) -> grav = (0, +1).
    const float invViewYUpIdentity[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    const float yUp[3] = { 0.0f, 1.0f, 0.0f };
    ScreenLiquids::ComputeScreenGravityFromInvView(invViewYUpIdentity, yUp, gx, gy);
    Check(Near(gx, 0.0f) && Near(gy, 1.0f), "Y-up identity produces screen gravity (0, +1)");

    // Looking straight up in Y-up: camRight = (1,0,0), camUp = (0,0,-1) -> grav = (0,0) -> SetGravity clamps speed floor 0.55.
    const float invViewLookUp[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 0.0f, -1.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    ScreenLiquids::ComputeScreenGravityFromInvView(invViewLookUp, yUp, gx, gy);
    Check(Near(gx, 0.0f) && Near(gy, 0.0f), "straight vertical look gives zero raw tilt vector");

    // 80-deg tilted camera curves existing drops sideways onto floor and drains cleanly.
    ScreenLiquids sl;
    QueueBlood(sl, 6, 1.0f);
    auto out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 6, 0.1f);
    const float initX0 = out.screenDrops.drops[0].x;
    const float gx80 = 0.98480775f;
    const float gy80 = 0.17364818f;
    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 20, 0.1f, MakeDefaultConfig(), gx80, gy80);
    Check(out.screenDrops.gravityDirX > 0.85f && out.screenDrops.gravityDirY < 0.45f,
          "gravity direction smoothly rotates toward 80-degree tilted floor");
    Check(out.screenDrops.dropCount > 0u && out.screenDrops.drops[0].x > initX0 + 0.15f,
          "tilted camera steers existing drops sideways toward floor");
    out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 180, 0.1f, MakeDefaultConfig(), gx80, gy80);
    Check(out.screenDrops.dropCount == 0u, "tilted drops drain completely off floor-facing edge");
}

void TestEnsureMinCountSnapGravityAndAcidOrdering()
{
    ScreenLiquids sl;

    // Pre-seed 1 blood drop, then simulate rolled camera + ENSURE_MIN_COUNT_BIT | SNAP_GRAVITY_BIT death trickle of 3.
    QueueBlood(sl, 1, 0.65f);
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);

    QueueBlood(sl,
               3u,
               0.92f,
               0.0f,
               QR_SCREEN_LIQUID_SPLASH_ENSURE_MIN_COUNT_BIT | QR_SCREEN_LIQUID_SPLASH_SNAP_GRAVITY_BIT);
    auto out = StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 1, 0.016f, MakeDefaultConfig(), 1.0f, 0.0f);
    Check(out.screenDrops.dropCount == 3u, "ENSURE_MIN_COUNT tops active blood up from 1 to 3");
    Check(Near(out.screenDrops.gravityDirX, 1.0f) && Near(out.screenDrops.gravityDirY, 0.0f),
          "SNAP_GRAVITY snaps gravity direction immediately on spawn frame");

    // Calling EnsureMin(3) when 4 are active must not add more drops.
    QueueBlood(sl, 2, 1.0f);
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(sl.GetStatus().activeBloodDropCount == 5u, "additive splash raises active blood to 5");
    QueueBlood(sl, 3u, 0.92f, 0.0f, QR_SCREEN_LIQUID_SPLASH_ENSURE_MIN_COUNT_BIT);
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(sl.GetStatus().activeBloodDropCount == 5u,
          "ENSURE_MIN_COUNT is a no-op when count already meets target");

    // Immediate GetStatus().acidSuppressingBlood + same-frame ACID-before-BLOOD ordering.
    sl.Reset();
    QueueBlood(sl, 4, 1.0f); // queued before acid in API call order
    QueueAcid(sl, 2, 0.0f);
    Check(sl.GetStatus().acidSuppressingBlood == QR_TRUE,
          "QueueSplash(ACID) activates acidSuppressingBlood immediately before StepFrame");
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(sl.GetStatus().activeAcidDropCount == 2u && sl.GetStatus().activeBloodDropCount == 0u,
          "StepFrame processes queued acid before blood and suppresses same-frame blood");

    // Same for QueueEmerge(ACID).
    sl.Reset();
    sl.QueueEmerge(QR_SCREEN_LIQUID_EMERGE_ACID);
    Check(sl.GetStatus().acidSuppressingBlood == QR_TRUE,
          "QueueEmerge(ACID) activates acidSuppressingBlood immediately");
    StepFrames(sl, QR_MEDIA_TYPE_VACUUM, 3, 0.1f); // 0.30s -> expires 0.20s suppression
    Check(sl.GetStatus().acidSuppressingBlood == QR_FALSE,
          "acidSuppressingBlood expires cleanly after 0.20s");
    QueueBlood(sl, 2, 1.0f);
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f);
    Check(sl.GetStatus().activeBloodDropCount == 2u, "blood works again once suppression expires");
}

void TestClockHandlingPauseAndCapacity()
{
    ScreenLiquids sl;
    ScreenLiquids::FrameOutput out{};
    ScreenLiquids::FrameInput in{};
    in.config = MakeDefaultConfig();
    in.cameraMedia = QR_MEDIA_TYPE_VACUUM;
    in.gravY = 1.0f;
    in.aspect = 16.0f / 9.0f;

    // Queue blood splash and check clock-derived dt behaviors.
    QueueBlood(sl, 1, 1.0f);
    in.currentTime = 10.0;
    sl.StepFrame(in, out); // First frame -> dt = 0
    Check(out.screenDrops.dropCount == 1u, "first frame spawns queued splash with zero dt");
    const float y0 = out.screenDrops.drops[0].y;

    in.currentTime = 10.2; // 0.2s clamped to 0.10s max dt
    sl.StepFrame(in, out);
    const float y1 = out.screenDrops.drops[0].y;
    Check(y1 > y0, "monotonic forward clock advances droplets");

    // Backward clock jump -> dt = 0.
    in.currentTime = 9.0;
    sl.StepFrame(in, out);
    Check(Near(out.screenDrops.drops[0].y, y1), "backward clock jump yields dt = 0");

    // Gap > 0.5s -> dt = 0.
    in.currentTime = 10.0; // gap 1.0s from 9.0
    sl.StepFrame(in, out);
    Check(Near(out.screenDrops.drops[0].y, y1), "large clock gap > 0.5s yields dt = 0");

    // 30-second pause under FROZEN_BIT + explicit QueueEmerge visible while frozen + unpause without jump.
    in.config.flags = QR_SCREEN_LIQUIDS_FROZEN_BIT;
    sl.QueueEmerge(QR_SCREEN_LIQUID_EMERGE_WATER);
    in.currentTime = 40.0; // +30s
    sl.StepFrame(in, out);
    Check(out.water.isActive == QR_TRUE && Near(out.water.elapsed, 0.0f),
          "explicit emerge shows while frozen without advancing");
    Check(Near(out.screenDrops.drops[0].y, y1), "frozen pauses droplets");

    in.config.flags = 0u;
    in.currentTime = 40.016; // normal next frame after unpause (prevTime updated while frozen!)
    sl.StepFrame(in, out);
    Check(out.water.elapsed < 0.05f && out.screenDrops.dropCount == 1u,
          "unpausing after long freeze resumes smoothly without jump");

    // Reset clears everything including prevTime.
    sl.Reset();
    Check(sl.GetStatus().activeBloodDropCount == 0u && sl.GetStatus().waterEmergeActive == QR_FALSE,
          "Reset clears all active screen liquid channels and droplets");

    // Zero-initialized defaults & NaN/Inf resilience.
    QrPostEffectsScreenLiquidsParams minimalCfg{};
    minimalCfg.waterEnabled = QR_TRUE;
    minimalCfg.waterIntensity = 1.0f;
    minimalCfg.bloodEnabled = QR_TRUE;
    minimalCfg.bloodIntensity = 1.0f;
    minimalCfg.acidEnabled = QR_TRUE;
    minimalCfg.acidIntensity = 1.0f;
    QueueBlood(sl, 80, 1.0f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, minimalCfg);
    Check(sl.GetStatus().activeBloodDropCount == 12u,
          "zero-initialized blood density uses default cap 12");
    QueueAcid(sl, 80, 0.0f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, minimalCfg);
    Check(sl.GetStatus().activeBloodDropCount == 12u && sl.GetStatus().activeAcidDropCount == 12u,
          "zero-initialized density uses default cap 12 for both blood and acid");
    Check(Near(out.screenDrops.bloodTint.data[0], 0.85f) &&
          Near(out.screenDrops.acidTint.data[1], 0.2747f),
          "zero-initialized tints resolve to canonical SDK defaults");

    sl.QueueEmerge(QR_SCREEN_LIQUID_EMERGE_WATER);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, std::numeric_limits<float>::quiet_NaN(), minimalCfg);
    Check(out.water.isActive == QR_TRUE && std::isfinite(out.water.elapsed) &&
          std::isfinite(out.screenDrops.drops[0].y),
          "NaN dt leaves channels and droplets finite");

    // High-density (2.0) pool capacity caps at 24 per kind without exceeding kMaxDrops.
    sl.Reset();
    minimalCfg.bloodDensity = 2.0f;
    minimalCfg.acidDensity = 2.0f;
    QueueBlood(sl, 80, 1.0f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, minimalCfg);
    Check(sl.GetStatus().activeBloodDropCount == 24u,
          "blood density 2.0 caps cleanly at 24 drops");
    QueueAcid(sl, 80, 0.0f);
    out = StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, minimalCfg);
    Check(sl.GetStatus().activeAcidDropCount == 24u &&
          sl.GetStatus().activeBloodDropCount == 24u &&
          out.screenDrops.dropCount <= ScreenLiquids::kMaxDrops,
          "density 2.0 caps cleanly at 24 drops per liquid kind");

    // Channel disable clears blood immediately even under FROZEN_BIT.
    minimalCfg.bloodEnabled = QR_FALSE;
    minimalCfg.flags = QR_SCREEN_LIQUIDS_FROZEN_BIT;
    StepOnce(sl, QR_MEDIA_TYPE_VACUUM, 0.016f, minimalCfg);
    Check(sl.GetStatus().activeBloodDropCount == 0u,
          "disabling blood clears blood drops immediately even while frozen");
}

} // namespace

int main()
{
    TestWaterAcidAutoEmergeAndIgnoreMedia();
    TestProgressiveBloodAndWizardAcidDrops();
    TestGpuParticleScreenHits();
    TestInvViewGravityComputationAndTilt();
    TestEnsureMinCountSnapGravityAndAcidOrdering();
    TestClockHandlingPauseAndCapacity();
    std::printf("qray_screen_liquids_tests: passed\n");
    return 0;
}
