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

#include <qray/qray.h>

namespace qray
{

inline bool ShouldReverseRasterizedWinding(bool reversesWinding,
                                           QrRasterizedGeometryStateFlags pipelineState)
{
    return reversesWinding &&
           (pipelineState & QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST) == 0;
}

class SpatialFrame
{
public:
    SpatialFrame();

    bool Configure(const QrSpatialConvention &convention);

    bool IsIdentity() const { return identity; }
    bool IsMirrored() const { return mirrored; }
    float Scale() const { return scale; }
    float InvScale() const { return invScale; }

    QrFloat3D Point(const QrFloat3D &value) const;
    QrFloat3D PointToHost(const QrFloat3D &value) const;
    QrFloat3D Direction(const QrFloat3D &value) const;
    QrFloat3D SceneUpInHost() const;
    float Length(float value) const;
    float Area(float value) const;
    float Transmittance(float value) const;

    QrTransform Transform(const QrTransform &value) const;
    QrGeometryUploadInfo Geometry(const QrGeometryUploadInfo &value) const;
    QrMatrix3D CubemapRotation(const QrMatrix3D &value) const;
    QrParticleBurstInfo ParticleBurst(const QrParticleBurstInfo &value) const;
    QrParticleEmitterInfo ParticleEmitter(const QrParticleEmitterInfo &value) const;
    QrSurfaceStainInfo SurfaceStain(const QrSurfaceStainInfo &value) const;
    QrLiquidWaveImpulseInfo LiquidWaveImpulse(const QrLiquidWaveImpulseInfo &value) const;
    QrVectorFieldVolume VectorFieldVolume(const QrVectorFieldVolume &value) const;
    QrMediumVolume MediumVolume(const QrMediumVolume &value) const;
    void VectorFieldVelocity(const float src[3], float dst[3]) const;

    // A negative determinant in the composed scene transform reverses the
    // geometric winding, so triangle order has to be flipped for the face that
    // was authored as front-facing to stay front-facing.
    bool ReversesWinding(const QrTransform &value) const;

    void Aabb(const QrFloat3D &minValue, const QrFloat3D &maxValue,
              QrFloat3D &outMin, QrFloat3D &outMax) const;
    uint32_t SoftFace(uint32_t value) const;

    void View(const float source[16], float destination[16]) const;
    void ViewProjection(const float source[16], float destination[16]) const;

private:
    float hostToScene[3][3];
    float sceneToHost[3][3];
    float scale;
    float invScale;
    float frameDeterminant;
    bool identity;
    bool mirrored;
};

struct SpatialFrameDrawStorage
{
    QrDrawFrameInfo info;
    QrDrawFrameIlluminationParams illumination;
    QrDrawFrameVolumetricParams volumetric;
    QrDrawFrameLevelFogParams levelFog;
    QrDrawFrameReflectRefractParams reflectRefract;
    QrDrawFrameSkyParams sky;
    QrDrawFramePostEffectsParams postEffects;
    QrPostEffectsNearDofParams nearDof;
};

void ConvertDrawFrame(const SpatialFrame &frame, const QrDrawFrameInfo &source,
                      SpatialFrameDrawStorage &storage);

QrDistortionPrimitive SpatialDistortionPrimitive(const SpatialFrame &frame,
                                               const QrDistortionPrimitive &src);

}
