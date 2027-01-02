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

#ifndef LIGHT_HLSLI_
#define LIGHT_HLSLI_
#include "AliasTable.hlsli"
#include "Random.hlsli"

#ifndef QR_DIRECT_SPEC_AREA_LIGHTS
#define QR_DIRECT_SPEC_AREA_LIGHTS 2u
#endif

struct DirectionalLight
{
    float3 direction;
    float angularRadius;
    float3 color;
};

struct SphereLight
{
    float3 center;
    float radius;
    float3 color;
    float3 normal;
};

struct TriangleLight
{
    float3 position[3];
    float3 normal;
    float area;
    float3 color;
};

#define MAX_TEXTURED_AREA_LIGHT_VERTS 8

struct TexturedAreaLight
{
    float3 A;
    float3 B;
    float3 C;
    float3 normal;
    float area;
    float textureIndex;
    float meanEmiss;
    float coneCosInner;
    float coneCosOuter;
    float projector;
    int numVerts;
    float2 uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS];
    float3 color;
};

struct SpotLight
{
    float3 center;
    float radius;
    float3 direction;
    float cosAngleInner;
    float3 color;
    float cosAngleOuter;
};

struct DtalGroupLight
{
    uint   memberBase;
    uint   memberCount;
    float  reach;
    float  meanEmiss;
    float  area;
    float  estimatedPower;
    float  boundsRadius;
    float3 center;
    float3 normal;
    float3 color;
    float  coneCosInner;
    float  coneCosOuter;
    float  textureIndex;
    float  projector;
};

DirectionalLight decodeAsDirectionalLight(const ShLightEncoded encoded)
{
    DirectionalLight l;
    l.direction = encoded.data_0.xyz;
    l.angularRadius = encoded.data_0.w;
    l.color = encoded.color;

    return l;
}

SphereLight decodeAsSphereLight(const ShLightEncoded encoded)
{
    SphereLight l;
    l.center = encoded.data_0.xyz;
    l.radius = encoded.data_0.w;
    l.color = encoded.color;
    l.normal = encoded.data_1.xyz;

    return l;
}

TriangleLight decodeAsTriangleLight(const ShLightEncoded encoded)
{
    TriangleLight l;
    l.position[0] = encoded.data_0.xyz;
    l.position[1] = encoded.data_1.xyz;
    l.position[2] = encoded.data_2.xyz;
    l.color = encoded.color;

    l.normal = float3(
        encoded.data_0.w,
        encoded.data_1.w,
        encoded.data_2.w
    );
    float len = length(l.normal);
    l.normal /= len;
    l.area = len * 0.5;

    return l;
}

