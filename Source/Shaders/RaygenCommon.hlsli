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

#ifndef RAYGEN_COMMON_HLSLI_
#define RAYGEN_COMMON_HLSLI_


#include "ShaderCommonHLSLFunc.hlsli"
#include "CloudShadowWorld.hlsli"



#if !defined(DESC_SET_TLAS) || \
    !defined(DESC_SET_GLOBAL_UNIFORM) || \
    !defined(DESC_SET_VERTEX_DATA) || \
    !defined(DESC_SET_TEXTURES) || \
    !defined(DESC_SET_RANDOM) || \
    !defined(DESC_SET_LIGHT_SOURCES)
        #error Descriptor set indices must be set!
#endif

#define LIGHT_SAMPLE_METHOD_NONE 0
#define LIGHT_SAMPLE_METHOD_DIRECT 1
#define LIGHT_SAMPLE_METHOD_INDIR 2
#define LIGHT_SAMPLE_METHOD_GRADIENTS 3
#define LIGHT_SAMPLE_METHOD_INITIAL 4
#define LIGHT_SAMPLE_METHOD_VOLUME 5
#if !defined(LIGHT_SAMPLE_METHOD)
    #error Light sampling method must be defined
#endif



#include "Surface.hlsli"
#include "Light.hlsli"
#include "Media.hlsli"
#include "RayCone.hlsli"
#include "TurbWarp.hlsli"
#include "ProceduralCelestial.hlsli"

#define HITINFO_INL_PRIM
    #include "HitInfo.hlsli"
#undef HITINFO_INL_PRIM

#define HITINFO_INL_RFL
    #include "HitInfo.hlsli"
#undef HITINFO_INL_RFL

#define HITINFO_INL_INDIR
    #include "HitInfo.hlsli"
#undef HITINFO_INL_INDIR



[[vk::binding(BINDING_ACCELERATION_STRUCTURE_MAIN, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#ifdef DESC_SET_CUBEMAPS
[[vk::binding(BINDING_CUBEMAPS, DESC_SET_CUBEMAPS)]] TextureCube globalCubemaps[];
[[vk::binding(BINDING_CUBEMAPS_SAMPLER, DESC_SET_CUBEMAPS)]] SamplerState globalCubemaps_Sampler[];
#endif

#ifdef DESC_SET_RENDER_CUBEMAP
[[vk::binding(BINDING_RENDER_CUBEMAP, DESC_SET_RENDER_CUBEMAP)]] TextureCube renderCubemap;
[[vk::binding(BINDING_RENDER_CUBEMAP_SAMPLER, DESC_SET_RENDER_CUBEMAP)]] SamplerState renderCubemap_Sampler;
[[vk::binding(BINDING_RENDER_CUBEMAP_ENV, DESC_SET_RENDER_CUBEMAP)]] TextureCube renderCubemapEnv;
[[vk::binding(BINDING_RENDER_CUBEMAP_ENV_SAMPLER, DESC_SET_RENDER_CUBEMAP)]] SamplerState renderCubemapEnv_Sampler;
#endif

#ifdef DESC_SET_PORTALS
struct PortalInstances_BT
{
    ShPortalInstance g_portals[PORTAL_MAX_COUNT];
};
[[vk::binding(BINDING_PORTAL_INSTANCES, DESC_SET_PORTALS)]] ConstantBuffer<PortalInstances_BT> portalInstances;
#endif





uint getPrimaryVisibilityCullMask()
{
    return globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT | INSTANCE_MASK_FIRST_PERSON;
}

uint getReflectionRefractionCullMask(uint surfInstCustomIndex, uint geometryInstanceFlags, bool isRefraction)
{
    uint world = globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT;

    if( ( geometryInstanceFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER ) != 0 )
    {
        world = world & ( ~INSTANCE_MASK_REFRACT );

        if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0)
        {
            return world;
        }
    }

    if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON;
    }

    return isRefraction ?
        world | INSTANCE_MASK_FIRST_PERSON :
        world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
}

uint getShadowCullMask(uint surfInstCustomIndex)
{
    const uint world = globalUniform.rayCullMaskWorld_Shadow;

    if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON;
    }
    else if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }
    else
    {
        return world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }
}

uint getIndirectIlluminationCullMask(uint surfInstCustomIndex)
{
    const uint world = globalUniform.rayCullMaskWorld;

    if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON;
    }
    else if ((surfInstCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER) != 0)
    {
        return world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }
    else
    {
        return world | INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }
}



