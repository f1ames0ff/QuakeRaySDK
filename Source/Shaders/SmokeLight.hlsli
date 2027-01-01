// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>

// HLSL counterpart of SmokeLight.h. Like the golden it includes nothing itself: the shader has to
// pull in ShaderCommonHLSLFunc.hlsli first (globalUniform, lightSources and the INSTANCE_MASK_*
// constants of the generated layer), then Smoke.hlsli (smokeHash and the SMOKE_* constants),
// Light.hlsli (ShLightEncoded, DirectionalLight, LightSample, sampleLight,
// sampleDirectionalLight) and Q2ClusterLights.hlsli (q2ClusterSeesSky), in the golden's order.
//
// Spellings that had to change:
//   * the golden's ray query becomes the HLSL RayQuery object. rayQueryInitializeEXT(query, tlas,
//     flags, mask, origin, tmin, dir, tmax) becomes the flags of the RayQuery template plus
//     query.TraceRayInline(tlas, RAY_FLAG_NONE, mask, rayDesc); the four ray fields keep their
//     golden values (SMOKE_SHADOW_RAY_EPS as TMin and max(0.0, maxDistance -
//     SMOKE_SHADOW_RAY_EPS) as TMax), rayQueryProceedEXT(query) becomes query.Proceed() in the
//     same empty loop, and the committed-intersection test
//     rayQueryGetIntersectionTypeEXT(query, true) == gl_RayQueryCommittedIntersectionNoneEXT
//     becomes query.CommittedStatus() == COMMITTED_NOTHING.
//
//     The three init flags map bit for bit: gl_RayFlagsOpaqueEXT (0x1) is RAY_FLAG_FORCE_OPAQUE,
//     gl_RayFlagsTerminateOnFirstHitEXT (0x4) is RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH and
//     gl_RayFlagsSkipClosestHitShaderEXT (0x8) is RAY_FLAG_SKIP_CLOSEST_HIT_SHADER, so the flags
//     the query is initialized with stay 0xD. The DXR spec (RayQuery, "Ray flags") treats the
//     template parameter as the compile-time part of the flags and ORs it with the dynamic flags
//     of TraceRayInline; dxc lowers that OR into the RayFlags operand of
//     OpRayQueryInitializeKHR (measured: the template expression below with RAY_FLAG_NONE as the
//     dynamic argument compiles to %uint_13, the operand the glslc golden of RsSmoke.vert
//     carries). The skip-closest-hit flag is meaningless for a query that has no closest hit
//     shader, exactly as it is for the golden, and is kept so that the operand matches.
//   * accelerationStructureEXT at the golden's set and binding becomes
//     RaytracingAccelerationStructure; the descriptor is the same TLAS the GLSL half binds.
//   * vec3/vec2 -> float3/float2, and vec3(scalar) -> (float3)scalar at the two places that build
//     a vector from one scalar, the light accumulator and the min-light floor; int(e.data_2.w)
//     keeps its spelling -- HLSL truncates the same way.
//   * The uint(...) constructors and the uint comparisons of the golden keep their spelling (HLSL
//     accepts them for the scalar types, see Q2LightLists.hlsli): uint(LIGHT_INDEX_NONE),
//     uint(Q2_MAX_CLUSTERS), uint(SMOKE_CLUSTER_SCAN) and the two light-array offsets.
//   * the for loop over the cluster's candidates and the one over the textured-area uvs keep
//     their bounds, their order and their break/early-out conditions; vec2 uvs[8] becomes
//     float2 uvs[8] with the same eight element assignments in the same order.
//   * the #ifndef SMOKE_LIGHT_H_ guard -> #ifndef SMOKE_LIGHT_HLSLI_, as everywhere in this base.
//
// What did not change: the member set of ShLightEncoded that the header reads (lightType,
// data_0..data_3, data_1.w, color), every SMOKE_* constant and its value, the two visibility
// tests with their rnd samples, the weighting of smokeLightWeight (its center, radius and
// intensity rules, the textured-area data_1.w factor included), the luminance read and the
// best-weight selection over the cluster's first SMOKE_CLUSTER_SCAN entries, the regular-light
// range check, the second sampleLight visibility test, the phase functions of both contributions
// and the final max(light * SMOKE_LIGHT_STRENGTH, vec3(SMOKE_MIN_LIGHT)).

