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

#ifdef DESC_SET_VERTEX_DATA
#ifdef DESC_SET_GLOBAL_UNIFORM
#ifdef DESC_SET_TEXTURES
#include "Subsurface.hlsli"

#ifndef PORTAL_FLAG_SUBD_BAKED_NORMALS
#define PORTAL_FLAG_SUBD_BAKED_NORMALS (1u << 9)
#endif

#if !defined(HITINFO_SUBD_BASIS_DEFINED) && (defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL))
#define HITINFO_SUBD_BASIS_DEFINED
float3 unpackSubdOctNormalSnorm8(uint packed16)
{
    const int qx = (int(packed16 & 0xFFu) << 24) >> 24;
    const int qy = (int((packed16 >> 8u) & 0xFFu) << 24) >> 24;
    float x = max(-1.0, float(qx) / 127.0);
    float y = max(-1.0, float(qy) / 127.0);
    const float z = 1.0 - abs(x) - abs(y);
    if (z < 0.0)
    {
        const float ox = (1.0 - abs(y)) * ((x >= 0.0) ? 1.0 : -1.0);
        const float oy = (1.0 - abs(x)) * ((y >= 0.0) ? 1.0 : -1.0);
        x = ox;
        y = oy;
    }
    return safeNormalize(float3(x, y, z));
}

float3 getSubdBakedNormalBasis(
    int instanceId,
    int instCustomIndex,
    int localGeometryIndex,
    int primitiveId,
    float3 baryCoords,
    float3 fallbackNormalGeom)
{
    const int globalGeometryIndex = getGeometryIndex(instanceId, instCustomIndex, localGeometryIndex);
    const ShGeometryInstance inst = geometryInstances[globalGeometryIndex];
    const bool isDynamic = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    const uint3 vi = isDynamic
        ? getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId)
        : getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primitiveId);
    const uint p0 = (isDynamic ? g_dynamicVertices[vi[0]].cluster : g_staticVertices[vi[0]].cluster) >> 16u;
    const uint p1 = (isDynamic ? g_dynamicVertices[vi[1]].cluster : g_staticVertices[vi[1]].cluster) >> 16u;
    const uint p2 = (isDynamic ? g_dynamicVertices[vi[2]].cluster : g_staticVertices[vi[2]].cluster) >> 16u;
    const float3x3 model3 = (float3x3)inst.model;
    const float3 n0 = safeNormalize(transformNormalInverseTranspose(model3, unpackSubdOctNormalSnorm8(p0)));
    const float3 n1 = safeNormalize(transformNormalInverseTranspose(model3, unpackSubdOctNormalSnorm8(p1)));
    const float3 n2 = safeNormalize(transformNormalInverseTranspose(model3, unpackSubdOctNormalSnorm8(p2)));
    float3 nBasis = safeNormalize(n0 * baryCoords.x + n1 * baryCoords.y + n2 * baryCoords.z);
    if (dot(fallbackNormalGeom, nBasis) < 0.0)
    {
        nBasis *= -1.0;
    }
    return nBasis;
}
#endif

#if defined(HITINFO_INL_PRIM)
float3 processAlbedoGradSingle(
    uint geometryInstanceFlags,
    const float2 texCoord0,
    uint albedoTex0,
    const float4 materialColor0,
    const float2 dPdx0,
    const float2 dPdy0)
{
    float3 dst = materialColor0.rgb;
    if (albedoTex0 != MATERIAL_NO_TEXTURE)
    {
        const uint blend0 = geometryInstanceFlags & MATERIAL_BLENDING_MASK_FIRST_LAYER;
        const float4 src = materialColor0 * getTextureSampleGrad(albedoTex0, texCoord0, dPdx0, dPdy0);
        const bool opq = (blend0 & (MATERIAL_BLENDING_FLAG_OPAQUE | MATERIAL_BLENDING_FLAG_ALPHA)) != 0u;
        const bool add = (blend0 & MATERIAL_BLENDING_FLAG_ADD) != 0u;
        const bool shd = (blend0 & MATERIAL_BLENDING_FLAG_SHADE) != 0u;
        dst = float(opq) * src.rgb +
              float(add) * (src.rgb + (float3)1.0) +
              float(shd) * (src.rgb * 2.0);
    }
    return clamp(dst, (float3)0.0, (float3)1.0);
}
#endif

#if defined(HITINFO_INL_PRIM)
float3 processAlbedoGrad(uint geometryInstanceFlags, const float2 texCoords[3], const uint3 materials[3], const float4 materialColors[3], const float2 dPdx[3], const float2 dPdy[3])
#elif defined(HITINFO_INL_RFL)
float3 processAlbedoRayConeDeriv(uint geometryInstanceFlags, const float2 texCoords[3], const uint3 materials[3], const float4 materialColors[3], const DerivativeSet derivSet)
#elif defined(HITINFO_INL_INDIR)
float3 processAlbedo(uint geometryInstanceFlags, const float2 texCoords[3], const uint3 materials[3], const float4 materialColors[3], float lod)
#endif
{
#if defined(HITINFO_INL_PRIM) && defined(HITINFO_PRIM_SIMPLE)
    return processAlbedoGradSingle(
        geometryInstanceFlags, texCoords[0],
        materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], materialColors[0],
        dPdx[0], dPdy[0]);
#else
    const uint blendsFlags[3] =
    {
        (geometryInstanceFlags & MATERIAL_BLENDING_MASK_FIRST_LAYER)  >> (MATERIAL_BLENDING_FLAG_BIT_COUNT * 0),
        (geometryInstanceFlags & MATERIAL_BLENDING_MASK_SECOND_LAYER) >> (MATERIAL_BLENDING_FLAG_BIT_COUNT * 1),
        (geometryInstanceFlags & MATERIAL_BLENDING_MASK_THIRD_LAYER)  >> (MATERIAL_BLENDING_FLAG_BIT_COUNT * 2)
    };

    float3 dst = (float3)1.0;
    bool hasAnyAlbedoTexture = false;

    for (int i = 0; i < MATERIAL_MAX_ALBEDO_LAYERS; i++)
    {
        if (i > 0 && (geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u)
        {
            continue;
        }
        if (materials[i][MATERIAL_ALBEDO_ALPHA_INDEX] != MATERIAL_NO_TEXTURE)
        {
            const float4 src = materialColors[i] *
        #if defined(HITINFO_INL_PRIM)
                getTextureSampleGrad(materials[i][MATERIAL_ALBEDO_ALPHA_INDEX], texCoords[i], dPdx[i], dPdy[i]);
        #elif defined(HITINFO_INL_RFL)
                getTextureSampleDerivSet(materials[i][MATERIAL_ALBEDO_ALPHA_INDEX], texCoords[i], derivSet, i);
        #elif defined(HITINFO_INL_INDIR)
                getTextureSampleLod(materials[i][MATERIAL_ALBEDO_ALPHA_INDEX], texCoords[i], lod);
        #endif

            bool opq = (blendsFlags[i] & MATERIAL_BLENDING_FLAG_OPAQUE) != 0;
            bool alp = (blendsFlags[i] & MATERIAL_BLENDING_FLAG_ALPHA)  != 0;
            bool add = (blendsFlags[i] & MATERIAL_BLENDING_FLAG_ADD)    != 0;
            bool shd = (blendsFlags[i] & MATERIAL_BLENDING_FLAG_SHADE)  != 0;

            opq = opq || (alp && i == 0);
            alp = alp && !opq;

            dst = float(opq) * (src.rgb) +
                  float(alp) * (src.rgb * src.a + dst * (1 - src.a)) +
                  float(add) * (src.rgb + dst) +
                  float(shd) * (src.rgb * dst * 2);

            hasAnyAlbedoTexture = true;
        }
    }

    dst = lerp(materialColors[0].rgb, dst, float(hasAnyAlbedoTexture));

    return clamp(dst, (float3)0.0, (float3)1.0);
#endif
}


