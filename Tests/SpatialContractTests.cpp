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

#include <qray/qray.h>

#include "ClusterCandidateRanking.h"
#include "SpatialFrame.h"

#include <cmath>
#include <cstddef>
#include <cstdio>
#include <cstring>
#include <limits>

namespace
{

bool NearlyEqual(float a, float b, float epsilon = 0.00001f)
{
    return std::fabs(a - b) <= epsilon;
}

bool Check(bool condition, const char *message)
{
    if (!condition)
    {
        std::fprintf(stderr, "%s\n", message);
    }

    return condition;
}

float LinearDeterminant(const QrTransform &value)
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

    return a * (e * i - f * h) - b * (d * i - f * g) + c * (d * h - e * g);
}

QrTransform MakeLinearTransform(float xx, float xy, float xz, float yx, float yy, float yz,
                                float zx, float zy, float zz)
{
    QrTransform result = {};
    result.matrix[0][0] = xx;
    result.matrix[0][1] = xy;
    result.matrix[0][2] = xz;
    result.matrix[1][0] = yx;
    result.matrix[1][1] = yy;
    result.matrix[1][2] = yz;
    result.matrix[2][0] = zx;
    result.matrix[2][1] = zy;
    result.matrix[2][2] = zz;

    return result;
}

QrSpatialConvention MakeConvention(QrAxis x, QrAxis y, QrAxis z)
{
    return {
        sizeof(QrSpatialConvention),
        QR_SPATIAL_CONVENTION_VERSION,
        x,
        y,
        z,
        QR_TRUE,
        0,
        {},
    };
}

bool CheckLocalVolumeSpatialConversion(const QrDrawFrameIlluminationParams &out)
{
    return Check(NearlyEqual(out.lightVolumeLocal[0].bounds, 8.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].halfExtents.data[0], 4.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].halfExtents.data[1], 4.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].halfExtents.data[2], 4.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].origin.data[0], 10.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].origin.data[1], -30.0f) &&
                 NearlyEqual(out.lightVolumeLocal[0].origin.data[2], 20.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].origin.data[0], 10.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].origin.data[1], -30.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].origin.data[2], 20.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].halfExtents.data[0], 4.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].halfExtents.data[1], 12.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].halfExtents.data[2], 8.0f) &&
                 NearlyEqual(out.lightVolumeLocal[1].bounds, 24.0f),
                 "local volume bounds/halfExtents did not convert spatially");
}

bool TestIlluminationSpatialContracts(const qray::SpatialFrame &upY)
{
    QrDrawFrameInfo frameInfo = {};
    QrDrawFrameSkyParams sky = {};
    sky.lightShaftsDensity = 0.08f;
    QrDrawFrameIlluminationParams illum = {};
    illum.idTech8Configured = QR_TRUE;
    illum.lightGridEnabled = 1u;
    illum.cellWorldSize = 4.0f;
    illum.sunBounceRange = 16.0f;
    illum.radianceCacheCellSize = 2.0f;
    illum.radianceCacheLodDistance = 20.0f;
    illum.lightVolumeLocalCount = 2u;
    illum.lightVolumeLocal[0].origin = { { 10.0f, 20.0f, 30.0f } };
    illum.lightVolumeLocal[0].bounds = 8.0f;
    illum.lightVolumeLocal[1].origin = { { 10.0f, 20.0f, 30.0f } };
    illum.lightVolumeLocal[1].halfExtents = { { 4.0f, 8.0f, 12.0f } };
    frameInfo.pSkyParams = &sky;
    frameInfo.pIlluminationParams = &illum;

    qray::SpatialFrameDrawStorage convertedFrame = {};
    qray::ConvertDrawFrame(upY, frameInfo, convertedFrame);
    return Check(NearlyEqual(convertedFrame.illumination.radianceCacheCellSize, 2.0f) &&
                 NearlyEqual(convertedFrame.illumination.radianceCacheLodDistance, 20.0f) &&
                 NearlyEqual(convertedFrame.sky.lightShaftsDensity, 0.08f) &&
                 convertedFrame.illumination.idTech8Configured == QR_TRUE &&
                 convertedFrame.illumination.lightGridEnabled == 1u,
                 "illumination radiance cache params did not convert spatially") &&
           CheckLocalVolumeSpatialConversion(convertedFrame.illumination);
}

