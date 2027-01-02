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
// Inline RayQuery helpers for compute passes replacing RtAlphaTest/RtAlphaTestShadow any-hit
// evaluation without requiring a RayTracingPipeline.

#ifndef ALPHA_TEST_INLINE_HLSLI_
#define ALPHA_TEST_INLINE_HLSLI_

#define ALPHA_INLINE_THRESHOLD 0.5
#define ALPHA_INLINE_SHADOW_EPS (2.5e-4 * globalUniform.sceneUnitsPerHostUnit)
#define ALPHA_INLINE_GLASS_SHADOW_MAX_SEGMENTS 3

#ifndef QR_DIRECT_SPEC_SHADOW_MODE
#define QR_DIRECT_SPEC_SHADOW_MODE 2u
#endif

// Single shared Private RayQuery object reused sequentially across inline traces in a shader
// so drivers allocate one BVH traversal stack per workgroup instead of one per inlined call site.
static RayQuery<RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> g_q2InlineRayQuery;

bool q2InlineCutoutPassesInst(const ShGeometryInstance inst, const uint instCustomIndex, const uint primIndex,
                              const float2 texCoord)
{
    const float4 color = (inst.materials0A != MATERIAL_NO_TEXTURE)
        ? (getTextureSampleLod(inst.materials0A, texCoord, 0.0) * inst.materialColors[0])
        : inst.materialColors[0];

    if ((inst.flags & GEOM_INST_FLAG_ALPHA_TRANSMISSION) != 0u)
    {
        uint h = instCustomIndex * 73856093u ^ primIndex * 19349663u ^ globalUniform.frameId * 83492791u;
        h ^= h >> 13;
        h *= 1274126177u;
        h ^= h >> 16;
        return float(h) * (1.0 / 4294967296.0) >= (1.0 - color.a);
    }

    return ((color.r + color.g + color.b) / 3.0 * color.a + color.a) >= ALPHA_INLINE_THRESHOLD;
}

float3 q2InlineGlassTransmissionInst(const ShGeometryInstance inst, const float2 texCoord, const float hitDistance)
{
    const float tintLod = clamp(log2(max(hitDistance, 0.025) / 3.2), 0.0, 4.0);
    float3 tint = inst.materialColors[0].rgb;
    if (inst.materials0A != MATERIAL_NO_TEXTURE)
    {
        tint *= getTextureSampleLod(inst.materials0A, texCoord, tintLod).rgb;
    }

    float transparency = 1.0;
    if (inst.materials0C != MATERIAL_NO_TEXTURE)
    {
        transparency = getTextureSampleLod(inst.materials0C, texCoord, tintLod).a;
    }

    float overlayTransmission = 1.0;
    if (inst.materials1A != MATERIAL_NO_TEXTURE)
    {
        overlayTransmission = 1.0 - saturate(getTextureSampleLod(
            inst.materials1A, texCoord, tintLod).a);
    }

    return overlayTransmission * glassTransmissionFilter(tint, inst.materialColors[1].xyz, transparency);
}

// Opaque-only inline ray fast path for callers passing RAY_FLAG_FORCE_OPAQUE (zero cutout/glass/texture code).
ShPayload traceInlineRayOpaque(
    const float3 origin,
    const float3 direction,
    const uint extraFlags,
    const uint cullMask,
    const float tMin,
    const float tMax,
    out float outHitT)
{
    ShPayload payload;
    resetPayload(payload);
    outHitT = tMax;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> q;
    q.TraceRayInline(
        topLevelAS,
        RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | extraFlags,
        cullMask,
        ray);
    q.Proceed();

    if (q.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = q.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            (int)q.CommittedInstanceIndex(), (int)q.CommittedInstanceID());
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            (int)q.CommittedGeometryIndex(), (int)q.CommittedPrimitiveIndex());
        outHitT = q.CommittedRayT();
    }

    return payload;
}

