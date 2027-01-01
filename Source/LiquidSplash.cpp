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

#include "LiquidSplash.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{
namespace
{

constexpr float kUnitInMeters = 0.025f;
constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
constexpr float kMaxSplashNormalAngleRad = 45.0f * kDegToRad;

// Linear equivalents of editor defaults {171,193,210}/255 and {122,143,21}/255.
constexpr float kDefaultWaterLinear[3] = {
    (171.0f / 255.0f) * (171.0f / 255.0f),
    (193.0f / 255.0f) * (193.0f / 255.0f),
    (210.0f / 255.0f) * (210.0f / 255.0f),
};
constexpr float kDefaultAcidLinear[3] = {
    (122.0f / 255.0f) * (122.0f / 255.0f),
    (143.0f / 255.0f) * (143.0f / 255.0f),
    (21.0f / 255.0f) * (21.0f / 255.0f),
};

struct SplashScaleFactors
{
    float countMul = 1.0f;
    float speedMul = 1.0f;
    float dropSizeMul = 1.0f;
    float mistSizeMul = 1.0f;
    float ringMul = 1.0f;
    float lifetimeMul = 1.0f;
};

void NormalizeSafe3(const float in[3], float out[3], const float fallback[3])
{
    const float lenSq = in[0] * in[0] + in[1] * in[1] + in[2] * in[2];
    if (!std::isfinite(lenSq) || lenSq <= 1e-10f)
    {
        std::copy_n(fallback, 3, out);
        return;
    }
    const float invLen = 1.0f / std::sqrt(lenSq);
    out[0] = in[0] * invLen;
    out[1] = in[1] * invLen;
    out[2] = in[2] * invLen;
}

float SanitizePositiveOrOne(float v)
{
    return (std::isfinite(v) && v > 0.0f) ? v : 1.0f;
}

SplashScaleFactors ComputeSplashScales(float sizeScale, float impactEnergy)
{
    const float s = std::clamp(SanitizePositiveOrOne(sizeScale), 0.15f, 6.0f);
    const float e = std::clamp(SanitizePositiveOrOne(impactEnergy), 0.25f, 4.0f);
    const float volumeFactor = (s < 1.0f) ? std::pow(s, 2.75f) : std::pow(s, 1.85f);
    const float speedCountFactor = 0.86f + 0.14f * std::pow(e, 0.75f);
    const float speedVelFactor = 0.82f + 0.18f * std::pow(e, 0.75f);
    SplashScaleFactors f;
    f.countMul = volumeFactor * speedCountFactor;
    f.speedMul = std::clamp(std::pow(s, 0.62f) * speedVelFactor, 0.32f, 2.35f);
    // Larger objects produce more droplets rather than giant individual droplets.
    f.dropSizeMul = std::clamp(std::pow(std::min(s, 1.0f), 0.38f), 0.52f, 1.0f);
    f.mistSizeMul = std::clamp(std::pow(s, 0.42f), 0.45f, 1.85f);
    f.ringMul = std::clamp(std::pow(s, 1.00f), 0.22f, 4.80f);
    f.lifetimeMul = std::clamp(std::pow(s, 0.25f), 0.68f, 1.35f);
    return f;
}

uint32_t ScaleSplashCount(uint32_t baseCount, float mul, uint32_t minCount, uint32_t maxCount)
{
    return std::clamp(uint32_t(std::round(float(baseCount) * mul)), minCount, maxCount);
}

float ClampConeToNormalBudget(float baseConeDeg, float tiltRad)
{
    const float maxConeRad = std::max(18.0f * kDegToRad, kMaxSplashNormalAngleRad - std::max(tiltRad, 0.0f));
    return std::min(baseConeDeg * kDegToRad, maxConeRad);
}

void ComputeSprayDirection(const float surfNormal[3],
                           const QrFloat3D &velocity,
                           float outSpray[3],
                           float &outTiltRad)
{
    outTiltRad = 0.0f;
    const float vDotN = velocity.data[0] * surfNormal[0] +
                        velocity.data[1] * surfNormal[1] +
                        velocity.data[2] * surfNormal[2];
    const float vTan[3] = {
        velocity.data[0] - surfNormal[0] * vDotN,
        velocity.data[1] - surfNormal[1] * vDotN,
        velocity.data[2] - surfNormal[2] * vDotN,
    };
    const float tanLenSq = vTan[0] * vTan[0] + vTan[1] * vTan[1] + vTan[2] * vTan[2];
    if (!std::isfinite(tanLenSq) || tanLenSq <= 0.0625f)
    {
        std::copy_n(surfNormal, 3, outSpray);
        return;
    }

    const float tanLen = std::sqrt(tanLenSq);
    const float tilt = std::clamp(tanLen * 0.03f, 0.0f, 0.18f);
    const float raw[3] = {
        surfNormal[0] + (vTan[0] / tanLen) * tilt,
        surfNormal[1] + (vTan[1] / tanLen) * tilt,
        surfNormal[2] + (vTan[2] / tanLen) * tilt,
    };
    NormalizeSafe3(raw, outSpray, surfNormal);
    outTiltRad = std::atan(tilt);
}

void ResolveLinearLiquidTint(const QrLiquidSplashInfo &info, const float fallback[3], float outLin[3])
{
    const bool custom = info.useCustomColor != QR_FALSE;
    for (int i = 0; i < 3; i++)
    {
        const float raw = custom ? info.customColor.data[i] : fallback[i];
        const float minVal = custom ? 0.0001f : fallback[i];
        outLin[i] = std::clamp(std::isfinite(raw) ? raw : fallback[i], minVal, 1.0f);
    }
}

QrParticleBurstInfo MakeBaseSplashBurst(const QrLiquidSplashInfo &info,
                                        const float originOffsetDir[3],
                                        float offsetMeters,
                                        const float dir[3],
                                        QrGpuParticleRenderMode renderMode,
                                        QrGpuParticleFlags flags)
{
    QrParticleBurstInfo b = {};
    for (int i = 0; i < 3; i++)
    {
        b.origin.data[i] = info.origin.data[i] + originOffsetDir[i] * offsetMeters;
        b.direction.data[i] = dir[i];
    }
    b.cluster = info.cluster;
    b.renderMode = renderMode;
    b.flags = flags;
    b.material = QR_NO_MATERIAL;
    b.sizeEndScale = 1.0f;
    b.mediumResponse.dragScale = 1.0f;
    b.mediumResponse.entrySpeedRetention = 0.35f;
    return b;
}

struct WaterOrSlimeStyle
{
    bool isSlime;
    const float *defaultLinear;
    QrSurfaceStainKind stainKind;
    float dropConeDeg;
    uint32_t dropBaseCount;
    float dropJitterUnits;
    float dropSpeedMinUnits;
    float dropSpeedMaxUnits;
    float dropSizeMinUnits;
    float dropSizeMaxUnits;
    float dropSizeEndScale;
    float dropVelocityStretch;
    float dropLifetimeMin;
    float dropLifetimeMax;
    float dropGravityScale;
    float dropDrag;
    float dropRestitution;
    float dropFriction;
    float dropAlphaStart;
    float dropAlphaEnd;
    float dropRgbEndScale;
    float dropBuoyancy;
    float dropDragScale;
    float dropEntryRetention;
    float dropTurbulenceScale;
    float stainRadiusUnits;
    float stainOpacity;
    float stainWetness;
    float stainTintScale;
    float bubbleAlpha;
    float bubbleBuoyancy;
    float bubbleFallbackRgb[3];
};

constexpr WaterOrSlimeStyle kWaterSplashStyle = {
    false,
    kDefaultWaterLinear,
    QR_SURFACE_STAIN_WATER,
    45.0f,
    42u,
    5.5f,
    65.0f,
    195.0f,
    1.6f,
    2.8f,
    0.78f,
    0.022f,
    0.45f,
    0.95f,
    1.15f,
    0.45f,
    0.08f,
    0.65f,
    0.24f,
    0.20f,
    1.0f,
    0.92f,
    1.2f,
    0.35f,
    0.25f,
    8.5f,
    0.0f,
    0.95f,
    0.0f,
    0.85f,
    1.65f,
    { 0.85f, 0.94f, 1.0f },
};

constexpr WaterOrSlimeStyle kSlimeSplashStyle = {
    true,
    kDefaultAcidLinear,
    QR_SURFACE_STAIN_ACID,
    44.0f,
    40u,
    5.0f,
    55.0f,
    165.0f,
    1.8f,
    3.1f,
    0.85f,
    0.018f,
    0.55f,
    1.15f,
    1.25f,
    0.55f,
    0.05f,
    0.80f,
    0.56f,
    0.52f,
    0.85f,
    0.85f,
    1.5f,
    0.28f,
    0.15f,
    5.5f,
    0.40f,
    0.75f,
    0.12f,
    0.82f,
    1.35f,
    { 0.0f, 0.0f, 0.0f },
};

struct SplashPlacement
{
    const float *surfNormal;
    const float *sprayDir;
    float tiltRad;
    SplashScaleFactors sc;
};

QrParticleBurstInfo BuildWaterOrSlimeDropsBurst(const QrLiquidSplashInfo &info,
                                                const SplashPlacement &pl,
                                                const WaterOrSlimeStyle &st,
                                                const float lin[3])
{
    const bool disableStain = (info.flags & QR_LIQUID_SPLASH_DISABLE_STAIN_BIT) != 0u;
    const bool screenAcid = st.isSlime && ((info.flags & QR_LIQUID_SPLASH_SCREEN_DROPS_BIT) != 0u);

    QrGpuParticleFlags dropFlags =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
        QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
        QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT |
        QR_GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY_BIT;
    if (!disableStain)
    {
        dropFlags |= QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    }
    if (screenAcid)
    {
        dropFlags |= QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT;
    }

    QrParticleBurstInfo drops = MakeBaseSplashBurst(
        info, pl.surfNormal, 1.5f * kUnitInMeters, pl.sprayDir, QR_GPU_PARTICLE_RENDER_LIQUID, dropFlags);
    drops.coneHalfAngleRadians = ClampConeToNormalBudget(st.dropConeDeg, pl.tiltRad);
    drops.count = ScaleSplashCount(st.dropBaseCount, pl.sc.countMul, 2u, 420u);
    drops.originJitterRadius = st.dropJitterUnits * kUnitInMeters * pl.sc.ringMul;
    drops.speedMin = st.dropSpeedMinUnits * kUnitInMeters * pl.sc.speedMul;
    drops.speedMax = st.dropSpeedMaxUnits * kUnitInMeters * pl.sc.speedMul;
    drops.sizeStartMin = st.dropSizeMinUnits * kUnitInMeters * pl.sc.dropSizeMul;
    drops.sizeStartMax = st.dropSizeMaxUnits * kUnitInMeters * pl.sc.dropSizeMul;
    drops.sizeEndScale = st.dropSizeEndScale;
    drops.velocityStretch = st.dropVelocityStretch;
    drops.lifetimeMin = st.dropLifetimeMin * pl.sc.lifetimeMul;
    drops.lifetimeMax = st.dropLifetimeMax * pl.sc.lifetimeMul;
    drops.gravityScale = st.dropGravityScale;
    drops.drag = st.dropDrag;
    drops.restitution = st.dropRestitution;
    drops.friction = st.dropFriction;
    drops.colorStart = { { lin[0], lin[1], lin[2], st.dropAlphaStart } };
    drops.colorEnd = { {
        lin[0] * st.dropRgbEndScale,
        lin[1] * st.dropRgbEndScale,
        lin[2] * st.dropRgbEndScale,
        st.dropAlphaEnd,
    } };
    drops.mediumResponse.buoyancy = st.dropBuoyancy;
    drops.mediumResponse.dragScale = st.dropDragScale;
    drops.mediumResponse.entrySpeedRetention = st.dropEntryRetention;
    drops.mediumResponse.turbulenceScale = st.dropTurbulenceScale;
    drops.stain.kind = st.stainKind;
    if (!disableStain)
    {
        drops.stain.radius = st.stainRadiusUnits * kUnitInMeters;
        drops.stain.opacity = st.stainOpacity;
        drops.stain.wetness = st.stainWetness;
        drops.stain.color = { {
            lin[0] * st.stainTintScale,
            lin[1] * st.stainTintScale,
            lin[2] * st.stainTintScale,
        } };
    }
    return drops;
}

void AppendSlimeMist(const QrLiquidSplashInfo &info,
                     const SplashPlacement &pl,
                     const float lin[3],
                     const QrParticleBurstInfo &dropsTemplate,
                     std::vector<QrParticleBurstInfo> &outBursts)
{
    const QrGpuParticleFlags mistFlags =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
        QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT |
        QR_GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE_BIT;
    QrParticleBurstInfo mist = MakeBaseSplashBurst(
        info, pl.surfNormal, 1.5f * kUnitInMeters, pl.sprayDir, QR_GPU_PARTICLE_RENDER_BILLBOARD, mistFlags);
    mist.coneHalfAngleRadians = ClampConeToNormalBudget(45.0f, pl.tiltRad);
    mist.count = ScaleSplashCount(10u, pl.sc.countMul, 2u, 80u);
    mist.originJitterRadius = 5.5f * kUnitInMeters * pl.sc.ringMul;
    mist.speedMin = 20.0f * kUnitInMeters * pl.sc.speedMul;
    mist.speedMax = 65.0f * kUnitInMeters * pl.sc.speedMul;
    mist.sizeStartMin = 6.5f * kUnitInMeters * pl.sc.mistSizeMul;
    mist.sizeStartMax = 13.0f * kUnitInMeters * pl.sc.mistSizeMul;
    mist.sizeEndScale = 2.05f;
    mist.lifetimeMin = 0.35f;
    mist.lifetimeMax = 0.80f;
    mist.gravityScale = -0.10f;
    mist.drag = 2.4f;
    mist.restitution = dropsTemplate.restitution;
    mist.friction = dropsTemplate.friction;
    mist.mediumResponse = dropsTemplate.mediumResponse;
    mist.colorStart = { {
        lin[0] * 0.85f,
        lin[1] * 0.85f,
        lin[2] * 0.85f,
        0.11f,
    } };
    mist.colorEnd = { { lin[0] * 0.65f, lin[1] * 0.65f, lin[2] * 0.65f, 0.0f } };
    outBursts.push_back(mist);
}

void AppendWaterOrSlimeBubbles(const QrLiquidSplashInfo &info,
                               const SplashPlacement &pl,
                               const WaterOrSlimeStyle &st,
                               const float lin[3],
                               std::vector<QrParticleBurstInfo> &outBursts)
{
    const QrGpuParticleFlags bubbleFlags =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
        QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT;
    QrParticleBurstInfo bubbles = MakeBaseSplashBurst(
        info, pl.surfNormal, -4.0f * kUnitInMeters * pl.sc.ringMul, pl.surfNormal,
        QR_GPU_PARTICLE_RENDER_BUBBLE, bubbleFlags);
    bubbles.coneHalfAngleRadians = 40.0f * kDegToRad;
    bubbles.count = ScaleSplashCount(16u, pl.sc.countMul, 1u, 140u);
    bubbles.originJitterRadius = 5.0f * kUnitInMeters * pl.sc.ringMul;
    bubbles.speedMin = 14.0f * kUnitInMeters * pl.sc.speedMul;
    bubbles.speedMax = 42.0f * kUnitInMeters * pl.sc.speedMul;
    bubbles.sizeStartMin = 1.3f * kUnitInMeters * pl.sc.dropSizeMul;
    bubbles.sizeStartMax = 2.5f * kUnitInMeters * pl.sc.dropSizeMul;
    bubbles.sizeEndScale = 1.15f;
    bubbles.lifetimeMin = 0.45f * pl.sc.lifetimeMul;
    bubbles.lifetimeMax = 1.15f * pl.sc.lifetimeMul;
    bubbles.gravityScale = 0.25f;
    bubbles.drag = 1.6f;
    bubbles.friction = 0.2f;
    bubbles.mediumResponse.buoyancy = st.bubbleBuoyancy;
    bubbles.mediumResponse.turbulenceScale = 0.85f;
    const float bt[3] = {
        st.isSlime ? std::min(lin[0] * 1.25f, 1.0f) : st.bubbleFallbackRgb[0],
        st.isSlime ? std::min(lin[1] * 1.25f, 1.0f) : st.bubbleFallbackRgb[1],
        st.isSlime ? std::min(lin[2] + 0.03f, 1.0f) : st.bubbleFallbackRgb[2],
    };
    bubbles.colorStart = { { bt[0], bt[1], bt[2], st.bubbleAlpha } };
    bubbles.colorEnd = { { bt[0], bt[1], bt[2], st.bubbleAlpha * 0.45f } };
    outBursts.push_back(bubbles);
}

void AppendWaterOrSlimeSplash(const QrLiquidSplashInfo &info,
                              const SplashPlacement &pl,
                              bool isSlime,
                              std::vector<QrParticleBurstInfo> &outBursts)
{
    const WaterOrSlimeStyle &st = isSlime ? kSlimeSplashStyle : kWaterSplashStyle;
    float lin[3] = {};
    ResolveLinearLiquidTint(info, st.defaultLinear, lin);

    const QrParticleBurstInfo drops = BuildWaterOrSlimeDropsBurst(info, pl, st, lin);
    outBursts.push_back(drops);

    if (st.isSlime && (info.flags & QR_LIQUID_SPLASH_DISABLE_MIST_BIT) == 0u)
    {
        AppendSlimeMist(info, pl, lin, drops, outBursts);
    }
    if ((info.flags & QR_LIQUID_SPLASH_DISABLE_BUBBLES_BIT) == 0u)
    {
        AppendWaterOrSlimeBubbles(info, pl, st, lin, outBursts);
    }
}

void AppendLavaSplash(const QrLiquidSplashInfo &info,
                      const float surfNormal[3],
                      const float sprayDir[3],
                      float tiltRad,
                      const SplashScaleFactors &sc,
                      std::vector<QrParticleBurstInfo> &outBursts)
{
    const float clampedEmis = std::clamp(SanitizePositiveOrOne(info.emissionScale), 0.0f, 20.0f);
    const bool disableStain = (info.flags & QR_LIQUID_SPLASH_DISABLE_STAIN_BIT) != 0u;

    QrGpuParticleFlags clotFlags =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
        QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
        QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
        QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT;
    if (!disableStain)
    {
        clotFlags |= QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT;
    }

    QrParticleBurstInfo clots = MakeBaseSplashBurst(
        info, surfNormal, 1.5f * kUnitInMeters, sprayDir, QR_GPU_PARTICLE_RENDER_LIQUID, clotFlags);
    clots.coneHalfAngleRadians = ClampConeToNormalBudget(42.0f, tiltRad);
    clots.count = ScaleSplashCount(36u, sc.countMul, 2u, 360u);
    clots.originJitterRadius = 5.0f * kUnitInMeters * sc.ringMul;
    clots.speedMin = 65.0f * kUnitInMeters * sc.speedMul;
    clots.speedMax = 195.0f * kUnitInMeters * sc.speedMul;
    clots.sizeStartMin = 1.5f * kUnitInMeters * sc.dropSizeMul;
    clots.sizeStartMax = 2.7f * kUnitInMeters * sc.dropSizeMul;
    clots.sizeEndScale = 0.60f;
    clots.velocityStretch = 0.015f;
    clots.lifetimeMin = 1.2f * sc.lifetimeMul;
    clots.lifetimeMax = 2.6f * sc.lifetimeMul;
    clots.gravityScale = 1.15f;
    clots.drag = 0.35f;
    clots.restitution = 0.20f;
    clots.friction = 0.75f;
    clots.colorStart = { { 0.85f, 0.08f, 0.006f, 1.0f } };
    clots.colorEnd = { { 0.18f, 0.012f, 0.002f, 0.85f } };
    clots.emission = 6.0f * clampedEmis;
    clots.mediumResponse.buoyancy = 0.65f;
    clots.mediumResponse.dragScale = 1.6f;
    clots.mediumResponse.hazardDecayRate = 1.5f;
    clots.mediumResponse.entrySpeedRetention = 0.25f;
    clots.mediumResponse.turbulenceScale = 0.10f;
    clots.stain.kind = QR_SURFACE_STAIN_LAVA;
    if (!disableStain)
    {
        clots.stain.radius = 5.5f * kUnitInMeters;
        clots.stain.opacity = 0.42f;
        clots.stain.heat = 1.0f;
        clots.stain.color = { { 0.065f, 0.058f, 0.052f } };
    }
    outBursts.push_back(clots);

    const QrGpuParticleFlags cinderFlags =
        QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
        QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT |
        QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT |
        QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
        QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT;
    QrParticleBurstInfo cinders = MakeBaseSplashBurst(
        info, surfNormal, 1.5f * kUnitInMeters, sprayDir, QR_GPU_PARTICLE_RENDER_SPARK, cinderFlags);
    cinders.coneHalfAngleRadians = ClampConeToNormalBudget(45.0f, tiltRad);
    cinders.count = ScaleSplashCount(34u, sc.countMul, 2u, 320u);
    cinders.originJitterRadius = 5.2f * kUnitInMeters * sc.ringMul;
    cinders.speedMin = 95.0f * kUnitInMeters * sc.speedMul;
    cinders.speedMax = 250.0f * kUnitInMeters * sc.speedMul;
    cinders.sizeStartMin = 1.1f * kUnitInMeters * sc.dropSizeMul;
    cinders.sizeStartMax = 2.2f * kUnitInMeters * sc.dropSizeMul;
    cinders.sizeEndScale = 0.20f;
    cinders.velocityStretch = 0.025f;
    cinders.lifetimeMin = 0.65f;
    cinders.lifetimeMax = 1.65f;
    cinders.gravityScale = 1.05f;
    cinders.drag = 0.7f;
    cinders.restitution = 0.40f;
    cinders.friction = 0.25f;
    cinders.colorStart = { { 1.0f, 0.65f, 0.16f, 1.0f } };
    cinders.colorEnd = { { 0.95f, 0.14f, 0.01f, 0.0f } };
    cinders.emission = 34.0f * clampedEmis;
    cinders.mediumResponse.dragScale = 2.0f;
    cinders.mediumResponse.quenchRate = 14.0f;
    cinders.mediumResponse.entrySpeedRetention = 0.15f;
    outBursts.push_back(cinders);

    if ((info.flags & QR_LIQUID_SPLASH_DISABLE_MIST_BIT) == 0u)
    {
        const QrGpuParticleFlags smokeFlags =
            QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT |
            QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT |
            QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT |
            QR_GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE_BIT;
        QrParticleBurstInfo smoke = MakeBaseSplashBurst(
            info, surfNormal, 1.5f * kUnitInMeters, sprayDir, QR_GPU_PARTICLE_RENDER_BILLBOARD, smokeFlags);
        smoke.coneHalfAngleRadians = ClampConeToNormalBudget(45.0f, tiltRad);
        smoke.count = ScaleSplashCount(9u, sc.countMul, 2u, 64u);
        smoke.originJitterRadius = 5.5f * kUnitInMeters * sc.ringMul;
        smoke.speedMin = 16.0f * kUnitInMeters * sc.speedMul;
        smoke.speedMax = 52.0f * kUnitInMeters * sc.speedMul;
        smoke.sizeStartMin = 8.0f * kUnitInMeters * sc.mistSizeMul;
        smoke.sizeStartMax = 15.0f * kUnitInMeters * sc.mistSizeMul;
        smoke.sizeEndScale = 2.2f;
        smoke.lifetimeMin = 0.75f;
        smoke.lifetimeMax = 1.65f;
        smoke.gravityScale = -0.22f;
        smoke.drag = 1.8f;
        smoke.restitution = 0.10f;
        smoke.friction = 0.50f;
        smoke.spinSpeed = 0.4f;
        smoke.colorStart = { { 0.14f, 0.12f, 0.11f, 0.42f } };
        smoke.colorEnd = { { 0.09f, 0.08f, 0.08f, 0.0f } };
        smoke.mediumResponse.buoyancy = 0.15f;
        smoke.mediumResponse.dragScale = 2.5f;
        smoke.mediumResponse.quenchRate = 2.0f;
        smoke.mediumResponse.entrySpeedRetention = 0.25f;
        smoke.mediumResponse.turbulenceScale = 0.60f;
        outBursts.push_back(smoke);
    }
}

} // namespace

