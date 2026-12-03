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

#ifndef COLOR_COMPOSITING_HLSLI_
#define COLOR_COMPOSITING_HLSLI_

float colorPeak(float3 color)
{
    return max(max(color.r, color.g), color.b);
}

float3 colorLimitPreserveHue(float3 color, float limit)
{
    if (any(isnan(color)) || any(isinf(color)))
    {
        return (float3)0.0;
    }

    color = max(color, (float3)0.0);
    return color * min(1.0, max(limit, 0.0) / max(colorPeak(color), 1e-6));
}

float3 colorDesaturateHighlights(float3 color, float amount)
{
    const float peak = colorPeak(color);
    const float3 white = (float3)max(peak, 0.0);
    return lerp(color, white, saturate(amount));
}

float3 colorHighlightShoulder(float3 color, float kneeStart, float kneeW, float kneeA, float kneeB)
{
    const float peak = colorPeak(color);
    if (peak <= kneeStart)
    {
        return color;
    }

    const float mappedPeak = max((kneeW * peak + kneeA) / max(peak + kneeB, 1e-6), 0.0);
    return color * (mappedPeak / max(peak, 1e-6));
}

float3 colorMapOpticalRadiance(float3 exposedColor, float midScale, float toe)
{
    if (any(isnan(exposedColor)) || any(isinf(exposedColor)))
    {
        return (float3)0.0;
    }

    const float3 clean = max(exposedColor, (float3)0.0);
    const float peak = colorPeak(clean);
    if (peak <= 1e-6)
    {
        return (float3)0.0;
    }

    const float safeMid = max(midScale, 1e-4);
    const float safeToe = max(toe, 0.0);
    const float mappedPeak = (peak * peak) / max(peak * peak + safeMid * peak + safeToe, 1e-6);
    return clean * (mappedPeak / peak);
}

float3 colorComposeScreen(float3 baseColor, float3 opticalLayer)
{
    const float3 base = colorLimitPreserveHue(baseColor, 1.0);
    const float3 layer = colorLimitPreserveHue(opticalLayer, 1.0);
    return base + layer * ((float3)1.0 - base);
}

float3 colorComposeBloom(float3 displayBase, float3 exposedBloom, float bloomStrength)
{
    const float safeStrength = isfinite(bloomStrength) ? max(bloomStrength, 0.0) : 0.0;
    if (safeStrength <= 0.0)
    {
        return colorLimitPreserveHue(displayBase, 1.0);
    }

    const float3 bloomMapped = colorMapOpticalRadiance(exposedBloom, 1.6, 0.45);
    const float3 bloomLayer = colorLimitPreserveHue(bloomMapped * (safeStrength * 2.4), 1.0);
    return colorComposeScreen(displayBase, bloomLayer);
}

float3 colorComposeLensFlare(float3 displayBase, float3 exposedFlare, float flareScale)
{
    const float safeScale = isfinite(flareScale) ? max(flareScale, 0.0) : 0.0;
    if (safeScale <= 0.0)
    {
        return colorLimitPreserveHue(displayBase, 1.0);
    }

    const float3 flareLayer = colorMapOpticalRadiance(exposedFlare * safeScale, 1.15, 0.08);
    return colorComposeScreen(displayBase, flareLayer);
}

float3 colorApplyTint(float3 color, float3 tint, float amount)
{
    return color * lerp((float3)1.0, colorLimitPreserveHue(tint, 1.0), saturate(amount));
}

// Compresses saturated above-limit colors toward white at constant luminance instead
// of scaling all channels equally down (which turns bright lights flat/muddy).
float3 colorCompressGamutToWhite(float3 color, float limit)
{
    if (any(isnan(color)) || any(isinf(color)))
    {
        return (float3)0.0;
    }

    const float safeLimit = isfinite(limit) ? max(limit, 0.0) : 1.0;
    if (safeLimit <= 0.0)
    {
        return (float3)0.0;
    }

    const float3 clean = max(color, (float3)0.0);
    const float peak = colorPeak(clean);
    if (peak <= safeLimit)
    {
        return clean;
    }

    const float luma = dot(clean, float3(0.2126, 0.7152, 0.0722));
    if (luma >= safeLimit)
    {
        return (float3)safeLimit;
    }

    const float satScale = saturate((safeLimit - luma) / max(peak - luma, 1e-6));
    return clamp(lerp((float3)luma, clean, satScale), (float3)0.0, (float3)safeLimit);
}

float3 colorComposeLensFlareHdr(float3 baseColor, float3 exposedFlare, float flareScale, float displayLimit)
{
    const float safeLimit = isfinite(displayLimit) ? max(displayLimit, 1.0) : 1.0;
    const float safeScale = isfinite(flareScale) ? max(flareScale, 0.0) : 0.0;
    const float3 base = colorCompressGamutToWhite(baseColor, safeLimit);
    if (safeScale <= 0.0)
    {
        return base;
    }

    const float3 flareLayer = colorMapOpticalRadiance(exposedFlare * safeScale, 1.15, 0.08) * safeLimit;
    const float3 normBase = saturate(base / safeLimit);
    const float3 normLayer = colorLimitPreserveHue(flareLayer / safeLimit, 1.0);
    return (normBase + normLayer * ((float3)1.0 - normBase)) * safeLimit;
}

#endif
