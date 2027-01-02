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
// Analytic direct specular evaluation with zero extra descriptor bindings or shadow rays:
// - Karis / Drobot Representative-Point GGX for sphere, spot disk, and triangle lights.
// - Closed-form Linearly Transformed Cosines (LTC) with horizon-clipped polygon edge integral
//   for textured area lights and coplanar DTAL group members.
// - Analytic ray-polygon / ray-triangle intersection helpers for mirror direct specular.
//
// Requires Utils.hlsli, BRDF.hlsli, Surface.hlsli, Light.hlsli, and ShaderCommonHLSLFunc.hlsli
// (lightSources, dtalMembers, getTextureSampleLod) to be included beforehand.

#ifndef AREA_SPECULAR_LTC_HLSLI_
#define AREA_SPECULAR_LTC_HLSLI_

#define Q2_LTC_MAX_VERTS 9
#define Q2_LTC_GLOSSY_MAX_ROUGHNESS 0.45
#define Q2_LTC_NEAR_SPAN_MULT 3.0

// Evaluate Smith-GGX using explicit linear roughness alpha = r^2 with full Schlick Fresnel.
// Callers apply Karis (alpha / alpha')^2 energy normalization separately so off-peak lobes
// stay tight instead of broadening into halos.
float3 q2EvalGgxAlpha(const float3 n, const float3 v, const float3 l,
                      const float alphaIn, const float3 specularColor)
{
    const float alpha = clamp(alphaIn, MIN_GGX_ALPHA, 1.0);
    const float nl = max(dot(n, l), 0.0);
    const float nv = max(dot(n, v), 0.0);
    if (nl <= 0.0 || nv <= 0.0)
    {
        return (float3)0.0;
    }

    const float3 h = safeNormalize(v + l);
    const float vh = saturate(dot(v, h));
    const float rough = sqrt(alpha);
    const float3 fresnelMax = max((float3)(1.0 - smoothstep(0.50, 1.0, rough)), specularColor);
    const float3 f = specularColor + (fresnelMax - specularColor) * pow(1.0 - vh, 5.0);
    const float3 nCrossH = cross(n, h);
    const float d = D_GGX_Sin2(max(dot(n, h), 0.0), dot(nCrossH, nCrossH), alpha);
    const float g2Modif = 0.5 / max(lerp(2.0 * nl * nv, nl + nv, alpha), 1e-6);
    return f * (g2Modif * d);
}

float3 q2RepPointDominantDir(const float3 n, const float3 v, const float roughness)
{
    const float3 refl = reflect(-v, n);
    const float r2 = saturate(roughness) * saturate(roughness);
    const float domBlend = saturate(r2 * (sqrt(r2) + r2) * 0.35);
    return safeNormalize(lerp(refl, n, domBlend));
}

// Karis closest point on a sphere of radius `radius` centered at `center` to ray (origin, dir).
float3 q2ClosestPointOnSphereToRay(const float3 origin, const float3 dir,
                                   const float3 center, const float radius)
{
    const float3 l = center - origin;
    const float3 centerToRay = dot(l, dir) * dir - l;
    const float lenSq = dot(centerToRay, centerToRay);
    if (!(lenSq > 1e-12))
    {
        return center - dir * radius;
    }
    const float scale = saturate(radius * rsqrt(lenSq));
    return center + centerToRay * scale;
}

// Closest point on line segment (a, b) to ray (origin, dir) with ray parameter t >= 0.
float3 q2ClosestPointOnSegmentToRay(const float3 origin, const float3 dir,
                                    const float3 a, const float3 b, out float outDistSq)
{
    const float3 e = b - a;
    const float3 r0 = a - origin;
    const float aa = dot(e, e);
    if (!(aa > 1e-12))
    {
        const float t0 = max(0.0, dot(r0, dir));
        const float3 diff = r0 - dir * t0;
        outDistSq = dot(diff, diff);
        return a;
    }

    const float bb = dot(e, dir);
    const float cc = dot(r0, e);
    const float dd = dot(r0, dir);
    const float denom = aa - bb * bb;
    float s = (denom > 1e-8) ? saturate((bb * dd - cc) / denom) : saturate(-cc / aa);
    float t = dd + s * bb;
    if (t < 0.0)
    {
        s = saturate(-cc / aa);
        t = max(0.0, dd + s * bb);
    }

    const float3 pt = a + e * s;
    const float3 diff = pt - (origin + dir * t);
    outDistSq = dot(diff, diff);
    return pt;
}

// Möller–Trumbore ray-triangle intersection (both windings accepted by caller-side normal test).
bool q2IntersectRayTriangle(const float3 orig, const float3 dir,
                            const float3 v0, const float3 v1, const float3 v2,
                            const float minT, const float maxT,
                            out float outT, out float3 outHitPos)
{
    outT = 0.0;
    outHitPos = (float3)0.0;

    const float3 edge1 = v1 - v0;
    const float3 edge2 = v2 - v0;
    const float3 pvec = cross(dir, edge2);
    const float det = dot(edge1, pvec);
    if (abs(det) < 1e-10)
    {
        return false;
    }

    const float invDet = 1.0 / det;
    const float3 tvec = orig - v0;
    const float u = dot(tvec, pvec) * invDet;
    if (u < 0.0 || u > 1.0)
    {
        return false;
    }

    const float3 qvec = cross(tvec, edge1);
    const float v = dot(dir, qvec) * invDet;
    if (v < 0.0 || (u + v) > 1.0)
    {
        return false;
    }

    const float t = dot(edge2, qvec) * invDet;
    if (t <= minT || t > maxT)
    {
        return false;
    }

    outT = t;
    outHitPos = orig + dir * t;
    return true;
}

