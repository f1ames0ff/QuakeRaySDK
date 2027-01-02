// Copyright (C) 2018 Tobias Zirr
// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/light_lists.h from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
// which is distributed under the terms of the GNU General Public License
// version 2.  It has been adapted to the renderer interface of this project.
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
// Ported from Q2RTX (GPL v2) shader/light_lists.h, adapted to the qray
// framework: the per-BSP-cluster light lists (q2LightListOffsets /
// q2LightListLights, built on the CPU from the PVS and uploaded each frame)
// are used verbatim like Q2RTX, and the Q2RTX polygon light sampling is
// replaced by qray's ShLightEncoded (sphere/spot/triangle).
//

// HLSL counterpart of Q2LightLists.h. The golden includes no resource layer of its own, because
// both of its consumers -- RtQ2Indirect.rgen and RtRaygenDirect.rgen -- reach it after
// ShaderCommonGLSLFunc.h and Light.h: this header pulls the two counterparts in itself, the
// accessors first so that the light source buffers, globalUniform and the sampled framebuffers
// exist when Light.hlsli is parsed.
//
// Spellings that had to change:
//   * ivec2 -> int2, vec3 -> float3, mat3 -> float3x3. The header has exactly two matrices and
//     both are float3x3: q2SphericalTriArea takes one as a parameter and q2LightSelectionMass
//     builds one, both declared transposed, as the port rules in ShaderCommonHLSL.hlsli require.
//     Their indices live only inside q2SphericalTriArea, see below.
//   * q2GetIsGradient: texelFetch(framebufQ2GradSmplPos_Sampled, pix / Q2_GRAD_DWN, 0) ->
//     framebufQ2GradSmplPos_Sampled.Load(int3(pix / Q2_GRAD_DWN, 0)), the spelling the accessor
//     layer of the ported base uses for the same resource, the samplerless utexture2D of
//     ShaderCommonGLSL.h binding 239 at set DESC_SET_FRAMEBUFFERS (Texture2D<uint4> in
//     ShaderCommonHLSL.hlsli:834). Additionally guarded with q2InGradBounds(...) and bit-31
//     valid-sample mask ((u & (1u << 31)) == 0u) so non-divisible-by-3 resolutions never perform
//     out-of-bounds loads or misclassify uninitialized border texels as gradient samples.
//   * q2GetIsGradient: all(equal(gradStrataPos, pix % Q2_GRAD_DWN)) -> all(posGrad * Q2_GRAD_DWN + gradStrataPos == pix).
//     dxc has no equal() intrinsic for integer vectors ("use of undeclared identifier 'equal'"),
//     because the HLSL comparison operators are already componentwise and yield the same bool2 that
//     glslc lowers both spellings to (OpIEqual + OpAll). EfCommon.hlsli:53 is the same spelling on
//     this side of the port. Q2_GRAD_DWN, Q2_STRATUM_OFFSET_SHIFT and Q2_STRATUM_OFFSET_MASK are not
//     defined by the golden either: they arrive from Q2Asvgf.h, which both of its consumers include
//     immediately before this header (RtQ2Indirect.rgen:43, RtRaygenDirect.rgen:36), so the
//     counterpart of that header stays responsible for them here.
//   * q2AccumulateLightStats: atomicAdd(q2LightStats[addr], 1u) -> InterlockedAdd(q2LightStats[addr], 1u).
//     HLSL has no atomicAdd (dxc stops at "use of undeclared identifier"); the two-argument form of
//     InterlockedAdd is the same atomic add that throws its return value away, which is how the
//     golden's statement uses it, and on this side it lowers to the same OpAtomicIAdd with the
//     same scope and semantics that glslc gives the golden's atomicAdd (measured, see the probe).
//   * q2SphericalTriArea: the golden shifts the three points in place with
//     `positions[i] = positions[i] - p`, a write through a single index, which writes a ROW in
//     HLSL and has no counterpart there at all. The three shifted points are therefore named
//     positions0..2, and the matrix is rebuilt from them as rows and transposed in one statement:
//     transpose(float3x3(positions0, positions1, positions2)) has exactly the three shifted points
//     as its columns, so the one later read of the matrix -- the product of the golden's line that
//     normalizes the centroid -- sees the same values. Rebuilding the matrix also keeps the write,
//     and the read of the same variable that follows it, as the golden has them. Every other read
//     of the golden's `positions[i]` -- the cross product, the three dots of the two early outs,
//     and the three normalized points -- is one of those three locals, which is the value the read
//     had in the golden.
//   * q2SphericalTriArea: `normalize(positions * vec3(1.0 / 3.0))` -> `normalize(mul(positions, (float3)(1.0 / 3.0)))`.
//     The operand order is kept, as the product rule requires, and the scalar is broadcast with a
//     C style cast because dxc refuses vec3(x) with a single scalar. The product was NOT rewritten
//     to (c0 + c1 + c2) / 3, which is the same sum mathematically but not bit-exactly: measured on
//     the probe's constants, the golden's order folds to a different float than the sum of the
//     three columns divided by three. The product is fed by the matrix that was rebuilt from
//     positions0..2 above.
//   * q2LightSelectionMass: the golden declares `mat3 positions` and fills it column by column from
//     l.position[0..2]. A column by column fill has no assignment target in HLSL either, so the
//     matrix is built in one expression and transposed: transpose(float3x3(l.position[0],
//     l.position[1], l.position[2])). l.position is the vec3 position[3] array of TriangleLight, so
//     nothing else about it changes.
//   * mix -> lerp, atan(y, x) -> atan2(y, x). Both are the same operations: HLSL's atan takes one
//     argument and its atan atan2 argument order matches GLSL's atan(y, x).
//   * the #ifndef Q2_LIGHT_LISTS_H_ guard -> #ifndef Q2_LIGHT_LISTS_HLSLI_, the mechanism of the
//     golden with the extension of this base, as the include guard rule requires.
//
// What did not change: every constant and its value, the member set of ShLightEncoded that the
// light selection reads, the uint(...) / int(...) / float(...) constructors (HLSL accepts them for
// the scalar types and they truncate and round the same way), the truncating int(...) casts of
// q2SampleClusterLights' partitions, both of its loops and their break conditions, the early outs of
// q2SphericalTriArea and of q2LightSelectionMass, the `max(area - 1e-5, 0.0) * brdf` tail, the
// 0.1 floor of the statistics read, and the pdf of the last accepted mass over totalMassScaled.
// q2Phong's pow(max(dot(reflect(-L, n), V), 0.0), phongExp) is copied as it is, pow(0.0, x)
// included: the golden does not guard it either.
//
// The header declares no descriptor of its own -- it reads the light lists, the light statistics,
// the cluster sky visibility and the sampled gradient positions of the accessor layer -- so the
// probe pair GLSL/Q2LightLists.probe.comp <-> Probes/Q2LightLists.probe.comp.hlsl is what pins it.
//
// The three cluster accessors (q2GetClusterLightCount, q2GetClusterLight, q2ClusterSeesSky) no
// longer live in this file: master moved them into Q2ClusterLights.h, and their HLSL bodies live
// in Q2ClusterLights.hlsli, which is included here in the golden's position -- right after the
// accessor layer and before the rest of the body. Everything else of the golden is unchanged.

#ifndef Q2_LIGHT_LISTS_HLSLI_
#define Q2_LIGHT_LISTS_HLSLI_
#include "ShaderCommonHLSLFunc.hlsli"
#include "Q2ClusterLights.hlsli"
#include "Light.hlsli"
#include "Q2LightGrid.hlsli"
#include "Q2Asvgf.hlsli"

#define Q2_MAX_BRUTEFORCE_SAMPLING 32

