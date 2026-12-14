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

#ifndef PROCEDURAL_CELESTIAL_HLSLI
#define PROCEDURAL_CELESTIAL_HLSLI

static const float CELESTIAL_PI = 3.14159265359;

float celestialHash13(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}

float3 celestialHash33(float3 p)
{
    p = frac(p * float3(0.1031, 0.1030, 0.0973));
    p += dot(p, p.yxz + 33.33);
    return frac((p.xxy + p.yxx) * p.zyx);
}

float celestialValueNoise3(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);

    float n000 = celestialHash13(i);
    float n100 = celestialHash13(i + float3(1.0, 0.0, 0.0));
    float n010 = celestialHash13(i + float3(0.0, 1.0, 0.0));
    float n110 = celestialHash13(i + float3(1.0, 1.0, 0.0));
    float n001 = celestialHash13(i + float3(0.0, 0.0, 1.0));
    float n101 = celestialHash13(i + float3(1.0, 0.0, 1.0));
    float n011 = celestialHash13(i + float3(0.0, 1.0, 1.0));
    float n111 = celestialHash13(i + float3(1.0, 1.0, 1.0));

    return lerp(
        lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y),
        lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y),
        f.z);
}

float celestialFbm(float3 p, int octaves)
{
    float v = 0.0;
    float amp = 0.5;
    float norm = 0.0;

    for (int i = 0; i < octaves; i++)
    {
        v += amp * celestialValueNoise3(p);
        norm += amp;
        p = p * 2.03 + float3(1.7, 9.2, 3.9);
        amp *= 0.5;
    }

    return v / max(norm, 1.0e-5);
}

float3 celestialRotateAroundAxis(float3 v, float3 axis, float angle)
{
    float s = sin(angle);
    float c = cos(angle);
    return v * c + cross(axis, v) * s + axis * dot(axis, v) * (1.0 - c);
}

float3 celestialStarTempColor(float t)
{
    float3 hot  = float3(0.66, 0.79, 1.00);
    float3 mid  = float3(0.95, 0.96, 1.00);
    float3 warm = float3(1.00, 0.89, 0.71);
    float3 cool = float3(1.00, 0.67, 0.45);

    if (t < 0.35)
    {
        return lerp(hot, mid, t / 0.35);
    }
    if (t < 0.72)
    {
        return lerp(mid, warm, (t - 0.35) / 0.37);
    }
    return lerp(warm, cool, (t - 0.72) / 0.28);
}

float evalProceduralSunDiscMask(float3 dir, float3 sunDir, float sunAngRad, float sunAmount, float texelFootprint)
{
    if (sunAmount <= 0.0 || sunAngRad <= 0.0)
    {
        return 0.0;
    }

    float edgeWidth = min(sunAngRad * 0.1, max(texelFootprint, 1.0e-6));
    float innerRadius = 2.0 * sin(max(sunAngRad - edgeWidth, 0.0) * 0.5);
    float outerRadius = 2.0 * sin((sunAngRad + edgeWidth) * 0.5);
    float3 discOffset = dir - sunDir;
    return (1.0 - smoothstep(innerRadius * innerRadius, outerRadius * outerRadius,
                             dot(discOffset, discOffset))) * sunAmount;
}

