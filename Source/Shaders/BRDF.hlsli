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

#ifndef BRDF_HLSLI_
#define BRDF_HLSLI_
#include "Random.hlsli"

float roughnessSquaredToSpecPower(in float alpha) {
    return max(0.01, 2.0f / (square(alpha) + 1e-4) - 2.0f);
}


float evalBRDFLambertian(float subsurfaceAlbedo)
{
    return subsurfaceAlbedo / M_PI;
}

float3 sampleLambertian(const float3 n, float u1, float u2, out float oneOverPdf)
{
    return sampleOrientedHemisphere(n, u1, u2, oneOverPdf);
}



#define BRDF_MIN_SPECULAR_COLOR 0.04

float3 getSpecularColor(const float3 albedo, float metallic)
{
    float3 minSpec = (float3)BRDF_MIN_SPECULAR_COLOR;
    return lerp(minSpec, albedo, metallic);
}

// Analytic Lazarov 2013 / Doom Eternal Split-Sum EnvBRDF approximation, continuous
// across all roughness in [0, 1] and NdotV in [0, 1].
float2 q2EnvBrdfAB(float roughness, float NdotV)
{
    const float4 c0 = float4(-1.0, -0.0275, -0.572, 0.022);
    const float4 c1 = float4( 1.0,  0.0425,  1.04, -0.04);
    const float4 r = saturate(roughness) * c0 + c1;
    const float a004 = min(r.x * r.x, exp2(-9.28 * saturate(NdotV))) * r.x + r.y;
    return saturate(float2(-1.04, 1.04) * a004 + r.zw);
}

float3 q2EvalEnvBrdf(const float3 f0, float roughness, float NdotV)
{
    const float2 ab = q2EnvBrdfAB(roughness, NdotV);
    const float grazingFade = 1.0 - smoothstep(0.28, 0.55, roughness);
    return max(f0 * ab.x + ab.y * lerp((float3)grazingFade, (float3)1.0, saturate(f0)), (float3)0.0);
}

float3 q2EvalEnvBrdfDemod(const float3 f0, float roughness, float NdotV)
{
    return q2EvalEnvBrdf(f0, roughness, NdotV) / max((float3)0.01, f0);
}

float q2MacroBoundedNdotV(const float3 shadingNormal, const float3 geomNormal,
                          const float3 toViewerDir, float roughness)
{
    const float ndotv = saturate(dot(shadingNormal, toViewerDir));
    const float ndotvGeom = saturate(dot(geomNormal, toViewerDir));
    return lerp(ndotv, max(ndotv, ndotvGeom), smoothstep(0.06, 0.24, roughness));
}

// Effective specular reflectance for compositing: glossy dielectrics (roughness <= 0.5)
// keep full F0 = 0.04 and metals keep full albedo F0 at all roughnesses, while matte
// dielectrics (roughness 0.5..0.85+) smoothly fade their achromatic 0.04 plastic coat
// so dark rough stone/brick walls do not bleach white.
float3 q2GetCompositeSpecularColor(const float3 albedo, float metallic, float roughness)
{
    const float dielectricFade = 1.0 - smoothstep(0.50, 0.85, roughness);
    const float3 dielectricF0 = (float3)(BRDF_MIN_SPECULAR_COLOR * dielectricFade);
    return lerp(dielectricF0, albedo, saturate(metallic));
}

#define AO_ALBEDO_THRESHOLD 0.02

float getMaterialAmbient(const float3 albedo)
{
    float l = getLuminance(albedo);

    return l > AO_ALBEDO_THRESHOLD ?
        1.0 :
        1.0 - square((l - AO_ALBEDO_THRESHOLD) / AO_ALBEDO_THRESHOLD);
}