#if defined(HITINFO_INL_INDIR)
float3 getHitInfoAlbedoOnly(ShPayload pl)
{
    int instanceId, instCustomIndex;
    int geomIndex, primIndex;

    unpackInstanceIdAndCustomIndex(pl.instIdAndIndex, instanceId, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(pl.geomAndPrimIndex, geomIndex, primIndex);

#if defined(HITINFO_INL_INDIR)
    const ShTriangle tr = getTriangleCompact(instanceId, instCustomIndex, geomIndex, primIndex);
#else
    const ShTriangle tr = getTriangle(instanceId, instCustomIndex, geomIndex, primIndex);
#endif

    const float2 inBaryCoords = pl.baryCoords;
    const float3 baryCoords = float3(1.0f - inBaryCoords.x - inBaryCoords.y, inBaryCoords.x, inBaryCoords.y);

    const float2 texCoords[3] =
    {
        getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoords)),
        mul(tr.layerTexCoord[1], baryCoords),
        mul(tr.layerTexCoord[2], baryCoords)
    };

    return processAlbedo(tr.geometryInstanceFlags, texCoords, tr.materials, tr.materialColors, 0);
}

ShPayload makePayloadFromCompactHit(
    const uint instIdAndIndex, const uint geomAndPrimIndex, const float2 baryCoords)
{
    ShPayload pl;
    pl.baryCoords = baryCoords;
    pl.instIdAndIndex = instIdAndIndex;
    pl.geomAndPrimIndex = geomAndPrimIndex;
    pl.glassTint = (float3)1.0;
    pl.glassDistance = 0.0;
    pl.glassFilter = (float4)0.0;
    return pl;
}

void getCompactHitSurfaceBasicEx(
    const uint instIdAndIndex,
    const uint geomAndPrimIndex,
    const float2 baryCoords,
    const float3 rayOrigin,
    out float3 hitPos,
    out float3 normalGeom,
    out uint cluster,
    out bool isSky,
    out bool isBackface,
    out uint geometryInstanceFlags,
    out float geomEmission)
{
    int instanceId, instCustomIndex;
    int geomIndex, primIndex;
    unpackInstanceIdAndCustomIndex(instIdAndIndex, instanceId, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(geomAndPrimIndex, geomIndex, primIndex);

    isSky = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_SKY) != 0;

    const ShTriangle tr = getTriangleCompact(instanceId, instCustomIndex, geomIndex, primIndex);
    const float3 bary = float3(1.0 - baryCoords.x - baryCoords.y, baryCoords.x, baryCoords.y);
    hitPos = mul(tr.positions, bary);
    cluster = tr.cluster;
    geometryInstanceFlags = tr.geometryInstanceFlags;
    geomEmission = tr.geomEmission;

    float3 faceN = safeNormalize(cross(
        getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
        getColumn(tr.positions, 2) - getColumn(tr.positions, 0)));
    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_INVERTED_NORMALS) != 0u)
    {
        faceN *= -1.0;
    }

    const float3 toHit = hitPos - rayOrigin;
    isBackface = dot(faceN, toHit) > 0.0;

    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_EXACT_NORMALS) == 0u)
    {
        normalGeom = safeNormalize(mul(tr.normals, bary));
    }
    else
    {
        normalGeom = faceN;
    }
    if (dot(normalGeom, toHit) > 0.0)
    {
        normalGeom *= -1.0;
    }
}

void getCompactHitSurfaceBasic(
    const uint instIdAndIndex,
    const uint geomAndPrimIndex,
    const float2 baryCoords,
    const float3 rayOrigin,
    out float3 hitPos,
    out float3 normalGeom,
    out uint cluster,
    out bool isSky,
    out bool isBackface)
{
    uint unusedFlags = 0u;
    float unusedEmission = 0.0;
    getCompactHitSurfaceBasicEx(
        instIdAndIndex, geomAndPrimIndex, baryCoords, rayOrigin,
        hitPos, normalGeom, cluster, isSky, isBackface, unusedFlags, unusedEmission);
}
#endif


#if defined(HITINFO_INL_PRIM)
float getBounceLOD(float roughness, float viewDist, float hitDist, float screenWidth, float bounceMipBias)
{
    const float alpha = square(saturate(roughness));
    const float pixelScale = max(3840.0 / max(screenWidth, 1.0), 1.0);
    const float coneWidth = ((viewDist + hitDist) * 0.10 +
                             hitDist * alpha * 16.0 +
                             viewDist * alpha * 2.0) * pixelScale;
    return max(0.0, log2(max(coneWidth, 1.0)) + bounceMipBias);
}
#endif


#if defined(HITINFO_INL_PRIM)
float3 intersectRayTriangle(const float3x3 positions, const float3 orig, const float3 dir)
{
    const float3 edge1 = getColumn(positions, 1) - getColumn(positions, 0);
    const float3 edge2 = getColumn(positions, 2) - getColumn(positions, 0);

    const float3 pvec = cross(dir, edge2);

    const float det = dot(edge1, pvec);
    if (abs(det) < 1e-12)
    {
        return float3(1.0, 0.0, 0.0);
    }
    const float invDet = 1.0 / det;

    const float3 tvec = orig - getColumn(positions, 0);
    const float3 qvec = cross(tvec, edge1);

    const float u = dot(tvec, pvec) * invDet;
    const float v = dot(dir, qvec) * invDet;

    return float3(1 - u - v, u, v);
}
#endif


