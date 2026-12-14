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

static const float CLOUD_EXTINCTION = 9.5;
static const float CLOUD_VIEW_EXTINCTION_MUL = 3.0;
static const float CLOUD_TRANSMITTANCE_CUTOFF = 0.004;
static const float CLOUD_LIGHT_CONE = 0.15;
static const int   CLOUD_SUN_STEPS_MAX = 64;
static const int   CLOUD_SHADOW_STEPS = 24;
static const float CLOUD_SEQUENCE_STEP = 0.6180339887;
static const float2 CLOUD_SUN_SAMPLE_PHASES[CLOUD_SUN_STEPS_MAX] =
{
    float2(0.36237489f, 0.932032424f),
    float2(-0.896782822f, -0.442470982f),
    float2(0.960144597f, -0.279503761f),
    float2(-0.519178667f, 0.854665731f),
    float2(-0.194492214f, -0.980904062f),
    float2(0.806003679f, 0.591910525f),
    float2(-0.994151843f, 0.107991263f),
    float2(0.66010958f, -0.751169317f),
    float2(0.0206633226f, 0.999786491f),
    float2(-0.690582562f, -0.723253569f),
    float2(0.997764855f, 0.0668228555f),
    float2(-0.780858942f, 0.624707381f),
    float2(0.15379731f, -0.988102418f),
    float2(0.554048243f, 0.832484561f),
    float2(-0.970873172f, -0.239593996f),
    float2(0.877735081f, -0.479146248f),
    float2(-0.323555892f, 0.94620906f),
    float2(-0.400574991f, -0.916263978f),
    float2(0.914298955f, 0.405040023f),
    float2(-0.947776199f, 0.318936163f),
    float2(0.483422391f, -0.875387224f),
    float2(0.234854948f, 0.972030428f),
    float2(-0.829771849f, -0.558102749f),
    float2(0.988840928f, -0.148975232f),
    float2(-0.628509202f, 0.777802149f),
    float2(-0.0619546771f, -0.998078964f),
    float2(0.719876104f, 0.694102583f),
    float2(-0.999673793f, -0.0255403221f),
    float2(0.754380583f, -0.656437306f),
    float2(-0.112839736f, 0.993613201f),
    float2(-0.587971564f, -0.808881598f),
    float2(0.979943601f, 0.199275032f),
    float2(-0.857188264f, 0.515003185f),
    float2(0.284184296f, -0.958769673f),
    float2(0.438090953f, 0.898930652f),
    float2(-0.930253565f, -0.3669173f),
    float2(0.933789102f, -0.357823856f),
    float2(-0.446840481f, 0.894613651f),
    float2(-0.274816574f, -0.961496672f),
    float2(0.852122859f, 0.523341794f),
    float2(-0.981841179f, 0.189704769f),
    float2(0.595835399f, -0.803106579f),
    float2(0.10314022f, 0.994666826f),
    float2(-0.747940175f, -0.663766145f),
    float2(0.999875396f, -0.0157858314f),
    float2(-0.726613823f, 0.687046106f),
    float2(0.0716894436f, -0.997427002f),
    float2(0.620890694f, 0.783897153f),
    float2(-0.987340393f, -0.158615727f),
    float2(0.835177462f, -0.549980552f),
    float2(-0.244327343f, 0.969692812f),
    float2(-0.474858703f, -0.88006205f),
    float2(0.944619402f, 0.328167921f),
    float2(-0.918207195f, 0.396100426f),
    float2(0.409495416f, -0.912312175f),
    float2(0.314308844f, 0.949320784f),
    float2(-0.873018535f, -0.487687028f),
    float2(0.973164552f, -0.23011031f),
    float2(-0.562143973f, 0.82703939f),
    float2(-0.14414961f, -0.989555905f),
    float2(0.774726846f, 0.632296065f),
    float2(-0.99836932f, 0.0570850243f),
    float2(0.697606086f, -0.716481506f),
    float2(-0.0304167138f, 0.999537305f),
};

struct CloudLayer
{
    float  altitude;
    float  thickness;
    float  coverage;       // 0 = clear sky, 1 = full overcast
    float  density;
    float  detail;
    float  time;
    float  speed;
    float  scale;          // horizontal macro scale (default 1.0)
    float  cloudType;      // 0 stratus .. 0.5 cumulus .. 1 towering (default 0.55)
    float  silverLining;   // sun/moon rim forward scatter (default 1.0)
    float  softness;       // 0 crisp sculptural .. 1 velvety soft (default 0.35)
    float2 wind;
    float  refScale;
    float  weatherInvScale;
    float  shapeFreqXY;
    float  shapeFreqZ;
    float  detailFreq;
    float  planetRadius;
};

