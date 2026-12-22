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

    // Water-tinted presets are bright or blue-cyan; acid and lava have a strong
    // channel split, blood is dark red.
    if (((maxC - minC) < 0.42 && luma > 0.35) ||
        (c.b >= c.r * 1.05 && c.b >= c.g * 0.95 && luma > 0.18))
    {
        return LIQUID_KIND_WATER;
    }
    if (c.g > c.r * 1.25 && c.g > c.b * 1.25)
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
        return float4(float(resolved), 0.220, 0.040, 0.0);
    }
    return float4(float(LIQUID_KIND_WATER), 0.012, 0.020, 0.0);
}

// Absorption coefficients in inverse metres. Water is nearly clear; blood crushes
// green/blue even in thin airborne droplets for a pure scarlet-crimson body; lava
// magma is opaque so background wall lighting and shadows never bleed through droplets.
float3 liquidSigmaForKind(uint kind)
{
    if (kind == LIQUID_KIND_BLOOD)
    {
        return float3(2.85, 70.0, 85.0);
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

#if defined(DESC_SET_GLOBAL_UNIFORM) && defined(DESC_SET_LIGHT_SOURCES) && defined(Q2_LIGHT_GRID_HLSLI_)

float3 liquidLightCenter(const ShLightEncoded e, out float outRadius)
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

void liquidFindTop2GridLights(const float3 worldPos, const float3 N,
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
        const float3 center = liquidLightCenter(e, r);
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

float liquidEvalDropletSpec(const float3 N, const float3 V, const float3 L, const float roughness)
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
    const float effRough = clamp(roughness, 0.04, 0.35);
    const float a = effRough * effRough;
    const float a2 = a * a;

    const float denom = max(NdotH * NdotH * a2 + sin2H, 1e-12);
    const float ndfSqrt = a / denom;
    const float ndf = (ndfSqrt * ndfSqrt) * 0.318309886;

    const float k = (effRough + 1.0) * (effRough + 1.0) * 0.125;
    const float gV = NdotV / (NdotV * (1.0 - k) + k);
    const float gL = NdotL / (NdotL * (1.0 - k) + k);

    const float brdf = (ndf * gV * gL) / max(4.0 * NdotV * NdotL, 1e-3);
    return min(brdf * NdotL, 6.0);
}

#endif

#endif // LIQUID_OPTICS_HLSLI_