#if (defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL)) && !defined(HITINFO_PARALLAX_GEOM_DEFINED)
#define HITINFO_PARALLAX_GEOM_DEFINED
bool setupParallaxGeometry(
    const ShTriangle tr,
    const float3 hitPosition,
    const float3 normalGeom,
    const float3 rayOrigin,
    out uint outNrmTex,
    out float outEffScale,
    out float outOutwardBias,
    out float3 outToCam,
    out float3 outViewTS,
    out float outMaxWorldDepth,
    out float2 outMaxDeltaUV)
{
    outNrmTex = tr.materials[0][MATERIAL_NORMAL_INDEX];
    outEffScale = 0.0;
    outOutwardBias = 0.0;
    outToCam = (float3)0.0;
    outViewTS = float3(0.0, 0.0, 1.0);
    outMaxWorldDepth = 0.0;
    outMaxDeltaUV = (float2)0.0;

    const float parallaxScale =
        ((tr.geometryInstanceFlags & (GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
                                      GEOM_INST_FLAG_MEDIA_TYPE_WATER |
                                      GEOM_INST_FLAG_SUBSURFACE)) == 0u
         && tr.materials[2][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE
         && outNrmTex != MATERIAL_NO_TEXTURE)
        ? clamp(tr.materialColors[2].z, 0.0, 0.25)
        : 0.0;
    if (!(parallaxScale > 1e-4))
    {
        return false;
    }

    // layerColors[2].w: 0 = emboss (outward, default), > 0.5 = bevel (inward)
    outOutwardBias = (tr.materialColors[2].w > 0.5) ? 0.0 : 1.0;

    outToCam = safeNormalize(rayOrigin - hitPosition);
    const float3 bitangent = cross(normalGeom, tr.tangent.xyz) * tr.tangent.w;
    outViewTS = float3(
        dot(outToCam, tr.tangent.xyz),
        dot(outToCam, bitangent),
        dot(outToCam, normalGeom));

    const float grazingFade = smoothstep(0.08, 0.28, outViewTS.z);
    outEffScale = parallaxScale * grazingFade;
    if (!(outEffScale > 1e-4))
    {
        return false;
    }

    const float3 e1 = getColumn(tr.positions, 1) - getColumn(tr.positions, 0);
    const float3 e2 = getColumn(tr.positions, 2) - getColumn(tr.positions, 0);
    const float3x2 tc = transpose(tr.layerTexCoord[0]);
    const float2 du1 = tc[1] - tc[0];
    const float2 du2 = tc[2] - tc[0];
    const float uvDet = du1.x * du2.y - du2.x * du1.y;
    if (!(abs(uvDet) > 1e-10))
    {
        outEffScale = 0.0;
        return false;
    }

    const float invDet = 1.0 / uvDet;
    const float3 dPdu = (e1 * du2.y - e2 * du1.y) * invDet;
    const float3 dPdv = (e2 * du1.x - e1 * du2.x) * invDet;
    const float metersPerU = max(length(dPdu), 1e-3);
    const float metersPerV = max(length(dPdv), 1e-3);
    const float avgTileMeters = sqrt(metersPerU * metersPerV);

    outMaxWorldDepth = outEffScale * avgTileMeters;
    outMaxDeltaUV = (-outViewTS.xy / max(outViewTS.z, 0.25)) * outMaxWorldDepth / float2(metersPerU, metersPerV);
    const float deltaLen = length(outMaxDeltaUV);
    if (deltaLen > 0.35)
    {
        const float clampRatio = 0.35 / deltaLen;
        outMaxDeltaUV *= clampRatio;
        outMaxWorldDepth *= clampRatio;
    }
    return true;
}
#endif

#if defined(HITINFO_INL_PRIM) && !defined(HITINFO_PRIM_SIMPLE)
void computeParallaxOcclusionPrimary(
    const ShTriangle tr,
    const float3 hitPosition,
    const float3 normalGeom,
    const float3 rayOrigin,
    const float2 dTdx0,
    const float2 dTdy0,
    inout float2 uv,
    out float3 outToCam,
    out float outPomRayDist,
    out float outEffScale,
    out float outHitHeight)
{
    outPomRayDist = 0.0;
    outHitHeight = 1.0;

    uint nrmTex = MATERIAL_NO_TEXTURE;
    float outwardBias = 0.0;
    float3 viewTS = float3(0.0, 0.0, 1.0);
    float maxWorldDepth = 0.0;
    float2 maxDeltaUV = (float2)0.0;
    if (!setupParallaxGeometry(tr, hitPosition, normalGeom, rayOrigin, nrmTex, outEffScale, outwardBias, outToCam, viewTS, maxWorldDepth, maxDeltaUV))
    {
        return;
    }

    const float duvPerPx = max(length(dTdx0), length(dTdy0));
    const float screenPomPx = length(maxDeltaUV) / max(duvPerPx, 1e-6);
    if (screenPomPx < 0.35)
    {
        outEffScale = 0.0;
        return;
    }

    const float2 baseUV = uv;
    const float hitDist = length(rayOrigin - hitPosition);
    const float nearFactor = 1.0 - smoothstep(1.5, 8.0, hitDist);
    const float farLayers = lerp(16.0, 6.0, saturate(viewTS.z));
    const float nearLayers = lerp(32.0, 14.0, saturate(viewTS.z));
    const float pomLayerScale = smoothstep(0.35, 2.5, screenPomPx);
    const int numLayers = max(2, (int)round(lerp(farLayers, nearLayers, nearFactor) * pomLayerScale));

    const float2 texSize = max((float2)getTextureSize(nrmTex, 0), (float2)1.0);
    const float2 pxDx = dTdx0 * texSize;
    const float2 pxDy = dTdy0 * texSize;
    const float footPx = sqrt(max(dot(pxDx, pxDx), dot(pxDy, pxDy)));
    const float pomGradScale = (footPx > 1e-5) ? max(1.0, 1.35 / footPx) : 1.0;
    const float2 pomDx = dTdx0 * pomGradScale;
    const float2 pomDy = dTdy0 * pomGradScale;

    float2 prevUV = baseUV - maxDeltaUV * outwardBias;
    float prevDepth = 0.0;
    float2 curUV = prevUV;
    float curDepth = 0.0;
    float hVal = getTextureSampleGrad(nrmTex, prevUV, pomDx, pomDy).a;
    float prevSurfDepth = 1.0 - hVal;
    float curSurfDepth = prevSurfDepth;
    int hitStep = -1;

    for (int i = 0; i <= numLayers; i++)
    {
        curDepth = (i == numLayers) ? 1.0 : ((float)i / (float)numLayers);
        curUV = baseUV + maxDeltaUV * (curDepth - outwardBias);
        hVal = getTextureSampleGrad(nrmTex, curUV, pomDx, pomDy).a;
        curSurfDepth = 1.0 - hVal;
        if (curDepth >= curSurfDepth)
        {
            hitStep = i;
            break;
        }
        prevUV = curUV;
        prevDepth = curDepth;
        prevSurfDepth = curSurfDepth;
    }

    float hitDepth = curDepth;
    if (hitStep > 0)
    {
        float2 loUV = prevUV;
        float2 hiUV = curUV;
        float loD = prevDepth;
        float hiD = curDepth;
        float loSurfD = prevSurfDepth;
        float hiSurfD = curSurfDepth;
        [unroll]
        for (int b = 0; b < 4; b++)
        {
            const float2 midUV = 0.5 * (loUV + hiUV);
            const float midD = 0.5 * (loD + hiD);
            const float midH = getTextureSampleGrad(nrmTex, midUV, pomDx, pomDy).a;
            const float midSurfD = 1.0 - midH;
            if (midD >= midSurfD)
            {
                hiUV = midUV;
                hiD = midD;
                hiSurfD = midSurfD;
            }
            else
            {
                loUV = midUV;
                loD = midD;
                loSurfD = midSurfD;
            }
        }
        const float loGap = max(0.0, loSurfD - loD);
        const float hiGap = max(0.0, hiD - hiSurfD);
        const float interpW = saturate(loGap / max(loGap + hiGap, 1e-5));
        uv = lerp(loUV, hiUV, interpW);
        hitDepth = lerp(loD, hiD, interpW);
        outHitHeight = getTextureSampleGrad(nrmTex, uv, pomDx, pomDy).a;
    }
    else if (hitStep == 0)
    {
        uv = baseUV - maxDeltaUV * outwardBias;
        hitDepth = 0.0;
        outHitHeight = hVal;
    }
    else
    {
        uv = baseUV + maxDeltaUV * (1.0 - outwardBias);
        hitDepth = 1.0;
        outHitHeight = hVal;
    }

    const float signedDepth = hitDepth - outwardBias;
    const float pomWorldDepth = maxWorldDepth * signedDepth;
    outPomRayDist = pomWorldDepth / max(viewTS.z, 0.25);
    outPomRayDist = max(outPomRayDist, -max(hitDist - 0.02, 0.0));
}

float computeParallaxCavityAO(
    const uint nrmTex,
    const float2 uv,
    const float2 dTdx0,
    const float2 dTdy0,
    const float effScale,
    const float hitHeight)
{
    if (!(effScale > 1e-4) || nrmTex == MATERIAL_NO_TEXTURE)
    {
        return 1.0;
    }

    const float2 texSize = max((float2)getTextureSize(nrmTex, 0), (float2)1.0);
    const float2 texel = 1.0 / texSize;
    const float2 pxDx = dTdx0 * texSize;
    const float2 pxDy = dTdy0 * texSize;
    const float ssdoStrength = globalUniform.ssdoParams.x;
    const bool ssdoActive = (ssdoStrength > 0.5);
    const float footPx = sqrt(max(dot(pxDx, pxDx), dot(pxDy, pxDy)));
    const float maxFootPx = ssdoActive ? 1.25 : 2.25;
    if (footPx > maxFootPx)
    {
        return 1.0;
    }
    const float aoGradScale = (footPx > 1e-5) ? max(1.0, 2.5 / footPx) : 1.0;
    const float2 aoDx = dTdx0 * aoGradScale;
    const float2 aoDy = dTdy0 * aoGradScale;
    const float centerH = lerp(hitHeight, getTextureSampleGrad(nrmTex, uv, aoDx, aoDy).a, 0.75);
    static const float2 kOffsets[8] = {
        float2( 2.5,  0.0), float2(-2.5,  0.0), float2( 0.0,  2.5), float2( 0.0, -2.5),
        float2( 4.5,  4.5), float2(-4.5,  4.5), float2( 4.5, -4.5), float2(-4.5, -4.5)
    };
    float occ = 0.0;
    if (ssdoActive)
    {
        [unroll]
        for (int k = 0; k < 4; k++)
        {
            const float nh = getTextureSampleGrad(nrmTex, uv + kOffsets[k] * texel, aoDx, aoDy).a;
            occ += max(0.0, (nh - centerH) - 0.045);
        }
        occ *= 0.25;
    }
    else
    {
        [unroll]
        for (int k = 0; k < 8; k++)
        {
            const float nh = getTextureSampleGrad(nrmTex, uv + kOffsets[k] * texel, aoDx, aoDy).a;
            occ += max(0.0, (nh - centerH) - 0.045);
        }
        occ *= 0.125;
    }
    return clamp(1.0 - occ * saturate(effScale * 14.0) * 1.10, 0.45, 1.0);
}
#endif

#if defined(HITINFO_INL_RFL)
void computeParallaxOcclusionRefl(
    const ShTriangle tr,
    const float3 hitPosition,
    const float3 normalGeom,
    const float3 rayOrigin,
    const DerivativeSet derivSet,
    inout float2 uv)
{
    uint nrmTex = MATERIAL_NO_TEXTURE;
    float effScale = 0.0;
    float outwardBias = 0.0;
    float3 toCam = (float3)0.0;
    float3 viewTS = float3(0.0, 0.0, 1.0);
    float maxWorldDepth = 0.0;
    float2 maxDeltaUV = (float2)0.0;
    if (!setupParallaxGeometry(tr, hitPosition, normalGeom, rayOrigin, nrmTex, effScale, outwardBias, toCam, viewTS, maxWorldDepth, maxDeltaUV))
    {
        return;
    }

    const float2 baseUV = uv;
    const int numLayers = 8;
    float2 prevUV = baseUV - maxDeltaUV * outwardBias;
    float prevDepth = 0.0;
    float2 curUV = prevUV;
    float curDepth = 0.0;
    int hitStep = -1;

    for (int i = 0; i <= numLayers; i++)
    {
        curDepth = (i == numLayers) ? 1.0 : ((float)i / (float)numLayers);
        curUV = baseUV + maxDeltaUV * (curDepth - outwardBias);
        const float hVal = getTextureSampleDerivSet(nrmTex, curUV, derivSet, 0).a;
        if (curDepth >= (1.0 - hVal))
        {
            hitStep = i;
            break;
        }
        prevUV = curUV;
        prevDepth = curDepth;
    }

    if (hitStep > 0)
    {
        float2 loUV = prevUV;
        float2 hiUV = curUV;
        float loD = prevDepth;
        float hiD = curDepth;
        [unroll]
        for (int b = 0; b < 3; b++)
        {
            const float2 midUV = 0.5 * (loUV + hiUV);
            const float midD = 0.5 * (loD + hiD);
            const float midH = getTextureSampleDerivSet(nrmTex, midUV, derivSet, 0).a;
            if (midD >= (1.0 - midH))
            {
                hiUV = midUV;
                hiD = midD;
            }
            else
            {
                loUV = midUV;
                loD = midD;
            }
        }
        uv = 0.5 * (loUV + hiUV);
    }
    else if (hitStep == 0)
    {
        uv = baseUV - maxDeltaUV * outwardBias;
    }
    else
    {
        uv = baseUV + maxDeltaUV * (1.0 - outwardBias);
    }
}
#endif


#if defined(HITINFO_INL_PRIM)

ShHitInfo getHitInfoPrimaryRay(
    const ShPayload pl,
    const float3 rayOrigin, const float3 rayDirAX, const float3 rayDirAY,
    out float2 motion, out float motionDepthLinear,
    out float3 gradDepth, out float depthNDC, out float depthLinear,
    out float screenEmission,
    out uint emissionBlendCode,
    out float outPomRayDist)

#elif defined(HITINFO_INL_RFL)

ShHitInfo getHitInfoWithRayCone_ReflectionRefraction(
    const ShPayload pl, const RayCone rayCone,
    const float3 rayOrigin, const float3 rayDir, const float3 viewDir,
    const float3x3 virtualMotionBasis,
    const float3 virtualPosOffsetCurToPrev,
    inout float3 virtualPosForMotion,
    out float3 outHitDeltaCurToPrev,
    out float rayLen,
    out float2 motion, out float motionDepthLinear,
    out float screenEmission,
    out uint emissionBlendCode,
    float roughnessBlur,
    bool enablePom = true)

#elif defined(HITINFO_INL_INDIR)

ShHitInfo getHitInfoBounce(
    const ShPayload pl, const float3 rayOrigin, float originRoughness, float bounceMipBias)

#endif
{
    ShHitInfo h;
    h.transparency = 1.0f;
    h.glassParams = (float2)0.0f;
    h.glassColor = (float3)1.0f;
    h.subsurface = (float4)0.0f;
    h.vertexEmission = (float3)0.0f;
    h.cavityOcclusion = 0.0f;

    int instanceId, instCustomIndex;
    int geomIndex, primIndex;

    unpackInstanceIdAndCustomIndex(pl.instIdAndIndex, instanceId, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(pl.geomAndPrimIndex, geomIndex, primIndex);

#if defined(HITINFO_INL_INDIR)
    const ShTriangle tr = getTriangleCompact(instanceId, instCustomIndex, geomIndex, primIndex);
#else
    const ShTriangle tr = getTriangle(instanceId, instCustomIndex, geomIndex, primIndex);
#endif

    const float2 inBaryCoords = pl.baryCoords;
    const float3 baryCoords = float3(1.0f - inBaryCoords.x - inBaryCoords.y, inBaryCoords.x, inBaryCoords.y);

#if defined(HITINFO_INL_PRIM) && defined(HITINFO_PRIM_SIMPLE)
    float2 texCoords[1] =
    {
        getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoords))
    };
#else
    float2 texCoords[3] =
    {
        getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoords)),
        mul(tr.layerTexCoord[1], baryCoords),
        mul(tr.layerTexCoord[2], baryCoords)
    };
