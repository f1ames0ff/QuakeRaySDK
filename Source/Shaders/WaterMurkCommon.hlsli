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

#ifndef WATER_MURK_COMMON_HLSLI_
#define WATER_MURK_COMMON_HLSLI_

#include "Media.hlsli"
#include "UnderwaterAtmosphere.hlsli"

struct WaterMurkParams_BT
{
    uint4 dims; // x = halfOddW, y = halfH, z = oddW, w = fullH
    uint4 meta; // x = sep, y = historyValid (0/1), z = frameCounter, w = flags
};

uint waterMurkDecodeLiquidMedia(const float4 throughputSample)
{
    if (!(throughputSample.a > 0.5))
    {
        return MEDIA_TYPE_VACUUM;
    }

    const uint media = decodeThroughputSegmentMedia(throughputSample.a, MEDIA_TYPE_VACUUM);
    return (media == MEDIA_TYPE_WATER || media == MEDIA_TYPE_ACID) ? media : MEDIA_TYPE_VACUUM;
}

float3 waterMurkRecoverMediaExt(
    const uint   media,
    const float3 entryT,
    const float3 exitT,
    const float  segLen,
    out float3   outActiveWaterColor)
{
    if (media == MEDIA_TYPE_ACID)
    {
        outActiveWaterColor = globalUniform.waterColorAndDensity.rgb;
        return -log(max(globalUniform.acidColorAndDensity.rgb, (float3)MEDIA_EXTINCTION_MIN_COLOR)) *
            max(1.0, sqrt(max(globalUniform.acidColorAndDensity.a, 0.0)));
    }

    if (segLen > 0.05 &&
        all(isfinite(entryT)) && all(isfinite(exitT)) &&
        min(entryT.x, min(entryT.y, entryT.z)) > 1e-4)
    {
        const float3 ratio = clamp(exitT / entryT, (float3)1e-4, (float3)1.0);
        const float3 ext = max(-log(ratio) / segLen, (float3)0.0);
        outActiveWaterColor = clamp(exp(-ext), (float3)MEDIA_EXTINCTION_MIN_COLOR, (float3)1.0);
        return ext;
    }

    outActiveWaterColor = globalUniform.waterColorAndDensity.rgb;
    return -log(max(outActiveWaterColor, (float3)MEDIA_EXTINCTION_MIN_COLOR));
}

float q2EvalWaterMurkTransmittance(const uint mediaType, const float distMeters)
{
    if ((mediaType != MEDIA_TYPE_WATER && mediaType != MEDIA_TYPE_ACID) ||
        !(distMeters > 0.0) ||
        globalUniform.cameraMediaType == MEDIA_TYPE_WATER ||
        globalUniform.cameraMediaType == MEDIA_TYPE_ACID ||
        globalUniform.debugShowFlags != 0u ||
        (globalUniform.sceneFeatureParams.x & uint(SCENE_FEATURE_HAS_WATER_OR_ACID)) == 0u)
    {
        return 1.0;
    }

    const float murkIntensity = isfinite(globalUniform.transparencyFroxelBlendParams.y)
        ? clamp(globalUniform.transparencyFroxelBlendParams.y, 0.0, 2.0)
        : 0.0;
    const float murkDensity = isfinite(globalUniform.transparencyFroxelBlendParams.z)
        ? clamp(globalUniform.transparencyFroxelBlendParams.z, 0.0, 3.0)
        : 0.0;
    if (!(murkIntensity > 1e-4) || !(murkDensity > 1e-4))
    {
        return 1.0;
    }

    const bool isAcid = (mediaType == MEDIA_TYPE_ACID);
    const float clearStart = isAcid ? 0.15 : 0.35;
    const float clearRamp = isAcid ? 0.55 : 1.15;
    const float maxMarchedDist = isAcid ? 10.0 : 20.0;
    const float effEnd = min(distMeters, maxMarchedDist);
    if (!(effEnd > clearStart + 0.02))
    {
        return 1.0;
    }

    // Exact integral of smoothstep(clearStart, clearStart + clearRamp, s) over [clearStart, effEnd].
    const float d = effEnd - clearStart;
    const float u = saturate(d / clearRamp);
    const float effDist = clearRamp * (u * u * u - 0.5 * u * u * u * u) + max(d - clearRamp, 0.0);
    const float sigma = (isAcid ? 0.17 : 0.078) * murkDensity * saturate(murkIntensity);
    const float rawAlpha = saturate(1.0 - exp(-sigma * effDist));
    const float maxAlpha = isAcid ? 0.72 : 0.58;
    const float murkAlpha = min(rawAlpha, maxAlpha);
    return saturate(1.0 - murkAlpha);
}

#if defined(DESC_SET_LIGHT_SOURCES)
void waterMurkSoftenCone(
    inout float cosInner,
    inout float cosOuter,
    const float depthFrac,
    const float murkSoftness)
{
    const float soft = clamp(murkSoftness, 0.0, 2.0);
    if (!(soft > 1e-4) || !(cosOuter > 0.08))
    {
        return;
    }

    const float angOuter = acos(clamp(cosOuter, -1.0, 1.0));
    const float angInner = acos(clamp(cosInner, -1.0, 1.0));
    const float softOuter = min(angOuter + lerp(0.28, 0.56, saturate(depthFrac)) * soft, 1.50);
    const float targetInner = softOuter * lerp(0.30, 0.15, saturate(soft - 1.0));
    const float softInner = min(lerp(angInner, min(angInner, targetInner), saturate(soft)), max(softOuter - 0.05, 0.0));
    cosInner = cos(softInner);
    cosOuter = cos(softOuter);
}

LightSample waterMurkSampleSoftLight(
    const ShLightEncoded rawLight,
    const float3         evalPos,
    const float2         pointRnd,
    const float2         memberRnd,
    const float          depthFrac,
    const float          murkSoftness,
    out float            outMemberPdf)
{
    const float softAmount = clamp(murkSoftness, 0.0, 2.0);
    const float reachScale = 1.0 + 0.15 * saturate(softAmount);
    ShLightEncoded soft = rawLight;
    float origReach = 0.0;

    if (soft.lightType == LIGHT_TYPE_SPOT)
    {
        waterMurkSoftenCone(soft.data_2.x, soft.data_2.y, depthFrac, softAmount);
    }
    else if (soft.lightType == LIGHT_TYPE_TEXTURED_AREA)
    {
        if (softAmount > 0.05)
        {
            soft.projector = 0.0;
        }
        if (soft.coneCosOuter > 0.08)
        {
            waterMurkSoftenCone(soft.coneCosInner, soft.coneCosOuter, depthFrac, softAmount);
        }
    }
    else if (soft.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        if (softAmount > 0.05)
        {
            soft.data_2.w = 0.0;
        }
        if (soft.coneCosOuter > 0.08)
        {
            waterMurkSoftenCone(soft.coneCosInner, soft.coneCosOuter, depthFrac, softAmount);
        }
        origReach = soft.data_0.z;
        if (origReach > 0.0 && softAmount > 0.05)
        {
            soft.data_0.z = origReach * reachScale;
        }
    }

    LightSample s = sampleLightNee(soft, evalPos, pointRnd, memberRnd, outMemberPdf);
    if (origReach > 0.0 && softAmount > 0.05 && s.dw > 0.0)
    {
        const float d = length(evalPos - s.position);
        s.color *= smoothstep(origReach * reachScale, origReach * (1.0 - 0.35 * saturate(softAmount)), d);
    }
    return s;
}
#endif

#endif
