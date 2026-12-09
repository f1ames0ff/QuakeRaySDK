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

#define DESC_SET_GLOBAL_UNIFORM 1
#define DESC_SET_LIGHT_SOURCES  2
#define DESC_SET_TLAS           3
#define DESC_SET_VERTEX_DATA    4
#define DESC_SET_TEXTURES       5

[[vk::binding(0, DESC_SET_TLAS)]] RaytracingAccelerationStructure topLevelAS;

#include "ShaderCommonHLSLFunc.hlsli"
#include "TurbWarp.hlsli"
#include "VertexData.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightGrid.hlsli"
#include "LightVolumeGpu.hlsli"
#include "TransparencyFroxels.hlsli"
#include "LiquidOptics.hlsli"

[[vk::binding(0, 0)]]  Texture2D<float4>   fluidFieldTex;
[[vk::binding(1, 0)]]  Texture2D<float4>   fluidGeomTex;
[[vk::binding(2, 0)]]  Texture2D<float4>   pingLfShTex;
[[vk::binding(3, 0)]]  Texture2D<float4>   pingLfCocgTex;
[[vk::binding(4, 0)]]  Texture2D<uint>     pongHfTex;
[[vk::binding(5, 0)]]  Texture2D<float4>   depthWorldTex;
[[vk::binding(6, 0)]]  Texture2D<float4>   preFinalTex;
[[vk::binding(7, 0)]]  Texture2D<float4>   fluidOpticsTex;
[[vk::binding(8, 0)]]  Texture2D<float4>   fluidLightTex;
[[vk::binding(9, 0)]]  Texture2D<uint4>    giDiffuseTex;
[[vk::binding(10, 0)]] Texture2D<float4>   ssdoTex;
[[vk::binding(11, 0)]] TextureCube<float4> skyCubemapTex;
[[vk::binding(12, 0)]] SamplerState        skyCubemapSampler;

static const float kFluidThreshold = 0.26;
static const float kFluidEdgeSoft  = 0.08;

struct RsGpuFluidResolveOutput
{
    [[vk::location(0)]] float4 outColor          : SV_Target0;
    [[vk::location(1)]] float4 outScreenEmission : SV_Target1;
};

float evalLiquidHeight(float density)
{
    return smoothstep(0.0, 1.0, saturate((density - (kFluidThreshold - kFluidEdgeSoft)) / 0.42));
}

float sampleNeighborHeight(int2 pix, int2 maxPix, float refDepth)
{
    const int2 clampedPix = clamp(pix, (int2)0, maxPix);
    const float d = fluidFieldTex.Load(int3(clampedPix, 0)).w;
    if (d <= 1e-4)
    {
        return 0.0;
    }
    const float gDepth = fluidGeomTex.Load(int3(clampedPix, 0)).w / d;
    if (abs(gDepth - refDepth) > max(0.18, refDepth * 0.10))
    {
        return 0.0;
    }
    return evalLiquidHeight(d);
}

float evalWetGgx(float3 N, float3 V, float3 L, float roughness, float lightAngRadius)
{
    const float NdotL = saturate(dot(N, L));
    const float NdotV = max(dot(N, V), 1e-3);
    if (NdotL <= 1e-4)
    {
        return 0.0;
    }

    const float3 H = safeNormalize(V + L);
    const float NdotH = saturate(dot(N, H));
    const float3 NxH = cross(N, H);
    const float sin2H = dot(NxH, NxH);
    const float effRough = clamp(roughness + max(lightAngRadius, 0.0), 0.0025, 0.016);
    const float a = effRough * effRough;
    const float a2 = a * a;

    const float denom = max(NdotH * NdotH * a2 + sin2H, 1e-12);
    const float ndfSqrt = a / denom;
    const float ndf = (ndfSqrt * ndfSqrt) * (1.0 / M_PI);

    const float k = (effRough + 1.0) * (effRough + 1.0) * 0.125;
    const float gV = NdotV / (NdotV * (1.0 - k) + k);
    const float gL = NdotL / (NdotL * (1.0 - k) + k);

    const float brdf = (ndf * gV * gL) / max(4.0 * NdotV * NdotL, 1e-3);
    return min(brdf * NdotL, 450.0);
}