#ifndef SMOKE_LIGHT_HLSLI_
#define SMOKE_LIGHT_HLSLI_

#include "Q2LightGrid.hlsli"
#include "TransparencyFroxels.hlsli"

#ifndef SMOKE_LIGHT_EXTERNAL_TLAS
#define SMOKE_TLAS_SET 5
[[vk::binding(0, SMOKE_TLAS_SET)]] RaytracingAccelerationStructure topLevelAS;
#endif

#ifndef SMOKE_RAY_STATS_SET
#define SMOKE_RAY_STATS_SET 7
#endif

#ifndef RAY_STATS_CATEGORY_PARTICLE
#define RAY_STATS_CATEGORY_PARTICLE 5
#endif

struct SmokeRayStats
{
    uint counts[RAY_STATS_CATEGORY_COUNT];
    uint chunkVisPad[32 - RAY_STATS_CATEGORY_COUNT];
    uint chunkVisMask[CHUNK_VIS_MASK_WORDS];
};

[[vk::binding(0, SMOKE_RAY_STATS_SET)]] RWStructuredBuffer<SmokeRayStats> smokeRayStats;

void smokeRayStatsAdd(const uint count)
{
    if ((globalUniform.debugShowFlags & DEBUG_SHOW_FLAG_RAY_STATS) != 0)
    {
        InterlockedAdd(smokeRayStats[0].counts[RAY_STATS_CATEGORY_PARTICLE], count);
    }
}

#define SMOKE_SHADOW_RAY_EPS 2.5e-4

#define SMOKE_CLUSTER_SCAN 16

bool smokeVisible(const float3 start, const float3 dir, const float maxDistance)
{
    if (maxDistance <= SMOKE_SHADOW_RAY_EPS * 2.0)
    {
        return true;
    }

    const float maxRange = max(globalUniform.rayLength, 16.0);

    RayDesc rayDesc;
    rayDesc.Origin    = start;
    rayDesc.Direction = dir;
    rayDesc.TMin      = SMOKE_SHADOW_RAY_EPS;
    rayDesc.TMax      = min(max(0.0, maxDistance - SMOKE_SHADOW_RAY_EPS), maxRange);

#if defined(COMPUTE_SHADER_INLINE_RT) && defined(ALPHA_TEST_INLINE_HLSLI_)
    g_q2InlineRayQuery.TraceRayInline(
        topLevelAS,
        RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER,
        globalUniform.rayCullMaskWorld_Shadow | INSTANCE_MASK_REFRACT,
        rayDesc);

    smokeRayStatsAdd(1u);

    while (g_q2InlineRayQuery.Proceed())
    {
    }

    return g_q2InlineRayQuery.CommittedStatus() == COMMITTED_NOTHING;
#else
    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         globalUniform.rayCullMaskWorld_Shadow | INSTANCE_MASK_REFRACT,
                         rayDesc);

    smokeRayStatsAdd(1u);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
#endif
}

bool smokeSphereOutsidePlane(const float4 plane, const float3 center, const float radius)
{
    const float nLen = length(plane.xyz);
    if (!(nLen > 1e-6))
    {
        return false;
    }

    const float4 normalizedPlane = plane / nLen;
    return (dot(normalizedPlane.xyz, center) + normalizedPlane.w) < -radius;
}

