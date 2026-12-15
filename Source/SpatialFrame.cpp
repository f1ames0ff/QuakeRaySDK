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

#include "SpatialFrame.h"

#include <algorithm>
#include <cmath>
#include <cstring>

namespace qray
{

namespace
{

// Internal scene space is metric. The scale remains as the single seam for
// host-space conversion, but it is an identity factor now that hosts already
// hand the SDK meters.
constexpr float kSceneUnitsPerMeter = 1.0f;

int AxisIndex(QrAxis axis)
{
    return int(axis) % 3;
}

float AxisSign(QrAxis axis)
{
    return int(axis) < 3 ? 1.0f : -1.0f;
}

void MultiplyColumnMajor(const float *a, const float *b, float *out)
{
    for (int column = 0; column < 4; column++)
    {
        for (int row = 0; row < 4; row++)
        {
            float value = 0.0f;

            for (int k = 0; k < 4; k++)
            {
                value += a[k * 4 + row] * b[column * 4 + k];
            }

            out[column * 4 + row] = value;
        }
    }
}

}

SpatialFrame::SpatialFrame()
    : hostToScene{
          { 1.0f, 0.0f, 0.0f },
          { 0.0f, 1.0f, 0.0f },
          { 0.0f, 0.0f, 1.0f },
      }
    , sceneToHost{
          { 1.0f, 0.0f, 0.0f },
          { 0.0f, 1.0f, 0.0f },
          { 0.0f, 0.0f, 1.0f },
      }
    , scale(kSceneUnitsPerMeter)
    , invScale(1.0f / kSceneUnitsPerMeter)
    , frameDeterminant(1.0f)
    , identity(true)
    , mirrored(false)
{
}

bool SpatialFrame::Configure(const QrSpatialConvention &convention)
{
    if (convention.size != sizeof(QrSpatialConvention) ||
        convention.version != QR_SPATIAL_CONVENTION_VERSION ||
        convention.hostIsRightHanded > QR_TRUE ||
        convention.reserved0 != 0 ||
        convention.reserved[0] != 0 ||
        convention.reserved[1] != 0 ||
        convention.reserved[2] != 0 ||
        convention.reserved[3] != 0)
    {
        return false;
    }

    const QrAxis axes[3] = { convention.sceneXAxis, convention.sceneYAxis, convention.sceneZAxis };
    bool used[3] = {};
    float candidate[3][3] = {};

    for (int canonicalAxis = 0; canonicalAxis < 3; canonicalAxis++)
    {
        const QrAxis axis = axes[canonicalAxis];

        if (int(axis) < 0 || int(axis) > 5)
        {
            return false;
        }

        const int hostAxis = AxisIndex(axis);

        if (used[hostAxis])
        {
            return false;
        }

        used[hostAxis] = true;
        candidate[canonicalAxis][hostAxis] = AxisSign(axis);
    }

    const float determinant =
        candidate[0][0] * (candidate[1][1] * candidate[2][2] - candidate[1][2] * candidate[2][1]) -
        candidate[0][1] * (candidate[1][0] * candidate[2][2] - candidate[1][2] * candidate[2][0]) +
        candidate[0][2] * (candidate[1][0] * candidate[2][1] - candidate[1][1] * candidate[2][0]);

    if (std::abs(determinant) < 0.5f)
    {
        return false;
    }

    const bool mirrored = determinant < 0.0f;

    if ((convention.hostIsRightHanded == QR_TRUE) == mirrored)
    {
        return false;
    }

    const float candidateScale = kSceneUnitsPerMeter;
    const float candidateInvScale = 1.0f / candidateScale;

    if (!std::isfinite(candidateInvScale))
    {
        return false;
    }
    bool candidateIdentity = candidateScale == 1.0f;

    for (int row = 0; row < 3 && candidateIdentity; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            const float expected = row == column ? 1.0f : 0.0f;

            if (candidate[row][column] != expected)
            {
                candidateIdentity = false;
                break;
            }
        }
    }

    for (int sceneAxis = 0; sceneAxis < 3; sceneAxis++)
    {
        for (int hostAxis = 0; hostAxis < 3; hostAxis++)
        {
            hostToScene[sceneAxis][hostAxis] = candidate[sceneAxis][hostAxis];
            sceneToHost[hostAxis][sceneAxis] = candidate[sceneAxis][hostAxis];
        }
    }