#endif

    h.hitPosition = mul(tr.positions, baryCoords);
#if !(defined(HITINFO_INL_PRIM) && defined(HITINFO_PRIM_SIMPLE))
    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0)
    {
        h.glassParams = tr.materialColors[2].xy;
        /* The pane's tint rides the second layer's colour words, which a glass
           surface's unused second texture layer leaves free. */
        h.glassColor = tr.materialColors[1].xyz;
    }
#endif

    if( ( tr.geometryInstanceFlags & GEOM_INST_FLAG_EXACT_NORMALS ) == 0 )
    {
        h.normalGeom = safeNormalize( mul(tr.normals, baryCoords) );
    #if defined(HITINFO_INL_INDIR)
        if( dot( h.normalGeom, h.hitPosition - rayOrigin ) > 0 )
        {
            h.normalGeom *= -1;
        }
    #endif
    }
    else
    {
        h.normalGeom = safeNormalize(
            cross( getColumn(tr.positions, 1) - getColumn(tr.positions, 0),
                   getColumn(tr.positions, 2) - getColumn(tr.positions, 0) ) );

        if( dot( h.normalGeom, h.hitPosition - rayOrigin ) > 0 )
        {
            h.normalGeom *= -1;
        }
    }


#if defined(HITINFO_INL_PRIM)
    const float3 baryCoordsAX = intersectRayTriangle(tr.positions, rayOrigin, rayDirAX);
    const float3 baryCoordsAY = intersectRayTriangle(tr.positions, rayOrigin, rayDirAY);