TexturedAreaLight decodeAsTexturedAreaLight(const ShLightEncoded encoded)
{
    TexturedAreaLight l;
    l.A = encoded.data_0.xyz;
    l.textureIndex = encoded.data_0.w;
    l.B = encoded.data_1.xyz;
    l.meanEmiss = encoded.data_1.w;
    l.C = encoded.data_2.xyz;
    l.numVerts = clamp((int)encoded.data_2.w, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    l.uvVerts[0] = encoded.data_3.xy;
    l.uvVerts[1] = encoded.data_3.zw;
    l.uvVerts[2] = encoded.data_4.xy;
    l.uvVerts[3] = encoded.data_4.zw;
    l.uvVerts[4] = encoded.data_5.xy;
    l.uvVerts[5] = encoded.data_5.zw;
    l.uvVerts[6] = encoded.data_6.xy;
    l.uvVerts[7] = encoded.data_6.zw;
    l.normal = encoded.data_7.xyz;
    l.area = encoded.data_7.w;
    l.color = encoded.color;
    l.coneCosInner = encoded.coneCosInner;
    l.coneCosOuter = encoded.coneCosOuter;
    l.projector = encoded.projector;

    return l;
}

DtalGroupLight decodeAsDtalGroupLight(const ShLightEncoded encoded)
{
    DtalGroupLight l;
    l.memberBase = asuint(encoded.data_0.x);
    l.memberCount = asuint(encoded.data_0.y);
    l.reach = encoded.data_0.z;
    l.textureIndex = encoded.data_0.w;
    l.meanEmiss = encoded.data_1.x;
    l.area = encoded.data_1.y;
    l.estimatedPower = encoded.data_1.z;
    l.boundsRadius = encoded.data_1.w;
    l.center = encoded.data_2.xyz;
    l.projector = encoded.data_2.w;
    l.normal = encoded.data_7.xyz;
    l.color = encoded.color;
    l.coneCosInner = encoded.coneCosInner;
    l.coneCosOuter = encoded.coneCosOuter;

    return l;
}

SpotLight decodeAsSpotLight(const ShLightEncoded encoded)
{
    SpotLight l;
    l.center = encoded.data_0.xyz;
    l.radius = encoded.data_0.w;
    l.direction = encoded.data_1.xyz;
    l.color = encoded.color;
    l.cosAngleInner = encoded.data_2.x;
    l.cosAngleOuter = encoded.data_2.y;

    return l;
}

float getPolySpotFactor(const float3 lightNormal, const float3 lightToSurf)
{
    float ll = max(dot(lightNormal, lightToSurf), 0.0);
    return pow(ll, globalUniform.polyLightSpotlightFactor);
}

float getSpotFactor(float cosA, float cosAInner, float cosAOuter)
{
    return square(smoothstep(cosAOuter, cosAInner, cosA));
}

float isSphereInFront(const float3 planeNormal, const float3 planePos, const float3 sphereCenter, float sphereRadius)
{
    return (float)(dot(planeNormal, sphereCenter - planePos) > -sphereRadius);
}



float getGeometryFactor(const float3 lightNormal, const float3 lightToSurface, float surfaceToLightDistance)
{
    return abs(dot(lightNormal, lightToSurface)) / square(surfaceToLightDistance);
}
float getGeometryFactorClamped(const float3 lightNormal, const float3 lightToSurface, float surfaceToLightDistance)
{
    return max(0.0, dot(lightNormal, lightToSurface)) * safePositiveRcp(square(surfaceToLightDistance));
}

bool isSdrLightingMode()
{
    return globalUniform.sdrLightingParams.x > 0.0;
}

float sdrEffectiveDistanceSq(float dist)
{
    return max(globalUniform.sdrLightingParams.y, 0.25) + 0.85 * max(dist, 0.0);
}

float sdrEffectiveDistance(float dist)
{
    return sqrt(sdrEffectiveDistanceSq(dist));
}

float q2EvalReachWindow(float dist, float reach)
{
    if (!(reach > 0.0))
    {
        return 1.0;
    }
    if (!(dist < reach))
    {
        return 0.0;
    }
    const float x = saturate(dist / reach);
    const float x2 = x * x;
    const float w = saturate(1.0 - x2 * x2);
    return w * w;
}

float q2DecodeLightReach(const ShLightEncoded encoded)
{
    switch (encoded.lightType)
    {
        case LIGHT_TYPE_SPHERE:
        case LIGHT_TYPE_SPOT:
            return max(encoded.data_1.w, 0.0);
        case LIGHT_TYPE_TRIANGLE:
            return max(encoded.data_3.x, 0.0);
        case LIGHT_TYPE_TEXTURED_AREA:
            return (encoded.projector > 0.5)
                ? max(encoded.projector - 1.0, 0.0)
                : max(-encoded.projector, 0.0);
        case LIGHT_TYPE_DTAL_GROUP:
            return max(encoded.data_0.z, 0.0);
        default:
            return 0.0;
    }
}

float safeSolidAngle(float a)
{
    return a > 0.0 && !isnan(a) && !isinf(a) ? clamp(a, 0.0, 4.0 * M_PI) : 0.0;
}

float calcSolidAngleForSphere(float sphereRadius, float distanceToSphereCenter)
{
    const float effDist = isSdrLightingMode()
        ? sdrEffectiveDistance(distanceToSphereCenter)
        : distanceToSphereCenter;
    float sinTheta = sphereRadius / max(sphereRadius, effDist);
    float cosTheta = sqrt(1.0 - sinTheta * sinTheta);
    return safeSolidAngle(2 * M_PI * (1.0 - cosTheta));
}

#define DTAL_MIN_DISTANCE 0.025

float calcSolidAngleForArea(float area, const float3 areaPosition, const float3 areaNormal, const float3 surfPosition)
{
    const DirectionAndLength areaLightToSurf = calcDirectionAndLength(areaPosition, surfPosition);
    const float areaReg = max(area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float cosNL = abs(dot(areaNormal, areaLightToSurf.dir));
    const float distSq = isSdrLightingMode()
        ? sdrEffectiveDistanceSq(areaLightToSurf.len)
        : square(areaLightToSurf.len);
    return safeSolidAngle(area * cosNL * safePositiveRcp(distSq + areaReg));
}

float getTexturedAreaLightDw(float area, const float3 lightNormal, const float3 lightToSurf, float distance)
{
    const float cosNL = max(dot(lightNormal, lightToSurf), 0.0);
    const float dist = max(distance, DTAL_MIN_DISTANCE);
    const float areaReg = max(area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(dist) : square(dist);
    const float dw = area * cosNL * safePositiveRcp(distSq + areaReg);

    return (isnan(dw) || isinf(dw) || dw < 0.0) ? 0.0 : dw;
}

float q2CapAreaLightSolidAngle(const float lightArea, const float dw)
{
    const float dwCap = 0.5 * lerp(1.0, M_PI, saturate(lightArea * 2.0));
    if (dw > dwCap)
    {
        const float excess = dw - dwCap;
        return dwCap + excess / (1.0 + excess / dwCap);
    }
    return dw;
}

void decodeTexturedAreaDiskProxy(const ShLightEncoded encoded,
                                 out float3 outCenter,
                                 out float3 outUnitN,
                                 out float outArea,
                                 out float outRadius,
                                 out float outMeanEmiss,
                                 out float2 outMidUv)
{
    outArea = max(encoded.data_7.w, 1e-6);
    outRadius = max(sqrt(outArea * (1.0 / M_PI)), DTAL_MIN_DISTANCE);
    outUnitN = safeNormalize(encoded.data_7.xyz);
    outMeanEmiss = encoded.data_1.w;

    const float rawNumVerts = encoded.data_2.w;
    const int numVerts = clamp((int)rawNumVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    float2 uvSum = encoded.data_3.xy;
    float uvCount = 1.0;
    if (numVerts >= 2)
    {
        uvSum += encoded.data_3.zw;
        uvCount = 2.0;
    }
    if (numVerts >= 3)
    {
        uvSum += encoded.data_4.xy;
        uvCount = 3.0;
    }
    if (numVerts >= 4)
    {
        uvSum += encoded.data_4.zw;
        uvCount = 4.0;
    }
    outMidUv = uvSum * (1.0 / uvCount);

    const uint packedExt16 = (rawNumVerts >= 3.0)
        ? uint(max(rawNumVerts - floor(rawNumVerts), 0.0) * 131072.0 + 0.5)
        : 0u;
    const bool hasPackedCenter =
        ((packedExt16 & 0xFFu) > 0u && ((packedExt16 >> 8u) & 0xFFu) > 0u);

    if (hasPackedCenter)
    {
        // LightManager::EncodeTexturedAreaLocalObb packs metric offsets along (uAxis, vAxis).
        const float3 uAxisRaw = encoded.data_0.xyz - outUnitN * dot(encoded.data_0.xyz, outUnitN);
        const float uLenSq = dot(uAxisRaw, uAxisRaw);
        const float3 uAxis = (uLenSq > 1e-10)
            ? (uAxisRaw * rsqrt(uLenSq))
            : getColumn(getONB(outUnitN), 0);
        const float3 vAxis = normalize(cross(outUnitN, uAxis));
        const float midU = f16tof32(encoded.__pad0 & 0xFFFFu);
        const float midV = f16tof32(encoded.__pad0 >> 16u);
        outCenter = encoded.data_2.xyz + uAxis * midU + vAxis * midV;
    }
    else
    {
        outCenter = encoded.data_2.xyz + encoded.data_0.xyz * outMidUv.x + encoded.data_1.xyz * outMidUv.y;
    }
}



float getLightColorWeight(const float3 color)
{
    return clamp(getLuminance(color) * 0.1 + 0.9, 1.0, 10.0);
}

float getDirectionalLightWeight(const SphereLight l, const float3 cellCenter, float cellRadius)
{
    return
        getLightColorWeight(l.color);
}

float getSphereLightWeight(const SphereLight l, const float3 cellCenter, float cellRadius)
{
    return
        getLightColorWeight(l.color) *
        calcSolidAngleForSphere(l.radius, max(length(l.center - cellCenter), cellRadius));
}

float getTriangleLightWeight(const TriangleLight l, const float3 cellCenter, float cellRadius)
{
    const float3 triCenter =
        l.position[0] / 3.0 +
        l.position[1] / 3.0 +
        l.position[2] / 3.0;

    const float aprxTriRadius =
        length(l.position[0] - triCenter) / 3.0 +
        length(l.position[1] - triCenter) / 3.0 +
        length(l.position[2] - triCenter) / 3.0;

    return
        getLightColorWeight(l.color) *
        calcSolidAngleForSphere(aprxTriRadius, max(length(triCenter - cellCenter), cellRadius)) *
        isSphereInFront(l.normal, triCenter, cellCenter, cellRadius);
}

float3 texturedAreaLightWorldPos(const TexturedAreaLight l, const float2 uv)
{
    return l.C + l.A * uv.x + l.B * uv.y;
}

float2 getTexturedAreaLightCenterUv(const TexturedAreaLight l)
{
    float2 uvCenter = (float2)0.0;
    for (int i = 0; i < l.numVerts; i++)
    {
        uvCenter += l.uvVerts[i];
    }
    return uvCenter / max((float)l.numVerts, 1.0);
}

float3 getTexturedAreaLightCenter(const TexturedAreaLight l)
{
    return texturedAreaLightWorldPos(l, getTexturedAreaLightCenterUv(l));
}

float getTexturedAreaLightMaxRadiusSq(const TexturedAreaLight l, const float2 uvCenter)
{
    float maxDistSq = 0.0;
    for (int i = 0; i < l.numVerts; i++)
    {
        const float2 duv = l.uvVerts[i] - uvCenter;
        const float3 d = l.A * duv.x + l.B * duv.y;
        maxDistSq = max(maxDistSq, dot(d, d));
    }
    return maxDistSq;
}

float2 sampleConvexPolygon(const float2 verts[MAX_TEXTURED_AREA_LIGHT_VERTS], int numVerts, float u1, float u2)
{
    if (numVerts < 3)
    {
        return verts[0];
    }

    float triArea[MAX_TEXTURED_AREA_LIGHT_VERTS - 2];
    float totalArea = 0.0;
    for (int i = 0; i < numVerts - 2; i++)
    {
        const float2 e1 = verts[i + 1] - verts[0];
        const float2 e2 = verts[i + 2] - verts[0];
        triArea[i] = 0.5 * abs(e1.x * e2.y - e1.y * e2.x);
        totalArea += triArea[i];
    }
    totalArea = max(totalArea, 1e-8);

    float r = u1 * totalArea;
    int t = numVerts - 3;
    float acc = 0.0;
    for (int i = 0; i < numVerts - 2; i++)
    {
        acc += triArea[i];
        if (r <= acc)
        {
            t = i;
            break;
        }
    }

    const float accBefore = acc - triArea[t];
    const float uTri = clamp((r - accBefore) / max(triArea[t], 1e-8), 0.0, 1.0);

    const float beta  = 1.0 - sqrt(uTri);
    const float gamma = (1.0 - beta) * u2;
    const float alpha = 1.0 - beta - gamma;

    return alpha * verts[0] + beta * verts[t + 1] + gamma * verts[t + 2];
}

float getTexturedAreaLightWeight(const TexturedAreaLight l, const float3 cellCenter, float cellRadius)
{
    const float2 uvCenter = getTexturedAreaLightCenterUv(l);
    const float3 center = texturedAreaLightWorldPos(l, uvCenter);

    if (!(dot(l.normal, cellCenter - center) > -cellRadius))
    {
        return 0.0;
    }

    const float aprxRadius = sqrt(getTexturedAreaLightMaxRadiusSq(l, uvCenter));

    return
        getLightColorWeight(l.color) * l.meanEmiss *
        calcSolidAngleForSphere(aprxRadius, max(length(center - cellCenter), cellRadius));
}

float getSpotLightWeight(const SpotLight l, const float3 cellCenter, float cellRadius)
{
    return
        getLightColorWeight(l.color) *
        calcSolidAngleForSphere(l.radius, max(length(l.center - cellCenter), cellRadius)) *
        isSphereInFront(l.direction, l.center, cellCenter, cellRadius);
}

float getDtalGroupWeight(const ShLightEncoded encoded, const float3 cellCenter, float cellRadius)
{
    const DtalGroupLight l = decodeAsDtalGroupLight(encoded);

    return
        getLightColorWeight(l.color) * max(l.meanEmiss, 0.05) *
        calcSolidAngleForSphere(max(l.boundsRadius, 2.5e-5), max(length(l.center - cellCenter), cellRadius));
}




struct LightSample
{
    float3 position;
    float3 color;
    float dw;
};

LightSample emptyLightSample()
{
    LightSample r;
    r.position = (float3)0.0;
    r.color = (float3)0.0;
    r.dw = 0;
    return r;
}

LightSample sampleDirectionalLight(const DirectionalLight l, const float3 surfPosition, const float2 pointRnd)
{
    float3 lightNormal;
    {
        const float diskRadiusAtUnit = sin(max(0.01, l.angularRadius));
        const float2 disk = sampleDisk(diskRadiusAtUnit, pointRnd.x, pointRnd.y);
        const float3x3 basis = getONB(l.direction);

        lightNormal = normalize(l.direction + getColumn(basis, 0) * disk.x + getColumn(basis, 1) * disk.y);
    }

    LightSample r;
    const float sunDist = max(globalUniform.rayLength, 16.0);
    r.position = surfPosition - lightNormal * sunDist;
    r.color = isSdrLightingMode() ? (l.color * 0.42) : l.color;
    r.dw = 1.0;

    return r;
}

LightSample sampleSphereLight(const SphereLight l, const float3 surfPosition, const float2 pointRnd)
{
    const DirectionAndLength toLightCenter = calcDirectionAndLength(surfPosition, l.center);

    float ltHsOneOverPdf;
    const float3 lightNormal = sampleOrientedHemisphere(-toLightCenter.dir, pointRnd.x, pointRnd.y, ltHsOneOverPdf);

    LightSample r;
    r.position = l.center + lightNormal * l.radius;
    r.color = isSdrLightingMode() ? (l.color * globalUniform.sdrLightingParams.x) : l.color;
    r.dw = calcSolidAngleForSphere(l.radius, toLightCenter.len);

    return r;
}

LightSample sampleTriangleLight(const TriangleLight l, const float3 surfPosition, const float2 pointRnd)
{
    LightSample r;
    r.position = sampleTriangle(l.position[0], l.position[1], l.position[2], pointRnd.x, pointRnd.y);
    r.color = l.color * getPolySpotFactor(l.normal, normalize(surfPosition - r.position));
    if (isSdrLightingMode())
    {
        r.color *= globalUniform.sdrLightingParams.x;
    }
    r.dw = calcSolidAngleForArea(l.area, r.position, l.normal, surfPosition);

    return r;
}

bool getTalCdfUv(const uint textureIndex, const float rnd, const float2 jitter, out float2 uv)
{
    const uint entryCount = (uint)TAL_CDF_LUT_ENTRIES;
    const uint index = min((uint)(rnd * (float)entryCount), entryCount - 1u);
    const uint packed = talCdf[textureIndex * entryCount + index];

    if (packed == TAL_CDF_EMPTY_ENTRY)
    {
        return false;
    }

    const float2 texSize = (float2)getTextureSize(textureIndex, 0);
    const float2 cellSize = 1.0 / min(texSize, (float2)TAL_CDF_GRID_MAX_SIZE);

    uv = float2((float)(packed & 0xFFFFu), (float)(packed >> 16u)) * (1.0 / 65535.0) + (jitter - 0.5) * cellSize;
    return true;
}

bool isUvInsideConvexPolygon(const float2 verts[MAX_TEXTURED_AREA_LIGHT_VERTS], const int numVerts, const float2 uv)
{
    if (numVerts < 3)
    {
        return true;
    }

    float sign = 0.0;
    for (int i = 0; i < numVerts; i++)
    {
        const float2 a = verts[i];
        const float2 b = verts[(i + 1) % numVerts];

        const float cross = (b.x - a.x) * (uv.y - a.y) - (b.y - a.y) * (uv.x - a.x);

        if (cross != 0.0)
        {
            if (sign == 0.0)
            {
                sign = cross > 0.0 ? 1.0 : -1.0;
            }
            else if (cross * sign < 0.0)
            {
                return false;
            }
        }
    }

    return true;
}

void getTalUvTiles(const TexturedAreaLight l, out float2 tileMin, out float2 tileMax)
{
    float2 uvMin = l.uvVerts[0];
    float2 uvMax = l.uvVerts[0];

    const int vertCount = min((int)l.numVerts, MAX_TEXTURED_AREA_LIGHT_VERTS);

    for (int i = 1; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i >= vertCount)
        {
            break;
        }

        uvMin = min(uvMin, l.uvVerts[i]);
        uvMax = max(uvMax, l.uvVerts[i]);
    }

    tileMin = floor(uvMin);
    tileMax = max(ceil(uvMax) - 1.0, tileMin);
}

float evalProjectedPolygonSpotFactor(const float2 poly2D[MAX_TEXTURED_AREA_LIGHT_VERTS],
                                     int verts,
                                     float2 p,
                                     float softRatio)
{
    if (verts < 3)
    {
        return 0.0;
    }

    float minApothem = 1e30;
    float d1 = 1e30;
    float d2 = 1e30;
    float2 n1 = (float2)0.0;
    float2 n2 = (float2)0.0;

    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i >= verts)
        {
            break;
        }

        const float2 va = poly2D[i];
        const float2 vb = poly2D[(i + 1 < verts) ? (i + 1) : 0];
        const float2 edge = vb - va;
        const float edgeLen2 = dot(edge, edge);
        if (!(edgeLen2 > 1e-12))
        {
            continue;
        }

        const float invLen = rsqrt(edgeLen2);
        const float c0 = edge.x * (-va.y) - edge.y * (-va.x);
        const float cP = edge.x * (p.y - va.y) - edge.y * (p.x - va.x);
        const float orient = (c0 >= 0.0) ? 1.0 : -1.0;
        const float dist = (cP * orient) * invLen;
        if (!(dist > 0.0))
        {
            return 0.0;
        }

        minApothem = min(minApothem, abs(c0) * invLen);
        const float2 inwardNormal = float2(-edge.y, edge.x) * (orient * invLen);

        if (dist < d1)
        {
            d2 = d1;
            n2 = n1;
            d1 = dist;
            n1 = inwardNormal;
        }
        else if (dist < d2)
        {
            d2 = dist;
            n2 = inwardNormal;
        }
    }

    if (!(minApothem < 1e20))
    {
        return 0.0;
    }

    const float featherWidth = saturate(softRatio) * minApothem;
    if (!(featherWidth > 1e-6))
    {
        return 1.0;
    }

    float borderPenetration = max(featherWidth - d1, 0.0);
    if (d1 < featherWidth && d2 < featherWidth)
    {
        const float u1 = featherWidth - d1;
        const float u2 = featherWidth - d2;
        const float c = clamp(dot(n1, n2), -0.99, 0.99);
        if (u2 - c * u1 <= 0.0)
        {
            borderPenetration = u1;
        }
        else if (u1 - c * u2 <= 0.0)
        {
            borderPenetration = u2;
        }
        else
        {
            const float num = max(u1 * u1 + u2 * u2 - 2.0 * c * u1 * u2, 0.0);
            borderPenetration = sqrt(num / max(1.0 - c * c, 1e-4));
        }
    }

    return square(smoothstep(0.0, 1.0, saturate(1.0 - borderPenetration / featherWidth)));
}

LightSample sampleProjectedAreaLight(const TexturedAreaLight l, const float3 surfPosition, const float2 pointRnd)
{
    LightSample r;
    r.position = surfPosition;
    r.color = float3(0.0, 0.0, 0.0);
    r.dw = 0.0;

    const float3 center = getTexturedAreaLightCenter(l);
    const float3 centerToSurf = surfPosition - center;
    const float h = dot(l.normal, centerToSurf);
    if (!(h > 1e-4))
    {
        return r;
    }

    const int verts = clamp(l.numVerts, 1, MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (verts < 3)
    {
        return r;
    }

    float3 uAxis = l.A - l.normal * dot(l.A, l.normal);
    const float uLen2 = dot(uAxis, uAxis);
    if (uLen2 > 1e-10)
    {
        uAxis *= rsqrt(uLen2);
    }
    else
    {
        uAxis = getColumn(getONB(l.normal), 0);
    }
    const float3 vAxis = normalize(cross(l.normal, uAxis));

    float2 poly2D[MAX_TEXTURED_AREA_LIGHT_VERTS];
    float maxRadiusSq = 0.0;

    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i >= verts)
        {
            break;
        }
        const float3 cornerOffset = texturedAreaLightWorldPos(l, l.uvVerts[i]) - center;
        const float2 p2 = float2(dot(cornerOffset, uAxis), dot(cornerOffset, vAxis));
        poly2D[i] = p2;
        maxRadiusSq = max(maxRadiusSq, dot(p2, p2));
    }

    const float maskRadius = sqrt(maxRadiusSq);
    if (!(maskRadius > 2.5e-6))
    {
        return r;
    }

    const float angleOuter = max(acos(clamp(l.coneCosOuter, 0.001, 1.0)), 1e-3);
    const float angleInner = max(acos(clamp(l.coneCosInner, 0.001, 1.0)), 1e-3);
    const float softRatio = clamp((angleOuter - angleInner) / angleOuter, 0.0, 1.0);
    const float maskLod = softRatio * 8.0;
    const float focal = maskRadius / tan(angleOuter);
    const float hApex = h + focal;
    const float3 tangentOffset = centerToSurf - l.normal * h;
    const float2 proj2D = float2(dot(tangentOffset, uAxis), dot(tangentOffset, vAxis)) * (focal / hApex);

    if (dot(proj2D, proj2D) > maxRadiusSq)
    {
        return r;
    }

    const float spotlight = evalProjectedPolygonSpotFactor(poly2D, verts, proj2D, softRatio);
    if (!(spotlight > 0.0))
    {
        return r;
    }

    const float3 pos = center + tangentOffset * (focal / hApex);
    const float3 rel = pos - l.C;

    const float a11 = dot(l.A, l.A);
    const float a12 = dot(l.A, l.B);
    const float a22 = dot(l.B, l.B);
    const float b1 = dot(l.A, rel);
    const float b2 = dot(l.B, rel);
    const float det = a11 * a22 - a12 * a12;

    if (!(abs(det) > 1e-12))
    {
        return r;
    }

    const float2 uv = float2(b1 * a22 - b2 * a12, b2 * a11 - b1 * a12) / det;

    const uint textureIndex = asuint(l.textureIndex);
    float mask = 1.0;
    float emiss = l.meanEmiss;

    if (textureIndex != 0u)
    {
        mask = getTextureSampleLod(textureIndex, uv, maskLod).b;
        emiss = 1.0;
    }

    const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, surfPosition);
    const float areaReg = max(l.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float cosNL_surf = max(0.0, dot(l.normal, lightToSurf.dir));

    r.position = pos;
    r.color = l.color * mask * spotlight * (isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0);
    const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(lightToSurf.len) : square(lightToSurf.len);
    r.dw = safeSolidAngle(emiss * l.area * cosNL_surf * safePositiveRcp(distSq + areaReg));

    return r;
}

