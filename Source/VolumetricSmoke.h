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

#include <cstddef>
#include <cstdint>
#include <vector>

#include <qray/qray.h>

namespace qray
{
    class VisibilityZoneGraph;
    struct VisibilityZoneFrameState;

    inline constexpr uint32_t MAX_VOLUMETRIC_SMOKE_PUFFS        = 2048u;
    inline constexpr uint32_t MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS = 1024u;
    inline constexpr uint32_t SMOKE_FROXEL_CLUSTER_MAX_PUFFS    = 256u;
    inline constexpr uint32_t SMOKE_NOISE_3D_SIZE               = 128u;
    inline constexpr uint32_t SMOKE_TLAS_INSTANCE_ID            = 1u;
    inline constexpr uint32_t GPU_PARTICLE_TLAS_INSTANCE_ID     = 2u;
    inline constexpr uint32_t SMOKE_PUFF_FLAG_LIQUID_CLOUD      = 1u << 0;

    struct VolumetricSmokePuff
    {
        float    centerRadius[4];      // xyz = world meters, w = puff radius (m)
        float    ageSeedAlphaDens[4];  // x = age01, y = seed, z = alpha, w = density
        float    noiseParams[4];       // x = shapeScale, y = mediumScale, z = detailScale, w = windSpeed
        float    lookParams[4];        // x = displace, y = breakup, z = edgePower, w = edgeGain
        uint32_t packedColor;          // RGBA8 tint
        uint32_t cluster;              // 1-shifted PVS cluster
        uint32_t textureIndex;         // material albedo texture index
        uint32_t flags;                // reserved flags
    };
    static_assert(sizeof(VolumetricSmokePuff) == 80, "VolumetricSmokePuff must be 80 bytes");
    static_assert(offsetof(VolumetricSmokePuff, packedColor) == 64, "packedColor offset mismatch");

    struct VolumetricSmokeLit
    {
        float sunAndSky[4];           // rgb = direct sun irradiance * shadow, w = upward sky vis
        float localDirAndDist[3][4];  // [0..2]: xyz = unit dir to light, w = soft shadow radius
        float localColorAndParam[3][4]; // [0..2]: rgb = attenuated light * shadow, w = phase / param
        float ambientIrradiance[4];   // rgb = 3D hemisphere ambient + bounce, w = bounce floor
    };
    static_assert(sizeof(VolumetricSmokeLit) == 128, "VolumetricSmokeLit must be 128 bytes");

    struct VolumetricSmokeParams
    {
        uint32_t puffCount;
        uint32_t halfWidth;
        uint32_t halfHeight;
        uint32_t fullWidth;

        uint32_t fullHeight;
        uint32_t tileCountX;
        uint32_t tileCountY;
        uint32_t frameIndex;

        float    time;
        float    windDirX;
        float    windDirY;
        float    windDirZ;

        float    scatterAlbedo;
        float    extinctionScale;
        float    anisotropyG;
        float    multiScatterAtten;

        float    cameraPosX;
        float    cameraPosY;
        float    cameraPosZ;
        float    pad0;
    };
    static_assert(sizeof(VolumetricSmokeParams) == 80, "VolumetricSmokeParams must be 80 bytes");

    struct VolumetricSmokeCullParams
    {
        float frustumPlanes[6][4] = {};
        float cameraPos[3] = {};
        float maxDistance = 0.0f;
        bool enableFrustumCull = false;
        bool enableDistanceCull = false;
        const VisibilityZoneGraph *pZoneGraph = nullptr;
        const VisibilityZoneFrameState *pZoneState = nullptr;
        uint32_t *pOutZoneCulledCount = nullptr;
    };

    VolumetricSmokeCullParams ExtractSmokeCullParams(
        const float viewProjColMajor[16],
        const float cameraPos[3],
        float maxDistance);

    void ExtractVolumetricSmokePuffs(
        const QrRasterizedGeometryUploadInfo &info,
        uint32_t textureIndex,
        std::vector<VolumetricSmokePuff> &outPuffs);

    void CompactVolumetricSmokePuffs(
        const VolumetricSmokePuff *pInPuffs,
        uint32_t inCount,
        std::vector<VolumetricSmokePuff> &outPuffs,
        uint32_t maxActivePuffs = MAX_ACTIVE_VOLUMETRIC_SMOKE_PUFFS);

    void CompactVolumetricSmokePuffs(
        const VolumetricSmokePuff *pInPuffs,
        uint32_t inCount,
        std::vector<VolumetricSmokePuff> &outPuffs,
        uint32_t maxActivePuffs,
        const VolumetricSmokeCullParams *pCullParams);
}
