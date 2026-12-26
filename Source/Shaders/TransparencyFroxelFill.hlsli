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

#ifndef TRANSPARENCY_FROXEL_FILL_HLSLI_
#define TRANSPARENCY_FROXEL_FILL_HLSLI_

#define Q2_FROXEL_SHADOW_EPS 0.0025
#define Q2_FROXEL_GRID_SCAN 16u

uint shaftPcgHash(uint v)
{
    const uint state = v * 747796405u + 2891336453u;
    const uint word = ((state >> ((state >> 28u) + 4u)) ^ state) * 277803737u;
    return (word >> 22u) ^ word;
}

float shaftRand01(inout uint rng)
{
    rng = shaftPcgHash(rng);
    return (float)(rng & 0x00FFFFFFu) * (1.0 / 16777216.0);
}

uint froxelShadowMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld_Shadow != 0u)
        ? globalUniform.rayCullMaskWorld_Shadow
        : globalUniform.rayCullMaskWorld;
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

uint froxelSunSkyMask()
{
    const uint baseMask = (globalUniform.rayCullMaskWorld != 0u)
        ? globalUniform.rayCullMaskWorld
        : froxelShadowMask();
    return baseMask & ~uint(INSTANCE_MASK_GLASS | INSTANCE_MASK_REFRACT);
}

bool q2VolumeSceneUsesSkyGeometry()
{
    return ((globalUniform.rayCullMaskWorld & uint(INSTANCE_MASK_WORLD_2)) != 0u) &&
           ((globalUniform.rayCullMaskWorld_Shadow & uint(INSTANCE_MASK_WORLD_2)) == 0u);
}