// Analytic ray-plane + Gram UV solve + convex polygon containment test for area/DTAL lights.
bool q2IntersectRayAreaPolygon(const float3 orig, const float3 dir,
                               const float3 A, const float3 B, const float3 C,
                               const float3 normal,
                               const float2 uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS],
                               const int numVerts,
                               const float minT, const float maxT,
                               out float outT, out float3 outHitPos,
                               out float2 outUv, out float outNegDenom)
{
    outT = 0.0;
    outHitPos = (float3)0.0;
    outUv = (float2)0.0;
    outNegDenom = 0.0;

    if (numVerts < 3)
    {
        return false;
    }

    const float denom = dot(normal, dir);
    if (!(denom < -1e-6))
    {
        return false;
    }

    const float t = dot(C - orig, normal) / denom;
    if (t <= minT || t > maxT)
    {
        return false;
    }

    const float3 hitPos = orig + dir * t;
    const float3 rel = hitPos - C;
    const float a11 = dot(A, A);
    const float a12 = dot(A, B);
    const float a22 = dot(B, B);
    const float det = a11 * a22 - a12 * a12;
    if (!(abs(det) > 1e-12))
    {
        return false;
    }

    const float b1 = dot(A, rel);
    const float b2 = dot(B, rel);
    const float2 uv = float2(b1 * a22 - b2 * a12, b2 * a11 - b1 * a12) / det;
    if (!isUvInsideConvexPolygon(uvVerts, numVerts, uv))
    {
        return false;
    }

    outT = t;
    outHitPos = hitPos;
    outUv = uv;
    outNegDenom = -denom;
    return true;
}

bool q2IntersectRayDtalMember(const float3 orig, const float3 dir,
                              const ShDtalMember m,
                              const float minT, const float maxT,
                              out float outT, out float3 outHitPos,
                              out float2 outUv, out float outNegDenom)
{
    float2 uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS];
    const int numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        uvVerts[i] = m.uv[i];
    }
    return q2IntersectRayAreaPolygon(
        orig, dir, m.A, m.B, m.C, m.normal, uvVerts, numVerts,
        minT, maxT, outT, outHitPos, outUv, outNegDenom);
}

// Closest point on a disk (center, direction, radius) to ray (origin, dir).
float3 q2ClosestPointOnDiskToRay(const float3 origin, const float3 dir,
                                 const float3 center, const float3 diskNormal,
                                 const float radius)
{
    const float denom = dot(diskNormal, dir);
    if (abs(denom) > 1e-5)
    {
        const float t = dot(center - origin, diskNormal) / denom;
        if (t > 0.0)
        {
            const float3 hitOffset = (origin + dir * t) - center;
            const float lenSq = dot(hitOffset, hitOffset);
            if (lenSq <= radius * radius)
            {
                return center + hitOffset;
            }
            return center + hitOffset * (radius * rsqrt(max(lenSq, 1e-12)));
        }
    }

    const float3 projDir = dir - diskNormal * dot(dir, diskNormal);
    const float pLenSq = dot(projDir, projDir);
    if (pLenSq > 1e-10)
    {
        return center + projDir * (radius * rsqrt(pLenSq));
    }
    return center;
}

// Closest point on a triangle (v0, v1, v2) to ray (origin, dir).
float3 q2ClosestPointOnTriangleToRay(const float3 origin, const float3 dir,
                                     const float3 v0, const float3 v1, const float3 v2)
{
    float hitT = 0.0;
    float3 hitPos = (float3)0.0;
    if (q2IntersectRayTriangle(origin, dir, v0, v1, v2, 0.0, 1e30, hitT, hitPos))
    {
        return hitPos;
    }

    float d0 = 0.0, d1 = 0.0, d2 = 0.0;
    const float3 p0 = q2ClosestPointOnSegmentToRay(origin, dir, v0, v1, d0);
    const float3 p1 = q2ClosestPointOnSegmentToRay(origin, dir, v1, v2, d1);
    const float3 p2 = q2ClosestPointOnSegmentToRay(origin, dir, v2, v0, d2);
    float3 bestP = p0;
    float bestD = d0;
    if (d1 < bestD)
    {
        bestD = d1;
        bestP = p1;
    }
    if (d2 < bestD)
    {
        bestP = p2;
    }
    return bestP;
}

// Closed-form LTC fit for Smith-GGX (zero external textures).
// Parameterizes M^-1 in the view-aligned tangent frame (T1, T2, N) as a tilt rotation by `phi`
// around T2 followed by anisotropic stretch (1/sx, 1/sy, 1). Guaranteed invertible and smooth
// for all r in [0, 1], NdotV in [0, 1], matching exact clamped cosine at r = 1.
void q2LtcSmithGgxFit(const float roughness, const float ndotv,
                      out float outCosPhi, out float outSinPhi,
                      out float outInvSx, out float outInvSy)
{
    const float r = saturate(roughness);
    const float nv = clamp(ndotv, 0.01, 1.0);
    const float r2 = r * r;
    const float a = max(r2, MIN_GGX_ALPHA);
    const float oneMinusNv = 1.0 - nv;
    const float thetaV = acos(nv);

    const float tilt = (1.0 - 0.65 * r2 * r2) * (1.0 - 0.08 * oneMinusNv * oneMinusNv);
    const float phi = thetaV * saturate(tilt);
    sincos(phi, outSinPhi, outCosPhi);

    const float baseS = clamp((2.0 * a) / (1.0 + 0.90 * a), 0.005, 1.05);
    const float sx = max(0.005, baseS * (0.45 + 0.55 * nv + 0.35 * r2 * oneMinusNv));
    const float sy = max(0.005, baseS * (0.30 + 0.70 * nv + 0.48 * r2 * oneMinusNv));
    outInvSx = 1.0 / sx;
    outInvSy = 1.0 / sy;
}

// Heitz/Hill polynomial vector edge integral (exact full-hemisphere sum == 1.0 without acos).
float q2LtcIntegrateEdgeZ(const float3 v1, const float3 v2)
{
    const float x = clamp(dot(v1, v2), -1.0, 1.0);
    const float y = abs(x);
    const float a = 0.8543985 + (0.4965155 + 0.0145206 * y) * y;
    const float b = 3.4175940 + (4.1616724 + y) * y;
    const float v = a / b;
    const float thetaSinTheta = (x > 0.0) ? v : (0.5 * rsqrt(max(1.0 - x * x, 1e-7)) - v);
    return (v1.x * v2.y - v1.y * v2.x) * thetaSinTheta;
}

