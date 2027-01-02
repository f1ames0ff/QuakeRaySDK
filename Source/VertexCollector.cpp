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

#include "VertexCollector.h"

#include <algorithm>
#include <array>
#include <atomic>
#include <cmath>
#include <cstring>

#include "Generated/ShaderCommonC.h"
#include "Matrix.h"
#include "SubdivisionDefs.h"
#include "SubsurfacePacking.h"
#include "WaterPacking.h"
#include "WaterSmoothing.h"

using namespace qray;

constexpr uint32_t INDEX_BUFFER_SIZE     = MAX_INDEXED_PRIMITIVE_COUNT * 3 * sizeof( uint32_t );
constexpr uint32_t TRANSFORM_BUFFER_SIZE =  MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT * sizeof( VkTransformMatrixKHR );

namespace
{
    uint64_t NextNonMovableGeneration()
    {
        static std::atomic<uint64_t> counter{ 1u };
        return counter.fetch_add( 1u, std::memory_order_relaxed );
    }

    uint32_t AlignUpBy3( uint32_t x )
    {
        return ( ( x + 2 ) / 3 ) * 3;
    }

    uint32_t PackStainObjectId( uint64_t rawId )
    {
        if( rawId == 0ull )
        {
            return 0u;
        }
        return uint32_t( ( ( rawId - 1ull ) % 4095ull ) + 1ull );
    }

    uint32_t HashUniqueIdToStainObjectId( uint64_t uniqueID )
    {
        uint64_t x = uniqueID ^ 0x9E3779B97F4A7C15ull;
        x = ( x ^ ( x >> 30u ) ) * 0xBF58476D1CE4E5B9ull;
        x = ( x ^ ( x >> 27u ) ) * 0x94D049BB133111EBull;
        x ^= ( x >> 31u );
        return uint32_t( ( x % 4095ull ) + 1ull );
    }

    uint32_t PackPortalIndexField( const QrGeometryUploadInfo &info )
    {
        const uint32_t rawPortal =
            info.pPortalIndex != nullptr ? uint32_t( *info.pPortalIndex ) : uint32_t( PORTAL_INDEX_NONE );
        const uint32_t decalBit =
            ( info.flags & QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT ) != 0u ? uint32_t( PORTAL_FLAG_RECEIVE_DECALS ) : 0u;

        uint32_t stainObjId = 0u;
        if( info.geomType == QR_GEOMETRY_TYPE_STATIC_MOVABLE )
        {
            stainObjId = info.stainObjectId != 0u
                ? PackStainObjectId( info.stainObjectId )
                : HashUniqueIdToStainObjectId( info.uniqueID );
        }
        else if( info.geomType == QR_GEOMETRY_TYPE_DYNAMIC &&
                 ( info.flags & QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT ) != 0u &&
                 info.stainObjectId != 0u )
        {
            stainObjId = PackStainObjectId( info.stainObjectId );
        }

        return ( rawPortal & uint32_t( PORTAL_INDEX_MASK ) ) | decalBit | ( ( stainObjId & 0xFFFu ) << 16u );
    }

    float SanitizeDefaultEmission( float emission )
    {
        return std::isfinite( emission ) ? std::clamp( emission, 0.0f, 1000.0f ) : 0.0f;
    }

    void ApplySubsurfaceInstanceParams( const QrGeometryUploadInfo &info,
                                        ShGeometryInstance         &geomInfo )
    {
        const bool enabled =
            ( info.flags & QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT ) != 0 &&
            IsSubsurfaceAllowedPassThrough( info.passThroughType ) &&
            std::isfinite( info.subsurfaceRadius ) && info.subsurfaceRadius > 0.0f &&
            std::isfinite( info.subsurfaceStrength ) && info.subsurfaceStrength > 0.0f;

        if( !enabled )
        {
            geomInfo.subsurfacePacked = 0u;
            return;
        }

        const uint32_t packed = PackSubsurfaceParams(
            info.subsurfaceColor, info.subsurfaceRadius, info.subsurfaceStrength );
        geomInfo.subsurfacePacked = packed;
        if( packed != 0u )
        {
            geomInfo.flags |= GEOM_INST_FLAG_SUBSURFACE;
        }
    }

    void ApplyWaterInstanceParams( const QrGeometryUploadInfo &info,
                                   ShGeometryInstance         &geomInfo )
    {
        const bool enabled =
            ( info.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT ) != 0 &&
            IsWaterMaterialPassThrough( info.passThroughType );

        if( !enabled )
        {
            return;
        }

        const PackedWaterGeometryWords packed = PackWaterParams( info.waterParams );
        geomInfo.materialColors[ 0 ][ 3 ]     = packed.color0Alpha;
        memcpy( geomInfo.materialColors[ 1 ], packed.layerColor1, sizeof( packed.layerColor1 ) );
        memcpy( geomInfo.materialColors[ 2 ], packed.layerColor2, sizeof( packed.layerColor2 ) );
        geomInfo.subsurfacePacked             = packed.packedWord;
    }

    uint32_t GetMaterialsBlendFlags( const QrGeometryMaterialBlendType blendingTypes[],
                                     uint32_t                          count )
    {
        uint32_t r = 0;

        for( uint32_t i = 0; i < count; i++ )
        {
            const uint32_t bitOffset = MATERIAL_BLENDING_FLAG_BIT_COUNT * i;

            switch( blendingTypes[ i ] )
            {
                case QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE: r |= MATERIAL_BLENDING_FLAG_OPAQUE << bitOffset; break;
                case QR_GEOMETRY_MATERIAL_BLEND_TYPE_ALPHA:  r |= MATERIAL_BLENDING_FLAG_ALPHA  << bitOffset; break;
                case QR_GEOMETRY_MATERIAL_BLEND_TYPE_ADD:    r |= MATERIAL_BLENDING_FLAG_ADD    << bitOffset; break;
                case QR_GEOMETRY_MATERIAL_BLEND_TYPE_SHADE:  r |= MATERIAL_BLENDING_FLAG_SHADE  << bitOffset; break;
                default: assert(0); break;
            }
        }

        return r;
    }

    uint32_t GetGeometryPassThroughFlags( const QrGeometryUploadInfo &info )
    {
        uint32_t flags = 0;
        switch( info.passThroughType )
        {
            case QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR:
                flags |= GEOM_INST_FLAG_REFLECT;
                break;

            case QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL:
                if( info.pPortalIndex )
                {
                    flags |= GEOM_INST_FLAG_PORTAL;
                }
                break;

            case QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT:
                flags |= GEOM_INST_FLAG_MEDIA_TYPE_WATER;
                flags |= GEOM_INST_FLAG_REFLECT;
                break;

            case QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT:
                flags |= GEOM_INST_FLAG_MEDIA_TYPE_WATER;
                flags |= GEOM_INST_FLAG_REFLECT;
                flags |= GEOM_INST_FLAG_REFRACT;
                break;

            case QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT:
                flags |= GEOM_INST_FLAG_MEDIA_TYPE_GLASS;
                flags |= GEOM_INST_FLAG_REFLECT;
                flags |= GEOM_INST_FLAG_REFRACT;
                break;

            case QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT:
                flags |= GEOM_INST_FLAG_MEDIA_TYPE_ACID;
                flags |= GEOM_INST_FLAG_REFLECT;
                flags |= GEOM_INST_FLAG_REFRACT;
                break;

            default: break;
        }

        return flags;
    }

    uint32_t GetGeometryInstanceUploadFlags(
        const QrGeometryUploadInfo &info, VertexCollectorFilterTypeFlags geomFlags )
    {
        struct UploadFlagMapping
        {
            uint32_t uploadBit;
            uint32_t instFlags;
        };
        static constexpr UploadFlagMapping kFlagMap[] = {
            { QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT, GEOM_INST_FLAG_GENERATE_NORMALS },
            { QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT,
              GEOM_INST_FLAG_GENERATE_NORMALS | GEOM_INST_FLAG_INVERTED_NORMALS },
            { QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT, GEOM_INST_FLAG_EXACT_NORMALS },
            { QR_GEOMETRY_UPLOAD_NO_MEDIA_CHANGE_ON_REFRACT_BIT, GEOM_INST_FLAG_NO_MEDIA_CHANGE },
            { QR_GEOMETRY_UPLOAD_TURB_WARP_BIT, GEOM_INST_FLAG_TURB_WARP },
            { QR_GEOMETRY_UPLOAD_IGNORE_REFRACT_AFTER_REFRACT_BIT, GEOM_INST_FLAG_IGNORE_REFRACT_AFTER },
            { QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT, GEOM_INST_FLAG_ALPHA_TRANSMISSION },
            { QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT, GEOM_INST_FLAG_GLASS_CUTOUT },
            { QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT, GEOM_INST_FLAG_EMISSION_RAY_ONLY },
            { QR_GEOMETRY_UPLOAD_VERTEX_EMISSION_BIT, GEOM_INST_FLAG_VERTEX_EMISSION },
        };

        uint32_t flags = 0;

        for( const UploadFlagMapping &entry : kFlagMap )
        {
            if( info.flags & entry.uploadBit )
            {
                flags |= entry.instFlags;
            }
        }

        if( ShouldSmoothWaterGeometry( info ) )
        {
            flags &= ~( GEOM_INST_FLAG_GENERATE_NORMALS | GEOM_INST_FLAG_INVERTED_NORMALS );
        }

        if( info.flags & QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT )
        {
            flags |= GEOM_INST_FLAG_REFL_REFR_ALBEDO_MULT;
        }
        else if( info.flags & QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_ADD_BIT )
        {
            flags |= GEOM_INST_FLAG_REFL_REFR_ALBEDO_ADD;
        }

        if( geomFlags & VertexCollectorFilterTypeFlagBits::CF_STATIC_MOVABLE )
        {
            flags |= GEOM_INST_FLAG_IS_MOVABLE;
        }

        flags |= GetGeometryPassThroughFlags( info );

        return flags;
    }

    bool TransformPoint3x4( const float m[ 3 ][ 4 ], const float p[ 3 ], float out[ 3 ] ) noexcept
    {
        out[ 0 ] = m[ 0 ][ 0 ] * p[ 0 ] + m[ 0 ][ 1 ] * p[ 1 ] + m[ 0 ][ 2 ] * p[ 2 ] + m[ 0 ][ 3 ];
        out[ 1 ] = m[ 1 ][ 0 ] * p[ 0 ] + m[ 1 ][ 1 ] * p[ 1 ] + m[ 1 ][ 2 ] * p[ 2 ] + m[ 1 ][ 3 ];
        out[ 2 ] = m[ 2 ][ 0 ] * p[ 0 ] + m[ 2 ][ 1 ] * p[ 1 ] + m[ 2 ][ 2 ] * p[ 2 ] + m[ 2 ][ 3 ];
        return std::isfinite( out[ 0 ] ) && std::isfinite( out[ 1 ] ) && std::isfinite( out[ 2 ] );
    }