bool TestGeometrySpatialContracts(const qray::SpatialFrame &upY, const QrTransform &transform)
{
    QrGeometryUploadInfo glassGeometry = {};
    glassGeometry.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_GLASS_REFLECT_REFRACT;
    glassGeometry.transform = transform;
    glassGeometry.layerColors[2].data[0] = 1.5f;
    glassGeometry.layerColors[2].data[1] = 0.25f;
    const QrGeometryUploadInfo convertedGlass = upY.Geometry(glassGeometry);
    if (!Check(NearlyEqual(convertedGlass.layerColors[2].data[0], 1.5f) &&
               NearlyEqual(convertedGlass.layerColors[2].data[1], 0.25f) &&
               NearlyEqual(convertedGlass.transform.matrix[0][3], 1.0f),
               "glass thickness conversion failed"))
    {
        return false;
    }

    glassGeometry.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    if (!Check(NearlyEqual(upY.Geometry(glassGeometry).layerColors[2].data[1], 0.25f),
               "non-glass material color was changed"))
    {
        return false;
    }

    QrGeometryUploadInfo sssGeometry = {};
    sssGeometry.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    sssGeometry.transform = transform;
    sssGeometry.flags = QR_GEOMETRY_UPLOAD_SUBSURFACE_BIT;
    sssGeometry.subsurfaceColor = { { 1.0f, 0.35f, 0.2f } };
    sssGeometry.subsurfaceRadius = 0.08f;
    sssGeometry.subsurfaceStrength = 0.75f;
    const QrGeometryUploadInfo convertedSss = upY.Geometry(sssGeometry);
    if (!Check(NearlyEqual(convertedSss.subsurfaceRadius, 0.08f) &&
               NearlyEqual(convertedSss.subsurfaceStrength, 0.75f),
               "subsurface scalar spatial conversion failed"))
    {
        return false;
    }
    if (!Check(NearlyEqual(convertedSss.subsurfaceColor.data[0], 1.0f) &&
               NearlyEqual(convertedSss.transform.matrix[0][3], 1.0f),
               "subsurface color/transform conversion failed"))
    {
        return false;
    }

    sssGeometry.flags = 0;
    sssGeometry.subsurfaceRadius = -3.0f;
    if (!Check(NearlyEqual(upY.Geometry(sssGeometry).subsurfaceRadius, -3.0f),
               "subsurface radius changed without subsurface flag"))
    {
        return false;
    }

    return TestIlluminationSpatialContracts(upY);
}

bool Vec3Equal(const QrFloat3D &v, float x, float y, float z)
{
    return NearlyEqual(v.data[0], x) &&
           NearlyEqual(v.data[1], y) &&
           NearlyEqual(v.data[2], z);
}

bool IsPositiveZero(float v)
{
    return v == 0.0f && !std::signbit(v);
}

bool IsPositiveZeroVec3(const QrFloat3D &v)
{
    return IsPositiveZero(v.data[0]) &&
           IsPositiveZero(v.data[1]) &&
           IsPositiveZero(v.data[2]);
}

QrDistortionPrimitive MakeTestDistortion(QrDistortionType type, QrFloat3D pos, QrFloat3D axis,
                                           float radius, float height)
{
    QrDistortionPrimitive p = {};
    p.type = type;
    p.position = pos;
    p.axis = axis;
    p.radius = radius;
    p.height = height;
    p.strength = 0.85f;
    p.frequency = 2.5f;
    p.speed = 1.25f;
    p.dispersion = 0.4f;
    p.rimHighlight = 0.3f;
    p.fade = 0.9f;
    p.seed = 42.0f;
    return p;
}

bool CheckDistortionScalarsPreserved(const QrDistortionPrimitive &converted,
                                     const QrDistortionPrimitive &src)
{
    return Check(converted.type == src.type &&
                 NearlyEqual(converted.strength, src.strength) &&
                 NearlyEqual(converted.frequency, src.frequency) &&
                 NearlyEqual(converted.speed, src.speed) &&
                 NearlyEqual(converted.dispersion, src.dispersion) &&
                 NearlyEqual(converted.rimHighlight, src.rimHighlight) &&
                 NearlyEqual(converted.fade, src.fade) &&
                 NearlyEqual(converted.seed, src.seed),
                 "distortion non-spatial fields were altered");
}

bool CheckDistortionPose(const qray::SpatialFrame &frame,
                         const QrDistortionPrimitive &src,
                         const QrFloat3D &expectedPos,
                         const QrFloat3D &expectedAxis,
                         const char *label)
{
    const QrDistortionPrimitive out = qray::SpatialDistortionPrimitive(frame, src);
    const bool ok = Vec3Equal(out.position, expectedPos.data[0], expectedPos.data[1], expectedPos.data[2]) &&
                    Vec3Equal(out.axis, expectedAxis.data[0], expectedAxis.data[1], expectedAxis.data[2]) &&
                    NearlyEqual(out.radius, 1.5f) && NearlyEqual(out.height, 2.5f);
    return Check(ok, label);
}