// Clip a polygon (count <= Q2_LTC_MAX_VERTS) against the half-space z >= 0.
int q2LtcClipPolygonZ(const float3 srcVerts[Q2_LTC_MAX_VERTS], const int srcCount,
                      out float3 dstVerts[Q2_LTC_MAX_VERTS])
{
    int outCount = 0;
    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        dstVerts[i] = (float3)0.0;
    }

    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        if (i >= srcCount)
        {
            break;
        }
        const float3 a = srcVerts[i];
        const int nextIdx = (i + 1 < srcCount) ? (i + 1) : 0;
        const float3 b = srcVerts[nextIdx];
        const bool aIn = (a.z >= 0.0);
        const bool bIn = (b.z >= 0.0);
        if (aIn && outCount < Q2_LTC_MAX_VERTS)
        {
            dstVerts[outCount++] = a;
        }
        if (aIn != bIn && outCount < Q2_LTC_MAX_VERTS)
        {
            const float denom = a.z - b.z;
            const float t = (abs(denom) > 1e-12) ? saturate(a.z / denom) : 0.0;
            dstVerts[outCount++] = float3(lerp(a.x, b.x, t), lerp(a.y, b.y, t), 0.0);
        }
    }
    return outCount;
}

// Horizon-clipped LTC polygonal form factor in [0, 1] for an arbitrary convex N-gon (N <= 8).
float q2EvalLtcPolygonFormFactor(const float3 surfPos, const float3 surfNormal,
                                 const float3 viewDir, const float roughness,
                                 const float3 worldVerts[MAX_TEXTURED_AREA_LIGHT_VERTS],
                                 const int numVerts)
{
    if (numVerts < 3)
    {
        return 0.0;
    }

    float3 t1 = viewDir - surfNormal * dot(viewDir, surfNormal);
    const float t1LenSq = dot(t1, t1);
    t1 = (t1LenSq > 1e-8) ? (t1 * rsqrt(t1LenSq)) : getColumn(getONB(surfNormal), 0);
    const float3 t2 = cross(surfNormal, t1);

    float3 localVerts[Q2_LTC_MAX_VERTS];
    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        if (i < numVerts)
        {
            const float3 rel = worldVerts[i] - surfPos;
            localVerts[i] = float3(dot(rel, t1), dot(rel, t2), dot(rel, surfNormal));
        }
        else
        {
            localVerts[i] = (float3)0.0;
        }
    }

    // 1. Clip against the shading surface horizon z >= 0 in tangent space.
    float3 surfClipped[Q2_LTC_MAX_VERTS];
    const int surfClipCount = q2LtcClipPolygonZ(localVerts, numVerts, surfClipped);
    if (surfClipCount < 3)
    {
        return 0.0;
    }

    // 2. Transform clipped vertices by M^-1 onto the clamped-cosine unit sphere.
    float cosPhi, sinPhi, invSx, invSy;
    q2LtcSmithGgxFit(roughness, dot(surfNormal, viewDir), cosPhi, sinPhi, invSx, invSy);

    float3 cosVerts[Q2_LTC_MAX_VERTS];
    int validCount = 0;
    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        if (i >= surfClipCount)
        {
            cosVerts[i] = (float3)0.0;
            continue;
        }
        const float3 p = surfClipped[i];
        const float3 m = float3(
            (p.x * cosPhi + p.z * sinPhi) * invSx,
            p.y * invSy,
            -p.x * sinPhi + p.z * cosPhi);
        const float lenSq = dot(m, m);
        cosVerts[i] = (lenSq > 1e-12) ? (m * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
        validCount++;
    }
    if (validCount < 3)
    {
        return 0.0;
    }

    // 3. Clip against cosine-space horizon z >= 0 (because M^-1 tilts the horizon plane).
    float3 finalClipped[Q2_LTC_MAX_VERTS];
    const int finalCount = q2LtcClipPolygonZ(cosVerts, validCount, finalClipped);
    if (finalCount < 3)
    {
        return 0.0;
    }

    // Renormalize horizon-interpolated vertices before integrating edges.
    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        if (i >= finalCount)
        {
            break;
        }
        const float lenSq = dot(finalClipped[i], finalClipped[i]);
        finalClipped[i] = (lenSq > 1e-12) ? (finalClipped[i] * rsqrt(lenSq)) : float3(0.0, 0.0, 1.0);
    }

    float sumZ = 0.0;
    for (int i = 0; i < Q2_LTC_MAX_VERTS; i++)
    {
        if (i >= finalCount)
        {
            break;
        }
        const int nextIdx = (i + 1 < finalCount) ? (i + 1) : 0;
        sumZ += q2LtcIntegrateEdgeZ(finalClipped[i], finalClipped[nextIdx]);
    }
    return isfinite(sumZ) ? saturate(abs(sumZ)) : 0.0;
}

float q2EvalAreaLightSdrDistScale(const float area, const float dist)
{
    if (!isSdrLightingMode())
    {
        return 1.0;
    }
    const float areaReg = max(area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    return clamp((square(dist) + areaReg) / max(sdrEffectiveDistanceSq(dist) + areaReg, 1e-4), 0.05, 1.15);
}

float3 q2EvalPolygonLtcRadiance(const Surface surf, const float3 A, const float3 B, const float3 C,
                                const float3 normal, const float area,
                                const float2 uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS],
                                const int numVerts, const float3 baseColor,
                                const float meanEmiss, const uint textureIndex,
                                const float coneCosInner, const float coneCosOuter,
                                const float3 envBrdf, out float outRepDist)
{
    outRepDist = 0.0;
    if (numVerts < 3)
    {
        return (float3)0.0;
    }

    float3 worldVerts[MAX_TEXTURED_AREA_LIGHT_VERTS];
    float3 center = (float3)0.0;
    float2 centerUv = (float2)0.0;
    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
    {
        if (i < numVerts)
        {
            worldVerts[i] = C + A * uvVerts[i].x + B * uvVerts[i].y;
            center += worldVerts[i];
            centerUv += uvVerts[i];
        }
        else
        {
            worldVerts[i] = (float3)0.0;
        }
    }
    const float invVerts = 1.0 / max((float)numVerts, 1.0);
    center *= invVerts;
    centerUv *= invVerts;

    const float3 toSurf = surf.position - center;
    const float dist = max(length(toSurf), DTAL_MIN_DISTANCE);
    outRepDist = dist;
    const float cosNL = max(dot(normal, toSurf / dist), 0.0);
    if (!(cosNL > 0.0))
    {
        return (float3)0.0;
    }

    float emiss = max(meanEmiss, 0.0);
    if (textureIndex != 0u && !(emiss > 0.0))
    {
        emiss = getTextureSampleLod(textureIndex, centerUv, 4.0).b;
    }
    if (!(emiss > 0.0))
    {
        return (float3)0.0;
    }

    const float spotlight = (coneCosOuter > 0.0)
        ? getSpotFactor(cosNL, coneCosInner, coneCosOuter)
        : sqrt(cosNL);
    if (!(spotlight > 0.0))
    {
        return (float3)0.0;
    }

    const float formFactor = q2EvalLtcPolygonFormFactor(
        surf.position, surf.normal, surf.toViewerDir, surf.roughness, worldVerts, numVerts);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float sdrDistScale = q2EvalAreaLightSdrDistScale(area, dist);
    return boostChroma(baseColor) * (emiss * spotlight * sdrScale * sdrDistScale * formFactor) * envBrdf;
}