// Smoothly bounds pre-albedo irradiance toward a linear SDR ceiling while acting as
// an exact 1:1 identity below knee = 0.65 * ceiling, preserving light hue and albedo color.
float3 sdrBoundIrradiance(const float3 irr, const float ceiling)
{
    const float safeCeiling = max(ceiling, 1e-4);
    const float3 clean = (any(isnan(irr)) || any(isinf(irr))) ? (float3)0.0 : max(irr, (float3)0.0);
    const float lum = getLuminance(clean);
    const float knee = safeCeiling * 0.65;
    if (lum <= knee || lum <= 1e-6)
    {
        return clean;
    }
    const float headroom = safeCeiling - knee;
    const float excess = lum - knee;
    const float boundedLum = knee + (excess * headroom) / (excess + headroom);
    return clean * (boundedLum / lum);
}

// Neutral grey-card albedo in Native SDR grey lighting mode under brighter physical lighting.
float sdrGreyModeAlbedo(const float fixedAlbedoX)
{
    return min(fixedAlbedoX * 0.14, 0.28);
}

// Smoothly bounds post-albedo surface radiance toward a linear SDR ceiling while preserving
// exact 1:1 linear midtones below 0.72 * ceiling and preserving chromaticity above the knee.
float3 sdrBoundSurfaceRadiance(const float3 radiance, const float ceiling)
{
    const float safeCeiling = max(ceiling, 1e-4);
    const float3 clean = (any(isnan(radiance)) || any(isinf(radiance))) ? (float3)0.0 : max(radiance, (float3)0.0);
    const float peak = max(clean.r, max(clean.g, clean.b));
    const float knee = safeCeiling * 0.72;
    if (peak <= knee || peak <= 1e-6)
    {
        return clean;
    }
    const float headroom = safeCeiling - knee;
    const float excess = peak - knee;
    const float boundedPeak = knee + (excess * headroom) / (excess + headroom);
    return clean * (boundedPeak / peak);
}

// Shared surface compositing used by both filtered (CmQ2Atrous) and unfiltered (CmQ2Adapter) paths.
float3 q2ComposeIlluminatedSurface(
    const float3 albedo,
    const float3 diffuseIrr,
    const float3 indirectIrr,
    const float3 specularIrr,
    const float3 ro_d_in,
    const float3 ro_s,
    float metallic,
    float roughness,
    float sssMask,
    float fixedAlbedoX,
    bool sdrActive,
    float sdrIrrCeiling,
    float sdrAmbientFloor,
    const float3 sdrAmbientAo,
    bool onlyDirectDiffuse,
    bool onlySpecular,
    bool onlyIndirectDiffuse,
    out float3 outSssDiffuse)
{
    float3 ro_d = ro_d_in;
    if (fixedAlbedoX != 0.0)
    {
        ro_d = sdrActive ? (float3)sdrGreyModeAlbedo(fixedAlbedoX) : (float3)fixedAlbedoX;
    }

    const float3 baseIndirect = sdrActive
        ? (indirectIrr + (float3)sdrAmbientFloor * sdrAmbientAo)
        : indirectIrr;
    float3 totalDiffuseIrr = diffuseIrr + baseIndirect;
    float3 effectiveDiffuseIrr = diffuseIrr;
    float3 effectiveIndirectIrr = baseIndirect;
    float3 effectiveSpecularIrr = specularIrr;
    if (sdrActive)
    {
        totalDiffuseIrr = sdrBoundIrradiance(totalDiffuseIrr, sdrIrrCeiling);
        effectiveDiffuseIrr = sdrBoundIrradiance(diffuseIrr, sdrIrrCeiling);
        effectiveIndirectIrr = sdrBoundIrradiance(baseIndirect, sdrIrrCeiling);
        effectiveSpecularIrr = sdrBoundIrradiance(specularIrr, sdrIrrCeiling);
    }

    const float matAmbient = sdrActive ? 1.0 : getMaterialAmbient(albedo);
    const float specAmbient = lerp(1.0, matAmbient, smoothstep(0.02, 0.25, roughness));
    const float3 cavityAlbedo = (fixedAlbedoX != 0.0) ? ro_d : albedo;
    const float roughDielectricT = smoothstep(0.35, 0.80, roughness) * (1.0 - saturate(metallic));
    const float microCavity = lerp(0.50, 1.0, smoothstep(0.02, 0.28, getLuminance(max(cavityAlbedo, (float3)0.0))));
    const float specMicroOcc = lerp(1.0, microCavity, roughDielectricT);
    float3 specRad = effectiveSpecularIrr * ro_s * (specAmbient * specMicroOcc);
    if (sdrActive)
    {
        specRad = sdrBoundSurfaceRadiance(specRad, 0.95);
    }
    float3 illuminated =
        totalDiffuseIrr * ((1.0 - sssMask) * ro_d) * matAmbient +
        specRad;
    outSssDiffuse = (sssMask > 0.0) ? max(totalDiffuseIrr, (float3)0.0) : (float3)0.0;

    if (onlyDirectDiffuse)
    {
        illuminated = effectiveDiffuseIrr * ((fixedAlbedoX != 0.0 && sdrActive) ? ro_d : albedo) * matAmbient;
    }
    else if (onlySpecular)
    {
        illuminated = specRad;
    }
    else if (onlyIndirectDiffuse)
    {
        illuminated = effectiveIndirectIrr * matAmbient;
    }

    if (sdrActive && !onlyIndirectDiffuse)
    {
        illuminated = sdrBoundSurfaceRadiance(illuminated, 1.0);
    }

    return illuminated;
}