bool TestDistortionAxisPermutations()
{
    qray::SpatialFrame identity;
    qray::SpatialFrame upY;
    qray::SpatialFrame cyclic;
    qray::SpatialFrame rotatedZ;

    if (!Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Z, QR_AXIS_POSITIVE_Y)) &&
               cyclic.Configure(MakeConvention(QR_AXIS_POSITIVE_Y, QR_AXIS_POSITIVE_Z, QR_AXIS_POSITIVE_X)) &&
               rotatedZ.Configure(MakeConvention(QR_AXIS_NEGATIVE_Y, QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Z)),
               "failed to configure distortion permutation frames"))
    {
        return false;
    }

    const QrDistortionPrimitive src = MakeTestDistortion(
        QR_DISTORTION_TYPE_HEAT_HAZE, { { 1.0f, 2.0f, 3.0f } }, { { 2.0f, 4.0f, 6.0f } }, 1.5f, 2.5f);

    if (!CheckDistortionPose(identity, src, { { 1.0f, 2.0f, 3.0f } }, { { 2.0f, 4.0f, 6.0f } },
                             "distortion identity transform failed") ||
        !CheckDistortionPose(upY, src, { { 1.0f, -3.0f, 2.0f } }, { { 2.0f, -6.0f, 4.0f } },
                             "distortion Y-up permutation failed") ||
        !CheckDistortionPose(cyclic, src, { { 2.0f, 3.0f, 1.0f } }, { { 4.0f, 6.0f, 2.0f } },
                             "distortion cyclic permutation failed") ||
        !CheckDistortionPose(rotatedZ, src, { { -2.0f, 1.0f, 3.0f } }, { { -4.0f, 2.0f, 6.0f } },
                             "distortion negative-Y permutation failed"))
    {
        return false;
    }

    if (!CheckDistortionPose(upY, MakeTestDistortion(QR_DISTORTION_TYPE_HEAT_BOX,
                                                     { { 1.0f, 2.0f, 3.0f } },
                                                     { { 2.0f, 4.0f, 6.0f } }, 1.5f, 2.5f),
                             { { 1.0f, -3.0f, 2.0f } }, { { 2.0f, 6.0f, 4.0f } },
                             "HeatBox Y-up extent permutation failed"))
    {
        return false;
    }

    return CheckDistortionScalarsPreserved(qray::SpatialDistortionPrimitive(upY, src), src);
}

bool TestDistortionHandednessAndZeroAxis()
{
    qray::SpatialFrame identity;
    qray::SpatialFrame upY;
    qray::SpatialFrame mirrorY;
    qray::SpatialFrame mirrorZ;
    QrSpatialConvention mirrorYConv = MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Y, QR_AXIS_POSITIVE_Z);
    mirrorYConv.hostIsRightHanded = QR_FALSE;
    QrSpatialConvention mirrorZConv = MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Y, QR_AXIS_NEGATIVE_Z);
    mirrorZConv.hostIsRightHanded = QR_FALSE;

    if (!Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Z, QR_AXIS_POSITIVE_Y)) &&
               mirrorY.Configure(mirrorYConv) &&
               mirrorZ.Configure(mirrorZConv),
               "failed to configure mirrored distortion frames"))
    {
        return false;
    }

    const QrDistortionPrimitive src = MakeTestDistortion(
        QR_DISTORTION_TYPE_VORTEX, { { 1.0f, 2.0f, 3.0f } }, { { 1.0f, 2.0f, 3.0f } }, 3.0f, 4.0f);
    const QrDistortionPrimitive outMirrorY = qray::SpatialDistortionPrimitive(mirrorY, src);
    const QrDistortionPrimitive outMirrorZ = qray::SpatialDistortionPrimitive(mirrorZ, src);

    if (!Check(Vec3Equal(outMirrorY.position, 1.0f, -2.0f, 3.0f) &&
               Vec3Equal(outMirrorY.axis, 1.0f, -2.0f, 3.0f) &&
               NearlyEqual(outMirrorY.radius, 3.0f) && NearlyEqual(outMirrorY.height, 4.0f) &&
               Vec3Equal(outMirrorZ.position, 1.0f, 2.0f, -3.0f) &&
               Vec3Equal(outMirrorZ.axis, 1.0f, 2.0f, -3.0f),
               "distortion handedness flip failed"))
    {
        return false;
    }

    const QrDistortionPrimitive zeroAxis = MakeTestDistortion(
        QR_DISTORTION_TYPE_SHOCKWAVE, { { 4.0f, 5.0f, 6.0f } }, { { -0.0f, -0.0f, -0.0f } }, 2.0f, 0.5f);
    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float infVal = std::numeric_limits<float>::infinity();
    const QrDistortionPrimitive nanAxis = MakeTestDistortion(
        QR_DISTORTION_TYPE_HEAT_HAZE, { { 0.0f, 0.0f, 0.0f } }, { { nanVal, 1.0f, infVal } }, 1.0f, 1.0f);

    return Check(IsPositiveZeroVec3(qray::SpatialDistortionPrimitive(identity, zeroAxis).axis) &&
                 IsPositiveZeroVec3(qray::SpatialDistortionPrimitive(upY, zeroAxis).axis) &&
                 IsPositiveZeroVec3(qray::SpatialDistortionPrimitive(mirrorY, zeroAxis).axis) &&
                 IsPositiveZeroVec3(qray::SpatialDistortionPrimitive(mirrorZ, zeroAxis).axis),
                 "zero distortion axis was not preserved as {0,0,0}") &&
           Check(IsPositiveZeroVec3(qray::SpatialDistortionPrimitive(upY, nanAxis).axis),
                 "non-finite distortion axis was not sanitized to {0,0,0}");
}