    void AccumulateVertexIntoBounds( const QrTransform& transform,
                                     const QrVertex&    vertex,
                                     VertexCollector::GeometryBounds& bounds ) noexcept
    {
        float wp[ 3 ] = {};
        if( !TransformPoint3x4( transform.matrix, vertex.position, wp ) )
        {
            return;
        }
        if( !bounds.valid )
        {
            for( int k = 0; k < 3; k++ )
            {
                bounds.aabbMin[ k ] = wp[ k ];
                bounds.aabbMax[ k ] = wp[ k ];
            }
            bounds.valid = true;
        }
        else
        {
            for( int k = 0; k < 3; k++ )
            {
                bounds.aabbMin[ k ] = std::min( bounds.aabbMin[ k ], wp[ k ] );
                bounds.aabbMax[ k ] = std::max( bounds.aabbMax[ k ], wp[ k ] );
            }
        }
        if( vertex.cluster != 0u && vertex.cluster != UINT32_MAX )
        {
            if( !bounds.hasCluster )
            {
                bounds.primaryCluster = vertex.cluster;
                bounds.hasCluster = true;
            }
            else if( bounds.primaryCluster != vertex.cluster )
            {
                bounds.primaryCluster = 0u;
                bounds.multiCluster = true;
            }
        }
    }

    VertexCollector::GeometryBounds ComputeStaticGeometryBounds( const QrGeometryUploadInfo& info ) noexcept
    {
        VertexCollector::GeometryBounds bounds = {};
        if( info.pVertices == nullptr || info.vertexCount == 0u )
        {
            return bounds;
        }
        if( info.indexCount != 0u && info.pIndices != nullptr )
        {
            for( uint32_t i = 0u; i < info.indexCount; i++ )
            {
                const uint32_t vIdx = info.pIndices[ i ];
                if( vIdx < info.vertexCount )
                {
                    AccumulateVertexIntoBounds( info.transform, info.pVertices[ vIdx ], bounds );
                }
            }
            return bounds;
        }
        for( uint32_t i = 0u; i < info.vertexCount; i++ )
        {
            AccumulateVertexIntoBounds( info.transform, info.pVertices[ i ], bounds );
        }
        return bounds;
    }
}

VertexCollector::VertexCollector( VkDevice                                  _device,
                                  const std::shared_ptr< MemoryAllocator >& _allocator,
                                  std::shared_ptr< GeomInfoManager >        _geomInfoManager,
                                  VkDeviceSize                              _bufferSize,
                                  VertexCollectorFilterTypeFlags            _filters )
    : device( _device )
    , filtersFlags( _filters )
    , geomInfoMgr( std::move( _geomInfoManager ) )
    , curVertexCount( 0 )
    , curIndexCount( 0 )
    , curPrimitiveCount( 0 )
    , curTransformCount( 0 )
    , mappedVertexData( nullptr )
    , mappedIndexData( nullptr )
    , mappedTransformData( nullptr )
    , nonMovableGeneration( NextNonMovableGeneration() )
{
    assert( filtersFlags != 0 );

    const bool isDynamic = ( filtersFlags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC ) != 0;

    vertexBufferByteSize = _bufferSize;
    indexBufferByteSize  = INDEX_BUFFER_SIZE;

    // NVRHI copies dynamic geometry from staging into its own per-slot buffers, so dynamic
    // collectors skip device-local vertex/index/transform allocations (~172 MiB).
    if( !isDynamic )
    {
        vertBuffer       = std::make_shared< Buffer >();
        indexBuffer      = std::make_shared< Buffer >();
        transformsBuffer = std::make_shared< Buffer >();

        const VkBufferUsageFlags transferUsage = VK_BUFFER_USAGE_TRANSFER_DST_BIT;

        vertBuffer->Init(
            _allocator, _bufferSize,
            transferUsage | VK_BUFFER_USAGE_VERTEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            "Static Vertices data buffer");

        indexBuffer->Init(
            _allocator, INDEX_BUFFER_SIZE,
            transferUsage | VK_BUFFER_USAGE_INDEX_BUFFER_BIT | VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            "Static Index data buffer");

        transformsBuffer->Init(
            _allocator, TRANSFORM_BUFFER_SIZE,
            transferUsage | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT | VK_BUFFER_USAGE_ACCELERATION_STRUCTURE_BUILD_INPUT_READ_ONLY_BIT_KHR,
            VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT,
            "Static BLAS transforms buffer");

        vertexBufferBaseAddress     = vertBuffer->GetAddress();
        indexBufferBaseAddress      = indexBuffer->GetAddress();
        transformsBufferBaseAddress = transformsBuffer->GetAddress();
    }

    InitStagingBuffers( _allocator );
    InitFilters( filtersFlags );
    localBounds.reserve( 1024 );
}

VertexCollector::VertexCollector( const std::shared_ptr< const VertexCollector >& _src,
                                  const std::shared_ptr< MemoryAllocator >&       _allocator )
    : device( _src->device )
    , filtersFlags( _src->filtersFlags )
    , vertBuffer( _src->vertBuffer )
    , indexBuffer( _src->indexBuffer )
    , transformsBuffer( _src->transformsBuffer )
    , geomInfoMgr( _src->geomInfoMgr )
    , curVertexCount( 0 )
    , curIndexCount( 0 )
    , curPrimitiveCount( 0 )
    , curTransformCount( 0 )
    , mappedVertexData( nullptr )
    , mappedIndexData( nullptr )
    , mappedTransformData( nullptr )
    , vertexBufferByteSize( _src->vertexBufferByteSize )
    , indexBufferByteSize( _src->indexBufferByteSize )
    , vertexBufferBaseAddress( _src->vertexBufferBaseAddress )
    , indexBufferBaseAddress( _src->indexBufferBaseAddress )
    , transformsBufferBaseAddress( _src->transformsBufferBaseAddress )
    , nonMovableGeneration( NextNonMovableGeneration() )
{
    InitStagingBuffers( _allocator );
    InitFilters( filtersFlags );
    localBounds.reserve( 1024 );
}

VertexCollector::VertexCollector( HostMemoryTestTag,
                                  VertexCollectorFilterTypeFlags   _filters,
                                  std::shared_ptr< GeomInfoManager > _geomInfoManager,
                                  uint32_t                         maxVertexCount,
                                  uint32_t                         maxIndexCount )
    : device( VK_NULL_HANDLE )
    , filtersFlags( _filters )
    , geomInfoMgr( std::move( _geomInfoManager ) )
    , curVertexCount( 0 )
    , curIndexCount( 0 )
    , curPrimitiveCount( 0 )
    , curTransformCount( 0 )
    , mappedVertexData( nullptr )
    , mappedIndexData( nullptr )
    , mappedTransformData( nullptr )
    , vertexBufferByteSize( static_cast< VkDeviceSize >( maxVertexCount ) * sizeof( ShVertex ) )
    , indexBufferByteSize( static_cast< VkDeviceSize >( maxIndexCount ) * sizeof( uint32_t ) )
    , vertexBufferBaseAddress( 0x10000000ull )
    , indexBufferBaseAddress( 0x20000000ull )
    , transformsBufferBaseAddress( 0x30000000ull )
    , hostVertices( std::make_unique< ShVertex[] >( maxVertexCount ) )
    , hostIndices( std::make_unique< uint32_t[] >( maxIndexCount ) )
    , hostTransforms( std::make_unique< VkTransformMatrixKHR[] >( MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT ) )
    , nonMovableGeneration( NextNonMovableGeneration() )
{
    assert( filtersFlags != 0 );
    mappedVertexData    = hostVertices.get();
    mappedIndexData     = hostIndices.get();
    mappedTransformData = hostTransforms.get();
    InitFilters( filtersFlags );
    localBounds.reserve( 1024 );
}

void VertexCollector::InitStagingBuffers( const std::shared_ptr< MemoryAllocator >& allocator )
{
    const bool isDynamic = ( filtersFlags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC ) != 0;

    assert( vertexBufferByteSize > 0 );
    assert( indexBufferByteSize > 0 );
    assert( isDynamic || ( vertBuffer && vertBuffer->GetSize() == vertexBufferByteSize ) );
    assert( isDynamic || ( indexBuffer && indexBuffer->GetSize() == indexBufferByteSize ) );
    assert( isDynamic || ( transformsBuffer && transformsBuffer->GetSize() == TRANSFORM_BUFFER_SIZE ) );
    assert( geomInfoMgr );

    const VkMemoryPropertyFlags vertPreferred =
        isDynamic ? 0u : VK_MEMORY_PROPERTY_HOST_CACHED_BIT;

    stagingVertBuffer.Init( allocator,
                            vertexBufferByteSize,
                            VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                            isDynamic
                                ? "Dynamic Vertices data staging buffer"
                                : "Static Vertices data staging buffer",
                            vertPreferred );

    stagingIndexBuffer.Init( allocator,
                             indexBufferByteSize,
                             VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                             isDynamic
                                 ? "Dynamic Index data staging buffer"
                                 : "Static Index data staging buffer" );

    stagingTransformsBuffer.Init( allocator,
                                  TRANSFORM_BUFFER_SIZE,
                                  VK_BUFFER_USAGE_TRANSFER_SRC_BIT | VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                  VK_MEMORY_PROPERTY_HOST_VISIBLE_BIT | VK_MEMORY_PROPERTY_HOST_COHERENT_BIT,
                                  isDynamic
                                      ? "Dynamic BLAS transforms staging buffer"
                                      : "Static BLAS transforms staging buffer" );

    if( isDynamic )
    {
        vertexBufferBaseAddress     = stagingVertBuffer.GetAddress();
        indexBufferBaseAddress      = stagingIndexBuffer.GetAddress();
        transformsBufferBaseAddress = stagingTransformsBuffer.GetAddress();
    }

    mappedVertexData    = static_cast< ShVertex* >( stagingVertBuffer.Map() );
    mappedIndexData     = static_cast< uint32_t* >( stagingIndexBuffer.Map() );
    mappedTransformData = static_cast< VkTransformMatrixKHR* >( stagingTransformsBuffer.Map() );
}

VertexCollector::~VertexCollector()
{
    if( stagingVertBuffer.IsInitted() )
    {
        stagingVertBuffer.TryUnmap();
    }
    if( stagingIndexBuffer.IsInitted() )
    {
        stagingIndexBuffer.TryUnmap();
    }
    if( stagingTransformsBuffer.IsInitted() )
    {
        stagingTransformsBuffer.TryUnmap();
    }
}

void VertexCollector::BeginCollecting( bool isStatic )
{
    assert( curVertexCount == 0 && curIndexCount == 0 && curPrimitiveCount == 0 );
    assert( ( isStatic && geomInfoMgr->GetStaticCount() == 0 ) ||
            ( !isStatic && geomInfoMgr->GetDynamicCount() == 0 ) );
    assert( GetAllGeometryCount() == 0 );
    hasSubdDynamicEntries = false;
    nonSubdVertexSpans.clear();
    nonSubdIndexSpans.clear();
}