float3 demodulateSpecular(const float3 contrib, const float3 surfSpecularColor)
{
    return contrib / max((float3)0.01, surfSpecularColor);
}

// Path-space soft-knee firefly limiter on demodulated 1-spp specular: keeps mirrors (<= 0.05)
// and moderate highlights intact while smoothly compressing rough grazing dielectric outliers.
float3 q2RegularizeDemodulatedSpecular(const float3 demodSpec, float roughness)
{
    const float lum = dot(demodSpec, float3(0.2125, 0.7154, 0.0721));
    if (!isfinite(lum) || lum <= 0.0)
    {
        return (float3)0.0;
    }
    const float roughT = smoothstep(0.05, 0.45, roughness);
    if (roughT <= 0.0)
    {
        return min(demodSpec, (float3)32768.0);
    }
    const float cap = lerp(48.0, 7.5, roughT);
    if (lum <= cap)
    {
        return demodSpec;
    }
    const float excess = lum - cap;
    const float regLum = cap + (excess * cap) / (excess + cap * 2.0);
    return demodSpec * (regLum / lum);
}

float3 getFresnelSchlick(float nl, const float3 specularColor)
{
    return specularColor + ((float3)1.0 - specularColor) * pow(1 - max(nl, 0), 5);
}

float getFresnelSchlick(float n1, float n2, const float3 V, const float3 N)
{
    float R0 = (n1 - n2) / (n1 + n2);
    R0 *= R0;

    return lerp(R0, 1.0, pow(1.0 - abs(dot(N, V)), 5.0));
}

#define MIN_GGX_ROUGHNESS 0.005
#define MIN_GGX_ALPHA 1e-4

float D_GGX_Sin2( float nm, float sin2, float alpha )
{
#if SHIPPING_HACK
#ifdef FORCE_EVALBRDF_GGX_LOOSE
    alpha = max( 0.2, alpha );
#endif
#endif

    const float alphaSq = square( alpha );

    nm = max( 0.0, nm );
    const float denom = max( sin2 + ( nm * nm ) * alphaSq, 1e-16 );
    return alphaSq / ( M_PI * denom * denom );
}

float D_GGX( float nm, float alpha )
{
    nm = max( 0.0, nm );
    return D_GGX_Sin2( nm, max( 0.0, ( 1.0 - nm ) * ( 1.0 + nm ) ), alpha );
}

float G1_GGX( float ns, float alpha )
{
    return 2 * ns * safePositiveRcp( ns * ( 2 - alpha ) + alpha );
}

