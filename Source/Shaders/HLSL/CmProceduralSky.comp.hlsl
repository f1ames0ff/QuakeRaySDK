// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/physical_sky.comp from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
// which is distributed under the terms of the GNU General Public License
// version 2.  It has been adapted to the renderer interface of this project.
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

#include "CosmicSkyCommon.hlsli"

struct Params_BT
{
    float4 faceBasis[18];       // 6 faces * (right, up, forward)
    float4 sunDirection;        // xyz = normalized direction TOWARD the sun, w = sun visible/active
    float4 skyColor;            // rgb = atmosphere tint (rt_sky_color), w > 0.5 enables AAA atmosphere/night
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

struct ProceduralSkyPush_BT
{
    uint faceOffset;
};

[[vk::push_constant]] ConstantBuffer<ProceduralSkyPush_BT> push;
[[vk::binding(1, 0)]] ConstantBuffer<Params_BT> params;

[[vk::binding(0, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> cubemapOut;
[[vk::binding(2, 0), vk::image_format("rgba16f")]] RWTexture2DArray<float4> envCubemapOut;
[[vk::binding(3, 0)]] TextureCube<float4> cloudCubemap;
[[vk::binding(4, 0)]] SamplerState cloudCubemap_Sampler;
[[vk::binding(5, 0)]] TextureCube<float4> atmoSkyCubemap;
[[vk::binding(6, 0)]] TextureCube<float4> atmoTransCubemap;
[[vk::binding(7, 0)]] ConstantBuffer<CosmicSkyParams_BT> cosmicParams;
[[vk::binding(8, 0)]] TextureCube<float4> cosmicCubemap;
[[vk::binding(9, 0)]] Texture3D<float4> cloudShapeNoiseTex;
[[vk::binding(10, 0)]] Texture3D<float4> cloudDetailNoiseTex;
[[vk::binding(11, 0)]] SamplerState cloudNoiseSampler;
[[vk::binding(12, 0)]] Texture2D<float4> cloudWeatherTex;

#include "CloudLayer.hlsli"
#include "AtmosphereCommon.hlsli"
#include "ProceduralCelestial.hlsli"

static const float CLOUD_READ_SPREAD = 1.85;
static const float SUN_DISC_CLOUD_HIDE = 4.0;

[numthreads(16, 16, 1)]
void main(uint3 dispatchThreadID : SV_DispatchThreadID)
{
    int3 ipos = int3(dispatchThreadID);

    uint sizeX, sizeY, sizeZ;
    cubemapOut.GetDimensions(sizeX, sizeY, sizeZ);
    int2 size = int2(sizeX, sizeY);

    int face = ipos.z + int(push.faceOffset);
    if (ipos.x >= size.x || ipos.y >= size.y || face >= 6)
    {
        return;
    }

    int3 outPos = int3(ipos.xy, face);
    float3 right   = params.faceBasis[face * 3 + 0].xyz;
    float3 up      = params.faceBasis[face * 3 + 1].xyz;
    float3 forward = params.faceBasis[face * 3 + 2].xyz;

    float2 ndc = (float2(ipos.xy) + (float2)0.5) / (float2)size * 2.0 - 1.0;
    float3 dir = normalize(ndc.x * right + (-ndc.y) * up + forward);

    float3 sunDir = dot(params.sunDirection.xyz, params.sunDirection.xyz) > 1.0e-8
        ? normalize(params.sunDirection.xyz)
        : float3(0.0, 0.0, 1.0);
    float3 skyColor     = max(params.skyColor.xyz, (float3)0.0);
    bool  aaaMode       = params.skyColor.w > 0.5;
    float sunAmount     = params.sunDirection.w;
    float sunAngRad     = max(params.skyParams.w, 0.0);
    float multiplier    = params.skyParams.x;
    float cloudOpacity  = clamp(params.skyParams.y, 0.0, 1.0);
    float sunIntensity  = params.skyParams.z;

    bool cloudsOn = params.cloudParams.w > 0.5 && cloudOpacity > 0.0;

    float4 cloud = float4(0.0, 0.0, 0.0, 1.0);
    if (cloudsOn)
    {
        uint layerWidth, layerHeight, layerMipLevels;
        cloudCubemap.GetDimensions(0, layerWidth, layerHeight, layerMipLevels);
        float2 offset = (0.5 / float2(layerWidth, layerHeight)) * CLOUD_READ_SPREAD;
        float4 c00 = cloudCubemap.SampleLevel(cloudCubemap_Sampler, dir - right * offset.x - up * offset.y, 0.0);
        float4 c10 = cloudCubemap.SampleLevel(cloudCubemap_Sampler, dir + right * offset.x - up * offset.y, 0.0);
        float4 c01 = cloudCubemap.SampleLevel(cloudCubemap_Sampler, dir - right * offset.x + up * offset.y, 0.0);
        float4 c11 = cloudCubemap.SampleLevel(cloudCubemap_Sampler, dir + right * offset.x + up * offset.y, 0.0);
        cloud = (c00 + c10 + c01 + c11) * 0.25;
    }

    float texelFootprint = 1.0 / float(max(size.x, size.y));
    float disc = evalProceduralSunDiscMask(dir, sunDir, sunAngRad, sunAmount, texelFootprint);
    float cosAng = cos(sunAngRad + 4.0 * texelFootprint);

    float3 moonDir = dot(params.moonDirection.xyz, params.moonDirection.xyz) > 1.0e-8
        ? normalize(params.moonDirection.xyz)
        : -sunDir;
    float moonAngRad = max(params.moonDirection.w, 0.0);
    float moonPhaseScale = params.moonParams.w >= 0.0
        ? lerp(0.18, 1.0, clamp(params.moonParams.w, 0.0, 1.0))
        : lerp(0.18, 1.0, clamp(0.5 + 0.5 * dot(-sunDir, moonDir), 0.0, 1.0));
    float3 moonAtmoColor = max(params.moonParams.xyz, (float3)0.0) * moonPhaseScale;
    bool moonActive = moonAngRad > 0.0 && max(moonAtmoColor.r, max(moonAtmoColor.g, moonAtmoColor.b)) > 1.0e-5;

    float nearSunAng = min(max(sunAngRad * 3.0, 0.06), 0.35);
    float nearSunCos = cos(nearSunAng);
    float nearMoonAng = min(moonAngRad + 0.035, 1.2);
    float nearMoonCos = cos(nearMoonAng);
    bool nearSun = sunAmount > 0.0 && sunAngRad > 0.0 && dot(dir, sunDir) > nearSunCos;
    bool nearMoon = moonActive && moonDir.z > -0.10 && dot(dir, moonDir) > nearMoonCos;

    float cloudTransmittance = cloud.a;
    float discTransmittance = 1.0;

    if (cloudsOn)
    {
        if (aaaMode && params.cloudLayer.x > 0.0 && params.cloudLayer.y > 0.0)
        {
            if (dir.z > 0.0 && (nearSun || nearMoon))
            {
                CloudLayer layer;
                layer.altitude  = max(params.cloudLayer.x, 0.025);
                layer.thickness = max(params.cloudLayer.y, 0.025);
                layer.coverage  = clamp(params.cloudParams.x, 0.0, 1.0);
                layer.density   = max(params.cloudParams.y, 0.0);
                layer.detail    = clamp(params.cloudAnchor.w, 0.0, 1.0);
                layer.speed     = params.cloudParams.z;
                layer.time      = params.cloudColor.w;
                cloudApplyShapeParams(layer, params.cloudShape);
                cloudPrepareLayer(layer);

                float exactT = cloudLineOfSightTransmittance3D(
                    layer, params.cloudAnchor.xyz, dir,
                    cloudShapeNoiseTex, cloudDetailNoiseTex, cloudWeatherTex, cloudNoiseSampler);
                discTransmittance = lerp(1.0, exactT, cloudOpacity);
            }
            else
            {
                discTransmittance = cloud.a;
            }
        }
        else
        {
            float layerTransmittance = cloudOpacity > 0.0
                ? clamp(1.0 - (1.0 - cloud.a) / cloudOpacity, 0.0, 1.0)
                : 1.0;
            discTransmittance = lerp(1.0, pow(layerTransmittance, SUN_DISC_CLOUD_HIDE), cloudOpacity);
        }
    }

    float cloudShare = 1.0;
    if (sunAmount > 0.0 && sunIntensity > 0.0 && sunAngRad > 0.0)
    {
        float motionCosAng = cos(sunAngRad + 8.0 * texelFootprint);
        cloudShare = 1.0 - smoothstep(motionCosAng, cosAng, dot(dir, sunDir));
    }

    float3 sunTint = params.sunDiscColor.xyz;
    const float sunPeak = max(max(sunTint.r, sunTint.g), sunTint.b);
    const float sunWhite = smoothstep(1.0, 4.0, sunPeak);
    sunTint = lerp(sunTint, (float3)sunPeak, sunWhite * 0.9);

    float3 cloudRadiance = max(cloud.rgb, (float3)0.0);

    if (!aaaMode)
    {
        cloudRadiance = cloudRadiance / (1.0 + cloudRadiance);
        float3 visible = skyColor * cloud.a + sunTint * sunIntensity * disc * discTransmittance + cloudRadiance;
        cubemapOut[outPos] = float4(visible * multiplier, cloudShare);

        bool inLegacySunCone = sunAmount > 0.0 && sunIntensity > 0.0 && sunAngRad > 0.0 && dot(dir, sunDir) > cosAng;
        float legacyEnvAlpha = cloudsOn ? (inLegacySunCone ? discTransmittance : cloud.a) : 1.0;
        float3 env = skyColor * cloud.a + cloud.rgb;
        envCubemapOut[outPos] = float4(env * multiplier, legacyEnvAlpha);
        return;
    }

    AtmosphereConfig atmo = makeAtmosphereConfig(skyColor, params.atmosphereParams.xyz);
    float atmoScale = saturate(1.0 - cosmicParams.cosmicPrimary.w);
    float4 atmoSkySample = atmoSkyCubemap.SampleLevel(cloudCubemap_Sampler, dir, 0.0);
    float3 skyAtmo = atmoSkySample.rgb * atmoScale;
    float skyLuma = atmoSkySample.a * atmoScale;
    float3 rawViewTrans = saturate(atmoTransCubemap.SampleLevel(cloudCubemap_Sampler, dir, 0.0).rgb);
    float3 viewTrans = lerp((float3)1.0, rawViewTrans, atmoScale);

    bool hasCosmic = cosmicParams.cosmicConfig.x > 0.5 && cosmicParams.cosmicConfig.y > 0.0;
    float3 cosmicRgb = hasCosmic
        ? max(cosmicCubemap.SampleLevel(cloudCubemap_Sampler, dir, 0.0).rgb, (float3)0.0)
        : (float3)0.0;

    float4 cirrus = float4(0.0, 0.0, 0.0, 1.0);
    bool cirrusOn = cosmicParams.cirrusParams.x > 0.5 && cosmicParams.cirrusParams.z > 0.0;
    if (cirrusOn)
    {
        float3 sunTransCirrus = lerp(
            (float3)1.0,
            evalSunTransmittanceAtAltitude(cosmicParams.cirrusParams.w, sunDir, atmo),
            atmoScale);
        float3 cirrusSunLight = (sunAmount > 0.0)
            ? max(params.sunTint.xyz, (float3)0.0) * max(params.sunTint.w, 0.0) *
              sunTransCirrus * smoothstep(-0.04, 0.10, sunDir.z)
            : (float3)0.0;
        float3 cirrusMoonLight = moonActive ? moonAtmoColor * 0.08 : (float3)0.0;
        float3 cosmicAmbient = hasCosmic
            ? max(cosmicCubemap.SampleLevel(cloudCubemap_Sampler, dir, 9.0).rgb, (float3)0.0)
            : (float3)0.0;
        float3 cirrusAmbient = max(skyAtmo + cosmicAmbient * viewTrans, (float3)0.02) * 0.45;
        cirrus = evalCirrusCloudLayer(
            dir, params.cloudAnchor.xy,
            cosmicParams.cirrusMotion.y, cosmicParams.cirrusMotion.x,
            cosmicParams.cirrusParams.w, cosmicParams.cirrusParams.y, cosmicParams.cirrusParams.z,
            sunDir, cirrusSunLight, moonDir, cirrusMoonLight, cirrusAmbient,
            cloudShapeNoiseTex, cloudNoiseSampler);
    }

    float3 totalCloudRadiance = cloudRadiance + cirrus.rgb * cloudTransmittance;
    float totalCloudTrans = cloudTransmittance * cirrus.a;
    float totalDiscTrans = discTransmittance * cirrus.a;

    float3 moonRadiance = (float3)0.0;
    float moonMask = 0.0;
    float cosMoonBound = cos(min(max(moonAngRad * 3.8, moonAngRad + 0.06), 1.25));
    if (moonActive && moonDir.z > -0.10 && dot(dir, moonDir) >= cosMoonBound)
    {
        float3 moonTrans = lerp((float3)1.0, evalCelestialDiscAtmoTransmittance(moonDir.z, atmo), atmoScale);
        float3 moonLitScale = max(params.moonParams.xyz, (float3)0.0) * moonTrans;
        evalProceduralMoon(dir, moonDir, moonAngRad, cosMoonBound, moonLitScale,
                           params.moonParams.w, sunDir, texelFootprint, moonRadiance, moonMask);
    }
    moonRadiance *= lerp(totalCloudTrans, totalDiscTrans, moonMask);

    if (moonActive && moonDir.z > -0.10 && moonAngRad > 0.0)
    {
        float cosMoonAng = cos(moonAngRad + 4.0 * texelFootprint);
        float motionCosMoon = cos(moonAngRad + 8.0 * texelFootprint);
        float moonShare = 1.0 - smoothstep(motionCosMoon, cosMoonAng, dot(dir, moonDir));
        cloudShare = min(cloudShare, moonShare);
    }

    float3 planetRadiance = (float3)0.0;
    float planetAlpha = 0.0;
    if (cosmicParams.cirrusMotion.w > 0.5)
    {
        evalProceduralPlanetSystem(
            dir, sunDir, int(cosmicParams.cirrusMotion.w + 0.5),
            cosmicParams.planetDirRadius, cosmicParams.planetAlbedoSeed,
            cosmicParams.planetAtmo, cosmicParams.planetRingNormalInner,
            cosmicParams.planetRingColorOuter, cosmicParams.planetMeta,
            1.5707963 * texelFootprint, planetRadiance, planetAlpha);
        planetRadiance *= (1.0 - moonMask);
        cloudShare = min(cloudShare, 1.0 - planetAlpha * 0.5);
    }

    float bodyOcclude = saturate(1.0 - (1.0 - planetAlpha) * (1.0 - moonMask));
    float behindBodies = saturate(1.0 - bodyOcclude);
    float sunBodyTrans = behindBodies * behindBodies * behindBodies;

    float3 sunDisc = (float3)0.0;
    float sunDiscMask = 0.0;
    if (disc > 0.0)
    {
        float sunHorizon = lerp(1.0, smoothstep(-0.022, 0.006, dir.z), atmoScale);
        float3 sunTrans = lerp((float3)1.0, evalCelestialDiscAtmoTransmittance(sunDir.z, atmo), atmoScale);
        float sunCloudTrans = evalProceduralSunCloudTransmittance(totalDiscTrans);
        sunDiscMask = disc * sunHorizon;
        sunDisc = sunTint * sunIntensity * sunDiscMask * sunTrans * sunCloudTrans * sunBodyTrans;
    }

    float twilightCutoff = saturate((0.28 - skyLuma) * 25.0);
    float starVis = (params.starParams.x > 0.5 && params.starParams.y > 0.0 &&
                     params.starParams.z > 0.0 && skyLuma < 0.28)
        ? exp(-skyLuma * 24.0) * twilightCutoff * params.starParams.z
        : 0.0;
    float3 stars = evalProceduralStarfield(dir, starVis, params.starParams.y,
                                           params.atmosphereParams.w, params.starParams.w,
                                           1.5707963 * texelFootprint);
    float starCloudTrans = evalProceduralStarCloudTransmittance(totalCloudTrans);
    stars *= viewTrans * behindBodies * (1.0 - sunDiscMask) * starCloudTrans;

    float3 cosmicOccluded = cosmicRgb * behindBodies;
    float3 visibleSky = skyAtmo + (cosmicOccluded + planetRadiance) * viewTrans;
    float3 visible = visibleSky * totalCloudTrans + stars + sunDisc + moonRadiance + totalCloudRadiance;
    cubemapOut[outPos] = float4(max(visible, (float3)0.0) * multiplier, cloudShare);

    // Keep sharp stars, sun disc, moon disc and planets out of the blurred IBL cubemap to avoid
    // GI fireflies while preserving cosmic backdrop & cirrus glow for colored bounce lighting.
    float discTransBlend = 0.0;
    if (nearSun)
    {
        float sunInner = cos(min(sunAngRad + 0.006, nearSunAng * 0.9));
        float sunOuter = cos(min(sunAngRad + 0.025, nearSunAng));
        discTransBlend = max(discTransBlend, smoothstep(sunOuter, sunInner, dot(dir, sunDir)));
    }
    if (nearMoon)
    {
        float moonInner = cos(min(moonAngRad + 0.006, nearMoonAng * 0.9));
        float moonOuter = cos(min(moonAngRad + 0.030, nearMoonAng));
        discTransBlend = max(discTransBlend, smoothstep(moonOuter, moonInner, dot(dir, moonDir)));
    }
    float envAlpha = (cloudsOn || cirrusOn) ? lerp(totalCloudTrans, totalDiscTrans, discTransBlend) : 1.0;
    float3 env = (skyAtmo + cosmicRgb * viewTrans) * totalCloudTrans + totalCloudRadiance;
    envCubemapOut[outPos] = float4(max(env, (float3)0.0) * multiplier, envAlpha);
}
