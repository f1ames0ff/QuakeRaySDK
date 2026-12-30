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

#include "LightManager.h"

#include <algorithm>
#include <array>
#include <bit>
#include <cmath>
#include <cstdio>
#include <cstring>

#include "DirtyLightPolicy.h"
#include "Generated/ShaderCommonC.h"
#include "LightBudget.h"
#include "LightShaftMath.h"
#include "QrException.h"
#include "Utils.h"

namespace qray
{

constexpr double kPi = 3.1415926535897932384626433;

    constexpr float kMinColorSum = LightManager::kLightMinColorSum;
constexpr float kMinSphereRadius = 0.000125f;

constexpr uint32_t kLightArrayMaxSize = LightManager::LIGHT_ARRAY_ENTRY_COUNT;

static_assert(sizeof(QrDtalMemberUpload) == sizeof(ShDtalMember), "the DTAL member upload record has to match the shader layout");
static_assert(sizeof(ShLightGridSource) == Q2_LIGHT_GRID_SOURCE_STRIDE, "the grid source record has to match the shader stride");
static_assert(sizeof(ShLightGridObb) == Q2_LIGHT_GRID_OBB_STRIDE, "the grid OBB record has to match the shader stride");
static_assert(sizeof(ShLightGridTail) == Q2_LIGHT_GRID_TAIL_STRIDE, "the grid tail reservoir record has to be 8 bytes");
static_assert(LightManager::DTAL_MEMBER_CAPACITY <= QR_DTAL_MAX_UPLOAD_MEMBERS, "renderer member capacity is part of the public budget");

static_assert(LightManager::MAX_CLUSTERS == Q2_MAX_CLUSTERS, "cluster count for sky visibility");

namespace
{
    bool g_arrayOverflowWarned;
    bool g_arrayOverflowed;

    uint32_t GetLightArrayEnd(uint32_t regCount, uint32_t dirCount)
    {
        (void)dirCount;
        return LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET + regCount;
    }

    bool HasLightSlotAvailable(const ShLightEncoded &encodedLight, uint32_t regCount, uint32_t dirCount)
    {
        if (encodedLight.lightType == LIGHT_TYPE_DIRECTIONAL)
        {
            return dirCount < LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET;
        }

        return LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET + regCount < kLightArrayMaxSize;
    }

    float GetAngularRadius(float angularDiameterDegrees)
    {
        return static_cast<float>(0.5 * static_cast<double>(angularDiameterDegrees) * kPi / 180.0);
    }

    bool IsColorTooDim(const float color[3])
    {
        float sum = 0.0f;

        for (int i = 0; i < 3; i++)
        {
            sum += std::max(color[i], 0.0f);
        }

        return sum < kMinColorSum;
    }

    void EncodeCone(ShLightEncoded &light, float angleInner, float angleOuter, bool projector)
    {
        const bool angleValid = std::isfinite(angleOuter) && angleOuter > 0.0f &&
                                angleOuter <= static_cast<float>(kPi / 2.0);
        const float outer = angleValid ? angleOuter : (projector ? static_cast<float>(kPi / 3.0) : 0.0f);
        const float inner = (std::isfinite(angleInner) && angleInner >= 0.0f) ? angleInner : 0.0f;

        if (outer > 0.0f)
        {
            light.coneCosInner = std::cos(std::min(inner, outer * 0.999f));
            light.coneCosOuter = std::cos(outer);
        }
        else
        {
            light.coneCosInner = 0.0f;
            light.coneCosOuter = 0.0f;
        }
    }

    ShLightEncoded EncodeAsDirectionalLight(const QrDirectionalLightUploadInfo &info)
    {
        float direction[3] = { info.direction.data[0], info.direction.data[1], info.direction.data[2] };
        Utils::Normalize(direction);

        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_DIRECTIONAL;

        std::copy(info.color.data, info.color.data + 3, light.color);
        std::copy(direction, direction + 3, light.data_0);
        light.data_0[3] = GetAngularRadius(info.angularDiameterDegrees);

        return light;
    }

    ShLightEncoded EncodeAsSphereLight(const QrSphericalLightUploadInfo &info)
    {
        const float radius = std::max(kMinSphereRadius, info.radius);
        const float area = static_cast<float>(kPi) * radius * radius;

        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_SPHERE;

        for (int i = 0; i < 3; i++)
        {
            light.color[i] = info.color.data[i] / area;
            light.data_0[i] = info.position.data[i];
            light.data_1[i] = info.normal.data[i];
        }

        light.data_0[3] = radius;

        return light;
    }

    ShLightEncoded EncodeAsTriangleLight(const QrPolygonalLightUploadInfo &info, const QrFloat3D &unnormalizedNormal)
    {
        const float area = Utils::Length(unnormalizedNormal.data) * 0.5f;
        assert(area > 0.0f);

        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_TRIANGLE;

        for (int i = 0; i < 3; i++)
        {
            light.color[i] = info.color.data[i] / area;
            light.data_0[i] = info.positions[0].data[i];
            light.data_1[i] = info.positions[1].data[i];
            light.data_2[i] = info.positions[2].data[i];
        }

        light.data_0[3] = unnormalizedNormal.data[0];
        light.data_1[3] = unnormalizedNormal.data[1];
        light.data_2[3] = unnormalizedNormal.data[2];

        return light;
    }

    uint16_t FloatToHalfBitsLocal(float value)
    {
        if (!std::isfinite(value))
        {
            return 0u;
        }
        const float clamped = std::clamp(value, -65504.0f, 65504.0f);
        const uint32_t bits = std::bit_cast<uint32_t>(clamped);
        const uint32_t sign = (bits >> 16u) & 0x8000u;
        const int32_t exp = int32_t((bits >> 23u) & 0xFFu) - 127 + 15;
        uint32_t mant = bits & 0x7FFFFFu;
        if (exp <= 0)
        {
            if (exp < -10)
            {
                return static_cast<uint16_t>(sign);
            }
            mant = (mant | 0x800000u) >> (14 - exp);
            return static_cast<uint16_t>(sign | mant);
        }
        if (exp >= 31)
        {
            return static_cast<uint16_t>(sign | 0x7BFFu);
        }
        return static_cast<uint16_t>(sign | (uint32_t(exp) << 10u) | (mant >> 13u));
    }

    uint32_t EncodeHalfExtentLog8(float halfExtent)
    {
        constexpr float kLogMin = 0.005f;
        constexpr float kLogMax = 128.0f;
        constexpr float kLogRange = 14.643856f;
        const float clamped = std::clamp(halfExtent, kLogMin, kLogMax);
        const float norm = std::log2(clamped / kLogMin) / kLogRange;
        return static_cast<uint32_t>(std::clamp(std::lround(norm * 254.0f), 0l, 254l)) + 1u;
    }

    bool TryBuildLocalPlaneBasis(const float normal[3], const float axisHint[3],
                                 float outN[3], float outU[3], float outV[3])
    {
        const float nLenSq = Utils::Dot(normal, normal);
        if (!(nLenSq > 1e-12f))
        {
            return false;
        }
        const float invN = 1.0f / std::sqrt(nLenSq);
        for (int axis = 0; axis < 3; axis++)
        {
            outN[axis] = normal[axis] * invN;
        }
        const float aDotN = Utils::Dot(axisHint, outN);
        for (int axis = 0; axis < 3; axis++)
        {
            outU[axis] = axisHint[axis] - outN[axis] * aDotN;
        }
        const float uLenSq = Utils::Dot(outU, outU);
        if (!(uLenSq > 1e-10f))
        {
            return false;
        }
        const float invU = 1.0f / std::sqrt(uLenSq);
        for (int axis = 0; axis < 3; axis++)
        {
            outU[axis] *= invU;
        }
        outV[0] = outN[1] * outU[2] - outN[2] * outU[1];
        outV[1] = outN[2] * outU[0] - outN[0] * outU[2];
        outV[2] = outN[0] * outU[1] - outN[1] * outU[0];
        const float vLenSq = Utils::Dot(outV, outV);
        if (!(vLenSq > 1e-10f))
        {
            return false;
        }
        const float invV = 1.0f / std::sqrt(vLenSq);
        for (int axis = 0; axis < 3; axis++)
        {
            outV[axis] *= invV;
        }
        return true;
    }

    void EncodeTexturedAreaLocalObb(const QrTexturedAreaLightUploadInfo &info, int numVerts,
                                    ShLightEncoded &light)
    {
        float unitN[3] = {};
        float uAxis[3] = {};
        float vAxis[3] = {};
        if (numVerts < 3 ||
            !TryBuildLocalPlaneBasis(info.normal.data, info.A.data, unitN, uAxis, vAxis))
        {
            return;
        }

        float uMin = 1e30f;
        float uMax = -1e30f;
        float vMin = 1e30f;
        float vMax = -1e30f;
        float maxAbsN = 0.0f;
        for (int i = 0; i < numVerts; i++)
        {
            const float u = info.uvVerts[i].data[0];
            const float w = info.uvVerts[i].data[1];
            const float d[3] = {
                info.A.data[0] * u + info.B.data[0] * w,
                info.A.data[1] * u + info.B.data[1] * w,
                info.A.data[2] * u + info.B.data[2] * w,
            };
            maxAbsN = std::max(maxAbsN, std::fabs(Utils::Dot(d, unitN)));
            const float ku = Utils::Dot(d, uAxis);
            const float kv = Utils::Dot(d, vAxis);
            uMin = std::min(uMin, ku);
            uMax = std::max(uMax, ku);
            vMin = std::min(vMin, kv);
            vMax = std::max(vMax, kv);
        }
        if (!(maxAbsN <= 0.005f))
        {
            return;
        }

        const float midU = 0.5f * (uMin + uMax);
        const float midV = 0.5f * (vMin + vMax);
        const float halfU = std::max(0.5f * (uMax - uMin), 0.01f);
        const float halfV = std::max(0.5f * (vMax - vMin), 0.01f);
        if (!std::isfinite(midU) || !std::isfinite(midV) ||
            std::fabs(midU) > 65000.0f || std::fabs(midV) > 65000.0f)
        {
            return;
        }

        const uint32_t packedExt16 = EncodeHalfExtentLog8(halfU) | (EncodeHalfExtentLog8(halfV) << 8u);
        light.data_2[3] = static_cast<float>(numVerts) + static_cast<float>(packedExt16) * (1.0f / 131072.0f);
        light.__pad0 = uint32_t(FloatToHalfBitsLocal(midU)) |
                       (uint32_t(FloatToHalfBitsLocal(midV)) << 16u);
    }

    ShLightEncoded EncodeAsTexturedAreaLight(const QrTexturedAreaLightUploadInfo &info, uint32_t textureIndex)
    {
        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_TEXTURED_AREA;

        for (int i = 0; i < 3; i++)
        {
            light.color[i] = info.color.data[i];
            light.data_0[i] = info.A.data[i];
            light.data_1[i] = info.B.data[i];
            light.data_2[i] = info.C.data[i];
            light.data_7[i] = info.normal.data[i];
        }

        memcpy(&light.data_0[3], &textureIndex, sizeof(uint32_t));
        light.data_1[3] = info.meanEmiss;
        light.data_2[3] = static_cast<float>(info.numVerts);

        const int numVerts = std::max(0, std::min(info.numVerts, MAX_TEXTURED_AREA_LIGHT_VERTS));
        float *const uvSlots[4] = { light.data_3, light.data_4, light.data_5, light.data_6 };

        for (int i = 0; i < numVerts; i++)
        {
            float *slot = uvSlots[i >> 1] + (i & 1) * 2;
            slot[0] = info.uvVerts[i].data[0];
            slot[1] = info.uvVerts[i].data[1];
        }

        light.data_7[3] = info.area;

        const bool projector = std::isfinite(info.projector) && info.projector > 0.5f;

        EncodeCone(light, info.angleInner, info.angleOuter, projector);
        light.projector = projector ? 1.0f : 0.0f;
        EncodeTexturedAreaLocalObb(info, numVerts, light);

        return light;
    }

    ShLightEncoded EncodeAsDtalGroup(const QrDtalGroupUploadInfo &info, uint32_t textureIndex,
                                     float normalSpread)
    {
        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_DTAL_GROUP;

        for (int i = 0; i < 3; i++)
        {
            light.color[i] = info.color.data[i];
            light.data_2[i] = info.center.data[i];
            light.data_7[i] = info.normal.data[i];
        }

        const uint32_t memberBase = info.memberBase;
        const uint32_t memberCount = info.memberCount;

        memcpy(&light.data_0[0], &memberBase, sizeof(uint32_t));
        memcpy(&light.data_0[1], &memberCount, sizeof(uint32_t));
        memcpy(&light.data_0[3], &textureIndex, sizeof(uint32_t));

        light.data_0[2] = ResolveDtalGroupReachForEncoding(info, 20.0f);
        light.data_1[0] = (std::isfinite(info.meanEmiss) && info.meanEmiss > 0.0f) ? info.meanEmiss : 0.0f;
        light.data_1[1] = (std::isfinite(info.area) && info.area > 0.0f) ? info.area : 0.0f;
        light.data_1[2] = (std::isfinite(info.estimatedPower) && info.estimatedPower > 0.0f) ? info.estimatedPower : 0.0f;
        light.data_1[3] = (std::isfinite(info.boundsRadius) && info.boundsRadius > 0.0f) ? info.boundsRadius : 0.0f;

        const bool projector = std::isfinite(info.projector) && info.projector > 0.5f;
        light.data_2[3] = projector ? 1.0f : 0.0f;
        light.data_7[3] = normalSpread;
        EncodeCone(light, info.angleInner, info.angleOuter, projector);

        return light;
    }

    ShLightEncoded EncodeAsSpotLight(const QrSpotLightUploadInfo &info)
    {
        float direction[3] = { info.direction.data[0], info.direction.data[1], info.direction.data[2] };
        Utils::Normalize(direction);

        const float radius = std::max(kMinSphereRadius, info.radius);
        const float area = static_cast<float>(kPi) * radius * radius;

        /* The cone edge is a smoothstep, and one with equal edges is undefined, so the inner
           angle is pulled strictly inside the outer one before the cosines are taken. The clamp
           stays in angle space and the outer angle keeps a floor, so the cosines of a beam
           narrow enough to round together still differ. */
        const float angleOuter = std::isfinite(info.angleOuter)
                                     ? std::max(info.angleOuter, static_cast<float>(kPi / 180.0))
                                     : static_cast<float>(kPi / 180.0);
        const float angleInner = std::min(std::max(std::isfinite(info.angleInner) ? info.angleInner : 0.0f, 0.0f), angleOuter * 0.999f);

        ShLightEncoded light = {};
        light.lightType = LIGHT_TYPE_SPOT;

        for (int i = 0; i < 3; i++)
        {
            light.color[i] = info.color.data[i] / area;
            light.data_0[i] = info.position.data[i];
            light.data_1[i] = direction[i];
        }

        light.data_0[3] = radius;
        light.data_2[0] = std::cos(angleInner);
        light.data_2[1] = std::cos(angleOuter);

        return light;
    }

    bool TryNormalizeDirection(const QrFloat3D &src, float outDir[3])
    {
        outDir[0] = src.data[0];
        outDir[1] = src.data[1];
        outDir[2] = src.data[2];
        const float len = std::sqrt(Utils::Dot(outDir, outDir));
        if (!(len > 0.0f))
        {
            return false;
        }
        outDir[0] /= len;
        outDir[1] /= len;
        outDir[2] /= len;
        return true;
    }

    float SafePositiveFloat(float value)
    {
        return (std::isfinite(value) && value > 0.0f) ? value : 0.0f;
    }

    bool TryBuildSphereLightShaft(const QrSphericalLightUploadInfo &info,
                                  uint32_t lightIndex,
                                  LightManager::LightShaft &shaft)
    {
        if (!info.lightShafts)
        {
            return false;
        }

        const float power = SafePositiveFloat(info.lightShaftsPower);
        if (!(power > 0.0f))
        {
            return false;
        }

        const float radius = std::max(info.radius, 0.001f);
        const float autoReach = ComputeFluxShaftReach(info.color.data, power);
        const float reach = ResolveLightShaftReach(autoReach, info.lightShaftsDistance);

        shaft = {};
        shaft.position[0] = info.position.data[0];
        shaft.position[1] = info.position.data[1];
        shaft.position[2] = info.position.data[2];
        shaft.position[3] = radius;
        shaft.color[0] = info.color.data[0] * power;
        shaft.color[1] = info.color.data[1] * power;
        shaft.color[2] = info.color.data[2] * power;
        shaft.emission[1] = reach;
        shaft.emission[2] = SanitizeLightShaftFalloff(info.lightShaftsFalloff);
        shaft.source[0] = static_cast<float>(lightIndex + 1);
        shaft.source[1] = power;
        shaft.source[2] = reach > 0.0f ? reach + radius : 0.0f;
        shaft.source[3] = radius;
        return true;
    }

    void BuildPlaneOrthonormalBasis(const float axisHint[3],
                                    const float normal[3],
                                    float outU[3],
                                    float outV[3])
    {
        const float dotAN = Utils::Dot(axisHint, normal);
        outU[0] = axisHint[0] - dotAN * normal[0];
        outU[1] = axisHint[1] - dotAN * normal[1];
        outU[2] = axisHint[2] - dotAN * normal[2];

        if (Utils::Dot(outU, outU) <= 1e-10f)
        {
            const float fallback[3] = {
                std::abs(normal[2]) < 0.9f ? 0.0f : 1.0f,
                0.0f,
                std::abs(normal[2]) < 0.9f ? 1.0f : 0.0f,
            };
            const float dotFN = Utils::Dot(fallback, normal);
            outU[0] = fallback[0] - dotFN * normal[0];
            outU[1] = fallback[1] - dotFN * normal[1];
            outU[2] = fallback[2] - dotFN * normal[2];
        }

        Utils::Normalize(outU);
        Utils::Cross(normal, outU, outV);
        Utils::Normalize(outV);
    }

