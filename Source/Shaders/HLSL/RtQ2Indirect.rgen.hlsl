// Copyright (C) 2018 Christoph Schied
// Copyright (C) 2019, NVIDIA CORPORATION. All rights reserved.
// Copyright (c) 2026 f1ames0ff <f1am3sdev.github@protonmail.com>
//
// This file is a port of shader/indirect_lighting.rgen from Quake 2 RTX (https://github.com/NVIDIA/Q2RTX),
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
// Indirect lighting (one or two bounces) of the Q2RTX-style path tracer.
//
// HLSL counterpart of GLSL/RtQ2Indirect.rgen, the indirect raygen: the first-bounce specular ray
// with the sky-NEE weight, the cluster light NEE of the hit, the sun bounce with its range
// attenuation, the optional second diffuse bounce, and the three temporal outputs. The body is a
// statement by statement port into the already ported headers -- RaygenCommon.hlsli (the bounce
// and shadow ray casts, fetch, shadeDiffuse, boostChroma, getSkyAmbientMultiplied, evalSkyNeePdf,
// rayStatsAdd), Q2LightLists.hlsli (q2SampleClusterLights, q2AccumulateLightStats,
// q2ClusterSeesSky, q2GetIsGradient, q2RoughnessSquareToSpecPower), Q2Asvgf.hlsli
// (SKY_MIP_COUNT arrives from RaygenCommon.hlsli, the gradient constants from here),
// Light.hlsli, Random.hlsli, HitInfo.hlsli (getHitInfoBounce), Surface.hlsli
// (hitInfoToSurface_Indirect) and BRDF.hlsli.
//
// This file is one of the two raygen files of the base that define their own main(); the
// [shader("raygeneration")] attribute below is what makes it the OpEntryPoint of the lib_6_3
// module, and the entry stays named main, so the blob name and the host are untouched.
//
// Spellings that had to change:
//   * `layout (constant_id = 0) const uint maxAlbedoLayerCount = 0` ->
//     `[[vk::constant_id(0)]] const uint maxAlbedoLayerCount = 0`: the same SpecId 0, uint and
//     default 0 (the mechanism the accepted RaygenPrimary port and EfSimple.hlsli use).
//   * ivec2 -> int2, vec3 -> float3, vec2 -> float2, vec4 -> float4, gl_LaunchIDEXT.xy ->
//     DispatchRaysIndex().xy, i.e. the golden's ivec2(gl_LaunchIDEXT.xy) becomes the truncating
//     (int2) cast of the uint3 the intrinsic hands back, as in RaygenPrimary.hlsli.
//   * imageStore(img, pix, v) -> img[pix] = v, and texelFetch(t, pix, 0) -> t.Load(int3(pix, 0)).
//   * textureSize(framebufQ2RngSeed_Sampled, 0).y -> the seeded texture's own GetDimensions: HLSL
//     has no textureSize intrinsic, the size is a method of the texture and it hands back uints,
//     so the int pix.y comparison takes a (int) cast. Every framebuffer height of this renderer
//     is far below 2^31, so that cast is exact where the golden's ivec2 component is already an
//     int. This is the only site of the file that is not a one to one re-spelling.
//   * vecN(scalar) -> (floatN)scalar (the golden's explicit zero constants; the one three component
//     constructor of the file, float3( 10.0, 0.0, 0.0 ), is copied unchanged) and the scalar
//     conversions of the golden become C style casts of the same truncating conversion:
//     uint(x) -> (uint)x, int(x) -> (int)x, float(x) -> (float)x.
//   * mix -> lerp, atan(y, x) -> atan2(y, x), and every matrix site is inside the ported headers:
//     this file has no product, no index and no constructor of a matrix in its own text.
//
// What did not change: the whole GPL header, every #define and its value (the five RNG salts, the
// two bounce mip biases, Q2_INDIR_MAX_SPHERE_SOLID_ANGLE and the five rt_debugflags bits with
// their comment), the DESC_SET_* block and the LIGHT_SAMPLE_METHOD pin (INDIR), the order of the
// eleven functions, indirDbg / indirMaxSphereSolidAngle / indirSphotGain as the debug gates,
// every early out (the giBounceRays.x < 0.25 zero store, the half-res row out, the sky store, the
// sky NEE gate of sampleLambertian and of the luminance test), the RNG streams and their exact
// salts (Q2_RNG_INDIR_CELL_SELECT + 0/1/2u, Q2_RNG_INDIR_LIGHT_POINT, Q2_RNG_INDIR2_SUN_DISK,
// Q2_RNG_INDIR_SUN_DISK, Q2_RNG_INDIR_SKY_NEE, RANDOM_SALT_SPEC_BOUNCE(1), RANDOM_SALT_DIFF_BOUNCE(2)),
// the 0.99 of every random disk, the order of every accumulation, the 50.0 clamp, the 50.0
// second-bounce debug gain that is applied after that clamp, the skyBsdfWeight of the sky branch,
// the half-res scale and its site, the specular demodulation against the accumulated direct
// specular of the pixel, and the sanity store of the red SH.

[[vk::constant_id(0)]] const uint maxAlbedoLayerCount = 0;
#define MATERIAL_MAX_ALBEDO_LAYERS maxAlbedoLayerCount
#define DESC_SET_TLAS 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_GLOBAL_UNIFORM 2
#define DESC_SET_VERTEX_DATA 3
#define DESC_SET_TEXTURES 4
#define DESC_SET_RANDOM 5
#define DESC_SET_LIGHT_SOURCES 6
#define QR_RADIANCE_CACHE_WRITEABLE 1
#define QR_RADIANCE_CACHE_ACTIVE_WRITEABLE 1
#define DESC_SET_CUBEMAPS 7
#define DESC_SET_RENDER_CUBEMAP 8
#define DESC_SET_GI_RESERVOIRS 9
#define DESC_SET_GI_MOTION 10
#define DESC_SET_RAY_STATS 11
#define DESC_SET_CLOUD_SHADOW 12
#define DESC_SET_SURFACE_STAINS 13
#define LIGHT_SAMPLE_METHOD (LIGHT_SAMPLE_METHOD_INDIR)
#include "RaygenCommon.hlsli"
#include "Q2Asvgf.hlsli"
#include "Q2LightLists.hlsli"
#include "LightVolumeGpu.hlsli"
#include "RadianceCache.hlsli"
#include "RestirGi.hlsli"
#include "SurfaceStains.hlsli"

[[vk::binding(0, DESC_SET_GI_MOTION)]]
Texture2D<float4> giMotionTexture;

