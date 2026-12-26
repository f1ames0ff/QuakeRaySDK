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

bool q2InlineCutoutPassesInst(const ShGeometryInstance inst, const uint instCustomIndex, const uint primIndex,
                              const float2 texCoord)
{
    if (inst.materials0A == MATERIAL_NO_TEXTURE)
    {
        return true;
    }

    const float4 color =
        getTextureSampleLod(inst.materials0A, texCoord, 0.0) *
        inst.materialColors[0];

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
    if (inst.materials0B != MATERIAL_NO_TEXTURE)
    {
        transparency = getTextureSampleLod(inst.materials0B, texCoord, tintLod).a;
    }

    float overlayTransmission = 1.0;
    if (inst.materials1A != MATERIAL_NO_TEXTURE)
    {
        overlayTransmission = 1.0 - saturate(getTextureSampleLod(
            inst.materials1A, texCoord, tintLod).a);
    }

    return overlayTransmission * glassTransmissionFilter(tint, inst.materialColors[1].xyz, transparency);
}

bool q2InlineCutoutPasses(const ShTriangle tr, const uint instCustomIndex, const uint primIndex,
                          const float2 texCoord)
{
    if (tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE)
    {
        return true;
    }

    const float4 color =
        getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], texCoord, 0.0) *
        tr.materialColors[0];

    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_ALPHA_TRANSMISSION) != 0u)
    {
        uint h = instCustomIndex * 73856093u ^ primIndex * 19349663u ^ globalUniform.frameId * 83492791u;
        h ^= h >> 13;
        h *= 1274126177u;
        h ^= h >> 16;
        return float(h) * (1.0 / 4294967296.0) >= (1.0 - color.a);
    }

    return ((color.r + color.g + color.b) / 3.0 * color.a + color.a) >= ALPHA_INLINE_THRESHOLD;
}

float3 q2InlineGlassTransmission(const ShTriangle tr, const float2 texCoord, const float hitDistance)
{
    const float tintLod = clamp(log2(max(hitDistance, 0.025) / 3.2), 0.0, 4.0);
    float3 tint = tr.materialColors[0].rgb;
    if (tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] != MATERIAL_NO_TEXTURE)
    {
        tint *= getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], texCoord, tintLod).rgb;
    }

    float transparency = 1.0;
    if (tr.materials[0][MATERIAL_NORMAL_INDEX] != MATERIAL_NO_TEXTURE)
    {
        transparency = getTextureSampleLod(tr.materials[0][MATERIAL_NORMAL_INDEX], texCoord, tintLod).a;
    }

    float overlayTransmission = 1.0;
    if (tr.materials[1][MATERIAL_ALBEDO_ALPHA_INDEX] != MATERIAL_NO_TEXTURE)
    {
        overlayTransmission = 1.0 - saturate(getTextureSampleLod(
            tr.materials[1][MATERIAL_ALBEDO_ALPHA_INDEX], texCoord, tintLod).a);
    }

    return overlayTransmission * glassTransmissionFilter(tint, tr.materialColors[1].xyz, transparency);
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

    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(topLevelAS, rayFlags, cullMask, ray);

    while (query.Proceed())
    {
        if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)query.CandidateInstanceIndex();
        const int instCustom = (int)query.CandidateInstanceID();
        const int geomIdx = (int)query.CandidateGeometryIndex();
        const int primIdx = (int)query.CandidatePrimitiveIndex();

        const uint geomFlags = getGeometryInstanceFlagsOnly(instId, instCustom, geomIdx);
        const bool isGlass = (geomFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (geomFlags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        if (isGlass && ((geomFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u || !glassCutout))
        {
            query.CommitNonOpaqueTriangleHit();
            continue;
        }

        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];
        const float2 bary = query.CandidateTriangleBarycentrics();
        const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        const float2 texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));
        if (q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        payload.baryCoords = query.CommittedTriangleBarycentrics();
        payload.instIdAndIndex = packInstanceIdAndCustomIndex(
            (int)query.CommittedInstanceIndex(), (int)query.CommittedInstanceID());
        payload.geomAndPrimIndex = packGeometryAndPrimitiveIndex(
            (int)query.CommittedGeometryIndex(), (int)query.CommittedPrimitiveIndex());
        outHitT = query.CommittedRayT();
    }

    return payload;
}

#if defined(LIGHT_SAMPLE_METHOD) && LIGHT_SAMPLE_METHOD != LIGHT_SAMPLE_METHOD_NONE