float3 q2EvalRepPointSphereSpecular(const Surface surf, const float3 center, const float radius,
                                    const float3 color, const float oneOverPdf, out float outRepDist)
{
    const float safeRadius = max(radius, 1e-4);
    const float3 toCenter = center - surf.position;
    const float dCenter = max(length(toCenter), 1e-4);
    outRepDist = dCenter;
    if (dot(surf.normalGeom, toCenter) <= -safeRadius)
    {
        return (float3)0.0;
    }

    const float3 refl = q2RepPointDominantDir(surf.normal, surf.toViewerDir, surf.roughness);
    const float3 repPt = q2ClosestPointOnSphereToRay(surf.position, refl, center, safeRadius);
    float3 l = safeNormalize(repPt - surf.position);
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        l = safeNormalize(toCenter);
        if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
        {
            return (float3)0.0;
        }
    }

    const float effDist = isSdrLightingMode() ? sdrEffectiveDistance(dCenter) : dCenter;
    const float nv = max(q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness), 0.04);
    const float alpha = max(square(surf.roughness), MIN_GGX_ALPHA);
    const float alphaPrime = alpha + safeRadius / (2.0 * max(effDist, safeRadius * 0.5 + 1e-3) * sqrt(nv));
    const float sphereNorm = square(alpha / max(alphaPrime, alpha));
    const float physSinT = safeRadius / max(safeRadius, dCenter);
    const float physDw = safeSolidAngle(2.0 * M_PI * (1.0 - sqrt(max(0.0, 1.0 - physSinT * physSinT))));
    const float dw = min(min(calcSolidAngleForSphere(safeRadius, dCenter), physDw * 1.15), 2.0 * M_PI);
    const float nl = max(dot(surf.normal, l), 0.0);
    const float3 brdf = q2EvalGgxAlpha(surf.normal, surf.toViewerDir, l, alpha, surf.specularColor) * sphereNorm;
    const float3 envBrdfCap = q2EvalEnvBrdf(surf.specularColor, surf.roughness, nv);
    const float3 specLobe = min(brdf * (dw * nl), envBrdfCap);
    return boostChroma(color) * oneOverPdf * specLobe;
}

float3 q2EvalRepPointSpotSpecular(const Surface surf, const SpotLight sp,
                                  const float oneOverPdf, out float outRepDist)
{
    const float safeRadius = max(sp.radius, 1e-4);
    const float3 toCenter = sp.center - surf.position;
    const float dCenter = max(length(toCenter), 1e-4);
    outRepDist = dCenter;
    if (dot(surf.normalGeom, toCenter) <= -safeRadius)
    {
        return (float3)0.0;
    }

    const float spotlight = getDiskSpotFactor(
        sp.center, sp.direction, safeRadius, sp.cosAngleInner, sp.cosAngleOuter, surf.position);
    if (!(spotlight > 0.0))
    {
        return (float3)0.0;
    }

    const float3 refl = q2RepPointDominantDir(surf.normal, surf.toViewerDir, surf.roughness);
    const float3 repPt = q2ClosestPointOnDiskToRay(surf.position, refl, sp.center, sp.direction, safeRadius);
    float3 l = safeNormalize(repPt - surf.position);
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        l = safeNormalize(toCenter);
        if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
        {
            return (float3)0.0;
        }
    }

    const float effDist = isSdrLightingMode() ? sdrEffectiveDistance(dCenter) : dCenter;
    const float nv = max(q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness), 0.04);
    const float alpha = max(square(surf.roughness), MIN_GGX_ALPHA);
    const float alphaPrime = alpha + safeRadius / (2.0 * max(effDist, safeRadius * 0.5 + 1e-3) * sqrt(nv));
    const float sphereNorm = square(alpha / max(alphaPrime, alpha));
    const float physSinT = safeRadius / max(safeRadius, dCenter);
    const float physDw = safeSolidAngle(2.0 * M_PI * (1.0 - sqrt(max(0.0, 1.0 - physSinT * physSinT))));
    const float dw = min(min(calcSolidAngleForSphere(safeRadius, dCenter), physDw * 1.15), 2.0 * M_PI);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float nl = max(dot(surf.normal, l), 0.0);
    const float3 brdf = q2EvalGgxAlpha(surf.normal, surf.toViewerDir, l, alpha, surf.specularColor) * sphereNorm;
    const float3 envBrdfCap = q2EvalEnvBrdf(surf.specularColor, surf.roughness, nv);
    const float3 specLobe = min(brdf * (dw * nl), envBrdfCap);
    return boostChroma(sp.color) * (spotlight * sdrScale * oneOverPdf) * specLobe;
}