bool q2GetIsGradient(const int2 pix)
{
    // The gradient sample positions are only produced by the denoiser; without
    // it (or outside full 3x3 strata) no pixel may be treated as a gradient sample.
    if (globalUniform.fltEnable.x < 0.5 || globalUniform.fltEnable.y >= 0.5
        || !q2InGradBounds(pix, (int)globalUniform.renderWidth, (int)globalUniform.renderHeight))
    {
        return false;
    }

    const int2 posGrad = pix / Q2_GRAD_DWN;
    const uint u = framebufQ2GradSmplPos_Sampled.Load(int3(posGrad, 0)).r;
    if ((u & (1u << 31)) == 0u)
    {
        return false;
    }

    const int2 gradStrataPos = int2(
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 0)) & Q2_STRATUM_OFFSET_MASK,
        (u >> (Q2_STRATUM_OFFSET_SHIFT * 1)) & Q2_STRATUM_OFFSET_MASK);

    return all(posGrad * Q2_GRAD_DWN + gradStrataPos == pix);
}

float q2RoughnessSquareToSpecPower(const float alpha)
{
    return max(0.01, 2.0 / (alpha * alpha + 1e-4) - 2.0);
}

float q2Phong(float3 n, float3 L, float3 V, float phongExp)
{
    return pow(max(dot(reflect(-L, n), V), 0.0), phongExp);
}

float q2SphericalTriArea(float3x3 positions, float3 p, float3 n, float3 V, float phongExp, float phongScale, float phongWeight)
{
    const float3 positions0 = getColumn(positions, 0) - p;
    const float3 positions1 = getColumn(positions, 1) - p;
    const float3 positions2 = getColumn(positions, 2) - p;
    positions = transpose(float3x3(positions0, positions1, positions2));

    float3 g = cross(positions1 - positions0, positions2 - positions0);
    if (dot(n, positions0) <= 0 && dot(n, positions1) <= 0 && dot(n, positions2) <= 0)
        return 0;
    if (dot(g, positions0) >= 0 && dot(g, positions1) >= 0 && dot(g, positions2) >= 0)
        return 0;

    float3 L = normalize(mul(positions, (float3)(1.0 / 3.0)));
    const float selPhongExp = min(phongExp, 64.0);
    const float selPhongScale = min(phongScale, 32.0);
    float specular = q2Phong(n, L, V, selPhongExp) * selPhongScale;
    float brdf = lerp(1.0, specular, phongWeight);

    float3 A = normalize(positions0);
    float3 B = normalize(positions1);
    float3 C = normalize(positions2);

    float area = 2 * atan2(abs(dot(A, cross(B, C))), 1 + dot(A, B) + dot(B, C) + dot(A, C));
    return max(area - 1e-5, 0.0) * brdf;
}

float q2EvalBrdfSelectionWeightPrecompDist(
    const float3 p, const float3 n, const float3 V, const float3 R, const float baseAlpha,
    const float3 lightCenter, const float lightRadius,
    const float phongExp, const float phongScale, const float phongWeight,
    out float outDistSq, out float outDist)
{
    const float r = max(lightRadius, 1e-4);
    const float3 toLight = lightCenter - p;
    const float nDotToLight = dot(n, toLight);
    if (nDotToLight + r <= 0.0)
    {
        outDistSq = 0.0;
        outDist = 0.0;
        return 0.0;
    }

    outDistSq = dot(toLight, toLight);
    outDist = sqrt(max(outDistSq, 1e-12));
    const float3 L_center = toLight / outDist;
    const float ndlCenter = max(dot(n, L_center), 0.0);
    const float diffuseTerm = max(ndlCenter, 0.15 * saturate((nDotToLight + r) / (2.0 * r)));

    float specTerm = diffuseTerm;
    if (phongWeight > 1e-4 && dot(V, V) > 0.5)
    {
        float3 L_spec = R;
        if (outDist > r)
        {
            const float3 centerToRay = max(dot(toLight, R), 0.0) * R - toLight;
            const float centerToRayLen = length(centerToRay);
            const float tClamp = (centerToRayLen > r) ? (r / centerToRayLen) : 1.0;
            L_spec = safeNormalize(toLight + centerToRay * tClamp);
        }
        const float rDotL = dot(R, L_spec);
        if (dot(n, L_spec) > 0.0 && rDotL > 0.0)
        {
            const float sinTheta = saturate(r / max(outDist, r));
            const float effAlpha = saturate(baseAlpha + 0.5 * sinTheta);
            const float selExp = min(q2RoughnessSquareToSpecPower(effAlpha), 64.0);
            const float selScale = min(phongScale, (selExp + 2.0) / (2.0 * M_PI));
            specTerm = pow(rDotL, selExp) * selScale;
        }
        else
        {
            specTerm = 0.0;
        }
    }

    return max(lerp(diffuseTerm, specTerm, phongWeight), diffuseTerm * 0.15);
}

float q2EvalBrdfSelectionWeightPrecomp(
    const float3 p, const float3 n, const float3 V, const float3 R, const float baseAlpha,
    const float3 lightCenter, const float lightRadius,
    const float phongExp, const float phongScale, const float phongWeight)
{
    float distSq;
    float dist;
    return q2EvalBrdfSelectionWeightPrecompDist(
        p, n, V, R, baseAlpha, lightCenter, lightRadius, phongExp, phongScale, phongWeight, distSq, dist);
}

float q2EvalBrdfSelectionWeight(
    const float3 p, const float3 n, const float3 V,
    const float3 lightCenter, const float lightRadius,
    const float phongExp, const float phongScale, const float phongWeight)
{
    const float3 R = reflect(-V, n);
    const float baseAlpha = sqrt(2.0 / (max(phongExp, 0.0) + 2.0));
    return q2EvalBrdfSelectionWeightPrecomp(
        p, n, V, R, baseAlpha, lightCenter, lightRadius, phongExp, phongScale, phongWeight);
}

