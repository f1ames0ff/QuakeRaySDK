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

#endif