struct InlineBentGlassHit
{
    bool hit;
    float distance;
    float3 normal;
    float4 params;
    float3 direction;
};

void q2InlineShadowFillBentGlass(const ShTriangle tr, const float4 nrmSample,
                                 const float3 inDir, const float hitDistance,
                                 const float thickness, out InlineBentGlassHit bent)
{
    bent.hit = true;
    bent.normal = safeNormalize(cross(
        getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
        getColumn(tr.positions, 2) - getColumn(tr.positions, 0)));
    bent.distance = hitDistance;
    bent.params = float4(tr.materialColors[2].x, thickness, 0.0, 0.0);
    bent.direction = (float3)0.0;

    float3 mapped = (nrmSample.xyz * 255.0 - 128.0) / 127.0;
    mapped.z = max(mapped.z, 0.01);
    const float3 bitangent = cross(bent.normal, tr.tangent.xyz) * tr.tangent.w;
    float3 microN = safeNormalize(tr.tangent.xyz * mapped.x + bitangent * mapped.y + bent.normal * mapped.z);
    if (dot(microN, inDir) > 0.0)
    {
        microN = -microN;
    }

    const float3 exitN = dot(bent.normal, inDir) > 0.0 ? -bent.normal : bent.normal;
    const float ior = tr.materialColors[2].x > 0.0 ? clamp(tr.materialColors[2].x, 1.0, 5.0)
                                                   : max(globalUniform.indexOfRefractionGlass, 1.0);
    const float3 refr1 = refract(inDir, microN, 1.0 / ior);
    const float3 refr2 = refract(refr1, exitN, ior);
    if (dot(refr1, refr1) > 0.0 && dot(refr2, refr2) > 0.0)
    {
        bent.direction = refr2;
    }
}