uint getAdditionalRayFlags()
{
    return globalUniform.rayCullBackFaces != 0 ? RAY_FLAG_CULL_FRONT_FACING_TRIANGLES : 0;
}



uint q2ClassifyPayloadHit(const ShPayload p)
{
    if (p.instIdAndIndex == UINT32_MAX || p.geomAndPrimIndex == UINT32_MAX)
    {
        return 0u; // True TLAS miss
    }

    int instanceId, instanceCustomIndex;
    unpackInstanceIdAndCustomIndex(p.instIdAndIndex, instanceId, instanceCustomIndex);

    return ((instanceCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0) ? 2u : 1u;
}

bool doesPayloadContainHitInfo(const ShPayload p)
{
    return q2ClassifyPayloadHit(p) == 1u;
}

void resetPayload(inout ShPayload g_payload)
{
    g_payload.baryCoords = (float2)0.0;
    g_payload.instIdAndIndex = UINT32_MAX;
    g_payload.geomAndPrimIndex = UINT32_MAX;
    g_payload.glassTint = (float3)1.0;
    g_payload.glassDistance = globalUniform.rayLength * 2.0;
    g_payload.glassFilter = (float4)0.0;
}

#if !defined(COMPUTE_SHADER_INLINE_RT)
ShPayload tracePrimaryRay(float3 origin, float3 direction)
{
    ShPayload g_payload;
    resetPayload(g_payload);
    g_payload.glassFilter.y = globalUniform.glassBlur != 0u ? 1.0 : 0.0;

    uint cullMask = getPrimaryVisibilityCullMask();

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.TMin = globalUniform.primaryRayMinDist;
    rayDesc.Direction = direction;
    rayDesc.TMax = globalUniform.rayLength;

    TraceRay(
        topLevelAS,
        getAdditionalRayFlags(),
        cullMask,
        0, 0,
        SBT_INDEX_MISS_DEFAULT,
        rayDesc,
        g_payload);

    return g_payload;
}

ShPayload traceReflectionRefractionRayWithMaskEx(float3 origin, float3 direction, uint cullMask, float tMin,
                                             float4 glassFilter, float3 glassTint, float glassDistance)
{
    ShPayload g_payload;
    resetPayload(g_payload);
    g_payload.glassFilter = glassFilter;
    g_payload.glassTint = glassTint;
    g_payload.glassDistance = glassDistance;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.TMin = tMin;
    rayDesc.Direction = direction;
    rayDesc.TMax = globalUniform.rayLength;

    TraceRay(
        topLevelAS,
        getAdditionalRayFlags(),
        cullMask,
        0, 0,
        SBT_INDEX_MISS_DEFAULT,
        rayDesc,
        g_payload);

    return g_payload;
}

ShPayload traceReflectionRefractionRayWithMask(float3 origin, float3 direction, uint cullMask, float tMin)
{
    return traceReflectionRefractionRayWithMaskEx(
        origin, direction, cullMask, tMin, (float4)0.0, (float3)0.0, 0.0);
}

ShPayload traceReflectionRefractionRay(float3 origin, float3 direction, uint surfInstCustomIndex, uint geometryInstanceFlags, bool isRefraction)
{
    const uint cullMask = getReflectionRefractionCullMask(surfInstCustomIndex, geometryInstanceFlags, isRefraction);
    return traceReflectionRefractionRayWithMask(origin, direction, cullMask, 2.5e-5 * globalUniform.sceneUnitsPerHostUnit);
}

ShPayload traceIndirectRay(uint surfInstCustomIndex, float3 surfPosition, float3 bounceDirection)
{
    ShPayload g_payload;
    resetPayload(g_payload);

    uint cullMask = getIndirectIlluminationCullMask(surfInstCustomIndex);

    RayDesc rayDesc;
    rayDesc.Origin = surfPosition;
    rayDesc.TMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    rayDesc.Direction = bounceDirection;
    rayDesc.TMax = globalUniform.rayLength;

    TraceRay(
        topLevelAS,
        RAY_FLAG_NONE,
        cullMask,
        0, 0,
        SBT_INDEX_MISS_DEFAULT,
        rayDesc,
        g_payload);

    return g_payload;
}
#endif



#ifdef DESC_SET_CUBEMAPS
#ifdef DESC_SET_RENDER_CUBEMAP
float3 evalProceduralSkyVisibleRay(float3 direction, float texelFootprint, float envLod)
{
    float4 envSample = renderCubemapEnv.SampleLevel(renderCubemapEnv_Sampler, direction, envLod);
    float3 result = envSample.rgb;
    float envAlpha = saturate(envSample.a);

    float3 sunDir = globalUniform.proceduralSkySunDirRadius.xyz;
    float sunAngRad = globalUniform.proceduralSkySunDirRadius.w;
    float3 sunColor = globalUniform.proceduralSkySunColorMode.rgb;
    bool aaaMode = globalUniform.proceduralSkySunColorMode.w > 0.5;

    float3 moonDir = globalUniform.proceduralSkyMoonDirRadius.xyz;
    float moonRadius = globalUniform.proceduralSkyMoonDirRadius.w;
    float3 moonColor = globalUniform.proceduralSkyMoonColorPhase.rgb;
    float moonPhase = globalUniform.proceduralSkyMoonColorPhase.w;
    float cosMoonBound = globalUniform.proceduralSkyAtmoExtinction.w;

    float effZ = 0.5 * (direction.z + sqrt(direction.z * direction.z + 0.0049));
    float airmass = sqrt(632025.0 * effZ * effZ + 1591.0) - 795.0 * effZ;
    float3 viewTrans = exp(-globalUniform.proceduralSkyAtmoExtinction.xyz * airmass);

    float3 planetRadiance = (float3)0.0;
    float planetAlpha = 0.0;
    if (aaaMode && globalUniform.proceduralSkyCosmicMeta.w > 0.5)
    {
        evalProceduralPlanetSystem(
            direction, sunDir, int(globalUniform.proceduralSkyCosmicMeta.w + 0.5),
            globalUniform.proceduralPlanetDirRadius,
            globalUniform.proceduralPlanetAlbedoSeed,
            globalUniform.proceduralPlanetAtmo,
            globalUniform.proceduralPlanetRingNormalInner,
            globalUniform.proceduralPlanetRingColorOuter,
            globalUniform.proceduralPlanetMeta,
            texelFootprint,
            planetRadiance, planetAlpha);
    }

    float3 moonRadiance = (float3)0.0;
    float moonMask = 0.0;
    if (aaaMode && moonRadius > 0.0)
    {
        evalProceduralMoon(direction, moonDir, moonRadius, cosMoonBound, moonColor,
                           moonPhase, sunDir, texelFootprint, moonRadiance, moonMask);
    }

    float bodyOcclude = saturate(1.0 - (1.0 - planetAlpha) * (1.0 - moonMask));
    float behindBodies = saturate(1.0 - bodyOcclude);
    float sunBodyTrans = behindBodies * behindBodies * behindBodies;

    bool hasCosmic = globalUniform.proceduralSkyCosmicMeta.x > 0.5;
    if (aaaMode && hasCosmic && bodyOcclude > 1.0e-4 && envAlpha > 0.05)
    {
        float envLuma = dot(result, float3(0.2126, 0.7152, 0.0722));
        float muSun = saturate(dot(direction, sunDir));
        float sunMieBoost = (sunAngRad > 0.0) ? (1.0 + 4.0 * pow(muSun, 6.0)) : 1.0;
        float estAtmoLuma = max(globalUniform.proceduralSkyCosmicMeta.z, 0.0) * sunMieBoost * envAlpha;
        float atmoFloor = saturate(estAtmoLuma / max(envLuma, 1.0e-5));
        float clearCloud = envAlpha * envAlpha * envAlpha * envAlpha;
        float cosmicOcclude = 1.0 - bodyOcclude * (1.0 - atmoFloor) * clearCloud;
        result *= cosmicOcclude;
    }

    if (planetAlpha > 1.0e-4)
    {
        result += planetRadiance * ((1.0 - moonMask) * viewTrans * envAlpha * globalUniform.skyColorMultiplier);
    }
    if (aaaMode && moonRadius > 0.0)
    {
        result += moonRadiance * envAlpha;
    }

    float sunDiscMask = 0.0;
    if (sunAngRad > 0.0 && max(sunColor.r, max(sunColor.g, sunColor.b)) > 0.0)
    {
        float disc = evalProceduralSunDiscMask(direction, sunDir, sunAngRad, 1.0, texelFootprint);
        if (disc > 0.0)
        {
            bool hasAtmoExtinction =
                (globalUniform.proceduralSkyAtmoExtinction.x +
                 globalUniform.proceduralSkyAtmoExtinction.y +
                 globalUniform.proceduralSkyAtmoExtinction.z) > 1.0e-5;
            float sunHorizon = (aaaMode && hasAtmoExtinction)
                ? smoothstep(-0.022, 0.006, direction.z)
                : 1.0;
            float sunCloudTrans = aaaMode ? evalProceduralSunCloudTransmittance(envAlpha) : envAlpha;
            sunDiscMask = disc * sunHorizon;
            result += sunColor * (sunDiscMask * sunCloudTrans * sunBodyTrans);
        }
    }

    float starIntensity = globalUniform.proceduralSkyStarParams.x;
    float starCloudTrans = evalProceduralStarCloudTransmittance(envAlpha);
    if (aaaMode && starIntensity > 0.002 && starCloudTrans > 0.001 && direction.z > -0.02)
    {
        float localStarVis = evalProceduralLocalStarVisibility(
            envSample.rgb, envAlpha, globalUniform.skyColorMultiplier, starIntensity,
            globalUniform.proceduralSkyCosmicMeta.y);
        if (localStarVis > 0.002)
        {
            float3 starBase = evalProceduralStarfield(
                direction,
                localStarVis,
                globalUniform.proceduralSkyStarParams.y,
                globalUniform.proceduralSkyStarParams.z,
                globalUniform.proceduralSkyStarParams.w,
                texelFootprint);
            if (max(starBase.r, max(starBase.g, starBase.b)) > 0.0)
            {
                result += starBase * (viewTrans * behindBodies * (1.0 - sunDiscMask) *
                                      starCloudTrans * globalUniform.skyColorMultiplier);
            }
        }
    }

    return result;
}
#endif

float3 getSkyPrimary(float3 direction)
{
    uint skyType = globalUniform.skyType;

#ifdef DESC_SET_RENDER_CUBEMAP
    if (skyType == SKY_TYPE_PROCEDURAL)
    {
        return evalProceduralSkyVisibleRay(direction, 0.00075, 0.0);
    }
    if (skyType == SKY_TYPE_RASTERIZED_GEOMETRY)
    {
        return renderCubemap.SampleLevel(renderCubemap_Sampler, direction, 0.0).rgb;
    }
#endif

    if (skyType == SKY_TYPE_CUBEMAP)
    {
        direction = mul((float3x3)globalUniform.skyCubemapRotationTransform, direction);

        return globalCubemaps[NonUniformResourceIndex(globalUniform.skyCubemapIndex)].SampleLevel(globalCubemaps_Sampler[NonUniformResourceIndex(globalUniform.skyCubemapIndex)], direction, 0.0).rgb;
    }

    return globalUniform.skyColorDefault.xyz;
}

float3 getSky(float3 direction)
{
    float3 col = getSkyPrimary(direction);
    return col * globalUniform.skyColorMultiplier;
}

#define SKY_MIP_COUNT 11.0
#define SKY_DIFFUSE_BOUNCE_LOD 6.0

float3 getSkyFiltered(float3 direction, float lod)
{
    uint skyType = globalUniform.skyType;

#ifdef DESC_SET_RENDER_CUBEMAP
    if (skyType == SKY_TYPE_RASTERIZED_GEOMETRY)
    {
        return renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod).rgb;
    }

    if (skyType == SKY_TYPE_PROCEDURAL)
    {
        return renderCubemapEnv.SampleLevel(renderCubemapEnv_Sampler, direction, lod).rgb;
    }
#endif

    if (skyType == SKY_TYPE_CUBEMAP)
    {
        direction = mul((float3x3)globalUniform.skyCubemapRotationTransform, direction);
        return globalCubemaps[NonUniformResourceIndex(globalUniform.skyCubemapIndex)].SampleLevel(globalCubemaps_Sampler[NonUniformResourceIndex(globalUniform.skyCubemapIndex)], direction, lod).rgb;
    }

    return globalUniform.skyColorDefault.xyz;
}