// Conservative frustum test against Vulkan clip space (-w <= x, y <= w, 0 <= z <= w).
// Extracts rows from column vectors via getColumn so CheckMatrixReads.py stays clean.
bool smokeSphereOutsideFrustum(const float4x4 viewProj, const float3 center, const float radius)
{
    const float safeRadius = max(radius, 0.0);

    const float4 c0 = getColumn(viewProj, 0);
    const float4 c1 = getColumn(viewProj, 1);
    const float4 c2 = getColumn(viewProj, 2);
    const float4 c3 = getColumn(viewProj, 3);

    const float4 r0 = float4(c0.x, c1.x, c2.x, c3.x);
    const float4 r1 = float4(c0.y, c1.y, c2.y, c3.y);
    const float4 r2 = float4(c0.z, c1.z, c2.z, c3.z);
    const float4 r3 = float4(c0.w, c1.w, c2.w, c3.w);

    return smokeSphereOutsidePlane(r3 + r0, center, safeRadius) ||
           smokeSphereOutsidePlane(r3 - r0, center, safeRadius) ||
           smokeSphereOutsidePlane(r3 + r1, center, safeRadius) ||
           smokeSphereOutsidePlane(r3 - r1, center, safeRadius) ||
           smokeSphereOutsidePlane(r2,      center, safeRadius) ||
           smokeSphereOutsidePlane(r3 - r2, center, safeRadius);
}

float smokeSafeSolidAngle(float a)
{
    return (a > 0.0 && !isnan(a) && !isinf(a)) ? clamp(a, 0.0, 4.0 * M_PI) : 0.0;
}

float3 smokeLightCenter(const ShLightEncoded e, out float radius)
{
    radius = 0.025;

    if (e.lightType == LIGHT_TYPE_SPHERE || e.lightType == LIGHT_TYPE_SPOT)
    {
        radius = max(e.data_0.w, 0.025);
        return e.data_0.xyz;
    }

    if (e.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float3 center = (e.data_0.xyz + e.data_1.xyz + e.data_2.xyz) / 3.0;
        radius = max(max(length(e.data_0.xyz - center), length(e.data_1.xyz - center)),
                     length(e.data_2.xyz - center));
        return center;
    }

    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        float3 center;
        float3 unitN;
        float area;
        float meanEmiss;
        float2 midUv;
        decodeTexturedAreaDiskProxy(e, center, unitN, area, radius, meanEmiss, midUv);
        return center;
    }

    if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        radius = max(e.data_1.w, 0.025);
        return e.data_2.xyz;
    }

    return e.data_0.xyz;
}

float smokeLightWeight(const ShLightEncoded e, const float3 p)
{
    if (e.lightType == LIGHT_TYPE_DIRECTIONAL || e.lightType == LIGHT_TYPE_NONE)
    {
        return 0.0;
    }

    float radius;
    const float3 center = smokeLightCenter(e, radius);

    const float dist2   = dot(center - p, center - p);
    const float radius2 = radius * radius;

    float intensity = getLuminance(e.color);
    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        intensity *= max(e.data_1.w, 0.0);
    }
    else if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        intensity *= max(e.data_1.x, 0.05);
    }

    return intensity * radius2 / (dist2 + radius2 + 6.25e-4);
}

// Froxel blend weights at or above this skip the direct ray queries: the froxel replaces at
// least 99.9 % of the direct term there, so the traced contribution is below one 8-bit step.
#define SMOKE_FROXEL_SKIP_DIRECT 0.999

// The froxel stands in for both halves of the fallback lighting (the direct term scaled by the
// caller's strength and the screen-space ambient scaled by SMOKE_AMBIENT_GAIN) without telling
// them apart, so it is weighted with the mean of the two gains. With strength == ambient gain
// (raster smoke) that is the strength itself; it keeps the full-coverage calibration the
// froxel path shipped with (0.5 * strength + 0.5 * ambientGain) while counting the froxel once.
float smokeFroxelGain(const float strength, const float ambientGain)
{
    return 0.5 * (max(strength, 0.0) + max(ambientGain, 0.0));
}