#define Q2_RNG_INDIR_CELL_SELECT 220
#define Q2_RNG_INDIR_LIGHT_POINT 223
#define Q2_RNG_INDIR_LIGHT_MEMBER 226
#define Q2_RNG_INDIR_SUN_DISK    225
// The first-bounce salts are used by the first-bounce light NEE. The 230/233 pair is
// reserved for a second-bounce light NEE, which Q2RTX does not have and which this pass
// therefore no longer traces (only 235, the second-bounce sun disk, is live).
#define Q2_RNG_INDIR2_CELL_SELECT 230
#define Q2_RNG_INDIR2_LIGHT_POINT 233
#define Q2_RNG_INDIR2_SUN_DISK    235
#define Q2_RNG_INDIR_SKY_NEE      240

#define Q2_INDIR_MAX_SPHERE_SOLID_ANGLE 0.02

// Q2RTX pt_sun_bounce_range / sun_bounce: the sun contribution of a bounce fades out with
// the distance the bounce ray travelled, and what is left is scaled by a straight
// multiplier. Both come from the host through ShGlobalUniform.sunBounce (cvars
// rt_sky_sun_bounce_range, 2000 in game units, and rt_sky_sun_bounce_scale, 1.0). Without the range
// every bounce hit anywhere in the map adds full sun energy and pays for its own sun shadow
// ray, which is where the salt-like noise in dark areas came from.

// Indirect-light debug probes, driven by rt_debugflags bits 15..19. Those bits sit
// above the QrDebugDrawFlagBits enum, so they reach the shader only through the
// pass-through in VulkanDevice.cpp. They have no display branch: the final image stays
// normal, which makes them usable as A/B tests of the GI estimator without a rebuild.
//   1<<15 (32768)   sphere/spot dw clamp 0.0001 - a floor, so it binds for any light
//                   closer than ~142 u (sphere radius 0.8 u) and therefore darkens
//                   almost everywhere if this clamp controls the image at all
//   1<<16 (65536)   sphere/spot dw clamp like the direct path (2*pi, no clamp at all)
//   1<<17 (131072)  sphere/spot indirect NEE gain x100 (clamp applied first, then scaled)
//   1<<18 (262144)  second bounce contribution x50 (applied after the final clamp)
//   1<<19 (524288)  SANITY: flat red indirect channel, to prove the bits arrive here
// 1<<18 is inert unless rt_gi_level is 2 (the second bounce is the high GI level).
#define INDIR_DBG_CLAMP_FLOOR   ( 1u << 15 )
#define INDIR_DBG_CLAMP_FULL    ( 1u << 16 )
#define INDIR_DBG_SPHOT_X100    ( 1u << 17 )
#define INDIR_DBG_BOUNCE2_X50   ( 1u << 18 )
#define INDIR_DBG_SANITY        ( 1u << 19 )

bool indirDbg( const uint bit )
{
    return ( globalUniform.debugShowFlags & bit ) != 0u;
}

float indirMaxSphereSolidAngle()
{
    if ( indirDbg( INDIR_DBG_CLAMP_FULL ) )
    {
        return 2.0 * M_PI;
    }
    if ( indirDbg( INDIR_DBG_CLAMP_FLOOR ) )
    {
        return 0.0001;
    }
    return Q2_INDIR_MAX_SPHERE_SOLID_ANGLE;
}

// Debug gain for the sphere/spot indirect NEE contribution. light.dw enters shade()
// linearly (diffuse = dw * nl * color * brdf * oneOverPdf), so scaling it is a clean
// multiplicative gain on exactly the light types the clamp above applies to.
float indirSphotGain()
{
    return indirDbg( INDIR_DBG_SPHOT_X100 ) ? 100.0 : 1.0;
}

float3 getSpecularBounce(const uint seed, uint bounceIndex,
                         const float3 n, const float roughness, const float3 surfSpecularColor,
                         const float3 v,
                         out float oneOverSourcePdf)
{
    const float2 u = rndBlueNoise8( seed, RANDOM_SALT_SPEC_BOUNCE( bounceIndex ) ).xy;
    return sampleSmithGGX( n, v, roughness, u[ 0 ], u[ 1 ], oneOverSourcePdf );
}

float3 getDiffuseBounce(const uint seed, uint bounceIndex,
                        const float3 n, out float oneOverSourcePdf)
{
    const float2 u = rndBlueNoise8( seed, RANDOM_SALT_DIFF_BOUNCE( bounceIndex ) ).xy;
    return sampleLambertian( n, u[ 0 ], u[ 1 ], oneOverSourcePdf );
}

// Q2RTX sun_attenuation: a smooth quartic falloff over the bounce ray's own length, so far
// away bounces neither receive sun light nor pay for a sun shadow ray. The first bounce ray
// is the specular one, so its range shrinks with the primary roughness exactly like Q2RTX
// does for `is_specular_ray`; the diffuse second bounce uses the full range.
float q2SunBounceAttenuation(float hitDistance, float sunBounceRange)
{
    // A zero range means "no indirect sun". The floor keeps the division finite so that a
    // hit at distance zero cannot turn the whole term into a NaN.
    sunBounceRange = max( sunBounceRange, 2.5e-6 );
    return square( clamp( 1.0 - square( square( hitDistance / sunBounceRange ) ), 0.0, 1.0 ) );
}

#define FIRST_BOUNCE_MIP_BIAS 0
#define SECOND_BOUNCE_MIP_BIAS 32.0

Surface traceBounce(const float3 originPosition, float originRoughness, uint originInstCustomIndex,
                    const float3 bounceDir, float bounceMipBias, out float3 outStainEmis,
                    out bool outHitMoved)
{
    outStainEmis = (float3)0.0;
    outHitMoved = false;
    const ShPayload p = traceIndirectRay( originInstCustomIndex, originPosition, bounceDir );
    rayStatsAdd( RAY_STATS_CATEGORY_INDIRECT, 1 );

    if ( !doesPayloadContainHitInfo( p ) )
    {
        Surface s;
        s.isSky = true;
        s.geometryInstanceFlags = 0u;
        return s;
    }

    ShHitInfo h = getHitInfoBounce( p, originPosition, originRoughness, bounceMipBias );
    int instanceId, instCustomIndex, localGeomIndex, primIndex;
    unpackInstanceIdAndCustomIndex( p.instIdAndIndex, instanceId, instCustomIndex );
    unpackGeometryAndPrimitiveIndex( p.geomAndPrimIndex, localGeomIndex, primIndex );
    const bool isMovingHit =
        ( ( instCustomIndex & ( INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC | INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON_VIEWER ) ) != 0 ) ||
        ( ( h.geometryInstanceFlags & GEOM_INST_FLAG_IS_MOVABLE ) != 0u );
    if ( isMovingHit )
    {
        const int globalGeomIndex = getGeometryIndex( instanceId, instCustomIndex, localGeomIndex );
        const float3 baryCoords = float3( 1.0 - p.baryCoords.x - p.baryCoords.y, p.baryCoords.x, p.baryCoords.y );
        const float3 prevPos = mul( getOnlyPrevPositions( globalGeomIndex, instCustomIndex, primIndex ), baryCoords );
        const float3 hitDelta = prevPos - h.hitPosition;
        outHitMoved = dot( hitDelta, hitDelta ) > 1e-6;
    }
    applySurfaceStainForPayload( p, h.hitPosition, h.normalGeom, h.instCustomIndex, h.geometryInstanceFlags,
                                 float(SURFACE_STAIN_MIP_COUNT - 1u), (globalUniform.surfaceStainWetReflections != 0u),
                                 h.normal, h.albedo, h.metallic, h.roughness, h.subsurface, outStainEmis );
    return hitInfoToSurface_Indirect( h, bounceDir );
}

