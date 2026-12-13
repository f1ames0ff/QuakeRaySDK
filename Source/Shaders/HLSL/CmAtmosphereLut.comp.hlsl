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

struct Params_BT
{
    float4 faceBasis[18];       // 6 faces * (right, up, forward)
    float4 sunDirection;        // xyz = normalized direction TOWARD the sun, w = sun visible/active
    float4 skyColor;            // rgb = atmosphere tint, w > 0.5 enables AAA atmosphere/night
    float4 skyParams;           // x = multiplier, y = cloud opacity, z = sun disc intensity, w = sun disc radius (rad)
    float4 cloudColor;          // rgb = cloud albedo, w = cloud time (s)
    float4 cloudParams;         // x = coverage, y = density, z = wind, w = clouds enabled
    float4 sunDiscColor;        // rgb = sun disc color, w unused
    float4 sunTint;             // rgb = sun spectrum tint, w = sun light strength
    float4 moonDirection;       // xyz = direction TOWARD the moon, w = moon angular radius (rad)
    float4 moonParams;          // rgb = moon tint * intensity, w = moon phase (0..1, <0 auto)
    float4 atmosphereParams;    // x = density, y = mie, z = ozone, w = celestial rotation (rad)
    float4 starParams;          // x = stars enabled, y = stars density, z = stars intensity, w = clock (s)
    float4 cloudLayer;          // x = altitude (m), y = thickness (m), z = sun scale, w = sky scale
    float4 cloudAnchor;         // xyz = viewer position (m), w = cloud detail factor
    float4 cloudShape;          // x = scale, y = cloudType, z = silverLining, w = softness
};

[[vk::binding(1, 0)]] ConstantBuffer<Params_BT> params;

[[vk::binding(0, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> atmoSkyOut;
[[vk::binding(2, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> atmoTransOut;

#include "AtmosphereCommon.hlsli"

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    int3 ipos = int3(dispatchThreadID);

    uint sizeX, sizeY, sizeZ;
    atmoSkyOut.GetDimensions(sizeX, sizeY, sizeZ);
    int2 size = int2(sizeX, sizeY);

    if (ipos.x >= size.x || ipos.y >= size.y || ipos.z >= 6)
    {
        return;
    }

    int face = ipos.z;
    float3 right   = params.faceBasis[face * 3 + 0].xyz;
    float3 up      = params.faceBasis[face * 3 + 1].xyz;
    float3 forward = params.faceBasis[face * 3 + 2].xyz;

    float2 ndc = (float2(ipos.xy) + (float2)0.5) / (float2)size * 2.0 - 1.0;
    float3 dir = normalize(ndc.x * right + (-ndc.y) * up + forward);

    float3 sunDir = dot(params.sunDirection.xyz, params.sunDirection.xyz) > 1.0e-8
        ? normalize(params.sunDirection.xyz)
        : float3(0.0, 0.0, 1.0);
    float3 skyColor      = max(params.skyColor.xyz, (float3)0.0);
    float  sunAmount     = params.sunDirection.w;
    float3 directSunTint = max(params.sunTint.xyz, (float3)0.0) * max(params.sunTint.w, 0.0);

    float3 moonDir = dot(params.moonDirection.xyz, params.moonDirection.xyz) > 1.0e-8
        ? normalize(params.moonDirection.xyz)
        : -sunDir;
    float moonAngRad = max(params.moonDirection.w, 0.0);
    float moonPhaseScale = params.moonParams.w >= 0.0
        ? lerp(0.18, 1.0, clamp(params.moonParams.w, 0.0, 1.0))
        : lerp(0.18, 1.0, clamp(0.5 + 0.5 * dot(-sunDir, moonDir), 0.0, 1.0));
    float3 moonAtmoColor = max(params.moonParams.xyz, (float3)0.0) * moonPhaseScale;
    float moonEnabled = moonAngRad > 0.0 && max(moonAtmoColor.r, max(moonAtmoColor.g, moonAtmoColor.b)) > 1.0e-5
        ? 1.0
        : 0.0;

    AtmosphereConfig atmo = makeAtmosphereConfig(skyColor, params.atmosphereParams.xyz);
    float3 viewTrans = (float3)1.0;
    float3 skyAtmo = evalAtmosphereSky(dir, sunDir, sunAmount, directSunTint,
                                       moonDir, moonEnabled, moonAtmoColor,
                                       atmo, viewTrans);

    skyAtmo = max(skyAtmo, (float3)0.0);
    float skyLuma = dot(skyAtmo, float3(0.2126, 0.7152, 0.0722));
    atmoSkyOut[ipos] = float4(skyAtmo, skyLuma);
    atmoTransOut[ipos] = float4(saturate(viewTrans), 1.0);
}