bool projectWorldToScreen(float3 worldPos, int2 renderMax, out float2 outUv, out int2 outPix)
{
    const float4 clipPos = mul(globalUniform.projection, mul(globalUniform.view, float4(worldPos, 1.0)));
    if (clipPos.w <= 1e-4)
    {
        outUv = (float2)0.0;
        outPix = (int2)0;
        return false;
    }

    outUv = (clipPos.xy / clipPos.w) * 0.5 + 0.5;
    if (any(outUv < 0.0) || any(outUv >= 1.0))
    {
        outPix = (int2)0;
        return false;
    }

    outPix = clamp(int2(outUv * float2(globalUniform.renderWidth, globalUniform.renderHeight)), (int2)0, renderMax);
    return true;
}

float3 fluidLightCenter(const ShLightEncoded e, out float outRadius)
{
    outRadius = 0.025;
    if (e.lightType == LIGHT_TYPE_SPHERE || e.lightType == LIGHT_TYPE_SPOT)
    {
        outRadius = max(abs(e.data_0.w), 0.025);
        return e.data_0.xyz;
    }
    if (e.lightType == LIGHT_TYPE_TRIANGLE)
    {
        const float3 center = (e.data_0.xyz + e.data_1.xyz + e.data_2.xyz) / 3.0;
        outRadius = max(max(length(e.data_0.xyz - center), length(e.data_1.xyz - center)),
                        max(length(e.data_2.xyz - center), 0.025));
        return center;
    }
    if (e.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        const int numVerts = clamp(int(e.data_2.w), 0, 8);
        float2 uvs[8];
        uvs[0] = e.data_3.xy; uvs[1] = e.data_3.zw;
        uvs[2] = e.data_4.xy; uvs[3] = e.data_4.zw;
        uvs[4] = e.data_5.xy; uvs[5] = e.data_5.zw;
        uvs[6] = e.data_6.xy; uvs[7] = e.data_6.zw;
        float2 uvCenter = (float2)0.0;
        for (int i = 0; i < numVerts; i++)
        {
            uvCenter += uvs[i];
        }
        uvCenter /= max(float(numVerts), 1.0);
        outRadius = max(0.025, 0.5 * (length(e.data_0.xyz) + length(e.data_1.xyz)));
        return e.data_2.xyz + e.data_0.xyz * uvCenter.x + e.data_1.xyz * uvCenter.y;
    }
    if (e.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        outRadius = max(e.data_1.w, 0.025);
        return e.data_2.xyz;
    }
    return e.data_0.xyz;
}

void findTop2GridLights(const float3 worldPos, const float3 N,
                        out bool outHas1, out float3 outDir1, out float3 outColor1, out float outAng1,
                        out bool outHas2, out float3 outDir2, out float3 outColor2, out float outAng2)
{
    outHas1 = false;
    outDir1 = float3(0.0, 0.0, 1.0);
    outColor1 = (float3)0.0;
    outAng1 = 0.0;

    outHas2 = false;
    outDir2 = float3(0.0, 0.0, 1.0);
    outColor2 = (float3)0.0;
    outAng2 = 0.0;

    float score1 = 0.0;
    float score2 = 0.0;

    const int gridCell = q2GetLightGridCell(worldPos);
    const uint gridCount = q2GetLightGridCount(gridCell);
    if (gridCount == 0u)
    {
        return;
    }

    const uint count = min(gridCount, 16u);
    for (uint i = 0u; i < count; i++)
    {
        const uint li = q2GetLightGridLight(gridCell, i);
        if (li == uint(LIGHT_INDEX_NONE) ||
            li < uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) ||
            li >= uint(LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET) + globalUniform.lightCount)
        {
            continue;
        }

        const ShLightEncoded e = lightSources[li];
        if (e.lightType == LIGHT_TYPE_DIRECTIONAL || e.lightType == LIGHT_TYPE_NONE)
        {
            continue;
        }

        float r;
        const float3 center = fluidLightCenter(e, r);
        const float3 diff = center - worldPos;
        const float dist2 = dot(diff, diff);
        const float lum = dot(max(e.color, (float3)0.0), float3(0.2126, 0.7152, 0.0722));
        const float score = lum * (r * r) / (dist2 + r * r + 0.01);
        if (dist2 <= 1e-8)
        {
            continue;
        }

        const float3 dir = diff * rsqrt(dist2);
        const float angRadius = clamp(r / max(8.0 * sqrt(dist2), 0.25), 0.001, 0.009);
        const float nDotL = saturate(dot(N, dir)) * 0.8 + 0.2;
        const float3 col = max(e.color, (float3)0.0) * (r * r / (dist2 + r * r + 0.04)) * nDotL;

        if (score > score1)
        {
            score2 = score1;
            outHas2 = outHas1;
            outDir2 = outDir1;
            outColor2 = outColor1;
            outAng2 = outAng1;

            score1 = score;
            outHas1 = true;
            outDir1 = dir;
            outColor1 = col;
            outAng1 = angRadius;
        }
        else if (score > score2)
        {
            score2 = score;
            outHas2 = true;
            outDir2 = dir;
            outColor2 = col;
            outAng2 = angRadius;
        }
    }
}