bool q2InlineShadowSampleGlass(const ShGeometryInstance inst, const float2 texCoord,
                               const float hitDistance, inout float3 transmittance,
                               out float4 nrmSample, out float thickness)
{
    const float tintLod = clamp(log2(max(hitDistance, 0.025) / 3.2), 0.0, 4.0);
    float3 tint = inst.materialColors[0].rgb;
    if (inst.materials0A != MATERIAL_NO_TEXTURE)
    {
        tint *= getTextureSampleLod(inst.materials0A, texCoord, tintLod).rgb;
    }

    thickness = max(inst.materialColors[2].y, 0.0);
    float transparency = 1.0;
    bool hasPerturbedNormal = false;
    nrmSample = float4(128.0 / 255.0, 128.0 / 255.0, 1.0, 1.0);
    if (inst.materials0B != MATERIAL_NO_TEXTURE)
    {
        const float4 nrmTintSample = getTextureSampleLod(inst.materials0B, texCoord, tintLod);
        transparency = nrmTintSample.a;
        if (thickness > 0.0)
        {
            nrmSample = (tintLod > 0.0)
                ? getTextureSampleLod(inst.materials0B, texCoord, 0.0)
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

    transmittance *= overlayTransmission * glassTransmissionFilter(tint, inst.materialColors[1].xyz, transparency);
    return thickness > 0.0 && hasPerturbedNormal;
}

bool q2InlineShadowAdvanceBentGlass(const InlineBentGlassHit bent, const float3 inDir,
                                    inout float3 origin, inout float3 dirOverride)
{
    const float3 hitPoint = origin + inDir * bent.distance;
    float3 paneNormal = bent.normal;
    if (dot(paneNormal, inDir) > 0.0)
    {
        paneNormal = -paneNormal;
    }

    const float ior = bent.params.x > 0.0
        ? clamp(bent.params.x, 1.0, 5.0)
        : getIndexOfRefraction(MEDIA_TYPE_GLASS);
    const float3 insideDir = refract(inDir, paneNormal, 1.0 / ior);
    if (dot(insideDir, insideDir) == 0.0)
    {
        return false;
    }

    const float cosInside = max(-dot(insideDir, paneNormal), 0.1);
    origin = hitPoint + insideDir * (max(bent.params.y, 0.0) / cosInside);
    dirOverride = bent.direction;
    return true;
}

float3 q2InlineShadowTraceCutout(const float3 start, const float3 dir,
                                const float tMin, const float tMax,
                                const uint baseRayFlags, const uint cullMask)
{
    RayDesc ray;
    ray.Origin = start;
    ray.Direction = dir;
    ray.TMin = tMin;
    ray.TMax = tMax;

    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    query.TraceRayInline(topLevelAS, baseRayFlags, cullMask, ray);

    while (query.Proceed())
    {
        if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)query.CandidateInstanceIndex();
        const int instCustom = (int)query.CandidateInstanceID();
        const int geomIdx = (int)query.CandidateGeometryIndex();
        const int primIdx = (int)query.CandidatePrimitiveIndex();
        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];

        float2 texCoord = (float2)0.0;
        if (inst.materials0A != MATERIAL_NO_TEXTURE)
        {
            const float2 bary = query.CandidateTriangleBarycentrics();
            const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
            texCoord = getSurfaceTexCoord(inst.flags, getTriangleLayer0TexCoord(inst, instCustom, primIdx, baryCoords));
        }
        if (q2InlineCutoutPassesInst(inst, uint(instCustom), uint(primIdx), texCoord))
        {
            query.CommitNonOpaqueTriangleHit();
            query.Abort();
            break;
        }
    }

    return (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? (float3)0.0 : (float3)1.0;
}

float3 q2InlineShadowTraceGlass(const float3 start, const float3 end,
                               const float eps, const float tMin,
                               const uint baseRayFlags, const uint cullMask)
{
    float3 origin = start;
    float3 dirOverride = (float3)0.0;
    float3 transmittance = (float3)1.0;
    const float maxRayRange = max(globalUniform.rayLength, 16.0);

    for (uint segment = 0u; segment < GLASS_SHADOW_MAX_SEGMENTS; segment++)
    {
        const float3 segDelta = end - origin;
        const float segMaxDist = length(segDelta);
        if (segMaxDist <= eps)
        {
            return transmittance;
        }

        const float3 l = (dot(dirOverride, dirOverride) > 0.0)
            ? dirOverride
            : (segDelta / segMaxDist);

        RayDesc ray;
        ray.Origin = origin;
        ray.Direction = l;
        ray.TMin = tMin;
        ray.TMax = max(min(segMaxDist - eps, maxRayRange), tMin);

        InlineBentGlassHit bent;
        bent.hit = false;
        bent.distance = 0.0;
        bent.normal = (float3)0.0;
        bent.params = (float4)0.0;
        bent.direction = (float3)0.0;

        float3 segTransmittance = (float3)1.0;
        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
        query.TraceRayInline(topLevelAS, baseRayFlags, cullMask, ray);

        while (query.Proceed())
        {
            if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
            {
                continue;
            }

            const int instId = (int)query.CandidateInstanceIndex();
            const int instCustom = (int)query.CandidateInstanceID();
            const int geomIdx = (int)query.CandidateGeometryIndex();
            const int primIdx = (int)query.CandidatePrimitiveIndex();
            const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];

            const bool isGlass = (inst.flags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
            const bool glassCutout = (inst.flags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
            if (isGlass && (inst.flags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
            {
                query.CommitNonOpaqueTriangleHit();
                query.Abort();
                break;
            }

            const bool needsTexCoord =
                (!isGlass || glassCutout ||
                 inst.materials0A != MATERIAL_NO_TEXTURE ||
                 inst.materials0B != MATERIAL_NO_TEXTURE ||
                 inst.materials1A != MATERIAL_NO_TEXTURE);
            float2 texCoord = (float2)0.0;
            if (needsTexCoord)
            {
                const float2 bary = query.CandidateTriangleBarycentrics();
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
                    query.CommitNonOpaqueTriangleHit();
                    query.Abort();
                    break;
                }
            }

            const float hitDistance = query.CandidateTriangleRayT();
            float4 nrmSample;
            float thickness;
            if (q2InlineShadowSampleGlass(inst, texCoord, hitDistance, segTransmittance, nrmSample, thickness))
            {
                const ShTriangle tr = getTriangle(instId, instCustom, geomIdx, primIdx);
                q2InlineShadowFillBentGlass(tr, nrmSample, l, hitDistance, thickness, bent);
                query.CommitNonOpaqueTriangleHit();
                query.Abort();
                break;
            }
        }

        if (!bent.hit)
        {
            if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
            {
                return (float3)0.0;
            }
            return transmittance * segTransmittance;
        }

        transmittance *= segTransmittance;
        if (!q2InlineShadowAdvanceBentGlass(bent, l, origin, dirOverride))
        {
            return (float3)0.0;
        }

        if (dot(end - origin, l) <= 0.0)
        {
            return transmittance;
        }
    }

    return transmittance;
}

float3 traceInlineShadowRayDirect(uint surfInstCustomIndex, float3 start, float3 end,
                                  bool ignoreFirstPersonViewer, uint sceneFeatureFlags)
{
    uint cullMask = getShadowCullMask(surfInstCustomIndex);
    if (ignoreFirstPersonViewer)
    {
        cullMask &= ~INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    const float3 delta = end - start;
    const float maxDistance = length(delta);
    const float eps = 2.5e-4 * globalUniform.sceneUnitsPerHostUnit;
    if (maxDistance <= eps)
    {
        return (float3)1.0;
    }

    const uint baseRayFlags = getAdditionalRayFlags();
    const float tMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    const float maxRayRange = max(globalUniform.rayLength, 16.0);
    const float tMax = max(min(maxDistance - eps, maxRayRange), tMin);
    const bool hasGlass = (sceneFeatureFlags & uint(SCENE_FEATURE_HAS_GLASS)) != 0u;
    const bool hasAlphaTested = (sceneFeatureFlags & uint(SCENE_FEATURE_HAS_ALPHA_TESTED)) != 0u;

    if (!hasGlass && !hasAlphaTested)
    {
        RayDesc ray;
        ray.Origin = start;
        ray.Direction = delta / maxDistance;
        ray.TMin = tMin;
        ray.TMax = tMax;

        RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER |
                 RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;
        query.TraceRayInline(topLevelAS, baseRayFlags, cullMask, ray);
        query.Proceed();
        return (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT) ? (float3)0.0 : (float3)1.0;
    }

    if (!hasGlass)
    {
        return q2InlineShadowTraceCutout(start, delta / maxDistance, tMin, tMax, baseRayFlags, cullMask);
    }

    return q2InlineShadowTraceGlass(start, end, eps, tMin, baseRayFlags, cullMask);
}

#endif

float3 traceInlineShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer)
{
#if defined(DIRECT_INLINE_SHADOW_QUERY)
    return traceInlineShadowRayDirect(
        surfInstCustomIndex, start, end, ignoreFirstPersonViewer, globalUniform.sceneFeatureParams.x);
#else
    uint cullMask = getShadowCullMask(surfInstCustomIndex);
    if (ignoreFirstPersonViewer)
    {
        cullMask &= ~INSTANCE_MASK_FIRST_PERSON_VIEWER;
    }

    const float3 delta = end - start;
    const float maxDistance = length(delta);
    const float eps = 2.5e-4 * globalUniform.sceneUnitsPerHostUnit;
    if (maxDistance <= eps)
    {
        return (float3)1.0;
    }

    RayDesc ray;
    ray.Origin = start;
    ray.Direction = delta / maxDistance;
    ray.TMin = 2.5e-5 * globalUniform.sceneUnitsPerHostUnit;
    ray.TMax = min(maxDistance - eps, max(globalUniform.rayLength, 16.0));

    float3 transmittance = (float3)1.0;
    RayQuery<RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER> query;
    query.TraceRayInline(topLevelAS, getAdditionalRayFlags(), cullMask, ray);

    while (query.Proceed())
    {
        if (query.CandidateType() != CANDIDATE_NON_OPAQUE_TRIANGLE)
        {
            continue;
        }

        const int instId = (int)query.CandidateInstanceIndex();
        const int instCustom = (int)query.CandidateInstanceID();
        const int geomIdx = (int)query.CandidateGeometryIndex();
        const int primIdx = (int)query.CandidatePrimitiveIndex();
        const ShGeometryInstance inst = geometryInstances[getGeometryIndex(instId, instCustom, geomIdx)];

        const bool isGlass = (inst.flags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (inst.flags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        if (isGlass && (inst.flags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u)
        {
            query.CommitNonOpaqueTriangleHit();
            query.Abort();
            break;
        }

        const bool needsTexCoord =
            (!isGlass || glassCutout ||
             inst.materials0A != MATERIAL_NO_TEXTURE ||
             inst.materials0B != MATERIAL_NO_TEXTURE ||
             inst.materials1A != MATERIAL_NO_TEXTURE);
        float2 texCoord = (float2)0.0;
        if (needsTexCoord)
        {
            const float2 bary = query.CandidateTriangleBarycentrics();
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
                query.CommitNonOpaqueTriangleHit();
                query.Abort();
                break;
            }
        }

        transmittance *= q2InlineGlassTransmissionInst(inst, texCoord, query.CandidateTriangleRayT());
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return (float3)0.0;
    }

    return transmittance;
#endif
}

#endif