    scale = candidateScale;
    invScale = candidateInvScale;
    frameDeterminant = determinant;
    identity = candidateIdentity;
    this->mirrored = mirrored;

    return true;
}

QrFloat3D SpatialFrame::Point(const QrFloat3D &value) const
{
    return { {
        scale * (hostToScene[0][0] * value.data[0] + hostToScene[0][1] * value.data[1] + hostToScene[0][2] * value.data[2]),
        scale * (hostToScene[1][0] * value.data[0] + hostToScene[1][1] * value.data[1] + hostToScene[1][2] * value.data[2]),
        scale * (hostToScene[2][0] * value.data[0] + hostToScene[2][1] * value.data[1] + hostToScene[2][2] * value.data[2]),
    } };
}

QrFloat3D SpatialFrame::PointToHost(const QrFloat3D &value) const
{
    return { {
        invScale * (sceneToHost[0][0] * value.data[0] + sceneToHost[0][1] * value.data[1] + sceneToHost[0][2] * value.data[2]),
        invScale * (sceneToHost[1][0] * value.data[0] + sceneToHost[1][1] * value.data[1] + sceneToHost[1][2] * value.data[2]),
        invScale * (sceneToHost[2][0] * value.data[0] + sceneToHost[2][1] * value.data[1] + sceneToHost[2][2] * value.data[2]),
    } };
}

QrFloat3D SpatialFrame::SceneUpInHost() const
{
    return { { sceneToHost[0][1], sceneToHost[1][1], sceneToHost[2][1] } };
}

QrFloat3D SpatialFrame::Direction(const QrFloat3D &value) const
{
    return { {
        hostToScene[0][0] * value.data[0] + hostToScene[0][1] * value.data[1] + hostToScene[0][2] * value.data[2],
        hostToScene[1][0] * value.data[0] + hostToScene[1][1] * value.data[1] + hostToScene[1][2] * value.data[2],
        hostToScene[2][0] * value.data[0] + hostToScene[2][1] * value.data[1] + hostToScene[2][2] * value.data[2],
    } };
}

float SpatialFrame::Length(float value) const
{
    return value * scale;
}

float SpatialFrame::Area(float value) const
{
    return value * scale * scale;
}

float SpatialFrame::Transmittance(float value) const
{
    return std::max(std::pow(std::max(value, 0.0f), invScale), 0.000001f);
}

QrTransform SpatialFrame::Transform(const QrTransform &value) const
{
    QrTransform result = {};

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 4; column++)
        {
            result.matrix[row][column] =
                scale * (hostToScene[row][0] * value.matrix[0][column] +
                         hostToScene[row][1] * value.matrix[1][column] +
                         hostToScene[row][2] * value.matrix[2][column]);
        }
    }

    return result;
}

QrGeometryUploadInfo SpatialFrame::Geometry(const QrGeometryUploadInfo &value) const
{
    QrGeometryUploadInfo result = value;
    result.transform = Transform(value.transform);

    if (value.passThroughType == QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT)
    {
        result.layerColors[2].data[1] = Length(value.layerColors[2].data[1]);
    }

    if ((value.flags & QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT) != 0u)
    {
        result.subsurfaceRadius = Length(value.subsurfaceRadius);
    }

    if ((value.flags & QR_GEOMETRY_UPLOAD_WATER_PARAMS_BIT) != 0u)
    {
        result.waterParams.thickness = Length(value.waterParams.thickness);
        result.waterParams.foamWidth = Length(value.waterParams.foamWidth);
        if (value.waterParams.useCustomColor != QR_FALSE)
        {
            result.waterParams.color.data[0] = Transmittance(value.waterParams.color.data[0]);
            result.waterParams.color.data[1] = Transmittance(value.waterParams.color.data[1]);
            result.waterParams.color.data[2] = Transmittance(value.waterParams.color.data[2]);
        }
    }

    return result;
}

bool SpatialFrame::ReversesWinding(const QrTransform &value) const
{
    const float a = value.matrix[0][0];
    const float b = value.matrix[0][1];
    const float c = value.matrix[0][2];
    const float d = value.matrix[1][0];
    const float e = value.matrix[1][1];
    const float f = value.matrix[1][2];
    const float g = value.matrix[2][0];
    const float h = value.matrix[2][1];
    const float i = value.matrix[2][2];

    const float determinant = a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);

    return determinant * frameDeterminant < 0.0f;
}