    float PopulatePolygonLightShaftGeometry(const QrFloat3D &A,
                                            const QrFloat3D &B,
                                            const QrFloat3D &C,
                                            const float direction[3],
                                            const QrFloat2D *uvVerts,
                                            int vertCount,
                                            LightManager::LightShaft &shaft)
    {
        float uAxis[3] = {};
        float vAxis[3] = {};
        BuildPlaneOrthonormalBasis(A.data, direction, uAxis, vAxis);

        const int count = (uvVerts != nullptr) ? std::min(std::max(vertCount, 0), MAX_TEXTURED_AREA_LIGHT_VERTS) : 0;
        if (count <= 0)
        {
            return 0.0f;
        }

        float uMin = 0.0f;
        float uMax = 0.0f;
        float vMin = 0.0f;
        float vMax = 0.0f;
        float hSum = 0.0f;

        for (int i = 0; i < count; i++)
        {
            const float u = uvVerts[i].data[0];
            const float v = uvVerts[i].data[1];
            const float rel[3] = {
                A.data[0] * u + B.data[0] * v,
                A.data[1] * u + B.data[1] * v,
                A.data[2] * u + B.data[2] * v,
            };
            const float pu = Utils::Dot(rel, uAxis);
            const float pv = Utils::Dot(rel, vAxis);
            const float ph = Utils::Dot(rel, direction);

            if (i == 0)
            {
                uMin = uMax = pu;
                vMin = vMax = pv;
            }
            else
            {
                uMin = std::min(uMin, pu);
                uMax = std::max(uMax, pu);
                vMin = std::min(vMin, pv);
                vMax = std::max(vMax, pv);
            }
            hSum += ph;
        }

        const float midU = 0.5f * (uMin + uMax);
        const float midV = 0.5f * (vMin + vMax);
        const float midH = hSum / static_cast<float>(count);
        const float halfU = std::max(0.5f * (uMax - uMin), 1e-3f);
        const float halfV = std::max(0.5f * (vMax - vMin), 1e-3f);

        for (int k = 0; k < 3; k++)
        {
            shaft.position[k] = C.data[k] + midU * uAxis[k] + midV * vAxis[k] + midH * direction[k];
            shaft.tangentU[k] = uAxis[k];
            shaft.tangentV[k] = vAxis[k];
        }
        shaft.tangentU[3] = halfU;
        shaft.tangentV[3] = halfV;
        return std::sqrt(halfU * halfU + halfV * halfV);
    }

    bool TryBuildTexturedAreaLightShaft(const QrTexturedAreaLightUploadInfo &info,
                                        uint32_t textureIndex,
                                        bool areaLightRegistered,
                                        uint32_t areaLightIndex,
                                        LightManager::LightShaft &shaft)
    {
        const float power = SafePositiveFloat(info.lightShaftsPower);
        if (!info.lightShafts || info.numVerts <= 0 || !(power > 0.0f))
        {
            return false;
        }

        float direction[3] = {};
        if (!TryNormalizeDirection(info.normal, direction))
        {
            return false;
        }

        shaft = {};
        const float boundsRadius = PopulatePolygonLightShaftGeometry(
            info.A, info.B, info.C, direction, info.uvVerts, info.numVerts, shaft);
        shaft.position[3] = std::sqrt(std::max(info.area, 0.0f) / static_cast<float>(kPi));
        memcpy(shaft.direction, direction, sizeof(direction));

        shaft.color[0] = info.color.data[0] * power;
        shaft.color[1] = info.color.data[1] * power;
        shaft.color[2] = info.color.data[2] * power;
        EncodeLightShaftCone(info.angleInner, info.angleOuter, info.projector > 0.5f, false, shaft.cone);

        shaft.surface[2] = static_cast<float>(textureIndex);
        shaft.surface[3] = info.meanEmiss;
        shaft.emission[0] = info.projector > 0.5f ? 1.0f : 0.0f;

        const float autoReach = ComputeRadianceShaftReach(info.color.data, info.area, info.meanEmiss, power);
        const float reach = ResolveLightShaftReach(autoReach, info.lightShaftsDistance);
        shaft.emission[1] = reach;
        shaft.emission[2] = SanitizeLightShaftFalloff(info.lightShaftsFalloff);
        shaft.source[0] = areaLightRegistered ? static_cast<float>(areaLightIndex + 1) : 0.0f;
        shaft.source[1] = power;
        shaft.source[2] = reach > 0.0f ? reach + boundsRadius : 0.0f;
        shaft.source[3] = boundsRadius;
        return true;
    }

    bool TryBuildDtalMemberLightShaft(const QrDtalGroupUploadInfo &info,
                                      const QrDtalMemberUpload &member,
                                      uint32_t memberIndex,
                                      uint32_t textureIndex,
                                      LightManager::LightShaft &shaft)
    {
        const int vertCount = static_cast<int>(std::lround(member.numVerts));
        const float power = SafePositiveFloat(info.lightShaftsPower);
        if (!info.lightShafts || vertCount <= 0 || !(power > 0.0f))
        {
            return false;
        }

        float direction[3] = {};
        if (!TryNormalizeDirection(member.normal, direction) &&
            !TryNormalizeDirection(info.normal, direction))
        {
            return false;
        }

        shaft = {};
        const float boundsRadius = PopulatePolygonLightShaftGeometry(
            member.A, member.B, member.C, direction, member.uv, vertCount, shaft);
        const float memberArea = SafePositiveFloat(member.area) > 0.0f
            ? member.area
            : (info.area / static_cast<float>(std::max(info.memberCount, 1u)));
        shaft.position[3] = std::sqrt(std::max(memberArea, 0.0f) / static_cast<float>(kPi));
        memcpy(shaft.direction, direction, sizeof(direction));

        shaft.color[0] = info.color.data[0] * power;
        shaft.color[1] = info.color.data[1] * power;
        shaft.color[2] = info.color.data[2] * power;
        EncodeLightShaftCone(info.angleInner, info.angleOuter, info.projector > 0.5f, false, shaft.cone);

        const float explicitReach = SafePositiveFloat(info.reach);
        const float radianceReach = ComputeRadianceShaftReach(info.color.data, memberArea, info.meanEmiss, power);
        const float autoReach = (explicitReach > 0.0f && radianceReach > 0.0f)
            ? std::min(radianceReach, explicitReach)
            : (radianceReach > 0.0f ? radianceReach : std::min(explicitReach, kLightShaftAutoMaxReachMeters));
        const float reach = ResolveLightShaftReach(autoReach, info.lightShaftsDistance);

        shaft.surface[0] = static_cast<float>(memberIndex);
        shaft.surface[1] = 1.0f;
        shaft.surface[2] = static_cast<float>(textureIndex);
        shaft.surface[3] = info.meanEmiss;
        shaft.emission[0] = info.projector > 0.5f ? 1.0f : 0.0f;
        shaft.emission[1] = reach;
        shaft.emission[2] = SanitizeLightShaftFalloff(info.lightShaftsFalloff);
        shaft.source[0] = 0.0f;
        shaft.source[1] = power;
        shaft.source[2] = reach > 0.0f ? reach + boundsRadius : 0.0f;
        shaft.source[3] = boundsRadius;
        return true;
    }

    bool TryBuildSpotLightShaft(const QrSpotLightUploadInfo &info,
                                bool registered,
                                uint32_t lightIndex,
                                LightManager::LightShaft &shaft)
    {
        float direction[3] = {};
        const float power = SafePositiveFloat(info.lightShaftsPower);
        if (!info.lightShafts || !(power > 0.0f) || !TryNormalizeDirection(info.direction, direction))
        {
            return false;
        }

        float cone[2] = {};
        if (!EncodeLightShaftCone(info.angleInner, info.angleOuter, false, true, cone))
        {
            return false;
        }

        const float radius = std::max(info.radius, 0.001f);
        const float autoReach = ComputeFluxShaftReach(info.color.data, power);
        const float reach = ResolveLightShaftReach(autoReach, info.lightShaftsDistance);

        shaft = {};
        shaft.position[0] = info.position.data[0];
        shaft.position[1] = info.position.data[1];
        shaft.position[2] = info.position.data[2];
        shaft.position[3] = radius;
        memcpy(shaft.direction, direction, sizeof(direction));
        shaft.color[0] = info.color.data[0] * power;
        shaft.color[1] = info.color.data[1] * power;
        shaft.color[2] = info.color.data[2] * power;
        shaft.cone[0] = cone[0];
        shaft.cone[1] = cone[1];
        shaft.emission[1] = reach;
        shaft.emission[2] = SanitizeLightShaftFalloff(info.lightShaftsFalloff);
        shaft.source[0] = registered ? static_cast<float>(lightIndex + 1) : 0.0f;
        shaft.source[1] = power;
        shaft.source[2] = reach > 0.0f ? reach + radius : 0.0f;
        shaft.source[3] = radius;
        return true;
    }

    struct RankedLightShaft
    {
        float    distanceToSurface;
        uint32_t index;
    };

    bool EvaluateLightShaftCandidate(const LightManager::LightShaft &shaft,
                                     const float cameraPos[3],
                                     float volumeFar,
                                     float &outSurfaceDistance)
    {
        const float dx = shaft.position[0] - cameraPos[0];
        const float dy = shaft.position[1] - cameraPos[1];
        const float dz = shaft.position[2] - cameraPos[2];
        const float dist = std::sqrt(dx * dx + dy * dy + dz * dz);
        const float bounds = std::max(shaft.source[3], shaft.position[3]);
        const float influence = shaft.source[2] > 0.0f ? shaft.source[2] : (shaft.emission[1] + bounds);

        if (influence > 0.0f && dist > volumeFar + influence)
        {
            return false;
        }

        outSurfaceDistance = std::max(0.0f, dist - bounds);
        return true;
    }

    float ComputeColorLuminance(const float color[3])
    {
        return std::max(0.0f, 0.2126f * std::fabs(color[0]) +
                              0.7152f * std::fabs(color[1]) +
                              0.0722f * std::fabs(color[2]));
    }

    float EstimateNativeLightReach(float power, float radius)
    {
        if (!(power > 0.0f))
        {
            return std::max(4.0f, radius * 2.0f);
        }

        return std::clamp(std::sqrt(power / 1.0e-3f) + radius, 4.0f, 64.0f);
    }

    LightGridSource MakeSphereGridSource(const QrSphericalLightUploadInfo &info)
    {
        const float radius = std::max(kMinSphereRadius, SafePositiveFloat(info.radius));
        const float power = ComputeColorLuminance(info.color.data);
        return {
            info.uniqueID,
            { info.position.data[0], info.position.data[1], info.position.data[2] },
            EstimateNativeLightReach(power, radius),
            radius,
            power,
        };
    }

    LightGridSource MakeSpotGridSource(const QrSpotLightUploadInfo &info)
    {
        const float radius = std::max(kMinSphereRadius, SafePositiveFloat(info.radius));
        const float power = ComputeColorLuminance(info.color.data);
        return {
            info.uniqueID,
            { info.position.data[0], info.position.data[1], info.position.data[2] },
            EstimateNativeLightReach(power, radius),
            radius,
            power,
        };
    }

    LightGridSource MakeTriangleGridSource(const QrPolygonalLightUploadInfo &info)
    {
        float origin[3] = {};
        for (int axis = 0; axis < 3; axis++)
        {
            origin[axis] = (info.positions[0].data[axis] + info.positions[1].data[axis] +
                            info.positions[2].data[axis]) * (1.0f / 3.0f);
        }

        float radius = 0.0f;
        for (int v = 0; v < 3; v++)
        {
            float d[3] = {
                info.positions[v].data[0] - origin[0],
                info.positions[v].data[1] - origin[1],
                info.positions[v].data[2] - origin[2],
            };
            radius = std::max(radius, Utils::Length(d));
        }

        const float power = ComputeColorLuminance(info.color.data);
        return {
            info.uniqueID,
            { origin[0], origin[1], origin[2] },
            EstimateNativeLightReach(power, radius),
            radius,
            power,
        };
    }

    float ComputeAreaLightGridPower(const float color[3], float rawArea, float rawMeanEmiss, float radius)
    {
        return ComputePlanarAreaLightPower(color, rawArea, rawMeanEmiss, radius);
    }

    LightGridSource MakeTexturedAreaGridSource(const QrTexturedAreaLightUploadInfo &info)
    {
        const int numVerts = std::clamp(info.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
        float uvCenter[2] = {};
        for (int i = 0; i < numVerts; i++)
        {
            uvCenter[0] += info.uvVerts[i].data[0];
            uvCenter[1] += info.uvVerts[i].data[1];
        }
        if (numVerts > 0)
        {
            uvCenter[0] /= float(numVerts);
            uvCenter[1] /= float(numVerts);
        }

        float origin[3] = {};
        for (int axis = 0; axis < 3; axis++)
        {
            origin[axis] = info.C.data[axis] + info.A.data[axis] * uvCenter[0] + info.B.data[axis] * uvCenter[1];
        }

        float radius = numVerts > 0 ? 0.0f : std::sqrt(std::max(SafePositiveFloat(info.area) / float(kPi), 0.0f));
        for (int i = 0; i < numVerts; i++)
        {
            float d[3] = {};
            for (int axis = 0; axis < 3; axis++)
            {
                const float pos = info.C.data[axis] + info.A.data[axis] * info.uvVerts[i].data[0] +
                                  info.B.data[axis] * info.uvVerts[i].data[1];
                d[axis] = pos - origin[axis];
            }
            radius = std::max(radius, Utils::Length(d));
        }

        const float power =
            std::max(ComputeAreaLightGridPower(info.color.data, info.area, info.meanEmiss, radius), 1.0e-6f);
        return {
            info.uniqueID,
            { origin[0], origin[1], origin[2] },
            EstimatePlanarAreaLightReach(power, radius, 20.0f),
            radius,
            power,
        };
    }

    LightGridSource MakeDtalGridSource(const QrDtalGroupUploadInfo &info, bool &outAutoPlanarReach)
    {
        const float radius = SafePositiveFloat(info.boundsRadius);
        const float metricPower =
            ComputeAreaLightGridPower(info.color.data, info.area, info.meanEmiss, radius);
        const float power = metricPower > 0.0f
                                ? metricPower
                                : std::max(SafePositiveFloat(info.estimatedPower), 1.0e-6f);
        const bool hasExplicitReach = std::isfinite(info.reach) && info.reach > 0.0f;
        const float reach = hasExplicitReach
                                ? info.reach
                                : EstimatePlanarAreaLightReach(power, radius, 20.0f);
        outAutoPlanarReach = !hasExplicitReach;
        return {
            info.uniqueID,
            { info.center.data[0], info.center.data[1], info.center.data[2] },
            reach,
            radius,
            power,
        };
    }
}

qray::LightManager::LightManager(
    VkDevice _device,
    std::shared_ptr<MemoryAllocator> &_allocator,
    VkBuffer _talCdfBuffer)
    : device(_device)
    , talCdf(_talCdfBuffer)
    , regLightCount(0)
    , regLightCount_Prev(0)
    , dirLightCount(0)
    , dirLightCount_Prev(0)
{
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        registryGeneration[i] = 1;
        dtalDirtyBegin[i] = UINT32_MAX;
        dtalDirtyEnd[i] = 0u;
        dtalMembersCopyBegin[i] = UINT32_MAX;
        dtalMembersCopyEnd[i] = 0u;
    }

    lightsBuffer = std::make_shared<AutoBuffer>(device, _allocator);
    lightsBuffer->Create(sizeof(ShLightEncoded) * kLightArrayMaxSize,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                             VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                         "Lights buffer",
                         MAX_FRAMES_IN_FLIGHT,
                         true);

    clusterSkyVis = std::make_shared<AutoBuffer>(device, _allocator);
    clusterSkyVis->Create(sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                              VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          "Q2 cluster sky visibility");

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        memset(clusterSkyVis->GetMapped(i), 0xFF, sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT);
        clusterSkyVisCopyPending[i] = true;
    }

    dtalMembersBuffer = std::make_shared<AutoBuffer>(device, _allocator);
    dtalMembersBuffer->Create(sizeof(ShDtalMember) * DTAL_MEMBER_CAPACITY,
                              VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                  VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                              "DTAL group members",
                              MAX_FRAMES_IN_FLIGHT,
                              true);

    CreateLightGridBuffers(_allocator);
}

qray::LightManager::~LightManager() = default;

void qray::LightManager::AddLightShaftUnlocked(const LightShaft &shaft)
{
    if (lightShafts.size() < MAX_LIGHT_SHAFT_CANDIDATES)
    {
        lightShafts.push_back(shaft);
    }
}

void qray::LightManager::AddLightShaft(const LightShaft &shaft)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    AddLightShaftUnlocked(shaft);
}

uint32_t qray::LightManager::CollectLightShafts(LightShaft *out, uint32_t max)
{
    return CollectLightShafts(out, max, nullptr, 0.0f);
}

uint32_t qray::LightManager::CollectLightShafts(LightShaft *out, uint32_t max,
                                                const float cameraPos[3], float volumeFar)
{
    if (out == nullptr || max == 0)
    {
        return 0;
    }

    std::lock_guard<std::mutex> registryLock(registryMutex);
    if (cameraPos == nullptr || !(volumeFar > 0.0f) || lightShafts.empty())
    {
        const uint32_t count = std::min(max, static_cast<uint32_t>(lightShafts.size()));
        for (uint32_t i = 0; i < count; i++)
        {
            out[i] = lightShafts[i];
        }
        return count;
    }

    std::vector<RankedLightShaft> ranked;
    ranked.reserve(lightShafts.size());
    for (uint32_t i = 0; i < static_cast<uint32_t>(lightShafts.size()); i++)
    {
        float surfaceDist = 0.0f;
        if (EvaluateLightShaftCandidate(lightShafts[i], cameraPos, volumeFar, surfaceDist))
        {
            ranked.push_back({ surfaceDist, i });
        }
    }

    const uint32_t count = std::min(max, static_cast<uint32_t>(ranked.size()));
    const auto cmp = [](const RankedLightShaft &a, const RankedLightShaft &b) {
        return a.distanceToSurface < b.distanceToSurface;
    };
    if (count < ranked.size())
    {
        std::partial_sort(ranked.begin(), ranked.begin() + count, ranked.end(), cmp);
    }
    else
    {
        std::sort(ranked.begin(), ranked.end(), cmp);
    }

    for (uint32_t i = 0; i < count; i++)
    {
        out[i] = lightShafts[ranked[i].index];
    }

    return count;
}