float3 evalGridDirectDiffuse(const float3 worldPos, const float3 N)
{
    bool h1, h2;
    float3 d1, c1, d2, c2;
    float a1, a2;
    findTop2GridLights(worldPos, N, h1, d1, c1, a1, h2, d2, c2, a2);
    float3 sum = (float3)0.0;
    if (h1)
    {
        sum += c1;
    }
    if (h2)
    {
        sum += c2;
    }
    return sum;
}

float3 evalFluidBaseReflection(const float3 worldPos, const float3 R, const float3 V, const Q2SH lf)
{
    if (globalUniform.finalGatherParams.x != 0u || globalUniform.lightVolumeParams.x > 0.5)
    {
        float3 lvReflIrr = (float3)0.0;
        if (q2SampleLightVolumeOctahedral(worldPos, R, V, lvReflIrr))
        {
            return max(lvReflIrr * (1.0 / M_PI), (float3)0.0) * 0.45;
        }
        float lvSh[4][3];
        if (q2SampleLightVolumeShChebyshev(worldPos, lvSh))
        {
            return max(q2EvalLightVolumeShIrradiance(lvSh, R) * (1.0 / M_PI), (float3)0.0) * 0.45;
        }
        return (float3)0.0;
    }
    return q2SHToIrradiance(lf, R) * 0.14;
}

float3 softClampReflRadiance(const float3 rad, float shoulder)
{
    if (!all(isfinite(rad)))
    {
        return (float3)0.0;
    }
    const float3 pos = max(rad, (float3)0.0);
    const float lum = getLuminance(pos);
    if (lum <= shoulder)
    {
        return pos;
    }
    const float excess = lum - shoulder;
    const float clamped = shoulder + (excess * shoulder) / (excess + shoulder * 2.0);
    return pos * (clamped / max(lum, 1e-6));
}

