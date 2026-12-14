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

#ifndef QRAY_PROCEDURAL_SKY_MATH_H
#define QRAY_PROCEDURAL_SKY_MATH_H

#include "Generated/ShaderCommonC.h"
#include "RHI/RhiProceduralSkyPass.h"

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstring>

namespace qray
{

static_assert(offsetof(ShGlobalUniform, proceduralSkySunDirRadius) % 16 == 0,
              "proceduralSkySunDirRadius must be 16-byte aligned to match HLSL cbuffer layout");
static_assert(sizeof(ShGlobalUniform) % 16 == 0,
              "ShGlobalUniform size must be a multiple of 16 bytes");

namespace skymath
{

struct Vec3
{
    float x;
    float y;
    float z;
};

struct AtmoConfig
{
    Vec3 rayleighScatter;
    float mieScatter;
    Vec3 rayleighExt;
    float mieExt;
    Vec3 ozoneExt;
    float scatterGain;
    Vec3 tint;
    float density;
};

inline Vec3 operator+(Vec3 a, Vec3 b) { return { a.x + b.x, a.y + b.y, a.z + b.z }; }
inline Vec3 operator-(Vec3 a, Vec3 b) { return { a.x - b.x, a.y - b.y, a.z - b.z }; }
inline Vec3 operator*(Vec3 a, Vec3 b) { return { a.x * b.x, a.y * b.y, a.z * b.z }; }
inline Vec3 operator*(Vec3 a, float s) { return { a.x * s, a.y * s, a.z * s }; }

inline float Dot(Vec3 a, Vec3 b) { return a.x * b.x + a.y * b.y + a.z * b.z; }
inline float Length(Vec3 v) { return std::sqrt(Dot(v, v)); }
inline Vec3 MaxVec(Vec3 a, float s) { return { std::max(a.x, s), std::max(a.y, s), std::max(a.z, s) }; }
inline Vec3 MaxVec(Vec3 a, Vec3 b) { return { std::max(a.x, b.x), std::max(a.y, b.y), std::max(a.z, b.z) }; }
inline float MaxComp(Vec3 v) { return std::max({ v.x, v.y, v.z }); }
inline float Saturate(float v) { return std::clamp(v, 0.0f, 1.0f); }
inline float Lerp(float a, float b, float t) { return a + (b - a) * t; }
inline Vec3 LerpVec(Vec3 a, Vec3 b, float t) { return { Lerp(a.x, b.x, t), Lerp(a.y, b.y, t), Lerp(a.z, b.z, t) }; }
inline Vec3 ExpVec(Vec3 v) { return { std::exp(v.x), std::exp(v.y), std::exp(v.z) }; }

inline float Smoothstep(float edge0, float edge1, float x)
{
    const float t = std::clamp((x - edge0) / (edge1 - edge0), 0.0f, 1.0f);
    return t * t * (3.0f - 2.0f * t);
}

inline Vec3 NormalizeOrFallback(const float v[3], Vec3 fallback)
{
    const Vec3 raw{ v[0], v[1], v[2] };
    const float lenSq = Dot(raw, raw);
    if (lenSq <= 1.0e-8f || !std::isfinite(lenSq))
    {
        return fallback;
    }
    return raw * (1.0f / std::sqrt(lenSq));
}

inline float RaySphereExit(Vec3 ro, Vec3 rd, float radius)
{
    const float b = Dot(ro, rd);
    const float c = Dot(ro, ro) - radius * radius;
    const float disc = b * b - c;
    if (disc < 0.0f)
    {
        return -1.0f;
    }
    return -b + std::sqrt(std::max(disc, 0.0f));
}

inline AtmoConfig MakeAtmosphereConfig(Vec3 linearSkyColor, const float atmoParams[3])
{
    constexpr float kDefaultNorm[3] = { 0.0f, 0.663f, 1.0f };
    const Vec3 skyCol = MaxVec(linearSkyColor, 0.0f);
    const float skyPeak = MaxComp(skyCol);
    const Vec3 skyNorm = skyPeak > 1.0e-5f
        ? skyCol * (1.0f / skyPeak)
        : Vec3{ kDefaultNorm[0], kDefaultNorm[1], kDefaultNorm[2] };

    const float density = std::clamp(atmoParams[0], 0.0f, 4.0f);
    const float mie = std::clamp(atmoParams[1], 0.0f, 4.0f);
    const float ozone = std::clamp(atmoParams[2], 0.0f, 4.0f);

    const Vec3 customScatter =
        MaxVec(LerpVec({ 0.14f, 0.14f, 0.14f }, skyNorm, 0.88f), 0.015f) * 28.0e-6f;
    const Vec3 earthExt{ 5.8e-6f, 12.2e-6f, 30.0e-6f };
    const Vec3 extSpectrum = LerpVec(earthExt, MaxVec(skyNorm, 0.08f) * 26.0e-6f, 0.22f);

    AtmoConfig cfg{};
    cfg.rayleighScatter = customScatter * density;
    cfg.rayleighExt = extSpectrum * density;
    cfg.mieScatter = 4.2e-6f * mie * density;
    cfg.mieExt = 4.7e-6f * mie * density;
    cfg.ozoneExt = Vec3{ 0.65e-6f, 1.88e-6f, 0.085e-6f } * (ozone * density);
    cfg.scatterGain = Saturate(skyPeak) * (density > 0.0f ? 1.0f : 0.0f);
    cfg.tint = skyNorm;
    cfg.density = density;
    return cfg;
}

inline float AtmoHorizonMaskCos(float altitudeMeters, float cosZenith)
{
    constexpr float kPlanetRadius = 6360000.0f;
    const float h = std::max(altitudeMeters, 10.0f);
    const float r = kPlanetRadius + h;
    const float sinDip = -std::sqrt(std::max(h * (2.0f * kPlanetRadius + h), 0.0f)) / r;
    return Smoothstep(sinDip - 0.024f, sinDip + 0.015f, cosZenith);
}

inline Vec3 AtmoOpticalDepth4(Vec3 ro, Vec3 rd, float rayLen)
{
    constexpr float kPlanetRadius = 6360000.0f;
    if (rayLen <= 0.0f)
    {
        return { 0.0f, 0.0f, 0.0f };
    }
    const float stepLen = rayLen * 0.25f;
    Vec3 od{ 0.0f, 0.0f, 0.0f };
    for (int i = 0; i < 4; ++i)
    {
        const Vec3 pos = ro + rd * ((float(i) + 0.5f) * stepLen);
        const float h = std::max(Length(pos) - kPlanetRadius, 0.0f);
        od.x += std::exp(-h / 8000.0f) * stepLen;
        od.y += std::exp(-h / 1200.0f) * stepLen;
        od.z += std::max(0.0f, 1.0f - std::abs(h - 25000.0f) / 15000.0f) * stepLen;
    }
    return od;
}

inline Vec3 EvalLightTransmittance(float altitudeMeters, float cosZenith, const AtmoConfig &cfg)
{
    constexpr float kPlanetRadius = 6360000.0f;
    constexpr float kTopRadius = 6440000.0f;
    const float horizon = AtmoHorizonMaskCos(altitudeMeters, cosZenith);
    if (horizon <= 0.0f)
    {
        return { 0.0f, 0.0f, 0.0f };
    }
    if (cfg.density <= 1.0e-5f)
    {
        return { horizon, horizon, horizon };
    }

    const float h = std::max(altitudeMeters, 10.0f);
    const float r = kPlanetRadius + h;
    const float safeZ = std::max(cosZenith, 0.022f);
    const float safeH = std::sqrt(std::max(0.0f, 1.0f - safeZ * safeZ));
    const Vec3 safeDir{ safeH, 0.0f, safeZ };
    const Vec3 ro{ 0.0f, 0.0f, r };
    const float rayLen = std::max(RaySphereExit(ro, safeDir, kTopRadius), 0.0f);
    const Vec3 od = AtmoOpticalDepth4(ro, safeDir, rayLen);

    const Vec3 tau = cfg.rayleighExt * od.x + Vec3{ cfg.mieExt * od.y, cfg.mieExt * od.y, cfg.mieExt * od.y } +
                     cfg.ozoneExt * od.z;
    const Vec3 directT = ExpVec(tau * -1.0f);
    const float peakT = MaxComp(directT);
    const float grazing = 1.0f - Smoothstep(0.0f, 0.18f, std::max(cosZenith, 0.0f));
    const Vec3 msFloor = MaxVec(directT, peakT * 0.36f);
    return LerpVec(directT, msFloor, grazing * 0.42f) * horizon;
}

// Pure Beer-Lambert extinction matching evalCelestialDiscAtmoTransmittance in HLSL.
inline Vec3 EvalCelestialDiscAtmoTransmittance(float cosZenith, const AtmoConfig &cfg)
{
    constexpr float kPlanetRadius = 6360000.0f;
    constexpr float kTopRadius = 6440000.0f;
    const float horizon = AtmoHorizonMaskCos(10.0f, cosZenith);
    if (horizon <= 0.0f)
    {
        return { 0.0f, 0.0f, 0.0f };
    }
    if (cfg.density <= 1.0e-5f)
    {
        return { horizon, horizon, horizon };
    }

    const float safeZ = std::max(cosZenith, 0.022f);
    const float safeH = std::sqrt(std::max(0.0f, 1.0f - safeZ * safeZ));
    const Vec3 safeDir{ safeH, 0.0f, safeZ };
    const Vec3 ro{ 0.0f, 0.0f, kPlanetRadius + 10.0f };
    const float rayLen = std::max(RaySphereExit(ro, safeDir, kTopRadius), 0.0f);
    const Vec3 od = AtmoOpticalDepth4(ro, safeDir, rayLen);

    const float mieTau = cfg.mieExt * od.y;
    Vec3 tau = cfg.rayleighExt * od.x + Vec3{ mieTau, mieTau, mieTau } + cfg.ozoneExt * od.z;
    const float extraDensity = std::max(cfg.density - 1.0f, 0.0f);
    if (extraDensity > 0.0f)
    {
        const float airmass = od.x / 8000.0f;
        const float extraTerm = extraDensity * (0.55f + extraDensity * 0.42f) * airmass;
        tau = tau * (1.0f + extraDensity * 1.10f) + Vec3{ extraTerm, extraTerm, extraTerm };
    }
    return ExpVec(tau * -1.0f) * horizon;
}

inline float AtmoRayleighPhase(float mu)
{
    constexpr float kPi = 3.14159265359f;
    return (3.0f / (16.0f * kPi)) * (1.0f + mu * mu);
}

inline float AtmoMiePhase(float mu, float g)
{
    constexpr float kPi = 3.14159265359f;
    const float g2 = g * g;
    const float num = 3.0f * (1.0f - g2) * (1.0f + mu * mu);
    const float denom = 8.0f * kPi * (2.0f + g2) * std::pow(std::max(1.0f + g2 - 2.0f * g * mu, 1.0e-4f), 1.5f);
    return num / denom;
}

inline Vec3 AtmoIlluminant(Vec3 tint)
{
    const float peak = std::max(0.25f * tint.x + 0.55f * tint.y + 0.20f * tint.z, MaxComp(tint) * 0.65f);
    return LerpVec({ peak, peak, peak }, tint, 0.42f);
}

struct ZenithAtmoInputs
{
    Vec3 sunDir;
    float sunEnabled;
    Vec3 sunTint;
    Vec3 moonDir;
    float moonEnabled;
    Vec3 moonColor;
};

inline Vec3 EvalZenithAtmo(const ZenithAtmoInputs &in, const AtmoConfig &cfg)
{
    constexpr float kPlanetRadius = 6360000.0f;
    constexpr float kTopRadius = 6440000.0f;
    const Vec3 trueDir{ 0.0f, 0.0f, 1.0f };
    const Vec3 ro{ 0.0f, 0.0f, kPlanetRadius + 10.0f };
    const float rayLen = std::max(RaySphereExit(ro, trueDir, kTopRadius), 0.0f);
    if (cfg.scatterGain <= 1.0e-5f || rayLen <= 0.0f)
    {
        return { 0.0f, 0.0f, 0.0f };
    }

    constexpr int kSteps = 12;
    const float stepLen = rayLen / float(kSteps);
    Vec3 inscatterR{ 0.0f, 0.0f, 0.0f };
    Vec3 inscatterM{ 0.0f, 0.0f, 0.0f };
    Vec3 moonR{ 0.0f, 0.0f, 0.0f };
    Vec3 moonM{ 0.0f, 0.0f, 0.0f };
    Vec3 accumOd{ 0.0f, 0.0f, 0.0f };

    const bool traceSun = in.sunEnabled > 0.5f && in.sunDir.z > -0.26f;
    const bool traceMoon = in.moonEnabled > 0.5f && in.moonDir.z > -0.22f;

    for (int i = 0; i < kSteps; ++i)
    {
        const float zPos = ro.z + (float(i) + 0.5f) * stepLen;
        const float h = std::max(zPos - kPlanetRadius, 0.0f);
        const float dR = std::exp(-h / 8000.0f);
        const float dM = std::exp(-h / 1200.0f);
        const float dO = std::max(0.0f, 1.0f - std::abs(h - 25000.0f) / 15000.0f);
        accumOd = accumOd + Vec3{ dR, dM, dO } * stepLen;

        const Vec3 tau = cfg.rayleighExt * accumOd.x +
                         Vec3{ cfg.mieExt * accumOd.y, cfg.mieExt * accumOd.y, cfg.mieExt * accumOd.y } +
                         cfg.ozoneExt * accumOd.z;
        const Vec3 tView = ExpVec(tau * -1.0f);

        if (traceSun)
        {
            const Vec3 w = tView * EvalLightTransmittance(h, in.sunDir.z, cfg) * stepLen;
            inscatterR = inscatterR + w * dR;
            inscatterM = inscatterM + w * dM;
        }
        if (traceMoon)
        {
            const Vec3 mw = tView * EvalLightTransmittance(h, in.moonDir.z, cfg) * stepLen;
            moonR = moonR + mw * dR;
            moonM = moonM + mw * dM;
        }
    }

    const Vec3 sunIllum = in.sunEnabled > 0.5f ? AtmoIlluminant(in.sunTint) : Vec3{ 0.0f, 0.0f, 0.0f };
    const Vec3 sunDirect = in.sunEnabled > 0.5f ? in.sunTint : Vec3{ 0.0f, 0.0f, 0.0f };
    const Vec3 moonIllum = in.moonEnabled > 0.5f ? in.moonColor : Vec3{ 0.0f, 0.0f, 0.0f };

    const float muSun = in.sunDir.z;
    const float lowSun = 1.0f - Smoothstep(-0.04f, 0.38f, in.sunDir.z);
    const float sunBias = Lerp(1.0f, Lerp(0.16f, 1.35f, Smoothstep(-0.70f, 0.85f, muSun)), lowSun);
    const float twi = in.sunEnabled > 0.5f ? Smoothstep(-0.14f, 0.15f, in.sunDir.z) : 0.0f;
    const Vec3 twiAmb = cfg.rayleighScatter * (8000.0f * 0.15f) * sunIllum *
                        ((0.06f + 0.94f * Smoothstep(-0.08f, 0.30f, in.sunDir.z)) * twi * sunBias);
    const Vec3 scatterSun =
        (inscatterR * cfg.rayleighScatter * AtmoRayleighPhase(muSun) * sunIllum +
         inscatterM * (cfg.mieScatter * AtmoMiePhase(muSun, 0.78f)) * sunDirect) * 14.5f + twiAmb;

    const float muMoon = in.moonDir.z;
    const float moonBias = Lerp(0.18f, 1.0f, Smoothstep(-0.65f, 0.75f, muMoon));
    const Vec3 scatterMoon =
        (moonR * cfg.rayleighScatter * (AtmoRayleighPhase(muMoon) * 0.07f * moonBias) +
         moonM * (cfg.mieScatter * AtmoMiePhase(muMoon, 0.76f) * 0.20f)) * moonIllum;

    const Vec3 airglow = cfg.tint * (0.0012f * Saturate(cfg.density));
    return (scatterSun + scatterMoon + airglow) * cfg.scatterGain;
}

inline void PopulateAaaCelestialUniform(const RhiProceduralSkyPass::Params &p,
                                      Vec3 sunDir,
                                      Vec3 sunTint,
                                      float atmoScale,
                                      float &outZenithLuma,
                                      ShGlobalUniform *u)
{
    const float sunAmount = p.sunDirection[3];
    const float sunAngRad = std::max(p.skyParams[3], 0.0f);
    const float multiplier = p.skyParams[0];
    const float sunIntensity = p.skyParams[2];

    const Vec3 skyTint{ p.skyTint[0], p.skyTint[1], p.skyTint[2] };
    const AtmoConfig cfg = MakeAtmosphereConfig(skyTint, p.atmosphereParams);

    const Vec3 sunTrans = LerpVec({ 1.0f, 1.0f, 1.0f }, EvalCelestialDiscAtmoTransmittance(sunDir.z, cfg), atmoScale);
    const Vec3 sunCol = MaxVec(sunTint * sunTrans * (sunIntensity * sunAmount * multiplier), 0.0f);
    u->proceduralSkySunDirRadius[3] = sunAngRad;
    u->proceduralSkySunColorMode[0] = sunCol.x;
    u->proceduralSkySunColorMode[1] = sunCol.y;
    u->proceduralSkySunColorMode[2] = sunCol.z;
    u->proceduralSkySunColorMode[3] = 1.0f;

    const Vec3 moonDir = NormalizeOrFallback(p.moonDirection, { -sunDir.x, -sunDir.y, -sunDir.z });
    const float moonAngRad = std::max(p.moonDirection[3], 0.0f);
    const float moonPhase = p.moonParams[3];
    const float moonPhaseScale = moonPhase >= 0.0f
        ? Lerp(0.18f, 1.0f, std::clamp(moonPhase, 0.0f, 1.0f))
        : Lerp(0.18f, 1.0f, Saturate(0.5f - 0.5f * Dot(sunDir, moonDir)));
    const Vec3 moonRaw = MaxVec({ p.moonParams[0], p.moonParams[1], p.moonParams[2] }, 0.0f);
    const Vec3 moonAtmo = moonRaw * moonPhaseScale;
    const bool moonActive = moonAngRad > 0.0f && MaxComp(moonAtmo) > 1.0e-5f;
    const float moonAuraOuterAng = std::min(std::max(moonAngRad * 3.8f, moonAngRad + 0.06f), 1.25f);
    const float cosMoonBound = std::cos(moonAuraOuterAng);

    if (moonActive && moonDir.z > -0.10f)
    {
        const Vec3 moonTrans = LerpVec({ 1.0f, 1.0f, 1.0f }, EvalCelestialDiscAtmoTransmittance(moonDir.z, cfg), atmoScale);
        const Vec3 moonLit = moonRaw * moonTrans * multiplier;
        u->proceduralSkyMoonDirRadius[0] = moonDir.x;
        u->proceduralSkyMoonDirRadius[1] = moonDir.y;
        u->proceduralSkyMoonDirRadius[2] = moonDir.z;
        u->proceduralSkyMoonDirRadius[3] = moonAngRad;
        u->proceduralSkyMoonColorPhase[0] = moonLit.x;
        u->proceduralSkyMoonColorPhase[1] = moonLit.y;
        u->proceduralSkyMoonColorPhase[2] = moonLit.z;
        u->proceduralSkyMoonColorPhase[3] = moonPhase;
    }

    const Vec3 directSunTint = MaxVec({ p.sunTint[0], p.sunTint[1], p.sunTint[2] }, 0.0f) * std::max(p.sunTint[3], 0.0f);
    const ZenithAtmoInputs zenithIn{
        sunDir, sunAmount, directSunTint, moonDir, moonActive ? 1.0f : 0.0f, moonAtmo
    };
    const Vec3 zenithSky = MaxVec(EvalZenithAtmo(zenithIn, cfg), 0.0f) * atmoScale;
    const float zenithLuma = 0.2126f * zenithSky.x + 0.7152f * zenithSky.y + 0.0722f * zenithSky.z;
    outZenithLuma = zenithLuma;

    float starIntensity = 0.0f;
    if (p.starParams[0] > 0.5f && p.starParams[1] > 0.0f && p.starParams[2] > 0.0f && zenithLuma <= 0.45f)
    {
        starIntensity = p.starParams[2];
    }
    const float twinkleClock = (starIntensity > 0.002f && (sunDir.z < 0.08f || atmoScale < 0.2f))
        ? p.starParams[3]
        : 0.0f;

    u->proceduralSkyStarParams[0] = starIntensity;
    u->proceduralSkyStarParams[1] = p.starParams[1];
    u->proceduralSkyStarParams[2] = p.atmosphereParams[3];
    u->proceduralSkyStarParams[3] = twinkleClock;

    const float mieTau = cfg.mieExt * 1200.0f;
    const Vec3 tauZenith = (cfg.rayleighExt * 8000.0f + Vec3{ mieTau, mieTau, mieTau } + cfg.ozoneExt * 15000.0f) *
                           atmoScale;
    u->proceduralSkyAtmoExtinction[0] = tauZenith.x;
    u->proceduralSkyAtmoExtinction[1] = tauZenith.y;
    u->proceduralSkyAtmoExtinction[2] = tauZenith.z;
    u->proceduralSkyAtmoExtinction[3] = cosMoonBound;
}

} // namespace skymath

inline void PopulateProceduralSkyCosmicUniform(const RhiProceduralSkyPass::Params &p,
                                               const RhiProceduralSkyPass::CosmicParams &cp,
                                               uint32_t skyType,
                                               bool renderUiOnly,
                                               ShGlobalUniform *u)
{
    if (u == nullptr)
    {
        return;
    }

    std::memset(u->proceduralSkySunDirRadius, 0, sizeof(u->proceduralSkySunDirRadius));
    std::memset(u->proceduralSkySunColorMode, 0, sizeof(u->proceduralSkySunColorMode));
    std::memset(u->proceduralSkyMoonDirRadius, 0, sizeof(u->proceduralSkyMoonDirRadius));
    std::memset(u->proceduralSkyMoonColorPhase, 0, sizeof(u->proceduralSkyMoonColorPhase));
    std::memset(u->proceduralSkyStarParams, 0, sizeof(u->proceduralSkyStarParams));
    std::memset(u->proceduralSkyAtmoExtinction, 0, sizeof(u->proceduralSkyAtmoExtinction));
    std::memset(u->proceduralSkyCosmicMeta, 0, sizeof(u->proceduralSkyCosmicMeta));
    std::memset(u->proceduralPlanetDirRadius, 0, sizeof(u->proceduralPlanetDirRadius));
    std::memset(u->proceduralPlanetAlbedoSeed, 0, sizeof(u->proceduralPlanetAlbedoSeed));
    std::memset(u->proceduralPlanetAtmo, 0, sizeof(u->proceduralPlanetAtmo));
    std::memset(u->proceduralPlanetRingNormalInner, 0, sizeof(u->proceduralPlanetRingNormalInner));
    std::memset(u->proceduralPlanetRingColorOuter, 0, sizeof(u->proceduralPlanetRingColorOuter));
    std::memset(u->proceduralPlanetMeta, 0, sizeof(u->proceduralPlanetMeta));

    if (renderUiOnly || skyType != SKY_TYPE_PROCEDURAL)
    {
        return;
    }

    const skymath::Vec3 sunDir = skymath::NormalizeOrFallback(p.sunDirection, { 0.0f, 0.0f, 1.0f });
    const float sunAmount = p.sunDirection[3];
    const float sunAngRad = std::max(p.skyParams[3], 0.0f);
    const float multiplier = p.skyParams[0];
    const float sunIntensity = p.skyParams[2];
    const bool aaaMode = p.skyTint[3] > 0.5f;

    skymath::Vec3 sunTint{ p.sunDiscColor[0], p.sunDiscColor[1], p.sunDiscColor[2] };
    const float sunPeak = skymath::MaxComp(sunTint);
    const float sunWhite = skymath::Smoothstep(1.0f, 4.0f, sunPeak);
    sunTint = skymath::LerpVec(sunTint, { sunPeak, sunPeak, sunPeak }, sunWhite * 0.9f);

    u->proceduralSkySunDirRadius[0] = sunDir.x;
    u->proceduralSkySunDirRadius[1] = sunDir.y;
    u->proceduralSkySunDirRadius[2] = sunDir.z;
    u->proceduralSkySunDirRadius[3] = sunAngRad;

    const float spaceFactor = skymath::Saturate(cp.cosmicPrimary[3]);
    const float atmoScale = skymath::Saturate(1.0f - spaceFactor);
    float zenithLuma = 0.0f;

    if (!aaaMode)
    {
        const skymath::Vec3 sunCol = skymath::MaxVec(sunTint * (sunIntensity * sunAmount * multiplier), 0.0f);
        u->proceduralSkySunColorMode[0] = sunCol.x;
        u->proceduralSkySunColorMode[1] = sunCol.y;
        u->proceduralSkySunColorMode[2] = sunCol.z;
        u->proceduralSkySunColorMode[3] = 0.0f;
    }
    else
    {
        skymath::PopulateAaaCelestialUniform(p, sunDir, sunTint, atmoScale, zenithLuma, u);
    }

    const bool hasCosmicBackdrop = cp.cosmicConfig[0] > 0.5f && cp.cosmicConfig[1] > 0.0f;
    const float atmoStarSuppress = (!hasCosmicBackdrop && spaceFactor <= 1.0e-4f)
        ? 1.0f
        : skymath::Saturate(atmoScale * skymath::Saturate(zenithLuma * 8.0f));
    const float zenithAtmoLuma = aaaMode ? (zenithLuma * multiplier) : 0.0f;

    u->proceduralSkyCosmicMeta[0] = hasCosmicBackdrop ? cp.cosmicConfig[0] : 0.0f;
    u->proceduralSkyCosmicMeta[1] = atmoStarSuppress;
    u->proceduralSkyCosmicMeta[2] = zenithAtmoLuma;
    u->proceduralSkyCosmicMeta[3] = cp.cirrusMotion[3];

    static_assert(sizeof(u->proceduralPlanetDirRadius) == sizeof(cp.planetDirRadius), "planet array size");
    std::memcpy(u->proceduralPlanetDirRadius, cp.planetDirRadius, sizeof(u->proceduralPlanetDirRadius));
    std::memcpy(u->proceduralPlanetAlbedoSeed, cp.planetAlbedoSeed, sizeof(u->proceduralPlanetAlbedoSeed));
    std::memcpy(u->proceduralPlanetAtmo, cp.planetAtmo, sizeof(u->proceduralPlanetAtmo));
    std::memcpy(u->proceduralPlanetRingNormalInner, cp.planetRingNormalInner, sizeof(u->proceduralPlanetRingNormalInner));
    std::memcpy(u->proceduralPlanetRingColorOuter, cp.planetRingColorOuter, sizeof(u->proceduralPlanetRingColorOuter));
    std::memcpy(u->proceduralPlanetMeta, cp.planetMeta, sizeof(u->proceduralPlanetMeta));
}

inline void PopulateProceduralSkyCelestialUniform(const RhiProceduralSkyPass::Params &p,
                                                uint32_t skyType,
                                                bool renderUiOnly,
                                                ShGlobalUniform *u)
{
    const RhiProceduralSkyPass::CosmicParams emptyCosmic = {};
    PopulateProceduralSkyCosmicUniform(p, emptyCosmic, skyType, renderUiOnly, u);
}

} // namespace qray

#endif
