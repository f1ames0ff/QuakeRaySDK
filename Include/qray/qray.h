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

#ifndef qray_H_
#define qray_H_

#include <stdint.h>

#if defined(_WIN32) && !defined(QR_STATIC)
    #ifdef QR_LIBRARY_EXPORTS
        #define QRAPI __declspec(dllexport)
    #else
        #define QRAPI __declspec(dllimport)
    #endif
#else
    #define QRAPI
#endif

#ifdef _WIN32
    #define QRCONV __cdecl
#else
    #define QRCONV
#endif

#ifdef __cplusplus
    #define QR_ENUM_UINT32 : uint32_t
#else
    #define QR_ENUM_UINT32
#endif

#define QR_API_VERSION "1.12.0000"
/* Keep in sync with project(qray_renderer VERSION ...) in renderer/CMakeLists.txt. */
#define QR_SDK_VERSION "0.98.1"

#define QR_SPATIAL_CONVENTION_VERSION 2

typedef enum QrAxis
{
    QR_AXIS_POSITIVE_X = 0,
    QR_AXIS_POSITIVE_Y = 1,
    QR_AXIS_POSITIVE_Z = 2,
    QR_AXIS_NEGATIVE_X = 3,
    QR_AXIS_NEGATIVE_Y = 4,
    QR_AXIS_NEGATIVE_Z = 5,
} QrAxis;

#ifdef QR_USE_SURFACE_WIN32
    #include <windows.h>
#endif