#if defined(HITINFO_PRIM_SIMPLE)
    const float2 dTdx[1] =
    {
        (getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoordsAX)) - texCoords[0])
    };
    const float2 dTdy[1] =
    {
        (getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoordsAY)) - texCoords[0])
    };
    const float3 pomDepthShift = (float3)0.0;
    outPomRayDist = 0.0;
#else
    const float2 dTdx[3] =
    {
        (getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoordsAX)) - texCoords[0]),
        (mul(tr.layerTexCoord[1], baryCoordsAX) - texCoords[1]),
        (mul(tr.layerTexCoord[2], baryCoordsAX) - texCoords[2])
    };

    const float2 dTdy[3] =
    {
        (getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoordsAY)) - texCoords[0]),
        (mul(tr.layerTexCoord[1], baryCoordsAY) - texCoords[1]),
        (mul(tr.layerTexCoord[2], baryCoordsAY) - texCoords[2])
    };

    float3 pomToCam = (float3)0.0;
    float pomRayDist = 0.0;
    float pomEffScale = 0.0;
    float pomHitHeight = 1.0;
    computeParallaxOcclusionPrimary(
        tr, h.hitPosition, h.normalGeom, rayOrigin,
        dTdx[0], dTdy[0], texCoords[0],
        pomToCam, pomRayDist, pomEffScale, pomHitHeight);

    const float3 pomDepthShift = pomToCam * pomRayDist;
    outPomRayDist = pomRayDist;
#endif
    const float3 pomPosCur = h.hitPosition - pomDepthShift;
    const float3 pomPosPrev = mul(tr.prevPositions, baryCoords) - pomDepthShift;

    const float4 viewSpacePosCur   = mul(globalUniform.view, float4(pomPosCur, 1.0));
    const float4 viewSpacePosPrev  = mul(globalUniform.viewPrev, float4(pomPosPrev, 1.0));
    const float4 viewSpacePosAX    = mul(globalUniform.view, float4(mul(tr.positions, baryCoordsAX) - pomDepthShift, 1.0));
    const float4 viewSpacePosAY    = mul(globalUniform.view, float4(mul(tr.positions, baryCoordsAY) - pomDepthShift, 1.0));

    const float4 clipSpacePosCur   = mul(globalUniform.projection, viewSpacePosCur);
    const float4 clipSpacePosPrev  = mul(globalUniform.projectionPrev, viewSpacePosPrev);

    const float clipSpaceDepth   = clipSpacePosCur[2];
    const float clipSpaceDepthAX = dot(getColumn(globalUniform.projection, 2), viewSpacePosAX);
    const float clipSpaceDepthAY = dot(getColumn(globalUniform.projection, 2), viewSpacePosAY);

    const float3 ndcCur            = clipSpacePosCur.xyz  / clipSpacePosCur.w;
    const float3 ndcPrev           = clipSpacePosPrev.xyz / clipSpacePosPrev.w;

    const float2 screenSpaceCur    = ndcCur.xy  * 0.5 + 0.5;
    const float2 screenSpacePrev   = ndcPrev.xy * 0.5 + 0.5;
#endif


#if defined(HITINFO_INL_RFL)
    rayLen = length(h.hitPosition - rayOrigin);
    outHitDeltaCurToPrev = mul(tr.prevPositions, baryCoords) - h.hitPosition;
#endif


#if defined(HITINFO_INL_RFL)
    virtualPosForMotion += viewDir * rayLen;
    const float3 virtualPosPrev = virtualPosForMotion + virtualPosOffsetCurToPrev + mul(virtualMotionBasis, outHitDeltaCurToPrev);

    const float4 viewSpacePosCur   = mul(globalUniform.view, float4(virtualPosForMotion, 1.0));
    const float4 viewSpacePosPrev  = mul(globalUniform.viewPrev, float4(virtualPosPrev, 1.0));
    const float4 clipSpacePosCur   = mul(globalUniform.projection, viewSpacePosCur);
    const float4 clipSpacePosPrev  = mul(globalUniform.projectionPrev, viewSpacePosPrev);
    const float3 ndcCur            = clipSpacePosCur.xyz  / clipSpacePosCur.w;
    const float3 ndcPrev           = (clipSpacePosPrev.w > 1e-4)
        ? (clipSpacePosPrev.xyz / clipSpacePosPrev.w)
        : float3(-10.0, -10.0, 0.0);
    const float2 screenSpaceCur    = ndcCur.xy  * 0.5 + 0.5;
    const float2 screenSpacePrev   = ndcPrev.xy * 0.5 + 0.5;

    const float clipSpaceDepth   = clipSpacePosCur[2];
#endif


#if defined(HITINFO_INL_PRIM)
    depthNDC = ndcCur.z;
    depthLinear = length(viewSpacePosCur.xyz);
#endif


#if defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL)
    motion = (screenSpacePrev - screenSpaceCur);
#endif


#if defined(HITINFO_INL_PRIM)
    motionDepthLinear = length(viewSpacePosPrev.xyz) - depthLinear;
