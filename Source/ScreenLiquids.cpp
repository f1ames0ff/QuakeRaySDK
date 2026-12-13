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

#include <algorithm>
#include <cmath>

namespace qray
{

namespace
{

constexpr float kAspectMin = 0.5f;
constexpr float kAspectMax = 4.0f;
constexpr float kDefaultAspect = 16.0f / 9.0f;
constexpr uint32_t kDefaultRngSeed = 0x9E3779B9u;

float ClampFinite(float v, float lo, float hi, float fallback)
{
    return std::isfinite(v) ? std::clamp(v, lo, hi) : fallback;
}

float ResolvePositiveClamped(float v, float lo, float hi, float fallback)
{
    if (!std::isfinite(v) || v <= 0.0f)
    {
        return fallback;
    }
    return std::clamp(v, lo, hi);
}

QrFloat3D ResolveTint(const QrFloat3D &src, const QrFloat3D &fallback)
{
    for (int i = 0; i < 3; ++i)
    {
        if (!std::isfinite(src.data[i]))
        {
            return fallback;
        }
    }
    if (src.data[0] <= 0.0f && src.data[1] <= 0.0f && src.data[2] <= 0.0f)
    {
        return fallback;
    }
    return { {
        std::clamp(src.data[0], 0.0f, 2.0f),
        std::clamp(src.data[1], 0.0f, 2.0f),
        std::clamp(src.data[2], 0.0f, 2.0f),
    } };
}

ScreenLiquids::Media MapCameraMedia(QrMediaType cameraMedia)
{
    if (cameraMedia == QR_MEDIA_TYPE_WATER)
    {
        return ScreenLiquids::Media::Water;
    }
    if (cameraMedia == QR_MEDIA_TYPE_ACID)
    {
        return ScreenLiquids::Media::Slime;
    }
    return ScreenLiquids::Media::None;
}

void DecayTimer(float &timer, float dt)
{
    if (timer <= 0.0f)
    {
        return;
    }
    timer = std::max(0.0f, timer - dt);
}

template<typename ChannelT>
void ClearChannel(ChannelT &ch)
{
    ch.wetness = 0.0f;
    ch.flowElapsed = 0.0f;
    ch.duration = 0.0f;
}

template<typename ChannelT>
void TriggerChannel(ChannelT &ch, float duration)
{
    ch.wetness = 1.0f;
    ch.flowElapsed = 0.0f;
    ch.duration = std::clamp(duration, 0.25f, 24.0f);
}

template<typename ChannelT>
void StepChannel(ChannelT &ch, float dt)
{
    if (ch.wetness <= 0.0f)
    {
        return;
    }
    if (ch.duration <= 1e-4f)
    {
        ClearChannel(ch);
        return;
    }
    ch.flowElapsed += dt;
    if (ch.flowElapsed >= ch.duration)
    {
        ClearChannel(ch);
        return;
    }
    // Keep 1.0 wetness until the shader completes draining droplets past the bottom edge.
    ch.wetness = 1.0f;
}

void ResolveSpawnCounts(int count,
                        float cleanDensity,
                        uint32_t defaultMax,
                        uint32_t &outMax,
                        int &outScaled)
{
    const int maxActive = std::clamp(static_cast<int>(std::lround(float(defaultMax) * cleanDensity)), 4, 24);
    const int scaled = (count == 1) ? 1 : static_cast<int>(std::lround(float(count) * cleanDensity));
    outMax = static_cast<uint32_t>(maxActive);
    outScaled = std::clamp(scaled, 1, maxActive);
}

float PickEdgeSide(uint32_t orderIdx, float r0, bool uniformSide)
{
    if (uniformSide)
    {
        return (r0 < 0.5f) ? -1.0f : 1.0f;
    }
    if ((orderIdx & 1u) == 0u)
    {
        return (r0 < 0.80f) ? 1.0f : -1.0f;
    }
    return (r0 < 0.80f) ? -1.0f : 1.0f;
}

void UpdateAxisInterval(float p0, float g, float halfExtent, float &tMin, float &tMax)
{
    if (std::fabs(g) > 1e-5f)
    {
        const float a = (-halfExtent - p0) / g;
        const float b = (halfExtent - p0) / g;
        tMin = std::min(a, b);
        tMax = std::max(a, b);
        return;
    }
    if (std::fabs(p0) > halfExtent)
    {
        tMin = 1e9f;
        tMax = -1e9f;
        return;
    }
    tMin = -1e9f;
    tMax = 1e9f;
}

bool IsDropEnabled(QrScreenLiquidDropKind kind, bool bloodEnabled, bool acidEnabled)
{
    if (kind == QR_SCREEN_LIQUID_DROP_BLOOD)
    {
        return bloodEnabled;
    }
    if (kind == QR_SCREEN_LIQUID_DROP_ACID)
    {
        return acidEnabled;
    }
    return true;
}

float BaseTrailForKind(QrScreenLiquidDropKind kind)
{
    return (kind == QR_SCREEN_LIQUID_DROP_BLOOD) ? 0.08f : 0.05f;
}

} // namespace

void ScreenLiquids::ComputeScreenGravityFromInvView(const float invView[16],
                                                    const float worldUp[3],
                                                    float &outGravX,
                                                    float &outGravY)
{
    outGravX = 0.0f;
    outGravY = 1.0f;
    if (invView == nullptr || worldUp == nullptr)
    {
        return;
    }

    const float rx = invView[0];
    const float ry = invView[1];
    const float rz = invView[2];
    const float ux = invView[4];
    const float uy = invView[5];
    const float uz = invView[6];
    const float wx = worldUp[0];
    const float wy = worldUp[1];
    const float wz = worldUp[2];

    if (!std::isfinite(rx) || !std::isfinite(ry) || !std::isfinite(rz) ||
        !std::isfinite(ux) || !std::isfinite(uy) || !std::isfinite(uz) ||
        !std::isfinite(wx) || !std::isfinite(wy) || !std::isfinite(wz))
    {
        return;
    }

    const float rLenSq = rx * rx + ry * ry + rz * rz;
    const float uLenSq = ux * ux + uy * uy + uz * uz;
    const float wLenSq = wx * wx + wy * wy + wz * wz;
    if (rLenSq <= 1e-6f || uLenSq <= 1e-6f || wLenSq <= 1e-6f)
    {
        return;
    }

    const float invRLen = 1.0f / std::sqrt(rLenSq);
    const float invULen = 1.0f / std::sqrt(uLenSq);
    const float invWLen = 1.0f / std::sqrt(wLenSq);
    const float dotR = (wx * invWLen) * (rx * invRLen) + (wy * invWLen) * (ry * invRLen) + (wz * invWLen) * (rz * invRLen);
    const float dotU = (wx * invWLen) * (ux * invULen) + (wy * invWLen) * (uy * invULen) + (wz * invWLen) * (uz * invULen);
    outGravX = -dotR;
    outGravY = dotU;
}

void ScreenLiquids::Reset()
{
    ClearChannel(water);
    ClearChannel(acidEmerge);
    dropCount = 0u;
    prevMedia = Media::None;
    acidSuppressBloodTimer = 0.0f;
    bloodSplashCooldown = 0.0f;
    acidSplashCooldown = 0.0f;
    flowDirX = 0.0f;
    flowDirY = 1.0f;
    aspect = kDefaultAspect;
    rngState = kDefaultRngSeed;
    hasPrevTime = false;
    prevTime = 0.0;
    pendingSplashCount = 0u;
    pendingEmergeCount = 0u;
}

void ScreenLiquids::QueueSplash(const QrScreenLiquidSplashInfo &info)
{
    if (info.count == 0u)
    {
        return;
    }
    if (info.kind == QR_SCREEN_LIQUID_DROP_ACID)
    {
        acidSuppressBloodTimer = std::max(acidSuppressBloodTimer, kAcidSuppressBloodWindow);
    }
    if (pendingSplashCount < kMaxPendingEvents)
    {
        pendingSplashes[pendingSplashCount++] = info;
    }
}

void ScreenLiquids::QueueEmerge(QrScreenLiquidEmergeKind kind)
{
    if (kind == QR_SCREEN_LIQUID_EMERGE_ACID)
    {
        acidSuppressBloodTimer = std::max(acidSuppressBloodTimer, kAcidSuppressBloodWindow);
    }
    if (pendingEmergeCount < kMaxPendingEvents)
    {
        pendingEmerges[pendingEmergeCount++] = kind;
    }
}

QrScreenLiquidsStatus ScreenLiquids::GetStatus() const
{
    QrScreenLiquidsStatus status{};
    status.waterEmergeActive = (water.wetness > 1e-4f) ? QR_TRUE : QR_FALSE;
    status.acidEmergeActive = (acidEmerge.wetness > 1e-4f) ? QR_TRUE : QR_FALSE;
    status.activeBloodDropCount = CountDrops(QR_SCREEN_LIQUID_DROP_BLOOD);
    status.activeAcidDropCount = CountDrops(QR_SCREEN_LIQUID_DROP_ACID);
    status.acidSuppressingBlood = (acidSuppressBloodTimer > 0.0f) ? QR_TRUE : QR_FALSE;
    return status;
}

float ScreenLiquids::NextRand01()
{
    uint32_t x = rngState;
    if (x == 0u)
    {
        x = 0x6D2B79F5u;
    }
    x ^= x << 13u;
    x ^= x >> 17u;
    x ^= x << 5u;
    rngState = x;
    return float(x & 0x00FFFFFFu) / float(0x01000000u);
}

void ScreenLiquids::EnsureBasis()
{
    if (!std::isfinite(aspect) || aspect < kAspectMin || aspect > kAspectMax)
    {
        aspect = kDefaultAspect;
    }
    if (!std::isfinite(flowDirX) || !std::isfinite(flowDirY) ||
        (flowDirX == 0.0f && flowDirY == 0.0f))
    {
        flowDirX = 0.0f;
        flowDirY = 1.0f;
    }
}

float ScreenLiquids::SetGravity(float gravX,
                                float gravY,
                                float aspectRatio,
                                float dt,
                                bool snap,
                                float *outAngleDelta)
{
    if (outAngleDelta != nullptr)
    {
        *outAngleDelta = 0.0f;
    }

    aspect = (std::isfinite(aspectRatio) && aspectRatio >= kAspectMin && aspectRatio <= kAspectMax)
                 ? aspectRatio
                 : kDefaultAspect;
    EnsureBasis();

    const float gx = std::isfinite(gravX) ? gravX : 0.0f;
    const float gy = std::isfinite(gravY) ? gravY : 1.0f;
    float len = std::sqrt(gx * gx + gy * gy);
    float tx = 0.0f;
    float ty = 1.0f;
    if (len > 1e-3f)
    {
        tx = gx / len;
        ty = gy / len;
    }
    else
    {
        len = 1.0f;
    }

    const float prevX = flowDirX;
    const float prevY = flowDirY;
    if (snap || dt <= 0.0f)
    {
        flowDirX = tx;
        flowDirY = ty;
    }
    else
    {
        const float blend = 1.0f - std::exp(-10.0f * dt);
        const float nx = prevX + (tx - prevX) * blend;
        const float ny = prevY + (ty - prevY) * blend;
        const float nlen = std::sqrt(nx * nx + ny * ny);
        flowDirX = (nlen > 1e-5f) ? (nx / nlen) : tx;
        flowDirY = (nlen > 1e-5f) ? (ny / nlen) : ty;
    }

    if (outAngleDelta != nullptr)
    {
        const float dotv = std::clamp(prevX * flowDirX + prevY * flowDirY, -1.0f, 1.0f);
        *outAngleDelta = std::acos(dotv);
    }
    return std::clamp(len, 0.55f, 1.0f);
}

uint32_t ScreenLiquids::CountDrops(QrScreenLiquidDropKind kind) const
{
    uint32_t count = 0u;
    for (uint32_t i = 0u; i < dropCount && i < kMaxDrops; ++i)
    {
        if (drops[i].kind == kind)
        {
            ++count;
        }
    }
    return count;
}

uint32_t ScreenLiquids::AllocDropSlot()
{
    if (dropCount < kMaxDrops)
    {
        return dropCount++;
    }

    EnsureBasis();
    uint32_t bestIdx = 0u;
    float maxProj = -1e9f;
    for (uint32_t i = 0u; i < kMaxDrops; ++i)
    {
        const float proj = drops[i].x * aspect * flowDirX + drops[i].y * flowDirY;
        if (proj > maxProj)
        {
            maxProj = proj;
            bestIdx = i;
        }
    }
    return bestIdx;
}

uint32_t ScreenLiquids::AllocKindSlot(QrScreenLiquidDropKind kind, uint32_t maxOfKind)
{
    if (CountDrops(kind) < maxOfKind)
    {
        return AllocDropSlot();
    }

    EnsureBasis();
    uint32_t bestIdx = 0u;
    bool found = false;
    float maxProj = -1e9f;
    for (uint32_t i = 0u; i < dropCount && i < kMaxDrops; ++i)
    {
        if (drops[i].kind != kind)
        {
            continue;
        }
        const float proj = drops[i].x * aspect * flowDirX + drops[i].y * flowDirY;
        if (!found || proj > maxProj)
        {
            maxProj = proj;
            bestIdx = i;
            found = true;
        }
    }
    return found ? bestIdx : AllocDropSlot();
}

void ScreenLiquids::ComputeEdgeSpawnPos(float side,
                                        float latNorm,
                                        float insetAlong,
                                        float &outX,
                                        float &outY) const
{
    const float gx = flowDirX;
    const float gy = flowDirY;
    const float rx = gy;
    const float ry = -gx;
    const float halfW = 0.5f * aspect;
    const float halfH = 0.5f;
    const float rightHalf = 0.5f * (std::fabs(gy) * aspect + std::fabs(gx));
    float curLat = latNorm;

    for (int attempt = 0; attempt < 5; ++attempt)
    {
        const float u = side * curLat * 2.0f * rightHalf;
        const float p0x = u * rx;
        const float p0y = u * ry;
        float txMin = 0.0f;
        float txMax = 0.0f;
        float tyMin = 0.0f;
        float tyMax = 0.0f;
        UpdateAxisInterval(p0x, gx, halfW, txMin, txMax);
        UpdateAxisInterval(p0y, gy, halfH, tyMin, tyMax);

        const float tEnter = std::max(txMin, tyMin);
        const float tExit = std::min(txMax, tyMax);
        if (tEnter < tExit - 0.10f || attempt == 4)
        {
            outX = (p0x + (tEnter + insetAlong) * gx) / aspect;
            outY = p0y + (tEnter + insetAlong) * gy;
            return;
        }
        curLat = 0.21f + (curLat - 0.21f) * 0.72f;
    }
}

void ScreenLiquids::TriggerWaterEmerge(float duration)
{
    TriggerChannel(water, duration);
}

void ScreenLiquids::TriggerAcidEmerge(float duration)
{
    acidSuppressBloodTimer = std::max(acidSuppressBloodTimer, kAcidSuppressBloodWindow);
    TriggerChannel(acidEmerge, duration);
}

void ScreenLiquids::AddBloodDrops(int count, float sizeScale, float bloodDuration, float densityScale)
{
    if (count <= 0 || acidSuppressBloodTimer > 0.0f)
    {
        return;
    }

    EnsureBasis();
    const float cleanDur = ClampFinite(bloodDuration, 1.0f, 24.0f, kBloodDefaultDuration);
    const float rawSize = (!std::isfinite(sizeScale) || sizeScale <= 0.0f) ? 1.0f : sizeScale;
    const float cleanSize = std::clamp(rawSize, 0.50f, 1.50f);
    const float cleanDensity = ClampFinite(densityScale, 0.25f, 2.0f, 1.0f);
    const float speedScale = kBloodDefaultDuration / cleanDur;

    uint32_t activeBlood = CountDrops(QR_SCREEN_LIQUID_DROP_BLOOD);
    uint32_t maxBlood = kBloodMaxActiveDefault;
    int scaledCount = 0;
    ResolveSpawnCounts(count, cleanDensity, kBloodMaxActiveDefault, maxBlood, scaledCount);

    for (int i = 0; i < scaledCount; ++i)
    {
        const float prog = std::clamp(float(activeBlood) / 10.0f, 0.0f, 1.0f);
        const float r0 = NextRand01();
        const float r1 = NextRand01();
        const float r2 = NextRand01();
        const float r3 = NextRand01();
        const uint32_t idx = AllocKindSlot(QR_SCREEN_LIQUID_DROP_BLOOD, maxBlood);
        DropState d;

        if (activeBlood == 0u && scaledCount == 1)
        {
            const float side = PickEdgeSide(0u, r0, true);
            const float singleSize = std::clamp(cleanSize, 0.65f, 1.35f);
            ComputeEdgeSpawnPos(side, 0.39f + 0.085f * r1, 0.005f + 0.025f * r2, d.x, d.y);
            d.radius = (0.024f + 0.006f * r3) * singleSize;
            d.maxTrail = 0.78f + 0.24f * r0;
            d.clingDelay = 0.03f + 0.08f * r1;
        }
        else
        {
            const float innerLat = 0.23f + 0.16f * std::pow(1.0f - prog, 1.35f);
            const float side = PickEdgeSide(activeBlood + static_cast<uint32_t>(i), r0, false);
            const float lat = innerLat + (0.48f - innerLat) * (r1 * (1.0f - 0.25f * prog));
            ComputeEdgeSpawnPos(side, lat, 0.005f + 0.040f * r2, d.x, d.y);
            d.radius = ((0.021f + 0.013f * r2) * (1.0f + 0.28f * prog)) * cleanSize;
            d.maxTrail = (0.72f + 0.34f * r3) * (1.0f + 0.10f * prog);
            d.clingDelay = 0.03f + 0.28f * r1;
        }

        d.startY = d.y;
        d.trailLength = 0.08f;
        d.speed = (0.185f + 0.085f * r3) * speedScale;
        d.age = 0.0f;
        d.seed = 3.0f + 190.0f * r0 + 7.13f * float(idx);
        d.surge = 0.0f;
        d.wiggleAmp = 0.14f + 0.10f * r1;
        d.kind = QR_SCREEN_LIQUID_DROP_BLOOD;
        drops[idx] = d;
        if (activeBlood < maxBlood)
        {
            ++activeBlood;
        }
    }
}

void ScreenLiquids::AddBloodDropsPaced(int count,
                                        float sizeScale,
                                        float bloodDuration,
                                        float densityScale,
                                        float cooldownSec)
{
    if (count <= 0 || acidSuppressBloodTimer > 0.0f || bloodSplashCooldown > 0.0f)
    {
        return;
    }
    AddBloodDrops(count, sizeScale, bloodDuration, densityScale);
    bloodSplashCooldown = ClampFinite(cooldownSec, 0.0f, 5.0f, 0.0f);
}

void ScreenLiquids::AddAcidDrops(int count, float hitDuration, float densityScale)
{
    if (count <= 0)
    {
        return;
    }

    EnsureBasis();
    acidSuppressBloodTimer = std::max(acidSuppressBloodTimer, kAcidSuppressBloodWindow);

    const float cleanDur = ClampFinite(hitDuration, 0.25f, 6.0f, kAcidHitDefaultDuration);
    const float cleanDensity = ClampFinite(densityScale, 0.25f, 2.0f, 1.0f);
    const float speedScale = kAcidHitDefaultDuration / cleanDur;

    uint32_t activeAcid = CountDrops(QR_SCREEN_LIQUID_DROP_ACID);
    uint32_t maxAcid = kAcidMaxActiveDefault;
    int scaledCount = 0;
    ResolveSpawnCounts(count, cleanDensity, kAcidMaxActiveDefault, maxAcid, scaledCount);

    for (int i = 0; i < scaledCount; ++i)
    {
        const float prog = std::clamp(float(activeAcid) / 10.0f, 0.0f, 1.0f);
        const float r0 = NextRand01();
        const float r1 = NextRand01();
        const float r2 = NextRand01();
        const float r3 = NextRand01();
        const uint32_t idx = AllocKindSlot(QR_SCREEN_LIQUID_DROP_ACID, maxAcid);
        const float innerLat = 0.23f + 0.14f * std::pow(1.0f - prog, 1.30f);
        const float side = PickEdgeSide(activeAcid + static_cast<uint32_t>(i), r0, scaledCount == 1);
        const float latScale = (scaledCount == 1) ? r1 : (r1 * (1.0f - 0.25f * prog));
        const float lat = innerLat + (0.48f - innerLat) * latScale;
        DropState d;

        ComputeEdgeSpawnPos(side, lat, 0.005f + 0.035f * r2, d.x, d.y);
        d.startY = d.y;
        d.radius = (0.021f + 0.013f * r2) * (1.0f + 0.15f * prog);
        d.maxTrail = 0.65f + 0.30f * r3;
        d.trailLength = 0.08f;
        d.speed = (1.15f + 0.45f * r2) * speedScale;
        d.clingDelay = 0.02f + 0.06f * r1;
        d.age = 0.0f;
        d.seed = 41.0f + 210.0f * r0 + 5.7f * float(idx);
        d.surge = 0.25f;
        d.wiggleAmp = 0.14f + 0.10f * r3;
        d.kind = QR_SCREEN_LIQUID_DROP_ACID;
        drops[idx] = d;
        if (activeAcid < maxAcid)
        {
            ++activeAcid;
        }
    }
}

void ScreenLiquids::AddAcidDropsPaced(int count, float hitDuration, float densityScale, float cooldownSec)
{
    if (count <= 0 || acidSplashCooldown > 0.0f)
    {
        return;
    }
    AddAcidDrops(count, hitDuration, densityScale);
    acidSplashCooldown = ClampFinite(cooldownSec, 0.0f, 5.0f, 0.0f);
}

void ScreenLiquids::StepDrops(float dt,
                              float gravMag,
                              float angleDelta,
                              bool bloodEnabled,
                              bool acidEnabled)
{
    const float gx = flowDirX;
    const float gy = flowDirY;
    const float maxProj = 0.5f * (std::fabs(gx) * aspect + std::fabs(gy));
    const float tailDecay = (angleDelta > 1e-4f) ? std::exp(-angleDelta * 3.5f) : 1.0f;

    uint32_t writeIdx = 0u;
    for (uint32_t i = 0u; i < dropCount && i < kMaxDrops; ++i)
    {
        DropState d = drops[i];
        if (!IsDropEnabled(d.kind, bloodEnabled, acidEnabled))
        {
            continue;
        }

        const float baseTrail = BaseTrailForKind(d.kind);
        if (angleDelta > 1e-4f)
        {
            d.trailLength = std::max(baseTrail, d.trailLength * tailDecay);
        }

        d.age += dt;
        if (d.age <= d.clingDelay)
        {
            d.surge = 0.0f;
            d.trailLength = baseTrail;
        }
        else
        {
            const float slideAge = d.age - d.clingDelay;
            const float cycleRate = 0.72f + 0.32f * (d.seed - std::floor(d.seed));
            const float phase = slideAge * cycleRate + d.seed * 0.17f;
            const float f = phase - std::floor(phase);
            float dSlip = 0.0f;
            if (f > 0.42f && f < 0.92f)
            {
                const float u = (f - 0.42f) / 0.50f;
                dSlip = 6.0f * u * (1.0f - u);
            }
            d.surge = std::clamp(dSlip / 1.5f, 0.0f, 1.0f);
            const float stepDist = d.speed * gravMag * (0.30f + 1.40f * dSlip) * dt;
            d.x += (gx / aspect) * stepDist;
            d.y += gy * stepDist;
            d.trailLength = std::min(d.maxTrail, d.trailLength + stepDist * 0.98f);
        }

        const float tailProj = (d.x * aspect - gx * d.trailLength) * gx + (d.y - gy * d.trailLength) * gy;
        if (tailProj <= maxProj + 0.06f)
        {
            drops[writeIdx++] = d;
        }
    }
    dropCount = writeIdx;
}

float ScreenLiquids::ResolveFrameDt(const FrameInput &input, bool frozen)
{
    if (input.useExplicitDt)
    {
        if (frozen || !std::isfinite(input.explicitDt) || input.explicitDt <= 0.0f)
        {
            return 0.0f;
        }
        return std::min(input.explicitDt, kMaxFrameDt);
    }

    const bool finiteTime = std::isfinite(input.currentTime);
    const double rawDt = (hasPrevTime && finiteTime) ? (input.currentTime - prevTime) : 0.0;
    if (finiteTime)
    {
        prevTime = input.currentTime;
        hasPrevTime = true;
    }

    if (frozen || rawDt <= 0.0 || rawDt > kMaxClockGapSec)
    {
        return 0.0f;
    }
    return std::min(static_cast<float>(rawDt), kMaxFrameDt);
}

void ScreenLiquids::UpdateTimers(float dt)
{
    DecayTimer(acidSuppressBloodTimer, dt);
    DecayTimer(bloodSplashCooldown, dt);
    DecayTimer(acidSplashCooldown, dt);
}

bool ScreenLiquids::HandleSubmerged(Media effectiveMedia, const ResolvedConfig &cfg)
{
    if (effectiveMedia == Media::None)
    {
        return false;
    }

    ClearChannel(water);
    ClearChannel(acidEmerge);
    dropCount = 0u;
    if (effectiveMedia == Media::Slime && cfg.acidEnabled)
    {
        prevMedia = Media::Slime;
    }
    else if (effectiveMedia == Media::Water && cfg.waterEnabled)
    {
        prevMedia = Media::Water;
    }
    else
    {
        prevMedia = Media::None;
    }
    pendingSplashCount = 0u;
    pendingEmergeCount = 0u;
    return true;
}

void ScreenLiquids::HandleAutoEmerge(const ResolvedConfig &cfg)
{
    if (prevMedia == Media::None)
    {
        return;
    }
    if (prevMedia == Media::Water && cfg.waterEnabled)
    {
        TriggerWaterEmerge(cfg.waterDuration);
    }
    else if (prevMedia == Media::Slime && cfg.acidEnabled)
    {
        TriggerAcidEmerge(cfg.acidDuration);
    }
    prevMedia = Media::None;
}

void ScreenLiquids::ProcessPendingEmerges(const ResolvedConfig &cfg)
{
    for (uint32_t i = 0u; i < pendingEmergeCount; ++i)
    {
        if (pendingEmerges[i] == QR_SCREEN_LIQUID_EMERGE_WATER && cfg.waterEnabled)
        {
            TriggerWaterEmerge(cfg.waterDuration);
        }
        else if (pendingEmerges[i] == QR_SCREEN_LIQUID_EMERGE_ACID && cfg.acidEnabled)
        {
            TriggerAcidEmerge(cfg.acidDuration);
        }
    }
    pendingEmergeCount = 0u;
}

void ScreenLiquids::ApplySplashKind(const ResolvedConfig &cfg, QrScreenLiquidDropKind targetKind)
{
    const bool kindEnabled = (targetKind == QR_SCREEN_LIQUID_DROP_ACID) ? cfg.acidEnabled : cfg.bloodEnabled;
    if (!kindEnabled)
    {
        return;
    }

    for (uint32_t i = 0u; i < pendingSplashCount; ++i)
    {
        const QrScreenLiquidSplashInfo &sp = pendingSplashes[i];
        if (sp.kind != targetKind || sp.count == 0u)
        {
            continue;
        }

        uint32_t spawnCount = std::min(sp.count, kMaxDrops);
        if ((sp.flags & QR_SCREEN_LIQUID_SPLASH_ENSURE_MIN_COUNT_BIT) != 0u)
        {
            const uint32_t active = CountDrops(targetKind);
            if (active >= sp.count)
            {
                continue;
            }
            spawnCount = std::min(sp.count - active, kMaxDrops);
        }

        const bool paced = std::isfinite(sp.cooldownSec) && sp.cooldownSec > 0.0f;
        if (targetKind == QR_SCREEN_LIQUID_DROP_ACID)
        {
            if (paced)
            {
                AddAcidDropsPaced(static_cast<int>(spawnCount), cfg.acidHitDuration, cfg.acidDensity, sp.cooldownSec);
            }
            else
            {
                AddAcidDrops(static_cast<int>(spawnCount), cfg.acidHitDuration, cfg.acidDensity);
            }
        }
        else
        {
            if (paced)
            {
                AddBloodDropsPaced(static_cast<int>(spawnCount), sp.sizeScale, cfg.bloodDuration, cfg.bloodDensity, sp.cooldownSec);
            }
            else
            {
                AddBloodDrops(static_cast<int>(spawnCount), sp.sizeScale, cfg.bloodDuration, cfg.bloodDensity);
            }
        }
    }
}

void ScreenLiquids::ProcessPendingSplashes(const ResolvedConfig &cfg)
{
    ApplySplashKind(cfg, QR_SCREEN_LIQUID_DROP_ACID);
    ApplySplashKind(cfg, QR_SCREEN_LIQUID_DROP_BLOOD);
    pendingSplashCount = 0u;
}

void ScreenLiquids::ApplyGpuParticleHits(const ResolvedConfig &cfg, uint32_t bloodHits, uint32_t acidHits)
{
    if (cfg.disableGpuParticleHits)
    {
        return;
    }
    if (acidHits > 0u && cfg.acidEnabled)
    {
        AddAcidDropsPaced(1, cfg.acidHitDuration, cfg.acidDensity, 0.25f);
    }
    if (bloodHits > 0u && cfg.bloodEnabled)
    {
        const int bcnt = (bloodHits >= 10u) ? 2 : 1;
        const float clampedHits = float(std::min(bloodHits - 1u, 5u));
        const float bsize = 0.65f + 0.04f * clampedHits;
        AddBloodDropsPaced(bcnt, bsize, cfg.bloodDuration, cfg.bloodDensity, 0.28f);
    }
}

void ScreenLiquids::BuildOutput(const ResolvedConfig &cfg, FrameOutput &out) const
{
    out = {};
    if (cfg.waterEnabled && water.wetness > 1e-4f)
    {
        out.water.isActive = QR_TRUE;
        out.water.wetness = 1.0f;
        out.water.elapsed = water.flowElapsed;
        out.water.intensity = cfg.waterIntensity;
        out.water.density = cfg.waterDensity;
        out.water.flowSpeed = std::clamp(kWaterDefaultDuration / cfg.waterDuration, 0.10f, 3.0f);
        out.water.tint = cfg.waterTint;
    }

    if (cfg.acidEnabled && acidEmerge.wetness > 1e-4f)
    {
        out.acidEmerge.isActive = QR_TRUE;
        out.acidEmerge.wetness = 1.0f;
        out.acidEmerge.elapsed = acidEmerge.flowElapsed;
        out.acidEmerge.intensity = cfg.acidIntensity;
        out.acidEmerge.density = cfg.acidDensity;
        out.acidEmerge.flowSpeed = std::clamp(kAcidDefaultDuration / cfg.acidDuration, 0.35f, 2.5f);
        out.acidEmerge.tint = cfg.acidTint;
    }

    if (dropCount == 0u)
    {
        return;
    }

    out.screenDrops.isActive = QR_TRUE;
    out.screenDrops.bloodIntensity = cfg.bloodEnabled ? cfg.bloodIntensity : 0.0f;
    out.screenDrops.acidIntensity = cfg.acidEnabled ? cfg.acidIntensity : 0.0f;
    out.screenDrops.bloodTint = cfg.bloodTint;
    out.screenDrops.acidTint = cfg.acidTint;
    out.screenDrops.gravityDirX = flowDirX;
    out.screenDrops.gravityDirY = flowDirY;
    out.screenDrops.dropCount = std::min(dropCount, kMaxDrops);

    for (uint32_t i = 0u; i < out.screenDrops.dropCount; ++i)
    {
        const DropState &src = drops[i];
        QrScreenLiquidDrop &dst = out.screenDrops.drops[i];
        dst.x = src.x;
        dst.y = src.y;
        dst.radius = src.radius;
        dst.trailLength = src.trailLength;
        dst.seed = src.seed;
        dst.surge = src.surge;
        dst.kind = src.kind;
        dst.wiggleAmp = src.wiggleAmp;
    }
}

void ScreenLiquids::StepFrame(const FrameInput &input, FrameOutput &out)
{
    ResolvedConfig cfg;
    cfg.waterEnabled = (input.config.waterEnabled != 0);
    cfg.waterIntensity = ClampFinite(input.config.waterIntensity, 0.0f, 2.0f, 0.0f);
    cfg.waterDuration = ResolvePositiveClamped(input.config.waterDuration, 0.25f, 24.0f, kWaterDefaultDuration);
    cfg.waterDensity = ResolvePositiveClamped(input.config.waterDensity, 0.25f, 2.0f, 1.0f);
    cfg.waterTint = ResolveTint(input.config.waterTint, { { 1.0f, 1.0f, 1.0f } });

    cfg.bloodEnabled = (input.config.bloodEnabled != 0);
    cfg.bloodIntensity = ClampFinite(input.config.bloodIntensity, 0.0f, 2.0f, 0.0f);
    cfg.bloodDuration = ResolvePositiveClamped(input.config.bloodDuration, 1.0f, 24.0f, kBloodDefaultDuration);
    cfg.bloodDensity = ResolvePositiveClamped(input.config.bloodDensity, 0.25f, 2.0f, 1.0f);
    cfg.bloodTint = ResolveTint(input.config.bloodTint, { { 0.85f, 0.032f, 0.018f } });

    cfg.acidEnabled = (input.config.acidEnabled != 0);
    cfg.acidIntensity = ClampFinite(input.config.acidIntensity, 0.0f, 2.0f, 0.0f);
    cfg.acidDuration = ResolvePositiveClamped(input.config.acidDuration, 0.25f, 24.0f, kAcidDefaultDuration);
    cfg.acidHitDuration = ResolvePositiveClamped(input.config.acidHitDuration, 0.25f, 6.0f, kAcidHitDefaultDuration);
    cfg.acidDensity = ResolvePositiveClamped(input.config.acidDensity, 0.25f, 2.0f, 1.0f);
    cfg.acidTint = ResolveTint(input.config.acidTint, { { 0.1946f, 0.2747f, 0.0075f } });

    cfg.frozen = (input.config.flags & QR_SCREEN_LIQUIDS_FROZEN_BIT) != 0u;
    cfg.ignoreCameraMedia = (input.config.flags & QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT) != 0u;
    cfg.disableGpuParticleHits = (input.config.flags & QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT) != 0u;

    const float safeDt = ResolveFrameDt(input, cfg.frozen);
    const Media effectiveMedia = cfg.ignoreCameraMedia ? Media::None : MapCameraMedia(input.cameraMedia);

    bool wantSnapGravity = false;
    if (effectiveMedia == Media::None)
    {
        for (uint32_t i = 0u; i < pendingSplashCount; ++i)
        {
            if ((pendingSplashes[i].flags & QR_SCREEN_LIQUID_SPLASH_SNAP_GRAVITY_BIT) != 0u)
            {
                wantSnapGravity = true;
                break;
            }
        }
    }

    float angleDelta = 0.0f;
    const float gravMag = SetGravity(
        input.gravX, input.gravY, input.aspect, cfg.frozen ? 0.0f : safeDt,
        wantSnapGravity, wantSnapGravity ? nullptr : &angleDelta);

    if (!cfg.frozen)
    {
        UpdateTimers(safeDt);
    }
    if (!cfg.waterEnabled)
    {
        ClearChannel(water);
    }
    if (!cfg.acidEnabled)
    {
        ClearChannel(acidEmerge);
        acidSuppressBloodTimer = 0.0f;
    }

    if (HandleSubmerged(effectiveMedia, cfg))
    {
        out = {};
        return;
    }

    HandleAutoEmerge(cfg);
    ProcessPendingEmerges(cfg);
    ProcessPendingSplashes(cfg);

    if (!cfg.frozen)
    {
        ApplyGpuParticleHits(cfg, input.gpuBloodHits, input.gpuAcidHits);
        if (cfg.waterEnabled)
        {
            StepChannel(water, safeDt);
        }
        if (cfg.acidEnabled)
        {
            StepChannel(acidEmerge, safeDt);
        }
        StepDrops(safeDt, gravMag, angleDelta, cfg.bloodEnabled, cfg.acidEnabled);
    }
    else
    {
        StepDrops(0.0f, gravMag, 0.0f, cfg.bloodEnabled, cfg.acidEnabled);
    }

    BuildOutput(cfg, out);
}

} // namespace qray