float q2AreaDiskSelectionMassCore(const float3 rel, const float distSq, const float distCenter,
                                  const float3 normal, const float nLenSq, const float area,
                                  const float radius, const float normalSpread, out float outCosDisk)
{
    const float spreadSq = max(square(radius) - max(area, 0.0) * (1.0 / M_PI), 0.0);
    const float areaReg = max(area * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
    const float rmsDistSq = distSq + 0.5 * spreadSq;
    const float effDist = sqrt(max(rmsDistSq, square(DTAL_MIN_DISTANCE)));

    outCosDisk = 0.0;
    const float isoCos = 0.28;
    float effCosNL = 0.0;
    if (normalSpread >= 0.999 || !(nLenSq > 1e-6))
    {
        effCosNL = isoCos;
    }
    else
    {
        const float3 unitN = normal * rsqrt(nLenSq);
        const float h = dot(rel, unitN);
        float cosDisk = 0.0;
        if (h > 0.0)
        {
            const float rPerp = sqrt(max(distSq - h * h, 0.0));
            const float dRim = max(rPerp - radius, 0.0);
            cosDisk = h * rsqrt(max(h * h + dRim * dRim, 1e-12));
        }
        outCosDisk = cosDisk;
        float cosTilt = 0.0;
        if (normalSpread > 0.0)
        {
            const float cosAlpha = sqrt(max(1.0 - normalSpread * normalSpread, 0.0));
            const float c = (distCenter > 1e-6) ? (h / distCenter) : 1.0;
            const float s = sqrt(max(1.0 - c * c, 0.0));
            cosTilt = (c >= cosAlpha) ? 1.0 : max(0.0, c * cosAlpha + s * normalSpread);
        }
        effCosNL = saturate(lerp(max(cosDisk, cosTilt * 0.5), isoCos, normalSpread * normalSpread));
    }

    const float effDistSq = (isSdrLightingMode() ? sdrEffectiveDistanceSq(effDist) : rmsDistSq) + areaReg;
    return safeSolidAngle(area * effCosNL * safePositiveRcp(effDistSq));
}

bool q2DecodeTexturedAreaLocalObb(const ShLightEncoded encoded, out float3 outUnitN,
                                  out float3 outUAxis, out float3 outVAxis,
                                  out float3 outBoxCenter, out float outHalfU, out float outHalfV)
{
    const float nLenSq = dot(encoded.data_7.xyz, encoded.data_7.xyz);
    if (!(nLenSq > 1e-12))
    {
        outUnitN = float3(0.0, 0.0, 1.0);
        outUAxis = float3(1.0, 0.0, 0.0);
        outVAxis = float3(0.0, 1.0, 0.0);
        outBoxCenter = encoded.data_2.xyz;
        outHalfU = 0.05;
        outHalfV = 0.05;
        return false;
    }

    outUnitN = encoded.data_7.xyz * rsqrt(nLenSq);
    const float3 uAxisRaw = encoded.data_0.xyz - outUnitN * dot(encoded.data_0.xyz, outUnitN);
    const float uLenSq = dot(uAxisRaw, uAxisRaw);
    outUAxis = (uLenSq > 1e-10) ? (uAxisRaw * rsqrt(uLenSq)) : getColumn(getONB(outUnitN), 0);
    outVAxis = normalize(cross(outUnitN, outUAxis));

    const float rawNumVerts = encoded.data_2.w;
    const uint packedExt16 = (rawNumVerts >= 3.0)
        ? uint(max(rawNumVerts - floor(rawNumVerts), 0.0) * 131072.0 + 0.5)
        : 0u;
    const uint qU = packedExt16 & 0xFFu;
    const uint qV = (packedExt16 >> 8u) & 0xFFu;
    if (qU > 0u && qV > 0u)
    {
        outHalfU = 0.005 * exp2(float(qU - 1u) * (14.643856 / 254.0));
        outHalfV = 0.005 * exp2(float(qV - 1u) * (14.643856 / 254.0));
        const float midU = f16tof32(encoded.__pad0 & 0xFFFFu);
        const float midV = f16tof32(encoded.__pad0 >> 16u);
        outBoxCenter = encoded.data_2.xyz + outUAxis * midU + outVAxis * midV;
        return true;
    }

    const TexturedAreaLight l = decodeAsTexturedAreaLight(encoded);
    outBoxCenter = l.C;
    outHalfU = 0.05;
    outHalfV = 0.05;
    if (l.numVerts >= 3)
    {
        float3 planeOrigin = (float3)0.0;
        float uMin = 0.0;
        float uMax = 0.0;
        float vMin = 0.0;
        float vMax = 0.0;
        for (int i = 0; i < l.numVerts; i++)
        {
            const float3 wp = texturedAreaLightWorldPos(l, l.uvVerts[i]);
            if (i == 0)
            {
                planeOrigin = wp;
            }
            else
            {
                const float3 d = wp - planeOrigin;
                const float ku = dot(d, outUAxis);
                const float kv = dot(d, outVAxis);
                uMin = min(uMin, ku);
                uMax = max(uMax, ku);
                vMin = min(vMin, kv);
                vMax = max(vMax, kv);
            }
        }
        outBoxCenter = planeOrigin + outUAxis * (0.5 * (uMin + uMax)) + outVAxis * (0.5 * (vMin + vMax));
        outHalfU = max(0.5 * (uMax - uMin), 0.01);
        outHalfV = max(0.5 * (vMax - vMin), 0.01);
    }
    else
    {
        const float eqR = max(sqrt(max(l.area, 0.0) / M_PI), 0.05);
        outHalfU = eqR;
        outHalfV = eqR;
    }
    return true;
}

float q2AreaDiskSelectionMass(const float3 center, const float3 normal, const float area,
                              const float radius, const float normalSpread, const float3 p)
{
    const float3 rel = p - center;
    const float distSq = dot(rel, rel);
    const float distCenter = sqrt(distSq);
    const float nLenSq = dot(normal, normal);
    float unusedCosDisk;
    return q2AreaDiskSelectionMassCore(rel, distSq, distCenter, normal, nLenSq, area, radius, normalSpread, unusedCosDisk);
}

float q2LightSelectionMassGeomPrecomp(
    const ShLightEncoded encoded, const float3 p, const float3 n, const float3 nGeom,
    const bool allowBackFace, const float3 V, const float3 R, const float baseAlpha,
    const float phongExp, const float phongScale, const float phongWeight)
{
    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const TriangleLight l = decodeAsTriangleLight(encoded);
        if (!allowBackFace &&
            dot(nGeom, l.position[0] - p) <= 0.0 &&
            dot(nGeom, l.position[1] - p) <= 0.0 &&
            dot(nGeom, l.position[2] - p) <= 0.0)
        {
            return 0.0;
        }
        const float3 triCenter = (l.position[0] + l.position[1] + l.position[2]) * (1.0 / 3.0);
        const float triReachW = q2EvalReachWindow(length(triCenter - p), q2DecodeLightReach(encoded));
        if (!(triReachW > 0.0))
        {
            return 0.0;
        }
        const float3x3 positions = transpose(float3x3(l.position[0], l.position[1], l.position[2]));
        return q2SphericalTriArea(positions, p, n, V, phongExp, phongScale, phongWeight) * triReachW;
    }
    else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const float lightArea = encoded.data_7.w;
        if (!(lightArea > 1e-8))
        {
            return 0.0;
        }
        const float meanEmiss = encoded.data_1.w;
        const float coneCosInner = encoded.coneCosInner;
        const float coneCosOuter = encoded.coneCosOuter;

        const float rawNumVerts = encoded.data_2.w;
        const uint packedExt16 = (rawNumVerts >= 3.0)
            ? uint(max(rawNumVerts - floor(rawNumVerts), 0.0) * 131072.0 + 0.5)
            : 0u;
        const uint qU = packedExt16 & 0xFFu;
        const uint qV = (packedExt16 >> 8u) & 0xFFu;

        float3 unitN;
        float3 uAxis;
        float3 vAxis;
        float3 boxCenter;
        float  halfU;
        float  halfV;
        if (qU > 0u && qV > 0u)
        {
            const float nLenSq = dot(encoded.data_7.xyz, encoded.data_7.xyz);
            if (!(nLenSq > 1e-12))
            {
                return 0.0;
            }
            unitN = encoded.data_7.xyz * rsqrt(nLenSq);
            const float hFast = dot(p - encoded.data_2.xyz, unitN);
            if (!(hFast > 1e-4))
            {
                return 0.0;
            }

            const float3 uAxisRaw = encoded.data_0.xyz - unitN * dot(encoded.data_0.xyz, unitN);
            const float uLenSq = dot(uAxisRaw, uAxisRaw);
            uAxis = (uLenSq > 1e-10) ? (uAxisRaw * rsqrt(uLenSq)) : getColumn(getONB(unitN), 0);
            vAxis = normalize(cross(unitN, uAxis));
            const float midU = f16tof32(encoded.__pad0 & 0xFFFFu);
            const float midV = f16tof32(encoded.__pad0 >> 16u);
            boxCenter = encoded.data_2.xyz + uAxis * midU + vAxis * midV;

            const float3 relFast = p - boxCenter;
            const float distSqFast = dot(relFast, relFast);
            halfU = 0.005 * exp2(float(qU - 1u) * (14.643856 / 254.0));
            halfV = 0.005 * exp2(float(qV - 1u) * (14.643856 / 254.0));
            const float maxSpanSq = max(4.0 * max(halfU * halfU, halfV * halfV), 0.04);
            if ((QR_DIRECT_SPEC_AREA_LIGHTS < 2u || encoded.projector <= 0.5) && distSqFast > 25.0 * maxSpanSq)
            {
                const float effR = max(sqrt(lightArea * (1.0 / M_PI)), 0.03);
                if (!allowBackFace && dot(nGeom, -relFast) + effR <= 1e-4)
                {
                    return 0.0;
                }
                if (dot(n, -relFast) + effR <= 1e-4)
                {
                    return 0.0;
                }

                const float invDist = rsqrt(max(distSqFast, square(DTAL_MIN_DISTANCE)));
                const float dist = distSqFast * invDist;
                const float reachWFast = q2EvalReachWindow(dist, q2DecodeLightReach(encoded));
                if (!(reachWFast > 0.0))
                {
                    return 0.0;
                }
                const float cosDisk = saturate(hFast * invDist);
                const float spotW = (coneCosOuter > 0.0)
                    ? getSpotFactor(cosDisk, coneCosInner, coneCosOuter)
                    : sqrt(cosDisk);
                if (!(spotW > 0.0))
                {
                    return 0.0;
                }

                const float brdfW = q2EvalBrdfSelectionWeightPrecomp(
                    p, n, V, R, baseAlpha, boxCenter, effR, phongExp, phongScale, phongWeight);
                if (!(brdfW > 0.0))
                {
                    return 0.0;
                }

                const float areaReg = max(lightArea * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
                const float effDistSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(dist) : distSqFast;
                const float rawDw = safeSolidAngle(lightArea * cosDisk * safePositiveRcp(effDistSq + areaReg));
                return q2CapAreaLightSolidAngle(lightArea, rawDw) * spotW * brdfW * max(meanEmiss, 1e-4) * reachWFast;
            }
        }
        else if (!q2DecodeTexturedAreaLocalObb(encoded, unitN, uAxis, vAxis, boxCenter, halfU, halfV))
        {
            return 0.0;
        }

        const float3 rel = p - boxCenter;
        const float h = dot(rel, unitN);
        if (!(h > 1e-4))
        {
            return 0.0;
        }

        const float geomProjR = halfU * abs(dot(nGeom, uAxis)) + halfV * abs(dot(nGeom, vAxis));
        if (!allowBackFace && dot(nGeom, -rel) + geomProjR <= 1e-4)
        {
            return 0.0;
        }

        const float shadProjR = halfU * abs(dot(n, uAxis)) + halfV * abs(dot(n, vAxis));
        if (dot(n, -rel) + shadProjR <= 1e-4)
        {
            return 0.0;
        }

        const float du = dot(rel, uAxis);
        const float dv = dot(rel, vAxis);
        float projFrustumW = 1.0;
        if (QR_DIRECT_SPEC_AREA_LIGHTS >= 2u && encoded.projector > 0.5)
        {
            const float maxRad = max(sqrt(halfU * halfU + halfV * halfV), 1e-4);
            const float cOuter = (coneCosOuter > 0.0) ? clamp(coneCosOuter, 0.001, 0.999999) : 0.5;
            const float tanOuter = max(sqrt(max(1.0 - cOuter * cOuter, 0.0)) / cOuter, 1e-3);
            const float focal = maxRad / tanOuter;
            const float projScale = focal / (h + focal);
            const float projU = du * projScale;
            const float projV = dv * projScale;
            const float obbSlack = (int(rawNumVerts) == 3) ? 1.36 : 1.04;
            const float edgeFrac = max(
                max(abs(projU) / max(halfU * obbSlack, 1e-4), abs(projV) / max(halfV * obbSlack, 1e-4)),
                sqrt(projU * projU + projV * projV) / (maxRad * obbSlack));
            if (edgeFrac >= 1.0)
            {
                return 0.0;
            }
            projFrustumW = smoothstep(1.0, 0.85, edgeFrac);
        }

        const float distCenter = sqrt(max(dot(rel, rel), square(DTAL_MIN_DISTANCE)));
        const float maxHalf = max(max(halfU, halfV), 0.05);
        const float minHalf = min(halfU, halfV);
        const float spineFade = 0.5 * (1.0 - smoothstep(1.5, 4.5, distCenter / maxHalf));
        const float spineU = clamp(du, -spineFade * max(halfU - minHalf, 0.0), spineFade * max(halfU - minHalf, 0.0));
        const float spineV = clamp(dv, -spineFade * max(halfV - minHalf, 0.0), spineFade * max(halfV - minHalf, 0.0));
        const float3 effRel = rel - uAxis * spineU - vAxis * spineV;
        const float dEff = sqrt(max(dot(effRel, effRel), square(DTAL_MIN_DISTANCE)));
        const float reachW = q2EvalReachWindow(dEff, q2DecodeLightReach(encoded));
        if (!(reachW > 0.0))
        {
            return 0.0;
        }
        const float cosEff = saturate(h / dEff);

        const float spotW = ((coneCosOuter > 0.0)
            ? getSpotFactor(cosEff, coneCosInner, coneCosOuter)
            : sqrt(cosEff)) * projFrustumW;
        if (!(spotW > 0.0))
        {
            return 0.0;
        }

        const float effR = max(sqrt(lightArea * (1.0 / M_PI)), 0.03);
        float diffuseTerm = q2EvalBrdfSelectionWeightPrecomp(
            p, n, V, R, baseAlpha, boxCenter + uAxis * spineU + vAxis * spineV, effR,
            phongExp, phongScale, 0.0);

        float specTerm = diffuseTerm;
        if ((baseAlpha < 0.45 || phongWeight > 0.15) && phongWeight > 1e-4 && dot(V, V) > 0.5)
        {
            const float rDotN = dot(R, unitN);
            const float tSpec = (rDotN < -1e-4) ? min(-h / rDotN, 64.0) : dEff;
            const float3 specRel = rel + R * tSpec;
            const float3 specPt = boxCenter +
                uAxis * clamp(dot(specRel, uAxis), -halfU, halfU) +
                vAxis * clamp(dot(specRel, vAxis), -halfV, halfV);
            const float3 L_spec = safeNormalize(specPt - p);
            if (dot(n, L_spec) > 0.0)
            {
                const float rFoot = sqrt(halfU * halfV);
                const float sinTheta = saturate(rFoot / max(dEff, rFoot));
                const float effAlpha = saturate(baseAlpha + 0.5 * sinTheta);
                const float selExp = min(q2RoughnessSquareToSpecPower(effAlpha), 64.0);
                const float selScale = min(phongScale, (selExp + 2.0) / (2.0 * M_PI));
                specTerm = pow(max(dot(R, L_spec), 0.0), selExp) * selScale;
            }
            else
            {
                specTerm = 0.0;
            }
        }
        const float brdfW = max(lerp(diffuseTerm, specTerm, phongWeight), diffuseTerm * 0.15);
        if (!(brdfW > 0.0))
        {
            return 0.0;
        }

        const float areaReg = max(lightArea * (0.5 / M_PI), square(DTAL_MIN_DISTANCE));
        const float distSq = isSdrLightingMode() ? sdrEffectiveDistanceSq(dEff) : square(dEff);
        const float rawDw = safeSolidAngle(lightArea * cosEff * safePositiveRcp(distSq + areaReg));
        const float mass = q2CapAreaLightSolidAngle(lightArea, rawDw) * spotW;

        return mass * brdfW * max(meanEmiss, 1e-4) * reachW;
    }
    else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        const DtalGroupLight l = decodeAsDtalGroupLight(encoded);
        const float radius = max(l.boundsRadius, 0.05);
        const float normalSpread = saturate(encoded.data_7.w);
        const float nLenSq = dot(l.normal, l.normal);
        const bool hasGroupDir = (normalSpread < 0.999 && nLenSq > 1e-6);
        const float3 unitN = hasGroupDir ? (l.normal * rsqrt(nLenSq)) : float3(0.0, 0.0, 1.0);

        const float geomSin = hasGroupDir
            ? saturate(sqrt(max(1.0 - square(dot(nGeom, unitN)), 0.0)) + normalSpread)
            : 1.0;
        if (!allowBackFace && dot(nGeom, l.center - p) + radius * geomSin <= 1e-4)
        {
            return 0.0;
        }

        const float shadSin = hasGroupDir
            ? saturate(sqrt(max(1.0 - square(dot(n, unitN)), 0.0)) + normalSpread)
            : 1.0;
        const float areaEqR = max(sqrt(max(l.area, 0.0) * (1.0 / M_PI)), 0.03);
        const float brdfRadius = clamp(areaEqR + 0.25 * max(radius * shadSin - areaEqR, 0.0), 0.02, radius);
        float distSq;
        float dist;
        const float brdfW = q2EvalBrdfSelectionWeightPrecompDist(
            p, n, V, R, baseAlpha, l.center, brdfRadius, phongExp, phongScale, phongWeight, distSq, dist);
        if (brdfW <= 0.0)
        {
            return 0.0;
        }

        const float reachW = q2EvalReachWindow(max(dist - radius, 0.0), q2DecodeLightReach(encoded));
        if (!(reachW > 0.0))
        {
            return 0.0;
        }

        const float3 rel = p - l.center;
        float unusedCosDisk;
        float mass = q2CapAreaLightSolidAngle(
            l.area, q2AreaDiskSelectionMassCore(rel, distSq, dist, l.normal, nLenSq, l.area, radius, normalSpread, unusedCosDisk));
        if (mass > 0.0 && hasGroupDir)
        {
            const float h = dot(unitN, rel);
            if (normalSpread < 0.05 && !(h > 1e-4))
            {
                return 0.0;
            }
            const float spreadBlend = saturate(normalSpread * 2.0);
            if (h > 1e-4)
            {
                const float rPerp = length(rel - unitN * h);
                const float dRim = max(rPerp - radius, 0.0);
                const float cosRim = h * rsqrt(max(h * h + dRim * dRim, 1e-12));
                const float dirFactor = (l.coneCosOuter > 0.0)
                    ? getSpotFactor(cosRim, l.coneCosInner, l.coneCosOuter)
                    : sqrt(max(cosRim, 0.0));
                mass *= lerp(dirFactor, 1.0, spreadBlend * spreadBlend);
            }
            else if (l.coneCosOuter > 0.0)
            {
                mass *= spreadBlend * spreadBlend;
            }
        }

        return mass * max(l.meanEmiss, 1e-4) * brdfW * reachW;
    }
    else
    {
        const float rawR = max(encoded.data_0.w, 0.0);
        if (!allowBackFace && dot(nGeom, encoded.data_0.xyz - p) + rawR <= 1e-4)
        {
            return 0.0;
        }

        const float radius = max(rawR, 0.02);
        float distSq;
        float dist;
        const float brdfW = q2EvalBrdfSelectionWeightPrecompDist(
            p, n, V, R, baseAlpha, encoded.data_0.xyz, radius, phongExp, phongScale, phongWeight, distSq, dist);
        if (brdfW <= 0.0)
        {
            return 0.0;
        }

        const float reachW = q2EvalReachWindow(max(dist - rawR, 0.0), q2DecodeLightReach(encoded));
        if (!(reachW > 0.0))
        {
            return 0.0;
        }

        float sa = calcSolidAngleForSphere(encoded.data_0.w, max(dist, encoded.data_0.w));

        if (encoded.lightType == LIGHT_TYPE_SPOT)
        {
            const SpotLight l = decodeAsSpotLight(encoded);
            const float3 lightToSurf = (dist > 1e-6) ? ((p - encoded.data_0.xyz) / dist) : (float3)0.0;
            sa *= getSpotFactor(max(dot(l.direction, lightToSurf), 0.0), l.cosAngleInner, l.cosAngleOuter);
        }

        return sa * brdfW * reachW;
    }
}

