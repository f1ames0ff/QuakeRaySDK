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

#ifndef COSMIC_SKY_COMMON_HLSLI
#define COSMIC_SKY_COMMON_HLSLI

static const int COSMIC_SKY_STYLE_NONE          = 0;
static const int COSMIC_SKY_STYLE_MILKY_WAY     = 1;
static const int COSMIC_SKY_STYLE_NEBULA_RIFT   = 2;
static const int COSMIC_SKY_STYLE_ALIEN_VOID    = 3;
static const int COSMIC_SKY_STYLE_DEEP_GALAXIES = 4;

struct CosmicSkyParams_BT
{
    float4 faceBasis[18];              // 6 faces * (right, up, forward)
    float4 cosmicConfig;               // x = style (0..4), y = intensity, z = seed, w = scale
    float4 cosmicPrimary;              // rgb = primary color, w = spaceFactor [0..1]
    float4 cosmicSecondary;            // rgb = secondary color, w = dust strength
    float4 cirrusParams;               // x = enabled (>0.5), y = coverage, z = density, w = height (m)
    float4 cirrusMotion;               // x = windSpeed, y = time (s), z = celestialRot (rad), w = planetCount
    float4 planetDirRadius[4];         // xyz = normalized dir, w = enabled ? angularRadius (rad) : 0
    float4 planetAlbedoSeed[4];        // rgb = albedo tint, w = seed
    float4 planetAtmo[4];              // rgb = rim color, w = rim density
    float4 planetRingNormalInner[4];   // xyz = normalized ring normal, w = ringsEnabled ? innerMul : 0
    float4 planetRingColorOuter[4];    // rgb = ring tint, w = ringsEnabled ? outerMul : 0
    float4 planetMeta[4];              // x = surfaceType (0..2), y = ringsEnabled (0/1), z/w = reserved
};

#endif