ShGeometryInstance VertexCollector::BuildGeometryInstance(
    const QrGeometryUploadInfo&            info,
    VertexCollectorFilterTypeFlags         geomFlags,
    std::span< const MaterialTextures, 3 > materials,
    uint32_t                               baseVertexIndex,
    uint32_t                               baseIndexIndex,
    uint32_t                               vertexCount,
    uint32_t                               indexCount )
{
    ShGeometryInstance geomInfo = {};
    geomInfo.baseVertexIndex    = baseVertexIndex;
    geomInfo.baseIndexIndex     = baseIndexIndex;
    geomInfo.vertexCount        = vertexCount;
    geomInfo.indexCount         = indexCount;
    geomInfo.defaultRoughness   = std::clamp( info.defaultRoughness, 0.0f, 1.0f );
    geomInfo.defaultMetallicity = std::clamp( info.defaultMetallicity, 0.0f, 1.0f );
    geomInfo.defaultEmission    = SanitizeDefaultEmission( info.defaultEmission );

    Matrix::ToMat4Transposed( geomInfo.model, info.transform );

    geomInfo.flags = GetMaterialsBlendFlags( info.layerBlendingTypes, MATERIALS_MAX_LAYER_COUNT ) |
                     GetGeometryInstanceUploadFlags( info, geomFlags );
    const bool hasActualRayOnlyEmission =
        ( geomInfo.defaultEmission > 0.0f ) || materials[ 0 ].hasEmissive;
    if( !hasActualRayOnlyEmission )
    {
        geomInfo.flags &= ~uint32_t( GEOM_INST_FLAG_EMISSION_RAY_ONLY );
    }
    ApplySubsurfaceInstanceParams( info, geomInfo );

    static_assert( sizeof( QrLayeredMaterial ) / sizeof( QrMaterial ) == MATERIALS_MAX_LAYER_COUNT,
                   "Layer count mismatch with ShGeometryInstance" );
    {
        geomInfo.materials0A = materials[ 0 ].indices[ 0 ];
        geomInfo.materials0B = materials[ 0 ].indices[ 1 ];
        geomInfo.materials0C = materials[ 0 ].indices[ 2 ];

        geomInfo.materials1A = materials[ 1 ].indices[ 0 ];
        geomInfo.materials1B = materials[ 1 ].indices[ 1 ];

        geomInfo.materials2A = materials[ 2 ].indices[ 0 ];
        geomInfo.materials2B = materials[ 2 ].indices[ 1 ];
    }

    for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
    {
        memcpy( geomInfo.materialColors[ layer ],
                info.layerColors[ layer ].data,
                sizeof( info.layerColors[ layer ].data ) );
    }

    ApplyWaterInstanceParams( info, geomInfo );

    geomInfo.portalIndex     = PackPortalIndexField( info );
    if( ( info.flags & QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT ) != 0u )
    {
        geomInfo.portalIndex |= PORTAL_FLAG_SUBD_BAKED_NORMALS;
        geomInfo.flags &= ~uint32_t( GEOM_INST_FLAG_GENERATE_NORMALS );
    }
    geomInfo.clusterOverride = info.clusterOverride;
    return geomInfo;
}

bool VertexCollector::ShouldTrackLocalBounds( VertexCollectorFilterTypeFlags geomFlags ) noexcept
{
    using FT = VertexCollectorFilterTypeFlagBits;
    return ( geomFlags & ( FT::CF_DYNAMIC | FT::CF_STATIC_MOVABLE ) ) != 0 &&
           ( geomFlags & ( FT::PV_FIRST_PERSON | FT::PV_FIRST_PERSON_VIEWER ) ) == 0;
}

void VertexCollector::BuildAsGeometryDescriptor(
    VertexCollectorFilterTypeFlags            geomFlags,
    const QrGeometryUploadInfo&               info,
    const DynamicGeometryReservation&         reservation,
    VkAccelerationStructureGeometryKHR&       outGeom,
    VkAccelerationStructureBuildRangeInfoKHR& outRange ) const noexcept
{
    using FT = VertexCollectorFilterTypeFlagBits;

    outGeom              = {};
    outGeom.sType        = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_KHR;
    outGeom.geometryType = VK_GEOMETRY_TYPE_TRIANGLES_KHR;
    outGeom.flags        = ( geomFlags & FT::PT_OPAQUE )
                               ? VK_GEOMETRY_OPAQUE_BIT_KHR
                               : VK_GEOMETRY_NO_DUPLICATE_ANY_HIT_INVOCATION_BIT_KHR;

    VkAccelerationStructureGeometryTrianglesDataKHR& trData = outGeom.geometry.triangles;
    trData.sType         = VK_STRUCTURE_TYPE_ACCELERATION_STRUCTURE_GEOMETRY_TRIANGLES_DATA_KHR;
    trData.vertexFormat  = VK_FORMAT_R32G32B32_SFLOAT;
    trData.maxVertex     = info.vertexCount;
    trData.vertexData.deviceAddress =
        vertexBufferBaseAddress + reservation.baseVertexIndex * sizeof( ShVertex ) + offsetof( ShVertex, posX );
    trData.vertexStride = sizeof( ShVertex );
    trData.transformData.deviceAddress =
        transformsBufferBaseAddress + reservation.transformIndex * sizeof( VkTransformMatrixKHR );

    if( reservation.useIndices )
    {
        trData.indexType               = VK_INDEX_TYPE_UINT32;
        trData.indexData.deviceAddress = indexBufferBaseAddress + reservation.baseIndexIndex * sizeof( uint32_t );
    }
    else
    {
        trData.indexType = VK_INDEX_TYPE_NONE_KHR;
        trData.indexData = {};
    }

    const uint32_t primitiveCount =
        reservation.useIndices ? ( info.indexCount / 3u ) : ( info.vertexCount / 3u );
    outRange                 = {};
    outRange.primitiveCount  = primitiveCount;
    outRange.primitiveOffset = 0;
    outRange.firstVertex     = 0;
    outRange.transformOffset = 0;
}

bool VertexCollector::TryPrepareGeometrySlice(
    const VertexCollectorFilter* filter,
    VertexCollectorFilterTypeFlags geomFlags,
    const QrGeometryUploadInfo&  info,
    PreparedReservationSlice&    outSlice,
    uint32_t                     ringCount ) const noexcept
{
    const bool isDynamic = ( geomFlags & VertexCollectorFilterTypeFlagBits::CF_DYNAMIC ) != 0u;

    if( filter->GetGeometryCount() + 1u >= VertexCollectorFilterTypeFlags_GetAmountInGlobalArray( geomFlags ) )
    {
        if( !isDynamic )
        {
            assert( false && "Too many geometries in a group" );
        }
        return false;
    }

    const uint32_t maxVertexCount = static_cast< uint32_t >( vertexBufferByteSize / sizeof( ShVertex ) );
    const uint32_t maxIndexCount  = static_cast< uint32_t >( indexBufferByteSize / sizeof( uint32_t ) );

    const uint32_t vertIndex      = AlignUpBy3( curVertexCount );
    const uint32_t indIndex       = AlignUpBy3( curIndexCount );
    const uint32_t transformIndex = curTransformCount;

    const bool     useIndices     = info.indexCount != 0 && info.pIndices != nullptr;
    const uint32_t primitiveCount = useIndices ? info.indexCount / 3u : info.vertexCount / 3u;

    const uint32_t ringStride      = ( ringCount > 1u ) ? AlignUpBy3( info.vertexCount ) : info.vertexCount;
    const uint64_t nextVertexCount = uint64_t( vertIndex ) + uint64_t( ringCount ) * uint64_t( ringStride );
    const uint64_t nextIndexCount  = uint64_t( indIndex ) + ( useIndices ? info.indexCount : 0u );

    if( nextVertexCount > maxVertexCount || nextIndexCount > maxIndexCount ||
        transformIndex >= MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT )
    {
        if( !isDynamic )
        {
            assert( 0 );
        }
        return false;
    }

    DynamicGeometryReservation& res = outSlice.reservation;
    res                             = {};
    res.baseVertexIndex             = vertIndex;
    res.baseIndexIndex              = useIndices ? indIndex : UINT32_MAX;
    res.transformIndex              = transformIndex;
    res.vertexCount                 = info.vertexCount;
    res.indexCount                  = useIndices ? info.indexCount : UINT32_MAX;
    res.useIndices                  = useIndices;
    outSlice.nextVertexCount        = static_cast< uint32_t >( nextVertexCount );
    outSlice.nextIndexCount         = static_cast< uint32_t >( nextIndexCount );
    outSlice.primitiveCount         = primitiveCount;
    outSlice.ringStride             = ringStride;
    return true;
}

void VertexCollector::CommitPreparedGeometrySlice( const PreparedReservationSlice& slice ) noexcept
{
    curVertexCount     = slice.nextVertexCount;
    curIndexCount      = slice.nextIndexCount;
    curPrimitiveCount += slice.primitiveCount;
    curTransformCount += 1u;
}

namespace
{
void AppendCopySpan( std::vector< VertexCollector::NonSubdividedCopySpan >& spans,
                     uint32_t                                                offset,
                     uint32_t                                                count )
{
    if( count == 0u )
    {
        return;
    }
    if( !spans.empty() && spans.back().offset + spans.back().count == offset )
    {
        spans.back().count += count;
    }
    else
    {
        spans.push_back( { offset, count } );
    }
}
} // namespace

bool VertexCollector::TryReserveDynamicGeometry(
    uint32_t                           frameIndex,
    const QrGeometryUploadInfo&        info,
    const rhi::DynamicDirtyLocalBounds *precomputedBounds,
    DynamicGeometryReservation&        outReservation,
    const GeometryBounds*              precomputedWorldBounds,
    bool                               isGpuSubd )
{
    using FT = VertexCollectorFilterTypeFlagBits;
    const VertexCollectorFilterTypeFlags geomFlags =
        VertexCollectorFilterTypeFlags_GetForGeometry( info );
    assert( ( geomFlags & FT::CF_DYNAMIC ) != 0 );

    VertexCollectorFilter* const filter = GetFilterByFlags( geomFlags );
    PreparedReservationSlice     slice  = {};
    if( !TryPrepareGeometrySlice( filter, geomFlags, info, slice ) )
    {
        return false;
    }

    if( !geomInfoMgr->CanReserveDynamicGeomInfo( frameIndex ) )
    {
        return false;
    }

    VkAccelerationStructureGeometryKHR       geom      = {};
    VkAccelerationStructureBuildRangeInfoKHR rangeInfo = {};
    BuildAsGeometryDescriptor( geomFlags, info, slice.reservation, geom, rangeInfo );

    const uint32_t localIndex = filter->ReserveSlot( geom, rangeInfo, slice.primitiveCount );
    if( !geomInfoMgr->TryReserveDynamicGeomInfo(
            frameIndex, info.uniqueID, localIndex, geomFlags, slice.reservation ) )
    {
        return false;
    }

    CommitPreparedGeometrySlice( slice );
    if( isGpuSubd )
    {
        hasSubdDynamicEntries = true;
    }
    else
    {
        AppendCopySpan( nonSubdVertexSpans, slice.reservation.baseVertexIndex, slice.reservation.vertexCount );
        if( slice.reservation.useIndices )
        {
            AppendCopySpan( nonSubdIndexSpans, slice.reservation.baseIndexIndex, slice.reservation.indexCount );
        }
    }
    outReservation = slice.reservation;

    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( geomFlags );
    if( precomputedWorldBounds != nullptr && precomputedWorldBounds->valid &&
        flagsId < MAX_TOP_LEVEL_INSTANCE_COUNT )
    {
        auto& boundsVec = staticGeomBoundsByFilterId[ flagsId ];
        if( boundsVec.size() <= localIndex )
        {
            boundsVec.resize( static_cast< size_t >( localIndex ) + 1u );
        }
        boundsVec[ localIndex ] = *precomputedWorldBounds;
    }

    if( precomputedBounds != nullptr && precomputedBounds->valid &&
        ShouldTrackLocalBounds( geomFlags ) && info.vertexCount != 0u )
    {
        localBounds.push_back( { outReservation.baseVertexIndex, info.vertexCount, *precomputedBounds } );
    }

    return true;
}

