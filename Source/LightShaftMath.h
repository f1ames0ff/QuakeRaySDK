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

#pragma once

#include <algorithm>
#include <cmath>

namespace qray
{

inline constexpr double kLightShaftPi = 3.1415926535897932384626433;
inline constexpr float kLightShaftMinReachMeters = 3.2f;
inline constexpr float kLightShaftAutoMaxReachMeters = 19.2f;
inline constexpr float kLightShaftMinExplicitReachMeters = 0.5f;
inline constexpr float kLightShaftMaxReachMeters = 25.0f;
inline constexpr float kLightShaftMinVolumeFarMeters = 16.0f;
inline constexpr float kLightShaftDefaultVolumeFarMeters = 25.0f;
inline constexpr float kVolumetricSmokeMinVolumeFarMeters = 50.0f;
inline constexpr float kTransparencyFroxelMinNearMeters = 0.05f;
inline constexpr float kTransparencyFroxelMinVolumeFarMeters = 64.0f;
inline constexpr float kLightShaftDefaultFalloff = 1.0f;
inline constexpr float kLightShaftMinFalloff = 0.01f;
inline constexpr float kLightShaftMaxFalloff = 4.0f;
inline constexpr float kLightShaftFalloffCoreMeters = 0.75f;

inline float FroxelSliceToDistance(float t, float nearPlane, float farPlane)
{
    const float n = std::max(nearPlane, kTransparencyFroxelMinNearMeters);
    const float f = std::max(farPlane, n + 0.1f);
    return n * std::pow(f / n, std::clamp(t, 0.0f, 1.0f));
}

inline float FroxelDistanceToSlice(float dist, float nearPlane, float farPlane)
{
    const float n = std::max(nearPlane, kTransparencyFroxelMinNearMeters);
    const float f = std::max(farPlane, n + 0.1f);
    if (!(dist > n))
    {
        return 0.0f;
    }
    if (dist >= f)
    {
        return 1.0f;
    }
    return std::clamp(std::log(dist / n) / std::log(f / n), 0.0f, 1.0f);
}

inline float ResolveVolumetricCameraFar(bool legacyVolumeOn,
                                        float volumetricFar,
                                        float cameraNear,
                                        float cameraFar,
                                        bool lightShaftsRequested,
                                        bool volumetricSmokeRequested = false,
                                        bool transparencyFroxelsRequested = false)
{
    const float safeNear = std::max(cameraNear, 2.5e-5f);
    const bool hasExplicitFar = std::isfinite(volumetricFar) && volumetricFar > safeNear;
    float farTarget = 2.5f;

    if (legacyVolumeOn)
    {
        if (hasExplicitFar)
        {
            farTarget = volumetricFar;
        }
        else if (lightShaftsRequested)
        {
            farTarget = kLightShaftDefaultVolumeFarMeters;
        }
    }
    else if (lightShaftsRequested)
    {
        farTarget = hasExplicitFar
            ? std::max(volumetricFar, kLightShaftMinVolumeFarMeters)
            : kLightShaftDefaultVolumeFarMeters;
    }
    else if (hasExplicitFar)
    {
        farTarget = volumetricFar;
    }

    if (volumetricSmokeRequested)
    {
        farTarget = std::max(farTarget, kVolumetricSmokeMinVolumeFarMeters);
    }

    if (transparencyFroxelsRequested)
    {
        farTarget = std::max(farTarget, kTransparencyFroxelMinVolumeFarMeters);
    }

    const float clampedFar = std::isfinite(cameraFar) ? std::min(cameraFar, farTarget) : farTarget;
    return std::max(safeNear + 0.1f, clampedFar);
}

inline float ShaftPhase(float cosTheta, float asymmetry)
{
    const float k = 1.55f * asymmetry - 0.55f * asymmetry * asymmetry * asymmetry;
    const float denominator = 1.0f + k * cosTheta;
    return (1.0f - k * k) / (4.0f * static_cast<float>(kLightShaftPi) * denominator * denominator);
}

inline float ComputeFluxShaftReach(const float fluxColor[3], float power)
{
    if (fluxColor == nullptr || !std::isfinite(power) || !(power > 0.0f))
    {
        return 0.0f;
    }

    const float maxFlux = std::max(std::max(fluxColor[0], fluxColor[1]), std::max(fluxColor[2], 0.0f));
    if (!std::isfinite(maxFlux) || !(maxFlux > 0.0f))
    {
        return 0.0f;
    }

    const float reach = std::sqrt(maxFlux / (static_cast<float>(kLightShaftPi) * 0.25f));
    return std::clamp(reach, kLightShaftMinReachMeters, kLightShaftAutoMaxReachMeters);
}

inline float ComputeRadianceShaftReach(const float radianceColor[3], float area, float meanEmiss, float power)
{
    if (radianceColor == nullptr || !std::isfinite(power) || !(power > 0.0f))
    {
        return 0.0f;
    }

    const float maxColor = std::max(std::max(radianceColor[0], radianceColor[1]), std::max(radianceColor[2], 0.0f));
    const float safeArea = (std::isfinite(area) && area > 0.0f) ? area : 0.0f;
    const float emiss = (std::isfinite(meanEmiss) && meanEmiss > 0.0f) ? meanEmiss : 1.0f;
    const float maxFlux = maxColor * safeArea * emiss;
    if (!std::isfinite(maxFlux) || !(maxFlux > 0.0f))
    {
        return 0.0f;
    }

    const float reach = std::sqrt(maxFlux / (static_cast<float>(kLightShaftPi) * 0.25f));
    return std::clamp(reach, kLightShaftMinReachMeters, kLightShaftAutoMaxReachMeters);
}

inline float ResolveLightShaftReach(float autoReach, float explicitDistance)
{
    if (std::isfinite(explicitDistance) && explicitDistance > 0.0f)
    {
        return std::clamp(explicitDistance, kLightShaftMinExplicitReachMeters, kLightShaftMaxReachMeters);
    }

    return (std::isfinite(autoReach) && autoReach > 0.0f) ? autoReach : 0.0f;
}

inline float SanitizeLightShaftFalloff(float falloff)
{
    if (!std::isfinite(falloff) || !(falloff > 0.0f))
    {
        return kLightShaftDefaultFalloff;
    }

    return std::clamp(falloff, kLightShaftMinFalloff, kLightShaftMaxFalloff);
}

inline float ShaftDistanceAttenuation(float distance, float reach, float falloff)
{
    if (!std::isfinite(distance) || distance < 0.0f || (reach > 0.0f && distance >= reach))
    {
        return 0.0f;
    }

    const float r2 = kLightShaftFalloffCoreMeters * kLightShaftFalloffCoreMeters;
    const float f = SanitizeLightShaftFalloff(falloff);
    const float radial = std::pow((1.0f + r2) / (distance * distance + r2), 0.5f * f);

    float window = 1.0f;
    if (reach > 0.0f)
    {
        const float ratio = distance / reach;
        const float w = std::clamp(1.0f - ratio * ratio, 0.0f, 1.0f);
        window = w * w;
    }

    return radial * window;
}

inline float ShaftDiskDistanceAttenuation(float distance, float emitterRadius, float reach, float falloff)
{
    if (!std::isfinite(distance) || distance < 0.0f || (reach > 0.0f && distance >= reach))
    {
        return 0.0f;
    }

    const float r2 = kLightShaftFalloffCoreMeters * kLightShaftFalloffCoreMeters;
    const float f = SanitizeLightShaftFalloff(falloff);
    const float safeRadius = (std::isfinite(emitterRadius) && emitterRadius > 0.0f) ? emitterRadius : 0.0f;
    const float d2 = distance * distance + safeRadius * safeRadius;
    const float radial = std::pow((1.0f + r2) / (d2 + r2), 0.5f * f);

    float window = 1.0f;
    if (reach > 0.0f)
    {
        const float ratio = distance / reach;
        const float w = std::clamp(1.0f - ratio * ratio, 0.0f, 1.0f);
        window = w * w;
    }

    return radial * window;
}

inline float SpotDiskConeCos(float axialHeight, float radialDistance, float emitterRadius)
{
    const float rRim = std::max(0.0f, std::fabs(radialDistance) - std::max(emitterRadius, 0.0f));
    const float dAxis = std::sqrt(axialHeight * axialHeight + rRim * rRim);
    if (dAxis <= 1e-6f)
    {
        return axialHeight >= 0.0f ? 1.0f : -1.0f;
    }
    return axialHeight / dAxis;
}

inline bool RectAreaFrustumDistanceAndCos(float axialHeight, float uPerp, float vPerp,
                                          float halfU, float halfV,
                                          float &outDist, float &outCos)
{
    if (!(axialHeight > 1e-4f) || !(halfU > 0.0f) || !(halfV > 0.0f))
    {
        outDist = 0.0f;
        outCos = 0.0f;
        return false;
    }

    const float uClosest = std::clamp(uPerp, -halfU, halfU);
    const float vClosest = std::clamp(vPerp, -halfV, halfV);
    const float du = uPerp - uClosest;
    const float dv = vPerp - vClosest;
    outDist = std::sqrt(axialHeight * axialHeight + du * du + dv * dv);
    outCos = outDist > 1e-6f ? (axialHeight / outDist) : 1.0f;
    return true;
}

inline bool ProjectorFrustumAt(float axialHeight, float radialDistance, float maskRadius,
                               float outerCos, float &outScale, float &outCosApex)
{
    if (!(axialHeight > 1e-4f) || !(maskRadius > 2.5e-6f))
    {
        outScale = 0.0f;
        outCosApex = 0.0f;
        return false;
    }

    const float angleOuter = std::max(std::acos(std::clamp(outerCos, 0.001f, 1.0f)), 1e-3f);
    const float focal = maskRadius / std::tan(angleOuter);
    const float hApex = axialHeight + focal;
    const float apexDist = std::sqrt(hApex * hApex + radialDistance * radialDistance);
    outScale = focal / hApex;
    outCosApex = apexDist > 1e-6f ? (hApex / apexDist) : 1.0f;
    return true;
}

inline float EvaluateCornerMiterDistance(float u1, float u2, float n1n2Dot)
{
    const float c = std::clamp(n1n2Dot, -0.99f, 0.99f);
    if (u2 - c * u1 <= 0.0f)
    {
        return u1;
    }
    if (u1 - c * u2 <= 0.0f)
    {
        return u2;
    }
    const float num = std::max(u1 * u1 + u2 * u2 - 2.0f * c * u1 * u2, 0.0f);
    return std::sqrt(num / std::max(1.0f - c * c, 1.0e-4f));
}

inline void TrackNearestTwoPolygonEdges(float dist,
                                        float nx,
                                        float ny,
                                        float &d1,
                                        float &d2,
                                        float n1[2],
                                        float n2[2])
{
    if (dist < d1)
    {
        d2 = d1;
        n2[0] = n1[0];
        n2[1] = n1[1];
        d1 = dist;
        n1[0] = nx;
        n1[1] = ny;
    }
    else if (dist < d2)
    {
        d2 = dist;
        n2[0] = nx;
        n2[1] = ny;
    }
}

inline float EvaluateProjectedPolygonSoftness(const float (*poly2D)[2],
                                            int verts,
                                            float px,
                                            float py,
                                            float softRatio)
{
    if (poly2D == nullptr || verts < 3)
    {
        return 0.0f;
    }

    float minApothem = 1.0e30f;
    float d1 = 1.0e30f;
    float d2 = 1.0e30f;
    float n1[2] = {};
    float n2[2] = {};

    for (int i = 0; i < verts; i++)
    {
        const float vax = poly2D[i][0];
        const float vay = poly2D[i][1];
        const int next = (i + 1 < verts) ? (i + 1) : 0;
        const float ex = poly2D[next][0] - vax;
        const float ey = poly2D[next][1] - vay;
        const float edgeLen2 = ex * ex + ey * ey;
        if (!(edgeLen2 > 1.0e-12f))
        {
            continue;
        }

        const float invLen = 1.0f / std::sqrt(edgeLen2);
        const float c0 = ex * (-vay) - ey * (-vax);
        const float cP = ex * (py - vay) - ey * (px - vax);
        const float orient = (c0 >= 0.0f) ? 1.0f : -1.0f;
        const float dist = (cP * orient) * invLen;
        if (!(dist > 0.0f))
        {
            return 0.0f;
        }

        minApothem = std::min(minApothem, std::fabs(c0) * invLen);
        TrackNearestTwoPolygonEdges(dist, -ey * (orient * invLen), ex * (orient * invLen),
                                    d1, d2, n1, n2);
    }

    if (!(minApothem < 1.0e20f))
    {
        return 0.0f;
    }

    const float featherWidth = std::clamp(softRatio, 0.0f, 1.0f) * minApothem;
    if (!(featherWidth > 1.0e-6f))
    {
        return 1.0f;
    }

    float borderPenetration = std::max(featherWidth - d1, 0.0f);
    if (d1 < featherWidth && d2 < featherWidth)
    {
        borderPenetration = EvaluateCornerMiterDistance(
            featherWidth - d1, featherWidth - d2, n1[0] * n2[0] + n1[1] * n2[1]);
    }

    const float t = std::clamp(1.0f - borderPenetration / featherWidth, 0.0f, 1.0f);
    const float smooth = t * t * (3.0f - 2.0f * t);
    return smooth * smooth;
}

inline bool EncodeLightShaftCone(float angleInner, float angleOuter, bool isProjector, bool isSpot, float outCone[2])
{
    if (outCone == nullptr)
    {
        return false;
    }

    const float minOuter = static_cast<float>(kLightShaftPi / 180.0);
    float outer = 0.0f;

    if (isSpot)
    {
        if (!std::isfinite(angleOuter) || !(angleOuter > 0.0f))
        {
            return false;
        }
        outer = std::clamp(angleOuter, minOuter, static_cast<float>(kLightShaftPi * 0.99));
    }
    else
    {
        const bool validOuter = std::isfinite(angleOuter) && angleOuter > 0.0f &&
                                angleOuter <= static_cast<float>(kLightShaftPi * 0.5);
        const float fallbackOuter = isProjector
                                        ? static_cast<float>(kLightShaftPi / 3.0)
                                        : static_cast<float>(kLightShaftPi * 0.5);
        outer = validOuter ? std::max(angleOuter, minOuter) : fallbackOuter;
    }

    const float safeInner = (std::isfinite(angleInner) && angleInner >= 0.0f) ? angleInner : 0.0f;
    const float inner = std::min(safeInner, outer * 0.999f);
    outCone[0] = std::cos(inner);
    outCone[1] = std::cos(outer);
    return true;
}

inline float MediumTransmittance(float sigma, float distance)
{
    return std::exp(-std::max(sigma, 0.0f) * std::max(distance, 0.0f));
}

inline float MediumIntegration(float sigma, float distance)
{
    const float s = std::max(sigma, 0.0f);
    const float d = std::max(distance, 0.0f);
    return s > 1e-6f ? (1.0f - std::exp(-s * d)) / s : d;
}

inline float MediumAccumulate(float source, float sigma, float distance, float &transmittance)
{
    const float stepTransmittance = MediumTransmittance(sigma, distance);
    const float inScattering = transmittance * source * MediumIntegration(sigma, distance);
    transmittance *= stepTransmittance;
    return inScattering;
}

inline float EncodeShaftExtinction(float transmittance)
{
    return std::clamp(1.0f - std::clamp(transmittance, 0.0f, 1.0f), 0.0f, 1.0f);
}

inline float DecodeShaftTransmittance(float extinctionAlpha)
{
    return std::clamp(1.0f - std::clamp(extinctionAlpha, 0.0f, 1.0f), 0.0f, 1.0f);
}

}