bool froxelSunVisible(const float3 origin, const float3 toSun, const float maxDistance)
{
    const bool usesSky = q2VolumeSceneUsesSkyGeometry();
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS * 2.0))
    {
        return !usesSky;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = toSun;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = max(Q2_FROXEL_SHADOW_EPS * 2.0, maxDistance - Q2_FROXEL_SHADOW_EPS);

    query.TraceRayInline(topLevelAS, RAY_FLAG_NONE, froxelSunSkyMask(), rayDesc);

    while (query.Proceed())
    {
    }

    if (query.CommittedStatus() == COMMITTED_TRIANGLE_HIT)
    {
        return usesSky && ((query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u);
    }

    return !usesSky;
}

bool froxelShadowVisible(const float3 origin, const float3 dir, const float maxDistance)
{
    if (!(maxDistance > Q2_FROXEL_SHADOW_EPS * 2.0))
    {
        return true;
    }

    RayQuery<RAY_FLAG_FORCE_OPAQUE | RAY_FLAG_ACCEPT_FIRST_HIT_AND_END_SEARCH |
             RAY_FLAG_SKIP_CLOSEST_HIT_SHADER | RAY_FLAG_SKIP_PROCEDURAL_PRIMITIVES> query;

    RayDesc rayDesc;
    rayDesc.Origin = origin;
    rayDesc.Direction = dir;
    rayDesc.TMin = Q2_FROXEL_SHADOW_EPS;
    rayDesc.TMax = max(Q2_FROXEL_SHADOW_EPS, maxDistance - Q2_FROXEL_SHADOW_EPS);

    query.TraceRayInline(topLevelAS,
                         RAY_FLAG_NONE,
                         froxelShadowMask(),
                         rayDesc);

    while (query.Proceed())
    {
    }

    return query.CommittedStatus() == COMMITTED_NOTHING;
}

bool sampleLightVolumeShVisibilityAwareBox(
    const bool isCascade,
    const uint volumeIndex,
    const uint volumeTagId,
    const float3 boxOrigin,
    const float3 halfExtents,
    const float3 position,
    out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    const uint dim = isCascade ? Q2_LIGHT_VOLUME_DIM : Q2_LIGHT_VOLUME_LOCAL_DIM;
    const float3 cellSize3 = (halfExtents * 2.0) / float(dim);
    const float minCellSize = min(cellSize3.x, min(cellSize3.y, cellSize3.z));
    const float3 index = (position - boxOrigin) / cellSize3 + float(dim) * 0.5;

    int3 base;
    float3 frac;
    for (uint axis = 0u; axis < 3u; axis++)
    {
        const float baseValue = floor(index[axis] - 0.5);
        base[axis] = clamp(int(baseValue), 0, int(dim) - 2);
        frac[axis] = clamp(index[axis] - 0.5 - float(base[axis]), 0.0, 1.0);
    }

    const int3 gridBase = isCascade ? q2LightVolumeCascadeBaseCell(volumeIndex) : int3(0, 0, 0);
    const uint localVolumeStart = Q2_LIGHT_VOLUME_CASCADE_PROBE_COUNT +
        volumeIndex * Q2_LIGHT_VOLUME_PROBES_PER_LOCAL;

    const uint maxAtlasProbes = globalUniform.lightVolumeAtlasParams.w;
    const bool atlasReady = (globalUniform.lightVolumeAtlasParams.x > 0u && maxAtlasProbes > 0u);
    float weightSum = 0.0;

    for (uint dz = 0u; dz < 2u; dz++)
    {
        const float wz = dz != 0u ? frac.z : (1.0 - frac.z);
        for (uint dy = 0u; dy < 2u; dy++)
        {
            const float wy = dy != 0u ? frac.y : (1.0 - frac.y);
            for (uint dx = 0u; dx < 2u; dx++)
            {
                const float wx = dx != 0u ? frac.x : (1.0 - frac.x);
                const int3 cellCoord = gridBase + base + int3(int(dx), int(dy), int(dz));
                const uint probeIdx = isCascade
                    ? q2LightVolumeCascadeToroidalIndex(volumeIndex, cellCoord)
                    : (localVolumeStart + uint((cellCoord.z * int(dim) + cellCoord.y) * int(dim) + cellCoord.x));
                if (probeIdx >= Q2_LIGHT_VOLUME_TOTAL_PROBES)
                {
                    continue;
                }

                const ShLightVolumeProbe probe = lightVolumeProbes[probeIdx];
                const uint expectedTag = q2LightVolumePackCellTag(volumeTagId, cellCoord);
                const float validity = probe.meta.x;
                if (asuint(probe.meta.w) != expectedTag || !isfinite(validity) || !(validity > 0.0))
                {
                    continue;
                }

                const float3 probePos = isCascade
                    ? ((float3(cellCoord) + 0.5) * cellSize3.x)
                    : (boxOrigin - halfExtents + (float3(cellCoord) + 0.5) * cellSize3);

                float w = wx * wy * wz * min(validity, 1.0);
                const float3 toProbe = probePos - position;
                const float dist = length(toProbe);

                float dirMeanDist = probe.meta.y;
                float dirMeanDistSq = probe.meta.z;
                if (atlasReady && probeIdx < maxAtlasProbes && dist > 1e-4)
                {
                    const int2 tileOrigin = q2ProbeAtlasOrigin(probeIdx);
                    const float2 visUv = q2OctaEncode(-toProbe / dist);
                    const float2 visMoments = q2SampleOctaVisTile4Tap(tileOrigin, visUv);
                    if (isfinite(visMoments.x) && visMoments.x > 0.0)
                    {
                        dirMeanDist = visMoments.x;
                        dirMeanDistSq = isfinite(visMoments.y) ? visMoments.y : probe.meta.z;
                    }
                }

                if (isfinite(dirMeanDist) && dirMeanDist > 0.0 && dist > dirMeanDist)
                {
                    const float safeMeanSq = isfinite(dirMeanDistSq) ? dirMeanDistSq : (dirMeanDist * dirMeanDist);
                    const float minVar = (minCellSize * 0.05) * (minCellSize * 0.05);
                    const float variance = max(abs(safeMeanSq - dirMeanDist * dirMeanDist), minVar);
                    const float diff = dist - dirMeanDist;
                    const float chebyshev = variance / (variance + diff * diff);
                    w *= chebyshev * chebyshev * chebyshev;
                }

                if (w <= 0.015)
                {
                    continue;
                }

                // Opaque wall visibility guard prevents thin exterior walls from leaking outdoor
                // Light Volume irradiance into indoor fog cells.
                if (dist > Q2_FROXEL_SHADOW_EPS * 2.0 &&
                    !froxelShadowVisible(position, toProbe / dist, dist))
                {
                    continue;
                }

                for (uint band = 0u; band < 4u; band++)
                {
                    for (uint channel = 0u; channel < 3u; channel++)
                    {
                        outSh[band][channel] += probe.sh[band][channel] * w;
                    }
                }
                weightSum += w;
            }
        }
    }

    if (!(weightSum > 1e-4))
    {
        return false;
    }

    // Clamp renormalization floor so a single corner peeking past an occluder or Chebyshev attenuation
    // cannot be boosted back up to 100% intensity as an isolated bright froxel spot.
    const float invWeight = 1.0 / max(weightSum, 0.25);
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] *= invWeight;
        }
    }

    return true;
}

