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
// Multi-bounce colored AO (Jimenez et al. 2016) and bent-normal cone-intersection
// Specular Occlusion (Lagarde 2014 + Jimenez 2016) helpers for SSDO micro-occlusion.

#ifndef SSDO_MICRO_OCCLUSION_HLSLI_
#define SSDO_MICRO_OCCLUSION_HLSLI_

float3 q2MultiBounceAO(const float vis, const float3 albedo)
{
    const float v = saturate(vis);
    const float3 a = 2.0404 * albedo - 0.3324;
    const float3 b = -4.7951 * albedo + 0.6417;
    const float3 c = 2.7552 * albedo + 0.6903;
    return clamp(max((float3)v, ((v * a + b) * v + c) * v), (float3)0.0, (float3)1.0);
}

float q2SpecularOcclusion(const float NdotV, const float ao, const float roughness,
                          const float3 R, const float3 bentNormal, const float strength)
{
    const float s = saturate(strength);
    if (s <= 1e-4)
    {
        return 1.0;
    }

    const float clampedAo = saturate(ao);
    const float lagardeSo = saturate(
        pow(max(NdotV, 0.0) + clampedAo, exp2(-16.0 * roughness - 1.0)) - 1.0 + clampedAo);

    const float bentLenSq = dot(bentNormal, bentNormal);
    if (bentLenSq < 0.25 || clampedAo >= 0.995)
    {
        return saturate(lerp(1.0, lagardeSo, s));
    }

    const float3 bn = bentNormal * rsqrt(bentLenSq);
    const float thetaO = acos(sqrt(saturate(1.0 - clampedAo)));
    const float thetaR = clamp(max(roughness * roughness, 0.025) * 1.57079632679, 0.035, 1.50796447);
    const float thetaD = acos(clamp(dot(R, bn), -1.0, 1.0));
    const float maxCapRatio = (1.0 - cos(min(thetaO, thetaR))) / max(1.0 - cos(thetaR), 1e-5);
    const float span = max((thetaO + thetaR) - abs(thetaO - thetaR), 1e-4);
    const float overlapT = saturate((thetaO + thetaR - thetaD) / span);
    const float coneIntersection = maxCapRatio * (overlapT * overlapT * (3.0 - 2.0 * overlapT));

    const float rawSo = saturate(lagardeSo * lerp(0.20, 1.0, coneIntersection));
    return saturate(lerp(1.0, rawSo, s));
}

#endif // SSDO_MICRO_OCCLUSION_HLSLI_