float q2LightSelectionMassPrecomp(const ShLightEncoded encoded, const float3 p, const float3 n, const float3 V,
                                  const float3 R, const float baseAlpha,
                                  const float phongExp, const float phongScale, const float phongWeight)
{
    return q2LightSelectionMassGeomPrecomp(
        encoded, p, n, n, false, V, R, baseAlpha, phongExp, phongScale, phongWeight);
}

float q2LightSelectionMass(const ShLightEncoded encoded, const float3 p, const float3 n, const float3 V,
                           const float phongExp, const float phongScale, const float phongWeight)
{
    const float3 R = reflect(-V, n);
    const float baseAlpha = sqrt(2.0 / (max(phongExp, 0.0) + 2.0));
    return q2LightSelectionMassPrecomp(
        encoded, p, n, V, R, baseAlpha, phongExp, phongScale, phongWeight);
}

void q2DecodeLightRepresentativeSphere(const ShLightEncoded encoded, out float3 outCenter, out float outRadius)
{
    if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float3 p0 = encoded.data_0.xyz;
        const float3 p1 = encoded.data_1.xyz;
        const float3 p2 = encoded.data_2.xyz;
        outCenter = (p0 + p1 + p2) * (1.0 / 3.0);
        outRadius = max(max(length(p0 - outCenter), length(p1 - outCenter)),
                        max(length(p2 - outCenter), 0.02));
    }
    else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        float3 unitN;
        float3 uAxis;
        float3 vAxis;
        float3 boxCenter;
        float  halfU;
        float  halfV;
        if (q2DecodeTexturedAreaLocalObb(encoded, unitN, uAxis, vAxis, boxCenter, halfU, halfV))
        {
            outCenter = boxCenter;
            outRadius = max(sqrt(halfU * halfU + halfV * halfV), 0.03);
        }
        else
        {
            outCenter = encoded.data_2.xyz;
            outRadius = max(sqrt(max(encoded.data_7.w, 0.0) / M_PI), 0.05);
        }
    }
    else if (QR_DIRECT_SPEC_AREA_LIGHTS != 0u && encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        outCenter = encoded.data_2.xyz;
        outRadius = max(encoded.data_1.w, 0.05);
    }
    else
    {
        outCenter = encoded.data_0.xyz;
        outRadius = max(encoded.data_0.w, 0.02);
    }
}