bool sampleLightVolumeShVisibilityAware(const float3 position, out float outSh[4][3])
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            outSh[band][channel] = 0.0;
        }
    }

    if (!(globalUniform.lightVolumeParams.x > 0.0))
    {
        return false;
    }

    float warmupWeight = 0.0;
    bool hasLocal = false;
    float localSh[4][3];
    const int local = q2LightVolumeFindLocalEx(position, warmupWeight);
    if (local >= 0)
    {
        const uint slot = uint(local);
        const float4 row0 = q2LightVolumeLocal[1u + slot * 2u];
        const float4 row1 = q2LightVolumeLocal[1u + slot * 2u + 1u];
        const uint tagId = q2LightVolumeLocalTagId(slot, row1.w);
        if (sampleLightVolumeShVisibilityAwareBox(false, slot, tagId, row0.xyz, row1.xyz,
                                                  position, localSh))
        {
            if (warmupWeight >= 0.999)
            {
                outSh = localSh;
                return true;
            }
            hasLocal = true;
        }
    }

    const int firstCascade = q2LightVolumeFindCascade(position);
    if (firstCascade >= 0)
    {
        for (uint cascade = uint(firstCascade); cascade < Q2_LIGHT_VOLUME_CASCADES; cascade++)
        {
            const float half = q2LightVolumeBounds(cascade) * 0.5;
            const float3 origin = q2LightVolumeCascadeOrigin(cascade);
            if (sampleLightVolumeShVisibilityAwareBox(true, cascade, cascade, origin, (float3)half,
                                                      position, outSh))
            {
                if (hasLocal)
                {
                    for (uint b = 0u; b < 4u; b++)
                    {
                        for (uint c = 0u; c < 3u; c++)
                        {
                            outSh[b][c] = lerp(outSh[b][c], localSh[b][c], warmupWeight);
                        }
                    }
                }
                return true;
            }
        }
    }

    if (hasLocal)
    {
        outSh = localSh;
        return true;
    }

    return false;
}

void writeInvalidFroxelProbe(const uint probeIndex)
{
    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            transparencyFroxels[probeIndex].sh[band][channel] = 0.0;
        }
    }
    transparencyFroxels[probeIndex].sh[0][0] = -1.0;
}

// The froxel's direct light: the sun (shadowed, cloud transmittance) and the two brightest
// Light Grid candidates (shadowed). Shared by the froxel fill and the fog's fallback when the
// fog volume and the froxel volume have different dimensions, so both see the same light.
// outSunE is the sun's irradiance towards the sun direction (0 when occluded or absent).
void accumulateFroxelSun(const float3 position, inout float sh[4][3], out float3 outSunE)
{
    outSunE = (float3)0.0;
    if (globalUniform.directionalLightExists == 0)
    {
        return;
    }

    const DirectionalLight sun = decodeAsDirectionalLight(lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET]);
    const LightSample sunSample = sampleDirectionalLight(sun, position, float2(0.5, 0.5));
    const float3 diff = sunSample.position - position;
    const float dist = length(diff);
    if (dist > 1e-5 && sunSample.dw > 0.0 && (getLuminance(sunSample.color) * sunSample.dw) > 1e-6)
    {
        const float3 toSun = diff / dist;
        if (froxelSunVisible(position, toSun, dist))
        {
            const float cloudTrans = getCloudSunTransmittance(position, toSun, true);
            outSunE = sunSample.color * (sunSample.dw * cloudTrans);
            q2TransparencyFroxelAccumulate(toSun, outSunE, sh);
        }
    }
}