#ifdef __cplusplus
extern "C" {
#endif

#if !defined(QR_DEFINE_NON_DISPATCHABLE_HANDLE)
    #if defined(__LP64__) || defined(_WIN64) || (defined(__x86_64__) && !defined(__ILP32__) ) || defined(_M_X64) || defined(__ia64) || defined (_M_IA64) || defined(__aarch64__) || defined(__powerpc64__)
        #define QR_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef struct object##_T *object;
    #else
        #define QR_DEFINE_NON_DISPATCHABLE_HANDLE(object) typedef uint64_t object;
    #endif
#endif

typedef uint32_t QrBool32;
QR_DEFINE_NON_DISPATCHABLE_HANDLE(QrInstance)
typedef uint32_t QrMaterial;
typedef uint32_t QrCubemap;
typedef uint32_t QrVectorField;
typedef uint32_t QrFlags;

/* Spatial values use meters, square meters and inverse meters. The host converts
   its native units before calling the SDK; this convention describes axes only. */
typedef struct QrSpatialConvention
{
    uint32_t    size;
    uint32_t    version;

    QrAxis      sceneXAxis;
    QrAxis      sceneYAxis;
    QrAxis      sceneZAxis;

    QrBool32    hostIsRightHanded;
    uint32_t    reserved0;

    uint32_t    reserved[4];
} QrSpatialConvention;

#define QR_NULL_HANDLE      0
#define QR_NO_MATERIAL      0
#define QR_EMPTY_CUBEMAP    0
#define QR_EMPTY_VECTOR_FIELD 0
#define QR_FALSE            0
#define QR_TRUE             1

typedef enum QrResult
{
    QR_SUCCESS,
    QR_GRAPHICS_API_ERROR,
    QR_CANT_FIND_PHYSICAL_DEVICE,
    QR_WRONG_ARGUMENT,
    QR_TOO_MANY_INSTANCES,
    QR_WRONG_INSTANCE,
    QR_FRAME_WASNT_STARTED,
    QR_FRAME_WASNT_ENDED,
    QR_CANT_UPDATE_TRANSFORM,
    QR_CANT_UPDATE_TEXCOORDS,
    QR_CANT_UPDATE_MATERIAL,
    QR_CANT_UPDATE_ANIMATED_MATERIAL,
    QR_CANT_UPLOAD_RASTERIZED_GEOMETRY,
    QR_WRONG_MATERIAL_PARAMETER,
    QR_WRONG_FUNCTION_CALL,
    QR_ERROR_CANT_FIND_BLUE_NOISE,
    QR_ERROR_CANT_FIND_WATER_TEXTURES,
    QR_FRAME_NOT_READY,
    QR_READBACK_BUSY,
    QR_READBACK_INVALID,
    QR_READBACK_FAILED,
    QR_FEATURE_UNAVAILABLE,
} QrResult;

typedef void (*PFN_qrPrint)(const char *pMessage, void *pUserData);
typedef void (*PFN_qrOpenFile)(const char *pFilePath, void *pUserData, const void **ppOutData, uint32_t *pOutDataSize, void **ppOutFileUserHandle);
typedef void (*PFN_qrCloseFile)(void *pFileUserHandle, void *pUserData);

typedef struct QrWin32SurfaceCreateInfo QrWin32SurfaceCreateInfo;
typedef struct QrXlibSurfaceCreateInfo QrXlibSurfaceCreateInfo;

#ifdef QR_USE_SURFACE_WIN32
typedef struct QrWin32SurfaceCreateInfo
{
    HINSTANCE           hinstance;
    HWND                hwnd;
} QrWin32SurfaceCreateInfo;
#endif

#ifdef QR_USE_SURFACE_XLIB
typedef struct QrXlibSurfaceCreateInfo
{
    void                *dpy;
    unsigned long        window;
} QrXlibSurfaceCreateInfo;
#endif

typedef enum QrTextureSwizzling
{
    QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC_EMISSIVE,
    QR_TEXTURE_SWIZZLING_ROUGHNESS_METALLIC,
    QR_TEXTURE_SWIZZLING_METALLIC_ROUGHNESS_EMISSIVE,
    QR_TEXTURE_SWIZZLING_METALLIC_ROUGHNESS,
    QR_TEXTURE_SWIZZLING_NULL_ROUGHNESS_METALLIC,
} QrTextureSwizzling;

typedef struct QrInstanceCreateInfo
{
    const char                  *pAppName;

    const char                  *pAppGUID;

    QrWin32SurfaceCreateInfo    *pWin32SurfaceInfo;
    QrXlibSurfaceCreateInfo     *pXlibSurfaceCreateInfo;

    const char                  *pConfigPath;

    PFN_qrPrint                 pfnPrint;

    void                        *pUserPrintData;

    const char                  *pShaderFolderPath;

    const char                  *pBlueNoiseFilePath;

    PFN_qrOpenFile              pfnOpenFile;
    PFN_qrCloseFile             pfnCloseFile;

    void                        *pUserLoadFileData;

    uint32_t                    primaryRaysMaxAlbedoLayers;
    uint32_t                    indirectIlluminationMaxAlbedoLayers;

    QrBool32                    rayCullBackFacingTriangles;

    QrBool32                    allowGeometryWithSkyFlag;

    uint32_t                    rasterizedMaxVertexCount;
    uint32_t                    rasterizedMaxIndexCount;

    QrBool32                    rasterizedVertexColorGamma;

    uint32_t                    rasterizedSkyCubemapSize;

    uint32_t                    maxTextureCount;

    QrBool32                    textureSamplerForceMinificationFilterLinear;
    QrBool32                    textureSamplerForceNormalMapFilterLinear;

    const char                  *pOverridenTexturesFolderPath;

    const char                  *pOverridenTexturesFolderPathDeveloper;

    const char                  *pOverridenAlbedoAlphaTexturePostfix;

    const char                  *pOverridenRoughnessMetallicEmissionTexturePostfix;

    const char                  *pOverridenNormalTexturePostfix;

    QrBool32                    originalAlbedoAlphaTextureIsSRGB;
    QrBool32                    originalRoughnessMetallicEmissionTextureIsSRGB;
    QrBool32                    originalNormalTextureIsSRGB;

    QrBool32                    overridenAlbedoAlphaTextureIsSRGB;
    QrBool32                    overridenRoughnessMetallicEmissionTextureIsSRGB;
    QrBool32                    overridenNormalTextureIsSRGB;

    const char                  *pWaterNormalTexturePath;

    QrTextureSwizzling          pbrTextureSwizzling;

    QrBool32                    effectWipeIsUsed;

    uint32_t                    godRaysQuality;

    /* Maximum simultaneously active GPU physics particles (0 selects default 65536). */
    uint32_t                    maxGpuParticleCount;
} QrInstanceCreateInfo;

QRAPI QrResult QRCONV qrCreateInstance(
    const QrInstanceCreateInfo          *pInfo,
    QrInstance                          *pResult);

QRAPI QrResult QRCONV qrDestroyInstance(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrSetSpatialConvention(
    QrInstance                          qrInstance,
    const QrSpatialConvention           *pConvention);

/* pConvention->size and pConvention->version must be initialized by the caller;
   the function treats them as an in/out ABI header. */
QRAPI QrResult QRCONV qrGetSpatialConvention(
    QrInstance                          qrInstance,
    QrSpatialConvention                 *pConvention);

typedef struct QrLayeredMaterial
{
    QrMaterial  layerMaterials[3];
} QrLayeredMaterial;

typedef enum QrGeometryType
{
    QR_GEOMETRY_TYPE_STATIC,
    QR_GEOMETRY_TYPE_STATIC_MOVABLE,
    QR_GEOMETRY_TYPE_DYNAMIC
} QrGeometryType;

typedef enum QrGeometryPassThroughType
{
    QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
    QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED,
    QR_GEOMETRY_PASS_THROUGH_TYPE_MIRROR,
    QR_GEOMETRY_PASS_THROUGH_TYPE_PORTAL,
    QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_ONLY_REFLECT,
    QR_GEOMETRY_PASS_THROUGH_TYPE_WATER_REFLECT_REFRACT,
    QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
    QR_GEOMETRY_PASS_THROUGH_TYPE_ACID_REFLECT_REFRACT,
} QrGeometryPassThroughType;

typedef enum QrGeometryPrimaryVisibilityType
{
    QR_GEOMETRY_VISIBILITY_TYPE_WORLD_0,
    QR_GEOMETRY_VISIBILITY_TYPE_WORLD_1,
    QR_GEOMETRY_VISIBILITY_TYPE_WORLD_2,
    QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON,
    QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON_VIEWER,

    QR_GEOMETRY_VISIBILITY_TYPE_SKY,
} QrGeometryPrimaryVisibilityType;

typedef enum QrGeometryMaterialBlendType
{
    QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE,
    QR_GEOMETRY_MATERIAL_BLEND_TYPE_ALPHA,
    QR_GEOMETRY_MATERIAL_BLEND_TYPE_ADD,
    QR_GEOMETRY_MATERIAL_BLEND_TYPE_SHADE
} QrGeometryMaterialBlendType;

typedef struct QrTransform
{
    /* Row-major 3x4 affine transform: dimensionless linear part, meter translation. */
    float       matrix[3][4];
} QrTransform;

typedef struct QrMatrix3D
{
    /* Row-major 3x3. A cubemap rotation maps host-world directions to cubemap
       lookup directions: the renderer composes it as R_host * H^T, where H maps
       host-world directions into the canonical scene frame. */
    float       matrix[3][3];
} QrMatrix3D;

typedef struct QrFloat2D
{
    float       data[2];
} QrFloat2D;

typedef struct QrFloat3D
{
    float       data[3];
} QrFloat3D;

typedef struct QrFloat4D
{
    float       data[4];
} QrFloat4D;

QRAPI QrResult QRCONV qrSetSmokeWindDirection(
    QrInstance                          qrInstance,
    const QrFloat3D                     *pDirection);

QRAPI QrResult QRCONV qrGetSmokeWindDirection(
    QrInstance                          qrInstance,
    QrFloat3D                           *pDirection);

typedef enum QrSmokeRenderMode
{
    QR_SMOKE_RENDER_MODE_VOLUMETRIC   = 0,
    QR_SMOKE_RENDER_MODE_LEGACY       = 1,
} QrSmokeRenderMode;

QRAPI QrResult QRCONV qrSetSmokeRenderMode(
    QrInstance                          qrInstance,
    QrSmokeRenderMode                   mode);

QRAPI QrResult QRCONV qrGetSmokeRenderMode(
    QrInstance                          qrInstance,
    QrSmokeRenderMode                   *pMode);

typedef struct QrVertex
{
    float       position[3];        uint32_t _padding0; /* local-space meters */
    float       normal[3];          uint32_t _padding1; /* dimensionless direction */
    float       texCoord[2];
    float       texCoordLayer1[2];
    float       texCoordLayer2[2];

    /* RGBA8, little-endian. Its alpha is straight coverage and multiplies
       the draw color alpha and sampled texture alpha; it does not scale RGB. */
    uint32_t    packedColor;
    uint32_t    cluster;
    uint32_t    lightStyles;
    uint32_t    _padding2[3];
} QrVertex;

typedef enum QrGeometryUploadFlagBits
{
    QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT = 1,
    QR_GEOMETRY_UPLOAD_EXACT_NORMALS_BIT = 2,
    QR_GEOMETRY_UPLOAD_GENERATE_INVERTED_NORMALS_BIT = 4,

    QR_GEOMETRY_UPLOAD_NO_MEDIA_CHANGE_ON_REFRACT_BIT = 8,

    QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_MULTIPLY_BIT = 16,
    QR_GEOMETRY_UPLOAD_REFL_REFR_ALBEDO_ADD_BIT = 32,

    QR_GEOMETRY_UPLOAD_IGNORE_REFRACT_AFTER_REFRACT_BIT = 64,

    QR_GEOMETRY_UPLOAD_TURB_WARP_BIT = 128,
    QR_GEOMETRY_UPLOAD_ALPHA_TRANSMISSION_BIT = 256,

    /* The alpha is a cutout even where the surface traces as glass: the glass
       any-hit runs the alpha test for it (a lattice window keeps its holes). */
    QR_GEOMETRY_UPLOAD_GLASS_CUTOUT_BIT = 512,

    /* The glow of this geometry has no analytic light behind it, so the
       indirect pass has to carry it on the bounce ray that hits it. Left off
       by default: a surface whose emission a registered area light already
       counts must not add it again. */
    QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT = 1024,

    /* The layer-0 texture coordinates are scaled and shifted per material
       (texture_scale_u/v, texture_offset_u/v) before they reach the shaders. */
    QR_GEOMETRY_UPLOAD_TEXCOORD_TRANSFORM_BIT = 2048,
    /* Enable screen-space subsurface scattering and back-lit translucency for
       opaque / alpha-tested materials using subsurfaceColor, subsurfaceRadius,
       and subsurfaceStrength (plus Normal.a when a normal map is bound). */
    QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT = 4096,
    /* Add per-vertex emissive radiance from QrVertex::packedColor
       (squared RGB scaled by alpha) onto the surface's screen emission. */
    QR_GEOMETRY_UPLOAD_VERTEX_EMISSION_BIT = 8192,

    /* Enable per-material water optics, animated texture blending, and
       shore/edge foam from QrGeometryUploadInfo::waterParams on water pass-through
       geometries. */
    QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT = 16384,

    /* Allow dynamic world-brush surfaces (e.g. doors, platforms, dynamic bmodels)
       to receive projected decals when framebufSurfacePosition marks them dynamic. */
    QR_GEOMETRY_UPLOAD_RECEIVE_DECALS_BIT = 32768,

    /* Explicitly request stencil-based GPU/CPU subdivision for this geometry upload.
       Subdivision never runs implicitly without this flag. */
    QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT = 65536,

    /* Explicitly opt out of subdivision (overrides QR_GEOMETRY_UPLOAD_SUBDIVIDE_BIT). */
    QR_GEOMETRY_UPLOAD_NO_SUBDIVIDE_BIT = 131072,

    /* Override default subdivision scheme to Loop (triangles). */
    QR_GEOMETRY_UPLOAD_SUBD_SCHEME_LOOP_BIT = 262144,

    /* Override default subdivision scheme to auto-quadrangulated Catmull-Clark. */
    QR_GEOMETRY_UPLOAD_SUBD_SCHEME_CATMULL_CLARK_BIT = 524288,

    /* Preserve linearly interpolated coarse normals in ShVertex::__pad0 so baked
       tangent-space normal maps (e.g. Doom 3 .md5mesh) decode against the coarse
       cage while silhouette, shadows, and reflections use smooth SubD normals. */
    QR_GEOMETRY_UPLOAD_SUBD_BAKED_NORMALS_BIT = 1048576,

    /* Per-upload override clamping target subdivision level to 1 (4x triangles). */
    QR_GEOMETRY_UPLOAD_SUBD_LEVEL_1_BIT = 2097152,

    /* Per-upload override requesting target subdivision level 2 (16x triangles). */
    QR_GEOMETRY_UPLOAD_SUBD_LEVEL_2_BIT = 4194304,

    /* Use QrGeometryUploadInfo::subdPhongStrength instead of global phongStrength. */
    QR_GEOMETRY_UPLOAD_SUBD_CUSTOM_PHONG_BIT = 8388608,
} QrGeometryUploadFlagBits;
typedef QrFlags QrGeometryUploadFlags;

typedef enum QrWaterMode
{
    QR_WATER_MODE_AUTO = 0,      /* Vertical faces (>= 60 deg) use thin waterfall optics; horizontal use volume */
    QR_WATER_MODE_VOLUME = 1,    /* Classic volumetric water with Beer-Lambert depth absorption */
    QR_WATER_MODE_WATERFALL = 2, /* Thin flowing curtain with slab refraction & anisotropic flow */
} QrWaterMode;

typedef struct QrWaterMaterialParams
{
    QrWaterMode mode;           /* Auto / Volume / Waterfall */
    QrBool32    useCustomColor; /* QR_TRUE uses color below; QR_FALSE inherits frame global waterColor */
    QrFloat3D   color;          /* Linear RGB water transmittance over 1 meter / tint [0, 1] */
    float       transparency;   /* Clarity / transmission [0, 1] (default 1.0) */
    float       ior;            /* Per-surface IOR (0 = frame default ~1.333, else [1.0, 2.5]) */
    float       thickness;      /* Thin-sheet refraction slab thickness in meters [0, 4.0] (default 0.15) */
    float       reflection;     /* Fresnel reflection intensity multiplier [0, 2.0] (default 1.0) */
    float       waveSpeed;      /* Wave speed multiplier relative to frame waterWaveSpeed [0, 4.0] (default 1.0) */
    float       waveStrength;   /* Wave normal strength multiplier [0, 4.0] (default 1.0) */
    float       waveScale;      /* Wave spatial scale multiplier [0.1, 4.0] (default 1.0) */
    float       flowStretch;    /* Anisotropic flow elongation along gravity/flow [1.0, 8.0] (default 3.0) */
    float       textureBlend;   /* Lit original surface texture blend [0, 1] (default 0.0) */
    float       scrollU;        /* Original surface texture UV scroll U (UV/sec, [-8, 8]) */
    float       scrollV;        /* Original surface texture UV scroll V (UV/sec, [-8, 8]) */
    float       foamIntensity;  /* Edge / shore / waterfall-splash foam intensity [0, 2.0] (default 0.0) */
    float       foamWidth;      /* Edge/shore proximity distance in meters [0.05, 2.0] (default 0.45) */
    float       foamScale;      /* Procedural foam pattern scale [0.25, 4.0] (default 1.0) */
    QrFloat3D   foamColor;      /* Linear RGB foam tint [0, 1] (default {0.92, 0.96, 1.0}) */
} QrWaterMaterialParams;

typedef struct QrGeometryUploadInfo
{
    uint64_t                        uniqueID;
    QrGeometryUploadFlags           flags;

    QrGeometryType                  geomType;
    QrGeometryPassThroughType       passThroughType;
    QrGeometryPrimaryVisibilityType visibilityType;

    uint32_t                        vertexCount;
    const QrVertex                  *pVertices;

    uint32_t                        indexCount;
    const uint32_t                  *pIndices;

    uint8_t                         *pPortalIndex;

    QrFloat4D                       layerColors[3];
    QrGeometryMaterialBlendType     layerBlendingTypes[3];

    /* Layer color multipliers and pass-through / relief parameters:
       - layerColors[0]: layer-0 RGBA tint/factor multiplied with albedo/alpha.
       - layerColors[1]: layer-1 color multiplier, or for
         QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT,
         layerColors[1].data[0..2] (.xyz) carries the linear RGB glass
         transmission color (glassColor).
       - layerColors[2]: layer-2 color multiplier when a layer-2 albedo texture
         is bound; otherwise:
           * For QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT:
             data[0] is per-pane glassIor (> 0 overrides the frame glass IOR,
             clamped to [1.0, 5.0]; 0 uses the frame IOR) and data[1] is pane
             glassThickness in meters.
           * For non-glass, non-water, non-subsurface geometry with a layer-0
             normal map bound and no layer-2 albedo texture: data[2] is the
             Relief POM parallax_scale (clamped to [0.0, 0.25]) and data[3]
             selects the displacement mode (0.0 = emboss/outward default,
             > 0.5 = bevel/inward). */

    float                           texCoordScale[2];
    float                           texCoordOffset[2];

    float                           defaultRoughness;
    float                           defaultMetallicity;

    float                           defaultEmission;

    QrLayeredMaterial               geomMaterial;
    QrTransform                     transform;

    /* Subsurface scattering parameters when QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT
       is set: linear RGB scatter tint in [0, 1], scatter radius in meters
       (clamped to [0, 1]), and global strength multiplier in [0, 1]. */
    QrFloat3D                       subsurfaceColor;
    float                           subsurfaceRadius;
    float                           subsurfaceStrength;
    /* Optional per-instance cluster override (0 preserves per-vertex cluster). */
    uint32_t                        clusterOverride;
    /* Per-material water parameters when QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT
       is set on water pass-through geometry. */
    QrWaterMaterialParams           waterParams;
    /* Optional stable non-zero object ID grouping batches of a moving rigid
       brush/entity for local-space surface stains (0 = static world space or
       renderer-derived fallback for QR_GEOMETRY_TYPE_STATIC_MOVABLE). */
    uint32_t                        stainObjectId;
    /* Optional rigid-mesh cache key (0 = standard per-upload geometry). When
       non-zero on QR_GEOMETRY_TYPE_DYNAMIC, the renderer caches the mesh into a
       resident BLAS on first sight and instances it via TLAS transform updates. */
    uint64_t                        instancedMeshKey;
    /* Optional per-upload crease angle override in degrees when SUBDIVIDE_BIT is set:
       0 inherits QrSubdivisionParams::creaseAngleDeg; < 0 disables dihedral creases;
       > 0 uses explicit threshold in [1..179]. */
    float                           subdCreaseAngleDeg;
    /* Optional per-upload Phong shrinkage compensation in [0..1] when
       QR_GEOMETRY_UPLOAD_SUBD_CUSTOM_PHONG_BIT is set. */
    float                           subdPhongStrength;
    /* Optional stable host-supplied topology key (0 = automatic hash over indices/seams). */
    uint64_t                        subdTopologyKey;
} QrGeometryUploadInfo;

typedef struct QrUpdateTransformInfo
{
    uint64_t        movableStaticUniqueID;
    QrTransform     transform;
} QrUpdateTransformInfo;

typedef struct QrUpdateTexCoordsInfo
{
    uint64_t        staticUniqueID;
    uint32_t        vertexOffset;
    uint32_t        vertexCount;

    // One UV pair per vertex, tightly packed, laid out the way QrVertex holds it. A null entry
    // leaves that layer's texcoords alone.
    const void      *pTexCoordLayerData[3];
} QrUpdateTexCoordsInfo;

typedef enum QrGeometryMaterialUpdateFlagBits
{
    QR_GEOMETRY_MATERIAL_UPDATE_MATERIALS_BIT    = 1 << 0,
    QR_GEOMETRY_MATERIAL_UPDATE_COLORS_BIT       = 1 << 1,
    QR_GEOMETRY_MATERIAL_UPDATE_PBR_SCALARS_BIT  = 1 << 2,
    QR_GEOMETRY_MATERIAL_UPDATE_FLAGS_BIT        = 1 << 3,
    QR_GEOMETRY_MATERIAL_UPDATE_SUBSURFACE_BIT   = 1 << 4,
    QR_GEOMETRY_MATERIAL_UPDATE_WATER_PARAMS_BIT = 1 << 5,
    QR_GEOMETRY_MATERIAL_UPDATE_ALL_BITS         = 0x3Fu,
} QrGeometryMaterialUpdateFlagBits;
typedef QrFlags QrGeometryMaterialUpdateFlags;

typedef struct QrGeometryMaterialUpdateInfo
{
    uint64_t                        staticUniqueID;
    QrGeometryMaterialUpdateFlags   updateMask;

    QrGeometryUploadFlags           flags;
    QrGeometryPassThroughType       passThroughType;

    QrFloat4D                       layerColors[3];
    QrGeometryMaterialBlendType     layerBlendingTypes[3];

    float                           defaultRoughness;
    float                           defaultMetallicity;
    float                           defaultEmission;

    QrLayeredMaterial               geomMaterial;

    QrFloat3D                       subsurfaceColor;
    float                           subsurfaceRadius;
    float                           subsurfaceStrength;

    QrWaterMaterialParams           waterParams;
} QrGeometryMaterialUpdateInfo;

typedef enum QrUploadLane
{
    QR_UPLOAD_LANE_UNATTRIBUTED = 0,
    QR_UPLOAD_LANE_ENTITIES_0,
    QR_UPLOAD_LANE_ENTITIES_1,
    QR_UPLOAD_LANE_ENTITIES_2,
    QR_UPLOAD_LANE_ENTITIES_3,
    QR_UPLOAD_LANE_ENTITIES_4,
    QR_UPLOAD_LANE_ENTITIES_5,
    QR_UPLOAD_LANE_WORLD,
    QR_UPLOAD_LANE_ALPHA,
    QR_UPLOAD_LANE_SKY,
    QR_UPLOAD_LANE_WATER,
    QR_UPLOAD_LANE_ANIMATED,
    QR_UPLOAD_LANE_PARTICLES,
    QR_UPLOAD_LANE_VIEWMODEL,
    QR_UPLOAD_LANE_BRUSH,
    QR_UPLOAD_LANE_SPRITE,
    QR_UPLOAD_LANE_ALIAS,
    QR_UPLOAD_LANE_ALIAS_SURF,
    QR_UPLOAD_LANE_COUNT,
} QrUploadLane;

typedef struct QrUploadLockLaneStats
{
    uint64_t    calls;
    uint64_t    waitSumNs;
    uint64_t    waitMaxNs;
    uint64_t    holdSumNs;
    uint64_t    holdMaxNs;
} QrUploadLockLaneStats;

typedef struct QrUploadLockStats
{
    QrBool32                valid;
    QrUploadLockLaneStats   lanes[QR_UPLOAD_LANE_COUNT];
    uint64_t                boundsScanSumNs;
    uint64_t                boundsScanCalls;
    uint64_t                boundsScanVerts;
} QrUploadLockStats;

QRAPI QrResult QRCONV qrUploadLanePush(
    QrInstance                          qrInstance,
    uint32_t                            lane);

QRAPI QrResult QRCONV qrUploadLanePop(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrSetUploadLockTracing(
    QrInstance                          qrInstance,
    QrBool32                            enable);

QRAPI QrResult QRCONV qrSetDynamicShapeSortedReuse(
    QrInstance                          qrInstance,
    QrBool32                            enable);

QRAPI QrResult QRCONV qrSetDynamicShapeHeadroom(
    QrInstance                          qrInstance,
    uint32_t                            percent);

QRAPI QrResult QRCONV qrSetDynamicShapeRefit(
    QrInstance                          qrInstance,
    QrBool32                            enable);

QRAPI QrResult QRCONV qrSetMovableBlasRefit(
    QrInstance                          qrInstance,
    QrBool32                            enable);

QRAPI QrResult QRCONV qrResetInstancedMeshes(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrUploadLockStatsReset(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrGetUploadLockStats(
    QrInstance                          qrInstance,
    QrUploadLockStats                  *pStats);

QRAPI QrResult QRCONV qrUploadGeometry(
    QrInstance                              qrInstance,
    const QrGeometryUploadInfo              *pUploadInfo);

QRAPI QrResult QRCONV qrUpdateGeometryTransform(
    QrInstance                              qrInstance,
    const QrUpdateTransformInfo             *pUpdateInfo);

QRAPI QrResult QRCONV qrUpdateGeometryTexCoords(
    QrInstance                              qrInstance,
    const QrUpdateTexCoordsInfo             *pUpdateInfo);

QRAPI QrResult QRCONV qrUpdateGeometryMaterial(
    QrInstance                              qrInstance,
    const QrGeometryMaterialUpdateInfo      *pUpdateInfo);

QRAPI QrResult QRCONV qrUpdateGeometryMaterials(
    QrInstance                              qrInstance,
    uint32_t                                count,
    const QrGeometryMaterialUpdateInfo      *pUpdateInfos);

QRAPI QrResult QRCONV qrBeginStaticGeometries(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrSubmitStaticGeometries(
    QrInstance                          qrInstance);

typedef enum QrBlendFactor
{
    QR_BLEND_FACTOR_ONE,
    QR_BLEND_FACTOR_ZERO,
    QR_BLEND_FACTOR_SRC_COLOR,
    QR_BLEND_FACTOR_ONE_MINUS_SRC_COLOR,
    QR_BLEND_FACTOR_DST_COLOR,
    QR_BLEND_FACTOR_ONE_MINUS_DST_COLOR,
    QR_BLEND_FACTOR_SRC_ALPHA,
    QR_BLEND_FACTOR_ONE_MINUS_SRC_ALPHA,
} QrBlendFactor;

typedef enum QrRasterizedGeometryRenderType
{
    QR_RASTERIZED_GEOMETRY_RENDER_TYPE_DEFAULT,
    QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SWAPCHAIN,
    QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY
} QrRasterizedGeometryRenderType;

// Rectangle in pixels. (x, y) defines the top-left corner.
typedef struct QrRect2D
{
    int32_t     x;
    int32_t     y;
    uint32_t    width;
    uint32_t    height;
} QrRect2D;

/* Raster draw ordering contract
   -----------------------------
   Raster draws preserve relative upload order within each emitted category,
   separately for DEFAULT world, lit particle, point-particle, smoke,
   SWAPCHAIN and SKY streams. The SDK does not infer a depth key or sort
   geometry. The host owns the order:
     - In the DEFAULT world list, upload opaque and alpha-tested cutouts
       before blended draws.
     - Upload blended draws from far to near for the current view.
     - Keep different views (main, portals, reflections, viewmodel) in
       separate ordered ranges; depths from different view-projections are
       not comparable.
     - If overlapping vertices or points inside one upload need a specific
       blend order, sort them on the host before calling the SDK. Draw-level
       order cannot fix compositing inside one batch, such as the points of
       qrUploadParticles or the puffs of one smoke upload.
     - For SWAPCHAIN, upload in painter's order; the SDK does not sort the
       2D overlay.
     - Calls from different host threads have no relative order guarantee.
       Serialize uploads themselves when their blend order matters; the
       collector lock only makes concurrent calls safe, not deterministic.

   A blended draw should not set DEPTH_WRITE unless it intentionally
   occludes later transparent draws. Alpha-tested cutouts that write depth
   are order-independent and belong to the opaque group.

   The raster overlay records DEFAULT entries carrying
   QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY first (immediately after the RT depth
   copy and before all visible overlay draws), then ordinary DEFAULT world
   entries, then DEFAULT entries carrying QR_RASTERIZED_GEOMETRY_STATE_PARTICLE,
   then the qrUploadParticles points, then GPU particles, then DEFAULT entries
   carrying QR_RASTERIZED_GEOMETRY_STATE_SMOKE. DEPTH_ONLY entries do not
   trigger the raster overlay pass when no visible overlay draws exist in the
   frame. QR_RASTERIZED_GEOMETRY_STATE_PARTICLE selects the lit particle
   pipeline; QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE alone does not move an
   unlit sprite out of the world list. If a dedicated particle or smoke pass is
   unavailable, its entries stay in the world list and keep their upload order.
   SWAPCHAIN and SKY are recorded by their own passes. Blending is applied in
   this record order; interleaving uploads across these categories does not
   survive.

   Supported blending is a source/destination pair from QrBlendFactor with
   an add operation. DST_ALPHA, ONE_MINUS_DST_ALPHA, subtract/min/max and
   separate alpha equations are not part of this revision. A host that
   needs a legacy mode outside this set must approximate it with the
   supported factors or keep that effect out of the SDK raster path. */

typedef enum QrRasterizedGeometryStateFlagBits
{
    QR_RASTERIZED_GEOMETRY_STATE_ALPHA_TEST         = 1,
    QR_RASTERIZED_GEOMETRY_STATE_BLEND_ENABLE       = 2,
    QR_RASTERIZED_GEOMETRY_STATE_DEPTH_TEST         = 4,
    QR_RASTERIZED_GEOMETRY_STATE_DEPTH_WRITE        = 8,
    /* Consecutive vertex/index pairs form line segments; triangle winding
       reversal does not apply to this topology. */
    QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST    = 16,
    QR_RASTERIZED_GEOMETRY_STATE_SMOKE              = 32,
    QR_RASTERIZED_GEOMETRY_STATE_PARTICLE           = 64,
    // Marks a particle sprite regardless of what shades it: `QR_RASTERIZED_GEOMETRY_STATE_PARTICLE`
    // is the lit pipeline selector and only set while `r_particle_lighting` is on, so the traced
    // stand-ins of the classic sprites have to key on a flag the particle uploads always carry.
    QR_RASTERIZED_GEOMETRY_STATE_PARTICLE_SPRITE    = 128,
    QR_RASTERIZED_GEOMETRY_STATE_TEXCOORD_TRANSFORM = 256,
    /* Depth-only occluder pass for DEFAULT world raster geometry: writes to the
       overlay depth buffer with color output disabled and backface culling
       matching primary RT rays (QrInstanceCreateInfo::rayCullBackFacingTriangles),
       recorded right after RT depth copy and before all visible overlay draws.
       Does not trigger the overlay pass on frames with no visible overlay draws.
       Valid only for DEFAULT and mutually exclusive with SMOKE and
       PARTICLE/PARTICLE_SPRITE. */
    QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY         = 512,
    /* Explicitly subdivide DEFAULT world rasterized triangle overlay geometry using
       the instance subdivision configuration so shells match subdivided RT meshes. */
    QR_RASTERIZED_GEOMETRY_STATE_SUBDIVIDE          = 1024,
} QrRasterizedGeometryStateFlagBits;
typedef uint32_t QrRasterizedGeometryStateFlags;

typedef struct QrRasterizedGeometryUploadInfo
{
    QrRasterizedGeometryRenderType          renderType;

    uint32_t                                vertexCount;
    const QrVertex                          *pVertices;

    uint32_t                                indexCount;
    const void                              *pIndices;

    QrTransform                             transform;

    QrFloat4D                               color;

    float                                   texCoordScale[2];
    float                                   texCoordOffset[2];

    QrMaterial                              material;
    QrRasterizedGeometryStateFlags          pipelineState;
    QrBlendFactor                           blendFuncSrc;
    QrBlendFactor                           blendFuncDst;

    /* Smoke only: xyz are spatial noise frequencies in inverse meters and w is
       the wind/advection rate in meters per second. */
    QrFloat4D                               smokeNoise;
    QrFloat4D                               smokeLook;

    // Scissor rectangle in pixels, top-left origin. width == 0 means no
    // scissor (the whole viewport is used). For QR_RASTERIZED_GEOMETRY_RENDER_TYPE_SKY
    // it must be zero as well.
    QrRect2D                                scissor;
} QrRasterizedGeometryUploadInfo;

typedef struct QrExtent2D
{
    uint32_t    width;
    uint32_t    height;
} QrExtent2D;

typedef struct QrExtent3D
{
    uint32_t    width;
    uint32_t    height;
    uint32_t    depth;
} QrExtent3D;

typedef struct QrViewport
{
    float       x;
    float       y;
    float       width;
    float       height;
    float       minDepth;
    float       maxDepth;
} QrViewport;

QRAPI QrResult QRCONV qrUploadRasterizedGeometry(
    QrInstance                              qrInstance,
    const QrRasterizedGeometryUploadInfo    *pUploadInfo,
    const float                             *pViewProjection,
    const QrViewport                        *pViewport);

/* packedColor is RGBA8, little-endian: R in bits 0..7, G in 8..15, B in
   16..23 and A in 24..31. In the lit and unlit particle paths the output
   alpha is drawColor.a * vertexColor.a * texture.a, so lowering either
   alpha fades the sprite. Alpha does not scale RGB; for premultiplied or
   additive modes whose source factor does not use alpha, premultiply the
   color on the host if the fade must affect the additive contribution.
   The smoke path derives its alpha from smokeLook and age, not from
   packedColor.a. */
typedef struct QrParticlePoint
{
    float       position[3];
    uint32_t    packedColor;
    float       size;
    uint32_t    cluster;
} QrParticlePoint;

typedef struct QrParticleUploadInfo
{
    const QrParticlePoint   *pPoints;
    uint32_t                count;

    QrMaterial              material;
    uint32_t                pipelineState;
    QrFloat4D               smokeLook;

    QrFloat3D               viewRight;
    QrFloat3D               viewUp;
} QrParticleUploadInfo;

QRAPI QrResult QRCONV qrUploadParticles(
    QrInstance                              qrInstance,
    const QrParticleUploadInfo              *pUploadInfo);

typedef enum QrGpuParticleRenderMode QR_ENUM_UINT32
{
    QR_GPU_PARTICLE_RENDER_SPARK = 0,
    QR_GPU_PARTICLE_RENDER_BILLBOARD = 1,
    QR_GPU_PARTICLE_RENDER_RETRO_SQUARE = 2,
    QR_GPU_PARTICLE_RENDER_DEBRIS_3D = 3,
    QR_GPU_PARTICLE_RENDER_LIQUID = 4,
    QR_GPU_PARTICLE_RENDER_NAIL_3D = 5,
    QR_GPU_PARTICLE_RENDER_GLOW_ORB = 6,
    QR_GPU_PARTICLE_RENDER_BUBBLE = 7,
} QrGpuParticleRenderMode;

typedef enum QrGpuParticleFlagBits
{
    QR_GPU_PARTICLE_FLAG_COLLIDE_WORLD_BIT = 1u << 0,
    QR_GPU_PARTICLE_FLAG_REST_ON_FLOOR_BIT = 1u << 1,
    QR_GPU_PARTICLE_FLAG_AFFECTED_BY_VECTOR_FIELDS_BIT = 1u << 2,
    QR_GPU_PARTICLE_FLAG_SELF_LIT_BIT = 1u << 3,
    QR_GPU_PARTICLE_FLAG_ADDITIVE_BLEND_BIT = 1u << 4,
    /* Bits 5..7 are reserved for internal GPU simulation resting state. */
    QR_GPU_PARTICLE_FLAG_SAMPLE_SURFACE_COLOR_BIT = 1u << 8,
    QR_GPU_PARTICLE_FLAG_CLASSIC_DISTANCE_SCALE_BIT = 1u << 9,
    QR_GPU_PARTICLE_FLAG_AFFECTED_BY_MEDIA_BIT = 1u << 10,
    QR_GPU_PARTICLE_FLAG_EXTINGUISH_IN_LIQUID_BIT = 1u << 11,
    QR_GPU_PARTICLE_FLAG_POP_ON_LIQUID_EXIT_BIT = 1u << 12,
    QR_GPU_PARTICLE_FLAG_FLOAT_ON_SURFACE_BIT = 1u << 13,
    QR_GPU_PARTICLE_FLAG_NO_FLOOR_REST_IN_LIQUID_BIT = 1u << 14,
    QR_GPU_PARTICLE_FLAG_KILL_ON_COLLISION_BIT = 1u << 15,
    QR_GPU_PARTICLE_FLAG_KILL_ON_LIQUID_ENTRY_BIT = 1u << 16,
    QR_GPU_PARTICLE_FLAG_SHATTER_ON_COLLISION_BIT = 1u << 17,
    QR_GPU_PARTICLE_FLAG_SOFT_DEPTH_FADE_BIT = 1u << 18,
    QR_GPU_PARTICLE_FLAG_LEAVE_STAIN_BIT = 1u << 19,
    QR_GPU_PARTICLE_FLAG_SCREEN_BLOOD_BIT = 1u << 20,
    QR_GPU_PARTICLE_FLAG_SCREEN_ACID_BIT = 1u << 21,
} QrGpuParticleFlagBits;
typedef QrFlags QrGpuParticleFlags;

typedef enum QrSurfaceStainKind QR_ENUM_UINT32
{
    QR_SURFACE_STAIN_NONE = 0,
    QR_SURFACE_STAIN_BLOOD = 1,
    QR_SURFACE_STAIN_ACID = 2,
    QR_SURFACE_STAIN_WATER = 3,
    QR_SURFACE_STAIN_LAVA = 4,
    QR_SURFACE_STAIN_SCORCH = 5,
    QR_SURFACE_STAIN_CUSTOM = 6,
} QrSurfaceStainKind;

typedef struct QrParticleStainParams
{
    QrSurfaceStainKind          kind;                   /* 0 = default/auto from particle settings */
    float                       radius;                 /* meters; <= 0 = auto from particle size */
    float                       opacity;                /* [0..1] pigment opacity */
    float                       wetness;                /* [0..1] surface wetness */
    float                       heat;                   /* [0..1] residual emissive heat */
    QrFloat3D                   color;                  /* linear pigment RGB; zero = per-kind default (custom uses colorStart) */
} QrParticleStainParams;

typedef struct QrParticleMediumResponse
{
    float                       buoyancy;               /* upward buoyancy factor * medium.density * g */
    float                       dragScale;              /* multiplies medium.viscosity (0 -> default 1.0) */
    float                       quenchRate;             /* extra age/s & emission cooling per medium.quenchStrength */
    float                       hazardDecayRate;        /* extra age/s per medium.hazardStrength */
    float                       entrySpeedRetention;    /* (0..1] speed multiplier on air->liquid impact (0 -> default 0.35, <0 -> 1.0) */
    float                       turbulenceScale;        /* multiplier for underwater curl-noise drift (0 = none) */
} QrParticleMediumResponse;

/* All spatial values use meters and seconds in host-world coordinates. */
typedef struct QrParticleBurstInfo
{
    QrFloat3D                   origin;                 /* meters */
    QrFloat3D                   direction;              /* unit vector or surface normal */
    float                       coneHalfAngleRadians;
    uint32_t                    count;
    float                       originJitterRadius;     /* meters */
    float                       speedMin;               /* meters per second */
    float                       speedMax;               /* meters per second */
    float                       sizeStartMin;           /* meters */
    float                       sizeStartMax;           /* meters */
    float                       sizeEndScale;
    float                       velocityStretch;        /* seconds of spark tail stretch */
    float                       lifetimeMin;            /* seconds */
    float                       lifetimeMax;            /* seconds */
    float                       gravityScale;           /* 1.0 = 9.81 m/s^2 along -worldUp */
    float                       drag;                   /* inverse seconds */
    float                       restitution;            /* 0..1 bounce coefficient */
    float                       friction;               /* 0..1 tangential damping */
    QrFloat4D                   colorStart;             /* linear RGBA */
    QrFloat4D                   colorEnd;               /* linear RGBA */
    float                       emission;               /* HDR emission boost */
    float                       spinSpeed;              /* radians per second */
    QrMaterial                  material;               /* QR_NO_MATERIAL = procedural */
    uint32_t                    cluster;                /* shifted PVS cluster or 0 */
    QrGpuParticleRenderMode     renderMode;
    QrGpuParticleFlags          flags;
    QrParticleMediumResponse    mediumResponse;
    QrFloat3D                   spawnBoxHalfExtents;    /* meters, axis-aligned half-extents (0 = point/sphere spawn) */
    QrParticleStainParams       stain;
    float                       coreColorPreserve;      /* 0 = white-hot core (default), 1 = pure saturated core */
} QrParticleBurstInfo;

typedef struct QrSurfaceStainInfo
{
    QrFloat3D                   position;               /* meters */
    QrFloat3D                   normal;                 /* unit surface normal */
    QrFloat3D                   velocity;               /* impact velocity in meters per second */
    float                       radius;                 /* meters */
    QrFloat3D                   color;                  /* linear pigment RGB */
    float                       opacity;                /* [0..1] */
    float                       wetness;                /* [0..1] */
    float                       heat;                   /* [0..1] */
    QrSurfaceStainKind          kind;
    uint32_t                    seed;
} QrSurfaceStainInfo;

typedef struct QrSurfaceStainStats
{
    uint32_t                    activeTiles;
    uint32_t                    maxTiles;
} QrSurfaceStainStats;

typedef enum QrParticleLightStyleMode QR_ENUM_UINT32
{
    QR_PARTICLE_LIGHT_STYLE_NONE = 0,          /* ignore light styles (default) */
    QR_PARTICLE_LIGHT_STYLE_MODULATE = 1,      /* scale spawnRate and emission by lightStyleScales[style] */
    QR_PARTICLE_LIGHT_STYLE_FLICKER_BURST = 2, /* short-circuit: fire burst.count when style jumps by >= threshold */
    QR_PARTICLE_LIGHT_STYLE_ON_LOW = 3,        /* emit continuously while lightStyleScales[style] <= threshold */
    QR_PARTICLE_LIGHT_STYLE_ON_HIGH = 4,       /* emit continuously while lightStyleScales[style] >= threshold */
} QrParticleLightStyleMode;

#define QR_PARTICLE_NO_LIGHT_STYLE 0xFFFFFFFFu

typedef struct QrParticleEmitterInfo
{
    uint64_t                    uniqueID;
    float                       spawnRate;              /* particles per second */
    QrParticleBurstInfo         burst;
    uint32_t                    lightStyleIndex;        /* 0..QR_LIGHT_STYLE_COUNT-1 or QR_PARTICLE_NO_LIGHT_STYLE */
    QrParticleLightStyleMode    lightStyleMode;         /* 0 = disabled (zero-init safe) */
    float                       lightStyleThreshold;    /* delta for FLICKER_BURST (0 -> 0.18), level for ON_LOW/ON_HIGH (0 -> 0.5) */
    float                       lightStyleCooldown;     /* min seconds between FLICKER_BURST triggers */
} QrParticleEmitterInfo;

#define QR_MAX_VECTOR_FIELD_VOLUMES 16

typedef enum QrVectorFieldKind QR_ENUM_UINT32
{
    QR_VECTOR_FIELD_KIND_LUT_3D = 0,
    QR_VECTOR_FIELD_KIND_CURL_NOISE = 1,
    QR_VECTOR_FIELD_KIND_VORTEX = 2,
    QR_VECTOR_FIELD_KIND_POINT_FORCE = 3,
    QR_VECTOR_FIELD_KIND_DIRECTIONAL = 4,
} QrVectorFieldKind;

typedef struct QrVectorFieldCreateInfo
{
    uint32_t        width;
    uint32_t        height;
    uint32_t        depth;
    /* width * height * depth * 3 floats (X fastest, Y, Z), velocities in meters per second. */
    const float     *pVectorsXYZ;
} QrVectorFieldCreateInfo;

typedef struct QrVectorFieldVolume
{
    QrVectorField       field;
    QrVectorFieldKind   kind;
    /* Maps local [-1, +1]^3 box coordinates into host-world meters. */
    QrTransform         worldFromLocal;
    float               intensity;          /* force scale (m/s^2) or LUT multiplier */
    float               maxSpeed;           /* target speed cap in meters per second */
    float               tightness;          /* [0, 1]: 0 = force, 1 = velocity lock */
    float               edgeFalloff;        /* [0, 1]: boundary feather fraction */
    float               curlFrequency;      /* inverse meters */
    float               curlScrollSpeed;    /* meters per second */
    QrFloat3D           axis;               /* unit world axis for VORTEX / DIRECTIONAL */
} QrVectorFieldVolume;

QRAPI QrResult QRCONV qrSpawnParticleBurst(
    QrInstance                              qrInstance,
    const QrParticleBurstInfo               *pBurstInfo);

QRAPI QrResult QRCONV qrUploadParticleEmitters(
    QrInstance                              qrInstance,
    uint32_t                                count,
    const QrParticleEmitterInfo             *pEmitters);

QRAPI QrResult QRCONV qrResetGpuParticles(
    QrInstance                              qrInstance);

typedef struct QrGpuParticleScreenHits
{
    uint32_t                                bloodHits;
    uint32_t                                acidHits;
} QrGpuParticleScreenHits;

QRAPI QrResult QRCONV qrConsumeGpuParticleScreenHits(
    QrInstance                              qrInstance,
    QrGpuParticleScreenHits                 *pOutHits);

QRAPI QrResult QRCONV qrCreateVectorField(
    QrInstance                              qrInstance,
    const QrVectorFieldCreateInfo           *pCreateInfo,
    QrVectorField                           *pResult);

QRAPI QrResult QRCONV qrDestroyVectorField(
    QrInstance                              qrInstance,
    QrVectorField                           vectorField);

QRAPI QrResult QRCONV qrSetVectorFieldVolumes(
    QrInstance                              qrInstance,
    uint32_t                                count,
    const QrVectorFieldVolume               *pVolumes);

QRAPI QrResult QRCONV qrStampSurfaceStain(
    QrInstance                              qrInstance,
    const QrSurfaceStainInfo                *pStainInfo);

QRAPI QrResult QRCONV qrClearSurfaceStains(
    QrInstance                              qrInstance);

QRAPI QrResult QRCONV qrGetSurfaceStainStats(
    QrInstance                              qrInstance,
    QrSurfaceStainStats                     *pOutStats);

#define QR_MAX_MEDIUM_VOLUMES 256

typedef enum QrParticleMediumKind QR_ENUM_UINT32
{
    QR_PARTICLE_MEDIUM_AIR = 0,
    QR_PARTICLE_MEDIUM_WATER = 1,
    QR_PARTICLE_MEDIUM_SLIME = 2,
    QR_PARTICLE_MEDIUM_LAVA = 3,
    QR_PARTICLE_MEDIUM_CUSTOM = 4,
} QrParticleMediumKind;

typedef enum QrMediumVolumeFlagBits
{
    QR_MEDIUM_VOLUME_OVERRIDE_GRAVITY_BIT = 1u << 0,
    QR_MEDIUM_VOLUME_PASS_THROUGH_SURFACE_BIT = 1u << 1,
    QR_MEDIUM_VOLUME_SOLID_SURFACE_BIT = 1u << 2,
} QrMediumVolumeFlagBits;
typedef QrFlags QrMediumVolumeFlags;

typedef struct QrMediumVolume
{
    /* Maps local [-1, +1]^3 box coordinates into host-world meters (same as QrVectorFieldVolume). */
    QrTransform                 worldFromLocal;
    QrParticleMediumKind        kind;
    int32_t                     priority;               /* higher wins on overlap */
    float                       density;                /* relative to water=1.0; 0 uses kind default, <0 forces 0 */
    float                       viscosity;              /* baseline drag (1/s); 0 uses kind default, <0 forces 0 */
    float                       gravityMultiplier;      /* 1.0 normal; 0 -> 1.0 unless OVERRIDE_GRAVITY_BIT */
    float                       quenchStrength;         /* cools/quenches thermal particles; 0 uses kind default, <0 forces 0 */
    float                       hazardStrength;         /* dissolves/vaporizes fragile particles; 0 uses kind default, <0 forces 0 */
    QrFloat3D                   flowVelocity;           /* ambient current in host-world m/s */
    float                       turbulenceStrength;     /* underwater eddy accel (m/s^2); 0 uses kind default, <0 forces 0 */
    float                       turbulenceFrequency;    /* spatial frequency (1/m); 0 uses kind default, <0 forces 0 */
    QrMediumVolumeFlags         flags;
} QrMediumVolume;

QRAPI QrResult QRCONV qrSetMediumVolumes(
    QrInstance                              qrInstance,
    uint32_t                                count,
    const QrMediumVolume                    *pVolumes);

typedef enum QrLiquidSplashFlagBits
{
    QR_LIQUID_SPLASH_DISABLE_MIST_BIT     = 1u << 0,
    QR_LIQUID_SPLASH_DISABLE_BUBBLES_BIT  = 1u << 1,
    QR_LIQUID_SPLASH_DISABLE_STAIN_BIT    = 1u << 2,
    QR_LIQUID_SPLASH_SCREEN_DROPS_BIT     = 1u << 3,
    QR_LIQUID_SPLASH_DISABLE_WAVES_BIT    = 1u << 4,
} QrLiquidSplashFlagBits;
typedef QrFlags QrLiquidSplashFlags;

typedef struct QrLiquidSplashInfo
{
    QrParticleMediumKind    medium;         /* QR_PARTICLE_MEDIUM_WATER, _SLIME, or _LAVA */
    QrFloat3D               origin;         /* meters, on liquid surface */
    QrFloat3D               normal;         /* unit surface normal; zero -> worldUp */
    QrFloat3D               velocity;       /* optional entity/impact velocity in m/s */
    uint32_t                cluster;        /* shifted PVS cluster or 0 */
    float                   sizeScale;      /* 1.0 = human-sized splash; <= 0 -> 1.0 */
    float                   impactEnergy;   /* 1.0 = standard drop; <= 0 -> 1.0 */
    float                   emissionScale;  /* lava emission scale; <= 0 -> 1.0 */
    QrBool32                useCustomColor; /* QR_TRUE uses customColor; QR_FALSE uses linear defaults */
    QrFloat3D               customColor;    /* linear RGB liquid tint */
    QrLiquidSplashFlags     flags;
} QrLiquidSplashInfo;

QRAPI QrResult QRCONV qrSpawnLiquidSplash(
    QrInstance                              qrInstance,
    const QrLiquidSplashInfo                *pSplashInfo);

QRAPI uint32_t QRCONV qrBuildLiquidSplashBursts(
    const QrLiquidSplashInfo                *pSplashInfo,
    const QrFloat3D                         *pWorldUp,
    uint32_t                                maxBursts,
    QrParticleBurstInfo                     *pOutBursts);

typedef struct QrAutoLiquidSplashEvent
{
    QrFloat3D               position;       /* host spatial coordinates on liquid surface */
    QrFloat3D               velocity;       /* host spatial velocity */
    float                   sizeScale;      /* linear volume-equivalent scale relative to humanoid (1.0) */
    float                   impactEnergy;   /* speed-derived energy scalar */
    QrParticleMediumKind    medium;
} QrAutoLiquidSplashEvent;

QRAPI uint32_t QRCONV qrConsumeAutoLiquidSplashes(
    QrInstance                              qrInstance,
    uint32_t                                maxEvents,
    QrAutoLiquidSplashEvent                 *pOutEvents);

typedef enum QrDecalUploadFlagBits
{
    /* Project strictly onto dynamic non-brush meshes (monsters, ragdoll corpses, alias models)
       instead of static world or decal-receiving brush surfaces. */
    QR_DECAL_UPLOAD_DYNAMIC_ONLY_BIT = 1u << 0,
} QrDecalUploadFlagBits;
typedef QrFlags QrDecalUploadFlags;

typedef enum QrLiquidWaveImpulseFlagBits
{
    QR_LIQUID_WAVE_IMPULSE_RING_BIT = 1u << 0, /* radial plunge / splash ring */
    QR_LIQUID_WAVE_IMPULSE_WAKE_BIT = 1u << 1, /* directional moving wake */
} QrLiquidWaveImpulseFlagBits;
typedef QrFlags QrLiquidWaveImpulseFlags;

typedef struct QrLiquidWaveImpulseInfo
{
    QrFloat3D                               position;   /* meters, world position on or near liquid surface */
    QrFloat3D                               velocity;   /* m/s, velocity vector driving wake direction/amplitude */
    float                                   radius;     /* meters, impulse footprint radius (> 0) */
    float                                   strength;   /* dimensionless wave impulse strength (1.0 nominal) */
    QrParticleMediumKind                    medium;     /* target medium kind or QR_PARTICLE_MEDIUM_AIR for any */
    QrLiquidWaveImpulseFlags                flags;      /* QrLiquidWaveImpulseFlagBits */
} QrLiquidWaveImpulseInfo;

QRAPI QrResult QRCONV qrAddLiquidWaveImpulse(
    QrInstance                              qrInstance,
    const QrLiquidWaveImpulseInfo           *pImpulseInfo);

typedef struct QrDecalUploadInfo
{
    QrTransform         transform;
    QrMaterial          material;
    /* 0.0f means default full opacity (1.0f) for zero-initialized structs;
       positive values scale decal alpha in (0, 1]. */
    float               opacity;
    /* Optional molten/incandescent emission heat in [0, 1]; 0.0f disables
       emission writes. */
    float               emissiveHeat;
    QrDecalUploadFlags  flags;
} QrDecalUploadInfo;

QRAPI QrResult QRCONV qrUploadDecal(
    QrInstance                              qrInstance,
    const QrDecalUploadInfo                 *pUploadInfo);

typedef struct QrPortalUploadInfo
{
    uint8_t         portalIndex;
    QrFloat3D       inPosition;
    QrFloat3D       outPosition;
    QrFloat3D       outDirection;
    QrFloat3D       outUp;
} QrPortalUploadInfo;

QRAPI QrResult QRCONV qrUploadPortal(
    QrInstance                              qrInstance,
    const QrPortalUploadInfo                *pUploadInfo);

typedef struct QrDirectionalLightUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       direction;
    float           angularDiameterDegrees;
} QrDirectionalLightUploadInfo;

typedef struct QrSphericalLightUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       position;

    float           radius;
    QrFloat3D       normal;
    QrBool32        lightShafts;
    float           lightShaftsPower;
    float           lightShaftsDistance;
    float           lightShaftsFalloff;
} QrSphericalLightUploadInfo;

typedef struct QrPolygonalLightUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       positions[3];
} QrPolygonalLightUploadInfo;

#define MAX_TEXTURED_AREA_LIGHT_VERTS 8
typedef struct QrTexturedAreaLightUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       A;
    QrFloat3D       B;
    QrFloat3D       C;
    QrFloat3D       normal;
    float           area;
    int             numVerts;
    QrFloat2D       uvVerts[MAX_TEXTURED_AREA_LIGHT_VERTS];

    QrMaterial      material;
    float           meanEmiss;
    float           angleInner;
    float           angleOuter;
    float           projector;

    int             fit;
    int             isStatic;
    QrBool32        lightShafts;
    float           lightShaftsPower;
    float           lightShaftsDistance;
    float           lightShaftsFalloff;
} QrTexturedAreaLightUploadInfo;

/* Spot lights are regular lights in the light array: any number of them can be uploaded. */
typedef struct QrSpotLightUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       position;
    QrFloat3D       direction;
    // Light source disk radius.
    float           radius;

    // Outer cone half-angle. In radians.
    float           angleOuter;

    // Inner cone half-angle. In radians; the intensity is full below it.
    float           angleInner;
    QrBool32        lightShafts;
    float           lightShaftsPower;
    float           lightShaftsDistance;
    float           lightShaftsFalloff;
} QrSpotLightUploadInfo;

QRAPI QrResult QRCONV qrUploadDirectionalLight(
    QrInstance                          qrInstance,
    const QrDirectionalLightUploadInfo  *pUploadInfo);

QRAPI QrResult QRCONV qrUploadSphericalLight(
    QrInstance                          qrInstance,
    const QrSphericalLightUploadInfo    *pUploadInfo);

QRAPI QrResult QRCONV qrUploadSpotLight(
    QrInstance                          qrInstance,
    const QrSpotLightUploadInfo         *pUploadInfo);

#define QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS 64

/* Valid slot indices are [0, QR_MAX_DEFERRED_LIGHT_UPLOAD_SLOTS - 1]. Each active slot is owned
   by at most one thread concurrently until qrEndDeferredLightUploads or qrFlushDeferredLightUploads. */
QRAPI QrResult QRCONV qrBeginDeferredLightUploads(
    QrInstance                          qrInstance,
    uint32_t                            slot);

QRAPI QrResult QRCONV qrEndDeferredLightUploads(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrFlushDeferredLightUploads(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrSetParticleProxyGate(
    QrInstance                          qrInstance,
    uint32_t                            gate,
    uint32_t                            glassParticles);

QRAPI QrResult QRCONV qrUploadPolygonalLight(
    QrInstance                          qrInstance,
    const QrPolygonalLightUploadInfo    *pUploadInfo);

QRAPI QrResult QRCONV qrUploadTexturedAreaLight(
    QrInstance                          qrInstance,
    const QrTexturedAreaLightUploadInfo *pUploadInfo);

QRAPI QrResult QRCONV qrUploadTexturedAreaLights(
    QrInstance                          qrInstance,
    const QrTexturedAreaLightUploadInfo *pUploadInfos,
    uint32_t                            count);

#define QR_DTAL_MAX_UPLOAD_MEMBERS 131072

typedef struct QrDtalMemberUpload
{
    QrFloat3D       A;
    float           area;

    QrFloat3D       B;
    float           numVerts;

    QrFloat3D       C;
    float           prob;

    QrFloat3D       normal;
    float           marginalProb;

    QrFloat2D       uv[MAX_TEXTURED_AREA_LIGHT_VERTS];

    uint32_t        aliasIndex;
    uint32_t        reserved[3];
} QrDtalMemberUpload;

typedef struct QrDtalGroupUploadInfo
{
    uint64_t        uniqueID;
    QrFloat3D       color;
    QrFloat3D       center;
    QrFloat3D       normal;
    QrFloat3D       boundsMin;
    QrFloat3D       boundsMax;

    QrMaterial      material;

    float           area;
    float           meanEmiss;
    float           angleInner;
    float           angleOuter;
    float           projector;
    float           reach;
    float           estimatedPower;
    float           boundsRadius;

    uint32_t        memberBase;
    uint32_t        memberCount;
    QrBool32        lightShafts;
    float           lightShaftsPower;
    float           lightShaftsDistance;
    float           lightShaftsFalloff;
} QrDtalGroupUploadInfo;

typedef struct QrDtalGroupUploadBatch
{
    uint32_t                     groupCount;
    const QrDtalGroupUploadInfo *pGroups;
    uint32_t                     memberCount;
    const QrDtalMemberUpload    *pMembers;
} QrDtalGroupUploadBatch;

QRAPI QrResult QRCONV qrUploadDtalGroups(
    QrInstance                          qrInstance,
    const QrDtalGroupUploadBatch        *pUploadInfo);

#define QR_CLUSTER_NONE                (~0u)

#define QR_MAX_REGISTERED_LIGHTS       4095

#define QR_LIGHT_GRID_ID_INDEX_MASK 0xFFFFu
#define QR_LIGHT_GRID_ID_TYPE_SHIFT 30
#define QR_LIGHT_GRID_ID_TYPE_MASK 3u
#define QR_LIGHT_GRID_ID_TYPE_LIGHT 0u
#define QR_LIGHT_GRID_ID_TYPE_REFLECTION_PROBE 1u
#define QR_LIGHT_GRID_ID_TYPE_DECAL 2u

typedef struct QrLightGridStats
{
    uint32_t   enabled;
    uint32_t   cells;
    uint32_t   cascades;
    uint32_t   sources;

    uint32_t   occupiedCells;
    uint32_t   fastEntries;
    uint32_t   tailEntries;
    uint32_t   tailDropped;
    uint32_t   cellsWithTail;

    uint32_t   candidateMax;
    uint32_t   candidateMedian;
    uint32_t   candidateP95;

    float      buildMs;
    float      cellSize[8];
    QrFloat3D  origin[8];
} QrLightGridStats;

QRAPI QrResult QRCONV qrGetLightGridStats(
    QrInstance       qrInstance,
    QrLightGridStats *pStats);

QRAPI QrResult QRCONV qrGetLightGridList(
    QrInstance  qrInstance,
    uint32_t    cell,
    uint64_t   *pLightUniqueIds,
    uint32_t    maxCount,
    uint32_t   *pCount);

typedef struct QrLightGridTailEntry
{
    uint64_t uniqueId;
    float    prob;
    float    marginal;
    uint32_t alias;
} QrLightGridTailEntry;

QRAPI QrResult QRCONV qrGetLightGridTail(
    QrInstance             qrInstance,
    uint32_t               cell,
    QrLightGridTailEntry  *pEntries,
    float                 *pBeta,
    uint32_t               maxCount,
    uint32_t              *pCount);

QRAPI QrResult QRCONV qrSetLightGridReachOverrides(
    QrInstance      qrInstance,
    const uint64_t *pLightUniqueIds,
    const float    *pReaches,
    uint32_t        count);

typedef enum QrWorldClusterFlags
{
    QR_WORLD_CLUSTER_SOLID_BIT = 1 << 0,

    /* The cluster is a liquid volume (water, slime or lava). */
    QR_WORLD_CLUSTER_LIQUID_BIT = 1 << 1,
} QrWorldClusterFlags;

typedef struct QrClusterSkyVisibilityUploadInfo
{
    uint32_t       numClusters;
    const uint8_t *pClusterSkyVisibility;
} QrClusterSkyVisibilityUploadInfo;

QRAPI QrResult QRCONV qrUploadClusterSkyVisibility(
    QrInstance                              qrInstance,
    const QrClusterSkyVisibilityUploadInfo *pUploadInfo);

typedef enum QrSamplerAddressMode
{
    QR_SAMPLER_ADDRESS_MODE_REPEAT,
    QR_SAMPLER_ADDRESS_MODE_MIRRORED_REPEAT,
    QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_EDGE,
    QR_SAMPLER_ADDRESS_MODE_CLAMP_TO_BORDER,
    QR_SAMPLER_ADDRESS_MODE_MIRROR_CLAMP_TO_EDGE,
} QrSamplerAddressMode;

typedef enum QrSamplerFilter
{
    QR_SAMPLER_FILTER_LINEAR,
    QR_SAMPLER_FILTER_NEAREST,
} QrSamplerFilter;

typedef enum QrSamplerMipmapMode QR_ENUM_UINT32
{
    QR_SAMPLER_MIPMAP_MODE_LINEAR = 0,
    QR_SAMPLER_MIPMAP_MODE_NEAREST = 1,
} QrSamplerMipmapMode;

typedef struct QrTextureSet
{
    const void *pDataAlbedoAlpha;
    const void *pDataRoughnessMetallicEmission;
    const void *pDataNormal;
} QrTextureSet;

typedef enum QrMaterialCreateFlagBits
{
    QR_MATERIAL_CREATE_DONT_GENERATE_MIPMAPS_BIT = 1,

    QR_MATERIAL_CREATE_FORCE_LOWEST_MIP_BIT = 2,

    QR_MATERIAL_CREATE_DYNAMIC_SAMPLER_FILTER_BIT = 4,

    QR_MATERIAL_CREATE_UPDATEABLE_BIT = 8,
} QrMaterialCreateFlagBits;
typedef QrFlags QrMaterialCreateFlags;

typedef struct QrMaterialCreateInfo
{
    QrMaterialCreateFlags   flags;

    QrExtent2D              size;

    QrTextureSet            textures;

    const char              *pRelativePath;
    QrSamplerFilter         filter;
    QrSamplerAddressMode    addressModeU;
    QrSamplerAddressMode    addressModeV;
} QrMaterialCreateInfo;

typedef struct QrMaterialUpdateInfo
{
    QrMaterial              target;
    QrTextureSet            textures;
} QrMaterialUpdateInfo;

typedef struct QrAnimatedMaterialCreateInfo
{
    uint32_t                            frameCount;
    QrMaterialCreateInfo                *pFrames;
} QrAnimatedMaterialCreateInfo;

QRAPI QrResult QRCONV qrCreateMaterial(
    QrInstance                          qrInstance,
    const QrMaterialCreateInfo          *pCreateInfo,
    QrMaterial                          *pResult);

QRAPI QrResult QRCONV qrCreateAnimatedMaterial(
    QrInstance                          qrInstance,
    const QrAnimatedMaterialCreateInfo  *pCreateInfo,
    QrMaterial                          *pResult);

QRAPI QrResult QRCONV qrChangeAnimatedMaterialFrame(
    QrInstance                          qrInstance,
    QrMaterial                          animatedMaterial,
    uint32_t                            frameIndex);

QRAPI QrResult QRCONV qrUpdateMaterialContents(
    QrInstance                          qrInstance,
    const QrMaterialUpdateInfo          *pUpdateInfo);

/* Replaces all texture channels of an existing non-animated material in-place
   while keeping its QrMaterial handle stable. Supports resolution changes
   (e.g. 2x/4x upscale) and adding/removing RME or normal channels without
   re-uploading static geometry. Old GPU images are retired safely after
   in-flight frames complete. */
QRAPI QrResult QRCONV qrReplaceMaterialContents(
    QrInstance                          qrInstance,
    QrMaterial                          targetMaterial,
    const QrMaterialCreateInfo          *pCreateInfo);

QRAPI QrResult QRCONV qrCanUpdateMaterialContents(
    QrInstance                          qrInstance,
    QrMaterial                          material,
    QrExtent2D                          size);

QRAPI QrResult QRCONV qrDestroyMaterial(
    QrInstance                          qrInstance,
    QrMaterial                          material);

typedef struct QrCubemapFaceData
{
    const void *pPositiveX;
    const void *pNegativeX;
    const void *pPositiveY;
    const void *pNegativeY;
    const void *pPositiveZ;
    const void *pNegativeZ;
} QrCubemapFaceData;

typedef struct QrCubemapFacePaths
{
    const char *pPositiveX;
    const char *pNegativeX;
    const char *pPositiveY;
    const char *pNegativeY;
    const char *pPositiveZ;
    const char *pNegativeZ;
} QrCubemapFacePaths;

typedef struct QrCubemapCreateInfo
{
    union
    {
        const void          *pData[6];
        QrCubemapFaceData   dataFaces;
    };

    union
    {
        const char          *pRelativePaths[6];
        QrCubemapFacePaths  relativePathFaces;
    };

    uint32_t                sideSize;
    QrBool32                useMipmaps;
    QrSamplerFilter         filter;
} QrCubemapCreateInfo;

QRAPI QrResult QRCONV qrCreateCubemap(
    QrInstance                          qrInstance,
    const QrCubemapCreateInfo           *pCreateInfo,
    QrCubemap                           *pResult);

QRAPI QrResult QRCONV qrDestroyCubemap(
    QrInstance                          qrInstance,
    QrCubemap                           cubemap);

typedef enum QrPresentMode QR_ENUM_UINT32
{
    QR_PRESENT_MODE_MAILBOX = 0,   // Uncapped rendering using native Mailbox presentation.
    QR_PRESENT_MODE_VSYNC,         // Display-paced FIFO presentation.
    QR_PRESENT_MODE_ADAPTIVE,      // Display-paced unless a frame is late.
    QR_PRESENT_MODE_IMMEDIATE,     // Unsynchronised presentation; tearing is expected.
} QrPresentMode;

typedef struct QrStartFrameInfo
{
    // FIFO with maxFrameLatency=1 is the recommended paced presentation path.
    // The other modes are explicit host choices for tearing, diagnostics or benchmarks.
    QrPresentMode   presentMode;
    // 0 leaves presentation uncapped, allowing submitted FPS to outrun displayed
    // frames. 1 waits for the previous waitable FIFO present and is the smooth default.
    uint32_t        maxFrameLatency;
    QrBool32        requestShaderReload;
    QrBool32        wantFullscreenExclusive;
    QrBool32        hasFocus;
} QrStartFrameInfo;

QRAPI QrResult QRCONV qrStartFrame(
    QrInstance                          qrInstance,
    const QrStartFrameInfo              *pStartInfo);

QRAPI QrResult QRCONV qrAcquireFrame(
    QrInstance                          qrInstance);

typedef enum QrSkyType
{
    QR_SKY_TYPE_COLOR,
    QR_SKY_TYPE_CUBEMAP,
    QR_SKY_TYPE_RASTERIZED_GEOMETRY,

    QR_SKY_TYPE_PROCEDURAL
} QrSkyType;

typedef enum QrTonemapMode QR_ENUM_UINT32
{
    QR_TONEMAP_MODE_OFF      = 0,
    QR_TONEMAP_MODE_Q2RTX    = 1,
    QR_TONEMAP_MODE_REINHARD = 2,
    QR_TONEMAP_MODE_ACES     = 3,
    QR_TONEMAP_MODE_AGX      = 4,
    QR_TONEMAP_MODE_SDR      = 5,
} QrTonemapMode;

#define QR_TONEMAP_MODE_COUNT 6u
#define QR_TONEMAP_MODE_MAX   5u

typedef struct QrDrawFrameTonemappingParams
{
    float       minLogLuminance;
    float       maxLogLuminance;
    float       luminanceWhitePoint;

    float       exposureBias;

    float       tonemapPower;
    float       highlightDesaturation;
    float       chromaPreservation;
    float       exposureSpeedUp;
    float       exposureSpeedDown;
    float       exposureLowPercentile;
    float       exposureHighPercentile;
    float       minAdaptedLuminance;
    float       maxAdaptedLuminance;

    uint32_t    tonemapType; /* QrTonemapMode (0 = Off, 1 = Q2RTX, 2 = Reinhard, 3 = ACES, 4 = AgX, 5 = Classic SDR) */
} QrDrawFrameTonemappingParams;

#define QR_SKY_CLOUDS_MAX_QUALITY 3
#define QR_MAX_SKY_PLANETS 4

typedef enum QrCosmicSkyStyle
{
    QR_COSMIC_SKY_STYLE_NONE          = 0,
    QR_COSMIC_SKY_STYLE_MILKY_WAY     = 1,
    QR_COSMIC_SKY_STYLE_NEBULA_RIFT   = 2,
    QR_COSMIC_SKY_STYLE_ALIEN_VOID    = 3,
    QR_COSMIC_SKY_STYLE_DEEP_GALAXIES = 4,
    QR_COSMIC_SKY_STYLE_MAX_ENUM      = 0x7FFFFFFF
} QrCosmicSkyStyle;

typedef enum QrSkyPlanetSurfaceType
{
    QR_SKY_PLANET_SURFACE_ROCKY     = 0,
    QR_SKY_PLANET_SURFACE_GAS_GIANT = 1,
    QR_SKY_PLANET_SURFACE_VOLCANIC  = 2,
    QR_SKY_PLANET_SURFACE_MAX_ENUM  = 0x7FFFFFFF
} QrSkyPlanetSurfaceType;

typedef struct QrSkyPlanet
{
    QrBool32               enabled;
    QrFloat3D              direction;
    float                  angularRadius;
    QrFloat3D              albedoTint;
    QrSkyPlanetSurfaceType surfaceType;
    QrFloat3D              atmosphereColor;
    float                  atmosphereDensity;
    QrBool32               ringsEnabled;
    QrFloat3D              ringNormal;
    float                  ringInnerRadius;
    float                  ringOuterRadius;
    QrFloat3D              ringColor;
    float                  seed;
} QrSkyPlanet;

typedef struct QrDrawFrameSkyParams
{
    QrSkyType   skyType;

    QrFloat3D   skyColorDefault;

    QrFloat3D   sunDiscColor;

    float       skyColorMultiplier;

    // Carries the opacity the clouds are composited with when skyType is
    // QR_SKY_TYPE_PROCEDURAL; the procedural sky has no tint strength to put here.
    float       skyColorSaturation;
    float       skyAmbientLod;
    float       skyLightMultiplier;
    QrBool32    skyNee;

    QrFloat3D   skyViewerPosition;

    QrCubemap   skyCubemap;

    // The rotation applied to skyCubemap for QR_SKY_TYPE_CUBEMAP.
    //
    // For QR_SKY_TYPE_PROCEDURAL this matrix is not a rotation: it is the cloud
    // block, six floats starting at matrix[0][0], in this order:
    //
    //     [0][0..2]  cloud colour, linear RGB
    //     [1][0]     coverage, 0..1 (0 = clear sky, 1 = full overcast)
    //     [1][1]     density
    //     [1][2]     wind speed
    //     [2][0]     1 when the cloud layer is drawn, 0 when it is not
    //     [2][1]     layer base height, meters
    //     [2][2]     layer thickness, meters
    //
    // The packing keeps the struct layout stable; a host that fills this field
    // for a procedural sky must fill the whole block, because an unset coverage
    // or density draws nothing at all.
    QrMatrix3D  skyCubemapRotationTransform;

    QrBool32    godRaysEnabled;

    float       godRaysIntensity;

    QrBool32    godRaysFromSkyTexture;
    QrFloat3D   godRaysSkyDirection;
    QrFloat3D   godRaysSkyColor;

    uint32_t    skyCloudsQuality;
    uint32_t    godRaysQuality;

    /* Multiplier for the baseline 0.025-radian sun-disc angular radius. */
    float       sunDiscSize;
    QrBool32    lightShaftsEnabled;
    float       lightShaftsIntensity;
    uint32_t    lightShaftsResolution;
    /* Uniform volumetric light-shaft medium density in 1/m (inverse meters). */
    float       lightShaftsDensity;
    float       lightShaftsAlbedo;
    float       lightShaftsLocalFogScale;
    QrFloat3D   lightShaftsEmissive;
    QrBool32    lightShaftsTemporal;
    QrBool32    lightShaftsSun;
    uint32_t    lightShaftsDebug;
    uint32_t    lightShaftsRayBudget;

    /* Procedural sky, atmosphere, moon and starfield parameters (active when
       proceduralAtmosphereConfigured != 0; zero-initialized callers fall back
       to legacy flat sky behavior and LightManager sun). */
    QrBool32    proceduralAtmosphereConfigured;
    QrBool32    proceduralSunEnabled;
    QrFloat3D   proceduralSunDirection;
    QrFloat3D   proceduralSunTint;
    float       proceduralSunStrength;
    QrFloat3D   proceduralMoonDirection;
    QrFloat3D   proceduralMoonColor;
    float       proceduralMoonSize;
    float       proceduralMoonPhase;
    QrBool32    proceduralStarsEnabled;
    float       proceduralStarDensity;
    float       proceduralStarIntensity;
    float       celestialRotationRadians;
    float       atmosphereDensity;
    float       atmosphereMie;
    float       atmosphereOzone;

    /* Phase 2: optional high-altitude ice-crystal cirrus layer (0 = off). */
    QrBool32         proceduralCirrusEnabled;
    float            proceduralCirrusCoverage;
    float            proceduralCirrusDensity;
    float            proceduralCirrusHeightMeters;
    float            proceduralCirrusWindScale;

    /* Phase 2: one-shot cosmic backdrop & space/alien atmosphere blend
       (proceduralSpaceFactor in [0, 1]: 0 keeps Earth atmosphere, 1 = vacuum). */
    QrCosmicSkyStyle proceduralCosmicStyle;
    float            proceduralCosmicIntensity;
    float            proceduralCosmicSeed;
    float            proceduralCosmicScale;
    QrFloat3D        proceduralCosmicPrimaryColor;
    QrFloat3D        proceduralCosmicSecondaryColor;
    float            proceduralSpaceFactor;

    /* Phase 2: analytic 4K planets and tilted rings (ring radii are multiples
       of each planet's radius). */
    QrSkyPlanet      proceduralPlanets[QR_MAX_SKY_PLANETS];

    /* Volumetric cloud shaping & lighting extensions (active when
       proceduralCloudsShapeConfigured != 0; zero-initialized callers receive
       SDK defaults: scale=1.0, detail=0.45, type=0.55, silverLining=1.0,
       softness=0.45). */
    QrBool32         proceduralCloudsShapeConfigured;
    float            proceduralCloudsScale;
    float            proceduralCloudsDetail;
    float            proceduralCloudsType;
    float            proceduralCloudsSilverLining;
    float            proceduralCloudsSoftness;
} QrDrawFrameSkyParams;

#define QR_LIGHT_STYLE_COUNT 64

typedef struct QrDrawFrameTexturesParams
{
    QrSamplerFilter dynamicSamplerFilter;
    float           normalMapStrength;

    float           emissionMapBoost;

    float           emissionMaxScreenColor;
    float           emissionSharpMask;
    float           talSelfLitOffset;

    QrBool32        squareInputRoughness;

    float           minRoughness;

    uint32_t        emissionBlendMode;

    float               emissionBlendStrength;
    float               lightStyleScales[QR_LIGHT_STYLE_COUNT];

    /* World texture mipmap filter mode (0 = trilinear, 1 = bilinear). */
    QrSamplerMipmapMode samplerMipmapMode;
    /* World texture anisotropic filtering level:
       0 = renderer default (16x, clamped to device maxSamplerAnisotropy),
       1 = off (isotropic),
       2 / 4 / 8 / 16 = 2x / 4x / 8x / 16x anisotropy. */
    uint32_t            samplerAnisotropy;

    /* Enable mirror-smooth specular/reflection film on wet surface stains and resting
       water/acid fluid droplets:
       0 (QR_FALSE, default) = matte wet darkening only (for diffuse-only assets without PBR/normal maps),
       non-zero (QR_TRUE)    = optically flat glossy/mirror wet film for PBR normal-mapped materials. */
    QrBool32            surfaceStainWetReflections;
} QrDrawFrameTexturesParams;

typedef enum QrDebugDrawFlagBits
{
    QR_DEBUG_DRAW_ONLY_DIFFUSE_DIRECT_BIT = 1,
    QR_DEBUG_DRAW_ONLY_DIFFUSE_INDIRECT_BIT = 2,
    QR_DEBUG_DRAW_ONLY_SPECULAR_BIT = 4,
    QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_DIRECT_BIT = 8,
    QR_DEBUG_DRAW_UNFILTERED_DIFFUSE_INDIRECT_BIT = 16,
    QR_DEBUG_DRAW_UNFILTERED_SPECULAR_BIT = 32,
    QR_DEBUG_DRAW_ALBEDO_WHITE_BIT = 64,
    QR_DEBUG_DRAW_MOTION_VECTORS_BIT = 128,
    QR_DEBUG_DRAW_GRADIENTS_BIT = 256,

    QR_DEBUG_DRAW_Q2RTX_CORE_BIT = 1024,

    QR_DEBUG_DRAW_GOD_RAYS_BIT = 2048,
    QR_DEBUG_DRAW_STATS_BIT = 4096,
    QR_DEBUG_DRAW_LUMA_BIT = 8192,

    QR_DEBUG_DRAW_PASS_STATS_BIT = 16384,

    QR_DEBUG_DRAW_SPEC_HISTORY_LEN_BIT = (1 << 20),
    QR_DEBUG_DRAW_SPEC_GRADIENT_BIT = (1 << 21),
} QrDebugDrawFlagBits;
typedef QrFlags QrDebugDrawFlags;

typedef struct QrDrawFrameDebugParams
{
    QrDebugDrawFlags drawFlags;
} QrDrawFrameDebugParams;

#define QR_LIGHT_VOLUME_MAX_LOCAL        100
#define QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL 32

typedef struct QrLightVolumeLocal
{
    QrFloat3D   origin;
    float       bounds;
    // Optional non-uniform AABB half-extents in host/game units. When all three axes are > 0,
    // the volume spans [origin - halfExtents, origin + halfExtents]; when zero-initialized,
    // legacy callers setting `bounds > 0` produce a cube of half-extent (0.5 * bounds).
    QrFloat3D   halfExtents;
} QrLightVolumeLocal;

typedef struct QrLocalLightVolumeGenInfo
{
    uint32_t         numClusters;
    const QrFloat3D *pClusterMins;
    const QrFloat3D *pClusterMaxs;
    const uint8_t   *pClusterFlags;
    const uint8_t   *pClusterSkyVisibility;

    QrBool32         hasSceneBounds;
    QrFloat3D        sceneBoundsMin;
    QrFloat3D        sceneBoundsMax;

    float            unitsPerMeter;
    uint32_t         maxVolumes;
} QrLocalLightVolumeGenInfo;

QRAPI QrResult QRCONV qrGenerateLocalLightVolumes(
    const QrLocalLightVolumeGenInfo *pGenInfo,
    QrLightVolumeLocal              *pOutVolumes,
    uint32_t                        *pOutCount);

typedef struct QrDrawFrameIlluminationParams
{
    uint32_t    maxBounceShadows;

    QrBool32    enableSecondBounceForIndirect;

    float       cellWorldSize;

    float       directDiffuseSensitivityToChange;

    float       indirectDiffuseSensitivityToChange;

    float       specularSensitivityToChange;

    float       polygonalLightSpotlightFactor;

    uint32_t    q2DepthGradMode;

    uint32_t    reflRefrEarlyOut;

    uint32_t    neeLightSamples;

    // 1: the direct pass uses the temporal/spatial ReSTIR reservoir instead of
    // the per-frame grid/cluster selection (host cvar rt_restir; 0 keeps the
    // grid/cluster path when idTech8Configured == QR_TRUE).
    // Default: 1 (also treated as 1 when pIlluminationParams is null or
    // idTech8Configured == QR_FALSE)
    uint32_t    restirEnabled;
    // Initial candidates drawn per pixel for the ReSTIR reservoir (host cvar
    // rt_restir_candidates), clamped to 1..64. Temporal and spatial reuse add
    // up to Q2_RESTIR_MAX_SAMPLES source samples on top.
    // Default: 8
    uint32_t    restirCandidates;

    float       giBounceRays;

    QrBool32    denoiserEnabled;

    float       fixedAlbedo;

    float       sunBounceRange;

    float       sunBounceScale;

    uint64_t    *lightUniqueIdIgnoreFirstPersonViewerShadows;

    // Set to QR_TRUE by hosts/editor code configuring the id Tech 8 lighting fields below.
    // When QR_FALSE (legacy zero-initialized host structs), the SDK enables Wave 3
    // id Tech 8 defaults (restirEnabled = 1 with 8 candidates, lightGridEnabled +
    // 15-axis SAT OBB culling, lightVolumeEnabled + 32-slot active streaming,
    // radianceCacheEnabled + same-frame warmup, radianceCacheSplitEnabled, merged Wronski
    // transparencyFroxelEnabled, RGB 2-band SH finalGatherEnabled + standalone W3.2 Indirect
    // Specular, Relief POM ssdoEnabled + contact shadows, multi-window asyncComputeEnabled;
    // restirGiEnabled = 0) and metric defaults.
    QrBool32    idTech8Configured;

    // 1: enables the cascaded world-space light grid (host cvar rt_light_grid).
    // Default: 1 (also treated as 1 when idTech8Configured == QR_FALSE)
    uint32_t    lightGridEnabled;

    // 1: the indirect pass adds the cascaded irradiance-volume term to its SH
    // (host cvar rt_light_volume; 0 keeps screen-space GI only).
    uint32_t    lightVolumeEnabled;
    // Additive weight of the volume SH added by the indirect pass (host cvar
    // rt_light_volume_weight), clamped to 0..1.
    // Default: 0.25
    float       lightVolumeWeight;
    // Visibility rays traced per probe (host cvar rt_light_volume_rays),
    // clamped to 16..64.
    // Default: 16
    uint32_t    lightVolumeRays;

    // Hand-placed local irradiance volumes (10^3 probes each). 'origin' is the
    // cube centre and 'bounds' the full side length in host/game units.
    // Default: 0 slots (up to QR_LIGHT_VOLUME_MAX_LOCAL = 100)
    uint32_t    lightVolumeLocalCount;
    QrLightVolumeLocal lightVolumeLocal[QR_LIGHT_VOLUME_MAX_LOCAL];

    // World radiance cache for volume probe hits (host cvar rt_radiance_cache).
    // cellSize and lodDistance are in host/game units; age is in frames.
    // Default: 1, 0.25 m / 10 u cells, 25.6 m / 1024 u LOD distance, 30 frames
    uint32_t    radianceCacheEnabled;
    float       radianceCacheCellSize;
    float       radianceCacheLodDistance;
    float       radianceCacheAge;

    // 1: split the volume probe update into visibility + cache-shading passes
    // (host cvar rt_radiance_cache_split). Default: 1
    uint32_t    radianceCacheSplitEnabled;

    // ReSTIR GI: reuse the previous frame's indirect bounce sample
    // (host cvar rt_restir_gi). Used when finalGatherEnabled == 0. Default: 0
    uint32_t    restirGiEnabled;

    // 1: glass and particle shading adds the transparency froxel irradiance
    // (host cvar rt_transparency_froxel). Default: 1
    uint32_t    transparencyFroxelEnabled;
    // 0 = 64 x 36 x 32, 1 = 96 x 54 x 48, 2 = 128 x 72 x 64. Default: 1
    uint32_t    transparencyFroxelQuality;
    // Weight of the transparency froxel irradiance in glass/particle consumers:
    // 0 = off, 1 = full. Host cvar rt_transparency_froxel_blend. Default: 1.0
    float       transparencyFroxelBlend;

    // 1: 0-shading 3-tier Final Gather at half/quarter resolution + FP16 SH
    // denoiser + Mattausch temporal filter, bypassing traced indirect shadow rays.
    // Default: 1
    uint32_t    finalGatherEnabled;
    // 0 = (1/2)x(1/2) half-res (default), 1 = (1/4)x(1/4) quarter-res.
    uint32_t    finalGatherQuality;

    // 1: screen-space horizon SSDO + bent normal + Specular Occlusion. Default: 1
    uint32_t    ssdoEnabled;
    // Strength multiplier in [0, 2] (default 1.0).
    float       ssdoStrength;
    // Screen-space horizon search radius in host/game units (metric default 0.45 m).
    float       ssdoRadius;

    // 1: overlap lighting prepass on Async Compute queue when safe. Default: 1
    uint32_t    asyncComputeEnabled;

    // 1: when restirEnabled != 0 and lightGridEnabled != 0, pixels in sparse LightGrid
    // cells (<= 4 local lights, no tail pool) automatically evaluate multi-sample NEE
    // instead of 1-winner spatial/temporal ReSTIR (host cvar rt_restir_adaptive).
    // Default: 1 when pIlluminationParams is null or idTech8Configured == QR_FALSE;
    // pass 1 explicitly when idTech8Configured == QR_TRUE to enable adaptive switching.
    uint32_t    restirAdaptive;
} QrDrawFrameIlluminationParams;

typedef struct QrDrawFrameVolumetricParams
{
    QrBool32    enable;

    QrBool32    useSimpleDepthBased;

    float       volumetricFar; /* meters */
    QrFloat3D   ambientColor;

    float       scaterring; /* inverse meters */

    QrFloat3D   sourceColor;
    QrFloat3D   sourceDirection;

    float       sourceAssymetry;
} QrDrawFrameVolumetricParams;

typedef struct QrDrawFrameLevelFogParams
{
    QrFloat3D   color;

    float       density; /* inverse meters */

    float       skyBlend;
} QrDrawFrameLevelFogParams;

#define QR_MAX_FOG_VOLUMES 8

typedef struct QrFogVolume
{
    /* World-space coordinates in meters. */
    QrFloat3D   pointA;
    QrFloat3D   pointB;

    QrFloat3D   color;

    float       halfExtinctionDistance; /* meters */

    uint32_t    softface;
} QrFogVolume;

typedef struct QrDrawFrameBloomParams
{
    float       bloomIntensity;
    float       inputThreshold;
    float       bloomEmissionMultiplier;
} QrDrawFrameBloomParams;

typedef struct QrPostEffectWipe
{
    float       stripWidth;
    QrBool32    beginNow;
    float       duration;
} QrPostEffectWipe;

typedef struct QrPostEffectRadialBlur
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
} QrPostEffectRadialBlur;

typedef struct QrPostEffectChromaticAberration
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
    float       intensity;
} QrPostEffectChromaticAberration;

typedef struct QrPostEffectInverseBlackAndWhite
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
} QrPostEffectInverseBlackAndWhite;

