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

constexpr float LIQUID_WAVE_Z_QUANT_METERS = 0.5f;
constexpr float LIQUID_WAVE_TARGET_EDGE_DEFAULT = 0.35f;
constexpr float LIQUID_WAVE_TARGET_EDGE_MAX = 1.0f;
constexpr uint32_t LIQUID_WAVE_MAX_REST_VERTICES = 48000u;
constexpr float LIQUID_WAVE_SHORE_FADE_METERS = 0.45f;
constexpr float LIQUID_WAVE_MIN_UP_DOT = 0.70f;
constexpr float LIQUID_WAVE_WELD_QUANT_METERS = 0.002f;

struct QueuedStaticLiquidUpload
{
    uint64_t sourceUniqueID = 0;
    QrGeometryUploadInfo info = {};
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
    bool hasLocalBounds = false;
    QrFloat3D localMin = {};
    QrFloat3D localMax = {};
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;

    void RefreshPointers()
    {
        info.pVertices = vertices.empty() ? nullptr : vertices.data();
        info.vertexCount = static_cast<uint32_t>(vertices.size());
        info.pIndices = indices.empty() ? nullptr : indices.data();
        info.indexCount = static_cast<uint32_t>(indices.size());
        info.pPortalIndex = nullptr;
    }
};

struct LiquidPoolTri2D
{
    float ax = 0.0f;
    float ay = 0.0f;
    float bx = 0.0f;
    float by = 0.0f;
    float cx = 0.0f;
    float cy = 0.0f;
    float minX = 0.0f;
    float maxX = 0.0f;
    float minY = 0.0f;
    float maxY = 0.0f;
};

struct LiquidPoolSurface
{
    float minXY[2] = {};
    float maxXY[2] = {};
    float planeHeight = 0.0f;
    int32_t zBucket = 0;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
    float maxAmplitude = 0.0f;
    float waveSpeed = 0.0f;
    float damping = 0.0f;
    std::vector<LiquidPoolTri2D> tris2D;
};

struct LiquidWakeMoverBounds
{
    float min[3] = {};
    float max[3] = {};
    float prevMin[3] = {};
    float prevMax[3] = {};
    bool hasPrev = false;
    bool allowAutoSplash = true;
};

struct LiquidAutoSplashEvent
{
    float position[3] = {};
    float normal[3] = {};
    float velocity[3] = {};
    float sizeScale = 0.5f;
    float impactEnergy = 1.0f;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
};

struct LiquidWakeCameraState
{
    bool hasPrev = false;
    float prevPos[3] = {};
};

struct LiquidWakeGenerateInput
{
    const std::vector<LiquidPoolSurface> *pools = nullptr;
    const float *sceneUp = nullptr;
    const float *cameraPos = nullptr;
    bool hasCameraPos = false;
    const std::vector<LiquidWakeMoverBounds> *movers = nullptr;
    float dt = 0.0f;
};

struct LiquidWakeGenerateOutput
{
    LiquidWakeCameraState *cameraState = nullptr;
    std::vector<QrLiquidWaveImpulseInfo> *impulses = nullptr;
    std::vector<LiquidAutoSplashEvent> *autoSplashes = nullptr;
    size_t maxImpulses = 0u;
    size_t maxAutoSplashes = 16u;
};

struct alignas(16) ShLiquidWaveGeomTransform
{
    float localFromWorld[3][4];
    float model3x3[3][4];
};
static_assert(sizeof(ShLiquidWaveGeomTransform) == 96, "ShLiquidWaveGeomTransform must be 96 bytes");

struct alignas(16) ShLiquidWaveRestVertex
{
    float worldRestPosAndShore[4];
    float worldRestNormalAndMaxAmp[4];
    uint32_t dstBaseSlot0Vertex;
    uint32_t ringStrideVertices;
    uint32_t transformIndex;
    uint32_t packedPoolAndMedium;
};
static_assert(sizeof(ShLiquidWaveRestVertex) == 48, "ShLiquidWaveRestVertex must be 48 bytes");

struct LiquidWaveBatchMeta
{
    uint64_t uniqueID = 0;
    uint32_t baseSlot0Vertex = 0;
    uint32_t ringStrideVertices = 0;
    uint32_t restVertexOffset = 0;
    uint32_t restVertexCount = 0;
    uint32_t filter = 0;
    uint32_t filterGeomIndex = 0;
    QrParticleMediumKind medium = QR_PARTICLE_MEDIUM_AIR;
};

struct LiquidWaveGeomSlotMeta
{
    uint32_t filter = 0;
    uint32_t filterGeomIndex = 0;
    uint32_t baseSlot0Vertex = 0;
    uint32_t ringStrideVertices = 0;
};

struct LiquidWaveBuildResult
{
    std::vector<QueuedStaticLiquidUpload> outputs;
    std::vector<bool> outputIsWaveSurface;
    std::vector<LiquidPoolSurface> pools;
    std::vector<ShLiquidWaveGeomTransform> transforms;
    std::vector<ShLiquidWaveRestVertex> restVertices;
    std::vector<LiquidWaveBatchMeta> batches;
    float sceneUp[3] = { 0.0f, 0.0f, 1.0f };
};

void BuildLiquidWaveBasis(const float sceneUp[3], float outAxisX[3], float outAxisY[3]);

QrParticleMediumKind ClassifyStaticLiquidGeometry(const QrGeometryUploadInfo &info);

uint32_t PackLiquidPoolAndMedium(int32_t zBucket, QrParticleMediumKind medium);

LiquidWaveBuildResult BuildSubdividedLiquidStaticMeshes(const std::vector<QueuedStaticLiquidUpload> &inputs,
                                                        const float sceneUp[3]);

void GenerateAutomaticLiquidWake(const LiquidWakeGenerateInput &in,
                                 LiquidWakeGenerateOutput &out);

void GenerateAutomaticLiquidWakeImpulses(const std::vector<LiquidPoolSurface> &pools,
                                         const float sceneUp[3],
                                         const float cameraPos[3],
                                         bool hasCameraPos,
                                         const std::vector<LiquidWakeMoverBounds> &movers,
                                         float dt,
                                         LiquidWakeCameraState &ioCameraState,
                                         std::vector<QrLiquidWaveImpulseInfo> &outImpulses,
                                         size_t maxImpulses);

} // namespace qray