QrMatrix3D SpatialFrame::CubemapRotation(const QrMatrix3D &value) const
{
    QrMatrix3D result = {};

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            result.matrix[row][column] =
                value.matrix[row][0] * hostToScene[column][0] +
                value.matrix[row][1] * hostToScene[column][1] +
                value.matrix[row][2] * hostToScene[column][2];
        }
    }

    return result;
}

QrParticleBurstInfo SpatialFrame::ParticleBurst(const QrParticleBurstInfo &value) const
{
    QrParticleBurstInfo result = value;
    result.origin = Point(value.origin);
    result.direction = Direction(value.direction);
    result.originJitterRadius = Length(value.originJitterRadius);
    result.speedMin = Length(value.speedMin);
    result.speedMax = Length(value.speedMax);
    result.sizeStartMin = Length(value.sizeStartMin);
    result.sizeStartMax = Length(value.sizeStartMax);
    const QrFloat3D negExt = { { -std::abs(value.spawnBoxHalfExtents.data[0]),
                                 -std::abs(value.spawnBoxHalfExtents.data[1]),
                                 -std::abs(value.spawnBoxHalfExtents.data[2]) } };
    const QrFloat3D posExt = { { std::abs(value.spawnBoxHalfExtents.data[0]),
                                 std::abs(value.spawnBoxHalfExtents.data[1]),
                                 std::abs(value.spawnBoxHalfExtents.data[2]) } };
    QrFloat3D boxMin = {};
    QrFloat3D boxMax = {};
    Aabb(negExt, posExt, boxMin, boxMax);
    result.spawnBoxHalfExtents = { { 0.5f * (boxMax.data[0] - boxMin.data[0]),
                                     0.5f * (boxMax.data[1] - boxMin.data[1]),
                                     0.5f * (boxMax.data[2] - boxMin.data[2]) } };
    result.stain.radius = Length(value.stain.radius);
    return result;
}

QrParticleEmitterInfo SpatialFrame::ParticleEmitter(const QrParticleEmitterInfo &value) const
{
    QrParticleEmitterInfo result = value;
    result.burst = ParticleBurst(value.burst);
    return result;
}

QrSurfaceStainInfo SpatialFrame::SurfaceStain(const QrSurfaceStainInfo &value) const
{
    QrSurfaceStainInfo result = value;
    result.position = Point(value.position);
    result.normal = Direction(value.normal);
    result.velocity = Point(value.velocity);
    result.radius = Length(value.radius);
    return result;
}

QrLiquidWaveImpulseInfo SpatialFrame::LiquidWaveImpulse(const QrLiquidWaveImpulseInfo &value) const
{
    QrLiquidWaveImpulseInfo result = value;
    result.position = Point(value.position);
    result.velocity = Point(value.velocity);
    result.radius = Length(value.radius);
    return result;
}

QrVectorFieldVolume SpatialFrame::VectorFieldVolume(const QrVectorFieldVolume &value) const
{
    QrVectorFieldVolume result = value;
    result.worldFromLocal = Transform(value.worldFromLocal);
    result.axis = Direction(value.axis);
    result.intensity = Length(value.intensity);
    result.maxSpeed = Length(value.maxSpeed);
    result.curlFrequency *= invScale;
    result.curlScrollSpeed = Length(value.curlScrollSpeed);
    return result;
}

QrMediumVolume SpatialFrame::MediumVolume(const QrMediumVolume &value) const
{
    QrMediumVolume result = value;
    result.worldFromLocal = Transform(value.worldFromLocal);
    result.flowVelocity = Point(value.flowVelocity);
    if (value.turbulenceStrength > 0.0f)
    {
        result.turbulenceStrength = Length(value.turbulenceStrength);
    }
    if (value.turbulenceFrequency > 0.0f)
    {
        result.turbulenceFrequency = value.turbulenceFrequency * invScale;
    }
    return result;
}