// Thread-safe for concurrent calls on the same frameIndex when each caller holds a disjoint
// DynamicGeometryReservation with a unique per-frame info.uniqueID (and prevFrame tables remain
// immutable). Writes land in disjoint staging slices / matchPrev / frameInfo slots; shared flags
// and watermarks use atomics, and water normal smoothing uses thread_local scratch buffers.
void VertexCollector::PopulateDynamicGeometry(
    uint32_t                               frameIndex,
    const QrGeometryUploadInfo&            info,
    std::span< const MaterialTextures, 3 > materials,
    const DynamicGeometryReservation&      reservation,
    bool                                   waterNormalsPreSmoothed )
{
    assert( mappedVertexData != nullptr );
    CopyDataToStaging( info, reservation.baseVertexIndex, waterNormalsPreSmoothed );

    if( reservation.useIndices )
    {
        assert( mappedIndexData != nullptr );
        memcpy( mappedIndexData + reservation.baseIndexIndex,
                info.pIndices,
                info.indexCount * sizeof( uint32_t ) );
    }

    static_assert( sizeof( QrTransform ) == sizeof( VkTransformMatrixKHR ),
                   "QrTransform and VkTransformMatrixKHR must have the same structure to be used in AS building" );
    assert( mappedTransformData != nullptr );
    memcpy( mappedTransformData + reservation.transformIndex,
            &info.transform,
            sizeof( VkTransformMatrixKHR ) );

    ShGeometryInstance geomInfo = BuildGeometryInstance(
        info,
        reservation.geomFlags,
        materials,
        reservation.baseVertexIndex,
        reservation.baseIndexIndex,
        reservation.vertexCount,
        reservation.indexCount );

    if( ( geomInfo.flags & GEOM_INST_FLAG_SUBSURFACE ) != 0u )
    {
        hasSubsurfaceGeometries.store( true, std::memory_order_relaxed );
    }
    RecordFeatureMask( reservation.geomFlags, geomInfo.flags );
    TrackIndexedGenNormalsRange( geomInfo );

    geomInfoMgr->PopulateDynamicGeomInfo( frameIndex, info.uniqueID, reservation, geomInfo );
}

void VertexCollector::PopulateDynamicGeometryGpuSubd(
    uint32_t                               frameIndex,
    const QrGeometryUploadInfo&            info,
    std::span< const MaterialTextures, 3 > materials,
    const DynamicGeometryReservation&      reservation,
    bool                                   bakedNormalBasis )
{
    static_assert( sizeof( QrTransform ) == sizeof( VkTransformMatrixKHR ),
                   "QrTransform and VkTransformMatrixKHR must have the same structure to be used in AS building" );
    assert( mappedTransformData != nullptr );
    memcpy( mappedTransformData + reservation.transformIndex,
            &info.transform,
            sizeof( VkTransformMatrixKHR ) );

    ShGeometryInstance geomInfo = BuildGeometryInstance(
        info,
        reservation.geomFlags,
        materials,
        reservation.baseVertexIndex,
        reservation.baseIndexIndex,
        reservation.vertexCount,
        reservation.indexCount );
    geomInfo.flags &= ~uint32_t( GEOM_INST_FLAG_GENERATE_NORMALS );
    if( bakedNormalBasis )
    {
        geomInfo.portalIndex |= PORTAL_FLAG_SUBD_BAKED_NORMALS;
    }

    if( ( geomInfo.flags & GEOM_INST_FLAG_SUBSURFACE ) != 0u )
    {
        hasSubsurfaceGeometries.store( true, std::memory_order_relaxed );
    }
    RecordFeatureMask( reservation.geomFlags, geomInfo.flags );

    geomInfoMgr->PopulateDynamicGeomInfo( frameIndex, info.uniqueID, reservation, geomInfo );
}

void VertexCollector::RegisterLiquidWaveGeomSlot( VertexCollectorFilterTypeFlags geomFlags,
                                                  uint32_t                       localIndex,
                                                  uint32_t                       vertIndex,
                                                  uint32_t                       ringStride,
                                                  LiquidWaveGeomSlotMeta*        outSlotMeta )
{
    const LiquidWaveGeomSlotMeta meta = {
        .filter             = geomFlags,
        .filterGeomIndex    = localIndex,
        .baseSlot0Vertex    = vertIndex,
        .ringStrideVertices = ringStride,
    };
    const uint64_t slotKey = ( uint64_t( geomFlags ) << 32u ) | uint64_t( localIndex );
    liquidWaveGeomSlots[ slotKey ]      = meta;
    liquidWaveBaseToStride[ vertIndex ] = ringStride;
    if( outSlotMeta != nullptr )
    {
        *outSlotMeta = meta;
    }
}

uint32_t VertexCollector::FinalizeStaticGeometryUpload( uint32_t                               frameIndex,
                                                        const QrGeometryUploadInfo&            info,
                                                        std::span< const MaterialTextures, 3 > materials,
                                                        bool                                   waterNormalsPreSmoothed,
                                                        uint32_t                               ringCount,
                                                        LiquidWaveGeomSlotMeta*                outSlotMeta )
{
    typedef VertexCollectorFilterTypeFlagBits FT;
    const VertexCollectorFilterTypeFlags      geomFlags =
        VertexCollectorFilterTypeFlags_GetForGeometry( info );
    VertexCollectorFilter* const filter = GetFilterByFlags( geomFlags );
    PreparedReservationSlice     slice  = {};
    if( !TryPrepareGeometrySlice( filter, geomFlags, info, slice, ringCount ) )
    {
        return UINT32_MAX;
    }
    if( geomInfoMgr->GetCount() + 1 > MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT )
    {
        assert( 0 );
        return UINT32_MAX;
    }

    CommitPreparedGeometrySlice( slice );
    const DynamicGeometryReservation& res = slice.reservation;

    assert( stagingVertBuffer.IsMapped() );
    for( uint32_t r = 0u; r < ringCount; r++ )
    {
        CopyDataToStaging( info, res.baseVertexIndex + r * slice.ringStride, waterNormalsPreSmoothed );
    }
    RecordLocalBounds( geomFlags, info, res.baseVertexIndex );

    if( res.useIndices )
    {
        assert( stagingIndexBuffer.IsMapped() );
        memcpy( mappedIndexData + res.baseIndexIndex, info.pIndices, info.indexCount * sizeof( uint32_t ) );
    }

    static_assert( sizeof( QrTransform ) == sizeof( VkTransformMatrixKHR ),
                   "QrTransform and VkTransformMatrixKHR must have the same structure to be used "
                   "in AS building" );
    memcpy( mappedTransformData + res.transformIndex, &info.transform, sizeof( VkTransformMatrixKHR ) );

    VkAccelerationStructureGeometryKHR       geom      = {};
    VkAccelerationStructureBuildRangeInfoKHR rangeInfo = {};
    BuildAsGeometryDescriptor( geomFlags, info, res, geom, rangeInfo );

    const uint32_t localIndex = filter->ReserveSlot( geom, rangeInfo, slice.primitiveCount );
    RecordStaticGeometryBounds( geomFlags, localIndex, info );

    ShGeometryInstance geomInfo = BuildGeometryInstance(
        info, geomFlags, materials,
        res.baseVertexIndex,
        res.baseIndexIndex,
        res.vertexCount,
        res.indexCount );

    if( ( geomInfo.flags & GEOM_INST_FLAG_SUBSURFACE ) != 0u )
    {
        hasSubsurfaceGeometries.store( true, std::memory_order_relaxed );
    }
    RecordFeatureMask( geomFlags, geomInfo.flags );
    TrackIndexedGenNormalsRange( geomInfo );

    const uint32_t simpleIndex = geomInfoMgr->WriteGeomInfo( frameIndex, info.uniqueID, localIndex, geomFlags, geomInfo );

    if( ringCount > 1u )
    {
        RegisterLiquidWaveGeomSlot( geomFlags, localIndex, res.baseVertexIndex, slice.ringStride, outSlotMeta );
    }

    if( ( geomFlags & FT::CF_STATIC_NON_MOVABLE ) != 0 )
    {
        nonMovableGeneration = NextNonMovableGeneration();
    }

    RecordStaticGeomMaterialState( simpleIndex, geomFlags, info, materials[ 0 ].hasEmissive );
    TrackStaticMaterialDependencies( simpleIndex, info, materials, res.transformIndex );

    return simpleIndex;
}

uint32_t VertexCollector::AddStaticLiquidGeometry( uint32_t                               frameIndex,
                                                   const QrGeometryUploadInfo&            info,
                                                   std::span< const MaterialTextures, 3 > materials,
                                                   LiquidWaveGeomSlotMeta&                outSlotMeta )
{
    return FinalizeStaticGeometryUpload( frameIndex, info, materials, true, 3u, &outSlotMeta );
}

uint32_t VertexCollector::AddGeometry( uint32_t                               frameIndex,
                                       const QrGeometryUploadInfo&            info,
                                       std::span< const MaterialTextures, 3 > materials,
                                       bool                                   waterNormalsPreSmoothed )
{
    typedef VertexCollectorFilterTypeFlagBits FT;
    const VertexCollectorFilterTypeFlags      geomFlags =
        VertexCollectorFilterTypeFlags_GetForGeometry( info );

    const bool collectStatic = geomFlags & ( FT::CF_STATIC_NON_MOVABLE | FT::CF_STATIC_MOVABLE );
    if( !collectStatic )
    {
        rhi::DynamicDirtyLocalBounds bounds = {};
        if( ShouldTrackLocalBounds( geomFlags ) && info.vertexCount > 0u )
        {
            bounds = rhi::ComputeDynamicDirtyLocalBounds( info.pVertices, info.vertexCount );
        }
        DynamicGeometryReservation reservation = {};
        if( !TryReserveDynamicGeometry( frameIndex, info, bounds.valid ? &bounds : nullptr, reservation ) )
        {
            return UINT32_MAX;
        }
        PopulateDynamicGeometry( frameIndex, info, materials, reservation, waterNormalsPreSmoothed );
        return reservation.simpleIndex;
    }

    return FinalizeStaticGeometryUpload( frameIndex, info, materials, waterNormalsPreSmoothed, 1u, nullptr );
}

void VertexCollector::RecordStaticGeomMaterialState( uint32_t                       simpleIndex,
                                                     VertexCollectorFilterTypeFlags geomFlags,
                                                     const QrGeometryUploadInfo&    info,
                                                     bool                           layer0HasEmissive )
{
    if( simpleIndex >= staticGeomStates.size() )
    {
        staticGeomStates.resize( size_t( simpleIndex ) + 1u );
    }

    StaticGeomMaterialState& state = staticGeomStates[ simpleIndex ];
    state.boundMaterials           = info.geomMaterial;
    state.passThroughType          = info.passThroughType;
    state.uploadFlags              = info.flags;
    for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
    {
        state.layerColors[ layer ]        = info.layerColors[ layer ];
        state.layerBlendingTypes[ layer ] = info.layerBlendingTypes[ layer ];
    }
    state.defaultRoughness   = std::clamp( info.defaultRoughness, 0.0f, 1.0f );
    state.defaultMetallicity = std::clamp( info.defaultMetallicity, 0.0f, 1.0f );
    state.defaultEmission    = SanitizeDefaultEmission( info.defaultEmission );
    state.subsurfaceColor    = info.subsurfaceColor;
    state.subsurfaceRadius   = info.subsurfaceRadius;
    state.subsurfaceStrength = info.subsurfaceStrength;
    state.waterParams        = info.waterParams;
    state.geomFlags          = geomFlags;
    state.layer0HasEmissive  = layer0HasEmissive;
}