/* The visible sky: the cube the frame drew, sun, moon and clouds included.
   getSkyFiltered samples the disc-less environment cube for the ambient, so
   reflections and refractions ask this one instead. */
float3 getSkyVisibleFiltered(float3 direction, float lod)
{
    uint skyType = globalUniform.skyType;

#ifdef DESC_SET_RENDER_CUBEMAP
    if (skyType == SKY_TYPE_PROCEDURAL)
    {
        if (lod < 1.5)
        {
            float3 sharp = evalProceduralSkyVisibleRay(direction, 0.00075 * exp2(lod), lod);
            if (lod <= 0.5)
            {
                return sharp;
            }
            float3 blurred = renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod).rgb;
            return lerp(sharp, blurred, smoothstep(0.5, 1.5, lod));
        }
        return renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod).rgb;
    }
    if (skyType == SKY_TYPE_RASTERIZED_GEOMETRY)
    {
        return renderCubemap.SampleLevel(renderCubemap_Sampler, direction, lod).rgb;
    }
#endif

    if (skyType == SKY_TYPE_CUBEMAP)
    {
        direction = mul((float3x3)globalUniform.skyCubemapRotationTransform, direction);

        return globalCubemaps[NonUniformResourceIndex(globalUniform.skyCubemapIndex)].SampleLevel(globalCubemaps_Sampler[NonUniformResourceIndex(globalUniform.skyCubemapIndex)], direction, lod).rgb;
    }

    return globalUniform.skyColorDefault.xyz;
}