void SpatialFrame::VectorFieldVelocity(const float src[3], float dst[3]) const
{
    const QrFloat3D in = { { src[0], src[1], src[2] } };
    const QrFloat3D out = Point(in);
    dst[0] = out.data[0];
    dst[1] = out.data[1];
    dst[2] = out.data[2];
}

void SpatialFrame::Aabb(const QrFloat3D &minValue, const QrFloat3D &maxValue,
                        QrFloat3D &outMin, QrFloat3D &outMax) const
{
    for (int sceneAxis = 0; sceneAxis < 3; sceneAxis++)
    {
        int hostAxis = 0;
        float sign = 1.0f;

        for (int candidate = 0; candidate < 3; candidate++)
        {
            if (hostToScene[sceneAxis][candidate] != 0.0f)
            {
                hostAxis = candidate;
                sign = hostToScene[sceneAxis][candidate];
                break;
            }
        }

        if (sign > 0.0f)
        {
            outMin.data[sceneAxis] = scale * minValue.data[hostAxis];
            outMax.data[sceneAxis] = scale * maxValue.data[hostAxis];
        }
        else
        {
            outMin.data[sceneAxis] = scale * -maxValue.data[hostAxis];
            outMax.data[sceneAxis] = scale * -minValue.data[hostAxis];
        }
    }
}

uint32_t SpatialFrame::SoftFace(uint32_t value) const
{
    if (value < 1 || value > 6)
    {
        return value;
    }

    const uint32_t hostAxis = (value - 1) / 2;
    const bool hostMax = (value & 1) == 0;

    for (uint32_t sceneAxis = 0; sceneAxis < 3; sceneAxis++)
    {
        if (hostToScene[sceneAxis][hostAxis] != 0.0f)
        {
            return 1 + sceneAxis * 2 + (hostMax ? 1 : 0);
        }
    }

    return value;
}

void SpatialFrame::View(const float source[16], float destination[16]) const
{
    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            destination[column * 4 + row] =
                source[0 * 4 + row] * hostToScene[column][0] +
                source[1 * 4 + row] * hostToScene[column][1] +
                source[2 * 4 + row] * hostToScene[column][2];
        }

        destination[12 + row] = scale * source[12 + row];
    }

    destination[3] = 0.0f;
    destination[7] = 0.0f;
    destination[11] = 0.0f;
    destination[15] = 1.0f;
}

void SpatialFrame::ViewProjection(const float source[16], float destination[16]) const
{
    float inverseFrame[16] = {};

    for (int row = 0; row < 3; row++)
    {
        for (int column = 0; column < 3; column++)
        {
            inverseFrame[column * 4 + row] = invScale * hostToScene[column][row];
        }
    }

    inverseFrame[15] = 1.0f;

    MultiplyColumnMajor(source, inverseFrame, destination);
}

namespace
{

void ConvertIlluminationParams(const SpatialFrame &frame, QrDrawFrameIlluminationParams &illumination)
{
    illumination.cellWorldSize = frame.Length(illumination.cellWorldSize);
    illumination.sunBounceRange = frame.Length(illumination.sunBounceRange);
    illumination.radianceCacheCellSize = frame.Length(illumination.radianceCacheCellSize);
    illumination.radianceCacheLodDistance = frame.Length(illumination.radianceCacheLodDistance);
    illumination.ssdoRadius = frame.Length(illumination.ssdoRadius);

    const uint32_t localCount = std::min<uint32_t>(illumination.lightVolumeLocalCount, QR_LIGHT_VOLUME_MAX_LOCAL);
    for (uint32_t i = 0; i < localCount; i++)
    {
        QrLightVolumeLocal &lv = illumination.lightVolumeLocal[i];
        const bool hasHalf = lv.halfExtents.data[0] > 0.0f &&
                             lv.halfExtents.data[1] > 0.0f &&
                             lv.halfExtents.data[2] > 0.0f;
        if (hasHalf)
        {
            const QrFloat3D hostMin = { {
                lv.origin.data[0] - lv.halfExtents.data[0],
                lv.origin.data[1] - lv.halfExtents.data[1],
                lv.origin.data[2] - lv.halfExtents.data[2],
            } };
            const QrFloat3D hostMax = { {
                lv.origin.data[0] + lv.halfExtents.data[0],
                lv.origin.data[1] + lv.halfExtents.data[1],
                lv.origin.data[2] + lv.halfExtents.data[2],
            } };
            QrFloat3D sceneMin = {};
            QrFloat3D sceneMax = {};
            frame.Aabb(hostMin, hostMax, sceneMin, sceneMax);
            float maxHalf = 0.0f;
            for (int axis = 0; axis < 3; axis++)
            {
                lv.origin.data[axis] = 0.5f * (sceneMin.data[axis] + sceneMax.data[axis]);
                lv.halfExtents.data[axis] = 0.5f * std::max(0.0f, sceneMax.data[axis] - sceneMin.data[axis]);
                maxHalf = std::max(maxHalf, lv.halfExtents.data[axis]);
            }
            lv.bounds = maxHalf * 2.0f;
        }
        else
        {
            lv.origin = frame.Point(lv.origin);
            lv.bounds = frame.Length(lv.bounds);
            const float half = std::max(lv.bounds, 0.0f) * 0.5f;
            lv.halfExtents = { { half, half, half } };
        }
    }
}

} // namespace