ShPayload traceInlineRay(
    const float3 origin,
    const float3 direction,
    const uint rayFlags,
    const uint cullMask,
    const float tMin,
    const float tMax,
    out float outHitT)
{
    ShPayload payload;
    resetPayload(payload);
    outHitT = tMax;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;

    g_q2InlineRayQuery.TraceRayInline(topLevelAS, rayFlags, cullMask, ray);

    while (g_q2InlineRayQuery.Proceed())
    {
        if (g_q2InlineRayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)g_q2InlineRayQuery.CandidateInstanceIndex();
        const int instCustom = (int)g_q2InlineRayQuery.CandidateInstanceID();
        const int geomIdx = (int)g_q2InlineRayQuery.CandidateGeometryIndex();
        const int primIdx = (int)g_q2InlineRayQuery.CandidatePrimitiveIndex();

        const uint geomFlags = getGeometryInstanceFlagsOnly(instId, instCustom, geomIdx);
        const bool isGlass = (geomFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (geomFlags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        if (isGlass && ((geomFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u || !glassCutout))
        {
            g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
            continue;
        }

        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
        const float2 bary = g_q2InlineRayQuery.CandidateTriangleBarycentrics();
        const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        const float2 texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));
        if (q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
        {
            g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
        }
    }

    if (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = g_q2InlineRayQuery.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            (int)g_q2InlineRayQuery.CommittedInstanceIndex(), (int)g_q2InlineRayQuery.CommittedInstanceID());
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            (int)g_q2InlineRayQuery.CommittedGeometryIndex(), (int)g_q2InlineRayQuery.CommittedPrimitiveIndex());
        outHitT = g_q2InlineRayQuery.CommittedRayT();
    }

    return payload;
}

