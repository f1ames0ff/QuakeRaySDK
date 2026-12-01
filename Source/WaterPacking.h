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

#pragma once

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <type_traits>

#include "qray/qray.h"

namespace qray
{

inline constexpr uint32_t kWaterPackedValidBit = 0x80000000u;

inline constexpr float kWaterMinIor = 1.0f;
inline constexpr float kWaterMaxIor = 2.5f;
inline constexpr float kWaterMaxThicknessMeters = 4.0f;
inline constexpr float kWaterMaxReflection = 2.0f;
inline constexpr float kWaterMaxWaveSpeed = 4.0f;
inline constexpr float kWaterMaxWaveStrength = 4.0f;
inline constexpr float kWaterMinWaveScale = 0.1f;
inline constexpr float kWaterMaxWaveScale = 4.0f;
inline constexpr float kWaterMinFlowStretch = 1.0f;
inline constexpr float kWaterMaxFlowStretch = 8.0f;
inline constexpr float kWaterMaxScroll = 8.0f;
inline constexpr float kWaterMaxFoamIntensity = 2.0f;
inline constexpr float kWaterMinFoamWidthMeters = 0.05f;
inline constexpr float kWaterMaxFoamWidthMeters = 2.0f;
inline constexpr float kWaterMinFoamScale = 0.25f;
inline constexpr float kWaterMaxFoamScale = 4.0f;

constexpr bool IsWaterMaterialPassThrough( QrGeometryPassThroughType type )
{
    return type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT;
}

inline QrWaterMaterialParams DefaultWaterMaterialParams()
{
    QrWaterMaterialParams p {};
    p.mode           = QR_WATER_MODE_AUTO;
    p.useCustomColor = QR_FALSE;
    p.color          = { { 171.0f / 255.0f, 193.0f / 255.0f, 210.0f / 255.0f } };
    p.transparency   = 1.0f;
    p.ior            = 0.0f;
    p.thickness      = 0.15f;
    p.reflection     = 1.0f;
    p.waveSpeed      = 1.0f;
    p.waveStrength   = 1.0f;
    p.waveScale      = 1.0f;
    p.flowStretch    = 3.0f;
    p.textureBlend   = 0.0f;
    p.scrollU        = 0.0f;
    p.scrollV        = 0.0f;
    p.foamIntensity  = 0.0f;
    p.foamWidth      = 0.45f;
    p.foamScale      = 1.0f;
    p.foamColor      = { { 0.92f, 0.96f, 1.0f } };
    return p;
}

inline float SanitizeWaterRange( float value, float minValue, float maxValue, float fallback )
{
    if( !std::isfinite( value ) )
    {
        return fallback;
    }
    return std::clamp( value, minValue, maxValue );
}

inline uint32_t PackWaterQuantized( float normalizedValue, uint32_t maxCode )
{
    const float clamped = SanitizeWaterRange( normalizedValue, 0.0f, 1.0f, 0.0f );
    const float scaled  = clamped * static_cast< float >( maxCode );
    const long  rounded = std::lround( scaled );
    return static_cast< uint32_t >(
        std::clamp< long >( rounded, 0L, static_cast< long >( maxCode ) ) );
}

inline uint32_t PackWaterOpticsWord( const QrWaterMaterialParams &params )
{
    std::underlying_type_t< QrWaterMode > rawMode = 0;
    std::memcpy( &rawMode, &params.mode, sizeof( rawMode ) );
    const uint32_t modeCode = static_cast< uint32_t >(
        std::clamp< int32_t >( static_cast< int32_t >( rawMode ), 0, 2 ) );

    uint32_t iorCode = 0u;
    if( std::isfinite( params.ior ) && params.ior > 0.0f )
    {
        const float iorClamped = std::clamp( params.ior, kWaterMinIor, kWaterMaxIor );
        const float iorNorm    = ( iorClamped - kWaterMinIor ) / ( kWaterMaxIor - kWaterMinIor );
        iorCode                = 1u + PackWaterQuantized( iorNorm, 62u );
    }

    const float thickNorm =
        SanitizeWaterRange( params.thickness, 0.0f, kWaterMaxThicknessMeters, 0.0f ) /
        kWaterMaxThicknessMeters;
    const uint32_t thicknessCode = PackWaterQuantized( std::sqrt( thickNorm ), 255u );

    const float reflNorm =
        SanitizeWaterRange( params.reflection, 0.0f, kWaterMaxReflection, 0.0f ) /
        kWaterMaxReflection;
    const uint32_t reflectionCode = PackWaterQuantized( reflNorm, 255u );

    return modeCode | ( iorCode << 2u ) | ( thicknessCode << 8u ) | ( reflectionCode << 16u );
}

inline uint32_t PackWaterWavesWord( const QrWaterMaterialParams &params )
{
    const float speedNorm =
        SanitizeWaterRange( params.waveSpeed, 0.0f, kWaterMaxWaveSpeed, 0.0f ) /
        kWaterMaxWaveSpeed;
    const float strengthNorm =
        SanitizeWaterRange( params.waveStrength, 0.0f, kWaterMaxWaveStrength, 0.0f ) /
        kWaterMaxWaveStrength;
    const float scaleClamped =
        SanitizeWaterRange( params.waveScale, kWaterMinWaveScale, kWaterMaxWaveScale,
                            kWaterMinWaveScale );
    const float scaleNorm =
        ( scaleClamped - kWaterMinWaveScale ) / ( kWaterMaxWaveScale - kWaterMinWaveScale );
    const float stretchClamped =
        SanitizeWaterRange( params.flowStretch, kWaterMinFlowStretch, kWaterMaxFlowStretch,
                            kWaterMinFlowStretch );
    const float stretchNorm =
        ( stretchClamped - kWaterMinFlowStretch ) / ( kWaterMaxFlowStretch - kWaterMinFlowStretch );

    const uint32_t speedCode    = PackWaterQuantized( speedNorm, 63u );
    const uint32_t strengthCode = PackWaterQuantized( strengthNorm, 63u );
    const uint32_t scaleCode    = PackWaterQuantized( scaleNorm, 63u );
    const uint32_t stretchCode  = PackWaterQuantized( stretchNorm, 63u );

    return speedCode | ( strengthCode << 6u ) | ( scaleCode << 12u ) | ( stretchCode << 18u );
}

inline uint32_t PackWaterFoamWord( const QrWaterMaterialParams &params )
{
    const float rLin = SanitizeWaterRange( params.foamColor.data[ 0 ], 0.0f, 1.0f, 0.0f );
    const float gLin = SanitizeWaterRange( params.foamColor.data[ 1 ], 0.0f, 1.0f, 0.0f );
    const float bLin = SanitizeWaterRange( params.foamColor.data[ 2 ], 0.0f, 1.0f, 0.0f );
    const float scaleClamped =
        SanitizeWaterRange( params.foamScale, kWaterMinFoamScale, kWaterMaxFoamScale,
                            kWaterMinFoamScale );
    const float scaleNorm =
        ( scaleClamped - kWaterMinFoamScale ) / ( kWaterMaxFoamScale - kWaterMinFoamScale );

    const uint32_t rCode     = PackWaterQuantized( std::sqrt( rLin ), 63u );
    const uint32_t gCode     = PackWaterQuantized( std::sqrt( gLin ), 63u );
    const uint32_t bCode     = PackWaterQuantized( std::sqrt( bLin ), 63u );
    const uint32_t scaleCode = PackWaterQuantized( scaleNorm, 63u );

    return rCode | ( gCode << 6u ) | ( bCode << 12u ) | ( scaleCode << 18u );
}

inline uint32_t PackWaterInstanceWord( const QrWaterMaterialParams &params )
{
    const float texBlendNorm =
        SanitizeWaterRange( params.textureBlend, 0.0f, 1.0f, 0.0f );
    const float foamIntNorm =
        SanitizeWaterRange( params.foamIntensity, 0.0f, kWaterMaxFoamIntensity, 0.0f ) /
        kWaterMaxFoamIntensity;
    const float foamWidthClamped =
        SanitizeWaterRange( params.foamWidth, kWaterMinFoamWidthMeters, kWaterMaxFoamWidthMeters,
                            kWaterMinFoamWidthMeters );
    const float foamWidthNorm = ( foamWidthClamped - kWaterMinFoamWidthMeters ) /
                                ( kWaterMaxFoamWidthMeters - kWaterMinFoamWidthMeters );

    const uint32_t texBlendCode  = PackWaterQuantized( texBlendNorm, 255u );
    const uint32_t foamIntCode   = PackWaterQuantized( foamIntNorm, 255u );
    const uint32_t foamWidthCode = PackWaterQuantized( foamWidthNorm, 255u );

    return texBlendCode | ( foamIntCode << 8u ) | ( foamWidthCode << 16u ) | kWaterPackedValidBit;
}

struct PackedWaterGeometryWords
{
    float    color0Alpha;
    float    layerColor1[ 4 ];
    float    layerColor2[ 4 ];
    uint32_t packedWord;
};

inline PackedWaterGeometryWords PackWaterParams( const QrWaterMaterialParams &params )
{
    PackedWaterGeometryWords out {};

    if( params.useCustomColor != QR_FALSE )
    {
        out.layerColor1[ 0 ] = SanitizeWaterRange( params.color.data[ 0 ], 0.0f, 1.0f, 0.0f );
        out.layerColor1[ 1 ] = SanitizeWaterRange( params.color.data[ 1 ], 0.0f, 1.0f, 0.0f );
        out.layerColor1[ 2 ] = SanitizeWaterRange( params.color.data[ 2 ], 0.0f, 1.0f, 0.0f );
    }
    else
    {
        out.layerColor1[ 0 ] = -1.0f;
        out.layerColor1[ 1 ] = 0.0f;
        out.layerColor1[ 2 ] = 0.0f;
    }

    out.layerColor1[ 3 ] = SanitizeWaterRange( params.transparency, 0.0f, 1.0f, 0.0f );

    out.layerColor2[ 0 ] =
        SanitizeWaterRange( params.scrollU, -kWaterMaxScroll, kWaterMaxScroll, 0.0f );
    out.layerColor2[ 1 ] =
        SanitizeWaterRange( params.scrollV, -kWaterMaxScroll, kWaterMaxScroll, 0.0f );
    out.layerColor2[ 2 ] = static_cast< float >( PackWaterOpticsWord( params ) );
    out.layerColor2[ 3 ] = static_cast< float >( PackWaterWavesWord( params ) );
    out.color0Alpha      = static_cast< float >( PackWaterFoamWord( params ) );
    out.packedWord       = PackWaterInstanceWord( params );
    return out;
}

inline QrWaterMaterialParams UnpackWaterParams( const PackedWaterGeometryWords &words )
{
    if( ( words.packedWord & kWaterPackedValidBit ) == 0u )
    {
        return DefaultWaterMaterialParams();
    }

    QrWaterMaterialParams out = DefaultWaterMaterialParams();
    out.useCustomColor        = words.layerColor1[ 0 ] >= 0.0f ? QR_TRUE : QR_FALSE;
    if( out.useCustomColor != QR_FALSE )
    {
        out.color.data[ 0 ] = words.layerColor1[ 0 ];
        out.color.data[ 1 ] = words.layerColor1[ 1 ];
        out.color.data[ 2 ] = words.layerColor1[ 2 ];
    }
    out.transparency = words.layerColor1[ 3 ];
    out.scrollU      = words.layerColor2[ 0 ];
    out.scrollV      = words.layerColor2[ 1 ];

    const uint32_t packedOptics =
        static_cast< uint32_t >( std::max( words.layerColor2[ 2 ], 0.0f ) );
    const uint32_t modeCode = std::min< uint32_t >( packedOptics & 3u, 2u );
    out.mode                = static_cast< QrWaterMode >( modeCode );

    const uint32_t iorCode = ( packedOptics >> 2u ) & 63u;
    out.ior                = iorCode == 0u
                                 ? 0.0f
                                 : ( kWaterMinIor + ( static_cast< float >( iorCode - 1u ) / 62.0f ) *
                                                        ( kWaterMaxIor - kWaterMinIor ) );

    const float thickSqrt = static_cast< float >( ( packedOptics >> 8u ) & 255u ) / 255.0f;
    out.thickness         = thickSqrt * thickSqrt * kWaterMaxThicknessMeters;
    out.reflection =
        ( static_cast< float >( ( packedOptics >> 16u ) & 255u ) / 255.0f ) * kWaterMaxReflection;

    const uint32_t packedWaves =
        static_cast< uint32_t >( std::max( words.layerColor2[ 3 ], 0.0f ) );
    out.waveSpeed    = ( static_cast< float >( packedWaves & 63u ) / 63.0f ) * kWaterMaxWaveSpeed;
    out.waveStrength = ( static_cast< float >( ( packedWaves >> 6u ) & 63u ) / 63.0f ) *
                       kWaterMaxWaveStrength;
    out.waveScale =
        kWaterMinWaveScale + ( static_cast< float >( ( packedWaves >> 12u ) & 63u ) / 63.0f ) *
                                 ( kWaterMaxWaveScale - kWaterMinWaveScale );
    out.flowStretch =
        kWaterMinFlowStretch + ( static_cast< float >( ( packedWaves >> 18u ) & 63u ) / 63.0f ) *
                                   ( kWaterMaxFlowStretch - kWaterMinFlowStretch );

    const uint32_t packedFoam =
        static_cast< uint32_t >( std::max( words.color0Alpha, 0.0f ) );
    const float rSqrt      = static_cast< float >( packedFoam & 63u ) / 63.0f;
    const float gSqrt      = static_cast< float >( ( packedFoam >> 6u ) & 63u ) / 63.0f;
    const float bSqrt      = static_cast< float >( ( packedFoam >> 12u ) & 63u ) / 63.0f;
    out.foamColor.data[ 0 ] = rSqrt * rSqrt;
    out.foamColor.data[ 1 ] = gSqrt * gSqrt;
    out.foamColor.data[ 2 ] = bSqrt * bSqrt;
    out.foamScale =
        kWaterMinFoamScale + ( static_cast< float >( ( packedFoam >> 18u ) & 63u ) / 63.0f ) *
                                 ( kWaterMaxFoamScale - kWaterMinFoamScale );

    out.textureBlend  = static_cast< float >( words.packedWord & 255u ) / 255.0f;
    out.foamIntensity = ( static_cast< float >( ( words.packedWord >> 8u ) & 255u ) / 255.0f ) *
                        kWaterMaxFoamIntensity;
    out.foamWidth = kWaterMinFoamWidthMeters +
                    ( static_cast< float >( ( words.packedWord >> 16u ) & 255u ) / 255.0f ) *
                        ( kWaterMaxFoamWidthMeters - kWaterMinFoamWidthMeters );
    return out;
}

} // namespace qray