void VertexCollector::TrackStaticMaterialDependencies( uint32_t                               simpleIndex,
                                                       const QrGeometryUploadInfo&            info,
                                                       std::span< const MaterialTextures, 3 > materials,
                                                       uint32_t                               transformIndex )
{
    (void)materials;
    for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
    {
        const QrMaterial mat = info.geomMaterial.layerMaterials[ layer ];
        if( mat != QR_NO_MATERIAL )
        {
            AddMaterialDependency( simpleIndex, layer, mat );
        }
    }

    simpleIndexToTransformIndex[ simpleIndex ] = transformIndex;
}

uint32_t VertexCollector::ComputeGeometryFeatureMask(
    VertexCollectorFilterTypeFlags filter,
    uint32_t                       geomInstFlags ) noexcept
{
    using FT = VertexCollectorFilterTypeFlagBits;
    constexpr uint32_t kGlassFilter = static_cast< uint32_t >( FT::PT_GLASS );
    constexpr uint32_t kAlphaTestedFilter = static_cast< uint32_t >( FT::PT_ALPHA_TESTED );
    constexpr uint32_t kRefractFilter = static_cast< uint32_t >( FT::PT_REFRACT );
    constexpr uint32_t kReflRefrGeomMask =
        GEOM_INST_FLAG_REFLECT | GEOM_INST_FLAG_REFRACT | GEOM_INST_FLAG_PORTAL |
        GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_GLASS |
        GEOM_INST_FLAG_MEDIA_TYPE_ACID;
    constexpr uint32_t kWaterAcidMask =
        GEOM_INST_FLAG_MEDIA_TYPE_WATER | GEOM_INST_FLAG_MEDIA_TYPE_ACID;

    uint32_t mask = 0u;
    const bool isGlass =
        ( geomInstFlags & GEOM_INST_FLAG_MEDIA_TYPE_GLASS ) != 0u ||
        ( filter & kGlassFilter ) == kGlassFilter;
    if( isGlass )
    {
        mask |= SCENE_FEATURE_HAS_GLASS | SCENE_FEATURE_HAS_REFL_REFR;
    }
    if( ( filter & kAlphaTestedFilter ) == kAlphaTestedFilter && !isGlass )
    {
        mask |= SCENE_FEATURE_HAS_ALPHA_TESTED;
    }
    if( ( geomInstFlags & kReflRefrGeomMask ) != 0u || ( filter & kRefractFilter ) != 0u )
    {
        mask |= SCENE_FEATURE_HAS_REFL_REFR;
    }
    if( ( geomInstFlags & GEOM_INST_FLAG_SUBSURFACE ) != 0u )
    {
        mask |= SCENE_FEATURE_HAS_SUBSURFACE;
    }
    if( ( geomInstFlags & kWaterAcidMask ) != 0u )
    {
        mask |= SCENE_FEATURE_HAS_WATER_OR_ACID;
    }
    return mask;
}

void VertexCollector::RecordFeatureMask(
    VertexCollectorFilterTypeFlags geomFlags,
    uint32_t                       geomInstFlags ) noexcept
{
    const uint32_t bits = ComputeGeometryFeatureMask( geomFlags, geomInstFlags );
    if( ( uploadedFeatureMask.load( std::memory_order_relaxed ) & bits ) != bits )
    {
        uploadedFeatureMask.fetch_or( bits, std::memory_order_relaxed );
    }
}

void VertexCollector::TrackIndexedGenNormalsRange( const ShGeometryInstance& geomInfo ) noexcept
{
    if( ( geomInfo.flags & GEOM_INST_FLAG_GENERATE_NORMALS ) == 0u ||
        geomInfo.baseIndexIndex == UINT32_MAX ||
        geomInfo.vertexCount == 0u )
    {
        return;
    }

    const uint32_t endVertex = geomInfo.baseVertexIndex + geomInfo.vertexCount;
    uint32_t       prevMax   = maxIndexedGenNormalsVertexEnd.load( std::memory_order_relaxed );
    while( endVertex > prevMax &&
           !maxIndexedGenNormalsVertexEnd.compare_exchange_weak(
               prevMax, endVertex, std::memory_order_relaxed, std::memory_order_relaxed ) )
    {
    }
}

void VertexCollector::CopyDataToStaging(const QrGeometryUploadInfo &info, uint32_t vertIndex, bool waterNormalsPreSmoothed)
{
    assert( ( uint64_t( vertIndex ) + info.vertexCount ) * sizeof( ShVertex ) <= vertexBufferByteSize );

    ShVertex* const pDst = &mappedVertexData[ vertIndex ];

    static_assert( std::is_same_v< decltype( info.pVertices ), const QrVertex* > );
    static_assert( sizeof( ShVertex ) == 52 );
    static_assert( offsetof( ShVertex, posX ) == 0 );
    static_assert( offsetof( ShVertex, posY ) == 4 );
    static_assert( offsetof( ShVertex, posZ ) == 8 );
    static_assert( offsetof( ShVertex, packedNormal ) == 12 );

    const bool transformUv = ( info.flags & QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT ) != 0u;
    const bool smoothWater = !waterNormalsPreSmoothed && ShouldSmoothWaterGeometry( info );

    if( smoothWater )
    {
        thread_local std::vector< WaterVec3 > s_normals;
        ComputeWaterSmoothNormals( info, s_normals );
        for( uint32_t i = 0; i < info.vertexCount; i++ )
        {
            ShVertex v     = PackQrVertexToShVertex( info.pVertices[ i ] );
            v.packedNormal = PackOctNormalSnorm16( s_normals[ i ].x, s_normals[ i ].y, s_normals[ i ].z );
            if( transformUv )
            {
                ApplyShVertexTexCoordTransform( v, info.texCoordScale, info.texCoordOffset );
            }
            pDst[ i ] = v;
        }
    }
    else if( transformUv )
    {
        for( uint32_t i = 0; i < info.vertexCount; i++ )
        {
            ShVertex v = PackQrVertexToShVertex( info.pVertices[ i ] );
            ApplyShVertexTexCoordTransform( v, info.texCoordScale, info.texCoordOffset );
            pDst[ i ] = v;
        }
    }
    else
    {
        for( uint32_t i = 0; i < info.vertexCount; i++ )
        {
            pDst[ i ] = PackQrVertexToShVertex( info.pVertices[ i ] );
        }
    }
}

void VertexCollector::RecordLocalBounds( VertexCollectorFilterTypeFlags geomFlags,
                                         const QrGeometryUploadInfo&    info,
                                         uint32_t                       vertIndex )
{
    // Cache local-space AABB + centroid in system RAM while info.pVertices is hot in L1 cache so
    // UpdateDirtyDynamicAabbs never reads back from uncached write-combined staging memory.
    if( !ShouldTrackLocalBounds( geomFlags ) || info.vertexCount == 0u )
    {
        return;
    }
    const rhi::DynamicDirtyLocalBounds bounds =
        rhi::ComputeDynamicDirtyLocalBounds( info.pVertices, info.vertexCount );
    if( bounds.valid )
    {
        localBounds.push_back( { vertIndex, info.vertexCount, bounds } );
    }
}

void VertexCollector::RecordStaticGeometryBounds( VertexCollectorFilterTypeFlags geomFlags,
                                                  uint32_t                       localIndex,
                                                  const QrGeometryUploadInfo&    info )
{
    if( ( geomFlags & VertexCollectorFilterTypeFlagBits::CF_STATIC_NON_MOVABLE ) == 0u )
    {
        return;
    }
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( geomFlags );
    if( flagsId >= MAX_TOP_LEVEL_INSTANCE_COUNT )
    {
        return;
    }
    auto& boundsVec = staticGeomBoundsByFilterId[ flagsId ];
    if( boundsVec.size() <= localIndex )
    {
        boundsVec.resize( static_cast< size_t >( localIndex ) + 1u );
    }
    boundsVec[ localIndex ] = ComputeStaticGeometryBounds( info );
}

void VertexCollector::EndCollecting()
{
}

void VertexCollector::Reset()
{
    curVertexCount    = 0;
    curIndexCount     = 0;
    curPrimitiveCount = 0;
    curTransformCount = 0;
    hasSubsurfaceGeometries.store( false, std::memory_order_relaxed );
    uploadedFeatureMask.store( 0u, std::memory_order_relaxed );
    maxIndexedGenNormalsVertexEnd.store( 0u, std::memory_order_relaxed );

    simpleIndexToTransformIndex.clear();
    pendingTexCoordUpdates.clear();
    localBounds.clear();
    for( auto& boundsVec : staticGeomBoundsByFilterId )
    {
        boundsVec.clear();
    }
    liquidWaveBuildResult = {};
    liquidWaveGeomSlots.clear();
    liquidWaveBaseToStride.clear();

    {
        std::lock_guard<std::mutex> lock( materialDependencyMutex );
        materialDependencies.clear();
    }
    staticGeomStates.clear();

    for( auto& f : filters )
    {
        f.second->Reset();
    }

    nonMovableGeneration = NextNonMovableGeneration();
    hasSubdDynamicEntries = false;
    nonSubdVertexSpans.clear();
    nonSubdIndexSpans.clear();
}

bool VertexCollector::CopyVertexDataFromStaging( VkCommandBuffer cmd )
{
    if( vertBuffer == nullptr || curVertexCount == 0 )
    {
        return false;
    }

    pendingTexCoordUpdates.clear();

    const VkBufferCopy info =
    {
        .srcOffset = 0,
        .dstOffset = 0,
        .size      = curVertexCount * sizeof( ShVertex ),
    };

    vkCmdCopyBuffer( cmd, stagingVertBuffer.GetBuffer(), vertBuffer->GetBuffer(), 1, &info );

    return true;
}

bool VertexCollector::CopyIndexDataFromStaging( VkCommandBuffer cmd )
{
    if( indexBuffer == nullptr || curIndexCount == 0 )
    {
        return false;
    }

    const VkBufferCopy info =
    {
        .srcOffset = 0,
        .dstOffset = 0,
        .size      = curIndexCount * sizeof( uint32_t ),
    };

    vkCmdCopyBuffer( cmd, stagingIndexBuffer.GetBuffer(), indexBuffer->GetBuffer(), 1, &info );

    return true;
}

bool VertexCollector::CopyTransformsFromStaging( VkCommandBuffer cmd )
{
    if( transformsBuffer == nullptr || curTransformCount == 0 )
    {
        return false;
    }

    const VkBufferCopy info =
    {
        .srcOffset = 0,
        .dstOffset = 0,
        .size      = curTransformCount * sizeof( VkTransformMatrixKHR ),
    };

    vkCmdCopyBuffer( cmd, stagingTransformsBuffer.GetBuffer(), transformsBuffer->GetBuffer(), 1, &info );

    return true;
}