LightSample sampleTexturedAreaLight(const TexturedAreaLight l, const float3 surfPosition, const float2 pointRnd)
{
    if (QR_DIRECT_SPEC_AREA_LIGHTS >= 2u && l.projector > 0.5)
    {
        return sampleProjectedAreaLight(l, surfPosition, pointRnd);
    }

    LightSample r;

    const uint textureIndex = asuint(l.textureIndex);

    float2 uv = sampleConvexPolygon(l.uvVerts, l.numVerts, pointRnd.x, pointRnd.y);

    float mask = 1.0;
    float emiss = l.meanEmiss;

    if (textureIndex != 0u)
    {
        mask = getTextureSampleLod(textureIndex, uv, 0.0).b;
        emiss = 1.0;
    }

    r.position = texturedAreaLightWorldPos(l, uv);

    const DirectionAndLength lightToSurf = calcDirectionAndLength(r.position, surfPosition);

    const float cosNL = max(dot(l.normal, lightToSurf.dir), 0.0);
    const float spotlight = (l.coneCosOuter > 0.0) ? getSpotFactor(cosNL, l.coneCosInner, l.coneCosOuter) : sqrt(cosNL);

    r.color = l.color * mask * spotlight * (isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0);
    r.dw = emiss * getTexturedAreaLightDw(l.area, l.normal, lightToSurf.dir, lightToSurf.len);

    return r;
}