float3 evalBRDFSmithGGX(const float3 n, const float3 v, const float3 l, float roughness, const float3 specularColor)
{
    const float alpha = max(square(roughness), MIN_GGX_ALPHA);

    const float nl = max(dot(n, l), 0);

    if (nl <= 0)
    {
        return (float3)0.0;
    }

    const float3  h = normalize( v + l );
    // Damp unphysical grazing Schlick Fresnel -> 1.0 on rough surfaces;
    // glossy surfaces (roughness <= 0.5) keep full Fresnel.
    const float3 fresnelMax = max((float3)(1.0 - smoothstep(0.50, 1.0, roughness)), specularColor);
    const float3 F = specularColor + (fresnelMax - specularColor) * pow(1.0 - clamp(dot(v, h), 0.0, 1.0), 5.0);
    const float3 nCrossH = cross(n, h);
    const float D = D_GGX_Sin2( dot( n, h ), dot( nCrossH, nCrossH ), alpha );

    float G2Modif;
    {
        const float nv = max(dot(n, v), 0);

        G2Modif = 0.5 / lerp(2 * nl * nv, nl + nv, alpha);
    }

    return F * G2Modif * D;
}



float3 sampleGGXVNDF(const float3 v, float alpha, float u1, float u2, out float oneOverPdf)
{
    alpha = max( alpha, MIN_GGX_ALPHA );

    u1 *= 0.98;
    u2 *= 0.98;

    float3 Vh = normalize(float3(alpha * v.x, alpha * v.y, v.z));

    float lensq = Vh.x * Vh.x + Vh.y * Vh.y;
    const float3 T1 = lensq > 0 ? float3(-Vh.y, Vh.x, 0) * rsqrt(lensq) : float3(1, 0, 0);
    const float3 T2 = cross(Vh, T1);

    float r = sqrt(u1);
    float phi = 2.0 * M_PI * u2;
    float t1 = r * cos(phi);
    float t2 = r * sin(phi);
    float s = 0.5 * (1.0 + Vh.z);
    t2 = (1.0 - s) * sqrt(1.0 - t1 * t1) + s * t2;

    const float3 Nh = t1 * T1 + t2 * T2 + sqrt(max(0.0, 1.0 - t1 * t1 - t2 * t2)) * Vh;

    const float3 Ne = normalize(float3(alpha * Nh.x, alpha * Nh.y, max(0.02, Nh.z)));

    {
        const float nm = Ne.z;
        const float D = D_GGX_Sin2( nm, Ne.x * Ne.x + Ne.y * Ne.y, alpha );

        const float nv = v.z;
        const float G1 = G1_GGX( nv, alpha );

        oneOverPdf = v.z * safePositiveRcp(G1 * max(0, dot(v, Ne)) * D);
    }

    return Ne;
}

float3 sampleSmithGGX(const float3 n, const float3 v, float roughness, float u1, float u2, out float oneOverPdf)
{
    const float alpha = max(square(roughness), MIN_GGX_ALPHA);
    const float3x3 basis = getONB(n);

    const float3 ve = mul(transpose(basis), v);

    const float3 m = sampleGGXVNDF(ve, alpha, u1, u2, oneOverPdf);

    const float3 l = reflect( -ve, m );
    oneOverPdf *= 4 * dot( ve, m );

    return mul(basis, l);
}

float evalSpecularBouncePdf(const float3 n, const float3 v, float roughness, const float3 l)
{
    const float nv = dot(n, v);
    const float nl = dot(n, l);

    if (nv <= 0.0 || nl <= 0.0)
    {
        return 0.0;
    }

    const float alpha = max(square(roughness), MIN_GGX_ALPHA);

    const float3 m = normalize(v + l);
    const float nm = dot(n, m);

    if (nm <= 0.0)
    {
        return 0.0;
    }

    const float3 nCrossM = cross(n, m);
    const float D = D_GGX_Sin2(nm, dot(nCrossM, nCrossM), alpha);
    const float G1 = G1_GGX(nv, alpha);

    return G1 * D / (4.0 * nv);
}

#endif