void cloudApplyShapeParams(inout CloudLayer layer, float4 cloudShape)
{
    if (cloudShape.x > 0.0)
    {
        layer.scale = clamp(cloudShape.x, 0.20, 5.0);
        layer.cloudType = clamp(cloudShape.y, 0.0, 1.0);
        layer.silverLining = clamp(cloudShape.z, 0.0, 2.5);
        layer.softness = clamp(cloudShape.w, 0.0, 1.0);
    }
    else
    {
        layer.scale = 1.0;
        layer.cloudType = 0.55;
        layer.silverLining = 1.0;
        layer.softness = 0.45;
    }
}

void cloudPrepareLayer(inout CloudLayer layer)
{
    layer.wind = float2(layer.time * layer.speed * 0.75, layer.time * layer.speed * 0.30);
    // Keep horizontal cloud scales anchored to the thicker of altitude and 0.75 * thickness
    // so low-altitude thick layers do not collapse into narrow vertical streaks.
    layer.refScale = max(max(layer.altitude, layer.thickness * 0.75), 0.025);
    float sc = max(layer.scale, 0.20);
    layer.weatherInvScale = 1.0 / (layer.refScale * 7.5 * sc);
    // Keep 3D shape and detail frequencies decoupled from thickness so increasing thickness grows
    // taller cumulus towers with crisp edge clubs rather than stretching a zoomed noise texture.
    layer.shapeFreqXY = 1.0 / (layer.refScale * 1.25 * sc);
    layer.shapeFreqZ = layer.shapeFreqXY * 1.25;
    layer.detailFreq = 1.0 / (layer.refScale * 0.24 * pow(sc, 0.45));
    layer.planetRadius = layer.refScale * 1000.0;
}

void cloudSunSampleBasis(float3 sunDir, float stepSize,
                         out float3 tangent, out float3 bitangent, out float sampleStep)
{
    float3 helper = abs(sunDir.z) < 0.99 ? float3(0.0, 0.0, 1.0) : float3(1.0, 0.0, 0.0);
    tangent = normalize(cross(helper, sunDir));
    bitangent = cross(sunDir, tangent);
    sampleStep = max(stepSize, 2.5e-5);
}

float3 cloudSunSample(float3 p, float3 sunDir, float dist,
                      float3 tangent, float3 bitangent, float sampleStep,
                      int sampleIndex)
{
    float2 phase;
    if (sampleStep > 2.5e-5)
    {
        phase = CLOUD_SUN_SAMPLE_PHASES[clamp(sampleIndex, 0, CLOUD_SUN_STEPS_MAX - 1)];
    }
    else
    {
        float angle = dist / sampleStep * 2.39996323;
        phase = float2(cos(angle), sin(angle));
    }

    float radius = CLOUD_LIGHT_CONE * dist * 0.5;

    return p + sunDir * dist + (phase.x * tangent + phase.y * bitangent) * radius;
}

float cloudMarchSeed(int2 texel, int face)
{
    float2 p = float2(texel) + float2(float(face) * 17.0, float(face) * 31.0);
    return frac(52.9829189 * frac(dot(p, float2(0.06711056, 0.00583715))));
}

float cloudBayer2x2(int2 texel)
{
    static const float OFFSETS[4] = { 0.125, 0.625, 0.875, 0.375 };
    return OFFSETS[(texel.x & 1) + ((texel.y & 1) << 1)];
}

float cloudRemap(float val, float low, float high, float newLow, float newHigh)
{
    return newLow + saturate((val - low) / max(high - low, 1.0e-4)) * (newHigh - newLow);
}

void cloudShellInterval(CloudLayer layer, float3 dir, out float tIn, out float tOut)
{
    float R = layer.planetRadius;
    float b = R * max(dir.z, 0.0);
    float kBot = layer.altitude * (2.0 * R + layer.altitude);
    float kTop = (layer.altitude + layer.thickness) * (2.0 * R + layer.altitude + layer.thickness);

    tIn = kBot / max(b + sqrt(b * b + kBot), 1.0e-5);
    float tTop = kTop / max(b + sqrt(b * b + kTop), 1.0e-5);
    tOut = min(tTop, tIn + max(layer.thickness * 8.5, layer.refScale * 9.0));
}