LightSample sampleDtalGroupMember(const DtalGroupLight g, const uint memberIndex, const float3 surfPosition, const float2 pointRnd)
{
    const ShDtalMember m = dtalMembers[g.memberBase + memberIndex];

    TexturedAreaLight tal;
    tal.A = m.A;
    tal.B = m.B;
    tal.C = m.C;
    tal.normal = m.normal;
    tal.area = m.area;
    tal.textureIndex = g.textureIndex;
    tal.meanEmiss = g.meanEmiss;
    tal.coneCosInner = g.coneCosInner;
    tal.coneCosOuter = g.coneCosOuter;
    tal.projector = g.projector;
    tal.numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    tal.color = g.color;

    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        tal.uvVerts[i] = m.uv[i];
    }

    return sampleTexturedAreaLight(tal, surfPosition, pointRnd);
}

LightSample sampleDtalGroup(const ShLightEncoded encoded, const float3 surfPosition, const float2 pointRnd, const float2 memberRnd,
                            out float outMemberPdf)
{
    const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
    outMemberPdf = 1.0;

    if (g.memberCount == 0u)
    {
        return emptyLightSample();
    }

    const int          column = aliasColumn(memberRnd.x, (int)g.memberCount);
    const ShDtalMember columnMember = dtalMembers[g.memberBase + (uint)column];
    const uint         chosen = aliasChoice(memberRnd.x, (int)g.memberCount, column, columnMember.prob,
                                            columnMember.aliasIndex);

    if (chosen >= g.memberCount)
    {
        return emptyLightSample();
    }

    const ShDtalMember chosenMember = dtalMembers[g.memberBase + chosen];

    outMemberPdf = max(chosenMember.marginalProb, 0.0);

    LightSample memberSample = sampleDtalGroupMember(g, chosen, surfPosition, pointRnd);
    const float reachW = q2EvalReachWindow(length(surfPosition - memberSample.position), g.reach);
    if (!(g.reach > 0.0) || !(reachW > 0.0))
    {
        return emptyLightSample();
    }
    memberSample.dw *= reachW;
    return memberSample;
}

float getDiskSpotFactor(const float3 center, const float3 direction, float radius,
                        float cosAngleInner, float cosAngleOuter, const float3 targetPos)
{
    const float3 rel = targetPos - center;
    const float h = dot(rel, direction);
    if (h <= 0.0 && cosAngleOuter >= 0.0)
    {
        return 0.0;
    }

    const float3 tangent = rel - direction * h;
    const float rPerp = length(tangent);
    const float dRim = max(rPerp - max(radius, 0.0), 0.0);
    const float dAxis = sqrt(h * h + dRim * dRim);
    const float cosA = dAxis > 1e-6 ? (h / dAxis) : (h >= 0.0 ? 1.0 : -1.0);
    return getSpotFactor(cosA, cosAngleInner, cosAngleOuter);
}

LightSample sampleSpotLight(const SpotLight l, const float3 surfPosition, const float2 pointRnd)
{
    LightSample r;
    {
        const float2 disk = sampleDisk(l.radius, pointRnd.x, pointRnd.y);
        const float3x3 basis = getONB(l.direction);

        r.position = l.center + getColumn(basis, 0) * disk.x + getColumn(basis, 1) * disk.y;
    }

    const float spotlight = getDiskSpotFactor(
        l.center, l.direction, l.radius, l.cosAngleInner, l.cosAngleOuter, surfPosition);
    const DirectionAndLength toLightCenter = calcDirectionAndLength(surfPosition, l.center);

    r.color = l.color * spotlight * (isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0);
    r.dw = calcSolidAngleForSphere(l.radius, toLightCenter.len);

    return r;
}



float getLightWeight(const ShLightEncoded encoded, const float3 cellCenter, float cellRadius)
{
    float weight = 0.0;
    float3 lightCenter = encoded.data_0.xyz;
    switch (encoded.lightType)
    {
        case LIGHT_TYPE_DIRECTIONAL:
            return getDirectionalLightWeight(decodeAsSphereLight(encoded), cellCenter, cellRadius);
        case LIGHT_TYPE_SPHERE:
            weight = getSphereLightWeight(decodeAsSphereLight(encoded), cellCenter, cellRadius);
            break;
        case LIGHT_TYPE_TRIANGLE:
        {
            const TriangleLight tri = decodeAsTriangleLight(encoded);
            lightCenter = (tri.position[0] + tri.position[1] + tri.position[2]) * (1.0 / 3.0);
            weight = getTriangleLightWeight(tri, cellCenter, cellRadius);
            break;
        }
        case LIGHT_TYPE_SPOT:
            weight = getSpotLightWeight(decodeAsSpotLight(encoded), cellCenter, cellRadius);
            break;
        case LIGHT_TYPE_TEXTURED_AREA:
        {
            const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
            lightCenter = getTexturedAreaLightCenter(tal);
            weight = getTexturedAreaLightWeight(tal, cellCenter, cellRadius);
            break;
        }
        case LIGHT_TYPE_DTAL_GROUP:
            lightCenter = encoded.data_2.xyz;
            weight = getDtalGroupWeight(encoded, cellCenter, cellRadius);
            break;
        default:
            return 0.0;
    }
    const float cellDist = max(length(lightCenter - cellCenter) - cellRadius, 0.0);
    return weight * q2EvalReachWindow(cellDist, q2DecodeLightReach(encoded));
}