float3 q2EvalRepPointTriangleSpecular(const Surface surf, const TriangleLight tri,
                                      const float oneOverPdf, out float outRepDist)
{
    const float3 triCenter = (tri.position[0] + tri.position[1] + tri.position[2]) * (1.0 / 3.0);
    const float dCenter = max(length(triCenter - surf.position), DTAL_MIN_DISTANCE);
    outRepDist = dCenter;

    const float3 refl = q2RepPointDominantDir(surf.normal, surf.toViewerDir, surf.roughness);
    const float3 repPt = q2ClosestPointOnTriangleToRay(
        surf.position, refl, tri.position[0], tri.position[1], tri.position[2]);
    float3 l = safeNormalize(repPt - surf.position);
    float3 evalPt = repPt;
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        evalPt = triCenter;
        l = safeNormalize(triCenter - surf.position);
        if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
        {
            return (float3)0.0;
        }
    }

    const float polySpot = getPolySpotFactor(tri.normal, safeNormalize(surf.position - evalPt));
    if (!(polySpot > 0.0))
    {
        return (float3)0.0;
    }

    const float effRadius = sqrt(max(tri.area, 1e-6) / M_PI);
    const float effDist = isSdrLightingMode() ? sdrEffectiveDistance(dCenter) : dCenter;
    const float nv = max(q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness), 0.04);
    const float alpha = max(square(surf.roughness), MIN_GGX_ALPHA);
    const float alphaPrime = alpha + effRadius / (2.0 * max(effDist, effRadius * 0.5 + 1e-3) * sqrt(nv));
    const float sphereNorm = square(alpha / max(alphaPrime, alpha));
    const float physAreaReg = max(tri.area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float physTriDist = max(length(surf.position - evalPt), DTAL_MIN_DISTANCE);
    const float physTriDw = safeSolidAngle(
        tri.area * abs(dot(tri.normal, safeNormalize(surf.position - evalPt))) *
        safePositiveRcp(square(physTriDist) + physAreaReg));
    const float dw = min(
        q2CapAreaLightSolidAngle(tri.area, calcSolidAngleForArea(tri.area, evalPt, tri.normal, surf.position)),
        physTriDw * 1.15);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float nl = max(dot(surf.normal, l), 0.0);
    const float3 brdf = q2EvalGgxAlpha(surf.normal, surf.toViewerDir, l, alpha, surf.specularColor) * sphereNorm;
    const float3 envBrdfCap = q2EvalEnvBrdf(surf.specularColor, surf.roughness, nv);
    const float3 specLobe = min(brdf * (dw * nl), envBrdfCap);
    return boostChroma(tri.color) * (polySpot * sdrScale * oneOverPdf) * specLobe;
}

float3 q2EvalRepPointAreaCore(const Surface surf, const float3 evalPt, const float3 unitN,
                              const float3 l, const float dCenter, const float evalDist,
                              const float cosEmit, const float area, const float3 color,
                              const float emissScale, const float emitSpot, const float oneOverPdf)
{
    const float effRadius = sqrt(max(area, 1e-6) / M_PI);
    const float effDist = isSdrLightingMode() ? sdrEffectiveDistance(dCenter) : dCenter;
    const float nv = max(q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness), 0.04);
    const float alpha = max(square(surf.roughness), MIN_GGX_ALPHA);
    const float alphaPrime = alpha + effRadius / (2.0 * max(effDist, effRadius * 0.5 + 1e-3) * sqrt(nv));
    // Planar area lights already regularize solid angle by areaReg and cap by envBrdfCap; using
    // linear alpha / alphaPrime (instead of squared sphere normalization) matches
    // q2EvalPolygonLtcRadiance energy smoothly across roughness=0.45 and distance=3x span.
    const float sphereNorm = alpha / max(alphaPrime, alpha);
    const float physAreaReg = max(area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float physDw = safeSolidAngle(
        area * cosEmit * safePositiveRcp(square(evalDist) + physAreaReg));
    const float dw = min(
        q2CapAreaLightSolidAngle(area, calcSolidAngleForArea(area, evalPt, unitN, surf.position)),
        physDw * 1.15);
    const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
    const float nl = max(dot(surf.normal, l), 0.0);
    const float3 brdf = q2EvalGgxAlpha(surf.normal, surf.toViewerDir, l, alpha, surf.specularColor) * sphereNorm;
    const float3 envBrdfCap = q2EvalEnvBrdf(surf.specularColor, surf.roughness, nv);
    const float3 specLobe = min(brdf * (dw * nl), envBrdfCap);
    return boostChroma(color) * (emitSpot * emissScale * sdrScale * oneOverPdf) * specLobe;
}

float3 q2EvalRepPointRectSpecular(const Surface surf, const float3 boxCenter, const float3 unitN,
                                  const float3 uAxis, const float3 vAxis,
                                  const float halfU, const float halfV, const float area,
                                  const float3 color, const float meanEmiss, const uint textureIndex,
                                  const float2 fallbackUv,
                                  const float coneCosInner, const float coneCosOuter,
                                  const float oneOverPdf, out float outRepDist)
{
    const float dCenter = max(length(surf.position - boxCenter), DTAL_MIN_DISTANCE);
    outRepDist = dCenter;
    if (!(area > 0.0))
    {
        return (float3)0.0;
    }

    const float h = dot(surf.position - boxCenter, unitN);
    if (!(h > 1e-4))
    {
        return (float3)0.0;
    }

    const float safeHalfU = max(halfU, 0.0);
    const float safeHalfV = max(halfV, 0.0);
    const float3 refl = q2RepPointDominantDir(surf.normal, surf.toViewerDir, surf.roughness);
    const float rDotN = dot(refl, unitN);
    const float tHit = (rDotN < -1e-4) ? clamp(-h / rDotN, 0.0, dCenter * 4.0) : dCenter;
    const float3 hitRel = (surf.position + refl * tHit) - boxCenter;
    const float clampedU = clamp(dot(hitRel, uAxis), -safeHalfU, safeHalfU);
    const float clampedV = clamp(dot(hitRel, vAxis), -safeHalfV, safeHalfV);
    float3 evalPt = boxCenter + uAxis * clampedU + vAxis * clampedV;

    float3 l = safeNormalize(evalPt - surf.position);
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        evalPt = boxCenter;
        l = safeNormalize(boxCenter - surf.position);
        if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
        {
            return (float3)0.0;
        }
    }

    const float evalDist = max(length(surf.position - evalPt), DTAL_MIN_DISTANCE);
    const float cosEmit = saturate(h / evalDist);
    if (!(cosEmit > 0.0))
    {
        return (float3)0.0;
    }
    const float emitSpot = (coneCosOuter > 0.0)
        ? getSpotFactor(cosEmit, coneCosInner, coneCosOuter)
        : sqrt(cosEmit);
    if (!(emitSpot > 0.0))
    {
        return (float3)0.0;
    }

    float emissScale = max(meanEmiss, 0.0);
    if (textureIndex != 0u && !(emissScale > 1e-5))
    {
        emissScale = getTextureSampleLod(textureIndex, fallbackUv, 4.0).b;
    }
    if (!(emissScale > 0.0))
    {
        return (float3)0.0;
    }

    return q2EvalRepPointAreaCore(
        surf, evalPt, unitN, l, dCenter, evalDist, cosEmit, area,
        color, emissScale, emitSpot, oneOverPdf);
}