typedef struct QrPostEffectHueShift
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
} QrPostEffectHueShift;

typedef struct QrPostEffectDistortedSides
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
} QrPostEffectDistortedSides;

typedef struct QrPostEffectWaves
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
    float       amplitude;
    float       speed;
    float       xMultiplier;
} QrPostEffectWaves;

typedef struct QrPostEffectColorTint
{
    QrBool32    isActive;
    float       transitionDurationIn;
    float       transitionDurationOut;
    float       intensity;
    QrFloat3D   color;
} QrPostEffectColorTint;

typedef struct QrPostEffectsBloomParams
{
    QrBool32    isActive;
    float       intensity;
    float       threshold;
    float       knee;
    float       scatter;
    float       radius;
    uint32_t    quality;
} QrPostEffectsBloomParams;

typedef struct QrPostEffectsNearDofParams
{
    float       strength;
    float       focusDistance; /* meters */
    float       maxRadius;      /* screen-space pixels */
} QrPostEffectsNearDofParams;

typedef struct QrPostEffectsSharpenParams
{
    QrBool32    isActive;
    float       strength;
} QrPostEffectsSharpenParams;

typedef struct QrPostEffectsGameplayFeedback
{
    float       damage;
    float       liquid;
    float       pickup;
    float       pickupHeight;
    float       aberration;
    QrFloat3D   pickupColor;
    float       suit;
} QrPostEffectsGameplayFeedback;

