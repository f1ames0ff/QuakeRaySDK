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


#define FRAMEBUF_IGNORE_ATTACHMENTS
#define DESC_SET_GLOBAL_UNIFORM 0
#define DESC_SET_FRAMEBUFFERS 1
#define DESC_SET_TEXTURES 2
#define DESC_SET_DECALS 3
#include "ShaderCommonHLSLFunc.hlsli"

void main(
    float4 fragCoord : SV_Position,
    [[vk::location(0)]] nointerpolation uint instanceIndex : TEXCOORD0,
    [[vk::location(1)]] nointerpolation float4 worldToLocalC0 : TEXCOORD1,
    [[vk::location(2)]] nointerpolation float4 worldToLocalC1 : TEXCOORD2,
    [[vk::location(3)]] nointerpolation float4 worldToLocalC2 : TEXCOORD3,
    [[vk::location(4)]] nointerpolation float4 worldToLocalC3 : TEXCOORD4,
    out float4 outAlbedo : SV_Target0)
{
    const int2 pix = getCheckerboardPix(int2(fragCoord.xy));

    const ShDecalInstance decal = decalInstances[instanceIndex];
    const bool dynamicOnly = (decal.__pad0 & 0x80000000u) != 0u;

    const float4 surfSample = framebufSurfacePosition_Sampled.Load(int3(pix, 0));
    const uint instCustomIdx = asuint(surfSample.w);
    const bool isDynamic = (instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_DYNAMIC) != 0u;
    const bool receivesWorldDecals = (instCustomIdx & INSTANCE_CUSTOM_INDEX_FLAG_DECALS) != 0u;
    const bool blockedBySurface = dynamicOnly
        ? (!isDynamic || receivesWorldDecals)
        : (isDynamic && !receivesWorldDecals);
    if (blockedBySurface ||
        (instCustomIdx & (INSTANCE_CUSTOM_INDEX_FLAG_FIRST_PERSON | INSTANCE_CUSTOM_INDEX_FLAG_SKY)) != 0u)
    {
        discard;
    }

    const float3 worldPosition = surfSample.xyz;
    const float4 localPosition = worldPosition.x * worldToLocalC0 +
                                 worldPosition.y * worldToLocalC1 +
                                 worldPosition.z * worldToLocalC2 +
                                 worldToLocalC3;

    if (any(abs(localPosition.xyz) > (float3)0.5))
    {
        discard;
    }

    const float2 texCoord = localPosition.xy + 0.5;

    const uint packedOpacity = decal.__pad0 & 0xFFFFu;
    const uint packedHeat    = (decal.__pad0 >> 16u) & 0x7FFFu;
    const float opacity      = packedOpacity != 0u ? saturate(float(packedOpacity) / 65535.0) : 1.0;
    const float heat         = saturate(float(packedHeat) / 32767.0);

    float4 decalAlbedo = getTextureSample(decal.textureAlbedoAlpha, texCoord);
    const float rawAlpha = decalAlbedo.a;
    decalAlbedo.a = rawAlpha * opacity;
    if (decalAlbedo.a <= 1e-4)
    {
        discard;
    }

    float3 emisColor = (float3)0.0;
    if (heat > 1e-4)
    {
        const float coreMask  = saturate((rawAlpha - 0.30) / 0.66);
        const float localHeat = heat * pow(coreMask, 0.70) * opacity;
        if (localHeat > 1e-4)
        {
            const float t1 = saturate(localHeat / 0.40);
            const float t2 = saturate((localHeat - 0.40) / 0.35);
            const float t3 = saturate((localHeat - 0.75) / 0.25);

            const float3 cDark   = float3(0.0,  0.0,   0.0);
            const float3 cCherry = float3(0.36, 0.016, 0.001);
            const float3 cMolten = float3(1.15, 0.22,  0.014);
            const float3 cHot    = float3(1.85, 0.68,  0.15);

            emisColor = lerp(cDark, cCherry, t1 * t1);
            emisColor = lerp(emisColor, cMolten, t2);
            emisColor = lerp(emisColor, cHot, t3 * t3);
        }
    }

    outAlbedo = decalAlbedo;
    if (any(emisColor > (float3)0.0))
    {
        const int2 regPix = int2(fragCoord.xy);
        const float3 prevEmis = decodeE5B9G9R9(framebufScreenEmisRT.Load(regPix).r);
        imageStoreScreenEmisRT(regPix, max(prevEmis, emisColor));
    }
}