void evalProceduralMoon(float3 dir, float3 moonDir, float moonRadius, float cosMoonBound,
                        float3 moonLitScale, float moonPhase, float3 sunDir, float texelFootprint,
                        out float3 moonRadiance, out float moonDiscMask)
{
    moonRadiance = (float3)0.0;
    moonDiscMask = 0.0;

    if (moonRadius <= 0.0 || moonDir.z <= -0.10 || max(moonLitScale.r, max(moonLitScale.g, moonLitScale.b)) <= 1.0e-5)
    {
        return;
    }

    float mu = dot(dir, moonDir);
    if (mu < cosMoonBound)
    {
        return;
    }

    float moonAbove = smoothstep(-0.025, 0.015, dir.z);
    if (moonAbove <= 0.0)
    {
        return;
    }

    float edgeW = max(1.25 * texelFootprint, moonRadius * 0.025);
    float sinAng = length(cross(dir, moonDir));
    float angDist = atan2(sinAng, max(mu, 1.0e-5));

    float boundAng = acos(clamp(cosMoonBound, -1.0, 1.0));
    float auraInner = min(moonRadius * 1.05, boundAng * 0.65);
    float auraFade = 1.0 - smoothstep(auraInner, max(boundAng, auraInner + 1.0e-4), angDist);
    auraFade *= auraFade;
    float aura = exp(-angDist * angDist / max(moonRadius * moonRadius * 1.45, 1.0e-6)) * 0.022 * auraFade;
    moonRadiance += moonLitScale * (aura * moonAbove);

    if (angDist > moonRadius + edgeW)
    {
        return;
    }

    moonDiscMask = (1.0 - smoothstep(max(moonRadius - edgeW, 0.0), moonRadius + edgeW, angDist)) * moonAbove;
    if (moonDiscMask <= 0.0)
    {
        return;
    }

    float3 helper = abs(moonDir.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    float3 rightM = normalize(cross(helper, moonDir));
    float3 upM    = cross(moonDir, rightM);

    float dx = dot(dir, rightM) / max(moonRadius, 1.0e-5);
    float dy = dot(dir, upM) / max(moonRadius, 1.0e-5);
    float r2 = dx * dx + dy * dy;
    float dz = sqrt(max(0.0, 1.0 - min(r2, 1.0)));

    float3 localN = normalize(float3(dx, dy, dz));
    float3 worldN = normalize(localN.x * rightM + localN.y * upM - localN.z * moonDir);

    float3 lightLocal;
    if (moonPhase < 0.0)
    {
        lightLocal = normalize(float3(dot(sunDir, rightM), dot(sunDir, upM), dot(sunDir, -moonDir)));
    }
    else
    {
        float phaseAngle = (1.0 - clamp(moonPhase, 0.0, 1.0)) * CELESTIAL_PI;
        lightLocal = normalize(float3(sin(phaseAngle), 0.12 * sin(phaseAngle), cos(phaseAngle)));
    }

    float nMacro = celestialFbm(worldN * 3.4 + float3(2.1, -1.3, 0.7), 4);
    float nMicro = celestialFbm(worldN * 16.0 + float3(-4.0, 3.2, 5.1), 2);
    float maria = smoothstep(0.42, 0.62, nMacro);
    float surfaceAlbedo = lerp(0.50, 1.02, maria) * lerp(0.86, 1.06, nMicro);

    float ndl = max(dot(localN, lightLocal), 0.0);
    float ndv = max(localN.z, 0.06);
    float lommel = (ndl / max(ndl + ndv * 0.55, 1.0e-4)) * smoothstep(0.0, 0.06, ndl);
    float litSurface = (0.010 + 0.55 * lommel) * surfaceAlbedo;

    moonRadiance += moonLitScale * (litSurface * moonDiscMask);
}

float3 evalCubeSphereStarTier(float3 rotDir, float gridN, float baseOccupancy, float minSizeRad,
                              float haloRad, float baseGain, float magPower, float densityScale,
                              float twinkleClock, float horizonScintStrength, float texelFootprint)
{
    float occThreshold = clamp(baseOccupancy * densityScale, 0.0, 0.92);
    if (occThreshold <= 0.0001)
    {
        return (float3)0.0;
    }

    float3 ad = abs(rotDir);
    float2 uv;
    float faceId;
    if (ad.x >= ad.y && ad.x >= ad.z)
    {
        uv = rotDir.yz / max(ad.x, 1.0e-5);
        faceId = rotDir.x >= 0.0 ? 0.0 : 1.0;
    }
    else if (ad.y >= ad.x && ad.y >= ad.z)
    {
        uv = rotDir.xz / max(ad.y, 1.0e-5);
        faceId = rotDir.y >= 0.0 ? 2.0 : 3.0;
    }
    else
    {
        uv = rotDir.xy / max(ad.z, 1.0e-5);
        faceId = rotDir.z >= 0.0 ? 4.0 : 5.0;
    }

    // Cube-sphere equal-angle warp maps [-1, 1]^2 to uniform angular cells, preventing single-cell clipping.
    float2 w = atan(uv) * 1.27323954;
    float2 gridPos = clamp((w * 0.5 + 0.5) * gridN, (float2)0.0, (float2)(gridN - 1.0e-4));
    float2 cell = floor(gridPos);

    float3 seedInput = float3(cell, faceId * 19.0 + gridN * 0.73);
    float3 h0 = celestialHash33(seedInput);
    if (h0.x > occThreshold)
    {
        return (float3)0.0;
    }

    float3 h1 = celestialHash33(seedInput + float3(19.19, 7.31, 3.17));
    float2 starCellW = ((cell + 0.24 + 0.52 * h1.xy) / gridN) * 2.0 - 1.0;
    float2 starUV = tan(starCellW * 0.78539816);

    float3 starVec;
    if (faceId < 1.5)
    {
        starVec = float3(faceId < 0.5 ? 1.0 : -1.0, starUV.x, starUV.y);
    }
    else if (faceId < 3.5)
    {
        starVec = float3(starUV.x, faceId < 2.5 ? 1.0 : -1.0, starUV.y);
    }
    else
    {
        starVec = float3(starUV.x, starUV.y, faceId < 4.5 ? 1.0 : -1.0);
    }

    float3 starDir = normalize(starVec);
    float dist = length(rotDir - starDir);

    float magRand = h0.y;
    float idealRad = minSizeRad * lerp(0.72, 1.45, magRand);
    float sizeRad = max(texelFootprint * 0.55, idealRad);
    float aa = max(texelFootprint * 0.48, sizeRad * 0.42);

    if (dist > max(haloRad, sizeRad + aa))
    {
        return (float3)0.0;
    }

    float areaScale = saturate((idealRad * idealRad) / max(sizeRad * sizeRad, 1.0e-12));
    float core = (1.0 - smoothstep(max(sizeRad - aa, 0.0), sizeRad + aa, dist)) * areaScale;
    float halo = haloRad > 0.0
        ? exp(-dist * dist / max(haloRad * haloRad * 0.14, 1.0e-8)) * 0.18 * magRand
        : 0.0;

    float mag = pow(magRand, magPower);
    float scint = 1.0 + horizonScintStrength * 0.18 *
        sin(twinkleClock * (2.1 + 4.3 * h0.z) + h0.x * 91.7);

    return celestialStarTempColor(h0.z) * (baseGain * (0.12 + mag) * (core + halo) * max(scint, 0.4));
}

float evalProceduralStarCloudTransmittance(float cloudTrans)
{
    // Point-source starlight suffers full ballistic extinction and Mie forward-scatter PSF
    // blurring inside clouds, vanishing smoothly once cloud opacity becomes substantial.
    float t = saturate((saturate(cloudTrans) - 0.12) / 0.88);
    return t * t * t;
}

// Maps linear cloud transmittance (0 = opaque cloud, 1 = clear sky) into perceptual
// attenuation for the high-HDR solar disc (~120+ radiance) so cirrus streaks and cumulus
// clouds visibly cover the Sun instead of clipping white under AgX.
float evalProceduralSunCloudTransmittance(float cloudTrans)
{
    float t = saturate((saturate(cloudTrans) - 0.08) / 0.92);
    float t2 = t * t;
    return t2 * t2;
}

float evalProceduralLocalStarVisibility(float3 envRgb, float envAlpha,
                                        float skyColorMultiplier, float starIntensity,
                                        float atmoStarSuppress = 1.0)
{
    if (starIntensity <= 0.002 || envAlpha <= 0.002 || skyColorMultiplier <= 1.0e-5)
    {
        return 0.0;
    }
    float denom = max(skyColorMultiplier * max(envAlpha, 0.15), 1.0e-4);
    float3 unoccludedSky = max(envRgb, (float3)0.0) / denom;
    float localSkyLuma = dot(unoccludedSky, float3(0.2126, 0.7152, 0.0722)) * saturate(atmoStarSuppress);
    if (localSkyLuma >= 0.28)
    {
        return 0.0;
    }
    float twilightCutoff = saturate((0.28 - localSkyLuma) * 25.0);
    return starIntensity * exp(-localSkyLuma * 24.0) * twilightCutoff;
}

float3 evalProceduralStarfield(float3 dir, float starVis, float starDensity,
                               float celestialRot, float twinkleClock, float texelFootprint)
{
    if (starVis <= 0.002 || starDensity <= 0.0 || dir.z <= -0.02)
    {
        return (float3)0.0;
    }

    float horizonFade = smoothstep(-0.015, 0.16, dir.z);
    float vis = starVis * horizonFade;
    if (vis <= 0.002)
    {
        return (float3)0.0;
    }

    float3 axis = normalize(float3(0.32, -0.58, 0.75));
    float3 rotDir = celestialRotateAroundAxis(dir, axis, -celestialRot);
    float horizonScint = saturate(1.15 - dir.z * 1.15);
    float densityScale = clamp(starDensity, 0.0, 4.0);

    float3 stars = evalCubeSphereStarTier(rotDir, 68.0, 0.065, 0.00058, 0.0022, 2.00, 1.8,
                                          densityScale, twinkleClock, horizonScint, texelFootprint);
    stars += evalCubeSphereStarTier(rotDir, 152.0, 0.095, 0.00040, 0.0009, 0.95, 2.6,
                                    densityScale, twinkleClock, horizonScint, texelFootprint);
    stars += evalCubeSphereStarTier(rotDir, 300.0, 0.135, 0.00030, 0.0, 0.45, 3.4,
                                    densityScale, twinkleClock, horizonScint, texelFootprint);

    return stars * vis;
}

float planetHash13(float3 p)
{
    p = frac(p * 0.1031);
    p += dot(p, p.zyx + 31.32);
    return frac((p.x + p.y) * p.z);
}

float planetNoise3(float3 p)
{
    float3 i = floor(p);
    float3 f = frac(p);
    f = f * f * (3.0 - 2.0 * f);

    float n000 = planetHash13(i);
    float n100 = planetHash13(i + float3(1.0, 0.0, 0.0));
    float n010 = planetHash13(i + float3(0.0, 1.0, 0.0));
    float n110 = planetHash13(i + float3(1.0, 1.0, 0.0));
    float n001 = planetHash13(i + float3(0.0, 0.0, 1.0));
    float n101 = planetHash13(i + float3(1.0, 0.0, 1.0));
    float n011 = planetHash13(i + float3(0.0, 1.0, 1.0));
    float n111 = planetHash13(i + float3(1.0, 1.0, 1.0));

    return lerp(
        lerp(lerp(n000, n100, f.x), lerp(n010, n110, f.x), f.y),
        lerp(lerp(n001, n101, f.x), lerp(n011, n111, f.x), f.y),
        f.z);
}

float planetFbm3(float3 p, int octaves)
{
    float sum = 0.0;
    float amp = 0.5;
    float norm = 0.0;
    for (int i = 0; i < octaves; i++)
    {
        sum += amp * planetNoise3(p);
        norm += amp;
        p = p * 2.09 + float3(5.3, 11.7, 3.1);
        amp *= 0.5;
    }
    return sum / max(norm, 1.0e-4);
}

float planetCraters(float3 p, float seedOffset)
{
    float3 q = p * 5.5 + seedOffset;
    float3 baseCell = floor(q);
    float3 f = frac(q);
    float minD = 4.0;
    for (int dz = -1; dz <= 1; dz++)
    {
        for (int dy = -1; dy <= 1; dy++)
        {
            for (int dx = -1; dx <= 1; dx++)
            {
                float3 cell = baseCell + float3(float(dx), float(dy), float(dz));
                float3 h = celestialHash33(cell + seedOffset * 7.1);
                float3 center = float3(float(dx), float(dy), float(dz)) + 0.2 + 0.6 * h - f;
                float d = length(center) / lerp(0.55, 1.05, h.z);
                minD = min(minD, d);
            }
        }
    }
    float rim = exp(-pow(max(minD - 0.58, 0.0) * 6.5, 2.0)) * 0.35;
    float bowl = (1.0 - smoothstep(0.15, 0.62, minD)) * 0.30;
    return clamp(1.0 + rim - bowl, 0.55, 1.35);
}

float evalPlanetRingPattern(float rNorm, float innerR, float outerR, float aaR)
{
    if (rNorm < innerR - aaR || rNorm > outerR + aaR)
    {
        return 0.0;
    }
    float edgeFade = smoothstep(innerR - aaR, innerR + aaR, rNorm) *
                     (1.0 - smoothstep(outerR - aaR, outerR + aaR, rNorm));
    float tNorm = saturate((rNorm - innerR) / max(outerR - innerR, 1.0e-3));

    // Prominent Cassini-style gap around 0.56..0.64 + narrow outer Encke division.
    float cassini = 1.0 - 0.88 * (smoothstep(0.54, 0.57, tNorm) * (1.0 - smoothstep(0.61, 0.64, tNorm)));
    float encke   = 1.0 - 0.62 * (smoothstep(0.84, 0.855, tNorm) * (1.0 - smoothstep(0.875, 0.89, tNorm)));

    float aaDamp = saturate(1.0 - aaR * 18.0);
    float fineBands = lerp(1.0,
                           0.68 + 0.32 * sin(tNorm * 38.0 + 0.4 * sin(tNorm * 13.0)),
                           aaDamp);
    float broadDensity = lerp(0.55, 1.0, sin(tNorm * 3.14159265)) *
                         (0.80 + 0.20 * cos(tNorm * 11.0));
    return saturate(edgeFade * cassini * encke * fineBands * broadDensity * 0.92);
}

struct PlanetBodyDesc
{
    float3 direction;
    float  angularRadius;
    float3 albedoTint;
    float  seed;
    float3 atmosphereColor;
    float  atmosphereDensity;
    float3 ringNormal;
    float  ringInnerMul;
    float3 ringColor;
    float  ringOuterMul;
    int    surfaceType;
    bool   ringsEnabled;
};

void evalProceduralSinglePlanet(float3 dir,
                                float3 sunDir,
                                PlanetBodyDesc planet,
                                float texelFootprint,
                                out float3 outRadiance,
                                out float outAlpha)
{
    outRadiance = (float3)0.0;
    outAlpha = 0.0;

    float angRad = clamp(planet.angularRadius, 0.0, 0.55);
    if (angRad <= 1.0e-4)
    {
        return;
    }

    float3 C = normalize(planet.direction);
    float boundAng = angRad * (planet.ringsEnabled ? max(planet.ringOuterMul, 1.0) + 0.14 : 1.12) +
                     4.0 * texelFootprint;
    float b = dot(dir, C);
    if (b < cos(min(boundAng, 1.55)))
    {
        return;
    }

    float R = sin(angRad);
    float cosAng = cos(angRad);
    float sinTheta = sqrt(max(1.0 - b * b, 0.0));
    float limbSinWidth = max(texelFootprint * 1.15 * cosAng, 1.0e-5);
    float sphereMask = b > 0.0
        ? (1.0 - smoothstep(max(R - limbSinWidth, 0.0), R + limbSinWidth, sinTheta))
        : 0.0;

    float3 rN = dot(planet.ringNormal, planet.ringNormal) > 1.0e-6
        ? normalize(planet.ringNormal)
        : normalize(float3(0.35, -0.45, 0.82));

    float3 sphereRgb = (float3)0.0;
    float disc = R * R - (1.0 - b * b);
    float tSphere = max(b - sqrt(max(disc, 0.0)), 0.0);

    if (sphereMask > 1.0e-4)
    {
        float3 hitPos = dir * tSphere;
        float3 N = normalize(hitPos - C);

        float3 helper = abs(C.z) < 0.9 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
        float3 pU = normalize(cross(helper, C));
        float3 pV = cross(C, pU);
        float3 localP = float3(dot(N, pU), dot(N, pV), dot(N, C));
        float spinAng = planet.seed * 1.73;
        float2 spun = float2(localP.x * cos(spinAng) - localP.y * sin(spinAng),
                             localP.x * sin(spinAng) + localP.y * cos(spinAng));
        localP.xy = spun;

        float detailFade = saturate(1.0 - texelFootprint * 26.0);
        float seedOff = planet.seed * 3.17;
        float3 albedo = max(planet.albedoTint, (float3)0.04);
        float3 emissive = (float3)0.0;

        float NdotL = dot(N, sunDir);
        if (planet.surfaceType == 0)
        {
            float macro = planetFbm3(localP * 2.8 + seedOff, 4);
            float craters = lerp(1.0, planetCraters(localP, seedOff), detailFade);
            float highland = smoothstep(0.28, 0.76, macro);
            albedo *= lerp(0.52, 1.18, highland) * craters;
            // Subtle bump perturbation on craters/ridges near terminator
            float microSlope = (planetNoise3(localP * 11.0 + seedOff) - 0.5) * 0.22 * detailFade;
            NdotL += microSlope;
        }
        else if (planet.surfaceType == 1)
        {
            float swirl = (planetFbm3(localP * 4.2 + seedOff, 4) - 0.5) * 0.34;
            float bands = 0.5 + 0.5 * sin((localP.z + swirl) * 18.0 + seedOff);
            float jet = 0.5 + 0.5 * cos((localP.z - swirl * 0.7) * 31.0);
            float3 beltTint = lerp(albedo * 0.62, albedo * 1.32 + float3(0.14, 0.09, 0.04), bands);
            beltTint = lerp(beltTint, beltTint * 0.85 + float3(0.06, 0.10, 0.14), jet * 0.35 * detailFade);
            float stormDist = length(localP - normalize(float3(0.55, 0.42, -0.32)));
            float storm = exp(-stormDist * stormDist * 28.0) * detailFade;
            albedo = lerp(beltTint, albedo * 1.45 + float3(0.32, 0.12, 0.05), storm * 0.7);
        }
        else
        {
            float baseNoise = planetFbm3(localP * 3.6 + seedOff, 4);
            float fissureRaw = 1.0 - abs(planetNoise3(localP * 7.5 + float3(baseNoise, -baseNoise, seedOff)) * 2.0 - 1.0);
            float lavaMask = pow(saturate(fissureRaw), 5.5) * detailFade;
            float nightBoost = smoothstep(0.35, -0.35, NdotL);
            albedo = albedo * (0.28 + 0.45 * baseNoise);
            float3 lavaCol = lerp(float3(1.6, 0.24, 0.03), float3(2.8, 0.95, 0.18), pow(lavaMask, 1.5));
            emissive = lavaCol * (lavaMask * lerp(0.45, 1.85, nightBoost));
        }

        float ringShadowOnPlanet = 1.0;
        if (planet.ringsEnabled)
        {
            float sDenom = dot(sunDir, rN);
            if (abs(sDenom) > 1.0e-4)
            {
                float tPlane = dot(C - hitPos, rN) / sDenom;
                if (tPlane > 0.0)
                {
                    float3 pShadow = hitPos + sunDir * tPlane;
                    float rShadow = length(pShadow - C) / R;
                    float rInner = max(planet.ringInnerMul, 1.02);
                    float rOuter = max(planet.ringOuterMul, rInner + 0.08);
                    float rDensity = evalPlanetRingPattern(rShadow, rInner, rOuter, 0.025);
                    ringShadowOnPlanet = 1.0 - rDensity * 0.82;
                }
            }
        }

        float sunWrap = smoothstep(-0.14, 0.18, NdotL);
        float diffuse = max(NdotL, 0.0) * sunWrap * ringShadowOnPlanet;
        float limbFresnel = pow(saturate(1.0 - max(dot(N, -dir), 0.0)), 3.2);
        float atmoTerm = limbFresnel * max(planet.atmosphereDensity, 0.0) *
                         smoothstep(-0.35, 0.45, dot(N, sunDir)) * ringShadowOnPlanet;

        sphereRgb = albedo * (diffuse * 1.35 + 0.018) +
                    planet.atmosphereColor * (atmoTerm * 0.95) +
                    emissive;
    }

    float ringAlpha = 0.0;
    float3 ringRgb = (float3)0.0;
    bool ringInFront = false;
    if (planet.ringsEnabled)
    {
        float denom = dot(dir, rN);
        if (abs(denom) > 1.0e-4)
        {
            float tRing = dot(C, rN) / denom;
            if (tRing > 0.0)
            {
                float3 ringHit = dir * tRing;
                float rNorm = length(ringHit - C) / R;
                float rInner = max(planet.ringInnerMul, 1.02);
                float rOuter = max(planet.ringOuterMul, rInner + 0.08);
                float aaR = clamp(texelFootprint * tRing / (max(abs(denom), 0.12) * R), 0.002, 0.08);
                float pat = evalPlanetRingPattern(rNorm, rInner, rOuter, aaR);
                if (pat > 1.0e-4)
                {
                    float3 toCenter = C - ringHit;
                    float sProj = dot(toCenter, sunDir);
                    float shadow = 1.0;
                    if (sProj > 0.0)
                    {
                        float d2 = max(dot(toCenter, toCenter) - sProj * sProj, 0.0);
                        shadow = smoothstep(R * 0.92, R * 1.06, sqrt(d2));
                    }
                    float scatter = 0.72 + 0.35 * pow(saturate(dot(dir, sunDir)), 3.0);
                    ringRgb = max(planet.ringColor, (float3)0.05) * (shadow * scatter * 1.15);
                    ringAlpha = pat;
                    ringInFront = (disc <= 0.0) || (tRing < tSphere);
                }
            }
        }
    }

    if (ringInFront)
    {
        outRadiance = sphereRgb * (sphereMask * (1.0 - ringAlpha)) + ringRgb * ringAlpha;
        outAlpha = saturate(ringAlpha + sphereMask * (1.0 - ringAlpha));
    }
    else
    {
        float backRingVis = ringAlpha * (1.0 - sphereMask);
        outRadiance = sphereRgb * sphereMask + ringRgb * backRingVis;
        outAlpha = saturate(sphereMask + backRingVis);
    }
}

void evalProceduralPlanetSystem(float3 dir,
                                float3 sunDir,
                                int planetCount,
                                float4 planetDirRadius[4],
                                float4 planetAlbedoSeed[4],
                                float4 planetAtmo[4],
                                float4 planetRingNormalInner[4],
                                float4 planetRingColorOuter[4],
                                float4 planetMeta[4],
                                float texelFootprint,
                                out float3 outRadiance,
                                out float outAlpha)
{
    outRadiance = (float3)0.0;
    outAlpha = 0.0;
    int count = clamp(planetCount, 0, 4);
    if (count <= 0)
    {
        return;
    }

    for (int i = 0; i < count; i++)
    {
        if (planetDirRadius[i].w <= 1.0e-4)
        {
            continue;
        }
        PlanetBodyDesc body;
        body.direction = planetDirRadius[i].xyz;
        body.angularRadius = planetDirRadius[i].w;
        body.albedoTint = planetAlbedoSeed[i].rgb;
        body.seed = planetAlbedoSeed[i].w;
        body.atmosphereColor = planetAtmo[i].rgb;
        body.atmosphereDensity = planetAtmo[i].w;
        body.ringNormal = planetRingNormalInner[i].xyz;
        body.ringInnerMul = planetRingNormalInner[i].w;
        body.ringColor = planetRingColorOuter[i].rgb;
        body.ringOuterMul = planetRingColorOuter[i].w;
        body.surfaceType = int(planetMeta[i].x + 0.5);
        body.ringsEnabled = planetMeta[i].y > 0.5;

        float3 pRad;
        float pAlpha;
        evalProceduralSinglePlanet(dir, sunDir, body, texelFootprint, pRad, pAlpha);
        outRadiance += pRad * (1.0 - outAlpha);
        outAlpha = saturate(outAlpha + pAlpha * (1.0 - outAlpha));
    }
}

#endif