float q2FastMass(float m, float stratumMax)
{
    if (!(m > 0.0))
    {
        return 0.0;
    }

    return max(m, 0.001 * stratumMax);
}

bool q2ResolveGridTailSample(
    const uint cell, const ShLightGridTail tail, const float uTail,
    out uint outLightIndex, out float outBeta, out float outTailInvProb)
{
    const uint li = tail.packedIndexAndBeta & 0xFFFFu;
    const float beta = float(tail.packedIndexAndBeta >> 16u) * (1.0 / 65535.0);
    if (!(beta > 0.0))
    {
        outLightIndex = uint(LIGHT_INDEX_NONE);
        outBeta = 0.0;
        outTailInvProb = 0.0;
        return false;
    }

    uint resolvedLi = uint(LIGHT_INDEX_NONE);
    float resolvedInvProb = 0.0;
    if (li == uint(Q2_LIGHT_GRID_TAIL_POOL_SENTINEL))
    {
        if (!q2ReadLightGridTailPoolWithU(cell, asuint(tail.tailInvProb), uTail, resolvedLi, resolvedInvProb))
        {
            outLightIndex = uint(LIGHT_INDEX_NONE);
            outBeta = 0.0;
            outTailInvProb = 0.0;
            return false;
        }
    }
    else if (li < uint(LIGHT_INDEX_NONE) && tail.tailInvProb > 0.0)
    {
        resolvedLi = li;
        resolvedInvProb = tail.tailInvProb;
    }
    else
    {
        outLightIndex = uint(LIGHT_INDEX_NONE);
        outBeta = 0.0;
        outTailInvProb = 0.0;
        return false;
    }

    if (resolvedLi < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
        resolvedLi >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        outLightIndex = uint(LIGHT_INDEX_NONE);
        outBeta = 0.0;
        outTailInvProb = 0.0;
        return false;
    }

    outLightIndex = resolvedLi;
    outBeta = beta;
    outTailInvProb = resolvedInvProb;
    return true;
}