void cloudShellHeightAndAlt(CloudLayer layer, float3 pLocal, out float outH, out float outAlt)
{
    float R = layer.planetRadius;
    float r = length(float3(pLocal.x, pLocal.y, R + pLocal.z));
    outAlt = (dot(pLocal, pLocal) + 2.0 * R * pLocal.z) / max(r + R, 1.0e-4);
    outH = (outAlt - layer.altitude) / max(layer.thickness, 0.025);
}

void cloudSampleWeather(CloudLayer layer, float2 posXY,
                        Texture2D<float4> weatherTex, SamplerState noiseSampler,
                        out float outLocalCov, out float outLocalType, out float2 outCurl)
{
    if (layer.coverage <= 1.0e-3)
    {
        outLocalCov = 0.0;
        outLocalType = layer.cloudType;
        outCurl = float2(0.0, 0.0);
        return;
    }

    float2 wPos = (posXY + layer.wind) * layer.weatherInvScale;
    float2 wRot = float2(wPos.x * 0.96 + wPos.y * 0.28, wPos.y * 0.96 - wPos.x * 0.28);
    float4 w = weatherTex.SampleLevel(noiseSampler, wRot, 0.0);

    float macroSignal = saturate(w.r * 0.78 + w.g * 0.22);
    float threshLow = lerp(0.95, 0.00, clamp(layer.coverage, 0.0, 1.0));
    float transW = lerp(0.18, 0.36, layer.coverage);
    float plateau = smoothstep(threshLow, min(threshLow + transW, 1.04), macroSignal);
    outLocalCov = saturate(lerp(plateau, 1.0, smoothstep(0.84, 1.0, layer.coverage)));
    outLocalType = saturate(lerp(w.g, layer.cloudType, 0.65));
    outCurl = w.ba * 2.0 - 1.0;
}

float cloudHeightGradient(float h, float localType, float softness)
{
    float baseGrad = smoothstep(0.0, lerp(0.06, 0.14, softness), h);
    float topStart = lerp(0.22, 0.64, localType);
    float topEnd = lerp(0.45, 0.98, localType);
    return baseGrad * (1.0 - smoothstep(topStart, topEnd, h));
}

float cloudFinalizeDensity(float shapedD, float h, float softness)
{
    if (shapedD <= 1.0e-4)
    {
        return 0.0;
    }
    float softExp = lerp(0.85, 2.10, softness);
    float vertDensity = lerp(0.48, 1.15, smoothstep(0.0, 0.42, h));
    return pow(saturate(shapedD), softExp) * vertDensity;
}

void cloudDensityCoarseParts3D(CloudLayer layer, float3 pSample, float h,
                               Texture3D<float4> shapeTex, Texture2D<float4> weatherTex,
                               SamplerState noiseSampler,
                               out float outBaseD, out float outLocalType, out float2 outCurl)
{
    outBaseD = 0.0;
    outLocalType = layer.cloudType;
    outCurl = float2(0.0, 0.0);

    if (h <= 0.0 || h >= 1.0 || layer.coverage <= 1.0e-3)
    {
        return;
    }

    float localCov = 0.0;
    cloudSampleWeather(layer, pSample.xy, weatherTex, noiseSampler, localCov, outLocalType, outCurl);
    if (localCov <= 1.0e-4)
    {
        return;
    }

    float heightGrad = cloudHeightGradient(h, outLocalType, layer.softness);
    if (heightGrad <= 1.0e-4)
    {
        return;
    }

    const float2 windDir = float2(0.9284767, 0.3713907);
    float2 horiz = pSample.xy + layer.wind +
                   outCurl * (h * layer.refScale * 0.24) +
                   windDir * (h * min(layer.thickness, layer.refScale * 1.5) * 0.14);
    // Rotate horizontally by (0.8, 0.6) so periodic LUT seams never align with cardinal axes.
    float2 rotXY = float2(horiz.x * 0.8 + horiz.y * 0.6, horiz.y * 0.8 - horiz.x * 0.6);
    float3 shapeUVW = float3(rotXY * layer.shapeFreqXY, (pSample.z - layer.altitude) * layer.shapeFreqZ);

    float4 sn = shapeTex.SampleLevel(noiseSampler, shapeUVW, 0.0);
    float lowFreqWorley = dot(sn.gba, float3(0.55, 0.30, 0.15));
    float perlinWorley = cloudRemap(sn.r, 0.10, 0.78, 0.0, 1.0);
    float baseShape = saturate(lerp(perlinWorley, lowFreqWorley, 0.38));

    float towerShape = cloudRemap(baseShape * (0.55 + 0.45 * localCov), 0.18, 0.90, 0.0, 1.0);
    float shaped = heightGrad * towerShape;
    float overcastFill = smoothstep(0.84, 1.0, layer.coverage);
    shaped = lerp(shaped, max(shaped, heightGrad * 0.78), overcastFill);
    float perimeterErode = (1.0 - localCov) * 0.56;
    outBaseD = cloudRemap(shaped, perimeterErode, 1.0, 0.0, 1.0) * smoothstep(0.0, 0.24, localCov);
}