void ConvertDrawFrame(const SpatialFrame &frame, const QrDrawFrameInfo &source,
                      SpatialFrameDrawStorage &storage)
{
    storage.info = source;

    frame.View(source.view, storage.info.view);
    storage.info.cameraNear = frame.Length(source.cameraNear);
    storage.info.cameraFar = frame.Length(source.cameraFar);
    storage.info.rayLength = frame.Length(source.rayLength);

    storage.info.worldUpVector = { { 0.0f, 0.0f, 1.0f } };

    if (source.pIlluminationParams != nullptr)
    {
        storage.illumination = *source.pIlluminationParams;
        ConvertIlluminationParams(frame, storage.illumination);
        storage.info.pIlluminationParams = &storage.illumination;
    }

    if (source.pVolumetricParams != nullptr)
    {
        storage.volumetric = *source.pVolumetricParams;
        storage.volumetric.volumetricFar = frame.Length(storage.volumetric.volumetricFar);
        storage.volumetric.sourceDirection = frame.Direction(storage.volumetric.sourceDirection);
        storage.volumetric.scaterring *= frame.InvScale();
        storage.info.pVolumetricParams = &storage.volumetric;
    }

    if (source.pLevelFogParams != nullptr)
    {
        storage.levelFog = *source.pLevelFogParams;
        storage.levelFog.density *= frame.InvScale();
        storage.info.pLevelFogParams = &storage.levelFog;
    }

    if (source.pReflectRefractParams != nullptr)
    {
        storage.reflectRefract = *source.pReflectRefractParams;
        storage.reflectRefract.waterWaveSpeed *= frame.Scale();
        storage.reflectRefract.waterTextureAreaScale *= frame.Scale();
        storage.reflectRefract.waterColor.data[0] = frame.Transmittance(storage.reflectRefract.waterColor.data[0]);
        storage.reflectRefract.waterColor.data[1] = frame.Transmittance(storage.reflectRefract.waterColor.data[1]);
        storage.reflectRefract.waterColor.data[2] = frame.Transmittance(storage.reflectRefract.waterColor.data[2]);
        storage.reflectRefract.acidColor.data[0] = frame.Transmittance(storage.reflectRefract.acidColor.data[0]);
        storage.reflectRefract.acidColor.data[1] = frame.Transmittance(storage.reflectRefract.acidColor.data[1]);
        storage.reflectRefract.acidColor.data[2] = frame.Transmittance(storage.reflectRefract.acidColor.data[2]);
        if (storage.reflectRefract.causticsConfigured != 0 &&
            storage.reflectRefract.causticsMaxDistance > 0.0f)
        {
            storage.reflectRefract.causticsMaxDistance =
                frame.Length(storage.reflectRefract.causticsMaxDistance);
        }
        storage.info.pReflectRefractParams = &storage.reflectRefract;
    }

    if (source.pSkyParams != nullptr)
    {
        storage.sky = *source.pSkyParams;
        storage.sky.skyViewerPosition = frame.Point(storage.sky.skyViewerPosition);
        storage.sky.godRaysSkyDirection = frame.Direction(storage.sky.godRaysSkyDirection);
        storage.sky.lightShaftsDensity *= frame.InvScale();

        if (storage.sky.skyType == QR_SKY_TYPE_CUBEMAP)
        {
            storage.sky.skyCubemapRotationTransform = frame.CubemapRotation(storage.sky.skyCubemapRotationTransform);
        }
        else if (storage.sky.skyType == QR_SKY_TYPE_PROCEDURAL)
        {
            float *cloudSettings = &storage.sky.skyCubemapRotationTransform.matrix[0][0];
            cloudSettings[7] = frame.Length(cloudSettings[7]);
            cloudSettings[8] = frame.Length(cloudSettings[8]);
            storage.sky.proceduralCirrusHeightMeters = frame.Length(storage.sky.proceduralCirrusHeightMeters);
            for (uint32_t i = 0; i < QR_MAX_SKY_PLANETS; ++i)
            {
                if (storage.sky.proceduralPlanets[i].enabled != QR_FALSE)
                {
                    storage.sky.proceduralPlanets[i].direction =
                        frame.Direction(storage.sky.proceduralPlanets[i].direction);
                    if (storage.sky.proceduralPlanets[i].ringsEnabled != QR_FALSE)
                    {
                        storage.sky.proceduralPlanets[i].ringNormal =
                            frame.Direction(storage.sky.proceduralPlanets[i].ringNormal);
                    }
                }
            }
        }

        storage.info.pSkyParams = &storage.sky;
    }

    storage.postEffects = source.postEffectParams;
    storage.info.postEffectParams = storage.postEffects;

    if (source.postEffectParams.pNearDof != nullptr)
    {
        storage.nearDof = *source.postEffectParams.pNearDof;
        storage.nearDof.focusDistance = frame.Length(storage.nearDof.focusDistance);
        storage.info.postEffectParams.pNearDof = &storage.nearDof;
    }
}