void qray::LightManager::PrepareForFrame(VkCommandBuffer cmd, uint32_t frameIndex)
{
    (void)cmd;
    std::lock_guard<std::mutex> registryLock(registryMutex);
    deferredQueue.ClearAll();
    regLightCount_Prev = regLightCount;
    dirLightCount_Prev = dirLightCount;

    regLightCount = 0;
    dirLightCount = 0;
    lightShafts.clear();

    if (!g_arrayOverflowed)
    {
        g_arrayOverflowWarned = false;
    }

    g_arrayOverflowed = false;

    if (++registryGeneration[frameIndex] == 0)
    {
        memset(registry[frameIndex], 0, sizeof(registry[frameIndex]));
        registryGeneration[frameIndex] = 1;
    }

    registeredLightOrder[frameIndex].clear();
    registeredLightIndex[frameIndex].clear();
    BeginLightGridFrame();

    std::fill(prevToCurCpu[frameIndex].begin(), prevToCurCpu[frameIndex].end(), uint32_t(LIGHT_INDEX_NONE));
    prevToCurStagingDirty[frameIndex] = true;
}

void qray::LightManager::Reset()
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    deferredQueue.ClearAll();
    lightShafts.clear();
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        registeredLightOrder[i].clear();
        registeredLightIndex[i].clear();

        memset(registry[i], 0, sizeof(registry[i]));
        registryGeneration[i] = 1;

        memset(clusterSkyVis->GetMapped(i), 0xFF, sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT);
        clusterSkyVisCopyPending[i] = true;

        dtalMembersCopyPending[i] = false;
        dtalUploadedGeneration[i] = 0u;
        dtalDirtyBegin[i] = UINT32_MAX;
        dtalDirtyEnd[i] = 0u;
        dtalMembersCopyBegin[i] = UINT32_MAX;
        dtalMembersCopyEnd[i] = 0u;

        std::fill(prevToCurCpu[i].begin(), prevToCurCpu[i].end(), uint32_t(LIGHT_INDEX_NONE));
        prevToCurStagingDirty[i] = true;
    }

    dtalMembersCpu.clear();
    dtalMemberCount = 0;
    if (++dtalGeneration == 0)
    {
        dtalGeneration = 1;
    }
    cachedDtalSpread.clear();
    cachedLightGridGeom.clear();

    regLightCount_Prev = regLightCount = 0;
    dirLightCount_Prev = dirLightCount = 0;
    ResetLightGridState();
}

qray::LightArrayIndex qray::LightManager::GetIndex(const ShLightEncoded &encodedLight) const
{
    switch (encodedLight.lightType)
    {
    case LIGHT_TYPE_DIRECTIONAL:
        return LightArrayIndex{ LIGHT_ARRAY_DIRECTIONAL_LIGHT_OFFSET + dirLightCount };

    case LIGHT_TYPE_SPHERE:
    case LIGHT_TYPE_TRIANGLE:
    case LIGHT_TYPE_SPOT:
    case LIGHT_TYPE_TEXTURED_AREA:
    case LIGHT_TYPE_DTAL_GROUP:
        return LightArrayIndex{ LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET + regLightCount };

    default:
        assert(0);
        return LightArrayIndex{ 0 };
    }
}

void qray::LightManager::IncrementCount(const ShLightEncoded &encodedLight)
{
    switch (encodedLight.lightType)
    {
    case LIGHT_TYPE_DIRECTIONAL:
        dirLightCount++;
        break;

    case LIGHT_TYPE_SPHERE:
    case LIGHT_TYPE_TRIANGLE:
    case LIGHT_TYPE_SPOT:
    case LIGHT_TYPE_TEXTURED_AREA:
    case LIGHT_TYPE_DTAL_GROUP:
        regLightCount++;
        break;

    default:
        assert(0);
    }
}

uint32_t qray::LightManager::GetRegistrySlot(const RegistryEntry *entries, uint32_t generation,
                                             uint64_t uniqueID, bool &found)
{
    const uint64_t hash = uniqueID * 0x9E3779B97F4A7C15ull;
    uint32_t       slot = static_cast<uint32_t>(hash >> 32) & LIGHT_REGISTRY_MASK;

    found = false;

    for (;;)
    {
        const RegistryEntry &entry = entries[slot];

        if (entry.generation != generation)
        {
            return slot;
        }

        if (entry.uniqueID == uniqueID)
        {
            found = true;
            return slot;
        }

        slot = (slot + 1) & LIGHT_REGISTRY_MASK;
    }
}

bool qray::LightManager::FindRegisteredLight(uint32_t frameIndex, uint64_t uniqueID,
                                             uint32_t &outArrayIndex) const
{
    bool found = false;
    const uint32_t slot = GetRegistrySlot(registry[frameIndex], registryGeneration[frameIndex], uniqueID, found);

    if (found)
    {
        outArrayIndex = registry[frameIndex][slot].arrayIndex;
    }

    return found;
}

bool qray::LightManager::AddLightUnlocked(uint32_t frameIndex, uint64_t uniqueId,
                                          const ShLightEncoded &encodedLight)
{
    bool found = false;
    const uint32_t registrySlot = GetRegistrySlot(registry[frameIndex], registryGeneration[frameIndex],
                                                  uniqueId, found);

    if (found)
    {
        return false;
    }

    if (!HasLightSlotAvailable(encodedLight, regLightCount, dirLightCount))
    {
        g_arrayOverflowed = true;

        if (!g_arrayOverflowWarned)
        {
            g_arrayOverflowWarned = true;
            fprintf(stderr, "qray: light array overflow (regLightCount=%u dirLightCount=%u LIGHT_ARRAY_MAX_SIZE=%u) - dropping light(s)\n",
                    regLightCount, dirLightCount, kLightArrayMaxSize);
        }

        return false;
    }

    const LightArrayIndex index = GetIndex(encodedLight);
    IncrementCount(encodedLight);

    auto *pDst = static_cast<ShLightEncoded *>(lightsBuffer->GetMapped(frameIndex));
    memcpy(&pDst[index.GetArrayIndex()], &encodedLight, sizeof(ShLightEncoded));

    RegistryEntry &entry = registry[frameIndex][registrySlot];
    entry.generation = registryGeneration[frameIndex];
    entry.arrayIndex = index.GetArrayIndex();
    entry.uniqueID = uniqueId;

    const uint32_t ordinal = static_cast<uint32_t>(registeredLightOrder[frameIndex].size());
    registeredLightOrder[frameIndex].push_back(uniqueId);
    registeredLightIndex[frameIndex].push_back(index.GetArrayIndex());
    FillMatchPrev(frameIndex, index, uniqueId, ordinal);
    return true;
}

bool qray::LightManager::AddLight(uint32_t frameIndex, uint64_t uniqueId,
                                  const ShLightEncoded &encodedLight)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    return AddLightUnlocked(frameIndex, uniqueId, encodedLight);
}

void qray::LightManager::AddLightWithGridUnlocked(uint32_t frameIndex, uint64_t uniqueId,
                                                  const ShLightEncoded &encodedLight,
                                                  const LightGridSource &gridSource,
                                                  bool autoPlanarReach)
{
    if (!AddLightUnlocked(frameIndex, uniqueId, encodedLight))
    {
        return;
    }

    nativeGridSources.push_back(gridSource);
    nativeGridAutoPlanarReach.push_back(autoPlanarReach ? 1u : 0u);
}

void qray::LightManager::AddLightWithGrid(uint32_t frameIndex, uint64_t uniqueId,
                                          const ShLightEncoded &encodedLight,
                                          const LightGridSource &gridSource,
                                          bool autoPlanarReach)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    AddLightWithGridUnlocked(frameIndex, uniqueId, encodedLight, gridSource, autoPlanarReach);
}

bool qray::LightManager::TryDeferUpload(uint32_t frameIndex, DeferredLightKind kind, const void *pPayload,
                                        size_t payloadSize, uint32_t textureIndex)
{
    return deferredQueue.TryDefer(frameIndex, kind, pPayload, payloadSize, textureIndex);
}

void qray::LightManager::BeginDeferredUploads(uint32_t slot)
{
    deferredQueue.BeginSlot(slot);
}

void qray::LightManager::EndDeferredUploads()
{
    DeferredLightUploadQueue::EndSlot();
}

void qray::LightManager::FlushDeferredUploads()
{
    deferredQueue.Flush([this](const DeferredLightEntry &entry) {
        switch (entry.kind)
        {
        case DeferredLightKind::Directional:
            AddDirectionalLight(entry.frameIndex, entry.payload.dir);
            break;

        case DeferredLightKind::Spherical:
            AddSphericalLight(entry.frameIndex, entry.payload.sph);
            break;

        case DeferredLightKind::Polygonal:
            AddPolygonalLight(entry.frameIndex, entry.payload.poly);
            break;

        case DeferredLightKind::TexturedArea:
            AddTexturedAreaLight(entry.frameIndex, entry.payload.area, entry.textureIndex);
            break;

        case DeferredLightKind::Spot:
            AddSpotlight(entry.frameIndex, entry.payload.spot);
            break;
        }
    });
}

void qray::LightManager::AddSphericalLight(uint32_t frameIndex, const QrSphericalLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, DeferredLightKind::Spherical, &info, sizeof(info), 0))
    {
        return;
    }

    if (IsColorTooDim(info.color.data))
    {
        return;
    }

    AddLightWithGrid(frameIndex, info.uniqueID, EncodeAsSphereLight(info), MakeSphereGridSource(info));

    if (info.lightShafts)
    {
        uint32_t lightIndex = 0;
        LightShaft shaft = {};
        if (FindRegisteredLight(frameIndex, info.uniqueID, lightIndex) &&
            TryBuildSphereLightShaft(info, lightIndex, shaft))
        {
            AddLightShaft(shaft);
        }
    }
}

void qray::LightManager::AddPolygonalLight(uint32_t frameIndex, const QrPolygonalLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, DeferredLightKind::Polygonal, &info, sizeof(info), 0))
    {
        return;
    }

    if (IsColorTooDim(info.color.data))
    {
        return;
    }

    const QrFloat3D unnormalizedNormal = Utils::GetUnnormalizedNormal(info.positions);

    if (Utils::Dot(unnormalizedNormal.data, unnormalizedNormal.data) <= 0.0f)
    {
        return;
    }

    AddLightWithGrid(frameIndex, info.uniqueID, EncodeAsTriangleLight(info, unnormalizedNormal),
                     MakeTriangleGridSource(info));
}

void qray::LightManager::AddTexturedAreaLight(uint32_t frameIndex, const QrTexturedAreaLightUploadInfo &info,
                                              uint32_t textureIndex)
{
    if (TryDeferUpload(frameIndex, DeferredLightKind::TexturedArea, &info, sizeof(info), textureIndex))
    {
        return;
    }

    if (IsColorTooDim(info.color.data))
    {
        return;
    }

    AddLightWithGrid(frameIndex, info.uniqueID, EncodeAsTexturedAreaLight(info, textureIndex),
                     MakeTexturedAreaGridSource(info), true);

    uint32_t areaLightIndex = 0;
    const bool areaLightRegistered = FindRegisteredLight(frameIndex, info.uniqueID, areaLightIndex);

    LightShaft shaft = {};
    if (TryBuildTexturedAreaLightShaft(info, textureIndex, areaLightRegistered, areaLightIndex, shaft))
    {
        AddLightShaft(shaft);
    }
}

namespace
{
    bool FloatWordsBitEqual(const float *a, const float *b, uint32_t count) noexcept
    {
        for (uint32_t i = 0u; i < count; i++)
        {
            if (std::bit_cast<uint32_t>(a[i]) != std::bit_cast<uint32_t>(b[i]))
            {
                return false;
            }
        }
        return true;
    }

    bool DtalMemberBitEqual(const ShDtalMember &a, const ShDtalMember &b) noexcept
    {
        static_assert(sizeof(ShDtalMember) == 36u * sizeof(uint32_t));
        const auto wa = std::bit_cast<std::array<uint32_t, 36u>>(a);
        const auto wb = std::bit_cast<std::array<uint32_t, 36u>>(b);
        return wa == wb;
    }

    bool LightEncodedDataBitEqual(const float cached[8][4], const ShLightEncoded &encoded) noexcept
    {
        const float *const rows[8] = {
            encoded.data_0, encoded.data_1, encoded.data_2, encoded.data_3,
            encoded.data_4, encoded.data_5, encoded.data_6, encoded.data_7,
        };
        for (uint32_t r = 0u; r < 8u; r++)
        {
            if (!FloatWordsBitEqual(cached[r], rows[r], 4u))
            {
                return false;
            }
        }
        return true;
    }

    uint32_t FindFirstDtalMemberDiff(const ShDtalMember *pOld, const ShDtalMember *pNew,
                                     uint32_t common) noexcept
    {
        for (uint32_t i = 0u; i < common; i++)
        {
            if (!DtalMemberBitEqual(pOld[i], pNew[i]))
            {
                return i;
            }
        }
        return common;
    }

    uint32_t FindLastDtalMemberDiff(const ShDtalMember *pOld, const ShDtalMember *pNew,
                                    uint32_t firstDiff, uint32_t common) noexcept
    {
        for (uint32_t i = common; i > firstDiff; i--)
        {
            if (!DtalMemberBitEqual(pOld[i - 1u], pNew[i - 1u]))
            {
                return i;
            }
        }
        return firstDiff;
    }

    bool FindDtalMemberDiffRange(const ShDtalMember *pOld, uint32_t oldCount,
                                 const ShDtalMember *pNew, uint32_t newCount,
                                 uint32_t &outBegin, uint32_t &outEnd)
    {
        const uint32_t common = std::min(oldCount, newCount);
        const uint32_t firstDiff = FindFirstDtalMemberDiff(pOld, pNew, common);
        const uint32_t lastDiff = (newCount > oldCount)
            ? newCount
            : FindLastDtalMemberDiff(pOld, pNew, firstDiff, common);

        if (firstDiff < lastDiff)
        {
            outBegin = firstDiff;
            outEnd = lastDiff;
            return true;
        }

        outBegin = newCount;
        outEnd = 0u;
        return false;
    }

    bool IsValidDtalGroupRange(const QrDtalGroupUploadInfo &info, uint32_t memberCount) noexcept
    {
        return info.memberCount != 0u &&
               info.memberBase <= memberCount &&
               info.memberCount <= memberCount - info.memberBase;
    }

    void LogInvalidDtalGroups(const QrDtalGroupUploadBatch &batch)
    {
        for (uint32_t i = 0u; i < batch.groupCount; i++)
        {
            if (!IsValidDtalGroupRange(batch.pGroups[i], batch.memberCount))
            {
                fprintf(stderr, "qray: DTAL group %u has an invalid member range - skipped\n", i);
            }
        }
    }

    bool HasPublishableDtalGroups(const QrDtalGroupUploadBatch &batch)
    {
        uint32_t validCount = 0u;
        bool     invalid = false;
        for (uint32_t i = 0u; i < batch.groupCount; i++)
        {
            const QrDtalGroupUploadInfo &info = batch.pGroups[i];
            if (!IsValidDtalGroupRange(info, batch.memberCount))
            {
                invalid = true;
                continue;
            }
            if (!IsColorTooDim(info.color.data))
            {
                validCount++;
            }
        }

        if (validCount == 0u && invalid)
        {
            LogInvalidDtalGroups(batch);
            return false;
        }
        return true;
    }

    float ComputeDtalGroupNormalSpread(const QrDtalGroupUploadInfo &info,
                                       const ShDtalMember *pMembers,
                                       uint32_t memberCapacity);
} // namespace

void qray::LightManager::AddDtalGroupLightShaftsUnlocked(const QrDtalGroupUploadInfo &info,
                                                          const QrDtalMemberUpload *pMembers,
                                                          uint32_t textureIndex)
{
    if (!info.lightShafts || pMembers == nullptr)
    {
        return;
    }

    for (uint32_t mIdx = 0; mIdx < info.memberCount; mIdx++)
    {
        const uint32_t memberIndex = info.memberBase + mIdx;
        LightShaft shaft = {};
        if (TryBuildDtalMemberLightShaft(info, pMembers[memberIndex], memberIndex, textureIndex, shaft))
        {
            AddLightShaftUnlocked(shaft);
        }
    }
}

void qray::LightManager::InvalidateDtalRangeCachesLocked(uint32_t diffBegin, uint32_t diffEnd)
{
    for (auto it = cachedDtalSpread.begin(); it != cachedDtalSpread.end();)
    {
        const uint32_t start = it->second.memberBase;
        const uint32_t end = start + it->second.memberCount;
        if (end > diffBegin && start < diffEnd)
        {
            it = cachedDtalSpread.erase(it);
        }
        else
        {
            ++it;
        }
    }

    for (auto it = cachedLightGridGeom.begin(); it != cachedLightGridGeom.end();)
    {
        if (it->second.lightType == LIGHT_TYPE_DTAL_GROUP)
        {
            const uint32_t start = it->second.memberBase;
            const uint32_t end = start + it->second.memberCount;
            if (end > diffBegin && start < diffEnd)
            {
                it = cachedLightGridGeom.erase(it);
                continue;
            }
        }
        ++it;
    }
}