void BuildLiquidSplashBurstsMeters(const QrLiquidSplashInfo &info,
                                   const float worldUp[3],
                                   std::vector<QrParticleBurstInfo> &outBursts)
{
    outBursts.clear();
    if (info.medium != QR_PARTICLE_MEDIUM_WATER &&
        info.medium != QR_PARTICLE_MEDIUM_SLIME &&
        info.medium != QR_PARTICLE_MEDIUM_LAVA)
    {
        return;
    }

    static constexpr float kFallbackUp[3] = { 0.0f, 0.0f, 1.0f };
    float safeUp[3] = {};
    if (worldUp != nullptr)
    {
        NormalizeSafe3(worldUp, safeUp, kFallbackUp);
    }
    else
    {
        std::copy_n(kFallbackUp, 3, safeUp);
    }

    float surfNormal[3] = {};
    NormalizeSafe3(info.normal.data, surfNormal, safeUp);

    float sprayDir[3] = {};
    float tiltRad = 0.0f;
    ComputeSprayDirection(surfNormal, info.velocity, sprayDir, tiltRad);

    const SplashScaleFactors sc = ComputeSplashScales(info.sizeScale, info.impactEnergy);
    if (info.medium == QR_PARTICLE_MEDIUM_LAVA)
    {
        AppendLavaSplash(info, surfNormal, sprayDir, tiltRad, sc, outBursts);
    }
    else
    {
        const bool isSlime = info.medium == QR_PARTICLE_MEDIUM_SLIME;
        const SplashPlacement pl = { surfNormal, sprayDir, tiltRad, sc };
        AppendWaterOrSlimeSplash(info, pl, isSlime, outBursts);
    }
}

} // namespace qray

extern "C" uint32_t QRCONV qrBuildLiquidSplashBursts(const QrLiquidSplashInfo *pSplashInfo,
                                                     const QrFloat3D *pWorldUp,
                                                     uint32_t maxBursts,
                                                     QrParticleBurstInfo *pOutBursts)
{
    if (pSplashInfo == nullptr)
    {
        return 0u;
    }

    std::vector<QrParticleBurstInfo> bursts;
    const float *upPtr = pWorldUp != nullptr ? pWorldUp->data : nullptr;
    qray::BuildLiquidSplashBurstsMeters(*pSplashInfo, upPtr, bursts);

    const uint32_t total = static_cast<uint32_t>(bursts.size());
    if (pOutBursts != nullptr && maxBursts > 0u && total > 0u)
    {
        const uint32_t copyCount = std::min(total, maxBursts);
        std::copy_n(bursts.data(), copyCount, pOutBursts);
    }
    return total;
}