LightSample sampleLight(const ShLightEncoded encoded, const float3 surfPosition, const float2 pointRnd)
{
    LightSample r;
    switch (encoded.lightType)
    {
        case LIGHT_TYPE_DIRECTIONAL:       return sampleDirectionalLight       (decodeAsDirectionalLight     (encoded), surfPosition, pointRnd);
        case LIGHT_TYPE_SPHERE:            r =    sampleSphereLight            (decodeAsSphereLight          (encoded), surfPosition, pointRnd); break;
        case LIGHT_TYPE_SPOT:              r =    sampleSpotLight              (decodeAsSpotLight            (encoded), surfPosition, pointRnd); break;
        case LIGHT_TYPE_TRIANGLE:
            if (QR_DIRECT_SPEC_AREA_LIGHTS == 0u) return emptyLightSample();
            r = sampleTriangleLight(decodeAsTriangleLight(encoded), surfPosition, pointRnd);
            break;
        case LIGHT_TYPE_TEXTURED_AREA:
            if (QR_DIRECT_SPEC_AREA_LIGHTS == 0u) return emptyLightSample();
            r = sampleTexturedAreaLight(decodeAsTexturedAreaLight(encoded), surfPosition, pointRnd);
            break;
        default:                           return emptyLightSample();
    }
    if (r.dw > 0.0)
    {
        const float reachW = q2EvalReachWindow(length(surfPosition - r.position), q2DecodeLightReach(encoded));
        if (!(reachW > 0.0))
        {
            return emptyLightSample();
        }
        r.dw *= reachW;
    }
    return r;
}

LightSample sampleLightFullDomain(const ShLightEncoded encoded, const float3 surfPosition, const float2 pointRnd)
{
    if (encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        return sampleLight(encoded, surfPosition, pointRnd);
    }

    return sampleLight(encoded, surfPosition, pointRnd * 0.99);
}

LightSample sampleLightNee(const ShLightEncoded encoded, const float3 surfPosition, const float2 pointRnd, const float2 memberRnd,
                           out float outMemberPdf)
{
    outMemberPdf = 1.0;

    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        return sampleDtalGroup(encoded, surfPosition, pointRnd, memberRnd, outMemberPdf);
    }

    return sampleLightFullDomain(encoded, surfPosition, pointRnd);
}

LightSample sampleLightNeeSecondary(const ShLightEncoded encoded, const float3 surfPosition,
                                    const float2 pointRnd, const float2 memberRnd,
                                    out float outMemberPdf)
{
    outMemberPdf = 1.0;
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;

    if (encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        if (encoded.projector > 0.5)
        {
            LightSample r = sampleProjectedAreaLight(decodeAsTexturedAreaLight(encoded), surfPosition, pointRnd);
            if (r.dw > 0.0)
            {
                const float reachW = q2EvalReachWindow(length(surfPosition - r.position), q2DecodeLightReach(encoded));
                if (!(reachW > 0.0))
                {
                    return emptyLightSample();
                }
                r.dw *= reachW;
            }
            return r;
        }

        float3 center;
        float3 unitN;
        float area;
        float diskRadius;
        float meanEmiss;
        float2 midUv;
        decodeTexturedAreaDiskProxy(encoded, center, unitN, area, diskRadius, meanEmiss, midUv);

        const uint textureIndex = asuint(encoded.data_0.w);
        if (textureIndex != 0u && !(meanEmiss > 1e-5))
        {
            meanEmiss = getTextureSampleLod(textureIndex, midUv, 5.0).b;
        }
        if (!(meanEmiss > 0.0))
        {
            return emptyLightSample();
        }

        const float2 disk = sampleDisk(diskRadius, pointRnd.x, pointRnd.y);
        const float3x3 basis = getONB(unitN);
        const float3 pos = center + getColumn(basis, 0) * disk.x + getColumn(basis, 1) * disk.y;
        const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, surfPosition);
        const float reachW = q2EvalReachWindow(lightToSurf.len, q2DecodeLightReach(encoded));
        if (!(reachW > 0.0))
        {
            return emptyLightSample();
        }
        const float cosNL = max(dot(unitN, lightToSurf.dir), 0.0);
        const float spotlight = (encoded.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL, encoded.coneCosInner, encoded.coneCosOuter)
            : sqrt(cosNL);
        if (!(spotlight > 0.0))
        {
            return emptyLightSample();
        }

        LightSample r;
        r.position = pos;
        r.color = encoded.color * spotlight * sdrScale;
        r.dw = meanEmiss * getTexturedAreaLightDw(area, unitN, lightToSurf.dir, lightToSurf.len) * reachW;
        return r;
    }

    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
        if (g.memberCount == 0u || !(g.reach > 0.0))
        {
            return emptyLightSample();
        }

        const float3 toGroup = surfPosition - g.center;
        const float distGroupSq = dot(toGroup, toGroup);
        if (distGroupSq > square(g.reach + g.boundsRadius))
        {
            return emptyLightSample();
        }

        const float nLenSq = dot(g.normal, g.normal);
        const float normalSpread = saturate(encoded.data_7.w);
        if (g.projector <= 0.5 && nLenSq > 1e-6 &&
            (normalSpread < 0.35 || distGroupSq > square(max(2.5 * g.boundsRadius, 0.5))))
        {
            const float3 unitN = g.normal * rsqrt(nLenSq);
            const float effRadius = clamp(
                sqrt(max(g.area, 1e-6) * (1.0 / M_PI)),
                DTAL_MIN_DISTANCE,
                max(g.boundsRadius, DTAL_MIN_DISTANCE));
            const float2 disk = sampleDisk(effRadius, pointRnd.x, pointRnd.y);
            const float3x3 basis = getONB(unitN);
            const float3 pos = g.center + getColumn(basis, 0) * disk.x + getColumn(basis, 1) * disk.y;
            const float reachW = q2EvalReachWindow(length(surfPosition - pos), g.reach);
            if (!(reachW > 0.0))
            {
                return emptyLightSample();
            }

            const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, surfPosition);
            const float meanEmiss = (asuint(g.textureIndex) != 0u)
                ? (g.meanEmiss > 1e-5 ? g.meanEmiss : 0.5)
                : max(g.meanEmiss, 0.0);
            if (!(meanEmiss > 0.0))
            {
                return emptyLightSample();
            }

            float cosNL = max(dot(unitN, lightToSurf.dir), 0.0);
            if (normalSpread >= 0.35)
            {
                cosNL = lerp(cosNL, 0.5, saturate((normalSpread - 0.35) * 1.5));
            }
            const float spotlight = (g.coneCosOuter > 0.0)
                ? getSpotFactor(cosNL, g.coneCosInner, g.coneCosOuter)
                : sqrt(cosNL);
            if (!(spotlight > 0.0))
            {
                return emptyLightSample();
            }

            LightSample r;
            r.position = pos;
            r.color = g.color * spotlight * sdrScale;
            r.dw = meanEmiss * getTexturedAreaLightDw(g.area, unitN, lightToSurf.dir, lightToSurf.len) * reachW;
            outMemberPdf = 1.0;
            return r;
        }

        const int column = aliasColumn(memberRnd.x, (int)g.memberCount);
        const ShDtalMember columnMember = dtalMembers[g.memberBase + (uint)column];
        const uint chosen = aliasChoice(memberRnd.x, (int)g.memberCount, column, columnMember.prob,
                                        columnMember.aliasIndex);
        if (chosen >= g.memberCount)
        {
            return emptyLightSample();
        }

        const ShDtalMember chosenMember = dtalMembers[g.memberBase + chosen];
        outMemberPdf = max(chosenMember.marginalProb, 0.0);

        if (g.projector > 0.5)
        {
            LightSample projSample = sampleDtalGroupMember(g, chosen, surfPosition, pointRnd);
            const float reachW = q2EvalReachWindow(length(surfPosition - projSample.position), g.reach);
            if (!(reachW > 0.0))
            {
                return emptyLightSample();
            }
            projSample.dw *= reachW;
            return projSample;
        }

        const float memberArea = max(chosenMember.area, 1e-6);
        const float memberRadius = max(sqrt(memberArea * (1.0 / M_PI)), DTAL_MIN_DISTANCE);
        const float3 memberUnitN = safeNormalize(chosenMember.normal);
        const int memberNumVerts = clamp((int)chosenMember.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
        float2 memberUvSum = chosenMember.uv[0];
        float memberUvCount = 1.0;
        if (memberNumVerts >= 2)
        {
            memberUvSum += chosenMember.uv[1];
            memberUvCount = 2.0;
        }
        if (memberNumVerts >= 3)
        {
            memberUvSum += chosenMember.uv[2];
            memberUvCount = 3.0;
        }
        if (memberNumVerts >= 4)
        {
            memberUvSum += chosenMember.uv[3];
            memberUvCount = 4.0;
        }
        const float2 memberMidUv = memberUvSum * (1.0 / memberUvCount);
        const float3 memberCenter = chosenMember.C + chosenMember.A * memberMidUv.x + chosenMember.B * memberMidUv.y;

        const float2 disk = sampleDisk(memberRadius, pointRnd.x, pointRnd.y);
        const float3x3 basis = getONB(memberUnitN);
        const float3 pos = memberCenter + getColumn(basis, 0) * disk.x + getColumn(basis, 1) * disk.y;
        const float reachW = q2EvalReachWindow(length(surfPosition - pos), g.reach);
        if (!(reachW > 0.0))
        {
            return emptyLightSample();
        }

        const uint textureIndex = asuint(g.textureIndex);
        float meanEmiss = g.meanEmiss;
        if (textureIndex != 0u && !(meanEmiss > 1e-5))
        {
            meanEmiss = getTextureSampleLod(textureIndex, memberMidUv, 5.0).b;
        }
        if (!(meanEmiss > 0.0))
        {
            return emptyLightSample();
        }

        const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, surfPosition);
        const float cosNL = max(dot(memberUnitN, lightToSurf.dir), 0.0);
        const float spotlight = (g.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL, g.coneCosInner, g.coneCosOuter)
            : sqrt(cosNL);
        if (!(spotlight > 0.0))
        {
            return emptyLightSample();
        }

        LightSample r;
        r.position = pos;
        r.color = g.color * spotlight * sdrScale;
        r.dw = meanEmiss * getTexturedAreaLightDw(memberArea, memberUnitN, lightToSurf.dir, lightToSurf.len) * reachW;
        return r;
    }

    return sampleLightFullDomain(encoded, surfPosition, pointRnd);
}