float3 q2EvalRepPointDiskSpecular(const Surface surf, const float3 diskCenter, const float3 diskNormal,
                                  const float diskRadius, const float area, const float3 color,
                                  const float meanEmiss, const uint textureIndex,
                                  const float coneCosInner, const float coneCosOuter,
                                  const float oneOverPdf, out float outRepDist)
{
    const float dCenter = max(length(surf.position - diskCenter), DTAL_MIN_DISTANCE);
    outRepDist = dCenter;
    const float nLenSq = dot(diskNormal, diskNormal);
    if (!(nLenSq > 1e-12) || !(area > 0.0))
    {
        return (float3)0.0;
    }

    const float3 unitN = diskNormal * rsqrt(nLenSq);
    const float h = dot(surf.position - diskCenter, unitN);
    if (!(h > 1e-4))
    {
        return (float3)0.0;
    }

    const float safeRadius = max(diskRadius, 1e-4);
    const float3 refl = q2RepPointDominantDir(surf.normal, surf.toViewerDir, surf.roughness);
    float3 evalPt = q2ClosestPointOnDiskToRay(surf.position, refl, diskCenter, unitN, safeRadius);
    float3 l = safeNormalize(evalPt - surf.position);
    if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
    {
        evalPt = diskCenter;
        l = safeNormalize(diskCenter - surf.position);
        if (!(dot(surf.normal, l) > 0.0 && dot(surf.normalGeom, l) > 0.0))
        {
            return (float3)0.0;
        }
    }

    const float evalDist = max(length(surf.position - evalPt), DTAL_MIN_DISTANCE);
    const float cosEmit = saturate(h / evalDist);
    if (!(cosEmit > 0.0))
    {
        return (float3)0.0;
    }
    const float emitSpot = (coneCosOuter > 0.0)
        ? getSpotFactor(cosEmit, coneCosInner, coneCosOuter)
        : sqrt(cosEmit);
    if (!(emitSpot > 0.0))
    {
        return (float3)0.0;
    }

    float emissScale = max(meanEmiss, 0.0);
    if (textureIndex != 0u && !(emissScale > 1e-5))
    {
        emissScale = getTextureSampleLod(textureIndex, float2(0.5, 0.5), 4.0).b;
    }
    if (!(emissScale > 0.0))
    {
        return (float3)0.0;
    }

    return q2EvalRepPointAreaCore(
        surf, evalPt, unitN, l, dCenter, evalDist, cosEmit, area,
        color, emissScale, emitSpot, oneOverPdf);
}