float3 q2RegularizeBounceEmission(const float3 emissionRadiance, float hitDistance,
                                  float oneOverPdf, float maxCap)
{
    // Path-space firefly regularizer: bound 1-spp bounce emission spikes using ray travel
    // distance and sample weight while leaving moderate or well-sampled emissive hits intact.
    const float lum = getLuminance(emissionRadiance);
    if (lum <= 0.0)
    {
        return (float3)0.0;
    }

    const float distScale = clamp(hitDistance, 0.35, 1.5);
    const float pdfScale = 1.0 / (1.0 + 0.15 * max(oneOverPdf - 1.0, 0.0));
    const float regCap = maxCap * distScale * pdfScale;
    if (lum <= regCap)
    {
        return emissionRadiance;
    }

    const float excess = lum - regCap;
    const float regLum = regCap + (excess * regCap) / (excess + regCap * 2.0);
    return emissionRadiance * (regLum / lum);
}

float3 processSecondDiffuseBounce(const uint seed, const Surface surf, const float3 bounceDir,
                                  float oneOverPdf)
{
    float3 secondStainEmis;
    bool secondHitMoved = false;
    const Surface hitSurf = traceBounce(
        surf.position + surf.normalGeom * 2.5e-4,
        surf.roughness, surf.instCustomIndex, bounceDir, SECOND_BOUNCE_MIP_BIAS, secondStainEmis, secondHitMoved );

    const float bounceBrdf = evalBRDFLambertian( 1.0 ) * max( dot( surf.normal, bounceDir ), 0.0 );

    if ( hitSurf.isSky )
    {
        if ( surf.cluster > 0u && !q2ClusterSeesSky( surf.cluster ) )
        {
            return (float3)0.0;
        }
        return bounceBrdf * getSkyAmbientMultiplied( bounceDir, SKY_DIFFUSE_BOUNCE_LOD ) * oneOverPdf;
    }

    float3 cachedRadiance;
    if ( q2RadianceCacheGet( hitSurf.position, hitSurf.normalGeom, hitSurf.cluster, cachedRadiance ) )
    {
        return bounceBrdf * cachedRadiance * oneOverPdf;
    }

    float3 directDiffuse = (float3)0.0;
    float3 volumeIrradiance;

    if ( q2EvaluateLightVolumeIrradiance( hitSurf.position, hitSurf.normal, volumeIrradiance ) )
    {
        directDiffuse = volumeIrradiance * evalBRDFLambertian( 1.0 );
    }
    else
    {
        const float sunAttenuation = q2SunBounceAttenuation(
            length( hitSurf.position - surf.position ), globalUniform.sunBounce.x );

        if ( globalUniform.directionalLightExists != 0 && sunAttenuation > 0.0 )
        {
            const DirectionalLight sun =
                decodeAsDirectionalLight( lightSources[ LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET ] );
            const float2 sunRnd = rnd16_2( seed, Q2_RNG_INDIR2_SUN_DISK ) * 0.99;
            const LightSample sunLight = sampleDirectionalLight( sun, hitSurf.position, sunRnd );

            if ( getLuminance( sunLight.color ) > 0.0 )
            {
                bool sunTraced;
                const float3 sunVis = traceSunVisibility( hitSurf, sunLight, sunTraced );

                if ( sunTraced )
                {
                    rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );
                }

                float3 d;
                shadeDiffuse( hitSurf, sunLight, 1.0, d );
                directDiffuse += d * sunVis * sunAttenuation * globalUniform.sunBounce.y;
            }
        }
    }

    float3 radiance = boostChroma( directDiffuse * hitSurf.albedo );

    if ( ( hitSurf.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY ) != 0 )
    {
        const float bounceDist = length( hitSurf.position - surf.position );
        radiance += q2RegularizeBounceEmission(
            hitSurf.emission * hitSurf.albedo, bounceDist, oneOverPdf, 18.0 );
    }
    if ( any( secondStainEmis > 0.0 ) )
    {
        const float bounceDist = length( hitSurf.position - surf.position );
        radiance += q2RegularizeBounceEmission(
            secondStainEmis, bounceDist, oneOverPdf, 18.0 );
    }

    return bounceBrdf * radiance * oneOverPdf;
}

void q2ShadeIndirect(const Surface surf, const float3 hitPos, const float3 hitRadiance,
                     const float3 mirrorOnlyEmis, float oneOverPdf,
                     out float3 diffuse, out float3 specular)
{
    const float3 l  = safeNormalize( hitPos - surf.position );
    const float nl  = dot( surf.normal, l );
    const float ngl = dot( surf.normalGeom, l );

    if ( nl <= 0.0 || ngl <= 0.0 )
    {
        diffuse = specular = (float3)0.0;
        return;
    }

    const float3 radiance = boostChroma( hitRadiance );

    const float diffWeight = min( nl * evalBRDFLambertian( 1.0 ) * oneOverPdf, 4.0 );
    diffuse  = radiance * diffWeight;

    // Path-space firefly clamping for 1-spp specular: preserve crisp bright peaks on mirrors
    // while bounding high-variance emissive/radiance spikes on rougher surfaces.
    const float  specMaxRadiance = ( globalUniform.antiFireflyEnabled != 0u )
        ? lerp( 36.0, 8.0, smoothstep( 0.05, 0.40, surf.roughness ) )
        : 50.0;
    const float3 specInRadiance  = radiance + boostChroma( mirrorOnlyEmis );
    const float  specLum         = getLuminance( specInRadiance );
    const float3 specRadiance    = ( specLum > specMaxRadiance ) ? specInRadiance * ( specMaxRadiance / specLum ) : specInRadiance;

    // Without FORCE_EVALBRDF_GGX_LOOSE, D_GGX cancels identically for 1-spp VNDF (<= F <= 1.0);
    // [0, 2] still bounds ReSTIR GI reused neighbor samples where oneOverPdf comes from reservoir shadingWeight.
    const float3 specWeight = clamp(
        nl * evalBRDFSmithGGX( surf.normal, surf.toViewerDir, l, surf.roughness, surf.specularColor ) * oneOverPdf,
        (float3)0.0,
        (float3)2.0 );
    specular = specRadiance * specWeight;
}