float q2TexturedAreaRecvWeight(const float3 surfPosition, const float3 lightPos,
                               const float3 surfNormal, const float3 surfNormalGeom,
                               const bool hasSurfNormals, const bool allowBackFace)
{
    if (!hasSurfNormals || allowBackFace)
    {
        return 1.0;
    }
    const float3 toLight = safeNormalize(lightPos - surfPosition);
    const float nl = dot(surfNormal, toLight);
    const float ngl = dot(surfNormalGeom, toLight);
    return (nl > 0.0 && ngl > 0.0) ? max(nl, 0.05) : 0.0;
}

LightSample sampleTexturedAreaLightRis(const TexturedAreaLight l, const float3 surfPosition,
                                       const float3 surfNormal, const float3 surfNormalGeom,
                                       const bool hasSurfNormals, const bool allowBackFace,
                                       const uint sampleSeed, const uint saltBase, const float capArea)
{
    if (QR_DIRECT_SPEC_AREA_LIGHTS >= 2u && l.projector > 0.5)
    {
        LightSample proj = sampleProjectedAreaLight(l, surfPosition, rnd16_2(sampleSeed, saltBase));
        proj.dw = q2CapAreaLightSolidAngle(capArea, proj.dw);
        return proj;
    }

    const float2 centerUv = getTexturedAreaLightCenterUv(l);
    const float3 centerPos = texturedAreaLightWorldPos(l, centerUv);
    const float3 centerToSurf = surfPosition - centerPos;
    const float refArea = max(l.area, 0.04);
    const float L = sqrt(refArea);
    if (dot(l.normal, centerToSurf) <= -1e-4 * L)
    {
        return emptyLightSample();
    }

    const uint textureIndex = asuint(l.textureIndex);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float dCenter = length(centerToSurf);
    const float relDist = dCenter / L;

    const float2 pointRnd0 = rnd16_2(sampleSeed, saltBase);
    const float2 uv0 = sampleConvexPolygon(l.uvVerts, l.numVerts, pointRnd0.x, pointRnd0.y);
    const float3 pos0 = texturedAreaLightWorldPos(l, uv0);
    const DirectionAndLength lightToSurf0 = calcDirectionAndLength(pos0, surfPosition);
    const float recvW0 = q2TexturedAreaRecvWeight(
        surfPosition, pos0, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace);

    if (textureIndex == 0u && l.coneCosOuter <= 0.0 && relDist > 2.45)
    {
        const float cosNL0 = max(dot(l.normal, lightToSurf0.dir), 0.0);
        const float spotlight0 = sqrt(cosNL0);
        const float rawDw0 = l.meanEmiss * getTexturedAreaLightDw(l.area, l.normal, lightToSurf0.dir, lightToSurf0.len);
        const float cappedDw0 = q2CapAreaLightSolidAngle(capArea, rawDw0);
        if (spotlight0 > 0.0 && cappedDw0 > 0.0 && recvW0 > 0.0)
        {
            LightSample r;
            r.position = pos0;
            r.color = l.color * spotlight0 * sdrScale;
            r.dw = cappedDw0;
            return r;
        }
    }

    const float effMeanEmiss = (textureIndex != 0u)
        ? ((l.meanEmiss > 1e-5) ? l.meanEmiss : getTextureSampleLod(textureIndex, centerUv, 6.0).b)
        : l.meanEmiss;
    const float lod = lerp(2.2, 7.5, smoothstep(0.25, 3.5, relDist));
    const float wFar = (textureIndex != 0u && effMeanEmiss > 1e-5)
        ? smoothstep(0.6, 3.8, relDist)
        : 0.0;

    if (textureIndex != 0u && wFar >= 1.0)
    {
        const float cosNL0 = max(dot(l.normal, lightToSurf0.dir), 0.0);
        const float spotlight0 = (l.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL0, l.coneCosInner, l.coneCosOuter)
            : sqrt(cosNL0);
        const float rawDw0 = getTexturedAreaLightDw(l.area, l.normal, lightToSurf0.dir, lightToSurf0.len);
        const float cappedDw0 = q2CapAreaLightSolidAngle(capArea, rawDw0);
        if (spotlight0 > 0.0 && cappedDw0 > 0.0 && recvW0 > 0.0)
        {
            LightSample r;
            r.position = pos0;
            r.color = l.color * (effMeanEmiss * spotlight0) * sdrScale;
            r.dw = cappedDw0;
            return r;
        }

        const DirectionAndLength lightToSurfC = calcDirectionAndLength(centerPos, surfPosition);
        const float recvWC = q2TexturedAreaRecvWeight(
            surfPosition, centerPos, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace);
        const float cosNLC = max(dot(l.normal, lightToSurfC.dir), 0.0);
        const float spotlightC = (l.coneCosOuter > 0.0)
            ? getSpotFactor(cosNLC, l.coneCosInner, l.coneCosOuter)
            : sqrt(cosNLC);
        const float cappedDwC = q2CapAreaLightSolidAngle(
            capArea, getTexturedAreaLightDw(l.area, l.normal, lightToSurfC.dir, lightToSurfC.len));
        if (spotlightC > 0.0 && cappedDwC > 0.0 && recvWC > 0.0)
        {
            LightSample r;
            r.position = centerPos;
            r.color = l.color * (effMeanEmiss * spotlightC) * sdrScale;
            r.dw = cappedDwC;
            return r;
        }
        return emptyLightSample();
    }

    const float emiss = (textureIndex != 0u) ? 1.0 : l.meanEmiss;
    float wSum = 0.0;
    float chosenW = 0.0;
    float chosenMaskSpot = 0.0;
    float chosenDw = 0.0;
    float3 chosenPos = surfPosition;
    bool hasWinner = false;

    float bestFrontScore = 0.0;
    float3 bestFrontPos = centerPos;
    float bestFrontSpot = 0.0;
    float bestFrontDw = 0.0;

    {
        const float rawMask0 = (textureIndex != 0u) ? getTextureSampleLod(textureIndex, uv0, lod).b : 1.0;
        const float mask0 = (textureIndex != 0u && effMeanEmiss > 1e-5)
            ? lerp(rawMask0, effMeanEmiss, wFar)
            : rawMask0;
        const float cosNL0 = max(dot(l.normal, lightToSurf0.dir), 0.0);
        const float spotlight0 = (l.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL0, l.coneCosInner, l.coneCosOuter)
            : sqrt(cosNL0);
        const float rawDw0 = emiss * getTexturedAreaLightDw(l.area, l.normal, lightToSurf0.dir, lightToSurf0.len);
        const float cappedDw0 = q2CapAreaLightSolidAngle(capArea, rawDw0);
        const float geomScore0 = spotlight0 * cappedDw0 * recvW0;
        if (geomScore0 > bestFrontScore)
        {
            bestFrontScore = geomScore0;
            bestFrontPos = pos0;
            bestFrontSpot = spotlight0;
            bestFrontDw = cappedDw0;
        }
        const float maskSpot0 = max(mask0 * spotlight0, 0.0);
        const float w0 = maskSpot0 * cappedDw0 * recvW0;

        wSum = w0;
        if (w0 > 0.0 && rnd16(sampleSeed, saltBase + 2u) * wSum < w0)
        {
            chosenPos = pos0;
            chosenMaskSpot = maskSpot0;
            chosenDw = cappedDw0;
            chosenW = w0;
            hasWinner = true;
        }
    }

    const uint sampleCount = (textureIndex != 0u || l.coneCosOuter > 0.0) ? 4u : 2u;
    [loop]
    for (uint k = 1u; k < sampleCount; k++)
    {
        const uint salt = saltBase + k * 4u;
        const float2 pointRnd = rnd16_2(sampleSeed, salt);
        const float2 uv = sampleConvexPolygon(l.uvVerts, l.numVerts, pointRnd.x, pointRnd.y);
        const float rawMask = (textureIndex != 0u) ? getTextureSampleLod(textureIndex, uv, lod).b : 1.0;
        const float mask = (textureIndex != 0u && effMeanEmiss > 1e-5)
            ? lerp(rawMask, effMeanEmiss, wFar)
            : rawMask;
        const float3 pos = texturedAreaLightWorldPos(l, uv);
        const DirectionAndLength lightToSurf = calcDirectionAndLength(pos, surfPosition);
        const float recvW = q2TexturedAreaRecvWeight(
            surfPosition, pos, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace);
        const float cosNL = max(dot(l.normal, lightToSurf.dir), 0.0);
        const float spotlight = (l.coneCosOuter > 0.0)
            ? getSpotFactor(cosNL, l.coneCosInner, l.coneCosOuter)
            : sqrt(cosNL);
        const float rawDw = emiss * getTexturedAreaLightDw(l.area, l.normal, lightToSurf.dir, lightToSurf.len);
        const float cappedDw = q2CapAreaLightSolidAngle(capArea, rawDw);
        const float geomScore = spotlight * cappedDw * recvW;
        if (geomScore > bestFrontScore)
        {
            bestFrontScore = geomScore;
            bestFrontPos = pos;
            bestFrontSpot = spotlight;
            bestFrontDw = cappedDw;
        }
        const float maskSpot = max(mask * spotlight, 0.0);
        const float w = maskSpot * cappedDw * recvW;

        wSum += w;
        if (w > 0.0 && rnd16(sampleSeed, salt + 2u) * wSum < w)
        {
            chosenPos = pos;
            chosenMaskSpot = maskSpot;
            chosenDw = cappedDw;
            chosenW = w;
            hasWinner = true;
        }
    }

    if (!hasWinner || !(chosenW > 0.0))
    {
        if (textureIndex != 0u && effMeanEmiss > 1e-5)
        {
            const DirectionAndLength lightToSurfC = calcDirectionAndLength(centerPos, surfPosition);
            const float recvWC = q2TexturedAreaRecvWeight(
                surfPosition, centerPos, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace);
            const float cosNLC = max(dot(l.normal, lightToSurfC.dir), 0.0);
            const float spotlightC = (l.coneCosOuter > 0.0)
                ? getSpotFactor(cosNLC, l.coneCosInner, l.coneCosOuter)
                : sqrt(cosNLC);
            const float cappedDwC = q2CapAreaLightSolidAngle(
                capArea, getTexturedAreaLightDw(l.area, l.normal, lightToSurfC.dir, lightToSurfC.len));
            if (spotlightC > 0.0 && cappedDwC > 0.0 && recvWC > 0.0)
            {
                LightSample rCenter;
                rCenter.position = centerPos;
                rCenter.color = l.color * (0.02 * effMeanEmiss * spotlightC) * sdrScale;
                rCenter.dw = cappedDwC;
                return rCenter;
            }

            if (bestFrontScore <= 0.0 && hasSurfNormals && !allowBackFace)
            {
                for (int vi = 0; vi < MAX_TEXTURED_AREA_LIGHT_VERTS; vi++)
                {
                    if (vi >= l.numVerts)
                    {
                        break;
                    }
                    const float3 vPos = lerp(centerPos, texturedAreaLightWorldPos(l, l.uvVerts[vi]), 0.85);
                    const float vRecvW = q2TexturedAreaRecvWeight(
                        surfPosition, vPos, surfNormal, surfNormalGeom, true, false);
                    if (vRecvW > 0.0)
                    {
                        const DirectionAndLength vToSurf = calcDirectionAndLength(vPos, surfPosition);
                        const float vCosNL = max(dot(l.normal, vToSurf.dir), 0.0);
                        const float vSpot = (l.coneCosOuter > 0.0)
                            ? getSpotFactor(vCosNL, l.coneCosInner, l.coneCosOuter)
                            : sqrt(vCosNL);
                        const float vDw = q2CapAreaLightSolidAngle(
                            capArea, getTexturedAreaLightDw(l.area, l.normal, vToSurf.dir, vToSurf.len));
                        if (vSpot * vDw * vRecvW > bestFrontScore)
                        {
                            bestFrontScore = vSpot * vDw * vRecvW;
                            bestFrontPos = vPos;
                            bestFrontSpot = vSpot;
                            bestFrontDw = vDw;
                        }
                    }
                }
            }

            if (bestFrontScore > 0.0)
            {
                LightSample rFront;
                rFront.position = bestFrontPos;
                rFront.color = l.color * (0.02 * effMeanEmiss * bestFrontSpot) * sdrScale;
                rFront.dw = bestFrontDw;
                return rFront;
            }
        }
        return emptyLightSample();
    }

    const float risWeight = (wSum / float(sampleCount)) / chosenW;
    LightSample r;
    r.position = chosenPos;
    r.color = l.color * (chosenMaskSpot * risWeight) * sdrScale;
    r.dw = chosenDw;
    return r;
}

