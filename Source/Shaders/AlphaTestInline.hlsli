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

float3 traceInlineShadowRay(uint surfInstCustomIndex, float3 start, float3 end, bool ignoreFirstPersonViewer)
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
}

#endif