#elif defined(HITINFO_INL_RFL)
    motionDepthLinear = length(viewSpacePosPrev.xyz) - length(viewSpacePosCur.xyz);
#endif


#if defined(HITINFO_INL_PRIM)
    gradDepth = float3(
        clipSpaceDepthAX - clipSpaceDepth,
        clipSpaceDepthAY - clipSpaceDepth,
        abs(length(viewSpacePosAX.xyz) - depthLinear) + abs(length(viewSpacePosAY.xyz) - depthLinear));
#elif defined(HITINFO_INL_RFL)
#endif


#if defined(HITINFO_INL_PRIM)
#if defined(HITINFO_PRIM_SIMPLE)
    h.albedo = processAlbedoGradSingle(
        tr.geometryInstanceFlags, texCoords[0],
        tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], tr.materialColors[0],
        dTdx[0], dTdy[0]);
#else
    h.albedo = processAlbedoGrad(
        tr.geometryInstanceFlags, texCoords,
            tr.materials, tr.materialColors,
            dTdx, dTdy);
    if (pomEffScale > 1e-4)
    {
        const float cavityAo = computeParallaxCavityAO(
            tr.materials[0][MATERIAL_NORMAL_INDEX],
            texCoords[0],
            dTdx[0],
            dTdy[0],
            pomEffScale,
            pomHitHeight);
        h.cavityOcclusion = saturate(1.0 - cavityAo);
        const float ssdoCavityAtten = (globalUniform.ssdoParams.x > 0.05)
            ? min(saturate(globalUniform.ssdoParams.x) * 0.40, 0.45)
            : 0.0;
        h.albedo *= lerp(cavityAo, 1.0, ssdoCavityAtten);
    }
#endif
#endif


#if defined(HITINFO_INL_RFL)
    /* The roughness of the surface the ray left widens the cone over the
       segment: the hit is sampled at the mip a frosted pane would blur it to. */
    RayCone blurredCone = rayCone;
    blurredCone.width += roughnessBlur * rayLen;

    DerivativeSet derivSet = getTriangleUVDerivativesFromRayCone(tr, h.normalGeom, blurredCone, rayDir);

#if !defined(HITINFO_REFL_WATER_FAST)
    if (enablePom)
    {
        computeParallaxOcclusionRefl(
            tr, h.hitPosition, h.normalGeom, rayOrigin,
            derivSet, texCoords[0]);
    }
#endif

    h.albedo = processAlbedoRayConeDeriv(
        tr.geometryInstanceFlags, texCoords,
        tr.materials, tr.materialColors,
        derivSet);
#endif


#if defined(HITINFO_INL_INDIR)
    const float viewDist = length(h.hitPosition - globalUniform.cameraPosition.xyz);
    const float hitDistance = length(h.hitPosition - rayOrigin);

    const float lod = getBounceLOD(originRoughness, viewDist, hitDistance, globalUniform.renderWidth, bounceMipBias);

    h.albedo = processAlbedo(tr.geometryInstanceFlags, texCoords, tr.materials, tr.materialColors, lod);
#endif


    float screenEmissionScale = 1.0;
    if (tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX] != MATERIAL_NO_TEXTURE)
    {
        float4 rme =
    #if defined(HITINFO_INL_PRIM)
            getTextureSampleGrad(tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX], texCoords[0], dTdx[0], dTdy[0]);
    #elif defined(HITINFO_INL_RFL)
            getTextureSampleDerivSet(tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX], texCoords[0], derivSet, 0);
    #elif defined(HITINFO_INL_INDIR)
            getTextureSampleLod(tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX], texCoords[0], lod);
    #endif

    #if defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL)
        if( globalUniform.emissionSharpMask != 0.0 )
        {
            const uint  rmeTexture = tr.materials[ 0 ][ MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX ];
        #if defined(HITINFO_INL_PRIM)
            const float2 rmeFootX  = dTdx[ 0 ];
            const float2 rmeFootY  = dTdy[ 0 ];
        #else
            const float2 rmeFootX  = float2( derivSet.u[ 0 ], 0.0 );
            const float2 rmeFootY  = float2( 0.0, derivSet.u[ 0 ] );
        #endif
            const int2   rmeTexSize = getTextureSize( rmeTexture, 0 );
            const float2 rmeFpx     = rmeFootX * (float2)rmeTexSize;
            const float2 rmeFpy     = rmeFootY * (float2)rmeTexSize;
            if( max( dot( rmeFpx, rmeFpx ), dot( rmeFpy, rmeFpy ) ) < 1.0 )
            {
                const float2 snappedUv = ( floor( texCoords[ 0 ] * (float2)rmeTexSize ) + (float2)0.5 ) / (float2)rmeTexSize;
                rme.b = getTextureSampleLod( rmeTexture, snappedUv, 0.0 ).b;
            }
        }
    #endif

        h.roughness = rme[ 0 ];
        h.metallic  = rme[ 1 ];
        h.emission  = rme[ 2 ];
        screenEmissionScale = ( tr.geomEmission > 0.0 ) ? tr.geomEmission : 1.0;

    #if defined(HITINFO_INL_PRIM)
        const bool skipRoughReg =
            (tr.geometryInstanceFlags & (GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_REFRACT |
                                         GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u
            || h.roughness < globalUniform.minRoughness;
        if (!skipRoughReg && (any(dTdx[0] != 0.0) || any(dTdy[0] != 0.0)))
        {
            const uint rmeTex = tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX];
            const int2 rmeSize = getTextureSize(rmeTex, 0);
            const float2 rmePxX = dTdx[0] * (float2)rmeSize;
            const float2 rmePxY = dTdy[0] * (float2)rmeSize;
            const float rmeFootprint = sqrt(max(dot(rmePxX, rmePxX), dot(rmePxY, rmePxY)));
            const float rmeSubpixel = saturate((rmeFootprint - 1.0) * 0.5);
            if (rmeSubpixel > 0.0)
            {
                const float r_dx = getTextureSampleGrad(rmeTex, texCoords[0] + dTdx[0], dTdx[0], dTdy[0]).r;
                const float r_dy = getTextureSampleGrad(rmeTex, texCoords[0] + dTdy[0], dTdx[0], dTdy[0]).r;
                const float alpha0 = square(max(h.roughness, MIN_GGX_ROUGHNESS));
                const float alphaDx = square(max(r_dx, MIN_GGX_ROUGHNESS));
                const float alphaDy = square(max(r_dy, MIN_GGX_ROUGHNESS));
                const float varAlpha = 0.25 * (square(alphaDx - alpha0) + square(alphaDy - alpha0));
                const float alphaReg = sqrt(clamp(square(alpha0) + 0.15 * rmeSubpixel * varAlpha, 0.0, 1.0));
                h.roughness = clamp(max(h.roughness, sqrt(alphaReg)), MIN_GGX_ROUGHNESS, 1.0);
            }
        }
    #endif

    #if defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL)
        emissionBlendCode = uint( rme.a * 255.0 + 0.5 );
    #endif

    }
    else
    {
        h.roughness = tr.geomRoughness;
        h.metallic  = tr.geomMetallicity;
        h.emission  = tr.geomEmission;

    #if defined(HITINFO_INL_PRIM) || defined(HITINFO_INL_RFL)
        emissionBlendCode = 0u;
    #endif
    }

    // Keep G-buffer roughness in perceptual space for Q2RTX ASVGF and light-sampling
    // passes; GGX BRDF entry points convert perceptual roughness to alpha = r^2 internally.
    h.roughness = max( h.roughness, MIN_GGX_ROUGHNESS );

    float lightStyleEmissionScale = 1.0;
    for( int i = 0; i < 4; i++ )
    {
        const uint styleByte = ( tr.lightStyleIndices >> ( i * 8 ) ) & 0xFFu;
        if( styleByte == 0u )
            break;
        const uint  style      = styleByte - 1u;
        const float styleValue = globalUniform.lightStyleScales[ style / 4u ][ style % 4u ];
        if( styleValue < ( 255.5 / 256.0 ) )
            lightStyleEmissionScale = min( lightStyleEmissionScale, styleValue );
    }
    h.emission *= lightStyleEmissionScale;