struct Q2GridRestirCellInfo
{
    uint  cell;
    uint  fastCount;
    uint  base;
    uint  totalCdf;
    uint  cdfSkip;
    uint  minSlot;
    uint  tailLight;
    float tailBeta;
    float tailInvProb;
    uint  tailPoolEncoded;
    uint  tailCandidateCount;
    bool  isTailPool;
    bool  hasTail;
};

Q2GridRestirCellInfo q2PrepareGridLightRestir(const int gridCell)
{
    Q2GridRestirCellInfo info;
    info.cell = 0u;
    info.fastCount = 0u;
    info.base = 0u;
    info.totalCdf = 0u;
    info.cdfSkip = 0u;
    info.minSlot = 0u;
    info.tailLight = uint(LIGHT_INDEX_NONE);
    info.tailBeta = 0.0;
    info.tailInvProb = 0.0;
    info.tailPoolEncoded = 0u;
    info.tailCandidateCount = 0u;
    info.isTailPool = false;
    info.hasTail = false;

    if (gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return info;
    }

    const uint cell = uint(gridCell);
    info.cell = cell;
    info.fastCount = min(q2LightGridCounts[cell], uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL));

    const ShLightGridTail tail = q2LightGridTail[cell];
    const uint tailLi = tail.packedIndexAndBeta & 0xFFFFu;
    const float tailBeta = float(tail.packedIndexAndBeta >> 16u) * (1.0 / 65535.0);
    if (tailBeta > 0.0)
    {
        if (tailLi == uint(Q2_LIGHT_GRID_TAIL_POOL_SENTINEL))
        {
            const uint encoded = asuint(tail.tailInvProb);
            const uint poolBase = encoded & 0x3FFFFu;
            const uint poolCount = ((encoded >> 18u) & 0xFFFu) + 1u;
            if ((encoded & 0xC0000000u) == 0x40000000u &&
                poolCount <= 3968u &&
                poolBase + poolCount <= uint(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY))
            {
                const uint first = uint(Q2_LIGHT_GRID_TAIL_POOL_BASE) + 4u + 2u * poolBase;
                const float total = asfloat(q2LightGridIds[first + 2u * (poolCount - 1u) + 1u]);
                if (total > 0.0 && isfinite(total))
                {
                    info.isTailPool = true;
                    info.hasTail = true;
                    info.tailBeta = tailBeta;
                    info.tailPoolEncoded = encoded;
                    info.tailCandidateCount = poolCount;
                }
            }
        }
        else if (tailLi >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) &&
                 tailLi < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount &&
                 tail.tailInvProb > 0.0)
        {
            info.hasTail = true;
            info.tailLight = tailLi;
            info.tailBeta = tailBeta;
            info.tailInvProb = tail.tailInvProb;
            info.tailCandidateCount = 1u;
        }
    }

    if (info.fastCount > 0u)
    {
        info.base = q2LightGridOffsets[uint(Q2_LIGHT_GRID_HEADER_WORDS) + cell];
        info.totalCdf = (q2LightGridIds[info.base + info.fastCount - 1u] >> 16u) & 0x3FFFu;
    }

    return info;
}

void q2ProposeGridLightRestirPrepared(
    const Q2GridRestirCellInfo info, const float2 rng,
    out uint outLightIndex, out float outSourcePdf)
{
    outLightIndex = uint(LIGHT_INDEX_NONE);
    outSourcePdf = 0.0;

    const float effectiveBeta = info.hasTail ? info.tailBeta : 0.0;

    if (info.fastCount == 0u || (info.hasTail && rng.x < effectiveBeta))
    {
        if (!info.hasTail)
        {
            return;
        }

        uint chosenTailLight = info.tailLight;
        float chosenTailInvProb = info.tailInvProb;
        if (info.isTailPool &&
            !q2ReadLightGridTailPoolWithU(info.cell, info.tailPoolEncoded, rng.y, chosenTailLight, chosenTailInvProb))
        {
            return;
        }

        if (chosenTailLight >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) &&
            chosenTailLight < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount &&
            chosenTailInvProb > 0.0)
        {
            outLightIndex = chosenTailLight;
            outSourcePdf = ((info.fastCount == 0u) ? 1.0 : effectiveBeta) / chosenTailInvProb;
        }
        return;
    }

    const float u = clamp(rng.y, 0.0, 0.999999);
    const uint  base = info.base;
    const uint  fastCount = info.fastCount;
    const uint  totalCdf = info.totalCdf;
    uint        slot = 0u;
    float       slotProb = 0.0;

    if (totalCdf > info.cdfSkip && info.minSlot < fastCount)
    {
        const uint remCdf = totalCdf - info.cdfSkip;
        const uint targetCdf = info.cdfSkip + min(uint(u * float(remCdf)) + 1u, remCdf);
        uint lo = info.minSlot;
        uint hi = fastCount - 1u;

        for (uint step = 0u; step < 7u; step++)
        {
            if (lo >= hi)
            {
                break;
            }
            const uint mid = (lo + hi) >> 1u;
            const uint midCdf = (q2LightGridIds[base + mid] >> 16u) & 0x3FFFu;
            if (midCdf < targetCdf)
            {
                lo = mid + 1u;
            }
            else
            {
                hi = mid;
            }
        }

        slot = lo;
        const uint curCdf = (q2LightGridIds[base + slot] >> 16u) & 0x3FFFu;
        const uint prevCdf = (slot > 0u) ? ((q2LightGridIds[base + slot - 1u] >> 16u) & 0x3FFFu) : 0u;
        const uint effPrev = max(prevCdf, info.cdfSkip);
        const uint binWidth = (curCdf > effPrev) ? (curCdf - effPrev) : 1u;
        slotProb = float(binWidth) / float(remCdf);
    }
    else
    {
        slot = min(uint(u * u * float(fastCount)), fastCount - 1u);
        slotProb = sqrt(float(slot + 1u) / float(fastCount)) - sqrt(float(slot) / float(fastCount));
    }

    const uint id = q2LightGridIds[base + slot];
    if (((id >> Q2_LIGHT_GRID_ID_TYPE_SHIFT) & Q2_LIGHT_GRID_ID_TYPE_MASK) != uint(Q2_LIGHT_GRID_ID_TYPE_LIGHT))
    {
        return;
    }

    const uint li = id & Q2_LIGHT_GRID_ID_INDEX_MASK;
    if (li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
        li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
    {
        return;
    }

    outLightIndex = li;
    outSourcePdf = (1.0 - effectiveBeta) * slotProb;
}