float q2SkyNeeBsdfWeight( const Surface surf, const float3 direction )
{
    if ( globalUniform.skyNee == 0.0 )
    {
        return 1.0;
    }

    const float pdfBsdf = evalSpecularBouncePdf(
        surf.normal, surf.toViewerDir, surf.roughness, direction );
    const float pdfSky = evalSkyNeePdf( surf.normal, direction );

    return pdfBsdf / max( pdfBsdf + pdfSky, 1e-8 );
}

float3 q2SkyNee( const Surface surf, const uint seed, out float3 outSkyDirection )
{
    outSkyDirection = surf.normal;

    if ( globalUniform.skyNee == 0.0 )
    {
        return (float3)0.0;
    }

    /* A cluster the host proved cannot see the sky never hits the dome: skip the ray the
       same way traceSunVisibility skips the sun shadow ray (q2ClusterSeesSky). */
    if ( !q2ClusterSeesSky( surf.cluster ) )
    {
        return (float3)0.0;
    }

    const float2 u = rnd16_2( seed, Q2_RNG_INDIR_SKY_NEE );

    float oneOverPdfSky;
    const float3 skyDirection = sampleLambertian( surf.normal, u[ 0 ], u[ 1 ], oneOverPdfSky );
    outSkyDirection = skyDirection;

    const float nl = dot( surf.normal, skyDirection );
    const float ngl = dot( surf.normalGeom, skyDirection );
    const float pdfSky = evalSkyNeePdf( surf.normal, skyDirection );

    if ( nl <= 0.0 || ngl <= 0.0 || pdfSky <= 0.0 )
    {
        return (float3)0.0;
    }

    const float pdfBsdf = evalSpecularBouncePdf(
        surf.normal, surf.toViewerDir, surf.roughness, skyDirection );
    const float misWeight = pdfSky / max( pdfSky + pdfBsdf, 1e-8 );

    const float3 radiance = boostChroma(
        getSkyAmbientMultiplied( skyDirection, surf.roughness * ( SKY_MIP_COUNT - 1.0 ) ) );

    if ( getLuminance( radiance ) * misWeight <= 0.0 )
    {
        return (float3)0.0;
    }

    const float3 vis = traceSkyVisibility( surf, skyDirection );
    rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );

    return evalBRDFLambertian( 1.0 ) * nl * radiance * vis * oneOverPdfSky * misWeight;
}

float q2GiSurfaceTarget( const Surface s, const float3 rad, const float3 dir )
{
    if ( !( dot( s.normalGeom, dir ) > 0.0 ) )
    {
        return 0.0;
    }

    return q2GiTarget( rad, s.normal, dir );
}

void q2GiWriteEmptyReservoir( const int2 pix )
{
    if ( globalUniform.giReservoirParams.x == 0u )
    {
        return;
    }

    const int2 regularPix = getRegularPixFromCheckerboardPix( pix );
    const uint stride = q2GiSlotBase( 1u );
    const uint currentSlot = globalUniform.frameId & 1u;
    giReservoirs[currentSlot * stride + q2GiPixelIndex( regularPix )] = (ShRestirGiReservoir)0;
}