bool TestDistortionLengthSanitization()
{
    qray::SpatialFrame upY;
    if (!Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Z, QR_AXIS_POSITIVE_Y)),
               "failed to configure Y-up frame for distortion sanitization"))
    {
        return false;
    }

    const float nanVal = std::numeric_limits<float>::quiet_NaN();
    const float posInf = std::numeric_limits<float>::infinity();
    const float negInf = -std::numeric_limits<float>::infinity();
    const float badValues[] = { nanVal, posInf, negInf, -5.0f, -0.0001f, -0.0f, 0.0f };

    for (float bad : badValues)
    {
        const QrDistortionPrimitive src = MakeTestDistortion(
            QR_DISTORTION_TYPE_SHOCKWAVE, { { 0.0f, 0.0f, 0.0f } }, { { 0.0f, 1.0f, 0.0f } }, bad, bad);
        const QrDistortionPrimitive out = qray::SpatialDistortionPrimitive(upY, src);
        if (!Check(IsPositiveZero(out.radius) && IsPositiveZero(out.height),
                   "invalid distortion radius/height was not clamped to 0"))
        {
            return false;
        }
    }

    return Check(QR_MAX_DISTORTION_PRIMITIVES == 64 &&
                 QR_DISTORTION_TYPE_HEAT_HAZE == 0 &&
                 QR_DISTORTION_TYPE_SHOCKWAVE == 1 &&
                 QR_DISTORTION_TYPE_VORTEX == 2 &&
                 QR_DISTORTION_TYPE_HEAT_BOX == 3,
                 "unexpected distortion ABI constants");
}

bool TestExtendedSpatialContracts(const qray::SpatialFrame &upY, const QrTransform &transform)
{
    return TestGeometrySpatialContracts(upY, transform) &&
           TestDistortionAxisPermutations() &&
           TestDistortionHandednessAndZeroAxis() &&
           TestDistortionLengthSanitization();
}

qray::SpatialFrameDrawStorage BuildConvertedTestFrame(const qray::SpatialFrame &upY,
                                                      QrDrawFrameInfo &drawInfo,
                                                      QrDrawFrameSkyParams &sky,
                                                      QrDrawFrameReflectRefractParams &reflect)
{
    sky = {};
    reflect = {};
    sky.skyType = QR_SKY_TYPE_PROCEDURAL;
    float *cloudSettings = &sky.skyCubemapRotationTransform.matrix[0][0];
    cloudSettings[7] = 100.0f;
    cloudSettings[8] = 50.0f;
    sky.proceduralCirrusHeightMeters = 200.0f;
    sky.proceduralPlanets[0].enabled = QR_TRUE;
    sky.proceduralPlanets[0].direction = { { 0.0f, 1.0f, 0.0f } };
    sky.proceduralPlanets[0].ringsEnabled = QR_TRUE;
    sky.proceduralPlanets[0].ringNormal = { { 0.0f, 0.0f, 1.0f } };
    reflect.waterColor = { { 0.25f, 0.5f, 0.75f } };
    reflect.waterWaveSpeed = 2.0f;
    reflect.waterTextureAreaScale = 3.0f;
    reflect.acidDensity = 25.0f;

    drawInfo = {};
    drawInfo.pSkyParams = &sky;
    drawInfo.pReflectRefractParams = &reflect;
    drawInfo.cameraNear = 0.1f;
    drawInfo.cameraFar = 100.0f;
    drawInfo.rayLength = 200.0f;

    qray::SpatialFrameDrawStorage storage = {};
    ConvertDrawFrame(upY, drawInfo, storage);
    return storage;
}