float cloudApplyDetail3D(CloudLayer layer, float3 pSample, float h, float baseD, float2 curl,
                         Texture3D<float4> detailTex, SamplerState noiseSampler)
{
    if (baseD <= 1.0e-4 || h <= 0.0 || h >= 1.0)
    {
        return 0.0;
    }

    float2 detXY = pSample.xy + layer.wind + curl * (h * layer.refScale * 0.36);
    float3 detUVW = float3(detXY * layer.detailFreq, (pSample.z - layer.altitude) * layer.detailFreq * 1.15);
    float detailFbm = detailTex.SampleLevel(noiseSampler, detUVW, 0.0).a;
    float billow = 1.0 - detailFbm;
    float wispy = lerp(detailFbm, billow, smoothstep(0.05, 0.25, h));

    float coreProtect = lerp(1.0, 0.32, saturate(baseD * 1.25));
    float erosion = wispy * layer.detail * 0.62 * coreProtect;
    float eroded = cloudRemap(baseD, erosion, 1.0, 0.0, 1.0);
    float puffCrease = lerp(0.84, 1.16, smoothstep(0.15, 0.85, billow) * saturate(layer.detail * 1.5));
    return cloudFinalizeDensity(eroded * puffCrease, h, layer.softness);
}

float cloudDensity3D(CloudLayer layer, float3 pSample, float h, bool detail,
                     Texture3D<float4> shapeTex, Texture3D<float4> detailTex,
                     Texture2D<float4> weatherTex, SamplerState noiseSampler)
{
    float baseD;
    float localType;
    float2 curl;
    cloudDensityCoarseParts3D(layer, pSample, h, shapeTex, weatherTex, noiseSampler, baseD, localType, curl);
    if (baseD <= 1.0e-4)
    {
        return 0.0;
    }

    if (detail)
    {
        return cloudApplyDetail3D(layer, pSample, h, baseD, curl, detailTex, noiseSampler);
    }

    return cloudFinalizeDensity(baseD, h, layer.softness);
}

float cloudOpticalDepth(CloudLayer layer, float column)
{
    return column * layer.density * CLOUD_EXTINCTION / layer.thickness;
}

float cloudViewOpticalDepth(CloudLayer layer, float column)
{
    return cloudOpticalDepth(layer, column) * CLOUD_VIEW_EXTINCTION_MUL;
}

float cloudFinalizeTransmittance(float rawTransmittance)
{
    return saturate((rawTransmittance - CLOUD_TRANSMITTANCE_CUTOFF) / (1.0 - CLOUD_TRANSMITTANCE_CUTOFF));
}

float cloudLineOfSightTransmittance3D(CloudLayer layer, float3 origin, float3 dir,
                                      Texture3D<float4> shapeTex, Texture3D<float4> detailTex,
                                      Texture2D<float4> weatherTex, SamplerState noiseSampler)
{
    if (dir.z <= 1.5e-3 || layer.coverage <= 1.0e-3 || layer.density <= 0.0)
    {
        return 1.0;
    }

    float tIn;
    float tOut;
    cloudShellInterval(layer, dir, tIn, tOut);
    const int DISC_STEPS = 28;
    const float GROWTH = 1.045;
    float span = (pow(GROWTH, (float)DISC_STEPS) - 1.0) / (GROWTH - 1.0);
    float step = (tOut - tIn) / span;
    float t = tIn;
    float tau = 0.0;

    for (int i = 0; i < DISC_STEPS; i++)
    {
        float ts = t + step * 0.5;
        float3 pLocal = dir * ts;
        float h;
        float sampleAlt;
        cloudShellHeightAndAlt(layer, pLocal, h, sampleAlt);
        float3 pSample = float3(pLocal.x + origin.x, pLocal.y + origin.y, sampleAlt);
        float d = cloudDensity3D(layer, pSample, h, true, shapeTex, detailTex, weatherTex, noiseSampler);
        if (d > 1.0e-3)
        {
            tau += cloudViewOpticalDepth(layer, d) * step;
            if (tau > 10.0)
            {
                return 0.0;
            }
        }
        t += step;
        step *= GROWTH;
    }

    return cloudFinalizeTransmittance(exp(-tau));
}