typedef struct QrPostEffectsVignetteParams
{
    float       intensity;
    float       start;
    float       end;
    float       roundness;
} QrPostEffectsVignetteParams;

typedef struct QrPostEffectsFilmGrainParams
{
    float       intensity;
    float       size;
} QrPostEffectsFilmGrainParams;

typedef struct QrPostEffectsColorGradingParams
{
    QrBool32    isActive;
    float       temperature;
    float       tint;
    float       contrast;
    float       contrastPivot;
    float       saturation;
    float       vibrance;
    QrFloat3D   lift;
    QrFloat3D   gamma;
    QrFloat3D   gain;
} QrPostEffectsColorGradingParams;

typedef struct QrPostEffectsDistortionParams
{
    QrBool32    isActive;
    float       heatHazeScale;
    float       shockwaveScale;
    float       vortexScale;
    float       chromaticScale;
    float       maxPixelOffset;
    uint32_t    quality;
} QrPostEffectsDistortionParams;

typedef struct QrPostEffectsMotionBlurParams
{
    QrBool32    isActive;
    float       intensity;
    float       cameraMotionScale;
    float       maxBlurRadiusPx;
    uint32_t    sampleCount;
    QrBool32    blurFirstPersonWeapon;
} QrPostEffectsMotionBlurParams;