float3 getSkyFilteredMultiplied(float3 direction, float lod)
{
    float3 col = getSkyFiltered(direction, lod);
#ifdef DESC_SET_RENDER_CUBEMAP
    if (globalUniform.skyType == SKY_TYPE_PROCEDURAL)
    {
        return col;
    }
#endif
    return col * globalUniform.skyColorMultiplier;
}

float3 getSkyAmbientMultiplied(float3 direction, float lod)
{
    return getSkyFilteredMultiplied(direction, min(lod, max(globalUniform.skyAmbientLod, 0.0))) * max(globalUniform.skyLightMultiplier, 0.0);
}

float evalSkyNeePdf(const float3 n, const float3 direction)
{
    return clamp(dot(n, direction), 0.0, 1.0) * (1.0 / M_PI);
}
#endif



#if LIGHT_SAMPLE_METHOD != LIGHT_SAMPLE_METHOD_NONE

#define SHADOW_RAY_EPS       (2.5e-4 * globalUniform.sceneUnitsPerHostUnit)
#define RAY_ORIGIN_LEAK_BIAS 2.5e-4

/* One segment per pane the light may cross, plus the segment that reaches it. */
#define GLASS_SHADOW_MAX_SEGMENTS 3

#if defined(COMPUTE_SHADER_INLINE_RT)
float3 traceInlineShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer);
float3 traceShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer)
{
    return traceInlineShadowRay(surfInstCustomIndex, start, end, ignoreFirstPersonViewer);
}
#else
float3 traceShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer  )
{
    ShPayloadShadow g_payloadShadow;

    uint cullMask = getShadowCullMask(surfInstCustomIndex);

    if (ignoreFirstPersonViewer)
    {
        cullMask &= ~INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    const float maxRayRange = max(globalUniform.rayLength, 16.0);
    const float tMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const bool hasGlass = (globalUniform.sceneFeatureParams.x & uint(SCENE_FEATURE_HAS_GLASS)) != 0u;

    /* Non-glass surfaces never tint or refract shadow rays (RtAlphaTestShadow.rahit.hlsl),
       so a single TraceRay resolves visibility; pure opaque scenes also skip any-hit entirely. */
    if (!hasGlass)
    {
        const float3 l = end - start;
        const float maxDistance = length(l);
        if (maxDistance <= SHADOW_RAY_EPS)
        {
            return (float3)1.0;
        }

        g_payloadShadow.transmittance = (float3)1.0;
        g_payloadShadow.isShadowed = 1;
        g_payloadShadow.glassNormal = (float3)0.0;
        g_payloadShadow.glassDistance = 0.0;
        g_payloadShadow.glassParams = (float4)0.0;
        g_payloadShadow.glassDirection = (float3)0.0;
        g_payloadShadow.glassPad = 0.0;

        RayDesc rayDesc;
        rayDesc.Origin = start;
        rayDesc.TMin = tMin;
        rayDesc.Direction = l / maxDistance;
        rayDesc.TMax = max(min(maxDistance - SHADOW_RAY_EPS, maxRayRange), tMin);

        const bool hasAlphaTested = (globalUniform.sceneFeatureParams.x & uint(SCENE_FEATURE_HAS_ALPHA_TESTED)) != 0u;
        const uint fastFlags =
            RAY_FLAG_SKIP_CLOSEST_HIT_SHADER |
            RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
            RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES |
            getAdditionalRayFlags() |
            (hasAlphaTested ? 0u : RAY_FLAG_FORCE_OPAQUE);

        TraceRay(
            topLevelAS,
            fastFlags,
            cullMask,
            SBT_INDEX_HITGROUP_SHADOW_OFFSET, 0,
            SBT_INDEX_MISS_SHADOW,
            rayDesc,
            g_payloadShadow);

        return (g_payloadShadow.isShadowed == 0) ? (float3)1.0 : (float3)0.0;
    }

    float3 origin = start;
    float3 dirOverride = (float3)0.0;
    float3 transmittance = (float3)1.0;

    for (uint segment = 0; segment < GLASS_SHADOW_MAX_SEGMENTS; segment++)
    {
        float3 l = end - origin;
        float maxDistance = length(l);

        /* The light sits where the segment starts: nothing is left to trace. */
        if (maxDistance <= SHADOW_RAY_EPS)
        {
            return transmittance;
        }

        if (dot(dirOverride, dirOverride) > 0.0)
        {
        	l = dirOverride;
        }
        else
        {
        	l /= maxDistance;
        }

        g_payloadShadow.transmittance = (float3)1.0;
        g_payloadShadow.isShadowed = 1;
        g_payloadShadow.glassNormal = (float3)0.0;
        g_payloadShadow.glassDistance = 0.0;
        g_payloadShadow.glassParams = (float4)0.0;
        g_payloadShadow.glassDirection = (float3)0.0;
        g_payloadShadow.glassPad = 0.0;

        RayDesc rayDesc;
        rayDesc.Origin = origin;
        rayDesc.TMin = tMin;
        rayDesc.Direction = l;
        rayDesc.TMax = max(min(maxDistance - SHADOW_RAY_EPS, maxRayRange), tMin);

        TraceRay(
            topLevelAS,
            RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | getAdditionalRayFlags(),
            cullMask,
            SBT_INDEX_HITGROUP_SHADOW_OFFSET, 0,
            SBT_INDEX_MISS_SHADOW,
            rayDesc,
            g_payloadShadow);

        if (g_payloadShadow.isShadowed == 0)
        {
            return transmittance * g_payloadShadow.transmittance;
        }

        transmittance *= g_payloadShadow.transmittance;

        if ((g_payloadShadow.isShadowed & 2) == 0)
        {
            return (float3)0.0;
        }

        /* A pane with depth crossed the light: it is bent by the index the
           pane carries, leaves the far face the thickness implies and goes on
           to the source from there. */
        const float3 hitPoint = origin + l * g_payloadShadow.glassDistance;

        float3 paneNormal = g_payloadShadow.glassNormal;

        if (dot(paneNormal, l) > 0.0)
        {
            paneNormal = -paneNormal;
        }

        const float ior = g_payloadShadow.glassParams.x > 0.0
            ? clamp(g_payloadShadow.glassParams.x, 1.0, 5.0)
            : getIndexOfRefraction(MEDIA_TYPE_GLASS);

        const float3 insideDir = refract(l, paneNormal, 1.0 / ior);

        if (dot(insideDir, insideDir) == 0.0)
        {
            return (float3)0.0;
        }

        const float cosInside = max(-dot(insideDir, paneNormal), 0.1);

        origin = hitPoint + insideDir * (max(g_payloadShadow.glassParams.y, 0.0) / cosInside);
        dirOverride = g_payloadShadow.glassDirection;

        /* A pane closer to the light than its own thickness: the exit point
           would sit past the light and the next segment would look back at it. */
        if (dot(end - origin, l) <= 0.0)
        {
            return transmittance;
        }
    }

    /* The pane budget is spent: the tint of every crossing stands and the rest
       of the path is taken as clear, rather than turning the light off. */
    return transmittance;
}
#endif

float3 traceVisibility(const Surface surf, const float3 lightPosition, uint lightIndex)
{
    const float3 geomPush = (dot(surf.normalGeom, surf.normalGeom) > 0.5) ? surf.normalGeom : (float3)0.0;
    const float3 start = surf.position + (geomPush + surf.toViewerDir) * RAY_ORIGIN_LEAK_BIAS;
    const float3 end = lightPosition;

    const bool ignoreFirstPersonViewer = (globalUniform.lightIndexIgnoreFPVShadows == lightIndex);

    return traceShadowRay(surf.instCustomIndex, start, end, ignoreFirstPersonViewer);
}

float3 traceLightVisibility(const Surface surf, const LightSample light, uint lightIndex, out bool traced)
{
    const float3 l = safeNormalize(light.position - surf.position);
    traced = dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0;

    if (!traced)
    {
        return (float3)0.0;
    }

    return traceVisibility(surf, light.position, lightIndex);
}

float3 traceSunVisibility(const Surface surf, const LightSample sunLight, out bool traced)
{
    const float3 l = safeNormalize(sunLight.position - surf.position);
    traced = dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0;

    if (!traced)
    {
        return (float3)0.0;
    }


    const uint sunCluster = surf.cluster;
    if (sunCluster < uint(Q2_MAX_CLUSTERS) &&
        (q2ClusterSkyVis[sunCluster >> 5] & (1u << (sunCluster & 31u))) == 0u)
    {
        traced = false;
        return (float3)0.0;
    }

    float3 visibility = traceVisibility(surf, sunLight.position, LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET);
#ifdef DESC_SET_CLOUD_SHADOW
    if (getLuminance(visibility) > 0.0)
    {
        visibility *= getCloudSunTransmittance(surf.position, l, false);
    }
#endif
    return visibility;
}

float3 traceSkyVisibility(const Surface surf, const float3 skyDirection)
{
    const float3 start = surf.position + surf.normalGeom * 2.5e-4;
    const float3 end   = start + skyDirection * globalUniform.rayLength;

    return traceShadowRay(surf.instCustomIndex, start, end, false);
}
#endif



#define LIGHT_CHROMA_BOOST 1.0
float3 boostChroma(const float3 c)
{
    const float lum = getLuminance(c);
    return max(lerp((float3)lum, c, LIGHT_CHROMA_BOOST), (float3)0.0);
}

#define EMISSION_CHROMA_BOOST 8.0
float3 boostEmissionChroma(const float3 c)
{
    const float lum = getLuminance(c);
    return max(lerp((float3)lum, c, EMISSION_CHROMA_BOOST), (float3)0.0);
}

void shade(const Surface surf, const LightSample light, float oneOverPdf, out float3 diffuse, out float3 specular)
{
    float3 l = safeNormalize(light.position - surf.position);
    float nl = dot(surf.normal, l);
    float ngl = dot(surf.normalGeom, l);

    if (nl <= 0 || ngl <= 0)
    {
        diffuse = specular = (float3)0;
        return;
    }

    const float3 color = boostChroma(light.color);
    diffuse  = light.dw * nl * color * evalBRDFLambertian(1.0);
    specular = light.dw * nl * color * evalBRDFSmithGGX(surf.normal, surf.toViewerDir, l, surf.roughness, surf.specularColor);

    diffuse  *= oneOverPdf;
    specular *= oneOverPdf;
}

float q2AreaSpecRoughness(const float surfRoughness, const float areaSpecSolidAngle)
{
    if (areaSpecSolidAngle > 0.0)
    {
        const float patchAlpha = saturate(sqrt(areaSpecSolidAngle * (1.0 / M_PI))) * 0.85;
        const float baseAlpha = square(surfRoughness);
        return saturate(sqrt(sqrt(baseAlpha * baseAlpha + patchAlpha * patchAlpha)));
    }
    return surfRoughness;
}

void q2SoftClampAreaSpecular(const Surface surf, const float3 diffuse,
                             const float areaSpecSolidAngle, inout float3 specular)
{
    if (areaSpecSolidAngle > 0.0 && surf.roughness >= 0.06)
    {
        const float specRough = q2AreaSpecRoughness(surf.roughness, areaSpecSolidAngle);
        const float diffLum = getLuminance(diffuse);
        const float specLum = getLuminance(specular);
        const float fMax = max(surf.specularColor.r, max(surf.specularColor.g, surf.specularColor.b));
        const float fresnelScale = lerp(0.35, 1.35, saturate(fMax));
        const float maxRatio = fresnelScale / max(square(specRough), 0.035);
        const float maxSpecLum = (diffLum + 0.015) * maxRatio;
        if (specLum > maxSpecLum && specLum > 1e-6)
        {
            const float excess = specLum - maxSpecLum;
            const float softSpec = maxSpecLum + (excess * maxSpecLum * 0.25) / (excess + maxSpecLum * 1.5);
            specular *= (softSpec / specLum);
        }
    }
}

void shadeAreaAware(const Surface surf, const LightSample light, float oneOverPdf,
                    float areaSpecSolidAngle, out float3 diffuse, out float3 specular)
{
    float3 l = safeNormalize(light.position - surf.position);
    float nl = dot(surf.normal, l);
    float ngl = dot(surf.normalGeom, l);

    if (nl <= 0 || ngl <= 0)
    {
        diffuse = specular = (float3)0;
        return;
    }

    const float3 color = boostChroma(light.color);
    const float specRough = q2AreaSpecRoughness(surf.roughness, areaSpecSolidAngle);

    diffuse  = light.dw * nl * color * evalBRDFLambertian(1.0) * oneOverPdf;
    specular = light.dw * nl * color * evalBRDFSmithGGX(surf.normal, surf.toViewerDir, l, specRough, surf.specularColor) * oneOverPdf;

    q2SoftClampAreaSpecular(surf, diffuse, areaSpecSolidAngle, specular);
}

void shadeDiffuse(const Surface surf, const LightSample light, float oneOverPdf, out float3 diffuse)
{
    float3 l = safeNormalize(light.position - surf.position);
    float nl = dot(surf.normal, l);
    float ngl = dot(surf.normalGeom, l);

    if (nl <= 0 || ngl <= 0)
    {
        diffuse = (float3)0;
        return;
    }

    const float3 color = boostChroma(light.color);
    diffuse = light.dw * nl * color * evalBRDFLambertian(1.0);

    diffuse *= oneOverPdf;
}


#define RAY_STATS_CATEGORY_PRIMARY            0
#define RAY_STATS_CATEGORY_REFLECTION_REFRACTION 1
#define RAY_STATS_CATEGORY_INDIRECT           2
#define RAY_STATS_CATEGORY_SHADOW_DIRECT      3
#define RAY_STATS_CATEGORY_SHADOW_INDIRECT    4
#define RAY_STATS_CATEGORY_PARTICLE           5
#define RAY_STATS_CATEGORY_CACHE_HIT          6
#define RAY_STATS_CATEGORY_CACHE_MISS         7
#define RAY_STATS_CATEGORY_CACHE_ACTIVE       8

struct RtRayStats
{
    uint counts[RAY_STATS_CATEGORY_COUNT];
    uint chunkVisPad[32 - RAY_STATS_CATEGORY_COUNT];
    uint chunkVisMask[CHUNK_VIS_MASK_WORDS];
};

[[vk::binding(0, DESC_SET_RAY_STATS)]] RWStructuredBuffer<RtRayStats> rtStats;

void rayStatsAdd(const uint category, const uint count)
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        InterlockedAdd(rtStats[0].counts[category], count);
    }
}