#if defined( HITINFO_INL_PRIM ) || defined( HITINFO_INL_RFL )
    screenEmission = rmeEmissionToScreenEmission( h.emission * screenEmissionScale );
#endif
    if ( ( tr.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY ) != 0u )
    {
        h.emission *= screenEmissionScale;
    }
    h.emission *= globalUniform.emissionMapBoost;

    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_VERTEX_EMISSION) != 0u)
    {
        const float4 vc0 = unpackLittleEndianUintColor(tr.vertexColors[0]);
        const float4 vc1 = unpackLittleEndianUintColor(tr.vertexColors[1]);
        const float4 vc2 = unpackLittleEndianUintColor(tr.vertexColors[2]);
        const float4 vc  = vc0 * baryCoords.x + vc1 * baryCoords.y + vc2 * baryCoords.z;
        const float  w   = smoothstep(0.48f, 1.0f, vc.a);
        const float  w2  = w * w;
        const float3 coolTint = float3(1.0f, w2, w2 * w);
        h.vertexEmission = (vc.rgb * vc.rgb) * (w2 * coolTint);
    }


#if !defined(HITINFO_INL_INDIR)
    float sssMaskAlpha = 1.0f;
    if (tr.materials[0][MATERIAL_NORMAL_INDEX] != MATERIAL_NO_TEXTURE)
    {
        const bool isGlassNormal = (tr.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const float suppressDetails = 1.0;

        const float4 nrmSample =
    #if defined(HITINFO_INL_PRIM)
            getTextureSampleGrad(tr.materials[0][MATERIAL_NORMAL_INDEX], texCoords[0], dTdx[0] * suppressDetails, dTdy[0] * suppressDetails)
    #elif defined(HITINFO_INL_RFL)
            getTextureSampleDerivSet(tr.materials[0][MATERIAL_NORMAL_INDEX], texCoords[0], derivSet, 0)
    #endif
            ;

        float2 nrm = nrmSample.xy;
        // the normal map's alpha carries the material's glass transparency (or POM height on opaque surfaces)
        if (isGlassNormal)
        {
            h.transparency = nrmSample.a;
        }
    #if defined(HITINFO_INL_PRIM)
        if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_SUBSURFACE) != 0u)
        {
            sssMaskAlpha = getTextureSampleGrad(tr.materials[0][MATERIAL_NORMAL_INDEX], texCoords[0], dTdx[0], dTdy[0]).a;
        }
        else
        {
            sssMaskAlpha = nrmSample.a;
        }
    #else
        sssMaskAlpha = nrmSample.a;
    #endif
        nrm.xy = (nrmSample.xy * 255.0 - 128.0) / 127.0;

        float3 nBasis = h.normalGeom;
        float3 tBasis = tr.tangent.xyz;
        if ((tr.portalIndex & PORTAL_FLAG_SUBD_BAKED_NORMALS) != 0u)
        {
            nBasis = getSubdBakedNormalBasis(
                instanceId, instCustomIndex, geomIndex, primIndex, baryCoords, h.normalGeom);
            tBasis = safeNormalize(tBasis - nBasis * dot(tBasis, nBasis));
        }
        const float3 bitangent = cross(nBasis, tBasis) * tr.tangent.w;
        if (isGlassNormal)
        {
            float3 mappedNormal = (nrmSample.xyz * 255.0 - 128.0) / 127.0;
            mappedNormal.z = max(mappedNormal.z, 0.01);
            h.normal = safeNormalize(tBasis * mappedNormal.x + bitangent * mappedNormal.y + nBasis * mappedNormal.z);
            h.normal = safeNormalize(lerp(nBasis, h.normal, globalUniform.normalMapStrength));
        }
        else
        {
            const float nrmLenSq = dot(nrm.xy, nrm.xy);
            const float nrmZ = sqrt(max(0.02, 1.0 - min(nrmLenSq, 0.98)));
            float2 scaledSlope = (nrm.xy / nrmZ) * globalUniform.normalMapStrength;
            const float slopeLen = length(scaledSlope);
            if (slopeLen > 3.5)
            {
                scaledSlope *= (3.5 / slopeLen);
            }
            h.normal = safeNormalize(tBasis * scaledSlope.x + bitangent * scaledSlope.y + nBasis);
            const float3 toCam = safeNormalize(rayOrigin - h.hitPosition);
            const float geomNdotV = dot(h.normalGeom, toCam);
            const float shadeNdotV = dot(h.normal, toCam);
            if (geomNdotV > 0.05 && shadeNdotV < 0.05)
            {
                const float t = saturate((0.05 - shadeNdotV) / max(geomNdotV - shadeNdotV, 1e-4));
                h.normal = safeNormalize(lerp(h.normal, h.normalGeom, t));
            }
        }

    #if defined(HITINFO_INL_PRIM)
        const bool skipNormalRoughReg =
            (tr.geometryInstanceFlags & (GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_REFRACT |
                                         GEOM_INST_FLAG_MEDIA_TYPE_GLASS | GEOM_INST_FLAG_MEDIA_TYPE_WATER)) != 0u
            || h.roughness < globalUniform.minRoughness;
        if (!skipNormalRoughReg && globalUniform.normalMapStrength > 0.0 && (any(dTdx[0] != 0.0) || any(dTdy[0] != 0.0)))
        {
            // Toksvig/LEADR bump-to-roughness regularization: also cover nrmFootprint <= 1.0
            // (above close-up magnification) where normal variance is non-zero so sub-pixel edges
            // stay alias-free while smooth close-up normals keep crisp gloss.
            const uint nrmTex = tr.materials[0][MATERIAL_NORMAL_INDEX];
            const int2 nrmSize = getTextureSize(nrmTex, 0);
            const float2 nrmPxX = dTdx[0] * (float2)nrmSize;
            const float2 nrmPxY = dTdy[0] * (float2)nrmSize;
            const float nrmFootprint = sqrt(max(dot(nrmPxX, nrmPxX), dot(nrmPxY, nrmPxY)));
            const float nrmSubpixel = saturate((nrmFootprint - 1.0) * 0.5);
            const float regGain = 0.025 * smoothstep(0.25, 1.0, nrmFootprint) + 0.08 * nrmSubpixel;
            if (regGain > 0.0)
            {
                const float2 nrmFine0 = nrm.xy;
                const float2 nrmFineDx = (getTextureSampleGrad(nrmTex, texCoords[0] + dTdx[0], dTdx[0], dTdy[0]).xy * 255.0 - 128.0) / 127.0;
                const float2 nrmFineDy = (getTextureSampleGrad(nrmTex, texCoords[0] + dTdy[0], dTdx[0], dTdy[0]).xy * 255.0 - 128.0) / 127.0;
                const float2 diffDx = nrmFineDx - nrmFine0;
                const float2 diffDy = nrmFineDy - nrmFine0;
                const float toksvigStrength = min(globalUniform.normalMapStrength, 1.5);
                const float slopeVar = square(toksvigStrength) *
                                       0.25 * (dot(diffDx, diffDx) + dot(diffDy, diffDy));
                if (slopeVar > 0.0)
                {
                    const float alpha0 = square(h.roughness);
                    const float alphaReg = sqrt(clamp(square(alpha0) + regGain * slopeVar, 0.0, 1.0));
                    h.roughness = clamp(max(h.roughness, sqrt(alphaReg)), MIN_GGX_ROUGHNESS, 1.0);
                }
            }
        }
    #endif
    }
    else