typedef struct QrPostEffectsWaterDropsParams
{
    QrBool32    isActive;
    float       wetness;        /* [0..1] overall wetness envelope (0 = dry/skip) */
    float       elapsed;        /* seconds since surfacing */
    float       intensity;      /* [0..2] optical refraction multiplier */
    float       density;        /* [0.25..2.0] droplet grid density multiplier */
    float       flowSpeed;      /* [0.1..3.0] trickling speed multiplier */
    QrFloat3D   tint;           /* linear refraction/meniscus tint ({1,1,1} for water) */
} QrPostEffectsWaterDropsParams;

#define QR_MAX_SCREEN_LIQUID_DROPS 64

typedef enum QrScreenLiquidDropKind QR_ENUM_UINT32
{
    QR_SCREEN_LIQUID_DROP_BLOOD = 0,
    QR_SCREEN_LIQUID_DROP_ACID  = 1,
} QrScreenLiquidDropKind;

typedef struct QrScreenLiquidDrop
{
    float                   x;           /* normalized screen X in [-0.5..0.5], centered at 0 (scaled by aspect in shader) */
    float                   y;           /* normalized screen Y (-0.5 top .. +0.5 bottom, +Y downward; may exceed +0.5 while trail drains) */
    float                   radius;      /* base droplet half-width in screen-height units */
    float                   trailLength; /* trailing wet-streak length in screen-height units */
    float                   seed;        /* deterministic path variation seed */
    float                   surge;       /* [0..1] stick-slip vertical tear stretch factor */
    QrScreenLiquidDropKind  kind;
    float                   wiggleAmp;   /* lateral meandering scale */
} QrScreenLiquidDrop;