float3 traceLiquidRtReflection(
    const float3 worldPos, const float3 surfNormal, const float3 R, const float3 V,
    const float3 camPos, const int2 renderMax, const bool hasSceneBuffers,
    const Q2SH lf, const float fallbackReflScale)
{
    RayDesc ray;
    ray.Origin = worldPos + surfNormal * 0.012;
    ray.Direction = R;
    ray.TMin = 0.012;
    ray.TMax = min(globalUniform.rayLength, 64.0);

    const uint cullMask = globalUniform.rayCullMaskWorld | INSTANCE_MASK_REFRACT;
    RayQuery<RAY_FLAG_NONE> query;
    query.TraceRayInline(topLevelAS, 0u, cullMask, ray);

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
        const ShTriangle tr = getTriangle(instId, instCustom, geomIdx, primIdx);

        const bool isGlass = (tr.geometryInstanceFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS) != 0u;
        const bool glassCutout = (tr.geometryInstanceFlags & GEOM_INST_FLAG_GLASS_CUTOUT) != 0u;
        if (isGlass && ((tr.geometryInstanceFlags & GEOM_INST_FLAG_IGNORE_REFRACT_AFTER) != 0u || !glassCutout))
        {
            query.CommitNonOpaqueTriangleHit();
            continue;
        }

        if (tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] == MATERIAL_NO_TEXTURE)
        {
            query.CommitNonOpaqueTriangleHit();
            continue;
        }

        const float2 bary = query.CandidateTriangleBarycentrics();
        const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
        const float2 uv = getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoords));
        const float4 col = getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], uv, 0.0) * tr.materialColors[0];
        if (((col.r + col.g + col.b) / 3.0 * col.a + col.a) >= 0.5)
        {
            query.CommitNonOpaqueTriangleHit();
        }
    }

    if (query.CommittedStatus() != COMMITTED_TRIANGLE_HIT ||
        (query.CommittedInstanceID() & uint(INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u)
    {
        uint skyW = 0u, skyH = 0u;
        skyCubemapTex.GetDimensions(skyW, skyH);
        if (skyW > 1u && skyH > 1u &&
            (globalUniform.skyType == SKY_TYPE_PROCEDURAL || globalUniform.skyType == SKY_TYPE_RASTERIZED_GEOMETRY))
        {
            const float3 skySample = max(skyCubemapTex.SampleLevel(skyCubemapSampler, R, 0.0).rgb, (float3)0.0);
            const float skyScale = (globalUniform.skyType == SKY_TYPE_PROCEDURAL) ? 1.0 : max(globalUniform.skyColorMultiplier, 0.0);
            return softClampReflRadiance(skySample * skyScale, 12.0);
        }
        const float3 baseSky = max(globalUniform.skyColorDefault.xyz * max(globalUniform.skyColorMultiplier, 0.0), (float3)0.0);
        if (dot(baseSky, (float3)1.0) > 1e-4)
        {
            return baseSky;
        }
        return evalFluidBaseReflection(worldPos, R, V, lf) * fallbackReflScale;
    }

    const float hitT = query.CommittedRayT();
    const float3 hitPos = ray.Origin + R * hitT;
    if (hasSceneBuffers)
    {
        float2 hitUv;
        int2 hitPix;
        if (projectWorldToScreen(hitPos, renderMax, hitUv, hitPix))
        {
            const float hitCamDist = length(hitPos - camPos);
            const float sceneDist = abs(depthWorldTex.Load(int3(getCheckerboardPix(hitPix), 0)).r);
            if (abs(hitCamDist - sceneDist) < max(0.20, 0.08 * hitCamDist))
            {
                return softClampReflRadiance(preFinalTex.Load(int3(hitPix, 0)).rgb, 12.0);
            }
        }
    }

    const int instId = (int)query.CommittedInstanceIndex();
    const int instCustom = (int)query.CommittedInstanceID();
    const int geomIdx = (int)query.CommittedGeometryIndex();
    const int primIdx = (int)query.CommittedPrimitiveIndex();
    const float2 bary = query.CommittedTriangleBarycentrics();
    const float3 baryCoords = float3(1.0 - bary.x - bary.y, bary.x, bary.y);
    const ShTriangle tr = getTriangle(instId, instCustom, geomIdx, primIdx);

    float3 hitNormal = safeNormalize(mul(tr.normals, baryCoords));
    if (dot(hitNormal, -R) < 0.0)
    {
        hitNormal = -hitNormal;
    }
    const float2 uv0 = getSurfaceTexCoord(tr.geometryInstanceFlags, mul(tr.layerTexCoord[0], baryCoords));
    const float hitLod = clamp(log2(max(hitT, 0.25) * 0.4), 0.0, 2.0);

    float3 hitAlbedo = tr.materialColors[0].rgb;
    if (tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX] != MATERIAL_NO_TEXTURE)
    {
        hitAlbedo *= getTextureSampleLod(tr.materials[0][MATERIAL_ALBEDO_ALPHA_INDEX], uv0, hitLod).rgb;
    }
    hitAlbedo = clamp(hitAlbedo, (float3)0.0, (float3)1.0);

    float hitEmis = tr.geomEmission;
    if (tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX] != MATERIAL_NO_TEXTURE)
    {
        hitEmis = getTextureSampleLod(tr.materials[0][MATERIAL_ROUGHNESS_METALLIC_EMISSION_INDEX], uv0, hitLod).b;
    }
    hitEmis *= globalUniform.emissionMapBoost;

    float3 vertexEmis = (float3)0.0;
    if ((tr.geometryInstanceFlags & GEOM_INST_FLAG_VERTEX_EMISSION) != 0u)
    {
        const float4 vc0 = unpackLittleEndianUintColor(tr.vertexColors[0]);
        const float4 vc1 = unpackLittleEndianUintColor(tr.vertexColors[1]);
        const float4 vc2 = unpackLittleEndianUintColor(tr.vertexColors[2]);
        const float4 vc = vc0 * baryCoords.x + vc1 * baryCoords.y + vc2 * baryCoords.z;
        const float  w   = smoothstep(0.48f, 1.0f, vc.a);
        const float  w2  = w * w;
        const float3 coolTint = float3(1.0f, w2, w2 * w);
        vertexEmis = (vc.rgb * vc.rgb) * (w2 * coolTint);
    }

    float3 hitIrr = (float3)0.0;
    float3 lvIrr = (float3)0.0;
    float lvSh[4][3];
    if (q2SampleLightVolumeOctahedral(hitPos, hitNormal, -R, lvIrr))
    {
        hitIrr = max(lvIrr * (1.0 / M_PI), (float3)0.0);
    }
    else if (q2SampleLightVolumeShChebyshev(hitPos, lvSh))
    {
        hitIrr = max(q2EvalLightVolumeShIrradiance(lvSh, hitNormal) * (1.0 / M_PI), (float3)0.0);
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        hitIrr = q2SHToIrradiance(lf, hitNormal);
    }

    hitIrr += evalGridDirectDiffuse(hitPos, hitNormal) * 0.55;
    const float3 hitRad = hitAlbedo * hitIrr + hitAlbedo * min(hitEmis, 12.0) + vertexEmis;
    return softClampReflRadiance(hitRad, 12.0);
}