void rayStatsAddWave(const uint category, const uint count)
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        const uint total = WaveActiveSum(count);
        if (WaveIsFirstLane() && total > 0u)
        {
            InterlockedAdd(rtStats[0].counts[category], total);
        }
    }
}

void rayStatsMark(const uint category)
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        InterlockedAdd(rtStats[0].counts[category], 1);
    }
    else
    {
        if (rtStats[0].counts[category] == 0u)
        {
            rtStats[0].counts[category] = 1;
        }
    }
}

void rayStatsMarkChunk(const uint chunkId)
{
    if (chunkId >= VISIBILITY_CHUNK_MAX_COUNT)
    {
        return;
    }
    const uint wordIdx = chunkId >> 5u;
    const uint bit = 1u << (chunkId & 31u);
    if ((rtStats[0].chunkVisMask[wordIdx] & bit) == 0u)
    {
        InterlockedOr(rtStats[0].chunkVisMask[wordIdx], bit);
    }
}

void rayStatsMarkStaticChunkFromGeom(const uint clusterOverrideField)
{
    const uint encodedChunk = clusterOverrideField >> 16u;
    if (encodedChunk != 0u)
    {
        rayStatsMarkChunk(encodedChunk - 1u);
    }
}

#ifdef DESC_SET_VERTEX_DATA
void rayStatsMarkHitChunk(const int instId, const int instCustomIdx, const int localGeomIdx)
{
    if ((instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_STATIC_CHUNK) == 0)
    {
        return;
    }
    const ShGeometryInstance inst =
        geometryInstances[getGeometryIndex(instId, instCustomIdx, localGeomIdx)];
    rayStatsMarkStaticChunkFromGeom(inst.clusterOverride);
}
#endif

#endif
