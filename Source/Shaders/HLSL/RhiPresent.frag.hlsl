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

#include "Utils.hlsli"

// HLSL counterpart of RhiPresent.frag, the present of the A2 "rhiframe" path: the host loads
// RhiPresent.frag.spv, so the blob keeps its name and only the source changes.
//
// Spellings that had to change:
//   * vUV becomes an entry point parameter with [[vk::location(0)]] and the TEXCOORD0 semantic that
//     HLSL requires, pinning the golden's layout(location = 0)
//   * the named output oColor becomes the return value of main with an SV_Target0 semantic and
//     [[vk::location(0)]]: a fragment shader output is a return value or an out parameter in HLSL,
//     and the location is what the host sees. The value stays the golden's vec4( display, 1.0 ),
//     computed from the same locals in the same order
//   * the golden's std140 block RhiPresentParams at set 0, binding 256 becomes the struct
//     RhiPresentParams_BT with the same single float4 member at the same offset and
//     [[vk::binding(256, 0)]] ConstantBuffer<RhiPresentParams_BT> params. 256 is NVRHI's Vulkan
//     binding for a constant buffer of slot 0; std140 and the HLSL packing rules place the member
//     at the same offset, so the two halves declare the same block layout
//   * the golden's texture2D at set 0, binding 0 and sampler at set 0, binding 128 keep those
//     bindings as Texture2D<float4> and SamplerState, NVRHI's offsets for a shader resource and a
//     sampler of slot 0, and textureLod( sampler2D( albedoTexture, albedoTexture_Sampler ), vUV,
//     0.0 ) becomes albedoTexture.SampleLevel( albedoTexture_Sampler, vUV, 0.0 ), the same
//     explicit LOD 0
//   * the golden's uimage2D at set 0, binding 384 - the packed unfiltered-direct image, read
//     through the storage image so no sampled descriptor of it is declared - keeps that binding as
//     RWTexture2D<uint4> with the r32ui format, NVRHI's offset for an unordered-access view of slot
//     0; its packed value goes through Utils.hlsli's decodeE5B9G9R9, so this twin includes
//     Utils.hlsli, as every other shader does
//
// Unlike RhiSkeleton.frag, the present has no bindless table and no set 1: it samples the ALBEDO
// render target and reads the packed unfiltered-direct image, so every resource it needs fits in
// set 0. The host loads this blob and RhiSkeleton.vert.spv, the same fullscreen triangle that
// already feeds the skeleton.
//
// The compose is the A4.2 diagnostic of the direct pass: the unpacked direct term is added to the
// albedo - sky pixels have a zero direct value, so they keep their color - and the sum goes through
// the same exposure multiply and x / (1 + x) curve. The A4.4 chain replaces this compose: when
// exposure.w is non-zero the sample already went through CmPrepareFinal, so it is display-referred
// linear color and is passed through raw.

struct RhiPresentParams_BT
{
    // x = exposure multiplier applied before the curve (unused in the display-referred mode);
    // y = vertical mirror of the sample coordinate (0 or 1, set per frame mode); z = non-zero
    // enables the direct-lighting term of the traced chain (kept zero in the display-referred
    // mode); w = the display-referred switch: non-zero passes the sample through raw - no exposure
    // multiply, no direct-lighting term and no x / (1 + x) curve - and zero keeps the diagnostic
    // compose. The block stays one float4, the shape the skeleton's colour parameters have.
    float4 exposure;
};

// Set 0 holds all four resources at the bindings NVRHI assigns to the slots: the constant buffer at
// 256, the ALBEDO texture at 0 and its sampler at 128, the storage image at 384 (the offset of an
// unordered-access view of slot 0).
[[vk::binding(256, 0)]] ConstantBuffer<RhiPresentParams_BT> params;

[[vk::binding(0, 0)]] Texture2D<float4> albedoTexture;
[[vk::binding(128, 0)]] SamplerState albedoTexture_Sampler;
[[vk::binding(384, 0), vk::image_format("r32ui")]] RWTexture2D<uint4> directTexture;

float3 linearToPq( const float3 nits )
{
    const float3 L = clamp( nits, (float3)0.0, (float3)10000.0 ) / 10000.0;
    const float m1 = 2610.0 / 16384.0;
    const float m2 = 2523.0 / 32.0;
    const float c1 = 3424.0 / 4096.0;
    const float c2 = 2413.0 / 128.0;
    const float c3 = 2392.0 / 128.0;
    const float3 Lm = pow( L, m1 );
    return pow( ( c1 + c2 * Lm ) / ( 1.0 + c3 * Lm ), m2 );
}