RsGpuFluidResolveOutput main(float4 fragCoord : SV_Position)
{
    const int2 pix = int2(fragCoord.xy);
    const float4 field = fluidFieldTex.Load(int3(pix, 0));
    const float D = field.w;
    if (D <= kFluidThreshold - kFluidEdgeSoft)
    {
        discard;
    }

    const float4 geom = fluidGeomTex.Load(int3(pix, 0));
    const float invD = 1.0 / max(D, 1e-4);
    const float3 rawColor = field.rgb * invD;
    const float3 baseN = safeNormalize(geom.xyz * invD);
    const float refDepth = geom.w * invD;

    const int2 renderMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) - 1, (int2)0);
    const float hTL = sampleNeighborHeight(pix + int2(-1, -1), renderMax, refDepth);
    const float hTC = sampleNeighborHeight(pix + int2( 0, -1), renderMax, refDepth);
    const float hTR = sampleNeighborHeight(pix + int2( 1, -1), renderMax, refDepth);
    const float hML = sampleNeighborHeight(pix + int2(-1,  0), renderMax, refDepth);
    const float hMR = sampleNeighborHeight(pix + int2( 1,  0), renderMax, refDepth);
    const float hBL = sampleNeighborHeight(pix + int2(-1,  1), renderMax, refDepth);
    const float hBC = sampleNeighborHeight(pix + int2( 0,  1), renderMax, refDepth);
    const float hBR = sampleNeighborHeight(pix + int2( 1,  1), renderMax, refDepth);

    const float dHx = ((hTR + 2.0 * hMR + hBR) - (hTL + 2.0 * hML + hBL)) * 0.25;
    const float dHy = ((hBL + 2.0 * hBC + hBR) - (hTL + 2.0 * hTC + hTR)) * 0.25;

    const float2 uv = getPixelUVWithJitter(pix);
    const float3 rayCenter   = getRayDir(uv);
    const float3 V           = safeNormalize(-rayCenter);
    const float3 camPos      = globalUniform.cameraPosition.xyz;
    const float3 camForward  = -getColumn(globalUniform.invView, 2).xyz;
    const float3 screenRight = safeNormalize(getRayDirAX(uv) - rayCenter);
    const float3 screenDown  = safeNormalize(getRayDirAY(uv) - rayCenter);

    const float3 tRight   = screenRight - baseN * dot(screenRight, baseN);
    const float3 tDown    = screenDown  - baseN * dot(screenDown,  baseN);
    const float3 dirRight = length(tRight) > 0.05 ? normalize(tRight) : screenRight;
    const float3 dirDown  = length(tDown)  > 0.05 ? normalize(tDown)  : screenDown;

    const int2 cbPix = getCheckerboardPix(pix);
    const int2 lfMax = max(int2(globalUniform.renderWidth, globalUniform.renderHeight) / Q2_GRAD_DWN - 1, (int2)0);
    const int2 lfPix = clamp(cbPix / Q2_GRAD_DWN, (int2)0, lfMax);

    uint dwW = 0u, dwH = 0u;
    depthWorldTex.GetDimensions(dwW, dwH);
    const bool hasSceneBuffers = dwW > 1u && dwH > 1u;

    const float rayT = refDepth / max(dot(rayCenter, camForward), 1e-4);
    const float3 worldPos = camPos + rayCenter * rayT;
    const float sceneDistHere = hasSceneBuffers ? abs(depthWorldTex.Load(int3(cbPix, 0)).r) : rayT;
    const float airborneFactor = hasSceneBuffers ? smoothstep(0.06, 0.24, sceneDistHere - rayT) : 1.0;
    const bool isAirborne = airborneFactor > 0.5;

    const float hCenter = evalLiquidHeight(D);
    const float normalBump = isAirborne ? 0.85 : lerp(0.18, 0.0, smoothstep(0.06, 0.26, hCenter));
    float3 N = safeNormalize(baseN + (-dHx * dirRight - dHy * dirDown) * normalBump);
    N = safeNormalize(N + V * max(0.0, 0.04 - dot(N, V)));

    Q2SH lf = (Q2SH)0;
    if (globalUniform.finalGatherParams.x == 0u)
    {
        lf.shY  = pingLfShTex.Load(int3(lfPix, 0)) / Q2_STORAGE_SCALE_LF;
        lf.CoCg = pingLfCocgTex.Load(int3(lfPix, 0)).xy / Q2_STORAGE_SCALE_LF;
    }

    float lvSh[4][3];
    const bool hasLvSh = (globalUniform.lightVolumeParams.x > 0.5) &&
                         q2SampleLightVolumeShChebyshev(worldPos, lvSh);

    bool hasGrid1 = false, hasGrid2 = false;
    float3 gridDir1 = float3(0.0, 0.0, 1.0), gridCol1 = (float3)0.0;
    float3 gridDir2 = float3(0.0, 0.0, 1.0), gridCol2 = (float3)0.0;
    float gridAng1 = 0.0, gridAng2 = 0.0;
    findTop2GridLights(worldPos, N,
                       hasGrid1, gridDir1, gridCol1, gridAng1,
                       hasGrid2, gridDir2, gridCol2, gridAng2);

    const float3 groundDirect = q2UnpackRGBE(pongHfTex.Load(int3(cbPix, 0)).x) / Q2_STORAGE_SCALE_HF;
    float3 groundIndirect = (float3)0.0;
    uint giW = 0u, giH = 0u;
    giDiffuseTex.GetDimensions(giW, giH);
    if (giW > 1u && giH > 1u && globalUniform.finalGatherParams.x != 0u)
    {
        groundIndirect = max(decodeE5B9G9R9(giDiffuseTex.Load(int3(pix, 0)).r), (float3)0.0);
    }
    else if (hasLvSh)
    {
        groundIndirect = max(q2EvalLightVolumeShIrradiance(lvSh, N) * (1.0 / M_PI), (float3)0.0);
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        groundIndirect = q2SHToIrradiance(lf, N);
    }

    float surfaceAo = 1.0;
    if (!isAirborne)
    {
        uint ssdoW = 0u, ssdoH = 0u;
        ssdoTex.GetDimensions(ssdoW, ssdoH);
        if (ssdoW > 1u && ssdoH > 1u && globalUniform.ssdoParams.x > 0.5)
        {
            surfaceAo = lerp(1.0, saturate(ssdoTex.Load(int3(pix, 0)).w), saturate(globalUniform.ssdoParams.y));
        }
        groundIndirect *= surfaceAo;
    }

    const float invWeight = 1.0 / max(D, 1e-4);
    const float4 light3d = fluidLightTex.Load(int3(pix, 0)) * invWeight;
    const float3 direct3d = max(light3d.rgb, (float3)0.0);
    const float sunVis3d = saturate(light3d.a);

    float3 airDirect = direct3d;
    float3 airIndirect = (float3)0.0;
    if (hasLvSh)
    {
        airIndirect = max(q2EvalLightVolumeShIrradiance(lvSh, N) * (1.0 / M_PI), (float3)0.0);
    }
    else if (globalUniform.finalGatherParams.x == 0u)
    {
        airIndirect = q2SHToIrradiance(lf, N);
    }
    else
    {
        airIndirect = max(direct3d * 0.22 + (float3)0.045, (float3)0.0);
    }

    if (globalUniform.transparencyFroxelParams.x != 0u)
    {
        float froxSh[4][3];
        float froxFade = 0.0;
        if (q2SampleTransparencyFroxelSh(worldPos, froxSh, froxFade))
        {
            if (globalUniform.transparencyFroxelParams.x == 2u)
            {
                airIndirect += float3(0.0, 10.0, 0.0);
            }
            else
            {
                const float froxBlend = saturate(globalUniform.transparencyFroxelBlendParams.x) * froxFade;
                const float3 froxIrr = q2EvalLightVolumeShIrradiance(froxSh, N) * (1.0 / M_PI);
                const float3 fallbackTotal = airDirect + airIndirect;
                airIndirect = lerp(fallbackTotal, froxIrr, froxBlend);
                airDirect = (float3)0.0;
            }
        }
    }

    const float3 directLit = lerp(groundDirect, airDirect, airborneFactor);
    const float3 indirect = lerp(groundIndirect, airIndirect, airborneFactor);

    const float4 optics = fluidOpticsTex.Load(int3(pix, 0)) * invWeight;
    uint liquidKind = uint(round(optics.x));
    if (liquidKind == 0u)
    {
        liquidKind = liquidResolveKind(0u, rawColor);
    }
    const float scatterStrength = saturate(optics.y);
    const float f0 = clamp(optics.z, 0.015, 0.080);
    const float emissionGain = saturate(optics.w);
    const float3 sigma = liquidSigmaForKind(liquidKind);

    const float thickness = saturate((D - kFluidThreshold) / 1.15);
    const float opticalDepth = (isAirborne ? 0.55 : 0.22) + thickness * 1.60;
    const float3 transmittance = exp(-sigma * opticalDepth);
    const bool suppressRestingWetRefl =
        (globalUniform.surfaceStainWetReflections == 0u) &&
        (liquidKind == LIQUID_KIND_WATER || liquidKind == LIQUID_KIND_ACID);
    const float reflWeight = suppressRestingWetRefl ? airborneFactor : 1.0;

    // Screen-space refraction: water bends the already composed scene instead of
    // becoming a white diffuse volume. Blood/acid use a smaller offset.
    const float refractScale = (liquidKind == LIQUID_KIND_WATER
        ? 0.0075
        : (liquidKind == LIQUID_KIND_ACID ? 0.0045 : 0.0025)) * reflWeight;
    const float2 refractDir = float2(dot(N, screenRight), dot(N, screenDown));
    const int2 candidatePix = clamp(
        pix + int2(refractDir * refractScale * (0.35 + thickness) *
                   float2(globalUniform.renderWidth, globalUniform.renderHeight)),
        (int2)0, renderMax);
    int2 refractPix = pix;
    if (hasSceneBuffers)
    {
        const float candSceneDist = abs(depthWorldTex.Load(int3(getCheckerboardPix(candidatePix), 0)).r);
        if (candSceneDist >= rayT - 0.05)
        {
            refractPix = candidatePix;
        }
    }

    const float3 bgColor = hasSceneBuffers
        ? max(preFinalTex.Load(int3(refractPix, 0)).rgb, (float3)0.0)
        : (float3)0.0;
    const float3 tint = lerp((float3)1.0, saturate(rawColor), 0.28);
    const float scatterVisibility = 1.0 - dot(transmittance, float3(0.3333333, 0.3333333, 0.3333333));
    const float3 scatterAlbedo = (liquidKind == LIQUID_KIND_LAVA)
        ? float3(0.055, 0.048, 0.044)
        : rawColor;
    const float3 scatterRgb = scatterAlbedo * max(directLit + indirect, (float3)0.008) *
                              scatterStrength * scatterVisibility;
    const float3 bodyRgb = bgColor * transmittance * tint + scatterRgb;

    const float rawNdotV = saturate(dot(N, V));
    const float NdotV = isAirborne ? rawNdotV : max(rawNdotV, saturate(dot(baseN, V)) * 0.75);
    const float F = f0 + (1.0 - f0) * pow(1.0 - NdotV, 5.0);
    const float F_eff = F * reflWeight;
    const float specF = max(F, f0) * reflWeight;

    float3 reflRgb = (float3)0.0;
    float3 specRgb = (float3)0.0;
    if (reflWeight > 0.001)
    {
        float fallbackReflScale = 1.0;
        if (!isAirborne && hasLvSh)
        {
            const float lvFloorLum = max(getLuminance(q2EvalLightVolumeShIrradiance(lvSh, baseN) * (1.0 / M_PI)), 1e-4);
            const float floorGiLum = getLuminance(indirect);
            fallbackReflScale = clamp(floorGiLum / lvFloorLum, 0.06, 1.25);
        }

        float3 R = reflect(-V, N);
        if (!isAirborne)
        {
            const float rDotB = dot(R, baseN);
            if (rDotB < 0.02)
            {
                R = safeNormalize(R - baseN * (rDotB - 0.02));
            }
        }

        reflRgb = traceLiquidRtReflection(
            worldPos, isAirborne ? N : baseN, R, V, camPos, renderMax, hasSceneBuffers, lf, fallbackReflScale);
        if (!isAirborne)
        {
            reflRgb *= lerp(0.45, 1.0, surfaceAo);
        }

        const float directLum = getLuminance(directLit);
        float gridSpecVis = 1.0;
        if (!isAirborne && hasSceneBuffers && hasGrid1)
        {
            const float expectedGridLum = max(getLuminance(gridCol1), 1e-4);
            gridSpecVis = saturate(directLum / max(expectedGridLum * 0.35, 0.015));
        }

        if (hasGrid1)
        {
            specRgb += gridCol1 * evalWetGgx(N, V, gridDir1, 0.003, gridAng1) * gridSpecVis * specF * 0.90;
        }
        if (hasGrid2)
        {
            specRgb += gridCol2 * evalWetGgx(N, V, gridDir2, 0.003, gridAng2) * gridSpecVis * specF * 0.90;
        }
        if (globalUniform.directionalLightExists != 0u)
        {
            const ShLightEncoded sunEnc = lightSources[LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET];
            const float3 toSun = safeNormalize(-sunEnc.data_0.xyz);
            const float sceneSunVis = saturate(dot(groundDirect, float3(0.2126, 0.7152, 0.0722)) * 2.5);
            const float sunVis = lerp(sceneSunVis, sunVis3d, airborneFactor);
            specRgb += sunEnc.color * evalWetGgx(N, V, toSun, 0.0025, 0.0045) * sunVis * specF * 1.10;
        }
    }

    float3 lavaEmisRgb = (float3)0.0;
    if (liquidKind == LIQUID_KIND_LAVA && emissionGain > 0.003)
    {
        // Scale magma pockets to ~0.4-0.6m matching Quake *lava, avoiding thin contour bands.
        const float3 wp = worldPos * 5.2;
        const float magmaVein = 0.5 + 0.5 * (
            0.55 * sin(wp.x * 1.3 + wp.z * 1.8 + sin(wp.y * 2.1)) +
            0.45 * cos(wp.y * 2.5 - wp.x * 1.6 + sin(wp.z * 2.3)));
        const float veinFactor = smoothstep(0.15, 0.85, magmaVein);
        const float coreProfile = saturate(thickness * 0.78 + NdotV * 0.12);
        const float localTemp = saturate(
            emissionGain * lerp(0.45, 1.06, coreProfile * lerp(0.62, 1.10, veinFactor)));
        const float emisScale = max(globalUniform.emissionMaxScreenColor, 0.0) *
                                saturate(globalUniform.emissionBlendStrength);
        const float3 lavaLayer = liquidLavaScreenEmission(localTemp) * emisScale;
        if (globalUniform.emissionBlendMode == 0u)
        {
            lavaEmisRgb = (float3)0.0;
        }
        else if (globalUniform.emissionBlendMode == 2u)
        {
            lavaEmisRgb = lavaLayer;
        }
        else
        {
            const float lavaCov = saturate(max(lavaLayer.r, max(lavaLayer.g, lavaLayer.b)));
            lavaEmisRgb = min(lavaLayer, (float3)1.0) * lavaCov + max(lavaLayer - 1.0, 0.0);
        }
    }

    const float3 finalRgb = bodyRgb * (1.0 - F_eff) + reflRgb * F_eff + specRgb + lavaEmisRgb;
    const float coverage = smoothstep(kFluidThreshold - kFluidEdgeSoft, kFluidThreshold + kFluidEdgeSoft, D);
    const float avgTrans = dot(transmittance, float3(0.3333333, 0.3333333, 0.3333333));

    RsGpuFluidResolveOutput o;
    o.outColor          = float4(min(finalRgb, (float3)32000.0), coverage);
    o.outScreenEmission = float4(0.0, 0.0, 0.0, coverage * saturate(1.0 - avgTrans));
    return o;
}