#endif
    {
        h.normal = h.normalGeom;
    }

    const uint decalCustomFlag =
        ((tr.portalIndex & uint(PORTAL_FLAG_RECEIVE_DECALS)) != 0u) ? uint(INSTANCE_CUSTOM_INDEX_FLAG_DECALS) : 0u;
    const uint directDynamicFlag =
        ((uint(instCustomIndex) & uint(INSTANCE_CUSTOM_INDEX_FLAG_DIRECT_GEOM)) != 0u) ? uint(INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) : 0u;
    const uint movableCustomFlag =
        ((tr.geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE) != 0u) ? SURFACE_FLAG_MOVABLE : 0u;
    h.instCustomIndex = (uint(instCustomIndex) & uint(INSTANCE_CUSTOM_INDEX_FLAGS_MASK)) | directDynamicFlag | decalCustomFlag | movableCustomFlag;
    h.geometryInstanceFlags = tr.geometryInstanceFlags;
    h.portalIndex = tr.portalIndex & uint(PORTAL_INDEX_MASK);

    h.cluster = tr.cluster;

#if !defined(HITINFO_INL_INDIR) && !(defined(HITINFO_INL_PRIM) && defined(HITINFO_PRIM_SIMPLE))
    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_SUBSURFACE) != 0u)
    {
        h.subsurface = buildSubsurfaceGBuffer(tr.subsurfacePacked, sssMaskAlpha);
    }
#endif

    return h;
}

#if defined(HITINFO_INL_INDIR)
void getPayloadWorldPosAndNormalWithFacingCluster(
    const ShPayload pl, const float3 rayOrigin,
    out float3 outPos, out float3 outNormalGeom, out bool outIsBackface, out uint outCluster)
{
    int instanceId, instCustomIndex;
    int geomIndex, primIndex;

    unpackInstanceIdAndCustomIndex(pl.instIdAndIndex, instanceId, instCustomIndex);
    unpackGeometryAndPrimitiveIndex(pl.geomAndPrimIndex, geomIndex, primIndex);

    const int globalGeometryIndex = getGeometryIndex(instanceId, instCustomIndex, geomIndex);
    const ShGeometryInstance inst = geometryInstances[globalGeometryIndex];
    const float3x3 positions = getOnlyCurPositions(globalGeometryIndex, instCustomIndex, primIndex);

    const float2 inBaryCoords = pl.baryCoords;
    const float3 baryCoords = float3(1.0f - inBaryCoords.x - inBaryCoords.y, inBaryCoords.x, inBaryCoords.y);
    outPos = mul(positions, baryCoords);

    const bool isDynamic = (instCustomIndex & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) == INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC;
    const uint3 vertIndices = isDynamic
        ? getVertIndicesDynamic(inst.baseVertexIndex, inst.baseIndexIndex, primIndex)
        : getVertIndicesStatic(inst.baseVertexIndex, inst.baseIndexIndex, primIndex);

    const uint clusterOverride = inst.clusterOverride & 0xFFFFu;
    outCluster = clusterOverride != 0u
        ? clusterOverride
        : ((isDynamic ? g_dynamicVertices[vertIndices[0]].cluster : g_staticVertices[vertIndices[0]].cluster) & 0xFFFFu);

    float3 faceNormal = safeNormalize(
        cross(getColumn(positions, 1) - getColumn(positions, 0),
              getColumn(positions, 2) - getColumn(positions, 0)));
    if ((inst.flags & GEOM_INST_FLAG_INVERTED_NORMALS) != 0u)
    {
        faceNormal *= -1.0;
    }

    const bool isDoubleSidedCutout =
        (inst.flags & (GEOM_INST_FLAG_ALPHA_TRANSMISSION | GEOM_INST_FLAG_GLASS_CUTOUT)) != 0u;
    const bool faceAwayFromRay = dot(faceNormal, outPos - rayOrigin) > 0.0;
    outIsBackface = !isDoubleSidedCutout && faceAwayFromRay;

    if ((inst.flags & GEOM_INST_FLAG_EXACT_NORMALS) == 0u)
    {
        const float3x3 model3 = (float3x3)inst.model;
        float3 n0 = safeNormalize(transformNormalInverseTranspose(model3,
            isDynamic ? getDynamicVerticesNormals(vertIndices[0]) : getStaticVerticesNormals(vertIndices[0])));
        float3 n1 = safeNormalize(transformNormalInverseTranspose(model3,
            isDynamic ? getDynamicVerticesNormals(vertIndices[1]) : getStaticVerticesNormals(vertIndices[1])));
        float3 n2 = safeNormalize(transformNormalInverseTranspose(model3,
            isDynamic ? getDynamicVerticesNormals(vertIndices[2]) : getStaticVerticesNormals(vertIndices[2])));
        if ((inst.flags & GEOM_INST_FLAG_GENERATE_NORMALS) != 0u)
        {
            n0 = clampGeneratedVertexNormalToFace(n0, faceNormal);
            n1 = clampGeneratedVertexNormalToFace(n1, faceNormal);
            n2 = clampGeneratedVertexNormalToFace(n2, faceNormal);
        }
        const float3 unflippedN = safeNormalize(mul(transpose(float3x3(n0, n1, n2)), baryCoords));
        outNormalGeom = (dot(unflippedN, outPos - rayOrigin) > 0.0) ? -unflippedN : unflippedN;
    }
    else
    {
        outNormalGeom = faceAwayFromRay ? -faceNormal : faceNormal;
    }
}

void getPayloadWorldPosAndNormalWithFacing(
    const ShPayload pl, const float3 rayOrigin,
    out float3 outPos, out float3 outNormalGeom, out bool outIsBackface)
{
    uint unusedCluster = 0u;
    getPayloadWorldPosAndNormalWithFacingCluster(
        pl, rayOrigin, outPos, outNormalGeom, outIsBackface, unusedCluster);
}

void getPayloadWorldPosAndNormal(const ShPayload pl, const float3 rayOrigin, out float3 outPos, out float3 outNormalGeom)
{
    bool isBackface = false;
    getPayloadWorldPosAndNormalWithFacing(pl, rayOrigin, outPos, outNormalGeom, isBackface);
}
#endif

#endif
#endif
#endif