LightSample sampleTexturedAreaLightRis(const TexturedAreaLight l, const float3 surfPosition,
                                       const uint sampleSeed, const uint saltBase, const float capArea)
{
    return sampleTexturedAreaLightRis(l, surfPosition, float3(0.0, 0.0, 1.0), float3(0.0, 0.0, 1.0),
                                      false, true, sampleSeed, saltBase, capArea);
}

float3 q2EvalDtalMemberCenter(const ShDtalMember m)
{
    const int nv = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (nv < 3)
    {
        return m.C + 0.5 * (m.A + m.B);
    }
    float2 uvAvg = (float2)0.0;
    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i >= nv)
        {
            break;
        }
        uvAvg += m.uv[i];
    }
    uvAvg /= float(nv);
    return m.C + m.A * uvAvg.x + m.B * uvAvg.y;
}

float q2EvalDtalMemberImportance(const DtalGroupLight g, const ShDtalMember m,
                                 const float3 surfPos, const float3 surfNormal,
                                 const float3 surfNormalGeom, const bool hasSurfNormals,
                                 const bool allowBackFace)
{
    const float nLenSq = dot(m.normal, m.normal);
    if (!(m.area > 1e-8) || !(nLenSq > 1e-12))
    {
        return 0.0;
    }

    const float3 unitN = m.normal * rsqrt(nLenSq);
    const float3 mCenter = q2EvalDtalMemberCenter(m);
    const float mRadius = max(sqrt(m.area * (1.0 / M_PI)), 0.03);
    const float3 rel = surfPos - mCenter;
    const float h = dot(rel, unitN);
    if (!(h > 1e-5))
    {
        return 0.0;
    }

    if (hasSurfNormals && !allowBackFace)
    {
        if (dot(surfNormalGeom, -rel) + mRadius <= 1e-4 ||
            dot(surfNormal, -rel) + mRadius <= 1e-4)
        {
            return 0.0;
        }
    }

    const float distSq = dot(rel, rel);
    const float rPerp = sqrt(max(distSq - h * h, 0.0));
    const float dRim = max(rPerp - mRadius, 0.0);
    const float dClose = sqrt(max(h * h + dRim * dRim, square(DTAL_MIN_DISTANCE)));
    const float reachW = q2EvalReachWindow(dClose, g.reach);
    if (!(g.reach > 0.0) || !(reachW > 0.0))
    {
        return 0.0;
    }

    const float cosRim = saturate(h / dClose);
    const float spotW = (g.coneCosOuter > 0.0)
        ? getSpotFactor(cosRim, g.coneCosInner, g.coneCosOuter)
        : sqrt(cosRim);
    if (!(spotW > 0.0))
    {
        return 0.0;
    }

    const float invDist = rsqrt(max(distSq, square(DTAL_MIN_DISTANCE)));
    const float recvCos = (hasSurfNormals && !allowBackFace)
        ? max(saturate(max(dot(surfNormal, -rel * invDist), 0.0) + mRadius * invDist), 0.05)
        : 1.0;

    const float areaReg = max(m.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float effDistSq =
        (isSdrLightingMode() ? sdrEffectiveDistanceSq(dClose) : (dClose * dClose)) + areaReg;
    const float dw = q2CapAreaLightSolidAngle(
        m.area, safeSolidAngle(m.area * cosRim * safePositiveRcp(effDistSq)));
    return max(dw * spotW * reachW * recvCos, 1e-7 * m.area);
}

uint q2DtalMemberSaltBase(const uint sampleOrd)
{
    return (sampleOrd == 0u) ? 632u : (800u + sampleOrd * 32u);
}

bool q2SelectDtalGroupMember(const DtalGroupLight g, const float3 surfPos,
                             const float3 surfNormal, const float3 surfNormalGeom,
                             const bool hasSurfNormals, const bool allowBackFace,
                             const uint sampleSeed, const uint memberSaltBase,
                             out uint outChosen, out float outMemberPdf)
{
    outChosen = 0u;
    outMemberPdf = 1.0;
    if (g.memberCount == 0u || !(g.reach > 0.0))
    {
        return false;
    }

    if (g.memberCount == 1u)
    {
        return q2EvalDtalMemberImportance(
            g, dtalMembers[g.memberBase], surfPos, surfNormal, surfNormalGeom,
            hasSurfNormals, allowBackFace) > 0.0;
    }

    if (g.memberCount <= 16u)
    {
        float wArr[16];
        float wSum = 0.0;
        for (uint i = 0u; i < 16u; i++)
        {
            if (i >= g.memberCount)
            {
                wArr[i] = 0.0;
                break;
            }
            const float wi = q2EvalDtalMemberImportance(
                g, dtalMembers[g.memberBase + i], surfPos, surfNormal, surfNormalGeom,
                hasSurfNormals, allowBackFace);
            wArr[i] = wi;
            wSum += wi;
        }
        if (!(wSum > 0.0))
        {
            return false;
        }

        const float target = clamp(rnd24(sampleSeed, memberSaltBase), 0.0, 0.999999) * wSum;
        float accum = 0.0;
        uint chosen = 0u;
        float chosenW = 0.0;
        for (uint i = 0u; i < 16u; i++)
        {
            if (i >= g.memberCount)
            {
                break;
            }
            if (wArr[i] > 0.0)
            {
                chosen = i;
                chosenW = wArr[i];
                accum += wArr[i];
                if (accum >= target)
                {
                    break;
                }
            }
        }
        if (!(chosenW > 0.0))
        {
            return false;
        }
        outChosen = chosen;
        outMemberPdf = chosenW / wSum;
        return true;
    }

    static const uint kRisProposals = 8u;
    float wRisSum = 0.0;
    float chosenPHat = 0.0;
    uint winIdx = 0u;
    bool hasWin = false;
    for (uint k = 0u; k < kRisProposals; k++)
    {
        const float memberU = rnd24(sampleSeed, memberSaltBase + k);
        const int column = aliasColumn(memberU, (int)g.memberCount);
        const ShDtalMember columnMember = dtalMembers[g.memberBase + (uint)column];
        const uint cand = aliasChoice(memberU, (int)g.memberCount, column, columnMember.prob,
                                      columnMember.aliasIndex);
        if (cand >= g.memberCount)
        {
            continue;
        }
        const ShDtalMember cm = dtalMembers[g.memberBase + cand];
        const float q = max(cm.marginalProb, 1e-7);
        const float pHat = (cm.marginalProb > 0.0)
            ? q2EvalDtalMemberImportance(g, cm, surfPos, surfNormal, surfNormalGeom,
                                         hasSurfNormals, allowBackFace)
            : 0.0;
        const float wRis = (pHat > 0.0) ? (pHat / q) : 0.0;
        wRisSum += wRis;
        if (wRis > 0.0 && rnd16(sampleSeed, memberSaltBase + 128u + k) * wRisSum < wRis)
        {
            winIdx = cand;
            chosenPHat = pHat;
            hasWin = true;
        }
    }
    if (!hasWin || !(chosenPHat > 0.0) || !(wRisSum > 0.0))
    {
        return false;
    }
    outChosen = winIdx;
    outMemberPdf = chosenPHat / (wRisSum * (1.0 / float(kRisProposals)));
    return true;
}

LightSample sampleDtalGroupRis(const ShLightEncoded encoded, const float3 surfPosition,
                               const float3 surfNormal, const float3 surfNormalGeom,
                               const bool hasSurfNormals, const bool allowBackFace,
                               const uint sampleSeed, const uint pointSaltBase,
                               const uint memberSaltBase, out float outMemberPdf)
{
    const DtalGroupLight g = decodeAsDtalGroupLight(encoded);
    outMemberPdf = 1.0;

    uint chosen = 0u;
    if (!q2SelectDtalGroupMember(g, surfPosition, surfNormal, surfNormalGeom, hasSurfNormals,
                                allowBackFace, sampleSeed, memberSaltBase, chosen, outMemberPdf))
    {
        return emptyLightSample();
    }

    const ShDtalMember m = dtalMembers[g.memberBase + chosen];

    TexturedAreaLight tal;
    tal.A = m.A;
    tal.B = m.B;
    tal.C = m.C;
    tal.normal = m.normal;
    tal.area = m.area;
    tal.textureIndex = g.textureIndex;
    tal.meanEmiss = g.meanEmiss;
    tal.coneCosInner = g.coneCosInner;
    tal.coneCosOuter = g.coneCosOuter;
    tal.projector = g.projector;
    tal.numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    tal.color = g.color;

    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        tal.uvVerts[i] = m.uv[i];
    }

    LightSample memberSample = sampleTexturedAreaLightRis(
        tal, surfPosition, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace,
        sampleSeed, pointSaltBase, g.area);
    const float reachW = q2EvalReachWindow(length(surfPosition - memberSample.position), g.reach);
    if (!(g.reach > 0.0) || !(reachW > 0.0))
    {
        return emptyLightSample();
    }
    memberSample.dw *= reachW;
    return memberSample;
}

