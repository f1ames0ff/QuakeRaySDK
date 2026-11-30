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
#include <unordered_map>
#include <vector>

#include "Generated/ShaderCommonC.h"
#include "qray/qray.h"

namespace qray
{

inline constexpr float kWaterSmoothWeldMeters = 6.0e-3f;
inline constexpr float kWaterSmoothCosCrease = 0.3746066f; // cos(68 deg)

struct WaterVec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

struct WaterCellKey
{
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;

    bool operator==( const WaterCellKey &o ) const = default;
};

struct WaterCellHash
{
    size_t operator()( const WaterCellKey &k ) const noexcept
    {
        const uint64_t h1 = uint64_t( uint32_t( k.x ) ) * 73856093ull;
        const uint64_t h2 = uint64_t( uint32_t( k.y ) ) * 19349663ull;
        const uint64_t h3 = uint64_t( uint32_t( k.z ) ) * 83492791ull;
        return size_t( h1 ^ h2 ^ h3 );
    }
};

struct WaterCornerSample
{
    WaterVec3 pos {};
    WaterVec3 normal {};
    float     weight = 0.0f;
};

inline bool IsWaterSmoothPassThrough( QrGeometryPassThroughType type )
{
    return type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT ||
           type == QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT;
}

inline bool ShouldSmoothWaterGeometry( const QrGeometryUploadInfo &info )
{
    if( ( info.flags & QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT ) != 0u )
    {
        return false;
    }
    if( info.pVertices == nullptr || info.vertexCount < 3u )
    {
        return false;
    }
    if( !IsWaterSmoothPassThrough( info.passThroughType ) )
    {
        return false;
    }
    const bool     useIndices = info.indexCount >= 3u && info.pIndices != nullptr;
    const uint32_t triCount   = useIndices ? ( info.indexCount / 3u ) : ( info.vertexCount / 3u );
    return triCount >= 1u;
}

inline float WaterTransformAverageScale( const QrTransform &transform )
{
    float sum = 0.0f;
    for( int col = 0; col < 3; col++ )
    {
        const float x  = transform.matrix[ 0 ][ col ];
        const float y  = transform.matrix[ 1 ][ col ];
        const float z  = transform.matrix[ 2 ][ col ];
        const float s2 = x * x + y * y + z * z;
        if( std::isfinite( s2 ) && s2 > 0.0f )
        {
            sum += std::sqrt( s2 );
        }
    }
    const float avg = sum / 3.0f;
    return ( std::isfinite( avg ) && avg >= 1.0e-4f ) ? avg : 1.0f;
}

inline WaterVec3 LoadWaterPos( const float v[ 3 ] )
{
    return WaterVec3{ v[ 0 ], v[ 1 ], v[ 2 ] };
}

inline WaterVec3 SubWaterVec( const WaterVec3 &a, const WaterVec3 &b )
{
    return WaterVec3{ a.x - b.x, a.y - b.y, a.z - b.z };
}

inline float DotWaterVec( const WaterVec3 &a, const WaterVec3 &b )
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline WaterVec3 CrossWaterVec( const WaterVec3 &a, const WaterVec3 &b )
{
    return WaterVec3{
        a.y * b.z - a.z * b.y,
        a.z * b.x - a.x * b.z,
        a.x * b.y - a.y * b.x,
    };
}

inline bool SafeNormalizeWaterVec( WaterVec3 &v )
{
    if( !std::isfinite( v.x ) || !std::isfinite( v.y ) || !std::isfinite( v.z ) )
    {
        return false;
    }
    const float maxComp = std::max( { std::abs( v.x ), std::abs( v.y ), std::abs( v.z ) } );
    if( maxComp <= 1.0e-20f )
    {
        return false;
    }
    const float sx  = v.x / maxComp;
    const float sy  = v.y / maxComp;
    const float sz  = v.z / maxComp;
    const float len = std::sqrt( sx * sx + sy * sy + sz * sz );
    if( !std::isfinite( len ) || len <= 0.0f )
    {
        return false;
    }
    v.x = sx / len;
    v.y = sy / len;
    v.z = sz / len;
    return true;
}

inline int32_t QuantizeWaterCoord( float coord, float cellSize )
{
    if( !std::isfinite( coord ) )
    {
        return 0;
    }
    const float scaled = std::clamp( coord / cellSize, -1.0e8f, 1.0e8f );
    return static_cast< int32_t >( std::floor( scaled ) );
}

inline WaterCellKey WaterCellOf( const WaterVec3 &pos, float cellSize )
{
    return WaterCellKey{
        QuantizeWaterCoord( pos.x, cellSize ),
        QuantizeWaterCoord( pos.y, cellSize ),
        QuantizeWaterCoord( pos.z, cellSize ),
    };
}

using WaterSampleGrid = std::unordered_map< WaterCellKey, std::vector< uint32_t >, WaterCellHash >;

struct WaterSampleBuildContext
{
    std::vector< WaterVec3 >         vertRef;
    std::vector< uint8_t >           hasAuthored;
    std::vector< WaterCornerSample > samples;
    WaterSampleGrid                  grid;
    float                            cellSize        = 1.0f;
    float                            normalSign      = 1.0f;
    bool                             generateNormals = false;
};

inline void InitWaterVertRef( const QrGeometryUploadInfo &info, WaterSampleBuildContext &ctx )
{
    ctx.vertRef.assign( info.vertexCount, WaterVec3{} );
    ctx.hasAuthored.assign( info.vertexCount, 0u );
    if( ctx.generateNormals )
    {
        return;
    }
    for( uint32_t i = 0; i < info.vertexCount; i++ )
    {
        WaterVec3 n = LoadWaterPos( info.pVertices[ i ].normal );
        if( SafeNormalizeWaterVec( n ) )
        {
            ctx.vertRef[ i ]     = n;
            ctx.hasAuthored[ i ] = 1u;
        }
    }
}

inline void ComputeTriangleCornerAngles( const WaterVec3 &p0,
                                         const WaterVec3 &p1,
                                         const WaterVec3 &p2,
                                         float            outAngles[ 3 ] )
{
    WaterVec3 d01 = SubWaterVec( p1, p0 );
    WaterVec3 d02 = SubWaterVec( p2, p0 );
    WaterVec3 d12 = SubWaterVec( p2, p1 );
    const bool ok01 = SafeNormalizeWaterVec( d01 );
    const bool ok02 = SafeNormalizeWaterVec( d02 );
    const bool ok12 = SafeNormalizeWaterVec( d12 );
    if( !ok01 || !ok02 || !ok12 )
    {
        outAngles[ 0 ] = 1.04719755f;
        outAngles[ 1 ] = 1.04719755f;
        outAngles[ 2 ] = 1.04719755f;
        return;
    }
    const WaterVec3 negD01 { -d01.x, -d01.y, -d01.z };
    outAngles[ 0 ] = std::acos( std::clamp( DotWaterVec( d01, d02 ), -1.0f, 1.0f ) );
    outAngles[ 1 ] = std::acos( std::clamp( DotWaterVec( negD01, d12 ), -1.0f, 1.0f ) );
    outAngles[ 2 ] = std::max( 3.14159265f - outAngles[ 0 ] - outAngles[ 1 ], 0.0f );
}

inline void FlipNormalFromAuthoredCorners( const WaterSampleBuildContext &ctx,
                                           const uint32_t                 idx[ 3 ],
                                           WaterVec3                     &unitN )
{
    if( ctx.generateNormals )
    {
        return;
    }
    WaterVec3 sum {};
    int       count = 0;
    for( int c = 0; c < 3; c++ )
    {
        if( ctx.hasAuthored[ idx[ c ] ] != 0u )
        {
            sum.x += ctx.vertRef[ idx[ c ] ].x;
            sum.y += ctx.vertRef[ idx[ c ] ].y;
            sum.z += ctx.vertRef[ idx[ c ] ].z;
            count++;
        }
    }
    if( count > 0 && DotWaterVec( unitN, sum ) < 0.0f )
    {
        unitN.x = -unitN.x;
        unitN.y = -unitN.y;
        unitN.z = -unitN.z;
    }
}

inline void AddWaterTriangleSample( const QrGeometryUploadInfo &info,
                                    uint32_t                    t0,
                                    uint32_t                    t1,
                                    uint32_t                    t2,
                                    WaterSampleBuildContext    &ctx )
{
    const uint32_t idx[ 3 ] = { t0, t1, t2 };
    if( idx[ 0 ] >= info.vertexCount || idx[ 1 ] >= info.vertexCount ||
        idx[ 2 ] >= info.vertexCount )
    {
        return;
    }
    const WaterVec3 p0 = LoadWaterPos( info.pVertices[ idx[ 0 ] ].position );
    const WaterVec3 p1 = LoadWaterPos( info.pVertices[ idx[ 1 ] ].position );
    const WaterVec3 p2 = LoadWaterPos( info.pVertices[ idx[ 2 ] ].position );

    WaterVec3 unitN = CrossWaterVec( SubWaterVec( p1, p0 ), SubWaterVec( p2, p0 ) );
    if( !SafeNormalizeWaterVec( unitN ) )
    {
        return;
    }
    unitN.x *= ctx.normalSign;
    unitN.y *= ctx.normalSign;
    unitN.z *= ctx.normalSign;
    FlipNormalFromAuthoredCorners( ctx, idx, unitN );

    float angles[ 3 ] = {};
    ComputeTriangleCornerAngles( p0, p1, p2, angles );

    const WaterVec3 pos[ 3 ] = { p0, p1, p2 };
    for( int c = 0; c < 3; c++ )
    {
        const float w = std::max( angles[ c ], 1.0e-4f );
        if( ctx.hasAuthored[ idx[ c ] ] == 0u )
        {
            ctx.vertRef[ idx[ c ] ].x += unitN.x * w;
            ctx.vertRef[ idx[ c ] ].y += unitN.y * w;
            ctx.vertRef[ idx[ c ] ].z += unitN.z * w;
        }
        const uint32_t sampleIdx = static_cast< uint32_t >( ctx.samples.size() );
        ctx.samples.push_back( WaterCornerSample{ pos[ c ], unitN, w } );
        ctx.grid[ WaterCellOf( pos[ c ], ctx.cellSize ) ].push_back( sampleIdx );
    }
}

inline WaterVec3 AccumulateSmoothNormalForVertex( const WaterSampleBuildContext &ctx,
                                                  const WaterVec3               &pos,
                                                  const WaterVec3               &refN,
                                                  float                          epsSq )
{
    const int32_t bx = QuantizeWaterCoord( pos.x - 0.5f * ctx.cellSize, ctx.cellSize );
    const int32_t by = QuantizeWaterCoord( pos.y - 0.5f * ctx.cellSize, ctx.cellSize );
    const int32_t bz = QuantizeWaterCoord( pos.z - 0.5f * ctx.cellSize, ctx.cellSize );

    WaterVec3 acc {};
    for( int dz = 0; dz <= 1; dz++ )
    {
        for( int dy = 0; dy <= 1; dy++ )
        {
            for( int dx = 0; dx <= 1; dx++ )
            {
                const auto it = ctx.grid.find( WaterCellKey{ bx + dx, by + dy, bz + dz } );
                if( it == ctx.grid.end() )
                {
                    continue;
                }
                for( uint32_t sampleIdx : it->second )
                {
                    const WaterCornerSample &s    = ctx.samples[ sampleIdx ];
                    const WaterVec3          diff = SubWaterVec( pos, s.pos );
                    const float              d2   = DotWaterVec( diff, diff );
                    if( d2 <= epsSq && DotWaterVec( refN, s.normal ) >= kWaterSmoothCosCrease )
                    {
                        acc.x += s.normal.x * s.weight;
                        acc.y += s.normal.y * s.weight;
                        acc.z += s.normal.z * s.weight;
                    }
                }
            }
        }
    }
    return SafeNormalizeWaterVec( acc ) ? acc : refN;
}

inline void ComputeWaterSmoothNormals( const QrGeometryUploadInfo &info,
                                       std::vector< WaterVec3 >   &outNormals )
{
    const float    avgScale   = WaterTransformAverageScale( info.transform );
    const float    weldEps    = kWaterSmoothWeldMeters / avgScale;
    const float    epsSq      = weldEps * weldEps;
    const bool     useIndices = info.indexCount >= 3u && info.pIndices != nullptr;
    const uint32_t triCount   = useIndices ? ( info.indexCount / 3u ) : ( info.vertexCount / 3u );

    WaterSampleBuildContext ctx;
    ctx.cellSize = 2.0f * weldEps;
    ctx.generateNormals =
        ( info.flags & ( QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
                         QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT ) ) != 0u;
    ctx.normalSign =
        ( info.flags & QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT ) != 0u ? -1.0f : 1.0f;
    ctx.samples.reserve( size_t( triCount ) * 3u );
    ctx.grid.reserve( info.vertexCount );
    InitWaterVertRef( info, ctx );

    for( uint32_t tri = 0; tri < triCount; tri++ )
    {
        const uint32_t t0 = useIndices ? info.pIndices[ tri * 3u + 0u ] : ( tri * 3u + 0u );
        const uint32_t t1 = useIndices ? info.pIndices[ tri * 3u + 1u ] : ( tri * 3u + 1u );
        const uint32_t t2 = useIndices ? info.pIndices[ tri * 3u + 2u ] : ( tri * 3u + 2u );
        AddWaterTriangleSample( info, t0, t1, t2, ctx );
    }

    for( uint32_t i = 0; i < info.vertexCount; i++ )
    {
        if( !SafeNormalizeWaterVec( ctx.vertRef[ i ] ) )
        {
            ctx.vertRef[ i ] = WaterVec3{ 0.0f, 0.0f, 1.0f };
        }
    }

    outNormals.resize( info.vertexCount );
    for( uint32_t i = 0; i < info.vertexCount; i++ )
    {
        const WaterVec3 pos = LoadWaterPos( info.pVertices[ i ].position );
        outNormals[ i ]     = AccumulateSmoothNormalForVertex( ctx, pos, ctx.vertRef[ i ], epsSq );
    }
}

inline void ApplyWaterSmoothNormalsToStaging( const QrGeometryUploadInfo &info, ShVertex *pDst )
{
    thread_local std::vector< WaterVec3 > s_normals;
    ComputeWaterSmoothNormals( info, s_normals );
    for( uint32_t i = 0; i < info.vertexCount; i++ )
    {
        pDst[ i ].normal[ 0 ] = s_normals[ i ].x;
        pDst[ i ].normal[ 1 ] = s_normals[ i ].y;
        pDst[ i ].normal[ 2 ] = s_normals[ i ].z;
    }
}

} // namespace qray