// High-altitude planar ice-crystal cirrus layer evaluated with 3D LUT domain-warped wisps.
float4 evalCirrusCloudLayer(float3 dir,
                            float2 anchorXY,
                            float timeSeconds,
                            float windSpeed,
                            float altitudeMeters,
                            float coverage,
                            float density,
                            float3 sunDir,
                            float3 sunLightColor,
                            float3 moonDir,
                            float3 moonLightColor,
                            float3 ambientSkyColor,
                            Texture3D<float4> shapeTex,
                            SamplerState noiseSampler)
{
    if (dir.z <= 0.025 || density <= 0.0 || coverage >= 0.999)
    {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float horizonFade = smoothstep(0.025, 0.14, dir.z);
    float alt = max(altitudeMeters, 50.0);
    float dist = min(alt / dir.z, alt * 14.0);
    float2 worldXY = anchorXY + dir.xy * dist;
    float2 wind = float2(0.75, 0.30) * (timeSeconds * windSpeed);
    float invScale = 1.0 / max(alt * 1.4, 1.0);

    float2 p = (worldXY + wind) * invScale;
    float2 windDir = float2(0.89442719, 0.44721360);
    float2 crossDir = float2(-windDir.y, windDir.x);
    float along = dot(p, windDir);
    float across = dot(p, crossDir);

    float macroPatch = shapeTex.SampleLevel(noiseSampler, float3(along * 0.16, across * 0.22, 0.13), 0.0).r;
    float shearWarp = shapeTex.SampleLevel(noiseSampler, float3(along * 0.28 + 0.31, across * 0.34 + 0.17, 0.47), 0.0).r - 0.5;
    float hookedAcross = across + shearWarp * 0.55 + (macroPatch - 0.5) * 0.35;

    float streak1 = shapeTex.SampleLevel(noiseSampler, float3(along * 0.24, hookedAcross * 1.35, 0.29), 0.0).r;
    float streak2 = shapeTex.SampleLevel(noiseSampler, float3(along * 0.52 + 0.19, hookedAcross * 2.85 + streak1 * 0.22, 0.63), 0.0).r;
    float streak3 = shapeTex.SampleLevel(noiseSampler, float3(along * 1.05 + 0.41, hookedAcross * 5.20 - streak2 * 0.18, 0.83), 0.0).r;

    float wisp = streak1 * 0.50 + streak2 * 0.32 + streak3 * 0.18;
    float wispNorm = saturate((wisp - 0.12) / 0.52);
    float patchMask = smoothstep(0.16, 0.52, macroPatch);
    float wispField = saturate(wispNorm * (0.45 + 0.60 * patchMask));

    float thresh = lerp(0.22, 0.74, clamp(coverage, 0.0, 0.99));
    float alphaBase = smoothstep(thresh, min(thresh + 0.24, 0.995), wispField);
    alphaBase = alphaBase * alphaBase * (3.0 - 2.0 * alphaBase);
    float cirrusAlpha = saturate(alphaBase * clamp(density, 0.0, 4.0) * horizonFade);
    if (cirrusAlpha <= 1.0e-4)
    {
        return float4(0.0, 0.0, 0.0, 1.0);
    }

    float muSun = dot(dir, sunDir);
    float forwardScatter = pow(saturate(muSun * 0.5 + 0.5), 4.0) * 0.85 + 0.28;
    float muMoon = dot(dir, moonDir);
    float moonScatter = pow(saturate(muMoon * 0.5 + 0.5), 3.0) * 0.45 + 0.25;

    float3 scatterColor =
        sunLightColor * forwardScatter +
        moonLightColor * moonScatter +
        ambientSkyColor * 0.55;

    return float4(scatterColor * cirrusAlpha, 1.0 - cirrusAlpha);
}