LightSample sampleDtalGroupRis(const ShLightEncoded encoded, const float3 surfPosition,
                               const uint sampleSeed, const uint pointSaltBase,
                               const uint memberSaltBase, out float outMemberPdf)
{
    return sampleDtalGroupRis(encoded, surfPosition, float3(0.0, 0.0, 1.0), float3(0.0, 0.0, 1.0),
                              false, true, sampleSeed, pointSaltBase, memberSaltBase, outMemberPdf);
}

LightSample sampleLightDirectRis(const ShLightEncoded encoded, const float3 surfPosition,
                                 const float3 surfNormal, const float3 surfNormalGeom,
                                 const bool hasSurfNormals, const bool allowBackFace,
                                 const uint sampleSeed, const uint sampleOrd, out float outMemberPdf)
{
    outMemberPdf = 1.0;

    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
        const uint pointSaltBase = 640u + sampleOrd * 32u;
        LightSample r = sampleTexturedAreaLightRis(
            tal, surfPosition, surfNormal, surfNormalGeom, hasSurfNormals, allowBackFace,
            sampleSeed, pointSaltBase, tal.area);
        if (r.dw > 0.0)
        {
            const float reachW = q2EvalReachWindow(length(surfPosition - r.position), q2DecodeLightReach(encoded));
            if (!(reachW > 0.0))
            {
                return emptyLightSample();
            }
            r.dw *= reachW;
        }
        return r;
    }

    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        const uint pointSaltBase = 640u + sampleOrd * 32u;
        const uint memberSaltBase = q2DtalMemberSaltBase(sampleOrd);
        return sampleDtalGroupRis(encoded, surfPosition, surfNormal, surfNormalGeom,
                                  hasSurfNormals, allowBackFace, sampleSeed, pointSaltBase,
                                  memberSaltBase, outMemberPdf);
    }

    const float2 pointRnd = rnd16_2(sampleSeed, 208u + sampleOrd * 2u);
    LightSample r = sampleLightFullDomain(encoded, surfPosition, pointRnd);
    if (encoded.lightType == LIGHT_TYPE_SPHERE || encoded.lightType == LIGHT_TYPE_SPOT)
    {
        r.dw = min(r.dw, 2.0 * M_PI);
    }
    else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float triArea = length(float3(encoded.data_0.w, encoded.data_1.w, encoded.data_2.w)) * 0.5;
        r.dw = q2CapAreaLightSolidAngle(triArea, r.dw);
    }
    return r;
}

LightSample sampleLightDirectRis(const ShLightEncoded encoded, const float3 surfPosition,
                                 const uint sampleSeed, const uint sampleOrd, out float outMemberPdf)
{
    return sampleLightDirectRis(encoded, surfPosition, float3(0.0, 0.0, 1.0), float3(0.0, 0.0, 1.0),
                                false, true, sampleSeed, sampleOrd, outMemberPdf);
}

#endif