// Inline counterpart of RtAlphaTest.rahit for secondary rays, including glassFilter.y == 2.0
// closeup glass self-skip.
ShPayload traceSecondaryRayInlineFullEx(
    const float3 origin,
    const float3 direction,
    const uint rayFlags,
    const uint cullMask,
    const float tMin,
    const float tMax,
    const float4 glassFilter,
    const float3 glassTint,
    const float glassDistance,
    out float outHitT)
{
    ShPayload payload;
    resetPayload(payload);
    payload.glassFilter = glassFilter;
    payload.glassTint = glassTint;
    payload.glassDistance = glassDistance;
    outHitT = tMax;

    RayDesc ray;
    ray.Origin = origin;
    ray.Direction = direction;
    ray.TMin = tMin;
    ray.TMax = tMax;

    const uint sceneFlags = globalUniform.sceneFeatureParams.x;
    const bool hasGlass = (sceneFlags & uint(SCENE_FEATURE_HAS_GLASS)) != 0u;
    const bool hasAlphaTested = (sceneFlags & uint(SCENE_FEATURE_HAS_ALPHA_TESTED)) != 0u;
    if (glassDistance <= 0.0 && !hasGlass && !hasAlphaTested)
    {
        g_q2InlineRayQuery.TraceRayInline(
            topLevelAS,
            rayFlags | RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES,
            cullMask,
            ray);
        g_q2InlineRayQuery.Proceed();
    }
    else
    {
        g_q2InlineRayQuery.TraceRayInline(topLevelAS, rayFlags, cullMask, ray);

        while (g_q2InlineRayQuery.Proceed())
        {
            if (g_q2InlineRayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                continue;
            }

            const int instId = (int)g_q2InlineRayQuery.CandidateInstanceIndex();
            const int instCustom = (int)g_q2InlineRayQuery.CandidateInstanceID();
            const int geomIdx = (int)g_q2InlineRayQuery.CandidateGeometryIndex();
            const int primIdx = (int)g_q2InlineRayQuery.CandidatePrimitiveIndex();

            const uint geomFlags = getGeometryInstanceFlagsOnly(instId, instCustom, geomIdx);
            const bool isGlass = (geomFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
            const bool glassCutout = (geomFlags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
            const bool shaderGlass = isGlass && globalUniform.glassBlur != 0u;

            if (isGlass)
            {
                if ((geomFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
                {
                    g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                    continue;
                }
                if (payload.glassFilter.y == 2.0 && g_q2InlineRayQuery.CandidateTriangleRayT() <= payload.glassDistance)
                {
                    const ShGeometryInstance skipInst =
                        geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
                    if (skipInst.materials1A == MATERIAL_NO_TEXTURE &&
                        skipInst.materials0A == asuint(payload.glassFilter.x) &&
                        all(abs(skipInst.materialColors[1].xyz - payload.glassTint) < (float3)0.01))
                    {
                        continue;
                    }
                }
                if (!glassCutout && !shaderGlass)
                {
                    g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                    continue;
                }
            }

            const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
            const float2 bary = g_q2InlineRayQuery.CandidateTriangleBarycentrics();
            const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
            const float2 texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));

            if (!isGlass || glassCutout)
            {
                if (!q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
                {
                    continue;
                }
            }

            // Secondary rays have glassFilter.y != 1.0, so shaderReflection is always false:
            // glassBlur mode ignores glass hits on secondary rays (matches RtAlphaTest.rahit).
            if (shaderGlass)
            {
                continue;
            }

            g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
        }
    }

    if (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = g_q2InlineRayQuery.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            (int)g_q2InlineRayQuery.CommittedInstanceIndex(), (int)g_q2InlineRayQuery.CommittedInstanceID());
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            (int)g_q2InlineRayQuery.CommittedGeometryIndex(), (int)g_q2InlineRayQuery.CommittedPrimitiveIndex());
        outHitT = g_q2InlineRayQuery.CommittedRayT();
    }

    return payload;
}

ShPayload traceSecondaryRayInlineFull(
    const float3 origin,
    const float3 direction,
    const uint rayFlags,
    const uint cullMask,
    const float tMin,
    const float tMax,
    out float outHitT)
{
    return traceSecondaryRayInlineFullEx(
        origin, direction, rayFlags, cullMask, tMin, tMax,
        (float4)0.0, (float3)0.0, 0.0, outHitT);
}

// Inline counterpart of tracePrimaryRay + RtAlphaTest.rahit for primary visibility rays.
ShPayload tracePrimaryRayInline(
    const float3 origin,
    const float3 direction,
    const int2 regularPix)
{
    ShPayload payload;
    resetPayload(payload);
    payload.glassFilter.y = globalUniform.glassBlur != 0u ? 1.0 : 0.0;

    const uint cullMask = getPrimaryVisibilityCullMask();

    RayDesc ray;
    ray.Origin = origin;
    ray.TMin = globalUniform.primaryRayMinDist;
    ray.Direction = direction;
    ray.TMax = globalUniform.rayLength;

    g_q2InlineRayQuery.TraceRayInline(topLevelAS, getAdditionalRayFlags(), cullMask, ray);

    while (g_q2InlineRayQuery.Proceed())
    {
        if (g_q2InlineRayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)g_q2InlineRayQuery.CandidateInstanceIndex();
        const int instCustom = (int)g_q2InlineRayQuery.CandidateInstanceID();
        const int geomIdx = (int)g_q2InlineRayQuery.CandidateGeometryIndex();
        const int primIdx = (int)g_q2InlineRayQuery.CandidatePrimitiveIndex();

        const uint geomFlags = getGeometryInstanceFlagsOnly(instId, instCustom, geomIdx);
        const bool isGlass = (geomFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (geomFlags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        const bool shaderGlass = isGlass && globalUniform.glassBlur != 0u;

        if (isGlass)
        {
            if ((geomFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
            {
                g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                continue;
            }
            if (!glassCutout && !shaderGlass)
            {
                g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                continue;
            }
        }

        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
        const float2 bary = g_q2InlineRayQuery.CandidateTriangleBarycentrics();
        const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        const float2 texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));

        if (!isGlass || glassCutout)
        {
            if (!q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
            {
                continue;
            }
        }

        if (shaderGlass)
        {
            const bool shaderReflection = payload.glassFilter.y == 1.0 &&
                globalUniform.reflectRefractMaxDepth > 0u && isRegularPixOdd(regularPix) == 0;
            const float hitT = g_q2InlineRayQuery.CandidateTriangleRayT();
            if (payload.glassFilter.y == 1.0 && hitT < payload.glassDistance)
            {
                const ShTriangle tr = getTriangle(instId, instCustom, geomIdx, primIdx);
                const float3 tint =
                    ((tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE)
                         ? (float3)1.0
                         : getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], texCoord, 0.0).rgb) *
                    tr.materialColors[0].rgb;
                float transparency = 1.0;
                if (tr.materials[0][MATERIAL_NORMAL_INDEX] != MATERIAL_NO_TEXTURE)
                {
                    transparency = getTextureSampleLod(tr.materials[0][MATERIAL_NORMAL_INDEX], texCoord, 0.0).a;
                }
                float roughness = tr.geomRoughness;
                if (tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX] != MATERIAL_NO_TEXTURE)
                {
                    roughness = getTextureSampleLod(
                        tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX], texCoord, 0.0).r;
                }
                const float3 glassColor = tr.materialColors[1].xyz;
                payload.glassTint = glassTransmissionFilter(tint, glassColor, transparency);
                payload.glassDistance = hitT;
                payload.glassFilter.x = saturate(
                    globalUniform.squareInputRoughness == 0u ? roughness : roughness * roughness);
                payload.glassFilter.z = 1.0;
                const float3 glassNormal = safeNormalize(cross(
                    getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
                    getColumn(tr.positions, 2) - getColumn(tr.positions, 0)));
                const float ior = tr.materialColors[2].x > 0.0
                    ? clamp(tr.materialColors[2].x, 1.0, 5.0)
                    : max(globalUniform.indexOfRefractionGlass, 1.0);
                const float f0 = square((ior - 1.0) / (ior + 1.0));
                payload.glassFilter.w = globalUniform.reflectRefractMaxDepth > 0u
                    ? f0 + (1.0 - f0) * pow(1.0 - abs(dot(direction, glassNormal)), 5.0)
                    : 0.0;
            }
            if (shaderReflection)
            {
                g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                continue;
            }
            continue;
        }

        g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
    }

    if (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = g_q2InlineRayQuery.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            (int)g_q2InlineRayQuery.CommittedInstanceIndex(), (int)g_q2InlineRayQuery.CommittedInstanceID());
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            (int)g_q2InlineRayQuery.CommittedGeometryIndex(), (int)g_q2InlineRayQuery.CommittedPrimitiveIndex());
    }

    return payload;
}

