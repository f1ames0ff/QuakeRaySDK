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

#ifndef LIQUID_OPTICS_HLSLI_
#define LIQUID_OPTICS_HLSLI_

// Keep these in sync with QrSurfaceStainKind.
#define LIQUID_KIND_WATER 3u
#define LIQUID_KIND_BLOOD 1u
#define LIQUID_KIND_ACID  2u
#define LIQUID_KIND_LAVA  4u

// Per-particle optics carried through the fluid field:
//   x = resolved liquid kind
//   y = diffuse scattering strength
//   z = dielectric F0
//   w = emissive gain (lava)
uint liquidResolveKind(uint kind, float3 tint)
{
    if (kind == LIQUID_KIND_WATER || kind == LIQUID_KIND_BLOOD ||
        kind == LIQUID_KIND_ACID || kind == LIQUID_KIND_LAVA)
    {
        return kind;
    }

    const float3 c = saturate(tint);
    const float maxC = max(c.r, max(c.g, c.b));
    const float minC = min(c.r, min(c.g, c.b));
    const float luma = dot(c, float3(0.2126, 0.7152, 0.0722));

    // Water-tinted presets are bright and desaturated; acid and lava have a strong
    // channel split, blood is dark red.
    if ((maxC - minC) < 0.34 && luma > 0.42)
    {
        return LIQUID_KIND_WATER;
    }
    if (c.g > c.r * 1.35 && c.g > c.b * 1.35)
    {
        return LIQUID_KIND_ACID;
    }
    if (c.r > c.g * 2.20 && c.g > c.b * 1.50)
    {
        return LIQUID_KIND_LAVA;
    }
    return LIQUID_KIND_BLOOD;
}

float4 liquidOpticsForKind(uint kind, float3 tint)
{
    const uint resolved = liquidResolveKind(kind, tint);
    if (resolved == LIQUID_KIND_ACID)
    {
        return float4(float(resolved), 0.040, 0.030, 0.0);
    }
    if (resolved == LIQUID_KIND_LAVA)
    {
        return float4(float(resolved), 0.350, 0.050, 1.0);
    }
    if (resolved == LIQUID_KIND_BLOOD)
    {
        return float4(float(resolved), 0.160, 0.040, 0.0);
    }
    return float4(float(LIQUID_KIND_WATER), 0.012, 0.020, 0.0);
}

// Absorption coefficients in inverse metres. Water is nearly clear; blood keeps the
// strong green/blue absorption that produced the dark venous body; lava magma is
// opaque so background wall lighting and shadows never bleed through droplets.
float3 liquidSigmaForKind(uint kind)
{
    if (kind == LIQUID_KIND_BLOOD)
    {
        return float3(1.60, 26.0, 40.0);
    }
    if (kind == LIQUID_KIND_ACID)
    {
        return float3(0.45, 0.05, 0.55);
    }
    if (kind == LIQUID_KIND_LAVA)
    {
        return float3(7.5, 9.0, 11.0);
    }
    return float3(0.10, 0.22, 0.32);
}

// Shared volcanic Quake *lava emission in screen-emission units
// (scaled identically by emissionMaxScreenColor * emissionBlendStrength in CmPrepareHdr
//  for ground stains and directly in RsGpuFluidResolve for airborne splashes).
float3 liquidLavaScreenEmission(float heat)
{
    const float h = saturate(heat);
    if (h <= 0.003)
    {
        return (float3)0.0;
    }

    const float gRatio = 0.004 + 0.095 * pow(h, 1.65);
    const float bRatio = 0.0002 + 0.0035 * pow(h, 2.30);
    const float intensity = 0.145 * pow(h, 1.15);
    return float3(1.0, gRatio, bRatio) * intensity;
}

#endif // LIQUID_OPTICS_HLSLI_