bool VertexCollector::CopyFromStaging( VkCommandBuffer cmd )
{
    const bool vertCopied = CopyVertexDataFromStaging( cmd );
    const bool indexCopied = CopyIndexDataFromStaging( cmd );
    const bool transformsCopied = CopyTransformsFromStaging( cmd );

    std::array< VkBufferMemoryBarrier, 2 > barriers     = {};
    uint32_t                               barrierCount = 0;

    if( vertCopied )
    {
        VkBufferMemoryBarrier& barrier = barriers[ barrierCount ];
        barrierCount++;

        barrier = {};
        barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.buffer              = vertBuffer->GetBuffer();
        barrier.offset              = 0;
        barrier.size                = curVertexCount * sizeof( ShVertex );
    }

    if( indexCopied )
    {
        VkBufferMemoryBarrier& barrier = barriers[ barrierCount ];
        barrierCount++;

        barrier = {};
        barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask       = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.buffer              = indexBuffer->GetBuffer();
        barrier.offset              = 0;
        barrier.size                = curIndexCount * sizeof( uint32_t );
    }

    if( barrierCount > 0 )
    {
        vkCmdPipelineBarrier( cmd,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT |
                                  VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                              0,
                              0,
                              nullptr,
                              barrierCount,
                              barriers.data(),
                              0,
                              nullptr );
    }

    if( transformsCopied )
    {
        VkBufferMemoryBarrier barrier = {};
        barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask       = VK_ACCESS_TRANSFER_WRITE_BIT;
        barrier.dstAccessMask       = VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR;
        barrier.buffer              = transformsBuffer->GetBuffer();
        barrier.size                = curTransformCount * sizeof( VkTransformMatrixKHR );

        vkCmdPipelineBarrier( cmd,
                              VK_PIPELINE_STAGE_TRANSFER_BIT,
                              VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR,
                              0,
                              0,
                              nullptr,
                              1,
                              &barrier,
                              0,
                              nullptr );
    }

    return vertCopied || indexCopied || transformsCopied;
}

void VertexCollector::UpdateTransform( uint32_t                     simpleIndex,
                                       const QrUpdateTransformInfo& updateInfo )
{
    if( simpleIndex >= MAX_BOTTOM_LEVEL_GEOMETRIES_COUNT )
    {
        assert( 0 );
        return;
    }

    assert( mappedTransformData != nullptr );

    static_assert( sizeof( QrTransform ) == sizeof( VkTransformMatrixKHR ),
                   "QrTransform and VkTransformMatrixKHR must have the same structure to be used "
                   "in AS building" );
    memcpy( mappedTransformData + simpleIndexToTransformIndex[ simpleIndex ],
            &updateInfo.transform,
            sizeof( VkTransformMatrixKHR ) );

    geomInfoMgr->WriteStaticGeomInfoTransform(
        simpleIndex, updateInfo.movableStaticUniqueID, updateInfo.transform );
}

uint32_t VertexCollector::GetLiquidWaveRingStride( uint32_t globalVertIndex, uint32_t& outRingCount ) const
{
    const auto lwIt = liquidWaveBaseToStride.find( globalVertIndex );
    if( lwIt != liquidWaveBaseToStride.end() )
    {
        outRingCount = 3u;
        return lwIt->second;
    }
    outRingCount = 1u;
    return 0u;
}

void VertexCollector::UpdateTexCoordRing( uint32_t                     dstVertIndex,
                                          const QrUpdateTexCoordsInfo& texCoordsInfo,
                                          uint32_t                     geomFlags )
{
    bool        anyLayerUpdated = false;
    ShVertex* const pDst        = &mappedVertexData[ dstVertIndex ];

    for( uint32_t layer = 0; layer < 3; layer++ )
    {
        const float* const pSrc = static_cast< const float* >( texCoordsInfo.pTexCoordLayerData[ layer ] );
        if( pSrc == nullptr )
        {
            continue;
        }

        anyLayerUpdated = true;
        for( uint32_t i = 0; i < texCoordsInfo.vertexCount; i++ )
        {
            if( layer == 0 )
            {
                pDst[ i ].texCoordU = pSrc[ i * 2 + 0 ];
                pDst[ i ].texCoordV = pSrc[ i * 2 + 1 ];
            }
            else if( layer == 1 )
            {
                pDst[ i ].texCoordLayer1U = pSrc[ i * 2 + 0 ];
                pDst[ i ].texCoordLayer1V = pSrc[ i * 2 + 1 ];
            }
            else
            {
                pDst[ i ].texCoordLayer2U = pSrc[ i * 2 + 0 ];
                pDst[ i ].texCoordLayer2V = pSrc[ i * 2 + 1 ];
            }
        }
    }

    if( anyLayerUpdated )
    {
        pendingTexCoordUpdates.push_back( TexCoordUpdateRange{
            .firstVertex        = dstVertIndex,
            .vertexCount        = texCoordsInfo.vertexCount,
            .preserveGpuNormals = ( geomFlags & GEOM_INST_FLAG_GENERATE_NORMALS ) != 0,
        } );
    }
}

void VertexCollector::UpdateTexCoords( uint32_t                     simpleIndex,
                                       const QrUpdateTexCoordsInfo& texCoordsInfo,
                                       bool                         isStatic )
{
    assert( isStatic );
    assert( mappedVertexData != nullptr );

    if( texCoordsInfo.vertexCount == 0 )
    {
        return;
    }

    const uint32_t maxVertexCount = isStatic ? MAX_STATIC_VERTEX_COUNT : MAX_DYNAMIC_VERTEX_COUNT;

    uint32_t globalVertIndex = 0;
    uint32_t geomVertexCount = 0;
    uint32_t geomFlags = 0;
    geomInfoMgr->GetStaticGeomVertexInfo( simpleIndex, &globalVertIndex, &geomVertexCount, &geomFlags );

    if( texCoordsInfo.vertexOffset > geomVertexCount ||
        texCoordsInfo.vertexCount > geomVertexCount - texCoordsInfo.vertexOffset )
    {
        assert( 0 );
        return;
    }

    const uint32_t dstVertIndex = globalVertIndex + texCoordsInfo.vertexOffset;

    if( globalVertIndex > maxVertexCount ||
        texCoordsInfo.vertexOffset > maxVertexCount - globalVertIndex ||
        texCoordsInfo.vertexCount > maxVertexCount - dstVertIndex )
    {
        assert( 0 );
        return;
    }

    uint32_t       ringCount  = 1u;
    const uint32_t ringStride = GetLiquidWaveRingStride( globalVertIndex, ringCount );

    for( uint32_t r = 0u; r < ringCount; r++ )
    {
        UpdateTexCoordRing( dstVertIndex + r * ringStride, texCoordsInfo, geomFlags );
    }
}

void VertexCollector::SetLiquidWaveBuildResult( LiquidWaveBuildResult&& result )
{
    liquidWaveBuildResult = std::move( result );
}

bool VertexCollector::TryGetLiquidWaveGeomSlot( VertexCollectorFilterTypeFlags filter,
                                                uint32_t                       filterGeomIndex,
                                                LiquidWaveGeomSlotMeta&        outMeta ) const
{
    const uint64_t slotKey = ( uint64_t( filter ) << 32u ) | uint64_t( filterGeomIndex );
    const auto it = liquidWaveGeomSlots.find( slotKey );
    if( it == liquidWaveGeomSlots.end() )
    {
        return false;
    }
    outMeta = it->second;
    return true;
}

const ShVertex *VertexCollector::GetStagingVertexData() const
{
    return mappedVertexData;
}

const rhi::DynamicDirtyLocalBounds *VertexCollector::FindLocalBounds(uint32_t baseVertexIndex,
                                                                     uint32_t vertexCount) const
{
    if (vertexCount == 0u || baseVertexIndex == UINT32_MAX || localBounds.empty())
    {
        return nullptr;
    }
    const auto it = std::lower_bound(
        localBounds.begin(),
        localBounds.end(),
        baseVertexIndex,
        [](const LocalBoundsEntry &e, uint32_t target) { return e.baseVertexIndex < target; });
    if (it != localBounds.end() && it->baseVertexIndex == baseVertexIndex && it->vertexCount == vertexCount)
    {
        return &it->bounds;
    }
    return nullptr;
}

void VertexCollector::ConsumePendingTexCoordUpdates( std::vector< TexCoordUpdateRange >& outRanges )
{
    outRanges.clear();
    outRanges.swap( pendingTexCoordUpdates );
}

void VertexCollector::AddMaterialDependency( uint32_t simpleIndex,
                                             uint32_t layer,
                                             uint32_t materialIndex )
{
    if( materialIndex != QR_NO_MATERIAL )
    {
        std::lock_guard<std::mutex> lock( materialDependencyMutex );
        materialDependencies[ materialIndex ].push_back( { simpleIndex, layer } );
    }
}

void VertexCollector::RemoveMaterialDependency( uint32_t simpleIndex,
                                                uint32_t layer,
                                                uint32_t materialIndex )
{
    if( materialIndex == QR_NO_MATERIAL )
    {
        return;
    }

    std::lock_guard<std::mutex> lock( materialDependencyMutex );
    const auto it = materialDependencies.find( materialIndex );
    if( it == materialDependencies.end() )
    {
        return;
    }

    auto& refs = it->second;
    refs.erase(
        std::remove_if( refs.begin(), refs.end(),
                        [simpleIndex, layer]( const MaterialRef& ref ) {
                            return ref.simpleIndex == simpleIndex && ref.layer == layer;
                        } ),
        refs.end() );
    if( refs.empty() )
    {
        materialDependencies.erase( it );
    }
}

void VertexCollector::ApplyStaticMaterialUpdateFields(
    uint32_t                               simpleIndex,
    const QrGeometryMaterialUpdateInfo&    updateInfo,
    std::span< const MaterialTextures, 3 > resolvedMaterials,
    StaticGeomMaterialPatch&               patch )
{
    StaticGeomMaterialState& state = staticGeomStates[ simpleIndex ];
    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_MATERIALS_BIT ) != 0u )
    {
        for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
        {
            const QrMaterial oldMat = state.boundMaterials.layerMaterials[ layer ];
            const QrMaterial newMat = updateInfo.geomMaterial.layerMaterials[ layer ];
            if( oldMat != newMat )
            {
                RemoveMaterialDependency( simpleIndex, layer, oldMat );
                AddMaterialDependency( simpleIndex, layer, newMat );
                state.boundMaterials.layerMaterials[ layer ] = newMat;
            }
            for( uint32_t ch = 0; ch < TEXTURES_PER_MATERIAL_COUNT; ch++ )
            {
                patch.materialIndices[ layer ][ ch ] = resolvedMaterials[ layer ].indices[ ch ];
            }
        }
        state.layer0HasEmissive = resolvedMaterials[ 0 ].hasEmissive;
        patch.updateMaterials   = true;
    }

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_COLORS_BIT ) != 0u )
    {
        for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
        {
            state.layerColors[ layer ]        = updateInfo.layerColors[ layer ];
            state.layerBlendingTypes[ layer ] = updateInfo.layerBlendingTypes[ layer ];
        }
        patch.updateColors = true;
    }

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_PBR_SCALARS_BIT ) != 0u )
    {
        state.defaultRoughness   = std::clamp( updateInfo.defaultRoughness, 0.0f, 1.0f );
        state.defaultMetallicity = std::clamp( updateInfo.defaultMetallicity, 0.0f, 1.0f );
        state.defaultEmission    = SanitizeDefaultEmission( updateInfo.defaultEmission );
        patch.defaultRoughness   = state.defaultRoughness;
        patch.defaultMetallicity = state.defaultMetallicity;
        patch.defaultEmission    = state.defaultEmission;
        patch.updatePbrScalars   = true;
    }

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_FLAGS_BIT ) != 0u )
    {
        constexpr QrGeometryUploadFlags kStructuralUploadFlags =
            QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT |
            QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT |
            QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT |
            QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT;
        state.passThroughType = updateInfo.passThroughType;
        state.uploadFlags     = ( state.uploadFlags & kStructuralUploadFlags ) |
                                ( updateInfo.flags & ~kStructuralUploadFlags );
        patch.updateFlags = true;
    }

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_SUBSURFACE_BIT ) != 0u )
    {
        state.subsurfaceColor    = updateInfo.subsurfaceColor;
        state.subsurfaceRadius   = updateInfo.subsurfaceRadius;
        state.subsurfaceStrength = updateInfo.subsurfaceStrength;
    }

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_WATER_PARAMS_BIT ) != 0u )
    {
        state.waterParams = updateInfo.waterParams;
    }
}