// Froxel sample for raster smoke and particles. smokePhase peaks for toLight == toViewer, so the
// matching SH lobe points along toViewer with the same asymmetry SMOKE_PHASE_G (Funk-Hecke, see
// q2TransparencyFroxelInScatter): froxel and traced lights share one angular response.
// Returns the single-count replacement weight (0 when froxels are disabled, the probes are invalid
// (sh[0][0] < 0) or the point lies outside the froxel frustum). outDebug flags the green
// coverage view (transparencyFroxelParams.x == 2): the weight is 0 there and the caller adds green.
float smokeFroxelSample(const float3 worldPos, const float3 toViewer,
                        out float3 outInScatter, out bool outDebug)
{
    outInScatter = (float3)0.0;
    outDebug = false;

    if (globalUniform.transparencyFroxelParams.x == 0u)
    {
        return 0.0;
    }

    float sh[4][3];
    float edgeFade;
    if (!q2SampleTransparencyFroxelSh(worldPos, sh, edgeFade))
    {
        return 0.0;
    }

    if (globalUniform.transparencyFroxelParams.x == 2u)
    {
        outDebug = true;
        return 0.0;
    }

    outInScatter = q2TransparencyFroxelInScatter(sh, toViewer, SMOKE_PHASE_G);
    return q2TransparencyFroxelBlendWeight(edgeFade);
}