float3 q2EvalDtalGroupLtcSpecular(const Surface surf, const DtalGroupLight g,
                                  const float encodedNormalSpread, const bool allowBackFace,
                                  const uint effectiveSeed, const uint sampleOrd,
                                  const float lightPdf, const float oneOverPdf,
                                  out bool outHandled, out float outRepDist)
{
    outHandled = false;
    outRepDist = 0.0;
    if (g.projector > 0.5 || g.memberCount == 0u || !(g.reach > 0.0))
    {
        return (float3)0.0;
    }

    const float dGroup = length(surf.position - g.center);
    if (dGroup > g.reach + g.boundsRadius)
    {
        outHandled = true;
        outRepDist = dGroup;
        return (float3)0.0;
    }

    const float groupSpan = max(2.0 * g.boundsRadius, 0.25);
    const uint perfTier = q2GetPerfTier();
    const float ltcMaxRough = (perfTier >= 2u) ? 0.22 : ((perfTier == 1u) ? 0.30 : Q2_LTC_GLOSSY_MAX_ROUGHNESS);
    const float ltcSpanMult = (perfTier >= 2u) ? 1.8 : ((perfTier == 1u) ? 2.2 : Q2_LTC_NEAR_SPAN_MULT);
    const bool useFastLod = (surf.roughness > ltcMaxRough) ||
                            (dGroup > ltcSpanMult * groupSpan);
    const uint textureIndex = asuint(g.textureIndex);
    if (useFastLod)
    {
        const float normalSpread = isfinite(encodedNormalSpread) ? saturate(encodedNormalSpread) : 1.0;
        if (normalSpread < 0.25 && dot(g.normal, g.normal) > 1e-6 &&
            dGroup > 1.5 * groupSpan &&
            (textureIndex == 0u || g.meanEmiss > 1e-5))
        {
            const float diskRadius =
                clamp(sqrt(max(g.area, 1e-6) / M_PI), DTAL_MIN_DISTANCE, max(g.boundsRadius, DTAL_MIN_DISTANCE));
            outHandled = true;
            const float3 diskSpec = q2EvalRepPointDiskSpecular(
                surf, g.center, g.normal, diskRadius, g.area, g.color,
                g.meanEmiss, textureIndex, g.coneCosInner, g.coneCosOuter,
                oneOverPdf, outRepDist);
            return diskSpec * q2EvalReachWindow(outRepDist, g.reach);
        }

        uint chosen = 0u;
        float chosenMemberPdf = 1.0;
        if (!q2SelectDtalGroupMember(g, surf.position, surf.normal, surf.normalGeom, true,
                                      allowBackFace, effectiveSeed, q2DtalMemberSaltBase(sampleOrd),
                                      chosen, chosenMemberPdf))
        {
            outHandled = true;
            outRepDist = dGroup;
            return (float3)0.0;
        }

        const ShDtalMember m0 = dtalMembers[g.memberBase + chosen];
        outHandled = true;
        outRepDist = max(length(surf.position - q2EvalDtalMemberCenter(m0)), DTAL_MIN_DISTANCE);
        const int numVerts = clamp((int)m0.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
        const float nLenSq = dot(m0.normal, m0.normal);
        if (numVerts < 3 || !(nLenSq > 1e-12))
        {
            return (float3)0.0;
        }

        const float3 unitN = m0.normal * rsqrt(nLenSq);
        const float3 uAxisRaw = m0.A - unitN * dot(m0.A, unitN);
        const float uLenSq = dot(uAxisRaw, uAxisRaw);
        const float3 uAxis = (uLenSq > 1e-10) ? (uAxisRaw * rsqrt(uLenSq)) : getColumn(getONB(unitN), 0);
        const float3 vAxis = normalize(cross(unitN, uAxis));

        float3 planeOrigin = (float3)0.0;
        float2 centerUv = (float2)0.0;
        float uMin = 0.0;
        float uMax = 0.0;
        float vMin = 0.0;
        float vMax = 0.0;
        for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
        {
            if (i >= numVerts)
            {
                break;
            }
            const float2 uv = m0.uv[i];
            centerUv += uv;
            const float3 wp = m0.C + m0.A * uv.x + m0.B * uv.y;
            if (i == 0)
            {
                planeOrigin = wp;
            }
            else
            {
                const float3 d = wp - planeOrigin;
                const float ku = dot(d, uAxis);
                const float kv = dot(d, vAxis);
                uMin = min(uMin, ku);
                uMax = max(uMax, ku);
                vMin = min(vMin, kv);
                vMax = max(vMax, kv);
            }
        }
        centerUv /= max((float)numVerts, 1.0);
        const float3 boxCenter = planeOrigin + uAxis * (0.5 * (uMin + uMax)) + vAxis * (0.5 * (vMin + vMax));
        const float halfU = max(0.5 * (uMax - uMin), 0.01);
        const float halfV = max(0.5 * (vMax - vMin), 0.01);
        const float boxDist = length(surf.position - boxCenter);
        if (boxDist > g.reach + sqrt(halfU * halfU + halfV * halfV))
        {
            outRepDist = max(boxDist, DTAL_MIN_DISTANCE);
            return (float3)0.0;
        }
        const float invPdf = 1.0 / max(lightPdf * max(chosenMemberPdf, 1e-6), 1e-9);
        const float3 rectSpec = q2EvalRepPointRectSpecular(
            surf, boxCenter, unitN, uAxis, vAxis, halfU, halfV, m0.area,
            g.color, g.meanEmiss, textureIndex, centerUv,
            g.coneCosInner, g.coneCosOuter, invPdf, outRepDist);
        return rectSpec * q2EvalReachWindow(outRepDist, g.reach);
    }

    uint chosen = 0u;
    float chosenMemberPdf = 1.0;
    if (!q2SelectDtalGroupMember(g, surf.position, surf.normal, surf.normalGeom, true,
                                  allowBackFace, effectiveSeed, q2DtalMemberSaltBase(sampleOrd),
                                  chosen, chosenMemberPdf))
    {
        outHandled = true;
        outRepDist = dGroup;
        return (float3)0.0;
    }

    const float3 envBrdf = q2EvalEnvBrdf(surf.specularColor, surf.roughness, q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness));
    const ShDtalMember m0 = dtalMembers[g.memberBase + chosen];
    const float3 m0UnitN = safeNormalize(m0.normal);
    const float3 m0Center = q2EvalDtalMemberCenter(m0);

    // Sum LTC over all coplanar members within reach so a strip fixture produces zero member-choice
    // noise while sharing the single shadow ray vis. Weight by 1 / (lightPdf * P_coplanar) for an
    // exact unbiased estimator across disjoint planes.
    float3 specSum = (float3)0.0;
    float wCoplanar = 0.0;
    float totalWSum = 0.0;
    float distSum = 0.0;
    float weightLumSum = 0.0;
    const uint loopCount = (g.memberCount <= 16u) ? g.memberCount : 1u;

    if (loopCount > 1u)
    {
        for (uint wi = 0u; wi < 16u; wi++)
        {
            if (wi >= g.memberCount)
            {
                break;
            }
            totalWSum += q2EvalDtalMemberImportance(
                g, dtalMembers[g.memberBase + wi], surf.position, surf.normal, surf.normalGeom,
                true, allowBackFace);
        }
    }

    for (uint k = 0u; k < loopCount; k++)
    {
        const uint mi = (loopCount == 1u) ? chosen : k;
        const ShDtalMember m = dtalMembers[g.memberBase + mi];
        if (mi != chosen)
        {
            const float3 mUnitN = safeNormalize(m.normal);
            const float3 mCenter = q2EvalDtalMemberCenter(m);
            if (dot(mUnitN, m0UnitN) <= 0.99 || abs(dot(mCenter - m0Center, m0UnitN)) >= 0.05)
            {
                continue;
            }
            if (length(surf.position - mCenter) > g.reach + sqrt(max(m.area, 0.0)))
            {
                continue;
            }
        }

        const int numVerts = clamp((int)m.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
        float2 uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS];
        for (int vi = 0; vi < MAX_TEXTURED_AREA_LIGHT_VERTS; vi++)
        {
            uvVerts[vi] = m.uv[vi];
        }

        float repDist = 0.0;
        const float3 rawContrib = q2EvalPolygonLtcRadiance(
            surf, m.A, m.B, m.C, m.normal, m.area, uvVerts, numVerts,
            g.color, g.meanEmiss, textureIndex, g.coneCosInner, g.coneCosOuter, envBrdf, repDist);
        const float3 contrib = rawContrib * q2EvalReachWindow(repDist, g.reach);
        const float cLum = getLuminance(contrib);
        specSum += contrib;
        distSum += repDist * cLum;
        weightLumSum += cLum;
        if (loopCount > 1u)
        {
            wCoplanar += q2EvalDtalMemberImportance(
                g, m, surf.position, surf.normal, surf.normalGeom, true, allowBackFace);
        }
    }

    const float probSum = (loopCount == 1u)
        ? max(chosenMemberPdf, 0.0)
        : ((totalWSum > 0.0) ? (wCoplanar / totalWSum) : 0.0);
    if (!(probSum > 0.0))
    {
        return (float3)0.0;
    }

    outHandled = true;
    outRepDist = (weightLumSum > 1e-6) ? (distSum / weightLumSum) : length(surf.position - m0Center);
    const float invPdf = (loopCount == 1u) ? oneOverPdf : (1.0 / max(lightPdf * probSum, 1e-9));
    return specSum * invPdf;
}