void VertexCollector::RebuildStaticMaterialDerivedPatch( const StaticGeomMaterialState& state,
                                                         StaticGeomMaterialPatch&       patch )
{
    QrGeometryUploadInfo tmp = {};
    tmp.flags                = state.uploadFlags;
    tmp.passThroughType      = state.passThroughType;
    for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
    {
        tmp.layerColors[ layer ]        = state.layerColors[ layer ];
        tmp.layerBlendingTypes[ layer ] = state.layerBlendingTypes[ layer ];
    }
    tmp.subsurfaceColor    = state.subsurfaceColor;
    tmp.subsurfaceRadius   = state.subsurfaceRadius;
    tmp.subsurfaceStrength = state.subsurfaceStrength;
    tmp.waterParams        = state.waterParams;

    ShGeometryInstance rebuilt = {};
    rebuilt.flags = GetMaterialsBlendFlags( tmp.layerBlendingTypes, MATERIALS_MAX_LAYER_COUNT ) |
                    GetGeometryInstanceUploadFlags( tmp, state.geomFlags );
    if( state.defaultEmission <= 0.0f && !state.layer0HasEmissive )
    {
        rebuilt.flags &= ~uint32_t( GEOM_INST_FLAG_EMISSION_RAY_ONLY );
    }
    ApplySubsurfaceInstanceParams( tmp, rebuilt );
    for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
    {
        memcpy( rebuilt.materialColors[ layer ],
                tmp.layerColors[ layer ].data,
                sizeof( tmp.layerColors[ layer ].data ) );
    }
    ApplyWaterInstanceParams( tmp, rebuilt );

    memcpy( patch.materialColors, rebuilt.materialColors, sizeof( patch.materialColors ) );
    patch.materialFlags           = rebuilt.flags;
    patch.subsurfacePacked        = rebuilt.subsurfacePacked;
    patch.updateColors            = true;
    patch.updateFlags             = true;
    patch.updateSubsurfaceOrWater = true;
}

bool VertexCollector::UpdateStaticMaterial( uint32_t                               simpleIndex,
                                            const QrGeometryMaterialUpdateInfo&    updateInfo,
                                            std::span< const MaterialTextures, 3 > resolvedMaterials )
{
    using FT = VertexCollectorFilterTypeFlagBits;

    if( simpleIndex >= staticGeomStates.size() )
    {
        return false;
    }

    if( updateInfo.updateMask == 0u )
    {
        return true;
    }

    StaticGeomMaterialState& state = staticGeomStates[ simpleIndex ];
    const QrGeometryPassThroughType nextPassThrough =
        ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_FLAGS_BIT ) != 0u
            ? updateInfo.passThroughType
            : state.passThroughType;

    QrGeometryUploadInfo bucketProbe = {};
    bucketProbe.geomType             = QR_GEOMETRY_TYPE_STATIC;
    bucketProbe.passThroughType      = nextPassThrough;
    bucketProbe.visibilityType       = QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0;
    const VertexCollectorFilterTypeFlags nextGeomFlags =
        VertexCollectorFilterTypeFlags_GetForGeometry( bucketProbe );
    if( ( nextGeomFlags & FT::MASK_PASS_THROUGH_GROUP ) !=
        ( state.geomFlags & FT::MASK_PASS_THROUGH_GROUP ) )
    {
        return false;
    }

    StaticGeomMaterialPatch patch = {};
    ApplyStaticMaterialUpdateFields( simpleIndex, updateInfo, resolvedMaterials, patch );

    if( ( updateInfo.updateMask & QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS ) != 0u )
    {
        RebuildStaticMaterialDerivedPatch( state, patch );
    }

    geomInfoMgr->UpdateStaticGeomMaterial( simpleIndex, patch );
    return true;
}

void VertexCollector::OnMaterialChange( uint32_t materialIndex, const MaterialTextures& newInfo )
{
    std::lock_guard<std::mutex> lock( materialDependencyMutex );
    const auto it = materialDependencies.find( materialIndex );
    if( it == materialDependencies.end() )
    {
        return;
    }

    for( const auto& p : it->second )
    {
        geomInfoMgr->WriteStaticGeomInfoMaterials( p.simpleIndex, p.layer, newInfo );
        if( p.layer == 0u && p.simpleIndex < staticGeomStates.size() )
        {
            StaticGeomMaterialState& state = staticGeomStates[ p.simpleIndex ];
            state.layer0HasEmissive = newInfo.hasEmissive;
            if( ( state.uploadFlags & QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT ) != 0u )
            {
                QrGeometryUploadInfo tmp = {};
                tmp.flags                = state.uploadFlags;
                tmp.passThroughType      = state.passThroughType;
                for( uint32_t layer = 0; layer < MATERIALS_MAX_LAYER_COUNT; layer++ )
                {
                    tmp.layerBlendingTypes[ layer ] = state.layerBlendingTypes[ layer ];
                }
                tmp.subsurfaceColor    = state.subsurfaceColor;
                tmp.subsurfaceRadius   = state.subsurfaceRadius;
                tmp.subsurfaceStrength = state.subsurfaceStrength;
                ShGeometryInstance rebuilt = {};
                rebuilt.flags =
                    GetMaterialsBlendFlags( tmp.layerBlendingTypes, MATERIALS_MAX_LAYER_COUNT ) |
                    GetGeometryInstanceUploadFlags( tmp, state.geomFlags );
                if( !( state.defaultEmission > 0.0f || state.layer0HasEmissive ) )
                {
                    rebuilt.flags &= ~uint32_t( GEOM_INST_FLAG_EMISSION_RAY_ONLY );
                }
                ApplySubsurfaceInstanceParams( tmp, rebuilt );
                StaticGeomMaterialPatch flagPatch = {};
                flagPatch.materialFlags = rebuilt.flags;
                flagPatch.updateFlags   = true;
                geomInfoMgr->UpdateStaticGeomMaterial( p.simpleIndex, flagPatch );
            }
        }
    }
}

VkBuffer VertexCollector::GetVertexBuffer() const
{
    return vertBuffer != nullptr ? vertBuffer->GetBuffer() : VK_NULL_HANDLE;
}

VkBuffer VertexCollector::GetIndexBuffer() const
{
    return indexBuffer != nullptr ? indexBuffer->GetBuffer() : VK_NULL_HANDLE;
}

VkDeviceAddress VertexCollector::GetVertexBufferAddress() const
{
    return vertexBufferBaseAddress;
}

VkDeviceAddress VertexCollector::GetIndexBufferAddress() const
{
    return indexBufferBaseAddress;
}

VkDeviceAddress VertexCollector::GetTransformsBufferAddress() const
{
    return transformsBufferBaseAddress;
}

VkDeviceSize VertexCollector::GetVertexBufferSize() const
{
    return vertexBufferByteSize;
}

VkDeviceSize VertexCollector::GetIndexBufferSize() const
{
    return indexBufferByteSize;
}

const VkTransformMatrixKHR *VertexCollector::GetTransformsStaging() const
{
    return mappedTransformData;
}

VkBuffer VertexCollector::GetStagingVertexBuffer() const
{
    return stagingVertBuffer.GetBuffer();
}

VkBuffer VertexCollector::GetStagingIndexBuffer() const
{
    return stagingIndexBuffer.GetBuffer();
}

void VertexCollector::GetDrawInfosByFilterMask( VertexCollectorFilterTypeFlags filterMask,
                                               std::vector< GeometryDrawInfo >& outResult ) const
{
    outResult.clear();

    if( vertBuffer == nullptr || indexBuffer == nullptr )
    {
        return;
    }

    const VkDeviceAddress vertexBase     = vertBuffer->GetAddress() + offsetof( ShVertex, posX );
    const VkDeviceAddress indexBase      = indexBuffer->GetAddress();
    const VkDeviceAddress transformsBase = transformsBuffer->GetAddress();

    for( const auto& [filter, f] : filters )
    {
        if( !ShouldCastSunShadow( filter ) )
        {
            continue;
        }
        if( ( filter & filterMask ) == 0 )
        {
            continue;
        }

        const auto& geoms  = f->GetASGeometries();
        const auto& ranges = f->GetASBuildRangeInfos();

        const size_t count = std::min( geoms.size(), ranges.size() );

        for( size_t i = 0; i < count; i++ )
        {
            const auto& tr = geoms[ i ].geometry.triangles;

            GeometryDrawInfo info = {};
            info.vertexBuffer = vertBuffer->GetBuffer();
            info.indexBuffer  = indexBuffer->GetBuffer();
            info.baseVertex   = static_cast< uint32_t >( ( tr.vertexData.deviceAddress - vertexBase ) / sizeof( ShVertex ) );

            if( tr.indexType == VK_INDEX_TYPE_UINT32 )
            {
                info.firstIndex  = static_cast< uint32_t >( ( tr.indexData.deviceAddress - indexBase ) / sizeof( uint32_t ) );
                info.indexCount  = ranges[ i ].primitiveCount * 3;
                info.vertexCount = tr.maxVertex;
            }
            else
            {
                info.firstIndex  = 0;
                info.indexCount  = 0;
                info.vertexCount = ranges[ i ].primitiveCount * 3;
            }

            const VkDeviceAddress transformAddr = tr.transformData.deviceAddress;
            const uint32_t        transformIndex =
                ( transformsBase != 0 && transformAddr >= transformsBase )
                    ? static_cast< uint32_t >( ( transformAddr - transformsBase ) / sizeof( VkTransformMatrixKHR ) )
                    : 0;

            const QrTransform& t = reinterpret_cast< const QrTransform& >( mappedTransformData[ transformIndex ] );
            Matrix::ToMat4Transposed( info.model, t );

            outResult.push_back( info );
        }
    }
}

std::vector<VertexCollector::GeometryDrawInfo> VertexCollector::GetGeometryDrawInfos() const
{
    std::vector<GeometryDrawInfo> result;
    GetDrawInfosByFilterMask( filtersFlags, result );
    return result;
}

const std::vector< uint32_t >& VertexCollector::GetPrimitiveCounts(
    VertexCollectorFilterTypeFlags filter ) const
{
    return GetFilterByFlags( filter )->GetPrimitiveCounts();
}

const std::vector< VkAccelerationStructureGeometryKHR >& VertexCollector::GetASGeometries(
    VertexCollectorFilterTypeFlags filter ) const
{
    return GetFilterByFlags( filter )->GetASGeometries();
}

const std::vector< VkAccelerationStructureBuildRangeInfoKHR >& VertexCollector::
    GetASBuildRangeInfos( VertexCollectorFilterTypeFlags filter ) const
{
    return GetFilterByFlags( filter )->GetASBuildRangeInfos();
}