void q2ProposeGridLightRestir(
    const int gridCell, const float2 rng,
    out uint outLightIndex, out float outSourcePdf)
{
    q2ProposeGridLightRestirPrepared(
        q2PrepareGridLightRestir(gridCell), rng, outLightIndex, outSourcePdf);
}

void q2SampleGridLightsFastRisGeom(
    const uint cell, const uint base, const uint fastCount, const float effectiveBeta,
    const float rFast, const float rngZ,
    const float3 p, const float3 n, const float3 nGeom, const bool allowBackFace,
    const float3 V, const float3 R, const float baseAlpha,
    const float phongExp, const float phongScale, const float phongWeight,
    out uint outLightIndex, out uint outSlot, out float outPdf, out float outMass)
{
    outLightIndex = LIGHT_INDEX_NONE;
    outSlot = 0u;
    outPdf = 0.0;
    outMass = 0.0;

    const uint rngState = q2LightGridTailHash(
        asuint(rFast) ^ (asuint(rngZ) * 0x9e3779b9u) ^ (cell * 0x85ebca6bu));

    if (fastCount <= 4u)
    {
        float weightSum = 0.0;
        uint  selectedLi = uint(LIGHT_INDEX_NONE);
        uint  selectedSlot = 0u;
        float selectedTarget = 0.0;

        for (uint slot = 0u; slot < fastCount; slot++)
        {
            const uint id = q2LightGridIds[base + slot];
            if (((id >> Q2_LIGHT_GRID_ID_TYPE_SHIFT) & Q2_LIGHT_GRID_ID_TYPE_MASK) != Q2_LIGHT_GRID_ID_TYPE_LIGHT)
            {
                continue;
            }

            const uint li = id & Q2_LIGHT_GRID_ID_INDEX_MASK;
            if (li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
                li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
            {
                continue;
            }

            const ShLightEncoded l = lightSources[li];
            const float t = q2LightSelectionMassGeomPrecomp(
                l, p, n, nGeom, allowBackFace, V, R, baseAlpha, phongExp, phongScale, phongWeight) *
                abs(getLuminance(l.color));
            if (!(t > 0.0) || !isfinite(t))
            {
                continue;
            }

            weightSum += t;
            const float uSel = float(q2LightGridTailHash(rngState ^ ((slot + 1u) * 0x27d4eb2du)) >> 8u) *
                               (1.0 / 16777216.0);
            if (selectedLi == uint(LIGHT_INDEX_NONE) || uSel * weightSum < t)
            {
                selectedLi = li;
                selectedSlot = slot;
                selectedTarget = t;
            }
        }

        if (selectedLi == uint(LIGHT_INDEX_NONE) || !(selectedTarget > 0.0) ||
            !(weightSum > 0.0) || !isfinite(weightSum))
        {
            return;
        }

        outLightIndex = selectedLi;
        outSlot = selectedSlot;
        outPdf = (1.0 - effectiveBeta) * selectedTarget / weightSum;
        outMass = selectedTarget;
        return;
    }

    // Reuse the prebuilt 14-bit fast-list CDF with streaming K=4 stratified RIS in registers.
    // hasTail is cleared here because the tail branch was already sampled by the caller at
    // effectiveBeta, so q2ProposeGridLightRestirPrepared returns exact conditional proposal PDF q_i.
    Q2GridRestirCellInfo infoFast;
    infoFast.cell = cell;
    infoFast.fastCount = fastCount;
    infoFast.base = base;
    infoFast.totalCdf = (q2LightGridIds[base + fastCount - 1u] >> 16u) & 0x3FFFu;
    infoFast.cdfSkip = 0u;
    infoFast.minSlot = 0u;
    infoFast.tailLight = uint(LIGHT_INDEX_NONE);
    infoFast.tailBeta = 0.0;
    infoFast.tailInvProb = 0.0;
    infoFast.tailPoolEncoded = 0u;
    infoFast.tailCandidateCount = 0u;
    infoFast.isTailPool = false;
    infoFast.hasTail = false;

    const uint kRisCandidates = 4u;
    float weightSum = 0.0;
    uint  selectedLi = uint(LIGHT_INDEX_NONE);
    float selectedTarget = 0.0;

    for (uint c = 0u; c < kRisCandidates; c++)
    {
        const uint h0 = q2LightGridTailHash(rngState ^ ((c * 3u + 1u) * 0x27d4eb2du));
        const uint h1 = q2LightGridTailHash(rngState ^ ((c * 3u + 2u) * 0x165667b1u));
        const float uJitter = float(h0 >> 8u) * (1.0 / 16777216.0);
        const float uCdf = frac(rFast + (float(c) + uJitter) * (1.0 / float(kRisCandidates)));
        const float uSel = float(h1 >> 8u) * (1.0 / 16777216.0);

        uint  li = uint(LIGHT_INDEX_NONE);
        float propPdf = 0.0;
        q2ProposeGridLightRestirPrepared(infoFast, float2(0.0, uCdf), li, propPdf);
        if (li == uint(LIGHT_INDEX_NONE) || !(propPdf > 0.0))
        {
            continue;
        }

        const ShLightEncoded l = lightSources[li];
        const float t = q2LightSelectionMassGeomPrecomp(
            l, p, n, nGeom, allowBackFace, V, R, baseAlpha, phongExp, phongScale, phongWeight) *
            abs(getLuminance(l.color));
        const float w = (t > 0.0 && isfinite(t)) ? (t / propPdf) : 0.0;
        if (w > 0.0 && isfinite(w))
        {
            weightSum += w;
            if (selectedLi == uint(LIGHT_INDEX_NONE) || uSel * weightSum < w)
            {
                selectedLi = li;
                selectedTarget = t;
            }
        }
    }

    if (selectedLi == uint(LIGHT_INDEX_NONE) || !(selectedTarget > 0.0) ||
        !(weightSum > 0.0) || !isfinite(weightSum))
    {
        return;
    }

    outLightIndex = selectedLi;
    outSlot = 0u;
    outPdf = (1.0 - effectiveBeta) * selectedTarget * float(kRisCandidates) / weightSum;
    outMass = selectedTarget;
}

void q2SampleGridLightsGeom(
    const int gridCell, const float3 p, const float3 n, const float3 nGeom, const bool allowBackFace,
    const float3 V, const float phongExp, const float phongScale, const float phongWeight, const float3 rng,
    out uint outLightIndex, out uint outSlot, out float outPdf, out float outMass)
{
    outLightIndex = LIGHT_INDEX_NONE;
    outSlot = 0u;
    outPdf = 0.0;
    outMass = 0.0;

    if (gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return;
    }

    const uint cell = uint(gridCell);
    const uint fastCount = min(q2LightGridCounts[cell], uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL));
    const ShLightGridTail tail = q2LightGridTail[cell];

    uint  tailLight   = uint(LIGHT_INDEX_NONE);
    float tailBeta    = 0.0;
    float tailInvProb = 0.0;
    const bool hasTail = q2ResolveGridTailSample(cell, tail, rng.y, tailLight, tailBeta, tailInvProb);

    const float effectiveBeta = hasTail ? tailBeta : 0.0;

    if (fastCount == 0u)
    {
        if (hasTail)
        {
            outLightIndex = tailLight;
            outSlot = uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL);
            outPdf = 1.0 / tailInvProb;
            outMass = 1.0;
        }
        return;
    }

    if (hasTail && rng.x < effectiveBeta)
    {
        outLightIndex = tailLight;
        outSlot = uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL);
        outPdf = effectiveBeta / tailInvProb;
        outMass = 1.0;
        return;
    }

    const float rFast = clamp((rng.x - effectiveBeta) / max(1.0 - effectiveBeta, 1e-6), 0.0, 0.999999);
    const uint  base = q2LightGridOffsets[uint(Q2_LIGHT_GRID_HEADER_WORDS) + cell];
    const float3 R = (phongWeight > 1e-4) ? reflect(-V, n) : n;
    const float  baseAlpha = (phongWeight > 1e-4) ? sqrt(2.0 / (max(phongExp, 0.0) + 2.0)) : 1.0;

    q2SampleGridLightsFastRisGeom(
        cell, base, fastCount, effectiveBeta, rFast, rng.z,
        p, n, nGeom, allowBackFace, V, R, baseAlpha, phongExp, phongScale, phongWeight,
        outLightIndex, outSlot, outPdf, outMass);
}