bool TestConvertDrawFrameCore(const qray::SpatialFrame &upY)
{
    QrDrawFrameInfo drawInfo = {};
    QrDrawFrameSkyParams sky = {};
    QrDrawFrameReflectRefractParams reflect = {};
    const qray::SpatialFrameDrawStorage storage = BuildConvertedTestFrame(upY, drawInfo, sky, reflect);
    const float *cloudSettings = &sky.skyCubemapRotationTransform.matrix[0][0];

    return Check(NearlyEqual(cloudSettings[7], 100.0f), "source cloud settings changed") &&
           Check(NearlyEqual(storage.info.cameraFar, 100.0f), "near/far conversion failed") &&
           Check(NearlyEqual(storage.info.rayLength, 200.0f), "ray length conversion failed") &&
           Check(storage.info.pSkyParams != nullptr, "sky params missing") &&
           Check(storage.info.pReflectRefractParams != nullptr, "reflect params missing");
}

bool TestConvertDrawFrameSkyAndWater(const qray::SpatialFrame &upY)
{
    QrDrawFrameInfo drawInfo = {};
    QrDrawFrameSkyParams sky = {};
    QrDrawFrameReflectRefractParams reflect = {};
    const qray::SpatialFrameDrawStorage storage = BuildConvertedTestFrame(upY, drawInfo, sky, reflect);
    const float *convertedCloudSettings = &storage.sky.skyCubemapRotationTransform.matrix[0][0];

    return Check(NearlyEqual(storage.reflectRefract.waterWaveSpeed, 2.0f), "water wave speed conversion failed") &&
           Check(NearlyEqual(storage.reflectRefract.waterTextureAreaScale, 3.0f),
                 "water texture area conversion failed") &&
           Check(NearlyEqual(storage.reflectRefract.waterColor.data[0], 0.25f),
                 "water transmittance conversion failed") &&
           Check(NearlyEqual(storage.reflectRefract.acidDensity, 25.0f), "acid density changed") &&
           Check(NearlyEqual(convertedCloudSettings[7], 100.0f) &&
                 NearlyEqual(convertedCloudSettings[8], 50.0f),
                 "cloud altitude conversion failed") &&
           Check(NearlyEqual(storage.sky.proceduralCirrusHeightMeters, 200.0f) &&
                 NearlyEqual(storage.sky.proceduralPlanets[0].direction.data[2], 1.0f) &&
                 NearlyEqual(storage.sky.proceduralPlanets[0].ringNormal.data[1], -1.0f),
                 "planet or cirrus spatial conversion failed");
}

bool TestRasterizedWindingContracts()
{
    return Check(!qray::ShouldReverseRasterizedWinding(
                     true, QR_RASTERIZED_GEOMETRY_STATE_FORCE_LINE_LIST),
                 "line-list topology was treated as triangle winding") &&
           Check(qray::ShouldReverseRasterizedWinding(
                     true, QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY),
                 "depth-only triangle winding was not reversed") &&
           Check(!qray::ShouldReverseRasterizedWinding(
                     false, QR_RASTERIZED_GEOMETRY_STATE_DEPTH_ONLY),
                 "unflipped depth-only triangle winding was reversed") &&
           Check(qray::ShouldReverseRasterizedWinding(true, 0),
                 "mirrored triangle winding was not reversed") &&
           Check(!qray::ShouldReverseRasterizedWinding(false, 0),
                 "unflipped triangle winding was reversed");
}

}