// Entry point called by RtRaygenDirect.rgen.hlsl for non-mirror surfaces (r > 0.025).
// Returns true when analytic specular was computed (caller still evaluates diffuse via shadeDiffuse).
bool q2EvalDirectAnalyticSpecular(const Surface surf, const uint lightIndex, const bool isSun,
                                  const bool allowBackFace,
                                  const uint effectiveSeed, const uint sampleOrd,
                                  const float lightPdf, const float oneOverPdf,
                                  out float3 outSpecular, out float outRepDist)
{
    outSpecular = (float3)0.0;
    outRepDist = 0.0;

    if (isSun || lightIndex < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
        lightIndex >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        return false;
    }

    const ShLightEncoded encoded = lightSources[lightIndex];
    const uint lt = encoded.lightType;
    if (lt == LIGHT_TYPE_SPHERE)
    {
        const SphereLight sp = decodeAsSphereLight(encoded);
        const float sdrScale = isSdrLightingMode() ? globalUniform.sdrLightingParams.x : 1.0;
        outSpecular = q2EvalRepPointSphereSpecular(surf, sp.center, sp.radius, sp.color * sdrScale, oneOverPdf, outRepDist);
        outSpecular *= q2EvalReachWindow(outRepDist, q2DecodeLightReach(encoded));
        return true;
    }
    if (lt == LIGHT_TYPE_SPOT)
    {
        outSpecular = q2EvalRepPointSpotSpecular(surf, decodeAsSpotLight(encoded), oneOverPdf, outRepDist);
        outSpecular *= q2EvalReachWindow(outRepDist, q2DecodeLightReach(encoded));
        return true;
    }
    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && lt == LIGHT_TYPE_TRIANGLE)
    {
        outSpecular = q2EvalRepPointTriangleSpecular(surf, decodeAsTriangleLight(encoded), oneOverPdf, outRepDist);
        outSpecular *= q2EvalReachWindow(outRepDist, q2DecodeLightReach(encoded));
        return true;
    }
    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && lt == LIGHT_TYPE_TEXTURED_AREA)
    {
        if (encoded.projector > 0.5)
        {
            return false;
        }
        float3 unitN, uAxis, vAxis, boxCenter;
        float halfU, halfV;
        const bool hasObb = q2DecodeTexturedAreaLocalObb(
            encoded, unitN, uAxis, vAxis, boxCenter, halfU, halfV);
        const float panelSpan = 2.0 * max(halfU, halfV);
        const float dCenter = length(surf.position - boxCenter);
        const uint perfTier = q2GetPerfTier();
        const float ltcMaxRough = (perfTier >= 2u) ? 0.22 : ((perfTier == 1u) ? 0.30 : Q2_LTC_GLOSSY_MAX_ROUGHNESS);
        const float ltcSpanMult = (perfTier >= 2u) ? 1.8 : ((perfTier == 1u) ? 2.2 : Q2_LTC_NEAR_SPAN_MULT);
        if (hasObb && (surf.roughness > ltcMaxRough ||
                       dCenter > ltcSpanMult * max(panelSpan, 0.25)))
        {
            const uint textureIndex = asuint(encoded.data_0.w);
            const float meanEmiss = encoded.data_1.w;
            float2 fallbackUv = (float2)0.0;
            if (textureIndex != 0u && !(meanEmiss > 1e-5))
            {
                const int numVerts = clamp((int)encoded.data_2.w, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
                if (numVerts > 0)
                {
                    const TexturedAreaLight talUv = decodeAsTexturedAreaLight(encoded);
                    for (int i = 0; i < MAX_TEXTURED_AREA_LIGHT_VERTS; i++)
                    {
                        if (i >= numVerts)
                        {
                            break;
                        }
                        fallbackUv += talUv.uvVerts[i];
                    }
                    fallbackUv /= (float)numVerts;
                }
            }
            outSpecular = q2EvalRepPointRectSpecular(
                surf, boxCenter, unitN, uAxis, vAxis, halfU, halfV, encoded.data_7.w,
                encoded.color, meanEmiss, textureIndex, fallbackUv,
                encoded.coneCosInner, encoded.coneCosOuter, oneOverPdf, outRepDist);
            outSpecular *= q2EvalReachWindow(outRepDist, q2DecodeLightReach(encoded));
            return true;
        }
        const TexturedAreaLight tal = decodeAsTexturedAreaLight(encoded);
        const float3 envBrdf = q2EvalEnvBrdf(surf.specularColor, surf.roughness, q2MacroBoundedNdotV(surf.normal, surf.normalGeom, surf.toViewerDir, surf.roughness));
        outSpecular = q2EvalPolygonLtcRadiance(
            surf, tal.A, tal.B, tal.C, tal.normal, tal.area, tal.uvVerts, tal.numVerts,
            tal.color, tal.meanEmiss, asuint(tal.textureIndex), tal.coneCosInner, tal.coneCosOuter,
            envBrdf, outRepDist) * oneOverPdf;
        outSpecular *= q2EvalReachWindow(outRepDist, q2DecodeLightReach(encoded));
        return true;
    }
    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && lt == LIGHT_TYPE_DTAL_GROUP)
    {
        bool handled = false;
        outSpecular = q2EvalDtalGroupLtcSpecular(
            surf, decodeAsDtalGroupLight(encoded), encoded.data_7.w, allowBackFace,
            effectiveSeed, sampleOrd, lightPdf, oneOverPdf, handled, outRepDist);
        return handled;
    }
    return false;
}

#endif