[shader("raygeneration")]
void main()
{
    int2 pix = (int2)DispatchRaysIndex().xy;

    if ( globalUniform.giBounceRays.x < 0.25 )
    {
        imageStoreUnfilteredIndirectSH( pix, irradianceToSH( (float3)0.0, float3( 0.0, 0.0, 1.0 ) ) );
        framebufUnfilteredIndirectSpecular[pix] = float4( 0.0, 0.0, 0.0, 0.0 );
        q2GiWriteEmptyReservoir( pix );
        return;
    }

    const bool halfRes = globalUniform.giBounceRays.x < 0.75;
    if ( halfRes )
    {
        const int parity = (int)( globalUniform.frameId & 1u );
        const int2 pixOther = int2( pix.x, pix.y * 2 + ( parity ^ 1 ) );
        pix.y = pix.y * 2 + parity;

        const uint seedTexHeight = uint(max(globalUniform.renderHeight, 0.0));

        if ( pixOther.y < (int)seedTexHeight )
        {
            framebufUnfilteredIndirectSpecular[pixOther] = float4( 0.0, 0.0, 0.0, 0.0 );
            imageStoreUnfilteredIndirectSH( pixOther, irradianceToSH( (float3)0.0, float3( 0.0, 0.0, 1.0 ) ) );
        }

        if ( pix.y >= (int)seedTexHeight )
        {
            if ( pixOther.y < (int)seedTexHeight )
            {
                q2GiWriteEmptyReservoir( pixOther );
            }
            return;
        }
    }

    uint seed = (globalUniform.fltEnable.y >= 0.5)
        ? getRandomSeed(pix, globalUniform.frameId)
        : framebufQ2RngSeed_Sampled.Load(int3(pix, 0)).r;

    Surface surf = fetchGbufferSurface( pix );
    if ( !surf.isSky && q2GetIsGradient( pix ) )
    {
        const int2 gradPix = pix / Q2_GRAD_DWN;
        const float4 savedNormal = framebufQ2BaseColor_Sampled.Load( int3( pix, 0 ) );
        const uint restoredNormalEnc =
              ( (uint)( savedNormal.x + 0.5 ) & 0xFFu )
            | ( ( (uint)( savedNormal.y + 0.5 ) & 0xFFu ) << 8 )
            | ( ( (uint)( savedNormal.z + 0.5 ) & 0xFFu ) << 16 )
            | ( ( (uint)( savedNormal.w + 0.5 ) & 0xFFu ) << 24 );
        const float4 savedSurfPos = framebufQ2GradSavedSurfPos_Sampled.Load( int3( gradPix, 0 ) );
        const float4 savedViewDir = framebufQ2GradSavedViewDir_Sampled.Load( int3( gradPix, 0 ) );
        const float2 savedMr = framebufQ2Metallic_Sampled.Load( int3( pix, 0 ) ).xy;

        surf.position = savedSurfPos.xyz;
        surf.instCustomIndex = asuint( savedSurfPos.w );
        surf.normal = decodeNormal( restoredNormalEnc );
        surf.specularColor = getSpecularColor( surf.albedo, savedMr.x );
        surf.roughness = savedMr.y;
        surf.toViewerDir = -savedViewDir.xyz;

        seed ^= ( globalUniform.frameId * 0x9e3779b9u + 0x7f4a7c15u );
    }
    surf.position += surf.toViewerDir * RAY_ORIGIN_LEAK_BIAS;

    if ( surf.isSky )
    {
        imageStoreUnfilteredIndirectSH( pix, irradianceToSH( (float3)0.0, float3( 0.0, 0.0, 1.0 ) ) );
        framebufUnfilteredIndirectSpecular[pix] = float4( 0.0, 0.0, 0.0, 0.0 );
        q2GiWriteEmptyReservoir( pix );
        return;
    }

    float oneOverSourcePdf;
    float3 bounceDir = getSpecularBounce(
        seed, 1, surf.normal, surf.roughness, surf.specularColor, surf.toViewerDir,
        oneOverSourcePdf );
    if ( dot( bounceDir, surf.normalGeom ) <= 0.0 )
    {
        bounceDir = getDiffuseBounce( seed, 1u, surf.normalGeom, oneOverSourcePdf );
        if ( dot( bounceDir, surf.normalGeom ) <= 0.0 )
        {
            oneOverSourcePdf = 0.0;
        }
    }

    float3 firstStainEmis;
    bool firstHitMoved = false;
    const Surface hitSurf = traceBounce(
        surf.position + surf.normalGeom * 2.5e-4,
        surf.roughness, surf.instCustomIndex, bounceDir, FIRST_BOUNCE_MIP_BIAS, firstStainEmis, firstHitMoved );

    float3 hitPos;
    float3 hitRadiance;
    float3 mirrorOnlyEmis = (float3)0.0;
    float skyBsdfWeight = 1.0;
    bool cacheHit = false;
    if ( hitSurf.isSky )
    {
        skyBsdfWeight = ( globalUniform.giReservoirParams.x == 0u )
            ? q2SkyNeeBsdfWeight( surf, bounceDir )
            : 1.0;
        hitPos      = surf.position + bounceDir * globalUniform.rayLength;
        hitRadiance = ( surf.cluster > 0u && !q2ClusterSeesSky( surf.cluster ) )
            ? (float3)0.0
            : getSkyAmbientMultiplied( bounceDir, surf.roughness * ( SKY_MIP_COUNT - 1.0 ) );
    }
    else
    {
        const bool allowCacheGather = ( surf.roughness >= 0.35 ) && !indirDbg( INDIR_DBG_BOUNCE2_X50 );
        const bool canWriteCache = ( globalUniform.radianceCacheParams.x > 0.0 ) && allowCacheGather;
        const bool refreshCache = ( ( seed ^ 0x51a7u ) & 3u ) == 0u;
        float3 cachedOutRad = (float3)0.0;

        hitPos = hitSurf.position;

        if ( allowCacheGather && !refreshCache &&
             q2RadianceCacheGet( hitSurf.position, hitSurf.normalGeom, hitSurf.cluster, cachedOutRad ) )
        {
            // WRC stores view-independent direct + bounded volume multi-bounce + emission (Option A,
            // matching LightVolumeShade.hlsli), so cache hits consume cachedOutRad directly.
            hitRadiance = cachedOutRad;
            cacheHit = true;
        }
        else
        {
            const uint cluster    = hitSurf.cluster;

            float3 localDirectDiffuse = (float3)0.0;
            {
                const float3 rng = float3(
                    rnd24( seed, Q2_RNG_INDIR_CELL_SELECT ),
                    rnd24( seed, Q2_RNG_INDIR_CELL_SELECT + 1u ),
                    rnd24( seed, Q2_RNG_INDIR_CELL_SELECT + 2u ) );

                const int  gridCell = q2GetLightGridCell( hitSurf.position );
                uint       lightIndex = LIGHT_INDEX_NONE;
                uint       lightSlot  = 0u;
                float      lightPdf   = 0.0;

                if ( gridCell >= 0 && q2IsLightGridCellPopulated( gridCell ) )
                {
                    float lightMass = 0.0;
                    q2SampleGridLights( gridCell, hitSurf.position, hitSurf.normal, hitSurf.toViewerDir,
                                        1.0, 1.0, 0.0, rng,
                                        lightIndex, lightSlot, lightPdf, lightMass );
                }

                if ( lightIndex != LIGHT_INDEX_NONE && lightPdf > 0.0 )
                {
                    const float2 pointRnd = rnd16_2( seed, Q2_RNG_INDIR_LIGHT_POINT );
                    const float2 memberRnd = float2(
                        rnd24( seed, Q2_RNG_INDIR_LIGHT_MEMBER ),
                        rnd24( seed, Q2_RNG_INDIR_LIGHT_MEMBER + 1u ) );
                    float memberPdf = 1.0;
                    LightSample light =
                        sampleLightNee( lightSources[ lightIndex ], hitSurf.position, pointRnd, memberRnd, memberPdf );

                    const uint indirLightType = lightSources[ lightIndex ].lightType;
                    if ( indirLightType == LIGHT_TYPE_SPHERE ||
                         indirLightType == LIGHT_TYPE_SPOT )
                    {
                        light.dw = min( light.dw, indirMaxSphereSolidAngle() ) * indirSphotGain();
                    }
                    else if ( indirLightType == LIGHT_TYPE_TRIANGLE ||
                              indirLightType == LIGHT_TYPE_TEXTURED_AREA ||
                              indirLightType == LIGHT_TYPE_DTAL_GROUP )
                    {
                        light.dw = min( light.dw, 0.5 );
                    }

                    if ( getLuminance( light.color ) > 0.0 )
                    {
                        bool lightTraced;
                        const float3 vis =
                            traceLightVisibility( hitSurf, light, lightIndex, lightTraced );

                        if ( lightTraced )
                        {
                            rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );
                        }

                        float3 d;
                        shadeDiffuse( hitSurf, light, 1.0 / max( lightPdf * memberPdf, 1e-9 ), d );
                        localDirectDiffuse += min( d * vis, (float3)20.0 );
                    }
                }
            }

            // World-space radiance cache entries must stay view-independent (scaled only by
            // globalUniform.sunBounce.y). Viewer-roughness/distance attenuation is applied only to
            // local non-cached shading results.
            const float sunAttenuation = q2SunBounceAttenuation(
                length( hitSurf.position - surf.position ),
                globalUniform.sunBounce.x * ( 1.0 - sqrt( surf.roughness ) ) );
            float3 sunDirectViewIndep = (float3)0.0;

            if ( globalUniform.directionalLightExists != 0 &&
                 globalUniform.sunBounce.y > 0.0 &&
                 ( sunAttenuation > 0.0 || canWriteCache ) )
            {
                const DirectionalLight sun =
                    decodeAsDirectionalLight( lightSources[ LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET ] );
                const float2 sunRnd = rnd16_2( seed, Q2_RNG_INDIR_SUN_DISK ) * 0.99;
                const LightSample sunLight = sampleDirectionalLight( sun, hitSurf.position, sunRnd );

                if ( getLuminance( sunLight.color ) > 0.0 )
                {
                    bool sunTraced;
                    const float3 sunVis = traceSunVisibility( hitSurf, sunLight, sunTraced );

                    if ( sunTraced )
                    {
                        rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );
                    }

                    float3 d;
                    shadeDiffuse( hitSurf, sunLight, 1.0, d );
                    sunDirectViewIndep = d * sunVis * globalUniform.sunBounce.y;
                }
            }

            float3 directDiffuse = localDirectDiffuse +
                ( canWriteCache ? sunDirectViewIndep : ( sunDirectViewIndep * sunAttenuation ) );
            const float3 cacheDirectDiffuse = clamp( localDirectDiffuse + sunDirectViewIndep, (float3)0.0, (float3)28.0 );

            float3 secondBounce = (float3)0.0;
            float3 volBounceIrr = (float3)0.0;
            const bool hasVolBounce = ( globalUniform.lightVolumeParams.x > 0.0 ) &&
                                      !indirDbg( INDIR_DBG_BOUNCE2_X50 ) &&
                                      q2EvaluateLightVolumeIrradiance( hitSurf.position, hitSurf.normal, volBounceIrr );
            const float3 cacheVolBounce = hasVolBounce
                ? min( volBounceIrr * evalBRDFLambertian( 1.0 ) * 0.35, (float3)12.0 )
                : (float3)0.0;
            if ( hasVolBounce )
            {
                secondBounce = cacheVolBounce;
                directDiffuse += secondBounce;
            }
            else if ( globalUniform.indirSecondBounce != 0u )
            {
                float oneOverPdfSecond;
                const float3 bounceDirSecond =
                    getDiffuseBounce( seed, 2u, hitSurf.normalGeom, oneOverPdfSecond );
                secondBounce = processSecondDiffuseBounce(
                    seed, hitSurf, bounceDirSecond, oneOverPdfSecond );
                directDiffuse += secondBounce;
            }

            directDiffuse = clamp( directDiffuse, (float3)0.0, (float3)50.0 );

            if ( indirDbg( INDIR_DBG_BOUNCE2_X50 ) )
            {
                directDiffuse = clamp( directDiffuse - secondBounce, (float3)0.0, (float3)50.0 )
                    + 50.0 * secondBounce;
            }

            hitRadiance = clamp( directDiffuse, (float3)0.0, (float3)28.0 ) * hitSurf.albedo;

            if ( canWriteCache )
            {
                const float3 emissiveCache = ( ( hitSurf.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY ) != 0 )
                    ? min( hitSurf.emission * hitSurf.albedo, (float3)18.0 )
                    : (float3)0.0;
                q2RadianceCachePut( hitSurf.position, hitSurf.normalGeom, hitSurf.cluster,
                                    ( cacheDirectDiffuse + cacheVolBounce ) * hitSurf.albedo + emissiveCache );
            }
        }

        if ( !cacheHit && ( hitSurf.geometryInstanceFlags & GEOM_INST_FLAG_EMISSION_RAY_ONLY ) != 0 )
        {
            const float bounceDist = length( hitSurf.position - surf.position );
            const float bounceCap = lerp( 50.0, 20.0, smoothstep( 0.08, 0.45, surf.roughness ) );
            hitRadiance += q2RegularizeBounceEmission(
                hitSurf.emission * hitSurf.albedo, bounceDist, oneOverSourcePdf, bounceCap );
        }
        else if ( surf.roughness <= 0.025 && hitSurf.emission > 0.0 )
        {
            const float bounceDist = length( hitSurf.position - surf.position );
            mirrorOnlyEmis = q2RegularizeBounceEmission(
                hitSurf.emission * hitSurf.albedo, bounceDist, oneOverSourcePdf, 50.0 );
        }
        if ( any( firstStainEmis > 0.0 ) )
        {
            const float bounceDist = length( hitSurf.position - surf.position );
            const float bounceCap = lerp( 50.0, 20.0, smoothstep( 0.08, 0.45, surf.roughness ) );
            hitRadiance += q2RegularizeBounceEmission(
                firstStainEmis, bounceDist, oneOverSourcePdf, bounceCap );
        }
    }

    float3 diffuse, specular;
    q2ShadeIndirect( surf, hitPos, hitRadiance, mirrorOnlyEmis, oneOverSourcePdf, diffuse, specular );

    float3 giHitPos = hitPos;
    float3 giHitRadiance = hitRadiance;

    if ( globalUniform.giReservoirParams.x == 0u )
    {
        diffuse *= skyBsdfWeight;
    }
    else
    {
        diffuse = (float3)0.0;
        const int2 regularPix = getRegularPixFromCheckerboardPix( pix );
        const uint stride = q2GiSlotBase( 1u );
        const uint currentSlot = globalUniform.frameId & 1u;
        const uint previousSlot = currentSlot ^ 1u;
        const float2 resolution = float2( globalUniform.renderWidth, globalUniform.renderHeight );
        const float2 jitterDelta = float2(
            globalUniform.jitterX - globalUniform.jitterPrevX,
            globalUniform.jitterY - globalUniform.jitterPrevY );
        const float2 currentUV = ( float2( regularPix ) + 0.5 + jitterDelta ) / resolution;
        const bool isSplitSurface = framebufThroughput_Sampled.Load( int3( pix, 0 ) ).a > 0.5;
        const bool isDynamicSurf = ( surf.instCustomIndex & uint( INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC ) ) != 0u;
        const float giMinNormalDot = ( isSplitSurface || isDynamicSurf ) ? 0.75 : 0.9;
        const int targetFieldOdd = isCheckerboardPixOdd( pix );
        const float2 motion = giMotionTexture.Load( int3( regularPix, 0 ) ).rg;
        float2 previousUV;

        if ( all( isfinite( motion ) ) )
        {
            previousUV = currentUV + motion;
        }
        else
        {
            const float4 previousView = mul( globalUniform.viewPrev, float4( surf.position, 1.0 ) );
            const float4 previousClip = mul( globalUniform.projectionPrev, previousView );
            previousUV = abs( previousClip.w ) > 1e-6
                ? previousClip.xy / previousClip.w * 0.5 + 0.5
                : (float2)2.0;
        }

        // Store unweighted hitRadiance so sky MIS weight is evaluated at destination shading time.
        ShRestirGiReservoir current = (ShRestirGiReservoir)0;
        const float3 currentDir = safeNormalize( hitPos - surf.position );
        const float currentDistance = length( hitPos - surf.position );
        const float3 currentRadiance = hitRadiance;
        const float currentTarget = q2GiSurfaceTarget( surf, currentRadiance, currentDir );
        const float boundedSourcePdf = min( max( oneOverSourcePdf, 0.0 ), 8.0 );
        const float currentWeight = currentTarget * boundedSourcePdf;
        q2GiAddSampleWithNormal( current, currentDir, currentDistance, currentRadiance,
                                 hitSurf.normalGeom, !hitSurf.isSky,
                                 currentWeight, currentTarget, rnd16( seed, 900u ) );

        ShRestirGiReservoir reservoir = current;
        bool selectedTemporal = false;
        bool selectedSpatial = false;
        bool historyValid = false;
        Surface historySurface = (Surface)0;

        if ( globalUniform.frameId > 0u && globalUniform.restirParams.z == 0u &&
             all( isfinite( previousUV ) ) &&
             all( previousUV >= (float2)0.0 ) && all( previousUV < (float2)1.0 ) )
        {
            const int2 maxPixel = int2( int( globalUniform.renderWidth ) - 1,
                                        int( globalUniform.renderHeight ) - 1 );
            int2 historyPix = clamp( int2( floor( previousUV * resolution ) ),
                                     int2( 0, 0 ), maxPixel );
            const int prevSurfY = halfRes
                ? clamp( ( historyPix.y & ~1 ) | int( previousSlot ), 0, maxPixel.y )
                : historyPix.y;
            if ( isSplitSurface && isRegularPixOdd( int2( historyPix.x, prevSurfY ) ) != targetFieldOdd )
            {
                const float targetX = previousUV.x * resolution.x - 0.5;
                const int dir = ( float( historyPix.x ) <= targetX ) ? 1 : -1;
                int candX = historyPix.x + dir;
                if ( candX < 0 || candX > maxPixel.x )
                {
                    candX = historyPix.x - dir;
                }
                historyPix.x = clamp( candX, 0, maxPixel.x );
            }
            const int2 historySurfPix = int2( historyPix.x, prevSurfY );
            const ShRestirGiReservoir history =
                giReservoirs[previousSlot * stride + q2GiPixelIndex( historyPix )];
            historySurface =
                fetchGbufferSurface_NoAlbedoViewDir_Prev( getCheckerboardPix( historySurfPix ) );
            historyValid = q2GiHasSamples( history ) &&
                           q2GiHistoryValidTol( history, surf.normalGeom, giMinNormalDot ) &&
                           q2GiSurfaceMatches( historySurface, surf, isSplitSurface );

            ShRestirGiPairwiseInput neighbors[3];
            bool neighborValid[3] = { false, false, false };
            uint totalNeighborSamples = 0u;

            if ( historyValid )
            {
                ShRestirGiPairwiseInput inp = (ShRestirGiPairwiseInput)0;
                inp.source = history;
                inp.maxSourceSamples = 12u;
                inp.jacobian = q2GiShiftJacobian(
                    surf.position, historySurface.position, history, inp.shiftedDir, inp.shiftedDist );
                inp.targetAtNewPixel = ( inp.jacobian > 0.0 )
                    ? q2GiSurfaceTarget( surf, history.radiance.xyz, inp.shiftedDir )
                    : 0.0;
                float3 invDir;
                float  invDist;
                inp.canonicalJacobianToSource = q2GiShiftJacobian(
                    historySurface.position, surf.position, current, invDir, invDist );
                inp.canonicalTargetAtSource = ( inp.canonicalJacobianToSource > 0.0 )
                    ? q2GiSurfaceTarget( historySurface, current.radiance.xyz, invDir )
                    : 0.0;

                neighbors[0] = inp;
                neighborValid[0] = true;
                totalNeighborSamples += min( history.sampleCount, 12u );
            }

            // Two frame-rotated spatial taps in regular pixel space from the previous frame's read-only slot.
            for ( uint tap = 0u; tap < 2u; tap++ )
            {
                const uint rotatedTap = ( tap + ( ( globalUniform.frameId & 1u ) * 2u ) ) & 3u;
                const int2 offset = rotatedTap == 0u ? int2( 2, 0 ) :
                                    rotatedTap == 1u ? int2( -2, 0 ) :
                                    rotatedTap == 2u ? int2( 0, 2 ) : int2( 0, -2 );
                int2 tapPix = clamp( historyPix + offset, int2( 0, 0 ), maxPixel );
                const int tapSurfY = halfRes
                    ? clamp( ( tapPix.y & ~1 ) | int( previousSlot ), 0, maxPixel.y )
                    : tapPix.y;
                if ( isSplitSurface && isRegularPixOdd( int2( tapPix.x, tapSurfY ) ) != targetFieldOdd )
                {
                    tapPix.x += ( tapPix.x > 0 ) ? -1 : 1;
                }
                const int2 tapSurfPix = int2( tapPix.x, tapSurfY );
                const ShRestirGiReservoir tapReservoir =
                    giReservoirs[previousSlot * stride + q2GiPixelIndex( tapPix )];

                if ( !q2GiHasSamples( tapReservoir ) ||
                     !q2GiHistoryValidTol( tapReservoir, surf.normalGeom, giMinNormalDot ) )
                {
                    continue;
                }

                const Surface tapSurface =
                    fetchGbufferSurface_NoAlbedoViewDir_Prev( getCheckerboardPix( tapSurfPix ) );

                if ( !q2GiSurfaceMatches( tapSurface, surf, isSplitSurface ) )
                {
                    continue;
                }

                ShRestirGiPairwiseInput inp = (ShRestirGiPairwiseInput)0;
                inp.source = tapReservoir;
                inp.maxSourceSamples = 3u;
                inp.jacobian = q2GiShiftJacobian(
                    surf.position, tapSurface.position, tapReservoir, inp.shiftedDir, inp.shiftedDist );
                inp.targetAtNewPixel = ( inp.jacobian > 0.0 )
                    ? q2GiSurfaceTarget( surf, tapReservoir.radiance.xyz, inp.shiftedDir )
                    : 0.0;
                float3 invDir;
                float  invDist;
                inp.canonicalJacobianToSource = q2GiShiftJacobian(
                    tapSurface.position, surf.position, current, invDir, invDist );
                inp.canonicalTargetAtSource = ( inp.canonicalJacobianToSource > 0.0 )
                    ? q2GiSurfaceTarget( tapSurface, current.radiance.xyz, invDir )
                    : 0.0;

                neighbors[1u + tap] = inp;
                neighborValid[1u + tap] = true;
                totalNeighborSamples += min( tapReservoir.sampleCount, 3u );
            }

            if ( totalNeighborSamples > 0u )
            {
                ShRestirGiPairwiseContext pw = q2GiPairwiseBegin( current, totalNeighborSamples );
                if ( neighborValid[0] && q2GiMergeShifted( pw, neighbors[0], rnd16( seed, 901u ) ) )
                {
                    selectedTemporal = true;
                    selectedSpatial = false;
                }
                if ( neighborValid[1] && q2GiMergeShifted( pw, neighbors[1], rnd16( seed, 910u ) ) )
                {
                    selectedSpatial = true;
                    selectedTemporal = false;
                }
                if ( neighborValid[2] && q2GiMergeShifted( pw, neighbors[2], rnd16( seed, 911u ) ) )
                {
                    selectedSpatial = true;
                    selectedTemporal = false;
                }
                if ( q2GiPairwiseFinalize( pw, current, rnd16( seed, 912u ) ) )
                {
                    selectedTemporal = false;
                    selectedSpatial = false;
                }
                reservoir = pw.reservoir;
            }

            q2GiClampSamples( reservoir, 16u );

            const bool selectedHistory = q2GiUsable( reservoir ) && ( selectedTemporal || selectedSpatial );

            if ( selectedHistory )
            {
                const float3 dir = reservoir.direction.xyz;
                const float  distanceToHit = reservoir.direction.w;
                const float3 expected = surf.position + dir * distanceToHit;
                const bool movedReceiver = historyValid && length( surf.position - historySurface.position ) > 0.04;
                const bool isSkySample = distanceToHit >= globalUniform.rayLength * 0.5;

                if ( isSkySample )
                {
                    const bool clusterBlocksSky = surf.cluster > 0u && !q2ClusterSeesSky( surf.cluster );
                    float3 skyVis = clusterBlocksSky ? (float3)0.0 : (float3)1.0;
                    if ( !clusterBlocksSky && ( selectedSpatial || movedReceiver ) )
                    {
                        skyVis = traceSkyVisibility( surf, dir );
                        rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );
                    }

                    if ( getLuminance( skyVis ) > 0.0 )
                    {
                        giHitPos = expected;
                        giHitRadiance = reservoir.radiance.xyz * skyVis;
                    }
                    else
                    {
                        reservoir.weightSum = 0.0;
                        reservoir.selectedTarget = 0.0;
                        giHitRadiance = (float3)0.0;
                    }
                }
                else if ( selectedSpatial || movedReceiver )
                {
                    const float shadowStartBias = min( 1e-3, distanceToHit * 0.25 );
                    const float shadowEndBias = min( max( 0.02, 0.01 * distanceToHit ), distanceToHit * 0.5 );
                    const float3 shadowStart = surf.position + surf.normalGeom * shadowStartBias;
                    const float3 shadowEnd = expected - dir * shadowEndBias;
                    const float3 shadowVis = traceShadowRay( surf.instCustomIndex, shadowStart, shadowEnd, false );
                    rayStatsAdd( RAY_STATS_CATEGORY_SHADOW_INDIRECT, 1 );

                    if ( getLuminance( shadowVis ) > 0.0 )
                    {
                        giHitPos = expected;
                        giHitRadiance = reservoir.radiance.xyz * shadowVis;
                    }
                    else
                    {
                        reservoir.weightSum = 0.0;
                        reservoir.selectedTarget = 0.0;
                        giHitRadiance = (float3)0.0;
                    }
                }
                else
                {
                    giHitPos = expected;
                    giHitRadiance = reservoir.radiance.xyz;
                }
            }
        }

        const float giDiffuseWeight = min( q2GiWeight( reservoir ), 6.0 );
        if ( giDiffuseWeight > 0.0 )
        {
            float3 finalGiRadiance = giHitRadiance;
            if ( reservoir.direction.w >= globalUniform.rayLength * 0.5 )
            {
                finalGiRadiance *= q2SkyNeeBsdfWeight( surf, safeNormalize( giHitPos - surf.position ) );
            }
            float3 giDiffuse, giUnusedSpec;
            q2ShadeIndirect( surf, giHitPos, finalGiRadiance, (float3)0.0, giDiffuseWeight, giDiffuse, giUnusedSpec );
            diffuse = giDiffuse;
        }
        q2GiUpdateReceiver( reservoir, surf.normalGeom, globalUniform.frameId );
        giReservoirs[currentSlot * stride + q2GiPixelIndex( regularPix )] = reservoir;
    }

    {
        const float3 direct = texelFetchUnfilteredSpecular( pix );
        const float3 rawDemodIndir = demodulateSpecular( specular, surf.specularColor );
        const float3 demodIndir = ( globalUniform.antiFireflyEnabled != 0u )
            ? q2RegularizeDemodulatedSpecular( rawDemodIndir, surf.roughness )
            : min( max( rawDemodIndir, (float3)0.0 ), (float3)32768.0 );
        const float indirLum = getLuminance( demodIndir );
        const float4 prevViewDir = framebufViewDirection.Load( pix );
        if ( ( indirLum > 1e-5 && ( prevViewDir.w < 0.0 || getLuminance( direct ) < indirLum ) ) ||
             ( surf.roughness <= 0.025 && prevViewDir.w < 0.0 ) )
        {
            const float hitDist = firstHitMoved ? 0.0 : clamp( length( hitPos - surf.position ), 0.0, Q2_MAX_VIEW_DIR_HIT_DIST );
            framebufViewDirection[pix] = float4( -surf.toViewerDir, hitDist );
        }

        const float tracedTag = float( globalUniform.frameId & 1u ) + 1.0;
        framebufUnfilteredIndirectSpecular[pix] = float4( demodIndir, tracedTag );
    }

    {
        SH sh = irradianceToSH( diffuse, safeNormalize( giHitPos - surf.position ) );
        float3 skyNeeDir;
        const float3 skyNeeColor = q2SkyNee( surf, seed, skyNeeDir );
        accumulateSH( sh, irradianceToSH( skyNeeColor, skyNeeDir ), 1.0 );

        if ( indirDbg( INDIR_DBG_SANITY ) )
        {
            sh = irradianceToSH( float3( 10.0, 0.0, 0.0 ), surf.normal );
        }

        imageStoreUnfilteredIndirectSH( pix, sh );
    }
}