typedef struct QrPostEffectsScreenDropsParams
{
    QrBool32            isActive;
    float               bloodIntensity; /* [0..2] optical refraction/absorption multiplier */
    float               acidIntensity;  /* [0..2] optical refraction/absorption multiplier */
    QrFloat3D           bloodTint;      /* linear arterial blood tint */
    QrFloat3D           acidTint;       /* linear Quake acid tint */
    float               gravityDirX;    /* unit 2D screen-space gravity direction; {0,0} falls back to invView/worldUp */
    float               gravityDirY;
    uint32_t            dropCount;      /* active count clamped to QR_MAX_SCREEN_LIQUID_DROPS */
    QrScreenLiquidDrop  drops[QR_MAX_SCREEN_LIQUID_DROPS];
} QrPostEffectsScreenDropsParams;

typedef enum QrScreenLiquidEmergeKind QR_ENUM_UINT32
{
    QR_SCREEN_LIQUID_EMERGE_WATER = 0,
    QR_SCREEN_LIQUID_EMERGE_ACID  = 1,
} QrScreenLiquidEmergeKind;

typedef enum QrScreenLiquidsFlagBits
{
    /* Pause timers and droplet motion while keeping existing drops/condensation visible. */
    QR_SCREEN_LIQUIDS_FROZEN_BIT                    = 1u << 0,
    /* Treat camera as dry for automatic emerge detection (e.g. lava-mapped-to-water or menu preview). */
    QR_SCREEN_LIQUIDS_IGNORE_CAMERA_MEDIA_BIT       = 1u << 1,
    /* Opt out of automatic GPU-particle screen-hit consumption so the host can poll qrConsumeGpuParticleScreenHits manually. */
    QR_SCREEN_LIQUIDS_DISABLE_GPU_PARTICLE_HITS_BIT = 1u << 2,
} QrScreenLiquidsFlagBits;
typedef QrFlags QrScreenLiquidsFlags;