void qray::LightManager::UpdateDtalMembersCpuAndCurrentSlotLocked(uint32_t frameIndex,
                                                                  const QrDtalMemberUpload *pMembers,
                                                                  uint32_t memberCount)
{
    const auto *pSrc = reinterpret_cast<const ShDtalMember *>(pMembers);
    const uint32_t oldCount = static_cast<uint32_t>(dtalMembersCpu.size());
    uint32_t diffBegin = 0u;
    uint32_t diffEnd = 0u;
    const bool anyChanged =
        FindDtalMemberDiffRange(dtalMembersCpu.data(), oldCount, pSrc, memberCount, diffBegin, diffEnd);

    if (anyChanged)
    {
        dtalMembersCpu.resize(memberCount);
        const uint32_t copyEnd = std::min(diffEnd, memberCount);
        if (copyEnd > diffBegin)
        {
            std::memcpy(dtalMembersCpu.data() + diffBegin,
                        pSrc + diffBegin,
                        sizeof(ShDtalMember) * (copyEnd - diffBegin));
        }
        dtalMemberCount = memberCount;

        if (++dtalGeneration == 0u)
        {
            dtalGeneration = 1u;
            for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
            {
                dtalUploadedGeneration[f] = 0u;
                dtalDirtyBegin[f] = UINT32_MAX;
                dtalDirtyEnd[f] = 0u;
            }
            cachedDtalSpread.clear();
            cachedLightGridGeom.clear();
        }
        else
        {
            InvalidateDtalRangeCachesLocked(diffBegin, diffEnd);
            for (uint32_t f = 0u; f < MAX_FRAMES_IN_FLIGHT; f++)
            {
                if (dtalUploadedGeneration[f] != 0u)
                {
                    dtalDirtyBegin[f] = std::min(dtalDirtyBegin[f], diffBegin);
                    dtalDirtyEnd[f] = std::max(dtalDirtyEnd[f], diffEnd);
                }
            }
        }
    }
    else if (memberCount != oldCount)
    {
        dtalMembersCpu.resize(memberCount);
        dtalMemberCount = memberCount;
    }

    if (dtalUploadedGeneration[frameIndex] != dtalGeneration)
    {
        uint32_t copyBegin = 0u;
        uint32_t copyEnd = dtalMemberCount;
        if (dtalUploadedGeneration[frameIndex] != 0u)
        {
            copyBegin = std::min(dtalDirtyBegin[frameIndex], dtalMemberCount);
            copyEnd = std::min(dtalDirtyEnd[frameIndex], dtalMemberCount);
        }

        if (copyEnd > copyBegin)
        {
            auto *pDst = static_cast<ShDtalMember *>(dtalMembersBuffer->GetMapped(frameIndex));
            std::memcpy(pDst + copyBegin,
                        dtalMembersCpu.data() + copyBegin,
                        sizeof(ShDtalMember) * (copyEnd - copyBegin));
            dtalMembersCopyBegin[frameIndex] = std::min(dtalMembersCopyBegin[frameIndex], copyBegin);
            dtalMembersCopyEnd[frameIndex] = std::max(dtalMembersCopyEnd[frameIndex], copyEnd);
            dtalMembersCopyPending[frameIndex] = true;
        }

        dtalDirtyBegin[frameIndex] = UINT32_MAX;
        dtalDirtyEnd[frameIndex] = 0u;
        dtalUploadedGeneration[frameIndex] = dtalGeneration;
    }
}

float qray::LightManager::GetOrComputeDtalGroupNormalSpreadLocked(const QrDtalGroupUploadInfo &info)
{
    if (dtalMembersCpu.empty() || info.memberCount == 0u ||
        info.memberBase > dtalMemberCount || info.memberCount > dtalMemberCount - info.memberBase)
    {
        return 1.0f;
    }

    auto it = cachedDtalSpread.find(info.uniqueID);
    if (it != cachedDtalSpread.end())
    {
        const CachedDtalSpread &c = it->second;
        if (c.memberBase == info.memberBase &&
            c.memberCount == info.memberCount &&
            FloatWordsBitEqual(c.center, info.center.data, 3u) &&
            FloatWordsBitEqual(c.normal, info.normal.data, 3u))
        {
            return c.normalSpread;
        }
    }

    const float spread = ComputeDtalGroupNormalSpread(info, dtalMembersCpu.data(), dtalMemberCount);
    if (cachedDtalSpread.size() > LIGHT_ARRAY_ENTRY_COUNT * 2u)
    {
        cachedDtalSpread.clear();
    }
    CachedDtalSpread entry;
    entry.memberBase = info.memberBase;
    entry.memberCount = info.memberCount;
    std::memcpy(entry.center, info.center.data, sizeof(entry.center));
    std::memcpy(entry.normal, info.normal.data, sizeof(entry.normal));
    entry.normalSpread = spread;
    cachedDtalSpread[info.uniqueID] = entry;
    return spread;
}

bool qray::LightManager::AddDtalGroups(uint32_t frameIndex, const QrDtalGroupUploadBatch &batch,
                                       const uint32_t *pTextureIndices)
{
    if (batch.pGroups == nullptr || pTextureIndices == nullptr || batch.groupCount == 0)
    {
        return false;
    }

    if (batch.memberCount > DTAL_MEMBER_CAPACITY)
    {
        fprintf(stderr, "qray: DTAL member budget exceeded (%u > %u) - groups not published\n",
                batch.memberCount, DTAL_MEMBER_CAPACITY);
        return false;
    }

    if (!HasPublishableDtalGroups(batch))
    {
        return false;
    }

    std::lock_guard<std::mutex> registryLock(registryMutex);
    UpdateDtalMembersCpuAndCurrentSlotLocked(frameIndex, batch.pMembers, batch.memberCount);

    for (uint32_t i = 0; i < batch.groupCount; i++)
    {
        const QrDtalGroupUploadInfo &info = batch.pGroups[i];

        if (!IsValidDtalGroupRange(info, batch.memberCount))
        {
            fprintf(stderr, "qray: DTAL group %u has an invalid member range - skipped\n", i);
            continue;
        }

        if (IsColorTooDim(info.color.data))
        {
            continue;
        }

        const float normalSpread = GetOrComputeDtalGroupNormalSpreadLocked(info);
        const ShLightEncoded encoded = EncodeAsDtalGroup(info, pTextureIndices[i], normalSpread);
        bool autoPlanarReach = false;
        const LightGridSource gridSource = MakeDtalGridSource(info, autoPlanarReach);
        AddLightWithGridUnlocked(frameIndex, info.uniqueID, encoded, gridSource, autoPlanarReach);
        AddDtalGroupLightShaftsUnlocked(info, batch.pMembers, pTextureIndices[i]);
    }

    return true;
}

void qray::LightManager::AddSpotlight(uint32_t frameIndex, const QrSpotLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, DeferredLightKind::Spot, &info, sizeof(info), 0))
    {
        return;
    }

    /* `!(x > 0)` rather than `x <= 0`: the latter takes a nan angle for a valid one. */
    if (IsColorTooDim(info.color.data))
    {
        return;
    }

    AddLightWithGrid(frameIndex, info.uniqueID, EncodeAsSpotLight(info), MakeSpotGridSource(info));

    if (info.lightShafts)
    {
        uint32_t lightIndex = 0;
        const bool registered = FindRegisteredLight(frameIndex, info.uniqueID, lightIndex);
        LightShaft shaft = {};
        if (TryBuildSpotLightShaft(info, registered, lightIndex, shaft))
        {
            AddLightShaft(shaft);
        }
    }
}

void qray::LightManager::AddDirectionalLight(uint32_t frameIndex, const QrDirectionalLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, DeferredLightKind::Directional, &info, sizeof(info), 0))
    {
        return;
    }

    {
        std::lock_guard<std::mutex> registryLock(registryMutex);

        if (dirLightCount > 0)
        {
            throw QrException(QR_WRONG_ARGUMENT, "Only one directional light is allowed");
        }

        if (IsColorTooDim(info.color.data) || info.angularDiameterDegrees < 0.0f)
        {
            return;
        }

        lastDirLightColor[0] = info.color.data[0];
        lastDirLightColor[1] = info.color.data[1];
        lastDirLightColor[2] = info.color.data[2];

        float direction[3] = { info.direction.data[0], info.direction.data[1], info.direction.data[2] };
        Utils::Normalize(direction);

        lastDirLightDirection[0] = direction[0];
        lastDirLightDirection[1] = direction[1];
        lastDirLightDirection[2] = direction[2];

        lastDirLightAngularRadius = GetAngularRadius(info.angularDiameterDegrees);
    }

    AddLight(frameIndex, info.uniqueID, EncodeAsDirectionalLight(info));
}

bool qray::LightManager::GetLastDirectionalLight(float outColor[3], float outDirection[3],
                                                 float *outAngularRadius) const
{
    std::lock_guard<std::mutex> registryLock(registryMutex);

    if (dirLightCount == 0)
    {
        return false;
    }

    for (int i = 0; i < 3; i++)
    {
        outColor[i] = lastDirLightColor[i];
        outDirection[i] = lastDirLightDirection[i];
    }

    *outAngularRadius = lastDirLightAngularRadius;

    return true;
}

qray::LightManager::Buffers qray::LightManager::GetBuffers() const
{
    return Buffers
    {
        lightsBuffer->GetDeviceLocal(),
        prevToCurIndex->GetDeviceLocal(),
        clusterSkyVis->GetDeviceLocal(),
        dtalMembersBuffer->GetDeviceLocal(),
        lightGridOffsets.GetBuffer(),
        lightGridIds.GetBuffer(),
        lightGridHeader->GetDeviceLocal(),
        lightGridSources->GetDeviceLocal(),
        lightGridObbs->GetDeviceLocal(),
        lightGridSourceChunkMasks->GetDeviceLocal(),
        lightGridChunkAabbs->GetDeviceLocal(),
        lightGridCounts.GetBuffer(),
        lightGridTail.GetBuffer(),
        lightGridIds.GetSize(),
    };
}

void qray::LightManager::FlushPrevToCurStagingLocked(uint32_t frameIndex) const
{
    if (!prevToCurStagingDirty[frameIndex])
    {
        return;
    }

    memcpy(prevToCurIndex->GetMapped(frameIndex),
           prevToCurCpu[frameIndex].data(),
           sizeof(uint32_t) * kLightArrayMaxSize);
    prevToCurStagingDirty[frameIndex] = false;
}

qray::LightManager::FrameCopies qray::LightManager::GetFrameCopies(uint32_t frame) const
{
    assert(frame < MAX_FRAMES_IN_FLIGHT);
    std::lock_guard<std::mutex> registryLock(registryMutex);

    FlushPrevToCurStagingLocked(frame);

    FrameCopies copies = {};

    copies.lights =
    {
        lightsBuffer->GetStaging(frame),
        sizeof(ShLightEncoded) * GetLightArrayEnd(regLightCount, dirLightCount),
    };

    copies.prevToCur =
    {
        prevToCurIndex->GetStaging(frame),
        sizeof(uint32_t) * kLightArrayMaxSize,
    };

    if (clusterSkyVisCopyPending[frame])
    {
        copies.clusterSkyVis =
        {
            clusterSkyVis->GetStaging(frame),
            sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT,
        };
    }

    if (dtalMembersCopyPending[frame])
    {
        const uint32_t begin = dtalMembersCopyBegin[frame];
        const uint32_t end = std::min(dtalMembersCopyEnd[frame], dtalMemberCount);
        if (end > begin)
        {
            copies.dtalMembers =
            {
                dtalMembersBuffer->GetStaging(frame),
                sizeof(ShDtalMember) * (end - begin),
                0,
                sizeof(ShDtalMember) * begin,
            };
        }
    }

    FillGridFrameCopies(frame, copies);
    return copies;
}

void qray::LightManager::ConsumeFrameCopies(uint32_t frame)
{
    assert(frame < MAX_FRAMES_IN_FLIGHT);

    if (gridSourcesCopyPending[frame])
    {
        if (pendingSlotGridHashValid[frame])
        {
            deviceGridHash = pendingSlotGridHash[frame];
            deviceGridHashValid = true;
        }
        gridSourcesCopyPending[frame] = false;
    }

    if (gridHeaderCopyPending[frame])
    {
        if (pendingSlotGridSeedValid[frame])
        {
            deviceGridSeed = pendingSlotGridSeed[frame];
            deviceGridSeedValid = true;
        }
        gridHeaderCopyPending[frame] = false;
    }

    if (gridChunkAabbsCopyPending[frame])
    {
        if (pendingChunkAabbValid[frame])
        {
            deviceChunkAabbGeneration = pendingChunkAabbGeneration[frame];
            deviceChunkAabbCount = pendingChunkAabbCount[frame];
            deviceChunkAabbGenerationValid = true;
        }
        gridChunkAabbsCopyPending[frame] = false;
    }

    clusterSkyVisCopyPending[frame] = false;
    dtalMembersCopyPending[frame] = false;
    dtalMembersCopyBegin[frame] = UINT32_MAX;
    dtalMembersCopyEnd[frame] = 0u;
}

uint64_t qray::LightManager::GetBufferByteSizeOverride(uint32_t binding, const Buffers &buffers) const
{
    if (binding == BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS)
    {
        return uint64_t(buffers.gridIdsBytes);
    }

    return 0u;
}

VkDeviceSize qray::LightManager::GetLightGridIdsDeviceBytes() const
{
    return lightGridIds.GetSize();
}

uint32_t qray::LightManager::BeginResolveCache(std::vector<ResolveCacheEntry> &cache, uint32_t &generation)
{
    if (cache.size() != kResolveCacheSize)
    {
        cache.assign(kResolveCacheSize, ResolveCacheEntry{});
        generation = 1;
        return generation;
    }

    generation++;
    if (generation == 0)
    {
        std::fill(cache.begin(), cache.end(), ResolveCacheEntry{});
        generation = 1;
    }

    return generation;
}

uint32_t qray::LightManager::ResolveLightUid(uint32_t frameIndex, uint64_t uid, ResolveCacheEntry *pCache,
                                             uint32_t generation)
{
    if (uid == kLightUidHole)
    {
        return uint32_t(LIGHT_INDEX_NONE);
    }

    const uint64_t hash = uid * 0x9E3779B97F4A7C15ull;
    uint32_t       slot = static_cast<uint32_t>(hash >> 32) & (kResolveCacheSize - 1);

    for (uint32_t probe = 0; probe < kResolveCacheSize; probe++)
    {
        const ResolveCacheEntry &entry = pCache[slot];

        if (entry.generation != generation)
        {
            break;
        }

        if (entry.uid == uid)
        {
            return entry.index;
        }

        slot = (slot + 1) & (kResolveCacheSize - 1);
    }

    uint32_t       resolved = 0;
    const uint32_t index = FindRegisteredLight(frameIndex, uid, resolved) ? resolved : uint32_t(LIGHT_INDEX_NONE);

    if (pCache[slot].generation != generation)
    {
        pCache[slot].uid = uid;
        pCache[slot].index = index;
        pCache[slot].generation = generation;
    }

    return index;
}