void q2SampleGridLightsGeom2(
    const int gridCell, const float3 p, const float3 n, const float3 nGeom, const bool allowBackFace,
    const float3 V, const float phongExp, const float phongScale, const float phongWeight,
    const float3 rng0, const float3 rng1,
    out uint outLightIndex0, out float outPdf0,
    out uint outLightIndex1, out float outPdf1)
{
    outLightIndex0 = LIGHT_INDEX_NONE;
    outPdf0 = 0.0;
    outLightIndex1 = LIGHT_INDEX_NONE;
    outPdf1 = 0.0;

    if (gridCell < 0 || gridCell >= int(Q2_LIGHT_GRID_CELLS))
    {
        return;
    }

    const uint cell = uint(gridCell);
    const uint fastCount = min(q2LightGridCounts[cell], uint(Q2_LIGHT_GRID_MAX_IDS_PER_CELL));
    const ShLightGridTail tail = q2LightGridTail[cell];

    uint tailLight0 = uint(LIGHT_INDEX_NONE);
    float tailBeta0 = 0.0;
    float tailInvProb0 = 0.0;
    const bool hasTail0 = q2ResolveGridTailSample(cell, tail, rng0.y, tailLight0, tailBeta0, tailInvProb0);
    const float effBeta0 = hasTail0 ? tailBeta0 : 0.0;

    uint tailLight1 = uint(LIGHT_INDEX_NONE);
    float tailBeta1 = 0.0;
    float tailInvProb1 = 0.0;
    const bool hasTail1 = q2ResolveGridTailSample(cell, tail, rng1.y, tailLight1, tailBeta1, tailInvProb1);
    const float effBeta1 = hasTail1 ? tailBeta1 : 0.0;

    if (fastCount == 0u)
    {
        if (hasTail0)
        {
            outLightIndex0 = tailLight0;
            outPdf0 = 1.0 / tailInvProb0;
        }
        if (hasTail1)
        {
            outLightIndex1 = tailLight1;
            outPdf1 = 1.0 / tailInvProb1;
        }
        return;
    }

    bool needFast0 = true;
    if (hasTail0 && rng0.x < effBeta0)
    {
        outLightIndex0 = tailLight0;
        outPdf0 = effBeta0 / tailInvProb0;
        needFast0 = false;
    }

    bool needFast1 = true;
    if (hasTail1 && rng1.x < effBeta1)
    {
        outLightIndex1 = tailLight1;
        outPdf1 = effBeta1 / tailInvProb1;
        needFast1 = false;
    }

    if (!needFast0 && !needFast1)
    {
        return;
    }

    const uint base = q2LightGridOffsets[uint(Q2_LIGHT_GRID_HEADER_WORDS) + cell];
    const float3 R = (phongWeight > 1e-4) ? reflect(-V, n) : n;
    const float baseAlpha = (phongWeight > 1e-4) ? sqrt(2.0 / (max(phongExp, 0.0) + 2.0)) : 1.0;

    if (needFast0)
    {
        const float rFast0 = clamp((rng0.x - effBeta0) / max(1.0 - effBeta0, 1e-6), 0.0, 0.999999);
        uint slot0;
        float mass0;
        q2SampleGridLightsFastRisGeom(
            cell, base, fastCount, effBeta0, rFast0, rng0.z,
            p, n, nGeom, allowBackFace, V, R, baseAlpha, phongExp, phongScale, phongWeight,
            outLightIndex0, slot0, outPdf0, mass0);
    }

    if (needFast1)
    {
        const float rFast1 = clamp((rng1.x - effBeta1) / max(1.0 - effBeta1, 1e-6), 0.0, 0.999999);
        uint slot1;
        float mass1;
        q2SampleGridLightsFastRisGeom(
            cell, base, fastCount, effBeta1, rFast1, rng1.z,
            p, n, nGeom, allowBackFace, V, R, baseAlpha, phongExp, phongScale, phongWeight,
            outLightIndex1, slot1, outPdf1, mass1);
    }
}

void q2SampleGridLights2(
    const int gridCell, const float3 p, const float3 n, const float3 V,
    const float phongExp, const float phongScale, const float phongWeight,
    const float3 rng0, const float3 rng1,
    out uint outLightIndex0, out float outPdf0,
    out uint outLightIndex1, out float outPdf1)
{
    q2SampleGridLightsGeom2(
        gridCell, p, n, n, false, V, phongExp, phongScale, phongWeight, rng0, rng1,
        outLightIndex0, outPdf0, outLightIndex1, outPdf1);
}

void q2SampleGridLights(
    const int gridCell, const float3 p, const float3 n, const float3 V,
    const float phongExp, const float phongScale, const float phongWeight, const float3 rng,
    out uint outLightIndex, out uint outSlot, out float outPdf, out float outMass)
{
    q2SampleGridLightsGeom(
        gridCell, p, n, n, false, V, phongExp, phongScale, phongWeight, rng,
        outLightIndex, outSlot, outPdf, outMass);
}

void q2SampleGridLightsRisDiffuse(
    const int gridCell, const float3 p, const float3 n,
    const uint seed, const uint salt,
    out uint outLightIndex, out float outOneOverPdf)
{
    outLightIndex = LIGHT_INDEX_NONE;
    outOneOverPdf = 0.0;

    const Q2GridRestirCellInfo info = q2PrepareGridLightRestir(gridCell);
    if (info.fastCount == 0u && !info.hasTail)
    {
        return;
    }

    const uint risCands = min(info.fastCount + info.tailCandidateCount, 4u);
    const uint risBase = 4096u + salt * 16u;

    uint selectedLi = LIGHT_INDEX_NONE;
    float selectedTarget = 0.0;
    float wSum = 0.0;

    for (uint c = 0u; c < risCands; c++)
    {
        uint li = uint(LIGHT_INDEX_NONE);
        float propPdf = 0.0;
        const float2 propRng = float2(
            rnd24(seed, risBase + c * 3u),
            rnd24(seed, risBase + c * 3u + 1u));
        q2ProposeGridLightRestirPrepared(info, propRng, li, propPdf);

        if (li == uint(LIGHT_INDEX_NONE) || !(propPdf > 0.0))
        {
            continue;
        }

        const ShLightEncoded l = lightSources[li];
        const float target = q2LightSelectionMassPrecomp(
            l, p, n, (float3)0.0, n, 1.0, 1.0, 1.0, 0.0) * abs(getLuminance(l.color));
        const float w = (target > 0.0) ? min(target / propPdf, target * 1024.0) : 0.0;
        if (w > 0.0)
        {
            wSum += w;
            if (rnd16(seed, risBase + c * 3u + 2u) * wSum < w)
            {
                selectedLi = li;
                selectedTarget = target;
            }
        }
    }

    if (selectedLi != uint(LIGHT_INDEX_NONE) && selectedTarget > 0.0 && wSum > 0.0)
    {
        outLightIndex = selectedLi;
        outOneOverPdf = (wSum / float(risCands)) / selectedTarget;
    }
}

#endif