typedef enum QrScreenLiquidSplashFlagBits
{
    /* Treat `count` as the minimum active count of `kind` rather than an additive splash count. */
    QR_SCREEN_LIQUID_SPLASH_ENSURE_MIN_COUNT_BIT = 1u << 0,
    /* Snap 2D screen gravity to the current camera tilt before computing edge spawn positions. */
    QR_SCREEN_LIQUID_SPLASH_SNAP_GRAVITY_BIT     = 1u << 1,
} QrScreenLiquidSplashFlagBits;
typedef QrFlags QrScreenLiquidSplashFlags;

typedef struct QrScreenLiquidSplashInfo
{
    QrScreenLiquidDropKind      kind;
    uint32_t                    count;
    float                       sizeScale;
    float                       cooldownSec;
    QrScreenLiquidSplashFlags   flags;
} QrScreenLiquidSplashInfo;

typedef struct QrScreenLiquidsStatus
{
    QrBool32    waterEmergeActive;
    QrBool32    acidEmergeActive;
    uint32_t    activeBloodDropCount;
    uint32_t    activeAcidDropCount;
    QrBool32    acidSuppressingBlood;
} QrScreenLiquidsStatus;

typedef struct QrPostEffectsScreenLiquidsParams
{
    /* Durations/densities <= 0 and all-zero tints select canonical SDK defaults;
       intensities are kept verbatim (clamped to [0..2]) so 0 disables visible output. */
    QrBool32                waterEnabled;
    float                   waterIntensity;
    float                   waterDuration;
    float                   waterDensity;
    QrFloat3D               waterTint;

    QrBool32                bloodEnabled;
    float                   bloodIntensity;
    float                   bloodDuration;
    float                   bloodDensity;
    QrFloat3D               bloodTint;

    QrBool32                acidEnabled;
    float                   acidIntensity;
    float                   acidDuration;
    float                   acidHitDuration;
    float                   acidDensity;
    QrFloat3D               acidTint;

    QrScreenLiquidsFlags    flags;
} QrPostEffectsScreenLiquidsParams;

typedef enum QrDistortionType QR_ENUM_UINT32
{
    QR_DISTORTION_TYPE_HEAT_HAZE = 0,
    QR_DISTORTION_TYPE_SHOCKWAVE = 1,
    QR_DISTORTION_TYPE_VORTEX = 2,
    QR_DISTORTION_TYPE_HEAT_BOX = 3,
} QrDistortionType;

typedef struct QrDistortionPrimitive
{
    QrDistortionType    type;
    QrFloat3D           position;       /* world-space meters (for HEAT_BOX: box center) */
    QrFloat3D           axis;           /* direction (HEAT_HAZE/VORTEX), {0,0,0}=worldUp, or half-extents (HEAT_BOX) */
    float               radius;         /* meters (HEAT_BOX: optional horizontal edge feather, 0 = auto) */
    float               height;         /* meters (plume height, shell thickness, or HEAT_BOX height) */
    float               strength;
    float               frequency;
    float               speed;
    float               dispersion;
    float               rimHighlight;
    float               fade;
    float               seed;
} QrDistortionPrimitive;

#define QR_MAX_DISTORTION_PRIMITIVES 64

typedef struct QrPostEffectsUnderwaterParams
{
    QrBool32    isActive;              /* 0 disables underwater murk, particles, and blur */
    float       murkIntensity;         /* [0..2], default 1.0 */
    float       murkDensity;           /* [0..3], default 1.0 */
    float       blurStrength;          /* [0..2], default 1.0 */
    float       particleIntensity;     /* [0..2], default 1.0 */
    float       particleDensity;       /* [0..2], default 1.0 */
    QrBool32    murkSoftnessConfigured;/* QR_FALSE uses default 1.0; QR_TRUE uses murkSoftness below */
    float       murkSoftness;          /* [0..2], default 1.0 (0 = crisp, 1 = smooth, 2 = ultra-soft) */
} QrPostEffectsUnderwaterParams;

typedef struct QrDrawFramePostEffectsParams
{
    const QrPostEffectWipe                  *pWipe;
    const QrPostEffectRadialBlur            *pRadialBlur;
    const QrPostEffectChromaticAberration   *pChromaticAberration;
    const QrPostEffectInverseBlackAndWhite  *pInverseBlackAndWhite;
    const QrPostEffectHueShift              *pHueShift;
    const QrPostEffectDistortedSides        *pDistortedSides;
    const QrPostEffectWaves                 *pWaves;
    const QrPostEffectColorTint             *pColorTint;
    const QrPostEffectsBloomParams          *pBloom;
    const QrPostEffectsNearDofParams        *pNearDof;
    const QrPostEffectsSharpenParams        *pSharpen;
    const QrPostEffectsGameplayFeedback     *pGameplayFeedback;
    const QrPostEffectsVignetteParams       *pVignette;
    const QrPostEffectsFilmGrainParams      *pFilmGrain;
    float                                   localExposure;
    const QrPostEffectsColorGradingParams   *pColorGrading;
    const QrPostEffectsDistortionParams     *pDistortion;
    const QrPostEffectsMotionBlurParams     *pMotionBlur;
    const QrPostEffectsWaterDropsParams     *pWaterDrops;
    const QrPostEffectsWaterDropsParams     *pBloodDrops;
    const QrPostEffectsWaterDropsParams     *pAcidDrops;
    const QrPostEffectsScreenDropsParams    *pScreenDrops;
    const QrPostEffectsScreenLiquidsParams  *pScreenLiquids;
    const QrPostEffectsUnderwaterParams     *pUnderwater;
} QrDrawFramePostEffectsParams;

typedef enum QrMediaType
{
    QR_MEDIA_TYPE_VACUUM,
    QR_MEDIA_TYPE_WATER,
    QR_MEDIA_TYPE_GLASS,
    QR_MEDIA_TYPE_ACID,
} QrMediaType;

typedef struct QrDrawFrameReflectRefractParams
{
    uint32_t    maxReflectRefractDepth;

    QrMediaType typeOfMediaAroundCamera;

    float       indexOfRefractionGlass;

    float       indexOfRefractionWater;
    QrBool32    forceNoWaterRefraction;
    float       waterWaveSpeed; /* meters per second */
    float       waterWaveNormalStrength;

    float       turbWarpStrength;

    QrFloat3D   waterColor; /* transmittance over one meter */

    QrFloat3D   acidColor; /* transmittance over one meter */
    float       acidDensity;

    float       waterWaveTextureDerivativesMultiplier;

    float       waterTextureAreaScale; /* meters */

    QrBool32    disableBackfaceReflectionsForNoMediaChange;

    QrBool32    portalNormalTwirl;

    QrBool32    glassShadows;
    QrBool32    glassDenoise;
    QrBool32    glassParticles;

    /* Hybrid stylized water & acid caustics (underwater refracted + above-water
       reflected onto cave vaults/walls from sun and local lights). Active by
       default when causticsConfigured == 0 using SDK defaults; set
       causticsConfigured = QR_TRUE to override any field or disable via
       causticsEnabled = QR_FALSE. */
    QrBool32    causticsConfigured;
    QrBool32    causticsEnabled;
    float       causticsIntensity;            /* overall multiplier, default 1.0 */
    float       causticsReflectedIntensity;   /* above-water ceiling/wall multiplier, default 1.0 */
    float       causticsScale;                /* dimensionless pattern scale multiplier, default 1.0 */
    float       causticsDispersion;           /* chromatic RGB dispersion [0..2], default 1.0 */
    float       causticsMaxDistance;          /* max distance from water surface (meters), default 12.0 */
} QrDrawFrameReflectRefractParams;

typedef enum QrRenderUpscaleTechnique
{
    QR_RENDER_UPSCALE_TECHNIQUE_LINEAR,
    QR_RENDER_UPSCALE_TECHNIQUE_NEAREST,
    QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR3,           /* AMD FSR 3.x analytical upscaler only */
    QR_RENDER_UPSCALE_TECHNIQUE_NVIDIA_DLSS,
    QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4,           /* AMD FSR 4.x ML upscaler only (no 3.x fallback) */
} QrRenderUpscaleTechnique;

typedef enum QrRenderSharpenTechnique
{
    QR_RENDER_SHARPEN_TECHNIQUE_NONE,
    QR_RENDER_SHARPEN_TECHNIQUE_NAIVE,
    QR_RENDER_SHARPEN_TECHNIQUE_AMD_CAS,
} QrRenderSharpenTechnique;

typedef enum QrRenderResolutionMode
{
    QR_RENDER_RESOLUTION_MODE_CUSTOM,
    QR_RENDER_RESOLUTION_MODE_ULTRA_PERFORMANCE,
    QR_RENDER_RESOLUTION_MODE_PERFORMANCE,
    QR_RENDER_RESOLUTION_MODE_BALANCED,
    QR_RENDER_RESOLUTION_MODE_QUALITY,
    QR_RENDER_RESOLUTION_MODE_ULTRA_QUALITY,
    QR_RENDER_RESOLUTION_MODE_NATIVE_AA,
} QrRenderResolutionMode;

typedef struct QrDrawFrameRenderResolutionParams
{
    QrRenderUpscaleTechnique    upscaleTechnique;
    QrRenderSharpenTechnique    sharpenTechnique;
    QrRenderResolutionMode      resolutionMode;

    QrExtent2D                  customRenderSize;

    const QrExtent2D            *pPixelizedRenderSize;
} QrDrawFrameRenderResolutionParams;

typedef enum QrDrawFrameRayCullFlagBits
{
    QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT  = 1,
    QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT  = 2,
    QR_DRAW_FRAME_RAY_CULL_WORLD_2_BIT  = 4,
    QR_DRAW_FRAME_RAY_CULL_SKY_BIT      = 8,
} QrDrawFrameRayCullFlagBits;
typedef QrFlags QrDrawFrameRayCullFlags;

typedef struct QrDrawFrameInfo
{
    float                   view[16]; /* column-major world-to-view; translation in meters */

    QrFloat3D               worldUpVector;

    float                   fovYRadians;

    float                   cameraNear; /* meters */
    float                   cameraFar; /* meters */

    float                   rayLength; /* meters */

    QrDrawFrameRayCullFlags rayCullMaskWorld;

    QrBool32                disableRayTracedGeometry;
    QrBool32                disableRasterization;

    double                  currentTime;
    QrBool32                disableEyeAdaptation;
    QrBool32                forceAntiFirefly;

    const QrDrawFrameRenderResolutionParams     *pRenderResolutionParams;
    const QrDrawFrameIlluminationParams         *pIlluminationParams;
    const QrDrawFrameVolumetricParams           *pVolumetricParams;
    const QrDrawFrameTonemappingParams          *pTonemappingParams;
    const QrDrawFrameBloomParams                *pBloomParams;
    const QrDrawFrameReflectRefractParams       *pReflectRefractParams;
    const QrDrawFrameSkyParams                  *pSkyParams;
    const QrDrawFrameTexturesParams             *pTexturesParams;
    const QrDrawFrameLevelFogParams             *pLevelFogParams;
    const QrDrawFrameDebugParams                *pDebugParams;
    QrDrawFramePostEffectsParams                postEffectParams;
    QrBool32                                   renderUiOnly;
    QrBool32                                   enableCpuProfiling;
} QrDrawFrameInfo;