float3 traceInlineShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer)
{
    uint cullMask = getShadowCullMask(surfInstCustomIndex);
    if (ignoreFirstPersonViewer)
    {
        cullMask &= ~INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    const float3 delta = end - start;
    const float maxDistance = length(delta);
    const float eps = ALPHA_INLINE_SHADOW_EPS;
    if (maxDistance <= eps)
    {
        return (float3)1.0;
    }

    RayDesc ray;
    ray.Origin = start;
    ray.Direction = delta / maxDistance;
    ray.TMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    ray.TMax = max(min(maxDistance - eps, max(globalUniform.rayLength, 16.0)), ray.TMin);

    float3 transmittance = (float3)1.0;
    const uint sceneFlags = globalUniform.sceneFeatureParams.x;
    const bool hasGlass = (QR_DIRECT_SPEC_SHADOW_MODE >= 2u) &&
                          ((sceneFlags & uint(SCENE_FEATURE_HAS_GLASS)) != 0u);
    const bool hasAlphaTested = (QR_DIRECT_SPEC_SHADOW_MODE >= 1u) &&
                                ((sceneFlags & uint(SCENE_FEATURE_HAS_ALPHA_TESTED)) != 0u);
    if (!hasGlass && !hasAlphaTested)
    {
        g_q2InlineRayQuery.TraceRayInline(
            topLevelAS,
            RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE |
                RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | getAdditionalRayFlags(),
            cullMask,
            ray);
        g_q2InlineRayQuery.Proceed();
        return (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? (float3)0.0 : (float3)1.0;
    }

    g_q2InlineRayQuery.TraceRayInline(
        topLevelAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | getAdditionalRayFlags(), cullMask, ray);

    while (g_q2InlineRayQuery.Proceed())
    {
        if (g_q2InlineRayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)g_q2InlineRayQuery.CandidateInstanceIndex();
        const int instCustom = (int)g_q2InlineRayQuery.CandidateInstanceID();
        const int geomIdx = (int)g_q2InlineRayQuery.CandidateGeometryIndex();
        const int primIdx = (int)g_q2InlineRayQuery.CandidatePrimitiveIndex();
        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];

        const bool isGlass = (inst.flags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (inst.flags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        if (isGlass && (inst.flags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
        {
            g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
            g_q2InlineRayQuery.Abort();
            break;
        }

        const bool needsTexCoord =
            (!isGlass || glassCutout ||
             inst.materials0A != MATERIAL_NO_TEXTURE ||
             inst.materials0C != MATERIAL_NO_TEXTURE ||
             inst.materials1A != MATERIAL_NO_TEXTURE);
        float2 texCoord = (float2)0.0;
        if (needsTexCoord)
        {
            const float2 bary = g_q2InlineRayQuery.CandidateTriangleBarycentrics();
            const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
            texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));
        }

        if (!isGlass || glassCutout)
        {
            if (!q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
            {
                continue;
            }
            if (!isGlass)
            {
                g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                g_q2InlineRayQuery.Abort();
                break;
            }
        }

        transmittance *= q2InlineGlassTransmissionInst(inst, texCoord, g_q2InlineRayQuery.CandidateTriangleRayT());
    }

    if (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return (float3)0.0;
    }

    return transmittance;
}

// Inline counterpart of RtAlphaTestShadow.rahit + RaygenCommon traceShadowRay segment loop:
// handles thin and flat thick glass in one ray, and thick normal-mapped glass panes with up to
// 3 segments (BVH-order-independent closest perturbed thick-glass selection).
float3 traceInlineShadowRayFull(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer)
{
    uint cullMask = getShadowCullMask(surfInstCustomIndex);
    if (ignoreFirstPersonViewer)
    {
        cullMask &= ~INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    float3 origin = start;
    float3 dirOverride = (float3)0.0;
    float3 transmittance = (float3)1.0;
    const float eps = ALPHA_INLINE_SHADOW_EPS;
    const float tMinBase = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const float maxRayRange = max(globalUniform.rayLength, 16.0);
    const uint sceneFlags = globalUniform.sceneFeatureParams.x;
    const bool hasGlass = (QR_DIRECT_SPEC_SHADOW_MODE >= 2u) &&
                          ((sceneFlags & uint(SCENE_FEATURE_HAS_GLASS)) != 0u);
    const bool hasAlphaTested = (QR_DIRECT_SPEC_SHADOW_MODE >= 1u) &&
                                ((sceneFlags & uint(SCENE_FEATURE_HAS_ALPHA_TESTED)) != 0u);

    if (!hasGlass && !hasAlphaTested)
    {
        const float3 delta = end - start;
        const float maxDistance = length(delta);
        if (maxDistance <= eps)
        {
            return (float3)1.0;
        }
        RayDesc opaqueRay;
        opaqueRay.Origin = start;
        opaqueRay.TMin = tMinBase;
        opaqueRay.Direction = delta / maxDistance;
        opaqueRay.TMax = max(min(maxDistance - eps, maxRayRange), tMinBase);
        g_q2InlineRayQuery.TraceRayInline(
            topLevelAS,
            RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_FORCE_OPAQUE |
                RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES | getAdditionalRayFlags(),
            cullMask,
            opaqueRay);
        g_q2InlineRayQuery.Proceed();
        return (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? (float3)0.0 : (float3)1.0;
    }

    if (!hasGlass)
    {
        return traceInlineShadowRay(surfInstCustomIndex, start, end, ignoreFirstPersonViewer);
    }

    for (uint segment = 0; segment < ALPHA_INLINE_GLASS_SHADOW_MAX_SEGMENTS; segment++)
    {
        float3 l = end - origin;
        const float maxDistance = length(l);

        if (maxDistance <= eps)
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

        RayDesc ray;
        ray.Origin = origin;
        ray.TMin = tMinBase;
        ray.Direction = l;
        ray.TMax = max(min(maxDistance - eps, maxRayRange), tMinBase);

        float3 thinTransmittance = (float3)1.0;
        float3 thickGlassTint = (float3)1.0;
        float3 thickGlassNormal = (float3)0.0;
        float thickGlassDistance = maxDistance;
        float4 thickGlassParams = (float4)0.0;
        float3 thickGlassDirection = (float3)0.0;
        bool hitThickGlass = false;
        bool hitOpaque = false;

        g_q2InlineRayQuery.TraceRayInline(
            topLevelAS, RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | getAdditionalRayFlags(), cullMask, ray);

        while (g_q2InlineRayQuery.Proceed())
        {
            if (g_q2InlineRayQuery.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                continue;
            }

            const float candT = g_q2InlineRayQuery.CandidateTriangleRayT();
            if (hitThickGlass && candT >= thickGlassDistance)
            {
                continue;
            }

            const int instId = (int)g_q2InlineRayQuery.CandidateInstanceIndex();
            const int instCustom = (int)g_q2InlineRayQuery.CandidateInstanceID();
            const int geomIdx = (int)g_q2InlineRayQuery.CandidateGeometryIndex();
            const int primIdx = (int)g_q2InlineRayQuery.CandidatePrimitiveIndex();
            const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];

            const bool isGlass = (inst.flags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
            const bool glassCutout = (inst.flags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;

            // Invisible glass entities accept immediately without cutout/tint.
            if (isGlass && (inst.flags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
            {
                hitOpaque = true;
                g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
                g_q2InlineRayQuery.Abort();
                break;
            }

            const bool needsTexCoord =
                (!isGlass || glassCutout ||
                 inst.materials0A != MATERIAL_NO_TEXTURE ||
                 inst.materials0C != MATERIAL_NO_TEXTURE ||
                 inst.materials1A != MATERIAL_NO_TEXTURE);
            float2 texCoord = (float2)0.0;
            if (needsTexCoord)
            {
                const float2 bary = g_q2InlineRayQuery.CandidateTriangleBarycentrics();
                const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
                texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));
            }

            if (!isGlass || glassCutout)
            {
                if (!q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
                {
                    continue;
                }
            }

            if (isGlass)
            {
                const float tintLod = clamp(log2(max(candT, 0.025) / 3.2), 0.0, 4.0);
                float3 tint = inst.materialColors[0].rgb;
                if (inst.materials0A != MATERIAL_NO_TEXTURE)
                {
                    tint *= getTextureSampleLod(inst.materials0A, texCoord, tintLod).rgb;
                }

                const float thickness = max(inst.materialColors[2].y, 0.0);
                float transparency = 1.0;
                bool hasPerturbedNormal = false;
                float4 nrmSample = float4(128.0 / 255.0, 128.0 / 255.0, 1.0, 1.0);
                if (inst.materials0C != MATERIAL_NO_TEXTURE)
                {
                    const float4 nrmTintSample = getTextureSampleLod(inst.materials0C, texCoord, tintLod);
                    transparency = nrmTintSample.a;
                    if (thickness > 0.0)
                    {
                        nrmSample = (tintLod > 0.0)
                            ? getTextureSampleLod(inst.materials0C, texCoord, 0.0)
                            : nrmTintSample;
                        hasPerturbedNormal =
                            max(abs(nrmSample.x - (128.0 / 255.0)), abs(nrmSample.y - (128.0 / 255.0))) > 0.015;
                    }
                }
                float overlayTransmission = 1.0;
                if (inst.materials1A != MATERIAL_NO_TEXTURE)
                {
                    overlayTransmission = 1.0 - saturate(getTextureSampleLod(
                        inst.materials1A, texCoord, tintLod).a);
                }
                const float3 glassFilterColor =
                    overlayTransmission * glassTransmissionFilter(tint, inst.materialColors[1].xyz, transparency);

                // Only thick normal-mapped panes bend shadow rays across segments; flat glass
                // (where refr2 == l) filters transmittance in place in one ray.
                if (thickness > 0.0 && hasPerturbedNormal)
                {
                    const ShTriangle tr = getTriangle(instId, instCustom, geomIdx, primIdx);
                    hitThickGlass = true;
                    const float3 geomNormal = safeNormalize(cross(
                        getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
                        getColumn(tr.positions, 2) - getColumn(tr.positions, 0)));
                    thickGlassNormal = geomNormal;
                    thickGlassDistance = candT;
                    thickGlassTint = glassFilterColor;
                    thickGlassParams = float4(tr.materialColors[2].x, thickness, 0.0, 0.0);
                    thickGlassDirection = (float3)0.0;

                    float3 mapped = (nrmSample.xyz * 255.0 - 128.0) / 127.0;
                    mapped.z = max(mapped.z, 0.01);
                    const float3 bitangent = cross(geomNormal, tr.tangent.xyz) * tr.tangent.w;
                    float3 microN = safeNormalize(tr.tangent.xyz * mapped.x + bitangent * mapped.y + geomNormal * mapped.z);

                    if (dot(microN, l) > 0.0)
                    {
                        microN = -microN;
                    }

                    const float3 exitN = dot(geomNormal, l) > 0.0 ? -geomNormal : geomNormal;
                    const float ior = tr.materialColors[2].x > 0.0
                        ? clamp(tr.materialColors[2].x, 1.0, 5.0)
                        : max(globalUniform.indexOfRefractionGlass, 1.0);
                    const float3 refr1 = refract(l, microN, 1.0 / ior);
                    const float3 refr2 = refract(refr1, exitN, ior);
                    if (dot(refr1, refr1) > 0.0 && dot(refr2, refr2) > 0.0)
                    {
                        thickGlassDirection = refr2;
                    }

                    // Continue so a closer perturbed thick-glass pane or closer opaque hit still wins.
                    continue;
                }

                // Thin or flat thick glass: filter in place and continue.
                thinTransmittance *= glassFilterColor;
                continue;
            }

            // Opaque hit: accept and stop search.
            hitOpaque = true;
            g_q2InlineRayQuery.CommitNonOpaqueTriangleHit();
            g_q2InlineRayQuery.Abort();
            break;
        }

        if (hitOpaque)
        {
            return (float3)0.0;
        }

        if (g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
        {
            if (!hitThickGlass || g_q2InlineRayQuery.CommittedRayT() < thickGlassDistance)
            {
                return (float3)0.0;
            }
        }

        if (!hitThickGlass)
        {
            // Miss or traversed only through thin/flat glass.
            return transmittance * thinTransmittance;
        }

        transmittance *= thinTransmittance * thickGlassTint;

        // Thick normal-mapped glass refracts the shadow ray and continues in a new segment.
        const float3 hitPoint = origin + l * thickGlassDistance;
        float3 paneNormal = thickGlassNormal;
        if (dot(paneNormal, l) > 0.0)
        {
            paneNormal = -paneNormal;
        }

        const float ior = thickGlassParams.x > 0.0
            ? clamp(thickGlassParams.x, 1.0, 5.0)
            : getIndexOfRefraction(MEDIA_TYPE_GLASS);
        const float3 insideDir = refract(l, paneNormal, 1.0 / ior);
        if (dot(insideDir, insideDir) == 0.0)
        {
            return (float3)0.0;
        }

        const float cosInside = max(-dot(insideDir, paneNormal), 0.1);
        origin = hitPoint + insideDir * (max(thickGlassParams.y, 0.0) / cosInside);
        dirOverride = thickGlassDirection;

        if (dot(end - origin, l) <= 0.0)
        {
            return transmittance;
        }
    }

    return transmittance;
}

#endif