void qray::LightManager::CreateLightGridBuffers(const std::shared_ptr<MemoryAllocator> &allocator)
{
    static_assert(kPrevGridSourceTableCapacity == Q2_LIGHT_GRID_SOURCE_CAPACITY * 2u,
                  "prev grid source lookup table capacity");
    constexpr VkBufferUsageFlags kGpuGridUsage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;

    lightGridOffsets.Init(allocator,
                          sizeof(uint32_t) * (Q2_LIGHT_GRID_HEADER_WORDS + Q2_LIGHT_GRID_CELLS + 1),
                          kGpuGridUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light grid offsets");

    constexpr uint64_t kLightGridIdsWordCount =
        uint64_t(Q2_LIGHT_GRID_TAIL_POOL_BASE) + 4ull + 2ull * uint64_t(Q2_LIGHT_GRID_TAIL_POOL_CAPACITY);
    static_assert(uint64_t(Q2_LIGHT_GRID_TAIL_POOL_BASE) ==
                      uint64_t(Q2_LIGHT_GRID_CELLS) * uint64_t(Q2_LIGHT_GRID_MAX_IDS_PER_CELL),
                  "tail pool must immediately follow the per-cell fast ID lists");
    lightGridIds.Init(allocator,
                      sizeof(uint32_t) * kLightGridIdsWordCount,
                      kGpuGridUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light grid ids");

    lightGridHeader = std::make_shared<AutoBuffer>(device, allocator);
    lightGridHeader->Create(sizeof(uint32_t) * Q2_LIGHT_GRID_HEADER_WORDS,
                            VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                            "Q2 light grid header",
                            MAX_FRAMES_IN_FLIGHT,
                            true);

    lightGridSources = std::make_shared<AutoBuffer>(device, allocator);
    lightGridSources->Create(sizeof(ShLightGridSource) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             "Q2 light grid sources",
                             MAX_FRAMES_IN_FLIGHT,
                             true);

    lightGridObbs = std::make_shared<AutoBuffer>(device, allocator);
    lightGridObbs->Create(sizeof(ShLightGridObb) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                              VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          "Q2 light grid OBBs",
                          MAX_FRAMES_IN_FLIGHT,
                          true);

    static_assert(kVisibilityChunkMaskWords == CHUNK_VIS_MASK_WORDS,
                  "light-grid chunk mask words must match shader CHUNK_VIS_MASK_WORDS");
    static_assert(kMaxVisibilityChunks == VISIBILITY_CHUNK_MAX_COUNT,
                  "light-grid chunk cap must match shader VISIBILITY_CHUNK_MAX_COUNT");
    static_assert(sizeof(ShVisibilityChunkAabb) == 32u,
                  "ShVisibilityChunkAabb must be two float4s (32 bytes)");

    lightGridSourceChunkMasks = std::make_shared<AutoBuffer>(device, allocator);
    lightGridSourceChunkMasks->Create(sizeof(uint32_t) * kVisibilityChunkMaskWords * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                                      VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                          VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                      "Q2 light grid source chunk masks",
                                      MAX_FRAMES_IN_FLIGHT,
                                      true);

    lightGridChunkAabbs = std::make_shared<AutoBuffer>(device, allocator);
    lightGridChunkAabbs->Create(sizeof(ShVisibilityChunkAabb) * kMaxVisibilityChunks,
                                VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                    VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                "Q2 light grid chunk AABBs",
                                MAX_FRAMES_IN_FLIGHT,
                                true);

    lightGridCounts.Init(allocator, sizeof(uint32_t) * Q2_LIGHT_GRID_CELLS,
                         kGpuGridUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light grid counts");

    lightGridTail.Init(allocator, sizeof(ShLightGridTail) * Q2_LIGHT_GRID_CELLS,
                       kGpuGridUsage, VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light grid tail");

    constexpr VkBufferUsageFlags kMatchUsage =
        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT;
    prevToCurIndex = std::make_shared<AutoBuffer>(device, allocator);
    prevToCurIndex->Create(sizeof(uint32_t) * kLightArrayMaxSize, kMatchUsage, "Light index prev to cur");

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        memset(lightGridHeader->GetMapped(i), 0, sizeof(uint32_t) * Q2_LIGHT_GRID_HEADER_WORDS);
        memset(lightGridSourceChunkMasks->GetMapped(i), 0xFF,
               sizeof(uint32_t) * kVisibilityChunkMaskWords * Q2_LIGHT_GRID_SOURCE_CAPACITY);
        memset(lightGridChunkAabbs->GetMapped(i), 0,
               sizeof(ShVisibilityChunkAabb) * kMaxVisibilityChunks);
        gridHeaderCopyPending[i] = true;
        gridSourcesCopyPending[i] = false;
        gridChunkAabbsCopyPending[i] = false;
        publishedChunkCount[i] = 0u;
        uploadedChunkAabbGeneration[i] = 0u;
        uploadedChunkAabbCount[i] = 0u;
        chunkAabbGenerationValid[i] = false;
        pendingChunkAabbGeneration[i] = 0u;
        pendingChunkAabbCount[i] = 0u;
        pendingChunkAabbValid[i] = false;
        pendingSlotGridHash[i] = 0;
        pendingSlotGridHashValid[i] = false;
        pendingSlotGridSeed[i] = 0;
        pendingSlotGridSeedValid[i] = false;
        prevToCurCpu[i].assign(kLightArrayMaxSize, uint32_t(LIGHT_INDEX_NONE));
        memcpy(prevToCurIndex->GetMapped(i), prevToCurCpu[i].data(), sizeof(uint32_t) * kLightArrayMaxSize);
        prevToCurStagingDirty[i] = false;
    }
    prevGridSourceMatched.reserve(Q2_LIGHT_GRID_SOURCE_CAPACITY);
    deviceGridHash = 0;
    deviceGridHashValid = false;
    deviceGridSeed = 0;
    deviceGridSeedValid = false;
    deviceChunkAabbGeneration = 0u;
    deviceChunkAabbCount = 0u;
    deviceChunkAabbGenerationValid = false;
}

void qray::LightManager::BeginLightGridFrame()
{
    nativeGridSources.clear();
    nativeGridAutoPlanarReach.clear();
    gridReachOverrides.clear();
    gridReachOverridesActive = false;
}

void qray::LightManager::ResetLightGridState()
{
    nativeGridSources.clear();
    nativeGridAutoPlanarReach.clear();
    gridReachOverrides.clear();
    gridReachOverridesActive = false;
    finalizedGridSources.clear();
    currentDirtyGridSources.clear();
    prevFinalizedGridSources.clear();
    prevGridSourceTable.ResetForNextGeneration();
    prevGridSourceMatched.clear();
    prevFinalizedGridSourcesValid = false;
    lastGridEnabled = false;
    peakGridSources.clear();
    activeDirtyLightAabbs.clear();
    finalizedGridEnabled = false;
    finalizedGridHash = 0;
    finalizedGridHashValid = false;
    finalizedGridRevision++;
    deviceGridHash = 0;
    deviceGridHashValid = false;
    deviceGridSeed = 0;
    deviceGridSeedValid = false;
    deviceChunkAabbGeneration = 0u;
    deviceChunkAabbCount = 0u;
    deviceChunkAabbGenerationValid = false;
    lightGridOracle.Reset();
    lightGridStats = {};
    lightGridOracleDirty = false;
    cachedLightChunkMasks.clear();
    lastCulledGridLightCount = 0u;
    for (int i = 0; i < 3; i++)
    {
        finalizedGridViewOrigin[i] = 0.0f;
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        gridHeaderCopyPending[i] = false;
        gridSourcesCopyPending[i] = false;
        gridChunkAabbsCopyPending[i] = false;
        publishedGridSources[i] = 0;
        publishedChunkCount[i] = 0u;
        uploadedChunkAabbGeneration[i] = 0u;
        uploadedChunkAabbCount[i] = 0u;
        chunkAabbGenerationValid[i] = false;
        pendingChunkAabbGeneration[i] = 0u;
        pendingChunkAabbCount[i] = 0u;
        pendingChunkAabbValid[i] = false;
        pendingSlotGridHash[i] = 0;
        pendingSlotGridHashValid[i] = false;
        pendingSlotGridSeed[i] = 0;
        pendingSlotGridSeedValid[i] = false;
    }
}

void qray::LightManager::FillGridFrameCopies(uint32_t frame, FrameCopies &copies) const
{
    if (gridHeaderCopyPending[frame])
    {
        copies.gridHeader =
        {
            lightGridHeader->GetStaging(frame),
            sizeof(uint32_t) * Q2_LIGHT_GRID_HEADER_WORDS,
        };
    }

    if (gridSourcesCopyPending[frame] && publishedGridSources[frame] > 0u)
    {
        copies.gridSources =
        {
            lightGridSources->GetStaging(frame),
            sizeof(ShLightGridSource) * publishedGridSources[frame],
        };
        copies.gridObbs =
        {
            lightGridObbs->GetStaging(frame),
            sizeof(ShLightGridObb) * publishedGridSources[frame],
        };
        copies.gridSourceChunkMasks =
        {
            lightGridSourceChunkMasks->GetStaging(frame),
            sizeof(uint32_t) * kVisibilityChunkMaskWords * publishedGridSources[frame],
        };
    }

    if (gridChunkAabbsCopyPending[frame] && publishedChunkCount[frame] > 0u)
    {
        copies.gridChunkAabbs =
        {
            lightGridChunkAabbs->GetStaging(frame),
            sizeof(ShVisibilityChunkAabb) * publishedChunkCount[frame],
        };
    }
}

void qray::LightManager::SetGridReachOverrides(const uint64_t *pUids, const float *pReaches, uint32_t count)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    gridReachOverrides.clear();
    gridReachOverridesActive = count > 0 && pUids != nullptr && pReaches != nullptr;
    if (!gridReachOverridesActive)
    {
        return;
    }

    gridReachOverrides.reserve(count * 2u);
    for (uint32_t i = 0; i < count; i++)
    {
        if (pReaches[i] > 0.0f)
        {
            gridReachOverrides[pUids[i]] = pReaches[i];
        }
    }
}

uint32_t ComputeLightGridFrameSeed(uint64_t contentHash, uint32_t frameId);
uint32_t QuantizePowerForGridHash(float power);
bool LightGridNeedsSourcesCopy(bool deviceHashValid, uint64_t deviceHash, uint64_t contentHash);
bool LightGridNeedsHeaderCopy(bool sourcesCopyNeeded, bool deviceSeedValid, uint32_t deviceSeed, uint32_t gridSeed);

namespace
{

uint64_t Fnv1aMixBytes(uint64_t hash, const void *pData, size_t byteCount)
{
    const auto *pBytes = static_cast<const uint8_t *>(pData);
    for (size_t i = 0; i < byteCount; i++)
    {
        hash ^= uint64_t(pBytes[i]);
        hash *= 1099511628211ull;
    }
    return hash;
}

template <typename T>
uint64_t Fnv1aMixPod(uint64_t hash, const T &value)
{
    return Fnv1aMixBytes(hash, &value, sizeof(T));
}

void ComputeGridSnapOrigin(const float *viewOrigin, float outViewOrigin[3], float outSnapOrigin[3])
{
    for (int axis = 0; axis < 3; axis++)
    {
        const float v = (viewOrigin != nullptr && std::isfinite(viewOrigin[axis])) ? viewOrigin[axis] : 0.0f;
        outViewOrigin[axis] = v;
        outSnapOrigin[axis] = float(std::floor(double(v) / double(qray::LightGrid::kSnap) + 0.5) *
                                    double(qray::LightGrid::kSnap));
    }
}

bool TryNormalizeFloat3(const float src[3], float outDir[3])
{
    if (!std::isfinite(src[0]) || !std::isfinite(src[1]) || !std::isfinite(src[2]))
    {
        return false;
    }

    const float lenSq = src[0] * src[0] + src[1] * src[1] + src[2] * src[2];
    if (!(lenSq > 1e-12f))
    {
        return false;
    }

    const float invLen = 1.0f / std::sqrt(lenSq);
    outDir[0] = src[0] * invLen;
    outDir[1] = src[1] * invLen;
    outDir[2] = src[2] * invLen;
    return true;
}

uint32_t ComputeLightGridCascadeMask(const LightGridSource &source, const float snapOrigin[3])
{
    const float reach = SafePositiveFloat(source.reach);
    const float radius = SafePositiveFloat(source.radius);
    const float influence = reach + radius + LightGrid::kInfluenceMargin;
    const float influenceSq = influence * influence;

    float pos[3] = {};
    float obbWorldHalf[3] = {};
    for (int axis = 0; axis < 3; axis++)
    {
        pos[axis] = std::isfinite(source.origin[axis]) ? source.origin[axis] : 0.0f;
        if (source.obb.active)
        {
            obbWorldHalf[axis] = std::fabs(source.obb.axisX[axis]) * source.obb.halfExtents[0] +
                                 std::fabs(source.obb.axisY[axis]) * source.obb.halfExtents[1] +
                                 std::fabs(source.obb.axisZ[axis]) * source.obb.halfExtents[2];
        }
    }

    uint32_t mask = 0u;
    for (uint32_t cascade = 0; cascade < Q2_LIGHT_GRID_CASCADES; cascade++)
    {
        const float halfBounds = LightGrid::kBaseCell * float(1u << cascade) * float(LightGrid::kDim) * 0.5f;
        float distSq = 0.0f;
        bool obbSeparated = false;
        for (int axis = 0; axis < 3; axis++)
        {
            const float delta = std::max(0.0f, std::fabs(pos[axis] - snapOrigin[axis]) - halfBounds);
            distSq += delta * delta;
            if (source.obb.active &&
                std::fabs(source.obb.center[axis] - snapOrigin[axis]) > halfBounds + obbWorldHalf[axis])
            {
                obbSeparated = true;
            }
        }
        if (distSq <= influenceSq && !obbSeparated)
        {
            const float cascadeHalfVec[3] = { halfBounds, halfBounds, halfBounds };
            if (!source.obb.active || LightGrid::IntersectsObbAabb(source.obb, snapOrigin, cascadeHalfVec))
            {
                mask |= (1u << cascade);
            }
        }
    }
    return mask;
}

uint32_t EncodeGridOctDirection(const float dir[3])
{
    const float l1 = std::fabs(dir[0]) + std::fabs(dir[1]) + std::fabs(dir[2]);
    if (!(l1 > 0.0f))
    {
        return 0u;
    }

    float ox = dir[0] / l1;
    float oy = dir[1] / l1;
    if (dir[2] < 0.0f)
    {
        const float prevX = ox;
        ox = (1.0f - std::fabs(oy)) * (prevX >= 0.0f ? 1.0f : -1.0f);
        oy = (1.0f - std::fabs(prevX)) * (oy >= 0.0f ? 1.0f : -1.0f);
    }

    const uint32_t qx = static_cast<uint32_t>(std::clamp(std::floor((ox * 0.5f + 0.5f) * 255.0f + 0.5f), 0.0f, 255.0f));
    const uint32_t qy = static_cast<uint32_t>(std::clamp(std::floor((oy * 0.5f + 0.5f) * 255.0f + 0.5f), 0.0f, 255.0f));
    return (qx << 8u) | (qy << 16u);
}

uint32_t PackGridDirectionalBits(const float dir[3], float cosOuter)
{
    uint32_t coneByte = 1u;
    if (std::isfinite(cosOuter) && cosOuter > 0.0f)
    {
        const float conservativeCos = std::max(0.0f, cosOuter - 0.025f);
        const uint32_t quantized = static_cast<uint32_t>(
            std::clamp(std::floor(conservativeCos * 255.0f), 0.0f, 254.0f));
        coneByte = quantized + 1u;
    }

    return EncodeGridOctDirection(dir) | (coneByte << 24u);
}

bool IsDtalMemberCoplanar(const ShDtalMember &member, const float origin[3], const float groupNormal[3])
{
    float memberNormal[3] = {};
    if (!TryNormalizeFloat3(member.normal, memberNormal) ||
        Utils::Dot(memberNormal, groupNormal) < 0.995f)
    {
        return false;
    }

    const int vertCount = std::clamp(static_cast<int>(std::lround(member.numVerts)), 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (vertCount <= 0)
    {
        return false;
    }

    for (int v = 0; v < vertCount; v++)
    {
        const float u = member.uv[v][0];
        const float w = member.uv[v][1];
        const float rel[3] = {
            member.C[0] + member.A[0] * u + member.B[0] * w - origin[0],
            member.C[1] + member.A[1] * u + member.B[1] * w - origin[1],
            member.C[2] + member.A[2] * u + member.B[2] * w - origin[2],
        };
        if (Utils::Dot(rel, groupNormal) < -0.05f)
        {
            return false;
        }
    }

    return true;
}

float ComputeDtalGroupNormalSpread(const QrDtalGroupUploadInfo &info,
                                   const ShDtalMember *pMembers,
                                   uint32_t memberCapacity)
{
    if (pMembers == nullptr || info.memberCount == 0u ||
        info.memberBase > memberCapacity || info.memberCount > memberCapacity - info.memberBase)
    {
        return 1.0f;
    }

    float groupDir[3] = {};
    if (!TryNormalizeFloat3(info.normal.data, groupDir))
    {
        return 1.0f;
    }

    bool nonCoplanar = false;
    float minCos = 1.0f;
    for (uint32_t m = 0u; m < info.memberCount; m++)
    {
        const ShDtalMember &member = pMembers[info.memberBase + m];
        if (!IsDtalMemberCoplanar(member, info.center.data, groupDir))
        {
            nonCoplanar = true;
        }

        float memberDir[3] = {};
        if (!TryNormalizeFloat3(member.normal, memberDir))
        {
            return 1.0f;
        }
        minCos = std::min(minCos, Utils::Dot(memberDir, groupDir));
    }

    if (minCos <= 0.0f)
    {
        return 1.0f;
    }

    float sinSpread = std::sqrt(std::max(0.0f, 1.0f - minCos * minCos));
    if (nonCoplanar)
    {
        sinSpread = std::max(sinSpread, 0.35f);
    }

    return (sinSpread < 0.02f && !nonCoplanar) ? 0.0f : std::clamp(sinSpread, 0.0f, 1.0f);
}

bool IsDtalGroupCoplanar(const ShLightEncoded &encoded, const float origin[3], const float groupNormal[3],
                         const ShDtalMember *pMembers, uint32_t memberCapacity)
{
    if (pMembers == nullptr || memberCapacity == 0u)
    {
        return false;
    }

    uint32_t memberBase = 0u;
    uint32_t memberCount = 0u;
    memcpy(&memberBase, &encoded.data_0[0], sizeof(uint32_t));
    memcpy(&memberCount, &encoded.data_0[1], sizeof(uint32_t));
    if (memberCount == 0u || memberBase > memberCapacity || memberCount > memberCapacity - memberBase)
    {
        return false;
    }

    for (uint32_t m = 0u; m < memberCount; m++)
    {
        if (!IsDtalMemberCoplanar(pMembers[memberBase + m], origin, groupNormal))
        {
            return false;
        }
    }

    return true;
}

uint32_t ComputeLightGridDirectionalBits(const ShLightEncoded &encoded, const float origin[3],
                                         const ShDtalMember *pMembers, uint32_t memberCapacity)
{
    float dir[3] = {};
    switch (encoded.lightType)
    {
    case LIGHT_TYPE_SPOT:
        if (TryNormalizeFloat3(encoded.data_1, dir) &&
            std::isfinite(encoded.data_2[1]) && encoded.data_2[1] >= 0.0f)
        {
            return PackGridDirectionalBits(dir, encoded.data_2[1]);
        }
        return 0u;

    case LIGHT_TYPE_TEXTURED_AREA:
        if (TryNormalizeFloat3(encoded.data_7, dir))
        {
            return PackGridDirectionalBits(dir, SafePositiveFloat(encoded.coneCosOuter));
        }
        return 0u;

    case LIGHT_TYPE_TRIANGLE:
    {
        const float triNormal[3] = { encoded.data_0[3], encoded.data_1[3], encoded.data_2[3] };
        if (TryNormalizeFloat3(triNormal, dir))
        {
            return PackGridDirectionalBits(dir, 0.0f);
        }
        return 0u;
    }

    case LIGHT_TYPE_DTAL_GROUP:
        if (TryNormalizeFloat3(encoded.data_7, dir) &&
            IsDtalGroupCoplanar(encoded, origin, dir, pMembers, memberCapacity))
        {
            return PackGridDirectionalBits(dir, SafePositiveFloat(encoded.coneCosOuter));
        }
        return 0u;

    default:
        return 0u;
    }
}

void FinalizePlanarObbFromSpan(const float origin[3], const float axisX[3], const float axisY[3],
                               const float axisZ[3], const float minLocal[3], const float maxLocal[3],
                               LightGridObb &outObb)
{
    outObb.active = true;
    std::memcpy(outObb.axisX, axisX, sizeof(outObb.axisX));
    std::memcpy(outObb.axisY, axisY, sizeof(outObb.axisY));
    std::memcpy(outObb.axisZ, axisZ, sizeof(outObb.axisZ));

    const float mid[3] = {
        0.5f * (minLocal[0] + maxLocal[0]),
        0.5f * (minLocal[1] + maxLocal[1]),
        0.5f * (minLocal[2] + maxLocal[2]),
    };
    for (int axis = 0; axis < 3; axis++)
    {
        outObb.center[axis] = origin[axis] +
            axisX[axis] * mid[0] + axisY[axis] * mid[1] + axisZ[axis] * mid[2];
        outObb.halfExtents[axis] = std::max(1.0e-3f, 0.5f * (maxLocal[axis] - minLocal[axis]));
    }
}

float ComputeConeSinOuter(float rawCosOuter)
{
    const float cosOuter = std::max(0.0f, SafePositiveFloat(rawCosOuter) - 0.025f);
    return std::sqrt(std::max(0.0f, 1.0f - cosOuter * cosOuter));
}

void ExpandBoundsWithPoint(const float rel[3], const float axisX[3], const float axisY[3],
                           const float axisZ[3], float ioMin[3], float ioMax[3])
{
    const float coords[3] = {
        Utils::Dot(rel, axisX),
        Utils::Dot(rel, axisY),
        Utils::Dot(rel, axisZ),
    };
    for (int axis = 0; axis < 3; axis++)
    {
        ioMin[axis] = std::min(ioMin[axis], coords[axis]);
        ioMax[axis] = std::max(ioMax[axis], coords[axis]);
    }
}

bool TryBuildSpotSourceObb(const ShLightEncoded &encoded, const LightGridSource &source, LightGridObb &outObb)
{
    float axisZ[3] = {};
    if (!TryNormalizeFloat3(encoded.data_1, axisZ) ||
        !std::isfinite(encoded.data_2[1]) || !(encoded.data_2[1] >= 0.0f))
    {
        return false;
    }

    const float fallbackHint[3] = { 1.0f, 0.0f, 0.0f };
    float axisX[3] = {};
    float axisY[3] = {};
    BuildPlaneOrthonormalBasis(fallbackHint, axisZ, axisX, axisY);

    const float reach = SafePositiveFloat(source.reach);
    const float radius = SafePositiveFloat(source.radius);
    const float margin = LightGrid::kInfluenceMargin;
    const float sinOuter = ComputeConeSinOuter(encoded.data_2[1]);
    const float lateral = (reach + radius) * sinOuter + radius + margin;
    const float minLocal[3] = { -lateral, -lateral, -(radius + margin * 0.25f) };
    const float maxLocal[3] = { lateral, lateral, reach + radius + margin };
    FinalizePlanarObbFromSpan(source.origin, axisX, axisY, axisZ, minLocal, maxLocal, outObb);
    return true;
}

bool TryBuildTexturedAreaSourceObb(const ShLightEncoded &encoded, const LightGridSource &source,
                                   LightGridObb &outObb)
{
    float axisZ[3] = {};
    const int vertCount = std::clamp(static_cast<int>(std::floor(encoded.data_2[3])), 0,
                                     MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (vertCount <= 0 || !TryNormalizeFloat3(encoded.data_7, axisZ))
    {
        return false;
    }

    float axisX[3] = {};
    float axisY[3] = {};
    BuildPlaneOrthonormalBasis(encoded.data_0, axisZ, axisX, axisY);

    float minLocal[3] = { 1e30f, 1e30f, 1e30f };
    float maxLocal[3] = { -1e30f, -1e30f, -1e30f };
    const float *const uvSlots[4] = { encoded.data_3, encoded.data_4, encoded.data_5, encoded.data_6 };
    for (int v = 0; v < vertCount; v++)
    {
        const float *uv = uvSlots[v >> 1] + (v & 1) * 2;
        const float rel[3] = {
            encoded.data_2[0] + encoded.data_0[0] * uv[0] + encoded.data_1[0] * uv[1] - source.origin[0],
            encoded.data_2[1] + encoded.data_0[1] * uv[0] + encoded.data_1[1] * uv[1] - source.origin[1],
            encoded.data_2[2] + encoded.data_0[2] * uv[0] + encoded.data_1[2] * uv[1] - source.origin[2],
        };
        ExpandBoundsWithPoint(rel, axisX, axisY, axisZ, minLocal, maxLocal);
    }

    const float reach = SafePositiveFloat(source.reach);
    const float margin = LightGrid::kInfluenceMargin;
    const float lateralGrow = reach * ComputeConeSinOuter(encoded.coneCosOuter) + margin;
    const float planeSlack = 0.08f + 0.02f * (reach + SafePositiveFloat(source.radius));
    minLocal[0] -= lateralGrow;
    maxLocal[0] += lateralGrow;
    minLocal[1] -= lateralGrow;
    maxLocal[1] += lateralGrow;
    minLocal[2] -= planeSlack;
    maxLocal[2] += reach + margin;
    FinalizePlanarObbFromSpan(source.origin, axisX, axisY, axisZ, minLocal, maxLocal, outObb);
    return true;
}

bool TryBuildTriangleSourceObb(const ShLightEncoded &encoded, const LightGridSource &source,
                               LightGridObb &outObb)
{
    const float triNormal[3] = { encoded.data_0[3], encoded.data_1[3], encoded.data_2[3] };
    float axisZ[3] = {};
    if (!TryNormalizeFloat3(triNormal, axisZ))
    {
        return false;
    }

    const float edgeHint[3] = {
        encoded.data_1[0] - encoded.data_0[0],
        encoded.data_1[1] - encoded.data_0[1],
        encoded.data_1[2] - encoded.data_0[2],
    };
    float axisX[3] = {};
    float axisY[3] = {};
    BuildPlaneOrthonormalBasis(edgeHint, axisZ, axisX, axisY);

    float minLocal[3] = { 1e30f, 1e30f, 1e30f };
    float maxLocal[3] = { -1e30f, -1e30f, -1e30f };
    const float *const verts[3] = { encoded.data_0, encoded.data_1, encoded.data_2 };
    for (int v = 0; v < 3; v++)
    {
        const float rel[3] = {
            verts[v][0] - source.origin[0],
            verts[v][1] - source.origin[1],
            verts[v][2] - source.origin[2],
        };
        ExpandBoundsWithPoint(rel, axisX, axisY, axisZ, minLocal, maxLocal);
    }

    const float reach = SafePositiveFloat(source.reach);
    const float margin = LightGrid::kInfluenceMargin;
    const float planeSlack = 0.08f + 0.02f * (reach + SafePositiveFloat(source.radius));
    minLocal[0] -= reach + margin;
    maxLocal[0] += reach + margin;
    minLocal[1] -= reach + margin;
    maxLocal[1] += reach + margin;
    minLocal[2] -= planeSlack;
    maxLocal[2] += reach + margin;
    FinalizePlanarObbFromSpan(source.origin, axisX, axisY, axisZ, minLocal, maxLocal, outObb);
    return true;
}

bool TryBuildDtalGroupSourceObb(const ShLightEncoded &encoded, const LightGridSource &source,
                                const ShDtalMember *pMembers, uint32_t memberCapacity,
                                LightGridObb &outObb)
{
    float axisZ[3] = {};
    if (!TryNormalizeFloat3(encoded.data_7, axisZ) ||
        !IsDtalGroupCoplanar(encoded, source.origin, axisZ, pMembers, memberCapacity))
    {
        return false;
    }

    uint32_t memberBase = 0u;
    uint32_t memberCount = 0u;
    memcpy(&memberBase, &encoded.data_0[0], sizeof(uint32_t));
    memcpy(&memberCount, &encoded.data_0[1], sizeof(uint32_t));

    float axisX[3] = {};
    float axisY[3] = {};
    BuildPlaneOrthonormalBasis(pMembers[memberBase].A, axisZ, axisX, axisY);

    float minLocal[3] = { 1e30f, 1e30f, 1e30f };
    float maxLocal[3] = { -1e30f, -1e30f, -1e30f };
    for (uint32_t m = 0u; m < memberCount; m++)
    {
        const ShDtalMember &member = pMembers[memberBase + m];
        const int vc = std::clamp(static_cast<int>(std::lround(member.numVerts)), 0,
                                  MAX_TEXTURED_AREA_LIGHT_VERTS);
        for (int v = 0; v < vc; v++)
        {
            const float u = member.uv[v][0];
            const float w = member.uv[v][1];
            const float rel[3] = {
                member.C[0] + member.A[0] * u + member.B[0] * w - source.origin[0],
                member.C[1] + member.A[1] * u + member.B[1] * w - source.origin[1],
                member.C[2] + member.A[2] * u + member.B[2] * w - source.origin[2],
            };
            ExpandBoundsWithPoint(rel, axisX, axisY, axisZ, minLocal, maxLocal);
        }
    }

    const float reach = SafePositiveFloat(source.reach);
    const float margin = LightGrid::kInfluenceMargin;
    const float lateralGrow = reach * ComputeConeSinOuter(encoded.coneCosOuter) + margin;
    const float planeSlack = 0.08f + 0.02f * (reach + SafePositiveFloat(source.radius));
    minLocal[0] -= lateralGrow;
    maxLocal[0] += lateralGrow;
    minLocal[1] -= lateralGrow;
    maxLocal[1] += lateralGrow;
    minLocal[2] -= planeSlack;
    maxLocal[2] += reach + margin;
    FinalizePlanarObbFromSpan(source.origin, axisX, axisY, axisZ, minLocal, maxLocal, outObb);
    return true;
}

LightGridObb BuildLightGridSourceObb(const ShLightEncoded &encoded, const LightGridSource &source,
                                     const ShDtalMember *pMembers, uint32_t memberCapacity)
{
    LightGridObb obb = {};
    switch (encoded.lightType)
    {
    case LIGHT_TYPE_SPOT:
        TryBuildSpotSourceObb(encoded, source, obb);
        break;
    case LIGHT_TYPE_TEXTURED_AREA:
        TryBuildTexturedAreaSourceObb(encoded, source, obb);
        break;
    case LIGHT_TYPE_TRIANGLE:
        TryBuildTriangleSourceObb(encoded, source, obb);
        break;
    case LIGHT_TYPE_DTAL_GROUP:
        TryBuildDtalGroupSourceObb(encoded, source, pMembers, memberCapacity, obb);
        break;
    default:
        break;
    }
    return obb;
}

void EncodeShLightGridObb(const LightGridObb &obb, ShLightGridObb &outGpuObb)
{
    outGpuObb = {};
    if (!obb.active)
    {
        return;
    }

    outGpuObb.centerFlags[0] = obb.center[0];
    outGpuObb.centerFlags[1] = obb.center[1];
    outGpuObb.centerFlags[2] = obb.center[2];
    outGpuObb.centerFlags[3] = 1.0f;
    outGpuObb.axisXExtent[0] = obb.axisX[0];
    outGpuObb.axisXExtent[1] = obb.axisX[1];
    outGpuObb.axisXExtent[2] = obb.axisX[2];
    outGpuObb.axisXExtent[3] = obb.halfExtents[0];
    outGpuObb.axisYExtent[0] = obb.axisY[0];
    outGpuObb.axisYExtent[1] = obb.axisY[1];
    outGpuObb.axisYExtent[2] = obb.axisY[2];
    outGpuObb.axisYExtent[3] = obb.halfExtents[1];
    outGpuObb.axisZExtent[0] = obb.axisZ[0];
    outGpuObb.axisZExtent[1] = obb.axisZ[1];
    outGpuObb.axisZExtent[2] = obb.axisZ[2];
    outGpuObb.axisZExtent[3] = obb.halfExtents[2];
}

void ApplyGridReachOverride(LightGridSource &source, bool active,
                            const robin_hood::unordered_flat_map<uint64_t, float> &overrides)
{
    if (!active)
    {
        return;
    }

    const auto it = overrides.find(source.uid);
    if (it != overrides.end())
    {
        source.reach = it->second;
    }
}

float ResolveGridSourcePower(float rawPower, uint32_t lightIndex, const ShLightEncoded *pEncodedLights)
{
    if (rawPower > 0.0f || lightIndex >= kLightArrayMaxSize || pEncodedLights == nullptr)
    {
        return rawPower;
    }

    return std::max(1.0e-4f, ComputeColorLuminance(pEncodedLights[lightIndex].color));
}

struct LightGridChunkHashInfo
{
    uint32_t chunkCount = 0u;
    uint32_t staticGeneration = 0u;
    const uint32_t *pMasks = nullptr;
};

uint64_t ComputeLightGridContentHash(bool enabled, const float snapOrigin[3],
                                     const ShLightGridSource *pSources,
                                     const ShLightGridObb *pObbs, uint32_t count,
                                     const LightGridChunkHashInfo &chunkInfo)
{
    uint64_t hash = 14695981039346656037ull;
    const uint32_t enabledFlag = enabled ? 1u : 0u;
    hash = Fnv1aMixPod(hash, enabledFlag);
    if (!enabled)
    {
        return hash;
    }

    hash = Fnv1aMixBytes(hash, snapOrigin, sizeof(float) * 3u);
    hash = Fnv1aMixPod(hash, count);
    hash = Fnv1aMixPod(hash, chunkInfo.chunkCount);
    if (chunkInfo.chunkCount > 0u)
    {
        hash = Fnv1aMixPod(hash, chunkInfo.staticGeneration);
    }
    for (uint32_t i = 0; i < count; i++)
    {
        hash = Fnv1aMixBytes(hash, pSources[i].originReach, sizeof(pSources[i].originReach));
        hash = Fnv1aMixPod(hash, pSources[i].radius);
        hash = Fnv1aMixPod(hash, qray::QuantizePowerForGridHash(pSources[i].power));
        hash = Fnv1aMixPod(hash, pSources[i].lightIndex);
        hash = Fnv1aMixPod(hash, pSources[i].pad);
        if (pObbs != nullptr)
        {
            hash = Fnv1aMixPod(hash, pObbs[i]);
        }
    }
    if (chunkInfo.pMasks != nullptr && count > 0u)
    {
        hash = Fnv1aMixBytes(hash, chunkInfo.pMasks,
                             size_t(count) * qray::kVisibilityChunkMaskWords * sizeof(uint32_t));
    }
    return hash;
}

void FillLightGridHeaderWords(uint32_t *pHeader, const float snapOrigin[3], uint32_t gridSeed,
                              uint32_t chunkCount, QrLightGridStats &stats)
{
    memset(pHeader, 0, sizeof(uint32_t) * Q2_LIGHT_GRID_HEADER_WORDS);

    for (uint32_t cascade = 0; cascade < Q2_LIGHT_GRID_CASCADES; cascade++)
    {
        const float cell = qray::LightGrid::kBaseCell * float(1u << cascade);
        const float bounds = cell * float(qray::LightGrid::kDim);
        stats.cellSize[cascade] = cell;
        for (int axis = 0; axis < 3; axis++)
        {
            const float origin = snapOrigin[axis] - bounds * 0.5f;
            stats.origin[cascade].data[axis] = origin;
            memcpy(&pHeader[2 + cascade * 3 + axis], &origin, sizeof(origin));
        }
        memcpy(&pHeader[2 + Q2_LIGHT_GRID_CASCADES * 3 + cascade], &cell, sizeof(cell));
    }

    pHeader[0] = stats.enabled;
    pHeader[1] = Q2_LIGHT_GRID_CASCADES;
    pHeader[34] = stats.sources;
    pHeader[35] = gridSeed;
    pHeader[36] = chunkCount;
}

void EncodeFinalizedGridEntry(const qray::LightGridSource &source, uint32_t lightIndex,
                              const float snapOrigin[3], uint32_t dirBits,
                              qray::ShLightGridSource &outSrc)
{
    const uint32_t cascadeMask = ComputeLightGridCascadeMask(source, snapOrigin);

    outSrc.originReach[0] = source.origin[0];
    outSrc.originReach[1] = source.origin[1];
    outSrc.originReach[2] = source.origin[2];
    outSrc.originReach[3] = source.reach;
    outSrc.radius = source.radius;
    outSrc.power = source.power;
    outSrc.lightIndex = lightIndex;
    outSrc.pad = (cascadeMask & 0xFFu) | dirBits;
}

struct DtalMemberSlice
{
    const ShDtalMember *pMembers = nullptr;
    uint32_t base = 0u;
    uint32_t count = 0u;
    uint32_t total = 0u;
};

bool IsDtalMemberSliceValid(uint32_t lightType, const DtalMemberSlice &slice) noexcept
{
    if (lightType != LIGHT_TYPE_DTAL_GROUP)
    {
        return true;
    }
    return slice.pMembers != nullptr && slice.count > 0u &&
           slice.base <= slice.total && slice.count <= slice.total - slice.base;
}

void BuildCoplanarDtalLightGridObb(const ShLightEncoded &encoded,
                                   const LightGridSource &source,
                                   const DtalMemberSlice &slice,
                                   LightGridObb &outObb,
                                   uint32_t &outDirBits)
{
    float axisZ[3] = {};
    if (!TryNormalizeFloat3(encoded.data_7, axisZ) ||
        !IsDtalGroupCoplanar(encoded, source.origin, axisZ, slice.pMembers, slice.total))
    {
        return;
    }

    outDirBits = PackGridDirectionalBits(axisZ, SafePositiveFloat(encoded.coneCosOuter));
    float axisX[3] = {};
    float axisY[3] = {};
    BuildPlaneOrthonormalBasis(slice.pMembers[slice.base].A, axisZ, axisX, axisY);

    float minLocal[3] = { 1e30f, 1e30f, 1e30f };
    float maxLocal[3] = { -1e30f, -1e30f, -1e30f };
    for (uint32_t m = 0u; m < slice.count; m++)
    {
        const ShDtalMember &member = slice.pMembers[slice.base + m];
        const int vc = std::clamp(static_cast<int>(std::lround(member.numVerts)), 0,
                                  MAX_TEXTURED_AREA_LIGHT_VERTS);
        for (int v = 0; v < vc; v++)
        {
            const float u = member.uv[v][0];
            const float w = member.uv[v][1];
            const float rel[3] = {
                member.C[0] + member.A[0] * u + member.B[0] * w - source.origin[0],
                member.C[1] + member.A[1] * u + member.B[1] * w - source.origin[1],
                member.C[2] + member.A[2] * u + member.B[2] * w - source.origin[2],
            };
            ExpandBoundsWithPoint(rel, axisX, axisY, axisZ, minLocal, maxLocal);
        }
    }

    const float reach = SafePositiveFloat(source.reach);
    const float margin = LightGrid::kInfluenceMargin;
    const float lateralGrow = reach * ComputeConeSinOuter(encoded.coneCosOuter) + margin;
    const float planeSlack = 0.08f + 0.02f * (reach + SafePositiveFloat(source.radius));
    minLocal[0] -= lateralGrow;
    maxLocal[0] += lateralGrow;
    minLocal[1] -= lateralGrow;
    maxLocal[1] += lateralGrow;
    minLocal[2] -= planeSlack;
    maxLocal[2] += reach + margin;
    FinalizePlanarObbFromSpan(source.origin, axisX, axisY, axisZ, minLocal, maxLocal, outObb);
}

} // namespace

bool qray::LightManager::TryLookupCachedLightGridGeomLocked(const ShLightEncoded &encoded,
                                                            const LightGridSource &source,
                                                            const uint32_t dtalRange[2],
                                                            LightGridObb &outObb,
                                                            uint32_t &outDirBits) const
{
    auto it = cachedLightGridGeom.find(source.uid);
    if (it == cachedLightGridGeom.end())
    {
        return false;
    }

    const CachedLightGridGeom &c = it->second;
    if (c.lightType != encoded.lightType || c.memberBase != dtalRange[0] ||
        c.memberCount != dtalRange[1] || c.reach != source.reach ||
        c.radius != source.radius || c.coneCosOuter != encoded.coneCosOuter)
    {
        return false;
    }
    if (!FloatWordsBitEqual(c.origin, source.origin, 3u) ||
        !LightEncodedDataBitEqual(c.data, encoded))
    {
        return false;
    }
    outObb = c.obb;
    outDirBits = c.dirBits;
    return true;
}

void qray::LightManager::ResolveCachedLightGridGeomLocked(const ShLightEncoded &encoded,
                                                          const LightGridSource &source,
                                                          const ShDtalMember *pDtalMembers,
                                                          uint32_t dtalCount,
                                                          LightGridObb &outObb,
                                                          uint32_t &outDirBits)
{
    outObb = {};
    outDirBits = 0u;

    if (encoded.lightType == LIGHT_TYPE_SPHERE || encoded.lightType == LIGHT_TYPE_DIRECTIONAL)
    {
        return;
    }

    DtalMemberSlice slice{ pDtalMembers, 0u, 0u, dtalCount };
    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        memcpy(&slice.base, &encoded.data_0[0], sizeof(uint32_t));
        memcpy(&slice.count, &encoded.data_0[1], sizeof(uint32_t));
    }

    const bool dtalValid = IsDtalMemberSliceValid(encoded.lightType, slice);
    const uint32_t dtalRange[2] = { slice.base, slice.count };
    if (dtalValid && TryLookupCachedLightGridGeomLocked(encoded, source, dtalRange, outObb, outDirBits))
    {
        return;
    }

    if (encoded.lightType == LIGHT_TYPE_DTAL_GROUP)
    {
        if (dtalValid)
        {
            BuildCoplanarDtalLightGridObb(encoded, source, slice, outObb, outDirBits);
        }
    }
    else
    {
        outObb = BuildLightGridSourceObb(encoded, source, pDtalMembers, dtalCount);
        outDirBits = ComputeLightGridDirectionalBits(encoded, source.origin, pDtalMembers, dtalCount);
    }

    if (dtalValid)
    {
        if (cachedLightGridGeom.size() > LIGHT_ARRAY_ENTRY_COUNT * 2u)
        {
            cachedLightGridGeom.clear();
        }
        CachedLightGridGeom entry;
        entry.lightType = encoded.lightType;
        entry.memberBase = slice.base;
        entry.memberCount = slice.count;
        std::memcpy(entry.origin, source.origin, sizeof(entry.origin));
        entry.reach = source.reach;
        entry.radius = source.radius;
        entry.coneCosOuter = encoded.coneCosOuter;
        std::memcpy(entry.data, encoded.data_0, sizeof(entry.data));
        entry.dirBits = outDirBits;
        entry.obb = outObb;
        cachedLightGridGeom[source.uid] = entry;
    }
}

uint32_t qray::LightManager::GetLastCulledGridLightCount() const
{
    return lastCulledGridLightCount;
}

qray::VisibilityMask512 qray::LightManager::ResolveCachedLightChunkMaskLocked(
    const VisibilityChunkSnapshot &snapshot,
    const LightGridSource &source,
    bool isGlobal)
{
    constexpr float kCacheEpsilon = 0.05f;
    const auto it = cachedLightChunkMasks.find(source.uid);
    if (it != cachedLightChunkMasks.end())
    {
        const CachedLightChunkMask &c = it->second;
        const bool sameOrigin =
            std::fabs(c.origin[0] - source.origin[0]) <= kCacheEpsilon &&
            std::fabs(c.origin[1] - source.origin[1]) <= kCacheEpsilon &&
            std::fabs(c.origin[2] - source.origin[2]) <= kCacheEpsilon;
        const bool sameReach = std::fabs(c.reach - source.reach) <= kCacheEpsilon;
        if (c.staticGeneration == snapshot.staticGeneration &&
            c.isGlobal == isGlobal &&
            sameOrigin &&
            sameReach)
        {
            return c.mask;
        }
    }

    const VisibilityMask512 mask =
        ComputeLightChunkReachMask(snapshot, source.origin, source.reach, isGlobal);
    if (cachedLightChunkMasks.size() > LIGHT_ARRAY_ENTRY_COUNT * 2u)
    {
        cachedLightChunkMasks.clear();
    }
    CachedLightChunkMask entry = {};
    entry.staticGeneration = snapshot.staticGeneration;
    std::memcpy(entry.origin, source.origin, sizeof(entry.origin));
    entry.reach = source.reach;
    entry.isGlobal = isGlobal;
    entry.mask = mask;
    cachedLightChunkMasks[source.uid] = entry;
    return mask;
}

namespace
{

bool IsViewNearStaticChunks(const qray::VisibilityChunkSnapshot &snapshot,
                            const float viewOrigin[3]) noexcept
{
    if (viewOrigin == nullptr || snapshot.chunks == nullptr || snapshot.chunkCount == 0u)
    {
        return false;
    }
    constexpr float kMaxViewToStaticChunkDistSq = 16.0f; // 4.0 m
    const uint32_t count = std::min(snapshot.chunkCount, qray::kMaxVisibilityChunks);
    for (uint32_t c = 0u; c < count; ++c)
    {
        bool dummyInExpanded = false;
        if (qray::light_chunk_detail::PointAabbDistSqAndHome(
                viewOrigin, snapshot.chunks[c], qray::kLightChunkPadMeters, dummyInExpanded) <=
            kMaxViewToStaticChunkDistSq)
        {
            return true;
        }
    }
    return false;
}

} // namespace

uint32_t qray::LightManager::UpdateChunkAabbStagingLocked(uint32_t frameIndex,
                                                          bool chunkCullActive,
                                                          const VisibilityChunkSnapshot *pVisibilityChunks)
{
    if (!chunkCullActive || pVisibilityChunks == nullptr || pVisibilityChunks->chunks == nullptr)
    {
        publishedChunkCount[frameIndex] = 0u;
        pendingChunkAabbValid[frameIndex] = false;
        gridChunkAabbsCopyPending[frameIndex] = false;
        return 0u;
    }

    const uint32_t chunkCount = std::min(pVisibilityChunks->chunkCount, kMaxVisibilityChunks);
    const uint32_t staticGen = pVisibilityChunks->staticGeneration;
    const bool slotNeedsWrite =
        !chunkAabbGenerationValid[frameIndex] ||
        uploadedChunkAabbGeneration[frameIndex] != staticGen ||
        uploadedChunkAabbCount[frameIndex] != chunkCount;
    if (slotNeedsWrite)
    {
        auto *pDstAabbs = static_cast<ShVisibilityChunkAabb *>(lightGridChunkAabbs->GetMapped(frameIndex));
        for (uint32_t c = 0u; c < chunkCount; ++c)
        {
            const VisibilityChunkDesc &src = pVisibilityChunks->chunks[c];
            pDstAabbs[c].aabbMinPad[0] = src.aabbMin[0];
            pDstAabbs[c].aabbMinPad[1] = src.aabbMin[1];
            pDstAabbs[c].aabbMinPad[2] = src.aabbMin[2];
            pDstAabbs[c].aabbMinPad[3] = 0.0f;
            pDstAabbs[c].aabbMaxPad[0] = src.aabbMax[0];
            pDstAabbs[c].aabbMaxPad[1] = src.aabbMax[1];
            pDstAabbs[c].aabbMaxPad[2] = src.aabbMax[2];
            pDstAabbs[c].aabbMaxPad[3] = 0.0f;
        }
        uploadedChunkAabbGeneration[frameIndex] = staticGen;
        uploadedChunkAabbCount[frameIndex] = chunkCount;
        chunkAabbGenerationValid[frameIndex] = true;
    }

    const bool deviceStale =
        !deviceChunkAabbGenerationValid ||
        deviceChunkAabbGeneration != staticGen ||
        deviceChunkAabbCount != chunkCount;
    publishedChunkCount[frameIndex] = chunkCount;
    pendingChunkAabbGeneration[frameIndex] = staticGen;
    pendingChunkAabbCount[frameIndex] = chunkCount;
    pendingChunkAabbValid[frameIndex] = true;
    gridChunkAabbsCopyPending[frameIndex] = slotNeedsWrite || deviceStale;
    return chunkCount;
}

namespace
{

struct GridReachConfig
{
    float luminanceWhitePoint;
    bool sdrLightingMode;
    bool overridesActive;
    const robin_hood::unordered_flat_map<uint64_t, float> &overrides;
};

void EncodeLightReachField(ShLightEncoded &enc, float reachTotal, bool allowDtalWrite)
{
    switch (enc.lightType)
    {
    case LIGHT_TYPE_DTAL_GROUP:
        if (allowDtalWrite)
        {
            enc.data_0[2] = reachTotal;
        }
        break;
    case LIGHT_TYPE_TEXTURED_AREA:
    {
        const bool isProj = enc.projector > 0.5f;
        enc.projector = isProj ? (1.0f + reachTotal) : -reachTotal;
        break;
    }
    case LIGHT_TYPE_SPHERE:
    case LIGHT_TYPE_SPOT:
        enc.data_1[3] = reachTotal;
        break;
    case LIGHT_TYPE_TRIANGLE:
        enc.data_3[0] = reachTotal;
        break;
    default:
        break;
    }
}

void ClearEncodedLightReaches(ShLightEncoded *pEncodedLights, uint32_t regLightCount, uint32_t dirLightCount)
{
    if (pEncodedLights == nullptr)
    {
        return;
    }
    const uint32_t end = std::min(GetLightArrayEnd(regLightCount, dirLightCount), kLightArrayMaxSize);
    for (uint32_t idx = LIGHT_ARRAY_REGULAR_LIGHTS_OFFSET; idx < end; ++idx)
    {
        ShLightEncoded &enc = pEncodedLights[idx];
        switch (enc.lightType)
        {
        case LIGHT_TYPE_SPHERE:
        case LIGHT_TYPE_SPOT:
            enc.data_1[3] = 0.0f;
            break;
        case LIGHT_TYPE_TRIANGLE:
            enc.data_3[0] = 0.0f;
            break;
        case LIGHT_TYPE_TEXTURED_AREA:
            enc.projector = (enc.projector > 0.5f) ? 1.0f : 0.0f;
            break;
        default:
            break;
        }
    }
}

void ApplyPlanarAutoReachAndSyncDtal(LightGridSource &source,
                                     bool autoPlanarReach,
                                     uint32_t lightIndex,
                                     ShLightEncoded *pEncodedLights,
                                     const GridReachConfig &cfg)
{
    source.power = ResolveGridSourcePower(source.power, lightIndex, pEncodedLights);
    if (autoPlanarReach)
    {
        source.reach = EstimatePlanarAreaLightReach(
            source.power, source.radius, cfg.luminanceWhitePoint, cfg.sdrLightingMode);
    }
    ApplyGridReachOverride(source, cfg.overridesActive, cfg.overrides);
    if (lightIndex < kLightArrayMaxSize && pEncodedLights != nullptr)
    {
        const bool hasOverride =
            cfg.overridesActive && cfg.overrides.find(source.uid) != cfg.overrides.end();
        const float rawTotal = source.reach + source.radius;
        const float reachTotal = std::isfinite(rawTotal) ? std::max(0.0f, rawTotal) : 0.0f;
        EncodeLightReachField(pEncodedLights[lightIndex], reachTotal, autoPlanarReach || hasOverride);
    }
}

} // namespace

struct qray::LightManager::LightGridBuildContext
{
    uint32_t frameIndex = 0u;
    uint32_t candidateCount = 0u;
    bool chunkCullActive = false;
    float snapOrigin[3] = {};
    float luminanceWhitePoint = 20.0f;
    bool sdrLightingMode = false;
    const VisibilityChunkSnapshot *pVisibilityChunks = nullptr;
    ShLightGridSource *pDst = nullptr;
    ShLightGridObb *pDstObbs = nullptr;
    uint32_t *pDstChunkMasks = nullptr;
};

uint32_t qray::LightManager::PopulateFinalizedGridSourcesLocked(const LightGridBuildContext &ctx)
{
    const uint32_t gen = BeginResolveCache(resolveCache, resolveCacheGeneration);
    ShLightEncoded *pEncodedLights =
        static_cast<ShLightEncoded *>(lightsBuffer->GetMapped(ctx.frameIndex));
    const ShDtalMember *pDtalMembers = dtalMembersCpu.empty() ? nullptr : dtalMembersCpu.data();
    const GridReachConfig reachCfg = {
        ctx.luminanceWhitePoint, ctx.sdrLightingMode, gridReachOverridesActive, gridReachOverrides,
    };

    uint32_t emittedCount = 0u;
    finalizedGridSources.reserve(ctx.candidateCount);
    currentDirtyGridSources.reserve(ctx.candidateCount);
    for (uint32_t i = 0; i < ctx.candidateCount; i++)
    {
        LightGridSource source = nativeGridSources[i];
        const bool autoPlanarReach =
            i < nativeGridAutoPlanarReach.size() && nativeGridAutoPlanarReach[i] != 0u;
        const uint32_t lightIndex = ResolveLightUid(ctx.frameIndex, source.uid, resolveCache.data(), gen);
        ApplyPlanarAutoReachAndSyncDtal(source, autoPlanarReach, lightIndex, pEncodedLights, reachCfg);
        currentDirtyGridSources.push_back(source);
        uint32_t *pMaskOut = ctx.pDstChunkMasks + size_t(emittedCount) * kVisibilityChunkMaskWords;
        const bool hasLightEntry = lightIndex < kLightArrayMaxSize && pEncodedLights != nullptr;
        if (ctx.chunkCullActive)
        {
            const bool isDirectional =
                hasLightEntry && pEncodedLights[lightIndex].lightType == LIGHT_TYPE_DIRECTIONAL;
            const bool isGlobal = isDirectional || source.reach >= kGlobalLightReachMeters;
            const VisibilityMask512 reachMask =
                ResolveCachedLightChunkMaskLocked(*ctx.pVisibilityChunks, source, isGlobal);
            if (!isGlobal && !reachMask.Intersects(ctx.pVisibilityChunks->activeMask))
            {
                lastCulledGridLightCount++;
                continue;
            }
            reachMask.ToUint32Words(pMaskOut);
        }
        else
        {
            std::fill_n(pMaskOut, kVisibilityChunkMaskWords, 0xFFFFFFFFu);
        }

        uint32_t dirBits = 0u;
        if (hasLightEntry)
        {
            ResolveCachedLightGridGeomLocked(pEncodedLights[lightIndex], source,
                                             pDtalMembers, dtalMemberCount,
                                             source.obb, dirBits);
        }
        finalizedGridSources.push_back(source);
        EncodeFinalizedGridEntry(source, lightIndex, ctx.snapOrigin, dirBits, ctx.pDst[emittedCount]);
        EncodeShLightGridObb(source.obb, ctx.pDstObbs[emittedCount]);
        emittedCount++;
    }
    return emittedCount;
}

void qray::LightManager::PublishFinalizedLightGridLocked(const LightGridBuildContext &ctx,
                                                         uint32_t emittedCount,
                                                         uint32_t frameId,
                                                         uint32_t chunkCount)
{
    lightGridStats = {};
    lightGridStats.cells = LightGrid::kCells;
    lightGridStats.cascades = LightGrid::kCascades;
    lightGridStats.enabled = finalizedGridEnabled ? 1u : 0u;
    lightGridStats.sources = emittedCount;

    uint32_t *pHeader = static_cast<uint32_t *>(lightGridHeader->GetMapped(ctx.frameIndex));
    const LightGridChunkHashInfo chunkHashInfo = {
        chunkCount,
        ctx.chunkCullActive ? ctx.pVisibilityChunks->staticGeneration : 0u,
        ctx.pDstChunkMasks,
    };
    const uint64_t contentHash = ComputeLightGridContentHash(
        finalizedGridEnabled, ctx.snapOrigin, ctx.pDst, ctx.pDstObbs, emittedCount, chunkHashInfo);
    const uint32_t gridSeed = finalizedGridEnabled ? ComputeLightGridFrameSeed(contentHash, frameId) : 0u;
    FillLightGridHeaderWords(pHeader, ctx.snapOrigin, gridSeed, chunkCount, lightGridStats);

    const bool contentChanged = !finalizedGridHashValid || finalizedGridHash != contentHash;
    if (contentChanged)
    {
        finalizedGridHash = contentHash;
        finalizedGridHashValid = true;
        lightGridOracleDirty = true;
    }

    const bool sourcesCopyNeeded = LightGridNeedsSourcesCopy(deviceGridHashValid, deviceGridHash, contentHash);
    const bool headerCopyNeeded = LightGridNeedsHeaderCopy(sourcesCopyNeeded, deviceGridSeedValid,
                                                           deviceGridSeed, gridSeed);
    if (contentChanged || sourcesCopyNeeded || headerCopyNeeded)
    {
        finalizedGridRevision++;
    }

    publishedGridSources[ctx.frameIndex] = emittedCount;
    gridSourcesCopyPending[ctx.frameIndex] = sourcesCopyNeeded;
    gridHeaderCopyPending[ctx.frameIndex] = headerCopyNeeded;
    pendingSlotGridHash[ctx.frameIndex] = contentHash;
    pendingSlotGridHashValid[ctx.frameIndex] = true;
    pendingSlotGridSeed[ctx.frameIndex] = gridSeed;
    pendingSlotGridSeedValid[ctx.frameIndex] = true;
}

void qray::LightManager::FinalizeLightGrid(uint32_t frameIndex,
                                           bool enabled,
                                           const float viewOrigin[3],
                                           uint32_t frameId,
                                           const VisibilityChunkSnapshot *pVisibilityChunks,
                                           float luminanceWhitePoint,
                                           bool sdrLightingMode)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    std::lock_guard<std::mutex> registryLock(registryMutex);

    FlushPrevToCurStagingLocked(frameIndex);

    if (lastGridEnabled)
    {
        std::swap(prevFinalizedGridSources, currentDirtyGridSources);
    }
    else
    {
        prevFinalizedGridSources.clear();
    }
    finalizedGridSources.clear();
    currentDirtyGridSources.clear();
    lastCulledGridLightCount = 0u;

    const uint32_t candidateCount = enabled
        ? std::min<uint32_t>(uint32_t(nativeGridSources.size()), Q2_LIGHT_GRID_SOURCE_CAPACITY)
        : 0u;
    const bool chunkCullActive = pVisibilityChunks != nullptr &&
                                 pVisibilityChunks->cullingActive &&
                                 pVisibilityChunks->chunkCount > 0u &&
                                 pVisibilityChunks->chunks != nullptr &&
                                 IsViewNearStaticChunks(*pVisibilityChunks, viewOrigin);
    const uint32_t chunkCount = UpdateChunkAabbStagingLocked(frameIndex, chunkCullActive, pVisibilityChunks);
    lastGridEnabled = enabled;

    LightGridBuildContext ctx = {};
    ctx.frameIndex = frameIndex;
    ctx.candidateCount = candidateCount;
    ctx.chunkCullActive = chunkCullActive;
    ctx.luminanceWhitePoint = luminanceWhitePoint;
    ctx.sdrLightingMode = sdrLightingMode;
    ctx.pVisibilityChunks = pVisibilityChunks;
    ctx.pDst = static_cast<ShLightGridSource *>(lightGridSources->GetMapped(frameIndex));
    ctx.pDstObbs = static_cast<ShLightGridObb *>(lightGridObbs->GetMapped(frameIndex));
    ctx.pDstChunkMasks = static_cast<uint32_t *>(lightGridSourceChunkMasks->GetMapped(frameIndex));
    ComputeGridSnapOrigin(viewOrigin, finalizedGridViewOrigin, ctx.snapOrigin);

    uint32_t emittedCount = 0u;
    if (candidateCount > 0u)
    {
        emittedCount = PopulateFinalizedGridSourcesLocked(ctx);
    }
    else if (!enabled)
    {
        ClearEncodedLightReaches(
            static_cast<ShLightEncoded *>(lightsBuffer->GetMapped(frameIndex)),
            regLightCount, dirLightCount);
    }

    finalizedGridEnabled = enabled && emittedCount > 0u;
    PublishFinalizedLightGridLocked(ctx, emittedCount, frameId, chunkCount);
    UpdateDirtyLightAabbs(frameId);
}

void qray::LightManager::ClearDirtyLightAabbs()
{
    activeDirtyLightAabbs.clear();
    currentDirtyGridSources.clear();
    prevFinalizedGridSources.clear();
    prevFinalizedGridSourcesValid = false;
    peakGridSources.clear();
}

uint32_t qray::LightManager::GetDirtyLightAabbs(DirtyLightAabb *outAabbs, uint32_t maxCount) const
{
    if (outAabbs == nullptr || maxCount == 0u)
    {
        return 0u;
    }

    const uint32_t count = std::min<uint32_t>(
        uint32_t(activeDirtyLightAabbs.size()), maxCount);
    for (uint32_t i = 0; i < count; i++)
    {
        std::copy_n(activeDirtyLightAabbs[i].min, 4, outAabbs[i].min);
        std::copy_n(activeDirtyLightAabbs[i].max, 4, outAabbs[i].max);
    }
    return count;
}

namespace
{

float EncodeDirtyAabbMode(uint32_t staleFrames, bool flushProbes)
{
    if (staleFrames > 0u)
    {
        return 2.0f;
    }
    return flushProbes ? 1.0f : 0.0f;
}

bool DirtyAabbOverlaps(const float entryMin[4], const float entryMax[4],
                       const float bmin[3], const float bmax[3], float pad)
{
    for (int k = 0; k < 3; k++)
    {
        if (entryMax[k] + pad < bmin[k] || entryMin[k] - pad > bmax[k])
        {
            return false;
        }
    }
    return true;
}

} // namespace

void qray::LightManager::AddOrMergeDirtyLightAabb(const float bmin[3], const float bmax[3],
                                                  uint32_t frameId, const DirtyLightDecision &dec,
                                                  float deltaPower, bool isPowerDrop)
{
    constexpr float kMergePad = 0.5f;
    const uint32_t frameTag = frameId + 1u;
    const float dropDelta = isPowerDrop ? deltaPower : 0.0f;

    for (ActiveDirtyLightAabb &entry : activeDirtyLightAabbs)
    {
        if (!DirtyAabbOverlaps(entry.min, entry.max, bmin, bmax, kMergePad))
        {
            continue;
        }
        for (int k = 0; k < 3; k++)
        {
            entry.min[k] = std::min(entry.min[k], bmin[k]);
            entry.max[k] = std::max(entry.max[k], bmax[k]);
        }
        entry.screenStaleFrames = std::max(entry.screenStaleFrames, dec.screenStaleFrames);
        entry.probeStaleFrames = std::max(entry.probeStaleFrames, dec.probeStaleFrames);
        entry.ttlFrames = std::max(entry.ttlFrames, dec.ttlFrames);
        if (dec.screenStaleFrames > 0u)
        {
            entry.postScreenStaleRestoreFrames = 0u;
        }
        if (entry.lastFrameId == frameId)
        {
            entry.sameFrameDeltaPower += dropDelta;
            if (entry.sameFrameDeltaPower >= kDirtyLightScreenStalePower)
            {
                const DirtyLightDecision promoted = ClassifyDirtyLightChange(
                    entry.sameFrameDeltaPower, entry.sameFrameDeltaPower, false, true);
                entry.screenStaleFrames = std::max(entry.screenStaleFrames, promoted.screenStaleFrames);
                entry.probeStaleFrames = std::max(entry.probeStaleFrames, promoted.probeStaleFrames);
                entry.ttlFrames = std::max(entry.ttlFrames, promoted.ttlFrames);
                if (promoted.screenStaleFrames > 0u)
                {
                    entry.postScreenStaleRestoreFrames = 0u;
                }
            }
        }
        else
        {
            entry.lastFrameId = frameId;
            entry.sameFrameDeltaPower = dropDelta;
        }
        entry.min[3] = EncodeDirtyAabbMode(entry.screenStaleFrames, entry.probeStaleFrames > 0u);
        entry.max[3] = std::bit_cast<float>(frameTag);
        return;
    }

    ActiveDirtyLightAabb created = {};
    for (int k = 0; k < 3; k++)
    {
        created.min[k] = bmin[k];
        created.max[k] = bmax[k];
    }
    created.screenStaleFrames = dec.screenStaleFrames;
    created.probeStaleFrames = dec.probeStaleFrames;
    created.ttlFrames = dec.ttlFrames;
    created.lastFrameId = frameId;
    created.sameFrameDeltaPower = dropDelta;
    created.min[3] = EncodeDirtyAabbMode(dec.screenStaleFrames, dec.probeStaleFrames > 0u);
    created.max[3] = std::bit_cast<float>(frameTag);

    if (activeDirtyLightAabbs.size() < kMaxActiveDirtyLightAabbs)
    {
        activeDirtyLightAabbs.push_back(created);
        return;
    }

    uint32_t bestIdx = 0u;
    for (uint32_t i = 1u; i < uint32_t(activeDirtyLightAabbs.size()); i++)
    {
        if (activeDirtyLightAabbs[i].ttlFrames < activeDirtyLightAabbs[bestIdx].ttlFrames)
        {
            bestIdx = i;
        }
    }
    activeDirtyLightAabbs[bestIdx] = created;
}

void qray::LightManager::AgeDirtyLightAabbs(uint32_t frameId)
{
    for (size_t i = activeDirtyLightAabbs.size(); i > 0; i--)
    {
        ActiveDirtyLightAabb &entry = activeDirtyLightAabbs[i - 1];
        if (entry.ttlFrames <= 1u)
        {
            activeDirtyLightAabbs.erase(activeDirtyLightAabbs.begin() + ptrdiff_t(i - 1));
            continue;
        }
        entry.ttlFrames--;
        const bool screenStaleEnded = (entry.screenStaleFrames == 1u);
        if (entry.screenStaleFrames > 0u)
        {
            entry.screenStaleFrames--;
        }
        if (screenStaleEnded)
        {
            entry.postScreenStaleRestoreFrames = 2u;
        }
        if (entry.postScreenStaleRestoreFrames > 0u)
        {
            entry.max[3] = std::bit_cast<float>(frameId + 1u);
            entry.postScreenStaleRestoreFrames--;
        }
        if (entry.probeStaleFrames > 0u)
        {
            entry.probeStaleFrames--;
        }
        entry.min[3] = EncodeDirtyAabbMode(entry.screenStaleFrames, entry.probeStaleFrames > 0u);
    }
}

void qray::LightManager::RecordDynamicLightDeltaAabb(const LightGridSource &cur, const LightGridSource &prev,
                                                     uint32_t frameId)
{
    PeakLightState &peak = peakGridSources[cur.uid];
    if (cur.power >= peak.peakPower)
    {
        peak.peakPower = cur.power;
        peak.peakReach = std::max(peak.peakReach, cur.reach);
    }
    peak.lifetimePeakPower = std::max(peak.lifetimePeakPower, std::max(cur.power, prev.power));
    const float dx = cur.origin[0] - prev.origin[0];
    const float dy = cur.origin[1] - prev.origin[1];
    const float dz = cur.origin[2] - prev.origin[2];
    const float distSq = dx * dx + dy * dy + dz * dz;
    const float loP = std::min(cur.power, prev.power);
    const float hiP = std::max(cur.power, prev.power);
    const bool gradualDrop = (cur.power < peak.peakPower * 0.30f) && (peak.peakPower > 0.05f);
    const bool powerJumped = (hiP > loP * 3.0f + 0.05f) || gradualDrop;
    if (distSq <= 0.15f * 0.15f && !powerJumped)
    {
        return;
    }

    const float effectivePower = powerJumped
        ? std::max({ hiP, peak.peakPower, peak.lifetimePeakPower })
        : std::max(cur.power, prev.power);
    const float deltaPower = powerJumped
        ? (gradualDrop ? std::fabs(peak.peakPower - cur.power) : std::fabs(cur.power - prev.power))
        : 0.0f;
    const bool isPowerDrop = powerJumped && (gradualDrop || cur.power < prev.power);
    const DirtyLightDecision dec =
        ClassifyDirtyLightChange(effectivePower, deltaPower, !powerJumped, isPowerDrop);
    if (dec.emit)
    {
        const float rCur = ComputeDirtyLightHalfExtent(cur.reach, cur.power, false);
        const float rPrev = std::max(ComputeDirtyLightHalfExtent(prev.reach, prev.power, isPowerDrop),
                                     ComputeDirtyLightHalfExtent(peak.peakReach, peak.peakPower, isPowerDrop));
        float bmin[3] = {};
        float bmax[3] = {};
        for (int k = 0; k < 3; k++)
        {
            bmin[k] = std::min(prev.origin[k] - rPrev, cur.origin[k] - rCur);
            bmax[k] = std::max(prev.origin[k] + rPrev, cur.origin[k] + rCur);
        }
        AddOrMergeDirtyLightAabb(bmin, bmax, frameId, dec, deltaPower, isPowerDrop);
    }
    if (powerJumped)
    {
        peak = { cur.power, cur.reach, peak.lifetimePeakPower };
    }
}

void qray::LightManager::UpdateDirtyLightAabbs(uint32_t frameId)
{
    AgeDirtyLightAabbs(frameId);

    if (!lastGridEnabled)
    {
        currentDirtyGridSources.clear();
        prevFinalizedGridSources.clear();
        prevFinalizedGridSourcesValid = false;
        peakGridSources.clear();
        return;
    }

    if (!prevFinalizedGridSourcesValid)
    {
        prevFinalizedGridSourcesValid = true;
        peakGridSources.clear();
        for (const LightGridSource &cur : currentDirtyGridSources)
        {
            peakGridSources[cur.uid] = { cur.power, cur.reach, cur.power };
        }
        return;
    }

    prevGridSourceTable.ResetForNextGeneration();
    const uint32_t prevCount = static_cast<uint32_t>(prevFinalizedGridSources.size());
    prevGridSourceMatched.assign(prevCount, 0u);
    for (uint32_t i = 0u; i < prevCount; i++)
    {
        const uint64_t uid = prevFinalizedGridSources[i].uid;
        if (!prevGridSourceTable.Contains(uid))
        {
            prevGridSourceTable.TryInsertOrAssign(uid, i, nullptr);
        }
    }

    for (const LightGridSource &cur : currentDirtyGridSources)
    {
        uint32_t prevIdx = 0u;
        if (!prevGridSourceTable.Find(cur.uid, &prevIdx))
        {
            const DirtyLightDecision dec = ClassifyDirtyLightChange(cur.power, cur.power, false, false);
            if (dec.emit)
            {
                const float rCur = ComputeDirtyLightHalfExtent(cur.reach, cur.power, false);
                const float bmin[3] = { cur.origin[0] - rCur, cur.origin[1] - rCur, cur.origin[2] - rCur };
                const float bmax[3] = { cur.origin[0] + rCur, cur.origin[1] + rCur, cur.origin[2] + rCur };
                AddOrMergeDirtyLightAabb(bmin, bmax, frameId, dec, cur.power, false);
            }
            peakGridSources[cur.uid] = { cur.power, cur.reach, cur.power };
            continue;
        }

        prevGridSourceMatched[prevIdx] = 1u;
        RecordDynamicLightDeltaAabb(cur, prevFinalizedGridSources[prevIdx], frameId);
    }

    for (uint32_t i = 0u; i < prevCount; i++)
    {
        if (prevGridSourceMatched[i] != 0u)
        {
            continue;
        }
        const LightGridSource &prev = prevFinalizedGridSources[i];
        auto peakIt = peakGridSources.find(prev.uid);
        const float peakReach = (peakIt != peakGridSources.end()) ? peakIt->second.peakReach : prev.reach;
        const float peakPower = (peakIt != peakGridSources.end()) ? peakIt->second.peakPower : prev.power;
        const float lifetimePeakPower =
            (peakIt != peakGridSources.end()) ? peakIt->second.lifetimePeakPower : prev.power;
        const float deltaPower = std::max(prev.power, peakPower);
        const float effectivePower = std::max(deltaPower, lifetimePeakPower);
        const DirtyLightDecision dec = ClassifyDirtyLightChange(effectivePower, deltaPower, false, true, true);
        if (dec.emit)
        {
            const float rPrev = std::max(ComputeDirtyLightHalfExtent(prev.reach, prev.power, true),
                                         ComputeDirtyLightHalfExtent(peakReach, peakPower, true));
            const float bmin[3] = { prev.origin[0] - rPrev, prev.origin[1] - rPrev, prev.origin[2] - rPrev };
            const float bmax[3] = { prev.origin[0] + rPrev, prev.origin[1] + rPrev, prev.origin[2] + rPrev };
            AddOrMergeDirtyLightAabb(bmin, bmax, frameId, dec, deltaPower, true);
        }
        if (peakIt != peakGridSources.end())
        {
            peakGridSources.erase(peakIt);
        }
    }

    prevFinalizedGridSourcesValid = true;
}

void qray::LightManager::EnsureLightGridOracle() const
{
    if (!lightGridOracleDirty)
    {
        return;
    }

    lightGridOracleDirty = false;
    if (!finalizedGridEnabled || finalizedGridSources.empty())
    {
        lightGridOracle.Reset();
        return;
    }

    lightGridOracle.Build(finalizedGridSources.data(), uint32_t(finalizedGridSources.size()),
                          finalizedGridViewOrigin);
    lightGridStats = lightGridOracle.GetStats();
}

void qray::LightManager::GetLightGridStats(QrLightGridStats *pStats) const
{
    if (pStats == nullptr)
    {
        return;
    }

    EnsureLightGridOracle();
    *pStats = lightGridStats;
}

void qray::LightManager::GetLightGridList(uint32_t cell, uint64_t *pUniqueIds, uint32_t maxCount,
                                          uint32_t *pCount) const
{
    EnsureLightGridOracle();
    lightGridOracle.GetCellList(cell, pUniqueIds, maxCount, pCount);
}

void qray::LightManager::GetLightGridTail(uint32_t cell, QrLightGridTailEntry *pEntries, float *pBeta,
                                          uint32_t maxCount, uint32_t *pCount) const
{
    EnsureLightGridOracle();
    lightGridOracle.GetCellTail(cell, pEntries, pBeta, maxCount, pCount);
}

void qray::LightManager::SetClusterSkyVisibility(const uint8_t *pBits, uint32_t numClusters)
{
    uint32_t words[CLUSTER_SKY_VIS_WORD_COUNT];
    memset(words, 0xFF, sizeof(words));

    if (pBits != nullptr)
    {
        const uint32_t count = std::min(numClusters, MAX_CLUSTERS);

        for (uint32_t cluster = 0; cluster < count; cluster++)
        {
            if ((pBits[cluster >> 3] & (1u << (cluster & 7u))) == 0)
            {
                words[cluster >> 5] &= ~(1u << (cluster & 31u));
            }
        }
    }

    {
        std::lock_guard<std::mutex> registryLock(registryMutex);
        for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
        {
            memcpy(clusterSkyVis->GetMapped(i), words, sizeof(words));
            clusterSkyVisCopyPending[i] = true;
        }
    }
}

void qray::LightManager::FillMatchPrev(uint32_t curFrameIndex, LightArrayIndex lightIndexInCurFrame,
                                       UniqueLightID uniqueID, uint32_t ordinal)
{
    const uint32_t prevFrameIndex = (curFrameIndex + 1) % MAX_FRAMES_IN_FLIGHT;

    uint32_t lightIndexInPrevFrame = 0;

    if (ordinal < registeredLightOrder[prevFrameIndex].size() &&
        registeredLightOrder[prevFrameIndex][ordinal] == uniqueID)
    {
        lightIndexInPrevFrame = registeredLightIndex[prevFrameIndex][ordinal];
    }
    else if (!FindRegisteredLight(prevFrameIndex, uniqueID, lightIndexInPrevFrame))
    {
        return;
    }

    prevToCurCpu[curFrameIndex][lightIndexInPrevFrame] = lightIndexInCurFrame.GetArrayIndex();
    prevToCurStagingDirty[curFrameIndex] = true;
}

uint32_t qray::LightManager::GetLightCount() const
{
    return regLightCount;
}

uint32_t qray::LightManager::GetLightCountPrev() const
{
    return regLightCount_Prev;
}

uint32_t qray::LightManager::DoesDirectionalLightExist() const
{
    return dirLightCount > 0 ? 1 : 0;
}

uint32_t qray::LightManager::GetLightIndexIgnoreFPVShadows(uint32_t frameIndex, uint64_t *pLightUniqueId) const
{
    if (pLightUniqueId == nullptr)
    {
        return LIGHT_INDEX_NONE;
    }

    uint32_t index = 0;
    if (!FindRegisteredLight(frameIndex, *pLightUniqueId, index))
    {
        return LIGHT_INDEX_NONE;
    }

    return index;
}

}

static_assert(qray::MAX_FRAMES_IN_FLIGHT == 2);