float3 linearToSrgbExact( const float3 linearRgb )
{
    const float3 c = saturate( linearRgb );
    const float3 lo = c * 12.92;
    const float3 hi = 1.055 * pow( max( c, (float3)1e-7 ), (float3)( 1.0 / 2.4 ) ) - 0.055;
    return lerp( hi, lo, step( c, (float3)0.0031308 ) );
}

float3 encodeDisplayOutput( const float3 linearDisplay, const float modeFlag, const float paperWhite )
{
    const float safeWhite = ( isfinite( paperWhite ) && paperWhite > 0.0 ) ? paperWhite : 200.0;
    const float3 clean = any( isnan( linearDisplay ) ) || any( isinf( linearDisplay ) )
        ? (float3)0.0
        : max( linearDisplay, (float3)0.0 );
    const float absMode = abs( modeFlag );
    if( absMode > 3.5 )
    {
        return linearToSrgbExact( clean );
    }
    if( absMode > 2.5 )
    {
        return clean * ( safeWhite / 80.0 );
    }
    if( absMode > 1.5 )
    {
        const float3x3 rec2020FromSrgb = float3x3(
            0.6274039, 0.3292830, 0.0433131,
            0.0690973, 0.9195404, 0.0113623,
            0.0163914, 0.0880133, 0.8955953 );
        const float3 nits2020 = mul( rec2020FromSrgb, clean * safeWhite );
        return linearToPq( max( nits2020, (float3)0.0 ) );
    }
    return clean;
}

float4 main( [[vk::location(0)]] float2 vUV : TEXCOORD0 ) : SV_Target0
{
    // The sample coordinate: params.exposure.y mirrors it vertically. The traced modes' ALBEDO is
    // written by the engine's ray-tracing passes, whose pixel-to-UV convention puts the view's
    // first row in the image's first row, while the raster passes of the frame feed this present in
    // NVRHI's raster convention, which puts the view's first row in the image's last row (the two
    // were measured in RhiDebugTrace.rgen.hlsl:107-114). The host sets the flag per frame mode, so
    // one present serves both.
    const float2 uv = float2( vUV.x, lerp( vUV.y, 1.0 - vUV.y, params.exposure.y ) );

    // LOD 0 is explicit, as in RhiSkeleton.frag: the target can differ in size from the source,
    // and an implicit LOD would make the presented image depend on the screen's derivative.
    const float3 albedo = albedoTexture.SampleLevel( albedoTexture_Sampler, uv, 0.0 ).rgb;

    // The direct-lighting term of the traced chain: the image is checkerboard-packed, so this
    // screen pixel's trace is addressed through the same mapping the raygens write with
    // (getCheckerboardPix, ShaderCommonHLSLFunc.hlsli:299-307; the render width halves into the two
    // fields). params.exposure.z is set while the direct pass runs; the raster and debug modes leave
    // it zero and read nothing.
    float3 direct = (float3)0.0;
    if (params.exposure.z != 0.0)
    {
        uint width, height;
        albedoTexture.GetDimensions( width, height );

        const int2 p = clamp( int2( uv * float2( width, height ) ), int2( 0, 0 ), int2( width - 1, height - 1 ) );
        const int sep = (int)width / 2;
        const int odd = ( p.x + p.y % 2 ) % 2;
        const int2 cb = int2( odd * sep + p.x / 2, p.y );

        direct = decodeE5B9G9R9( directTexture.Load( cb ).r );
    }

    // The diagnostic compose: the exposure scales the linear HDR value, then the monotone
    // x / (1 + x) curve folds the unbounded result into [0, 1) before it reaches the display
    // attachment. The direct term is added to the albedo (sky pixels keep their color).
    const float3 illuminated = albedo * ( 1.0 + direct );
    const float3 exposed = illuminated * params.exposure.x;
    const float3 curved = exposed / (1.0 + exposed);

    // params.exposure.w is the display-referred and HDR output selector:
    //   |w| in (0.5, 1.5]: SDR sRGB swapchain pass-through (hardware sRGB conversion)
    //   |w| in (1.5, 2.5]: HDR10 ST.2084 PQ (Rec.2020), paperWhite = exposure.x
    //   |w| in (2.5, 3.5]: scRGB FP16 linear (sRGB * paperWhite / 80), paperWhite = exposure.x
    //   |w| > 3.5:         SDR UNORM linear-to-sRGB (exact IEC 61966-2-1 encoding)
    //   w <= 0:            diagnostic compose (`curved`) before HDR/SDR/UNORM output.
    const bool isDisplayReferred = params.exposure.w >= 0.5;
    const float3 linearDisplay = isDisplayReferred ? albedo : curved;
    const float3 display = encodeDisplayOutput( linearDisplay, params.exposure.w, params.exposure.x );

    return float4( display, 1.0 );
}