float3 smokeDirectLightAtEx(const float3 worldPos, const uint cluster, const float seed, const float3 toViewer, out float outSunVis)
{
    const float2 rnd      = float2(smokeHash(float3(seed, 1.7, 3.1)), smokeHash(float3(seed, 5.3, 7.9)));

    float3 light = (float3)0.0;
    outSunVis    = 0.0;

    if (globalUniform.directionalLightExists != 0 && q2ClusterSeesSky(cluster))
    {
        const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
        const LightSample sunSample = sampleDirectionalLight(sun, worldPos, rnd);

        const float3 diff = sunSample.position - worldPos;
        const float  distance = length(diff);

        if (distance > 1e-6)
        {
            const float3 toSun = diff / distance;

            if (smokeVisible(worldPos, toSun, distance))
            {
                light += sunSample.color * sunSample.dw * smokePhase(toSun, toViewer);
                outSunVis = 1.0;
            }
        }
    }

    uint     bestLight  = uint(LIGHT_INDEX_NONE);
    float    bestWeight = 0.0;

    const int  gridCell  = q2GetLightGridCell(worldPos);
    const uint gridCount = q2GetLightGridCount(gridCell);

    if (gridCount > 0u)
    {
        const uint count = min(gridCount, uint(SMOKE_CLUSTER_SCAN));

        for (uint i = 0u; i < count; i++)
        {
            const uint li = q2GetLightGridLight(gridCell, i);

            if (li == uint(LIGHT_INDEX_NONE) ||
                li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
            {
                continue;
            }

            const float w = smokeLightWeight(lightSources[li], worldPos);

            if (w > bestWeight)
            {
                bestWeight = w;
                bestLight  = li;
            }
        }
    }

    if (bestLight != uint(LIGHT_INDEX_NONE))
    {
        const float2 memberRnd = float2(smokeHash(float3(seed, 11.3, 13.7)), smokeHash(float3(seed, 17.9, 23.1)));
        float memberPdf = 1.0;
        const LightSample lightSample = sampleLightNeeSecondary(lightSources[bestLight], worldPos, rnd, memberRnd, memberPdf);
        const float dw = memberPdf > 1e-6 ? (lightSample.dw / memberPdf) : 0.0;

        if (dw > 0.0)
        {
            const float3 diff = lightSample.position - worldPos;
            const float  distance = length(diff);

            if (distance > 1e-6)
            {
                const float3 toLight = diff / distance;

                if (smokeVisible(worldPos, toLight, distance))
                {
                    light += lightSample.color * dw * smokePhase(toLight, toViewer);
                }
            }
        }
    }

    return light;
}

float3 smokeDirectLightAt(const float3 worldPos, const uint cluster, const float seed, const float3 toViewer)
{
    float unusedSunVis = 0.0;
    return smokeDirectLightAtEx(worldPos, cluster, seed, toViewer, unusedSunVis);
}

// Lighting of a raster smoke puff / particle vertex with the froxel folded in exactly once:
//     lit = lerp(direct * strength, froxelInScatter * froxelGain, outFroxelBlend)
// The caller's screen-space ambient (the indirect half of the fallback) must then be added scaled
// by (1 - outFroxelBlend), so that the froxel replaces direct + indirect together, like
// GlassPaint.hlsli. The green debug view keeps the fallback and adds green on covered points.
float3 smokeLightBlendedAt(const float3 worldPos, const float3 toViewer, const uint cluster,
                           const float seed, const float strength, const float froxelGain,
                           const float minLight, out float outFroxelBlend)
{
    float3 froxel;
    bool   debugGreen;
    const float froxelBlend = smokeFroxelSample(worldPos, toViewer, froxel, debugGreen);

    float3 direct = (float3)0.0;
    if (froxelBlend < SMOKE_FROXEL_SKIP_DIRECT)
    {
        direct = smokeDirectLightAt(worldPos, cluster, seed, toViewer) * strength;
    }

    float3 lit = lerp(direct, froxel * froxelGain, froxelBlend);
    if (debugGreen)
    {
        lit += float3(0.0, 10.0, 0.0);
    }

    outFroxelBlend = froxelBlend;
    return max(lit, (float3)minLight);
}

float3 smokeLightBlendedAt(const float3 worldPos, const uint cluster, const float seed,
                           const float strength, const float froxelGain, const float minLight,
                           out float outFroxelBlend)
{
    const float3 toViewer = safeNormalize(globalUniform.cameraPosition.xyz - worldPos);
    return smokeLightBlendedAt(worldPos, toViewer, cluster, seed, strength, froxelGain, minLight,
                               outFroxelBlend);
}

// Direct-only lighting for callers that blend the froxel themselves per fragment
// (RsGpuParticle.frag lerps (inLit + ambient) towards its own froxel sample). Where the froxel
// covers the point fully the direct term is replaced downstream, so the ray queries are skipped
// and the froxel in-scatter stands in for the (fully weighted-out) direct value.
float3 smokeLightAtEx(const float3 worldPos, const uint cluster, const float seed,
                      const float strength, const float minLight, out float outSunVis)
{
    const float3 toViewer = safeNormalize(globalUniform.cameraPosition.xyz - worldPos);
    outSunVis = 0.0;

    float3 froxel;
    bool   debugGreen;
    if (smokeFroxelSample(worldPos, toViewer, froxel, debugGreen) >= SMOKE_FROXEL_SKIP_DIRECT)
    {
        if (globalUniform.directionalLightExists != 0 && q2ClusterSeesSky(cluster))
        {
            outSunVis = saturate(dot(froxel * strength, float3(0.2126, 0.7152, 0.0722)) * 2.5);
        }
        return max(froxel * strength, (float3)minLight);
    }

    return max(smokeDirectLightAtEx(worldPos, cluster, seed, toViewer, outSunVis) * strength, (float3)minLight);
}

float3 smokeLightAt(const float3 worldPos, const uint cluster, const float seed, const float strength, const float minLight)
{
    float unusedSunVis = 0.0;
    return smokeLightAtEx(worldPos, cluster, seed, strength, minLight, unusedSunVis);
}

float3 smokeLightAt(const float3 worldPos, const uint cluster, const float seed)
{
    return smokeLightAt(worldPos, cluster, seed, SMOKE_LIGHT_STRENGTH, SMOKE_MIN_LIGHT);
}

#endif // SMOKE_LIGHT_HLSLI_