// Top-2 Light Grid candidates by unshadowed luminance. With singleSample the pair is reduced to
// one stochastic pick proportional to luminance (weight sum / picked weight keeps the estimate
// unbiased), which the fog's temporal accumulation integrates, so the fallback costs one ray.
void accumulateFroxelGridLights(const float3 position, const bool singleSample, const uint rngSeed,
                                inout float sh[4][3])
{
    const int gridCell = q2GetLightGridCell(position);
    const uint gridCount = q2GetLightGridCount(gridCell);
    if (gridCount == 0u)
    {
        return;
    }

    const uint count = min(gridCount, Q2_FROXEL_GRID_SCAN);
    float bestLum[2] = { 0.0, 0.0 };
    float3 bestPos[2] = { (float3)0.0, (float3)0.0 };
    float3 bestRad[2] = { (float3)0.0, (float3)0.0 };

    for (uint i = 0u; i < count; i++)
    {
        const uint li = q2GetLightGridLight(gridCell, i);
        if (li == uint(LIGHT_INDEX_NONE) ||
            li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
            li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            continue;
        }

        float memberPdf = 1.0;
        const LightSample s = sampleLightNee(lightSources[li], position, float2(0.5, 0.5), float2(0.5, 0.5), memberPdf);
        const float3 lDiff = s.position - position;
        const float dist2 = dot(lDiff, lDiff);
        const float softCoreReg = dist2 / (dist2 + 0.25);
        const float dw = (memberPdf > 1e-6 ? (s.dw / memberPdf) : 0.0) * softCoreReg;
        const float lum = getLuminance(s.color) * dw;
        if (!(lum > 1e-6))
        {
            continue;
        }

        if (lum > bestLum[0])
        {
            bestLum[1] = bestLum[0];
            bestPos[1] = bestPos[0];
            bestRad[1] = bestRad[0];
            bestLum[0] = lum;
            bestPos[0] = s.position;
            bestRad[0] = s.color * dw;
        }
        else if (lum > bestLum[1])
        {
            bestLum[1] = lum;
            bestPos[1] = s.position;
            bestRad[1] = s.color * dw;
        }
    }

    uint first = 0u;
    uint last = 1u;
    float scale = 1.0;
    if (singleSample && bestLum[1] > 1e-6)
    {
        const float lumSum = bestLum[0] + bestLum[1];
        uint rng = rngSeed;
        const uint pick = (shaftRand01(rng) * lumSum < bestLum[0]) ? 0u : 1u;
        first = pick;
        last = pick;
        scale = lumSum / bestLum[pick];
    }
    else if (!singleSample && bestLum[1] <= bestLum[0] * 0.05)
    {
        last = 0u;
    }

    for (uint k = first; k <= last; k++)
    {
        if (bestLum[k] > 1e-6)
        {
            const float3 diff = bestPos[k] - position;
            const float dist = length(diff);
            if (dist > 1e-5)
            {
                const float3 toLight = diff / dist;
                if (froxelShadowVisible(position, toLight, dist))
                {
                    float3 rad = bestRad[k] * scale;
                    const float contribLum = getLuminance(rad);
                    if (contribLum > 16.0)
                    {
                        rad *= 16.0 / contribLum;
                    }
                    q2TransparencyFroxelAccumulate(toLight, rad, sh);
                }
            }
        }
    }
}

// Fills this thread's froxel probe and returns its L0 coefficients split into the total and the
// sun's share (outSunSh0 = sunE * Y00), so the fog can drop the sun it already scatters itself.
bool fillTransparencyFroxelSh(const uint3 cell, const uint3 froxelDim,
                              out float3 outSh0, out float3 outSunSh0)
{
    outSh0 = (float3)0.0;
    outSunSh0 = (float3)0.0;
    const uint probeIndex = (cell.z * froxelDim.y + cell.y) * froxelDim.x + cell.x;

    if (!(globalUniform.lightVolumeParams.x > 0.5))
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    const float3 position = q2TransparencyFroxelCellWorldPos(cell, froxelDim);
    const float3 fromCam = position - globalUniform.cameraPosition.xyz;
    const float camDist = length(fromCam);
    if (camDist > Q2_FROXEL_SHADOW_EPS * 2.0 &&
        !froxelShadowVisible(globalUniform.cameraPosition.xyz, fromCam / camDist, camDist))
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    float sh[4][3];
    const bool hasVolume = sampleLightVolumeShVisibilityAware(position, sh) && isfinite(sh[0][0]);
    if (!hasVolume)
    {
        writeInvalidFroxelProbe(probeIndex);
        return false;
    }

    float3 sunE;
    accumulateFroxelSun(position, sh, sunE);
    accumulateFroxelGridLights(position, false, 0u, sh);

    for (uint band = 0u; band < 4u; band++)
    {
        for (uint channel = 0u; channel < 3u; channel++)
        {
            const float value = isfinite(sh[band][channel]) ? sh[band][channel] : 0.0;
            transparencyFroxels[probeIndex].sh[band][channel] =
                (band == 0u) ? max(value, 0.0) : value;
        }
    }

    outSh0 = float3(
        max(isfinite(sh[0][0]) ? sh[0][0] : 0.0, 0.0),
        max(isfinite(sh[0][1]) ? sh[0][1] : 0.0, 0.0),
        max(isfinite(sh[0][2]) ? sh[0][2] : 0.0, 0.0));
    outSunSh0 = min(sunE * 0.282095, outSh0);
    return true;
}

#endif // TRANSPARENCY_FROXEL_FILL_HLSLI_