QRAPI QrResult QRCONV qrDrawFrame(
    QrInstance                          qrInstance,
    const QrDrawFrameInfo               *pDrawInfo);

QRAPI QrResult QRCONV qrSetFogVolumes(
    QrInstance                          qrInstance,
    uint32_t                            count,
    const QrFogVolume                   *pVolumes);

QRAPI QrResult QRCONV qrUploadDistortions(
    QrInstance                          qrInstance,
    uint32_t                            count,
    const QrDistortionPrimitive         *pPrimitives);

QRAPI QrResult QRCONV qrAddScreenLiquidSplash(
    QrInstance                          qrInstance,
    const QrScreenLiquidSplashInfo      *pSplashInfo);

QRAPI QrResult QRCONV qrTriggerScreenLiquidEmerge(
    QrInstance                          qrInstance,
    QrScreenLiquidEmergeKind            kind);

QRAPI QrResult QRCONV qrResetScreenLiquids(
    QrInstance                          qrInstance);

QRAPI QrResult QRCONV qrGetScreenLiquidsStatus(
    QrInstance                          qrInstance,
    QrScreenLiquidsStatus               *pOutStatus);

QRAPI QrBool32 QRCONV qrIsRenderUpscaleTechniqueAvailable(
    QrInstance                          qrInstance,
    QrRenderUpscaleTechnique            technique);

/* AMD FSR frame generation (FidelityFX API, Vulkan frame-generation swapchain). The FFX binaries
 * are loaded at run time from the directory of the executable (or of the renderer module, or
 * $QRAY_FFX_DIR): the signed AMD loader (FSR 4.x / FG 4.x add-on pack) is preferred, the open
 * source FSR 3.1 / FG 3.1 provider is the fallback. Without either, frame generation is
 * unavailable and the native swapchain is kept. */
typedef enum QrFrameGenerationMode QR_ENUM_UINT32
{
    QR_FRAME_GENERATION_MODE_OFF  = 0,
    QR_FRAME_GENERATION_MODE_FSR4 = 1, /* machine-learning FG 4.x+ only (no 3.x fallback) */
    QR_FRAME_GENERATION_MODE_FSR3 = 2, /* analytical FG 3.x only */
} QrFrameGenerationMode;

typedef struct QrFrameGenerationInfo
{
    QrFrameGenerationMode mode;
    QrBool32              allowAsyncCompute;     /* run the interpolation on the async-compute queue */
    QrBool32              drawDebugPacingLines;
    QrBool32              drawDebugTearLines;
} QrFrameGenerationInfo;

typedef struct QrFrameGenerationStatus
{
    QrBool32              available;             /* an FG provider and the required queues exist */
    QrBool32              active;                /* the FG swapchain is live and interpolating */
    QrFrameGenerationMode mode;                  /* requested mode */
    const char           *pFrameGenerationProvider; /* e.g. "4.0.2", "3.1.6"; "" when inactive */
    const char           *pSwapchainProvider;    /* e.g. "4.0.0", "3.1.7"; "" when inactive */
    const char           *pUpscaleProvider;      /* provider of the FSR upscale context, "" when none */
    uint32_t              presentedFpsX10;       /* presented frames per second x10 incl. generated */
} QrFrameGenerationStatus;

QRAPI QrBool32 QRCONV qrIsFrameGenerationAvailable(
    QrInstance                          qrInstance,
    QrFrameGenerationMode               mode);

/* Takes effect at the next frame; enabling/disabling recreates the swapchain. The strings of
 * QrFrameGenerationStatus stay valid until the next qrSetFrameGeneration or qrDestroyInstance. */
QRAPI QrResult QRCONV qrSetFrameGeneration(
    QrInstance                          qrInstance,
    const QrFrameGenerationInfo        *pInfo);

QRAPI QrResult QRCONV qrGetFrameGenerationStatus(
    QrInstance                          qrInstance,
    QrFrameGenerationStatus            *pStatus);

QRAPI QrBool32 QRCONV qrIsSuspended(
    QrInstance                          qrInstance);

#define QR_GPU_PASS_COUNT 21

#define QR_RAY_STATS_CATEGORY_COUNT 9

typedef enum QrCpuPassIndex QR_ENUM_UINT32
{
    QR_CPU_PASS_PREPARE = 0,
    QR_CPU_PASS_HOT_RELOAD,
    QR_CPU_PASS_DESCRIPTORS,
    QR_CPU_PASS_STAGING,
    QR_CPU_PASS_LEGACY_AS,
    QR_CPU_PASS_SLOT_WAIT,
    QR_CPU_PASS_SLOT_GC,
    QR_CPU_PASS_GPU_TIMINGS,
    QR_CPU_PASS_RHI_SETUP,
    QR_CPU_PASS_SCENE,
    QR_CPU_PASS_COMPOSE,
    QR_CPU_PASS_UPSCALE,
    QR_CPU_PASS_POST,
    QR_CPU_PASS_UI,
    QR_CPU_PASS_POSTUI,
    QR_CPU_PASS_PRESENT_RECORD,
    QR_CPU_PASS_RHI_SUBMIT,
    QR_CPU_PASS_LEGACY_SUBMIT,
    QR_CPU_PASS_PRESENT,
    QR_CPU_PASS_FRAME_FENCE_WAIT,
    QR_CPU_PASS_PRESENT_WAIT,
    QR_CPU_PASS_IMAGE_ACQUIRE,
    QR_CPU_PASS_BEGIN_OTHER,
    QR_CPU_PASS_PRESENT_FENCE_WAIT,
    QR_CPU_PASS_COUNT,
} QrCpuPassIndex;

#define QR_DYNAMIC_BLAS_FILTER_MAX 20

typedef struct QrDynamicBlasFilterCounters
{
    uint32_t    filter;
    uint32_t    builds;
    uint32_t    recreates;
    uint32_t    positionalFails;
    uint32_t    sortedPassPositionalFails;
    uint32_t    sortedFails;
    uint32_t    sortedCountFails;
    uint32_t    sortedShapeFails;
    uint32_t    geometryCount;
    uint32_t    envelopeCount;
    uint32_t    envelopePrimitives;
    uint32_t    listPrimitives;
    int64_t     failDeltaSum;
    int32_t     failDeltaMin;
    int32_t     failDeltaMax;
} QrDynamicBlasFilterCounters;

typedef struct QrFrameStats
{
    uint32_t    raysTotal;
    uint32_t    raysPerCategory[QR_RAY_STATS_CATEGORY_COUNT];
    uint32_t    fpsX10; // completed-presentation FPS when fences are available; render FPS otherwise
    QrBool32    gpuTimingValid;
    float       gpuFrameMs;
    float       gpuPassMs[QR_GPU_PASS_COUNT];

    uint32_t    apiCalls;
    uint32_t    apiCallsGeometry;
    uint32_t    apiCallsRasterized;
    uint32_t    apiCallsLights;

    QrBool32    cpuTimingValid;
    QrBool32    renderedUiOnly;
    float       cpuPassMs[QR_CPU_PASS_COUNT];

    uint32_t    raysParticle;
    uint64_t    rasterUploadBytes;
    uint32_t    rasterUploadDroppedBatches;
    uint32_t    dynamicBlasBuilds;
    uint32_t    dynamicBlasRecreations;
    float       dynamicBlasCreateMs;
    uint32_t    dynamicFilterCount;
    QrDynamicBlasFilterCounters dynamicFilters[QR_DYNAMIC_BLAS_FILTER_MAX];
    uint32_t    staticWorldRebuilds;
    uint32_t    staticMovableRebuilds;
    uint32_t    staticMovableRefits;
    uint32_t    instancedMeshCount;
    uint32_t    instancedInstanceCount;
    uint32_t    tlasRecreations;
} QrFrameStats;

QRAPI QrResult QRCONV qrGetFrameStatsEx(
    QrInstance                          qrInstance,
    QrFrameStats                       *pStats);

QRAPI const char *QRCONV qrGetCpuPassName(uint32_t passIndex);

typedef struct QrAdapterInfo
{
    char        name[256];
    char        driverName[256];
    char        driverInfo[256];
    uint32_t    vendorId;
    uint32_t    deviceId;
    uint32_t    driverVersion;
    uint32_t    apiVersion;
} QrAdapterInfo;

QRAPI QrResult QRCONV qrGetAdapterInfo(
    QrInstance                          qrInstance,
    QrAdapterInfo                      *pInfo);

QRAPI QrResult QRCONV qrRequestScreenshot(
    QrInstance                          qrInstance,
    const char                         *pFilePath);

#define QR_FRAME_ID_LATEST 0

typedef enum QrFrameReadbackFormat
{
    QR_FRAME_READBACK_FORMAT_RGBA8_UNORM,
    QR_FRAME_READBACK_FORMAT_BGRA8_UNORM,
    QR_FRAME_READBACK_FORMAT_RGBA16F,
} QrFrameReadbackFormat;

typedef struct QrFrameReadbackInfo
{
    uint32_t                width;
    uint32_t                height;
    uint32_t                rowPitch;
    uint32_t                reserved0;
    uint64_t                bufferSize;
    QrFrameReadbackFormat   format;
    QrBool32                includeUi;
    uint32_t                reserved1;
    void                   *pDst;
    uint64_t                frameId;
} QrFrameReadbackInfo;

QRAPI QrResult QRCONV qrGetFrameReadbackRequirements(
    QrInstance                          qrInstance,
    QrFrameReadbackFormat               format,
    QrBool32                            includeUi,
    uint32_t                           *pWidth,
    uint32_t                           *pHeight,
    uint32_t                           *pRowPitch,
    uint64_t                           *pBufferSize);

QRAPI QrResult QRCONV qrRequestFrameReadback(
    QrInstance                          qrInstance,
    const QrFrameReadbackInfo          *pInfo,
    uint64_t                           *pRequestId);

QRAPI QrResult QRCONV qrGetFrameReadbackStatus(
    QrInstance                          qrInstance,
    uint64_t                            requestId,
    QrBool32                           *pDone);

QRAPI QrResult QRCONV qrGetFrameStats(
    QrInstance                          qrInstance,
    uint32_t                           *pRays,
    uint32_t                           *pFpsX10);

typedef struct QrIdTech8GpuTimings
{
    QrBool32                valid;
    QrBool32                asyncComputeActive;
    float                   frameTotalMs;
    float                   lightGridMs;
    float                   lightVolumeTraceMs;
    float                   lightVolumeShadeMs;
    float                   lightVolumeIntegrateMs;
    float                   wrcWarmupMs;
    float                   finalGatherMs;
    float                   giDenoiseMs;
    float                   giUpscaleMs;
    float                   indSpecHiZMs;
    float                   indSpecTraceMs;
    float                   indSpecUpscaleMs;
    float                   ssdoTraceMs;
    float                   ssdoDenoiseMs;
    float                   froxelsMs;
    float                   directRestirMs;
    float                   streamlinedComposeMs;
    uint64_t                framebufferAllocatedBytes;
} QrIdTech8GpuTimings;

QRAPI QrResult QRCONV qrGetIdTech8GpuTimings(
    QrInstance                          qrInstance,
    QrIdTech8GpuTimings                *pTimings);

typedef struct QrComposePostGpuTimings
{
    QrBool32                valid;
    float                   composeTemporalMs;
    float                   composeAtrousMs;
    float                   composeOverlayMs;
    float                   composeOpticalMs;
    float                   postFinishMs;
    float                   postCopyMs;
} QrComposePostGpuTimings;

QRAPI QrResult QRCONV qrGetComposePostGpuTimings(
    QrInstance                          qrInstance,
    QrComposePostGpuTimings            *pTimings);

typedef struct QrWaterGpuTimings
{
    QrBool32                valid;
    float                   waterCausticsMs;
    float                   waterMurkMs;
    float                   liquidWavesMs;
} QrWaterGpuTimings;

QRAPI QrResult QRCONV qrGetWaterGpuTimings(
    QrInstance                          qrInstance,
    QrWaterGpuTimings                  *pTimings);

QRAPI const char* QRCONV qrGetGpuPassName(
    uint32_t                            passIndex);

QRAPI const char* QRCONV qrGetResultDescription(QrResult result);

typedef enum QrHdrDisplayMode QR_ENUM_UINT32
{
    QR_HDR_DISPLAY_MODE_OFF      = 0,
    QR_HDR_DISPLAY_MODE_HDR10_PQ = 1,
    QR_HDR_DISPLAY_MODE_SCRGB    = 2,
    QR_HDR_DISPLAY_MODE_AUTO     = 3,
} QrHdrDisplayMode;

typedef struct QrHdrDisplayInfo
{
    QrHdrDisplayMode mode;
    float            peakBrightnessNits;
    float            paperWhiteNits;
} QrHdrDisplayInfo;

typedef struct QrHdrDisplayStatus
{
    QrBool32         hdrSupported;
    QrBool32         hdrActive;
    QrHdrDisplayMode activeMode;
    float            peakBrightnessNits;
    float            paperWhiteNits;
} QrHdrDisplayStatus;

QRAPI QrResult QRCONV qrSetHdrDisplay(
    QrInstance                          qrInstance,
    const QrHdrDisplayInfo             *pInfo);

/* Thread-safe, lock-free snapshot query: safe to call concurrently from UI or worker threads
 * regardless of device suspension state while frame rendering runs on another thread. */
QRAPI QrResult QRCONV qrGetHdrDisplayStatus(
    QrInstance                          qrInstance,
    QrHdrDisplayStatus                 *pStatus);

typedef enum QrSubdivisionScheme QR_ENUM_UINT32
{
    QR_SUBDIVISION_SCHEME_LOOP          = 0,
    QR_SUBDIVISION_SCHEME_CATMULL_CLARK = 1,
} QrSubdivisionScheme;

typedef struct QrSubdivisionParams
{
    QrBool32            enabled;           /* Master enable for explicit SUBDIVIDE_BIT uploads */
    QrSubdivisionScheme scheme;            /* Default scheme (LOOP or CATMULL_CLARK) */
    uint32_t            maxLevel;          /* Max subdivision level in [0..2] */
    float               creaseAngleDeg;    /* Dihedral crease angle in degrees [0..180] (default 45.0f) */
    float               phongStrength;     /* Shrinkage compensation in [0..1] (default 0.25f) */
    QrBool32            bakedNormalBasis;  /* Default coarse-normal basis preservation for baked normal maps */
    float               lodLevel2Distance; /* Max distance in meters for Level 2 (<= 0 disables LOD downgrade; default 8.0f) */
    float               lodLevel1Distance; /* Max distance in meters for Level 1 (<= 0 disables LOD downgrade; default 22.0f) */
} QrSubdivisionParams;

QRAPI QrResult QRCONV qrSetSubdivisionParams(
    QrInstance                          qrInstance,
    const QrSubdivisionParams          *pParams);

QRAPI QrResult QRCONV qrGetSubdivisionParams(
    QrInstance                          qrInstance,
    QrSubdivisionParams                *pParams);

#ifdef __cplusplus
}
#endif

#endif