int main()
{
    if (!Check(std::strcmp(QR_API_VERSION, "1.10.0000") == 0, "unexpected QR_API_VERSION") ||
        !Check(sizeof(QrSpatialConvention) == 44, "unexpected QrSpatialConvention size") ||
        !Check(offsetof(QrSpatialConvention, reserved0) == 24, "unexpected QrSpatialConvention layout"))
    {
        return 1;
    }

    qray::SpatialFrame defaultIdentity;
    if (!Check(defaultIdentity.IsIdentity(), "default spatial frame is not identity") ||
        !Check(NearlyEqual(defaultIdentity.Scale(), 1.0f), "default spatial frame is not metric"))
    {
        return 1;
    }

    qray::SpatialFrame identity;
    if (!Check(identity.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Y, QR_AXIS_POSITIVE_Z)),
               "identity convention rejected") ||
        !Check(identity.IsIdentity(), "identity convention did not stay identity") ||
        !Check(NearlyEqual(identity.Scale(), 1.0f), "identity convention did not stay metric"))
    {
        return 1;
    }

    const QrFloat3D identityPoint = identity.Point({ { 1.0f, 2.0f, 3.0f } });
    if (!Check(identityPoint.data[0] == 1.0f && identityPoint.data[1] == 2.0f &&
               identityPoint.data[2] == 3.0f, "identity point conversion failed"))
    {
        return 1;
    }

    qray::SpatialFrame upY;
    if (!Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Z, QR_AXIS_POSITIVE_Y)),
               "Y-up convention rejected") ||
        !Check(!upY.IsIdentity(), "Y-up convention marked identity") ||
        !Check(NearlyEqual(upY.Scale(), 1.0f), "unexpected scale"))
    {
        return 1;
    }

    const QrFloat3D point = upY.Point({ { 1.0f, 2.0f, 3.0f } });
    if (!Check(NearlyEqual(point.data[0], 1.0f) &&
               NearlyEqual(point.data[1], -3.0f) &&
               NearlyEqual(point.data[2], 2.0f),
               "Y-up point conversion failed") ||
        !Check(NearlyEqual(upY.Area(2.0f), 2.0f), "area conversion failed") ||
        !Check(upY.SoftFace(5) == 3, "softface conversion failed"))
    {
        return 1;
    }

    const QrFloat3D fogA = upY.Point({ { 0.0f, 0.0f, 1.0f } });
    const QrFloat3D fogB = upY.Point({ { 0.0f, 0.0f, 0.0f } });
    if (!Check(NearlyEqual(fogA.data[1], -1.0f) &&
               NearlyEqual(fogB.data[1], 0.0f) &&
               upY.SoftFace(5) == 3,
               "fog conversion failed"))
    {
        return 1;
    }

    QrFloat3D aabbMin = {};
    QrFloat3D aabbMax = {};
    upY.Aabb({ { -1.0f, -2.0f, -3.0f } }, { { 4.0f, 5.0f, 6.0f } }, aabbMin, aabbMax);
    if (!Check(NearlyEqual(aabbMin.data[0], -1.0f) && NearlyEqual(aabbMax.data[0], 4.0f) &&
               NearlyEqual(aabbMin.data[1], -6.0f) && NearlyEqual(aabbMax.data[1], 3.0f) &&
               NearlyEqual(aabbMin.data[2], -2.0f) && NearlyEqual(aabbMax.data[2], 5.0f),
               "AABB conversion failed"))
    {
        return 1;
    }

    QrTransform transform = {};
    transform.matrix[0][0] = 1.0f;
    transform.matrix[1][1] = 1.0f;
    transform.matrix[2][2] = 1.0f;
    transform.matrix[0][3] = 1.0f;
    transform.matrix[1][3] = 2.0f;
    transform.matrix[2][3] = 3.0f;

    const QrTransform convertedTransform = upY.Transform(transform);
    if (!Check(NearlyEqual(convertedTransform.matrix[0][3], 1.0f) &&
               NearlyEqual(convertedTransform.matrix[1][3], -3.0f) &&
               NearlyEqual(convertedTransform.matrix[2][3], 2.0f),
               "transform conversion failed"))
    {
        return 1;
    }

    if (!TestExtendedSpatialContracts(upY, transform))
    {
        return 1;
    }

    // The conversion is the same linear map the frame applies to points, so an
    // instance transform that is neither axis aligned nor uniform composes with
    // the frame instead of being rejected: the rotation about host Z lands in
    // scene rows (X, -Z, Y) and the scale stays per host axis.
    const float angle = 0.5235987755982988f;
    const float cosAngle = std::cos(angle);
    const float sinAngle = std::sin(angle);

    const QrTransform rotation = MakeLinearTransform(cosAngle, -sinAngle, 0.0f,
                                                     sinAngle, cosAngle, 0.0f,
                                                     0.0f, 0.0f, 1.0f);
    const QrTransform convertedRotation = upY.Transform(rotation);

    if (!Check(NearlyEqual(convertedRotation.matrix[0][0], cosAngle) &&
               NearlyEqual(convertedRotation.matrix[0][1], -sinAngle) &&
               NearlyEqual(convertedRotation.matrix[1][2], -1.0f) &&
               NearlyEqual(convertedRotation.matrix[2][0], sinAngle) &&
               NearlyEqual(convertedRotation.matrix[2][1], cosAngle),
               "arbitrary rotation conversion failed"))
    {
        return 1;
    }

    const QrTransform nonUniformScale = MakeLinearTransform(2.0f, 0.0f, 0.0f,
                                                            0.0f, 3.0f, 0.0f,
                                                            0.0f, 0.0f, 4.0f);
    const QrTransform convertedNonUniformScale = upY.Transform(nonUniformScale);

    if (!Check(NearlyEqual(convertedNonUniformScale.matrix[0][0], 2.0f) &&
               NearlyEqual(convertedNonUniformScale.matrix[1][2], -4.0f) &&
               NearlyEqual(convertedNonUniformScale.matrix[2][1], 3.0f),
               "non-uniform scale conversion failed"))
    {
        return 1;
    }

    if (!Check(LinearDeterminant(convertedRotation) > 0.0f &&
               LinearDeterminant(convertedNonUniformScale) > 0.0f,
               "orientation-preserving transform lost its orientation"))
    {
        return 1;
    }

    float view[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 10.0f, 1.0f,
    };
    float convertedView[16] = {};
    upY.View(view, convertedView);

    if (!Check(NearlyEqual(convertedView[12], 0.0f) &&
               NearlyEqual(convertedView[13], 0.0f) &&
               NearlyEqual(convertedView[14], 10.0f),
               "view conversion failed"))
    {
        return 1;
    }

    float identityProjection[16] = {
        1.0f, 0.0f, 0.0f, 0.0f,
        0.0f, 1.0f, 0.0f, 0.0f,
        0.0f, 0.0f, 1.0f, 0.0f,
        0.0f, 0.0f, 0.0f, 1.0f,
    };
    float convertedProjection[16] = {};
    upY.ViewProjection(identityProjection, convertedProjection);

    if (!Check(NearlyEqual(convertedProjection[0], 1.0f) &&
               NearlyEqual(convertedProjection[5], 0.0f) &&
               NearlyEqual(convertedProjection[6], -1.0f),
               "view-projection conversion failed"))
    {
        return 1;
    }

    QrMatrix3D cubemap = {};
    cubemap.matrix[0][0] = 1.0f;
    cubemap.matrix[1][1] = 1.0f;
    cubemap.matrix[2][2] = 1.0f;
    const QrMatrix3D convertedCubemap = upY.CubemapRotation(cubemap);
    if (!Check(NearlyEqual(convertedCubemap.matrix[0][0], 1.0f) &&
               NearlyEqual(convertedCubemap.matrix[1][2], 1.0f) &&
               NearlyEqual(convertedCubemap.matrix[2][1], -1.0f),
               "cubemap rotation conversion failed"))
    {
        return 1;
    }

    if (!TestConvertDrawFrameCore(upY) || !TestConvertDrawFrameSkyAndWater(upY))
    {
        return 1;
    }

    QrSpatialConvention invalidReserved = MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Y,
                                                         QR_AXIS_POSITIVE_Z);
    invalidReserved.reserved0 = 1;
    QrSpatialConvention oldConvention = MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Y,
                                                       QR_AXIS_POSITIVE_Z);
    oldConvention.version = 1;

    if (!Check(NearlyEqual(upY.Transmittance(0.0f), 0.000001f),
               "zero transmittance did not remain opaque") ||
        !Check(NearlyEqual(upY.Transmittance(0.000001f), 0.000001f),
               "small meter transmittance was clamped before unit conversion") ||
        !Check(NearlyEqual(upY.Transmittance(0.25f), 0.25f),
               "meter transmittance was not pass-through") ||
        !Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_X, QR_AXIS_POSITIVE_Z)) == false,
               "duplicate axes accepted") ||
        !Check(!upY.Configure(invalidReserved), "nonzero reserved field accepted") ||
        !Check(!upY.Configure(oldConvention), "old spatial convention version accepted"))
    {
        return 1;
    }

    const QrFloat3D pointAfterFailure = upY.Point({ { 1.0f, 2.0f, 3.0f } });
    if (!Check(NearlyEqual(pointAfterFailure.data[0], point.data[0]) &&
               NearlyEqual(pointAfterFailure.data[1], point.data[1]) &&
               NearlyEqual(pointAfterFailure.data[2], point.data[2]),
               "failed convention changed the active frame"))
    {
        return 1;
    }

    if (!Check(upY.Configure(MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Y, QR_AXIS_POSITIVE_Z)) == false,
               "reflected permutation accepted"))
    {
        return 1;
    }

    const QrFloat3D pointAfterReflection = upY.Point({ { 1.0f, 2.0f, 3.0f } });
    if (!Check(NearlyEqual(pointAfterReflection.data[0], point.data[0]) &&
               NearlyEqual(pointAfterReflection.data[1], point.data[1]) &&
               NearlyEqual(pointAfterReflection.data[2], point.data[2]),
               "failed reflected convention changed the active frame"))
    {
        return 1;
    }

    qray::SpatialFrame mirroredFrame;
    QrSpatialConvention leftHanded = MakeConvention(QR_AXIS_POSITIVE_X, QR_AXIS_NEGATIVE_Y, QR_AXIS_POSITIVE_Z);
    leftHanded.hostIsRightHanded = QR_FALSE;
    if (!Check(mirroredFrame.Configure(leftHanded), "left-handed convention rejected") ||
        !Check(mirroredFrame.IsMirrored(), "left-handed convention not mirrored"))
    {
        return 1;
    }

    const QrFloat3D mirroredPoint = mirroredFrame.Point({ { 1.0f, 2.0f, 3.0f } });
    if (!Check(NearlyEqual(mirroredPoint.data[0], 1.0f) &&
               NearlyEqual(mirroredPoint.data[1], -2.0f) &&
               NearlyEqual(mirroredPoint.data[2], 3.0f),
               "left-handed point conversion failed"))
    {
        return 1;
    }

    // The winding rule composes the geometry transform with the frame: the host's
    // authored order survives only when the two flips agree in sign.
    QrTransform identityTransform = {};
    identityTransform.matrix[0][0] = 1.0f;
    identityTransform.matrix[1][1] = 1.0f;
    identityTransform.matrix[2][2] = 1.0f;

    QrTransform reflectedTransform = identityTransform;
    reflectedTransform.matrix[0][0] = -1.0f;

    if (!Check(!upY.ReversesWinding(identityTransform), "right-handed frame reversed an authored order"))
    {
        return 1;
    }

    if (!Check(mirroredFrame.ReversesWinding(identityTransform), "mirrored frame kept an authored order"))
    {
        return 1;
    }

    if (!Check(!mirroredFrame.ReversesWinding(reflectedTransform),
               "mirrored frame and reflected transform did not cancel"))
    {
        return 1;
    }

    // Any negative determinant counts, not only an axis reflection: a host may
    // mirror one instance by scaling an axis, and the frame still owns its own
    // flip, so the two signs decide the order together.
    const QrTransform mirroredInstance = MakeLinearTransform(-2.0f, 0.0f, 0.0f,
                                                            0.0f, 3.0f, 0.0f,
                                                            0.0f, 0.0f, 4.0f);

    if (!Check(upY.ReversesWinding(mirroredInstance),
               "right-handed frame kept the order of a mirrored instance"))
    {
        return 1;
    }

    if (!Check(!mirroredFrame.ReversesWinding(mirroredInstance),
               "mirrored instance and mirrored frame did not cancel"))
    {
        return 1;
    }

    if (!TestRasterizedWindingContracts())
    {
        return 1;
    }

    if (!Check(!upY.ReversesWinding(rotation), "rotation reversed an authored order") ||
        !Check(!upY.ReversesWinding(nonUniformScale),
               "orientation-preserving non-uniform scale reversed an authored order") ||
        !Check(mirroredFrame.ReversesWinding(nonUniformScale),
               "mirrored frame kept the order of an orientation-preserving instance"))
    {
        return 1;
    }

    // The composed determinant is what the rule reads, so the converted matrix
    // has to keep the product's sign, and its magnitude scales with the cube of
    // the frame scale for a unit-determinant frame permutation.
    const float expectedDet = upY.Scale() * upY.Scale() * upY.Scale() * LinearDeterminant(nonUniformScale);
    if (!Check(LinearDeterminant(upY.Transform(mirroredInstance)) < 0.0f &&
               LinearDeterminant(mirroredFrame.Transform(nonUniformScale)) < 0.0f &&
               NearlyEqual(LinearDeterminant(convertedNonUniformScale) / expectedDet, 1.0f, 0.0001f),
               "composed determinant did not scale with the frame"))
    {
        return 1;
    }

    const struct
    {
        double radius;
        double expectedScore;
    } radiusCases[] = {
        { 0.0, 1600.0 },
        { 0.001, 1600.0 },
        { 0.025, 1600.0 },
        { 0.1, 100.0 },
        { 1.0, 1.0 },
    };

    for (const auto &test : radiusCases)
    {
        const double score = qray::ClusterCandidateScore(1.0, test.radius, 0.0);
        if (!Check(std::fabs(score - test.expectedScore) <= 0.0001,
                   "cluster candidate radius floor is not metric"))
        {
            return 1;
        }
    }

    if (!Check(std::fabs(qray::ClusterCandidateScore(1.0, 0.0, 0.01) - 100.0) <= 0.0001,
               "cluster candidate distance was clamped to the legacy square unit"))
    {
        return 1;
    }

    std::puts("spatial contract tests passed");
    return 0;
}
