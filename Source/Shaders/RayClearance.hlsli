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

#ifndef RAY_CLEARANCE_HLSLI_
#define RAY_CLEARANCE_HLSLI_

#define RAY_CLEARANCE_BIAS 2.5e-4

/* How far the ray runs before it meets the first surface it would otherwise
   hide behind, no farther than maxDistance: the virtual point past that
   surface would start the next ray inside it and tear the junction. */
float traceClearance(float3 origin, float3 direction, float maxDistance, uint cullMask)
{
    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = direction;
    rayDesc.TMin = 2.5e-5;
    rayDesc.TMax = maxDistance;

    g_q2InlineRayQuery.TraceRayInline(
        topLevelAS, RAY_FLAG_FORCE_OPAQUE | getAdditionalRayFlags(), cullMask, rayDesc);
    rayStatsAdd(RAY_STATS_CATEGORY_REFLECTION_REFRACTION, 1u);

    while (g_q2InlineRayQuery.Proceed())
    {
    }

    return g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT
        ? max(g_q2InlineRayQuery.CommittedRayT() - RAY_CLEARANCE_BIAS, 0.0)
        : maxDistance;
}

/* True if any surface matching cullMask lies in [tMin, maxDistance] along the ray.
   Used at liquid/wall junctions so a refracted or reflected ray pulled back along the
   incoming segment hits an adjacent wall instead of jumping behind it into the void. */
bool hasClearanceBlocker(float3 origin, float3 direction, float tMin, float maxDistance, uint cullMask)
{
    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = direction;
    rayDesc.TMin = tMin;
    rayDesc.TMax = maxDistance;

    g_q2InlineRayQuery.TraceRayInline(
        topLevelAS,
        RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH | getAdditionalRayFlags(),
        cullMask,
        rayDesc);
    rayStatsAdd(RAY_STATS_CATEGORY_REFLECTION_REFRACTION, 1u);

    while (g_q2InlineRayQuery.Proceed())
    {
    }

    return g_q2InlineRayQuery.CommittedStatus() == COMMITTED_TRIANGLE_HIT;
}

#endif