const std::vector< VertexCollector::GeometryBounds >& VertexCollector::GetGeometryBounds(
    VertexCollectorFilterTypeFlags filter ) const
{
    static const std::vector< GeometryBounds > kEmptyBounds;
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( filter );
    if( flagsId >= MAX_TOP_LEVEL_INSTANCE_COUNT )
    {
        return kEmptyBounds;
    }
    return staticGeomBoundsByFilterId[ flagsId ];
}

namespace
{
    struct StaticOpaqueTriSlice
    {
        uint32_t baseVertex = 0u;
        uint32_t maxVertex = 0u;
        uint32_t baseIndex = 0u;
        uint32_t xfIndex = 0u;
        uint32_t primCount = 0u;
        bool indexed = false;
    };

    bool ValidateStaticOpaqueTriSlice( const VkAccelerationStructureGeometryTrianglesDataKHR& tr,
                                       uint32_t primCount,
                                       VkDeviceAddress vertexBaseAddr,
                                       VkDeviceAddress indexBaseAddr,
                                       VkDeviceAddress xfBaseAddr,
                                       const uint32_t counts[3],
                                       StaticOpaqueTriSlice& outSlice ) noexcept
    {
        const VkDeviceAddress vertAddr = vertexBaseAddr + offsetof( ShVertex, posX );
        if( primCount == 0u || tr.vertexData.deviceAddress < vertAddr ||
            tr.transformData.deviceAddress < xfBaseAddr )
        {
            return false;
        }
        const uint32_t baseVertex = static_cast< uint32_t >(
            ( tr.vertexData.deviceAddress - vertAddr ) / sizeof( ShVertex ) );
        const uint32_t xfIndex = static_cast< uint32_t >(
            ( tr.transformData.deviceAddress - xfBaseAddr ) / sizeof( VkTransformMatrixKHR ) );
        if( xfIndex >= counts[ 2 ] || baseVertex >= counts[ 0 ] ||
            tr.maxVertex > counts[ 0 ] - baseVertex )
        {
            return false;
        }
        outSlice = { baseVertex, tr.maxVertex, 0u, xfIndex, primCount, tr.indexType == VK_INDEX_TYPE_UINT32 };
        if( !outSlice.indexed )
        {
            return uint64_t( primCount ) * 3u <= tr.maxVertex;
        }
        if( tr.indexData.deviceAddress < indexBaseAddr )
        {
            return false;
        }
        outSlice.baseIndex = static_cast< uint32_t >(
            ( tr.indexData.deviceAddress - indexBaseAddr ) / sizeof( uint32_t ) );
        return outSlice.baseIndex < counts[ 1 ] &&
               uint64_t( primCount ) * 3u <= counts[ 1 ] - outSlice.baseIndex;
    }

    void AppendStaticOpaqueTriSlice( const StaticOpaqueTriSlice& slice,
                                     const ShVertex* verts,
                                     const uint32_t* indices,
                                     const float xf[3][4],
                                     std::vector< std::array< float, 9 > >& outTris,
                                     size_t maxTris )
    {
        for( uint32_t p = 0u; p < slice.primCount && outTris.size() < maxTris; p++ )
        {
            const uint32_t raw0 = slice.indexed ? indices[ slice.baseIndex + p * 3u + 0u ] : ( p * 3u + 0u );
            const uint32_t raw1 = slice.indexed ? indices[ slice.baseIndex + p * 3u + 1u ] : ( p * 3u + 1u );
            const uint32_t raw2 = slice.indexed ? indices[ slice.baseIndex + p * 3u + 2u ] : ( p * 3u + 2u );
            if( raw0 >= slice.maxVertex || raw1 >= slice.maxVertex || raw2 >= slice.maxVertex )
            {
                continue;
            }
            const ShVertex& sv0 = verts[ slice.baseVertex + raw0 ];
            const ShVertex& sv1 = verts[ slice.baseVertex + raw1 ];
            const ShVertex& sv2 = verts[ slice.baseVertex + raw2 ];
            const float lp0[ 3 ] = { sv0.posX, sv0.posY, sv0.posZ };
            const float lp1[ 3 ] = { sv1.posX, sv1.posY, sv1.posZ };
            const float lp2[ 3 ] = { sv2.posX, sv2.posY, sv2.posZ };
            std::array< float, 9 > tri = {};
            if( TransformPoint3x4( xf, lp0, &tri[ 0 ] ) &&
                TransformPoint3x4( xf, lp1, &tri[ 3 ] ) &&
                TransformPoint3x4( xf, lp2, &tri[ 6 ] ) )
            {
                outTris.push_back( tri );
            }
        }
    }
}

void VertexCollector::CollectStaticOpaqueTriangles(
    VertexCollectorFilterTypeFlags      filter,
    uint32_t                            localGeomIndex,
    std::vector< std::array< float, 9 > >& outTris,
    size_t                              maxTris ) const
{
    using FT = VertexCollectorFilterTypeFlagBits;
    if( maxTris == 0u || outTris.size() >= maxTris ||
        ( filter & FT::CF_STATIC_NON_MOVABLE ) == 0u ||
        ( filter & FT::PT_OPAQUE ) == 0u ||
        mappedVertexData == nullptr || mappedTransformData == nullptr )
    {
        return;
    }

    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( filter );
    if( flagsId >= MAX_TOP_LEVEL_INSTANCE_COUNT || filtersById[ flagsId ] == nullptr )
    {
        return;
    }

    const auto& geoms  = filtersById[ flagsId ]->GetASGeometries();
    const auto& ranges = filtersById[ flagsId ]->GetASBuildRangeInfos();
    if( localGeomIndex >= geoms.size() || localGeomIndex >= ranges.size() )
    {
        return;
    }

    const auto& tr = geoms[ localGeomIndex ].geometry.triangles;
    const uint32_t counts[ 3 ] = { curVertexCount, curIndexCount, curTransformCount };
    StaticOpaqueTriSlice slice = {};
    if( !ValidateStaticOpaqueTriSlice( tr, ranges[ localGeomIndex ].primitiveCount,
                                       vertexBufferBaseAddress, indexBufferBaseAddress,
                                       transformsBufferBaseAddress, counts, slice ) ||
        ( slice.indexed && mappedIndexData == nullptr ) )
    {
        return;
    }

    AppendStaticOpaqueTriSlice( slice, mappedVertexData, mappedIndexData,
                                mappedTransformData[ slice.xfIndex ].matrix, outTris, maxTris );
}

bool VertexCollector::AreGeometriesEmpty( VertexCollectorFilterTypeFlags flags ) const
{
    for( const auto& p : filters )
    {
        const auto& f = p.second;

        if( ( f->GetFilter() & flags ) && f->GetGeometryCount() > 0 )
        {
            return false;
        }
    }

    return true;
}

bool VertexCollector::AreGeometriesEmpty( VertexCollectorFilterTypeFlagBits type ) const
{
    return AreGeometriesEmpty( ( VertexCollectorFilterTypeFlags )type );
}

void VertexCollector::InsertVertexPreprocessBeginBarrier( VkCommandBuffer cmd )
{
}

void VertexCollector::InsertVertexPreprocessFinishBarrier( VkCommandBuffer cmd )
{
    std::array< VkBufferMemoryBarrier, 2 > barriers     = {};
    uint32_t                               barrierCount = 0;

    if( curVertexCount > 0 && vertBuffer != nullptr )
    {
        VkBufferMemoryBarrier& barrier = barriers[ barrierCount ];
        barrierCount++;

        barrier = {};
        barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask       = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask =
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
        barrier.buffer = vertBuffer->GetBuffer();
        barrier.offset = 0;
        barrier.size   = curVertexCount * sizeof( ShVertex );
    }

    if( curIndexCount > 0 && indexBuffer != nullptr )
    {
        VkBufferMemoryBarrier& barrier = barriers[ barrierCount ];
        barrierCount++;

        barrier = {};
        barrier.sType               = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER;
        barrier.srcQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.dstQueueFamilyIndex = VK_QUEUE_FAMILY_IGNORED;
        barrier.srcAccessMask       = VK_ACCESS_SHADER_READ_BIT | VK_ACCESS_SHADER_WRITE_BIT;
        barrier.dstAccessMask =
            VK_ACCESS_ACCELERATION_STRUCTURE_READ_BIT_KHR | VK_ACCESS_SHADER_READ_BIT;
        barrier.buffer = indexBuffer->GetBuffer();
        barrier.offset = 0;
        barrier.size   = curIndexCount * sizeof( uint32_t );
    }

    if( barrierCount == 0 )
    {
        return;
    }

    vkCmdPipelineBarrier( cmd,
                          VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          VK_PIPELINE_STAGE_ACCELERATION_STRUCTURE_BUILD_BIT_KHR |
                              VK_PIPELINE_STAGE_COMPUTE_SHADER_BIT,
                          0,
                          0,
                          nullptr,
                          barrierCount,
                          barriers.data(),
                          0,
                          nullptr );
}

VertexCollectorFilter* VertexCollector::GetFilterByFlags( VertexCollectorFilterTypeFlags type ) const noexcept
{
    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( type );
    assert( flagsId < MAX_TOP_LEVEL_INSTANCE_COUNT );
    VertexCollectorFilter* const filter = filtersById[ flagsId ];
    assert( filter != nullptr );
    return filter;
}

uint32_t VertexCollector::PushGeometry( VertexCollectorFilterTypeFlags            type,
                                        const VkAccelerationStructureGeometryKHR& geom )
{
    return GetFilterByFlags( type )->PushGeometry( type, geom );
}

void VertexCollector::PushPrimitiveCount( VertexCollectorFilterTypeFlags type, uint32_t primCount )
{
    GetFilterByFlags( type )->PushPrimitiveCount( type, primCount );
}

void VertexCollector::PushRangeInfo( VertexCollectorFilterTypeFlags                  type,
                                     const VkAccelerationStructureBuildRangeInfoKHR& rangeInfo )
{
    GetFilterByFlags( type )->PushRangeInfo( type, rangeInfo );
}

uint32_t VertexCollector::GetGeometryCount( VertexCollectorFilterTypeFlags type )
{
    return GetFilterByFlags( type )->GetGeometryCount();
}

uint32_t VertexCollector::GetAllGeometryCount() const
{
    uint32_t count = 0;

    for( const auto& f : filters )
    {
        count += f.second->GetGeometryCount();
    }

    return count;
}

uint32_t VertexCollector::GetCurrentVertexCount() const
{
    return curVertexCount;
}

uint32_t VertexCollector::GetCurrentIndexCount() const
{
    return curIndexCount;
}

void VertexCollector::AddFilter( VertexCollectorFilterTypeFlags filterGroup )
{
    if( filterGroup == ( VertexCollectorFilterTypeFlags )0 )
    {
        return;
    }

    assert( filters.find( filterGroup ) == filters.end() );

    auto filterPtr = std::make_shared< VertexCollectorFilter >( filterGroup );
    filters[ filterGroup ] = filterPtr;

    const uint32_t flagsId = VertexCollectorFilterTypeFlags_GetID( filterGroup );
    assert( flagsId < MAX_TOP_LEVEL_INSTANCE_COUNT );
    filtersById[ flagsId ] = filterPtr.get();
}

void VertexCollector::InitFilters( VertexCollectorFilterTypeFlags flags )
{
    typedef VertexCollectorFilterTypeFlags    FL;

    VertexCollectorFilterTypeFlags_IterateOverFlags( [ this, flags ]( FL f ) {
        if( ( flags & f ) == f )
        {
            AddFilter( f );
        }
    } );
}
