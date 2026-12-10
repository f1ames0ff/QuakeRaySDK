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

#ifndef LIGHT_SHAFTS_HLSLI_
#define LIGHT_SHAFTS_HLSLI_

#define MAX_LIGHT_SHAFTS 64

struct LightShaft_BT
{
    float4 positionRadius;
    float4 direction;
    float4 color;
    float4 cone;
    float4 tangentU;
    float4 tangentV;
    float4 surface;
    float4 emission;
    float4 source;
};

struct LightShaftParams_BT
{
    float4 sunDirection;
    float4 sunColor;
    float4 worldCenter;
    float4 worldHalfSizeInv;
    float4x4 shadowMapVP;
    float shadowMapDepthScale;
    float godRaysIntensity;
    float godRaysEccentricity;
    uint godRaysEnabled;
    float sunStepScale;
    uint lightShaftCount;
    float lightShaftIntensity;
    uint lightShaftSteps;
    LightShaft_BT lightShafts[MAX_LIGHT_SHAFTS];
    uint accumVolumeSizeX;
    uint accumVolumeSizeY;
    uint accumVolumeSizeZ;
    uint accumDebugMode;
    uint volumeActive;
    uint smokePuffCount;
    float smokeCurlStrength;
    float smokeDetailScale;
    float smokeWindSpeed;
    uint accumPad0; // 1 = half-res accum + H/V blur + 2x2 bilateral upscale; 0 = full-res
    uint accumPad1;
    uint accumPad2;
};

struct LightShaftVolumeParams_BT
{
    uint lightShaftCount;
    uint lightShaftSamples;
    uint volumeSizeX;
    uint volumeSizeY;
    uint volumeSizeZ;
    uint debugMode;
    uint rayBudget;
    uint lightListCapacity;
    uint tilesX;
    uint tilesY;
    uint zBins;
    uint lightListClusterCount;
    float mediumSigma;
    float mediumAlbedo;
    float mediumLocalScale;
    float mediumHistoryWeight;
    float4 worldCenter;
    float4 worldHalfSizeInv;
    float4 sunDirection;
    float4 sunColor;
    // .rgb: ambient medium emission; .w: explicit light-shaft / froxel-sun scattering density (1/m).
    float4 mediumEmissive;
    // .xyz: previous frame camera position; .w > 0.5 indicates transparencyFroxels were pre-populated.
    float4 prevCameraPosition;
    uint historyValid;
    uint sunEnabled;
    uint temporalEnabled;
    uint depthBoundsEnabled;
    uint smokePuffCount;
    uint smokeClusterCapacity;
    float smokeMacroScatteringScale;
    float smokeMacroExtinctionScale;
    float lightShaftIntensity;
    float smokeAnisotropyG;
    float smokeMultiScatterAtten;
    float smokeScatterAlbedo;
    LightShaft_BT lightShafts[MAX_LIGHT_SHAFTS];
};

bool shaftDirectionConeAllows(float3 origin, float3 direction, float outerCos, float3 center, float boundsRadius)
{
    const float directionLength2 = dot(direction, direction);
    if (directionLength2 <= 0.000001)
    {
        return true;
    }

    const float safeBounds = max(boundsRadius, 0.0);
    const float3 toCell = center - origin;
    const float cellDistance = length(toCell);
    if (cellDistance <= safeBounds + 0.001)
    {
        return true;
    }

    const float3 normalizedDirection = direction * rsqrt(directionLength2);
    const float cosAngle = clamp(dot(toCell / cellDistance, normalizedDirection), -1.0, 1.0);
    const float angle = acos(cosAngle);
    const float boundsAngle = asin(saturate(safeBounds / cellDistance));
    const float outerAngle = acos(clamp(outerCos, -1.0, 1.0));
    return angle <= outerAngle + boundsAngle + 0.05;
}

bool shaftConeAllows(const LightShaft_BT shaft, float3 center, float boundsRadius)
{
    return shaftDirectionConeAllows(shaft.positionRadius.xyz, shaft.direction.xyz, shaft.cone.y, center, boundsRadius);
}

float shaftFroxelNear(float volumeNear)
{
    return max(volumeNear, 0.05);
}

float shaftFroxelFar(float volumeNear, float volumeFar)
{
    return max(volumeFar, shaftFroxelNear(volumeNear) + 0.1);
}

float shaftFroxelSliceToDistance(float t, float nearPlane, float farPlane)
{
    const float n = shaftFroxelNear(nearPlane);
    const float f = shaftFroxelFar(nearPlane, farPlane);
    return n * pow(f / n, saturate(t));
}

float shaftFroxelDistanceToSlice(float dist, float nearPlane, float farPlane)
{
    const float n = shaftFroxelNear(nearPlane);
    const float f = shaftFroxelFar(nearPlane, farPlane);
    if (!(dist > n))
    {
        return 0.0;
    }
    if (dist >= f)
    {
        return 1.0;
    }
    return saturate(log(dist / n) / log(f / n));
}

int computeColumnMaxActiveSlice(Texture2D<float> boundsTex,
                                int2 column,
                                uint3 volumeSize,
                                float nearPlane,
                                float farPlane)
{
    const int2 maxCoord = int2((int)volumeSize.x - 1, (int)volumeSize.y - 1);
    float colMaxDepth = 0.0;

    [unroll]
    for (int dy = -1; dy <= 1; dy++)
    {
        [unroll]
        for (int dx = -1; dx <= 1; dx++)
        {
            const int2 c = clamp(column + int2(dx, dy), int2(0, 0), maxCoord);
            colMaxDepth = max(colMaxDepth, boundsTex.Load(int3(c, 0)));
        }
    }

    const float tMax = shaftFroxelDistanceToSlice(colMaxDepth, nearPlane, farPlane);
    return min((int)ceil(tMax * (float)volumeSize.z) + 2, (int)volumeSize.z - 1);
}

#endif