namespace
{

float SanitizeNonNegativeLength(const SpatialFrame &frame, float value)
{
    if (!std::isfinite(value) || value <= 0.0f)
    {
        return 0.0f;
    }

    return frame.Length(value);
}

QrFloat3D TransformDistortionAxis(const SpatialFrame &frame, const QrFloat3D &axis)
{
    if (!std::isfinite(axis.data[0]) ||
        !std::isfinite(axis.data[1]) ||
        !std::isfinite(axis.data[2]))
    {
        return { { 0.0f, 0.0f, 0.0f } };
    }

    if (axis.data[0] == 0.0f && axis.data[1] == 0.0f && axis.data[2] == 0.0f)
    {
        return { { 0.0f, 0.0f, 0.0f } };
    }

    return frame.IsIdentity() ? axis : frame.Direction(axis);
}

QrFloat3D TransformBoxHalfExtents(const SpatialFrame &frame, const QrFloat3D &extents)
{
    const float hx = SanitizeNonNegativeLength(frame, extents.data[0]);
    const float hy = SanitizeNonNegativeLength(frame, extents.data[1]);
    const float hz = SanitizeNonNegativeLength(frame, extents.data[2]);
    if (frame.IsIdentity())
    {
        return { { hx, hy, hz } };
    }

    const QrFloat3D rx = frame.Direction({ { hx, 0.0f, 0.0f } });
    const QrFloat3D ry = frame.Direction({ { 0.0f, hy, 0.0f } });
    const QrFloat3D rz = frame.Direction({ { 0.0f, 0.0f, hz } });
    return { {
        std::fabs(rx.data[0]) + std::fabs(ry.data[0]) + std::fabs(rz.data[0]),
        std::fabs(rx.data[1]) + std::fabs(ry.data[1]) + std::fabs(rz.data[1]),
        std::fabs(rx.data[2]) + std::fabs(ry.data[2]) + std::fabs(rz.data[2]),
    } };
}

}

QrDistortionPrimitive SpatialDistortionPrimitive(const SpatialFrame &frame,
                                               const QrDistortionPrimitive &src)
{
    QrDistortionPrimitive result = src;
    result.position = frame.IsIdentity() ? src.position : frame.Point(src.position);
    result.axis = (src.type == QR_DISTORTION_TYPE_HEAT_BOX)
        ? TransformBoxHalfExtents(frame, src.axis)
        : TransformDistortionAxis(frame, src.axis);
    result.radius = SanitizeNonNegativeLength(frame, src.radius);
    result.height = SanitizeNonNegativeLength(frame, src.height);
    return result;
}

}
