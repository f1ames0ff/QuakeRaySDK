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
static_assert(sizeof(ShQ2LightTail) == 16, "the overflow tail entry is one 16-byte record");
static_assert(LightManager::DTAL_MEMBER_CAPACITY <= QR_DTAL_MAX_UPLOAD_MEMBERS, "renderer member capacity is part of the public budget");

static_assert(LightManager::LIGHT_STATS_CLUSTER_COUNT == Q2_MAX_CLUSTERS, "cluster count of the light statistics buffer");
static_assert(LightManager::LIGHT_STATS_SLOT_COUNT == Q2_LIGHT_LIST_STATS_BUFFERS, "slots of the light statistics buffer");

namespace
{
    bool g_arrayOverflowWarned;
    bool g_arrayOverflowed;

    VkDeviceSize GetLightStatsSlotSize()
    {
        return sizeof(uint32_t) * Q2_MAX_CLUSTERS * Q2_LIGHT_LIST_MAX_PER_CELL *
               Q2_LIGHT_LIST_STATS_SIDES * 2;
    }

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

        return light;
    }

    ShLightEncoded EncodeAsDtalGroup(const QrDtalGroupUploadInfo &info, uint32_t textureIndex)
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

        light.data_0[2] = (std::isfinite(info.reach) && info.reach > 0.0f) ? info.reach : 0.0f;
        light.data_1[0] = (std::isfinite(info.meanEmiss) && info.meanEmiss > 0.0f) ? info.meanEmiss : 0.0f;
        light.data_1[1] = (std::isfinite(info.area) && info.area > 0.0f) ? info.area : 0.0f;
        light.data_1[2] = (std::isfinite(info.estimatedPower) && info.estimatedPower > 0.0f) ? info.estimatedPower : 0.0f;
        light.data_1[3] = (std::isfinite(info.boundsRadius) && info.boundsRadius > 0.0f) ? info.boundsRadius : 0.0f;

        const bool projector = std::isfinite(info.projector) && info.projector > 0.5f;
        light.data_2[3] = projector ? 1.0f : 0.0f;
        light.data_7[3] = 0.0f;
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
        const float area = SafePositiveFloat(rawArea);
        const float effectiveArea =
            area > 0.0f ? area : std::max(static_cast<float>(kPi) * radius * radius, 1.0e-4f);
        const float meanEmiss = SafePositiveFloat(rawMeanEmiss);
        const float effectiveEmiss = meanEmiss > 0.0f ? meanEmiss : 1.0f;
        return ComputeColorLuminance(color) * effectiveArea * effectiveEmiss;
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
            EstimateNativeLightReach(power, radius),
            radius,
            power,
        };
    }

    LightGridSource MakeDtalGridSource(const QrDtalGroupUploadInfo &info)
    {
        const float radius = SafePositiveFloat(info.boundsRadius);
        const float metricPower =
            ComputeAreaLightGridPower(info.color.data, info.area, info.meanEmiss, radius);
        const float power = metricPower > 0.0f
                                ? metricPower
                                : std::max(SafePositiveFloat(info.estimatedPower), 1.0e-6f);
        const float reach = (std::isfinite(info.reach) && info.reach > 0.0f)
                                ? info.reach
                                : EstimateNativeLightReach(power, radius);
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
    }

    lightsBuffer = std::make_shared<AutoBuffer>(device, _allocator);
    lightsBuffer->Create(sizeof(ShLightEncoded) * kLightArrayMaxSize,
                         VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                             VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                         "Lights buffer");

    lightListOffsets = std::make_shared<AutoBuffer>(device, _allocator);
    lightListOffsets->Create(sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1),
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             "Q2 light list offsets");

    listAllocator = _allocator;
    listLightsCapacity = kStubClusterListWords;
    lightListLights = CreateClusterListBuffer(sizeof(uint32_t) * listLightsCapacity, "Q2 light list lights", nullptr);

    lightListTailOffsets = std::make_shared<AutoBuffer>(device, _allocator);
    lightListTailOffsets->Create(sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1 + Q2_MAX_CLUSTERS),
                                 VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                     VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                                 "Q2 light list tail offsets");

    tailEntriesCapacity = kStubClusterTailEntries;
    lightListTailEntries =
        CreateClusterListBuffer(sizeof(ShQ2LightTail) * tailEntriesCapacity, "Q2 light list tail entries", nullptr);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        memset(lightListOffsets->GetMapped(i), 0, sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1));
        memset(lightListTailOffsets->GetMapped(i), 0, sizeof(uint32_t) * (2 * Q2_MAX_CLUSTERS + 1));
    }
    lightListZeroClearPending = true;

    statsAllocator = _allocator;
    lightStatsStub.Init(_allocator, 256,
                        VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                            VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                        VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light stats stub");
    lightStatsFullAllocated = false;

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
                              "DTAL group members");

    CreateLightGridBuffers(_allocator);
}

qray::LightManager::~LightManager() = default;

void qray::LightManager::AddLightShaft(const LightShaft &shaft)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);

    if (lightShafts.size() < MAX_LIGHT_SHAFT_CANDIDATES)
    {
        lightShafts.push_back(shaft);
    }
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

    std::fill_n(static_cast<uint32_t *>(prevToCurIndex->GetMapped(frameIndex)),
                kLightArrayMaxSize, uint32_t(LIGHT_INDEX_NONE));

    ReleaseRetiredListBuffers();
}

void qray::LightManager::Reset()
{
    std::lock_guard<std::mutex> registryLock(registryMutex);
    lightShafts.clear();
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        registeredLightOrder[i].clear();
        registeredLightIndex[i].clear();

        memset(registry[i], 0, sizeof(registry[i]));
        registryGeneration[i] = 1;

        publishedListValid[i] = false;
        publishedListWords[i] = 0;
        publishedLightOrder[i].clear();
        publishedLightIndex[i].clear();
        publishedTailWords[i] = 0;
        publishedTailClusters[i] = 0;
        lightListCopyPending[i] = false;
        memset(lightListOffsets->GetMapped(i), 0, sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1));
        memset(lightListTailOffsets->GetMapped(i), 0, sizeof(uint32_t) * (2 * Q2_MAX_CLUSTERS + 1));

        memset(clusterSkyVis->GetMapped(i), 0xFF, sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT);
        clusterSkyVisCopyPending[i] = true;

        dtalMembersCopyPending[i] = false;

        std::fill_n(static_cast<uint32_t *>(prevToCurIndex->GetMapped(i)),
                    kLightArrayMaxSize, uint32_t(LIGHT_INDEX_NONE));
    }

    dtalMemberCount = 0;

    deviceListValid = false;
    deviceListWords = 0;
    lightListZeroClearPending = true;

    // A new map starts from the stub lists again; the grown ones are retired, not destroyed, since
    // frames in flight may still read them.
    if (listLightsCapacity != kStubClusterListWords)
    {
        retiredListBuffers.push_back({ lightListLights, MAX_FRAMES_IN_FLIGHT + 1u });
        listLightsCapacity = kStubClusterListWords;
        lightListLights = CreateClusterListBuffer(sizeof(uint32_t) * listLightsCapacity, "Q2 light list lights", nullptr);
    }
    if (tailEntriesCapacity != kStubClusterTailEntries)
    {
        retiredListBuffers.push_back({ lightListTailEntries, MAX_FRAMES_IN_FLIGHT + 1u });
        tailEntriesCapacity = kStubClusterTailEntries;
        lightListTailEntries = CreateClusterListBuffer(sizeof(ShQ2LightTail) * tailEntriesCapacity,
                                                       "Q2 light list tail entries", nullptr);
    }

    statsClusterTarget = 0u;
    memset(statsClusterCleared, 0, sizeof(statsClusterCleared));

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

bool qray::LightManager::DeviceHoldsPublishedList(uint32_t frameIndex) const
{
    return deviceListValid &&
           deviceListGeneration == publishedListGeneration[frameIndex] &&
           deviceListClusters == publishedListClusters[frameIndex] &&
           deviceListWords == publishedListWords[frameIndex] &&
           deviceTailWords == publishedTailWords[frameIndex] &&
           deviceTailClusters == publishedTailClusters[frameIndex] &&
           deviceLightOrder == publishedLightOrder[frameIndex] &&
           deviceLightIndex == publishedLightIndex[frameIndex];
}

void qray::LightManager::RecordDeviceListPublication(uint32_t frameIndex)
{
    deviceListValid = true;
    deviceListGeneration = publishedListGeneration[frameIndex];
    deviceListClusters = publishedListClusters[frameIndex];
    deviceListWords = publishedListWords[frameIndex];
    deviceTailWords = publishedTailWords[frameIndex];
    deviceTailClusters = publishedTailClusters[frameIndex];
    deviceLightOrder = publishedLightOrder[frameIndex];
    deviceLightIndex = publishedLightIndex[frameIndex];
}

bool qray::LightManager::AddLight(uint32_t frameIndex, uint64_t uniqueId,
                                  const ShLightEncoded &encodedLight)
{
    std::lock_guard<std::mutex> registryLock(registryMutex);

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

void qray::LightManager::AddLightWithGrid(uint32_t frameIndex, uint64_t uniqueId,
                                          const ShLightEncoded &encodedLight,
                                          const LightGridSource &gridSource)
{
    if (!AddLight(frameIndex, uniqueId, encodedLight))
    {
        return;
    }

    std::lock_guard<std::mutex> registryLock(registryMutex);
    nativeGridSources.push_back(gridSource);
}

static thread_local int activeDeferredSlot = -1;

bool qray::LightManager::TryDeferUpload(uint32_t frameIndex, DeferredUploadKind kind, const void *pPayload,
                                        size_t payloadSize, uint32_t textureIndex)
{
    if (activeDeferredSlot < 0)
    {
        return false;
    }

    std::vector<DeferredUpload> &queue = deferredUploads[activeDeferredSlot];

    if (queue.size() >= kDeferredUploadCapacity)
    {
        deferredUploadsDropped++;

        if (deferredUploadsDropped == 1)
        {
            fprintf(stderr, "qray: more than %u deferred light uploads in one slot; the extra lights are dropped\n",
                    kDeferredUploadCapacity);
        }

        return true;
    }

    DeferredUpload entry = {};
    entry.frameIndex = frameIndex;
    entry.kind = kind;
    entry.textureIndex = textureIndex;
    memcpy(&entry.payload, pPayload, payloadSize);
    queue.push_back(entry);

    return true;
}

void qray::LightManager::BeginDeferredUploads(uint32_t slot)
{
    assert(slot < kDeferredUploadSlots);
    activeDeferredSlot = int(slot);
}

void qray::LightManager::EndDeferredUploads()
{
    activeDeferredSlot = -1;
}

void qray::LightManager::FlushDeferredUploads()
{
    const int previous = activeDeferredSlot;
    activeDeferredSlot = -1;

    for (uint32_t slot = 0; slot < kDeferredUploadSlots; slot++)
    {
        std::vector<DeferredUpload> &queue = deferredUploads[slot];

        for (const DeferredUpload &entry : queue)
        {
            switch (entry.kind)
            {
            case kDeferredDirectional:
                AddDirectionalLight(entry.frameIndex, entry.payload.dir);
                break;

            case kDeferredSpherical:
                AddSphericalLight(entry.frameIndex, entry.payload.sph);
                break;

            case kDeferredPolygonal:
                AddPolygonalLight(entry.frameIndex, entry.payload.poly);
                break;

            case kDeferredTexturedArea:
                AddTexturedAreaLight(entry.frameIndex, entry.payload.area, entry.textureIndex);
                break;

            case kDeferredSpot:
                AddSpotlight(entry.frameIndex, entry.payload.spot);
                break;
            }
        }

        queue.clear();
    }

    activeDeferredSlot = previous;
}

void qray::LightManager::AddSphericalLight(uint32_t frameIndex, const QrSphericalLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, kDeferredSpherical, &info, sizeof(info), 0))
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
    if (TryDeferUpload(frameIndex, kDeferredPolygonal, &info, sizeof(info), 0))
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
    if (TryDeferUpload(frameIndex, kDeferredTexturedArea, &info, sizeof(info), textureIndex))
    {
        return;
    }

    if (IsColorTooDim(info.color.data))
    {
        return;
    }

    AddLightWithGrid(frameIndex, info.uniqueID, EncodeAsTexturedAreaLight(info, textureIndex),
                     MakeTexturedAreaGridSource(info));

    uint32_t areaLightIndex = 0;
    const bool areaLightRegistered = FindRegisteredLight(frameIndex, info.uniqueID, areaLightIndex);

    LightShaft shaft = {};
    if (TryBuildTexturedAreaLightShaft(info, textureIndex, areaLightRegistered, areaLightIndex, shaft))
    {
        AddLightShaft(shaft);
    }
}

void qray::LightManager::AddDtalGroupLightShafts(const QrDtalGroupUploadInfo &info,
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
            AddLightShaft(shaft);
        }
    }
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

    uint32_t published = 0;
    bool     invalid = false;

    for (uint32_t i = 0; i < batch.groupCount; i++)
    {
        const QrDtalGroupUploadInfo &info = batch.pGroups[i];

        if (info.memberCount == 0 || info.memberBase > batch.memberCount ||
            info.memberCount > batch.memberCount - info.memberBase)
        {
            fprintf(stderr, "qray: DTAL group %u has an invalid member range - skipped\n", i);
            invalid = true;
            continue;
        }

        if (IsColorTooDim(info.color.data))
        {
            continue;
        }

        const ShLightEncoded encoded = EncodeAsDtalGroup(info, pTextureIndices[i]);
        AddLightWithGrid(frameIndex, info.uniqueID, encoded, MakeDtalGridSource(info));
        published++;
        AddDtalGroupLightShafts(info, batch.pMembers, pTextureIndices[i]);
    }

    if (published == 0 && invalid)
    {
        return false;
    }

    for (uint32_t f = 0; f < MAX_FRAMES_IN_FLIGHT; f++)
    {
        auto *pDst = static_cast<ShDtalMember *>(dtalMembersBuffer->GetMapped(f));
        memcpy(pDst, batch.pMembers, sizeof(ShDtalMember) * batch.memberCount);
        dtalMembersCopyPending[f] = true;
    }

    dtalMemberCount = batch.memberCount;

    return true;
}

void qray::LightManager::AddSpotlight(uint32_t frameIndex, const QrSpotLightUploadInfo &info)
{
    if (TryDeferUpload(frameIndex, kDeferredSpot, &info, sizeof(info), 0))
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
    if (TryDeferUpload(frameIndex, kDeferredDirectional, &info, sizeof(info), 0))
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
        lightListOffsets->GetDeviceLocal(),
        lightListLights->GetDeviceLocal(),
        lightStatsFullAllocated ? lightStats.GetBuffer() : lightStatsStub.GetBuffer(),
        clusterSkyVis->GetDeviceLocal(),
        dtalMembersBuffer->GetDeviceLocal(),
        lightListTailOffsets->GetDeviceLocal(),
        lightListTailEntries->GetDeviceLocal(),
        lightGridOffsets.GetBuffer(),
        lightGridIds.GetBuffer(),
        lightGridHeader->GetDeviceLocal(),
        lightGridSources->GetDeviceLocal(),
        lightGridObbs->GetDeviceLocal(),
        lightGridCounts.GetBuffer(),
        lightGridTail.GetBuffer(),
        lightListLights->GetSize(),
        lightListTailEntries->GetSize(),
        lightGridIds.GetSize(),
    };
}

qray::LightManager::FrameCopies qray::LightManager::GetFrameCopies(uint32_t frame) const
{
    assert(frame < MAX_FRAMES_IN_FLIGHT);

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

    if (lightListCopyPending[frame])
    {
        copies.listOffsets =
        {
            lightListOffsets->GetStaging(frame),
            sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1),
        };
        copies.listLights =
        {
            lightListLights->GetStaging(frame),
            sizeof(uint32_t) * publishedListWords[frame],
            lightListLights->GetSize(),
        };
        copies.tailOffsets =
        {
            lightListTailOffsets->GetStaging(frame),
            sizeof(uint32_t) * (2 * Q2_MAX_CLUSTERS + 1),
        };
        copies.tailEntries =
        {
            lightListTailEntries->GetStaging(frame),
            sizeof(ShQ2LightTail) * publishedTailWords[frame],
            lightListTailEntries->GetSize(),
        };
    }
    else if (lightListZeroClearPending)
    {
        // Zero the offset tables once on startup/reset so any cluster-list fallback sees 0 lights
        // per cluster without reading past the small stub list buffers.
        copies.listOffsets =
        {
            lightListOffsets->GetStaging(frame),
            sizeof(uint32_t) * (Q2_MAX_CLUSTERS + 1),
        };
        copies.tailOffsets =
        {
            lightListTailOffsets->GetStaging(frame),
            sizeof(uint32_t) * (2 * Q2_MAX_CLUSTERS + 1),
        };
    }

    if (clusterSkyVisCopyPending[frame])
    {
        copies.clusterSkyVis =
        {
            clusterSkyVis->GetStaging(frame),
            sizeof(uint32_t) * CLUSTER_SKY_VIS_WORD_COUNT,
        };
    }

    if (dtalMembersCopyPending[frame] && dtalMemberCount > 0)
    {
        copies.dtalMembers =
        {
            dtalMembersBuffer->GetStaging(frame),
            sizeof(ShDtalMember) * dtalMemberCount,
        };
    }

    FillGridFrameCopies(frame, copies);
    return copies;
}

void qray::LightManager::ConsumeFrameCopies(uint32_t frame)
{
    assert(frame < MAX_FRAMES_IN_FLIGHT);

    if (lightListCopyPending[frame])
    {
        RecordDeviceListPublication(frame);
        lightListCopyPending[frame] = false;
        lightListZeroClearPending = false;
    }
    else if (lightListZeroClearPending)
    {
        lightListZeroClearPending = false;
    }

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

    clusterSkyVisCopyPending[frame] = false;
    dtalMembersCopyPending[frame] = false;
}

uint32_t qray::LightManager::GetLightStatsClusterTarget() const
{
    return std::min(statsClusterTarget, LIGHT_STATS_CLUSTER_COUNT);
}

VkDeviceSize qray::LightManager::GetLightStatsClusterSize() const
{
    return GetLightStatsSlotSize() / LIGHT_STATS_CLUSTER_COUNT;
}

void qray::LightManager::EnsureLightStatsAllocated(bool needed)
{
    if (!needed || lightStatsFullAllocated || statsAllocator == nullptr)
    {
        return;
    }

    lightStats.Init(statsAllocator, GetLightStatsSlotSize() * LIGHT_STATS_SLOT_COUNT,
                    VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_DST_BIT |
                        VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                    VK_MEMORY_PROPERTY_DEVICE_LOCAL_BIT, "Q2 light stats");
    lightStatsFullAllocated = true;
    memset(statsClusterCleared, 0, sizeof(statsClusterCleared));
}

std::shared_ptr<qray::AutoBuffer> qray::LightManager::CreateClusterListBuffer(VkDeviceSize byteSize,
                                                                              const char *debugName,
                                                                              AutoBuffer *pPrevious)
{
    auto buffer = std::make_shared<AutoBuffer>(device, listAllocator);
    buffer->Create(byteSize,
                   VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                       VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                   debugName);

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        void *pDst = buffer->GetMapped(i);
        if (pPrevious != nullptr)
        {
            /* A slot whose publication is still waiting for its copy (lightListCopyPending) or that
               a later "same as published" frame re-copies keeps its staged words. */
            const VkDeviceSize keep = std::min(byteSize, pPrevious->GetSize());
            memcpy(pDst, pPrevious->GetMapped(i), size_t(keep));
            memset(static_cast<uint8_t *>(pDst) + keep, 0, size_t(byteSize - keep));
        }
        else
        {
            memset(pDst, 0, size_t(byteSize));
        }
    }

    return buffer;
}

void qray::LightManager::EnsureClusterListCapacity(uint32_t listWords, uint32_t tailEntries)
{
    const uint32_t newListCapacity = GrowClusterListCapacity(
        listLightsCapacity, listWords, kMinClusterListWords, Q2_MAX_CLUSTERS * Q2_LIGHT_LIST_MAX_PER_CELL);
    const uint32_t newTailCapacity = GrowClusterListCapacity(
        tailEntriesCapacity, tailEntries, kMinClusterTailEntries, Q2_LIGHT_LIST_TAIL_CAPACITY);

    // The device copy of a replaced buffer is gone with it: the next publication of either slot
    // copies its full list again.
    if (newListCapacity != listLightsCapacity)
    {
        auto grown = CreateClusterListBuffer(sizeof(uint32_t) * newListCapacity, "Q2 light list lights",
                                             lightListLights.get());
        retiredListBuffers.push_back({ lightListLights, MAX_FRAMES_IN_FLIGHT + 1u });
        lightListLights = std::move(grown);
        listLightsCapacity = newListCapacity;
        deviceListValid = false;
    }

    if (newTailCapacity != tailEntriesCapacity)
    {
        auto grown = CreateClusterListBuffer(sizeof(ShQ2LightTail) * newTailCapacity,
                                             "Q2 light list tail entries", lightListTailEntries.get());
        retiredListBuffers.push_back({ lightListTailEntries, MAX_FRAMES_IN_FLIGHT + 1u });
        lightListTailEntries = std::move(grown);
        tailEntriesCapacity = newTailCapacity;
        deviceListValid = false;
    }
}

void qray::LightManager::ReleaseRetiredListBuffers()
{
    for (size_t i = 0; i < retiredListBuffers.size();)
    {
        if (--retiredListBuffers[i].framesLeft == 0u)
        {
            retiredListBuffers[i] = std::move(retiredListBuffers.back());
            retiredListBuffers.pop_back();
            continue;
        }
        i++;
    }
}

VkDeviceSize qray::LightManager::GetLightStatsByteSize() const
{
    return lightStatsFullAllocated ? lightStats.GetSize() : lightStatsStub.GetSize();
}

uint64_t qray::LightManager::GetBufferByteSizeOverride(uint32_t binding, const Buffers &buffers) const
{
    switch (binding)
    {
    case BINDING_LIGHT_SOURCES_Q2_LIGHT_STATS:
        return uint64_t(GetLightStatsByteSize());
    case BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_LIGHTS:
        return uint64_t(buffers.listLightsBytes);
    case BINDING_LIGHT_SOURCES_Q2_LIGHT_LIST_TAIL:
        return uint64_t(buffers.tailEntriesBytes);
    case BINDING_LIGHT_SOURCES_Q2_LIGHT_GRID_IDS:
        return uint64_t(buffers.gridIdsBytes);
    default:
        return 0u;
    }
}

bool qray::LightManager::HasPublishedClusterLists(uint32_t frameIndex) const
{
    if (deviceListValid && deviceListWords > 0u)
    {
        return true;
    }

    return frameIndex < MAX_FRAMES_IN_FLIGHT && publishedListValid[frameIndex] &&
           publishedListWords[frameIndex] > 0u;
}

VkDeviceSize qray::LightManager::GetClusterListDeviceBytes() const
{
    return lightListOffsets->GetSize() + lightListLights->GetSize() +
           lightListTailOffsets->GetSize() + lightListTailEntries->GetSize();
}

VkDeviceSize qray::LightManager::GetClusterListStagingBytes() const
{
    return GetClusterListDeviceBytes() * MAX_FRAMES_IN_FLIGHT;
}

VkDeviceSize qray::LightManager::GetLightGridIdsDeviceBytes() const
{
    return lightGridIds.GetSize();
}

const uint32_t *qray::LightManager::GetClusterStatsResets(uint32_t frameIndex, uint32_t &count, bool &clearHistory) const
{
    const std::vector<uint32_t> &resets = statsSlotResets[frameIndex];

    count = uint32_t(resets.size());
    clearHistory = statsHistoryCleared[frameIndex];

    return resets.empty() ? nullptr : resets.data();
}

bool qray::LightManager::PrepareClusterListPublication(uint32_t frameIndex, uint32_t numClusters,
                                                       const uint32_t *pOffsets, const uint64_t *pLightUniqueIds,
                                                       uint32_t totalLightCount, uint64_t listGeneration,
                                                       const ClusterLightTailRange &tails,
                                                       const uint32_t *pStatsSlotResets, uint32_t statsSlotResetCount,
                                                       bool clearStatsHistory)
{
    publishPending = false;

    statsSlotResets[frameIndex].clear();
    statsHistoryCleared[frameIndex] = false;

    numClusters = std::min(numClusters, uint32_t(Q2_MAX_CLUSTERS));
    statsClusterTarget = numClusters;

    const uint32_t lightWordCapacity = Q2_MAX_CLUSTERS * Q2_LIGHT_LIST_MAX_PER_CELL;
    const uint32_t listWordCount = std::min(totalLightCount, lightWordCapacity);

    const bool tailsProvided = tails.tailCount > 0 && tails.pOffsets != nullptr && tails.pUniqueIds != nullptr &&
                               tails.pProb != nullptr && tails.pMarginal != nullptr && tails.pAlias != nullptr &&
                               tails.pBeta != nullptr;
    uint32_t tailWordCount =
        tailsProvided ? std::min(tails.tailCount, uint32_t(Q2_LIGHT_LIST_TAIL_CAPACITY)) : 0;

    const uint32_t registeredCount = uint32_t(registeredLightOrder[frameIndex].size());
    const bool samePlaces =
        publishedLightIndex[frameIndex].size() == registeredCount &&
        (registeredCount == 0 ||
         memcmp(publishedLightIndex[frameIndex].data(), registeredLightIndex[frameIndex].data(),
                sizeof(uint32_t) * registeredCount) == 0);

    const bool sameGeneration = publishedListGeneration[frameIndex] == listGeneration;
    const bool sameClusters = publishedListClusters[frameIndex] == numClusters;
    const bool sameWords = publishedListWords[frameIndex] == listWordCount;
    const bool sameTailWords = publishedTailWords[frameIndex] == tailWordCount;
    const bool sameTailClusters = publishedTailClusters[frameIndex] == numClusters;
    const bool sameOrder = publishedLightOrder[frameIndex] == registeredLightOrder[frameIndex];

    const bool sameAsPublished =
        publishedListValid[frameIndex] && sameGeneration && sameClusters && sameWords &&
        sameTailWords && samePlaces && sameOrder;

    const bool deviceHoldsCurrent =
        deviceListValid && deviceListGeneration == listGeneration && deviceListClusters == numClusters &&
        deviceListWords == listWordCount && deviceTailWords == tailWordCount &&
        deviceTailClusters == numClusters && deviceLightOrder == registeredLightOrder[frameIndex] &&
        deviceLightIndex.size() == registeredCount &&
        (registeredCount == 0 ||
         memcmp(deviceLightIndex.data(), registeredLightIndex[frameIndex].data(),
                sizeof(uint32_t) * registeredCount) == 0);

    uint32_t staleMask = 0;

    if (!publishedListValid[frameIndex])
        staleMask |= QR_CLUSTER_PUB_STALE_VALID;
    if (!sameGeneration)
        staleMask |= QR_CLUSTER_PUB_STALE_GENERATION;
    if (!sameClusters)
        staleMask |= QR_CLUSTER_PUB_STALE_CLUSTERS;
    if (!sameWords)
        staleMask |= QR_CLUSTER_PUB_STALE_WORDS;
    if (!sameTailWords || !sameTailClusters)
        staleMask |= QR_CLUSTER_PUB_STALE_TAILS;
    if (!samePlaces)
        staleMask |= QR_CLUSTER_PUB_STALE_PLACES;
    if (!sameOrder)
        staleMask |= QR_CLUSTER_PUB_STALE_ORDER;

    if (deviceHoldsCurrent)
    {
        publicationMask = staleMask | QR_CLUSTER_PUB_SKIP_DEVICE;
        return false;
    }

    if (sameAsPublished)
    {
        publicationMask = staleMask | QR_CLUSTER_PUB_SKIP_SLOT;

        if (!DeviceHoldsPublishedList(frameIndex))
        {
            lightListCopyPending[frameIndex] = true;
        }
        return false;
    }

    publicationMask = staleMask | QR_CLUSTER_PUB_COPY;

    EnsureClusterListCapacity(listWordCount, tailWordCount);

    publishPending = true;
    publishFrameIndex = frameIndex;
    publishNumClusters = numClusters;
    publishWordCount = listWordCount;
    publishTailWordCount = tailWordCount;
    publishGeneration = listGeneration;
    publishLightUniqueIds = pLightUniqueIds;
    publishTails = tailsProvided ? tails : ClusterLightTailRange{};

    if (statsSlotResetCount > 0 && pStatsSlotResets != nullptr)
    {
        statsSlotResets[frameIndex].assign(pStatsSlotResets, pStatsSlotResets + statsSlotResetCount);
    }

    statsHistoryCleared[frameIndex] = clearStatsHistory;

    uint32_t *pDstOffsets = static_cast<uint32_t *>(lightListOffsets->GetMapped(frameIndex));

    for (uint32_t i = 0; i <= Q2_MAX_CLUSTERS; i++)
    {
        pDstOffsets[i] = 0;
    }

    for (uint32_t i = 0; i <= numClusters; i++)
    {
        pDstOffsets[i] = pOffsets[i];
    }

    uint32_t *pTailOffsets = static_cast<uint32_t *>(lightListTailOffsets->GetMapped(frameIndex));

    for (uint32_t i = 0; i < 2 * Q2_MAX_CLUSTERS + 1; i++)
    {
        pTailOffsets[i] = 0;
    }

    if (tailWordCount > 0)
    {
        for (uint32_t i = 0; i <= numClusters; i++)
        {
            pTailOffsets[i] = tails.pOffsets[i];
        }

        float *pTailBeta = reinterpret_cast<float *>(pTailOffsets + Q2_MAX_CLUSTERS + 1);

        for (uint32_t c = 0; c < numClusters; c++)
        {
            const float beta = tails.pBeta[c];

            pTailBeta[c] = (std::isfinite(beta) && beta > 0.0f) ? (beta > 1.0f ? 1.0f : beta) : 0.0f;
        }
    }

    return true;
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

void qray::LightManager::RunClusterListPublishSlice(uint32_t slice, uint32_t sliceCount)
{
    if (!publishPending || sliceCount == 0 || slice >= sliceCount || publishWordCount == 0)
    {
        return;
    }

    const uint32_t wordBegin = uint32_t((uint64_t(publishWordCount) * slice) / sliceCount);
    const uint32_t wordEnd = uint32_t((uint64_t(publishWordCount) * (slice + 1)) / sliceCount);

    uint32_t *pDstLights = static_cast<uint32_t *>(lightListLights->GetMapped(publishFrameIndex));

    std::vector<ResolveCacheEntry> fallbackCache;
    std::vector<ResolveCacheEntry> &cache = (slice < kMaxSliceCaches) ? sliceResolveCaches[slice] : fallbackCache;
    uint32_t localGeneration = 0;
    uint32_t &generation = (slice < kMaxSliceCaches) ? sliceResolveGenerations[slice] : localGeneration;
    const uint32_t gen = BeginResolveCache(cache, generation);

    for (uint32_t i = wordBegin; i < wordEnd; i++)
    {
        pDstLights[i] = ResolveLightUid(publishFrameIndex, publishLightUniqueIds[i], cache.data(), gen);
    }

    if (wordBegin < wordEnd)
    {
        const uint32_t probes[] = { wordBegin, wordEnd - 1 };

        for (uint32_t probe = 0; probe < 2; probe++)
        {
            const uint32_t word = probes[probe];
            const uint64_t uid = publishLightUniqueIds[word];
            uint32_t       expected = uint32_t(LIGHT_INDEX_NONE);

            if (uid != kLightUidHole)
            {
                uint32_t resolved = 0;
                expected = FindRegisteredLight(publishFrameIndex, uid, resolved) ? resolved : uint32_t(LIGHT_INDEX_NONE);
            }

            if (pDstLights[word] != expected)
            {
                fprintf(stderr, "qray: cluster list word %u resolved to %u, the serial resolve gives %u\n",
                        word, pDstLights[word], expected);
                assert(0);
            }
        }
    }
}

void qray::LightManager::CommitClusterListPublication()
{
    if (!publishPending)
    {
        return;
    }

    const uint32_t frameIndex = publishFrameIndex;
    uint32_t       tailWordCount = publishTailWordCount;

    ShQ2LightTail *pTailEntries = static_cast<ShQ2LightTail *>(lightListTailEntries->GetMapped(frameIndex));

    if (tailWordCount > 0)
    {
        const uint32_t gen = BeginResolveCache(resolveCache, resolveCacheGeneration);

        uint32_t unresolved = 0;

        for (uint32_t i = 0; i < tailWordCount; i++)
        {
            const uint32_t index = ResolveLightUid(frameIndex, publishTails.pUniqueIds[i], resolveCache.data(), gen);
            const bool     resolved = index != uint32_t(LIGHT_INDEX_NONE);

            pTailEntries[i].lightIndex = index;
            pTailEntries[i].aliasIndex = resolved ? publishTails.pAlias[i] : i;
            pTailEntries[i].prob = publishTails.pProb[i];
            pTailEntries[i].marginalProb = resolved ? publishTails.pMarginal[i] : 0.0f;

            if (!resolved)
            {
                unresolved++;
            }
        }

        if (unresolved > 0 && !warnedTailUnresolved)
        {
            /* An accepted overflow source without a renderer record is a coherence failure, and
               the entries that name it are dropped on their own: the rest of the frame's tail is
               published the way it is, instead of the whole table going empty for one light. */
            warnedTailUnresolved = true;

            fprintf(stderr, "qray: %u overflow tail sources have no renderer record - those entries are dropped\n",
                    unresolved);
        }
    }

    publishedListValid[frameIndex] = true;
    publishedListGeneration[frameIndex] = publishGeneration;
    publishedListClusters[frameIndex] = publishNumClusters;
    publishedListWords[frameIndex] = publishWordCount;
    publishedTailWords[frameIndex] = tailWordCount;
    publishedTailClusters[frameIndex] = publishNumClusters;
    publishedLightOrder[frameIndex] = registeredLightOrder[frameIndex];
    publishedLightIndex[frameIndex].assign(registeredLightIndex[frameIndex].begin(),
                                           registeredLightIndex[frameIndex].end());

    lightListCopyPending[frameIndex] = true;
    publishPending = false;
}

void qray::LightManager::CreateLightGridBuffers(const std::shared_ptr<MemoryAllocator> &allocator)
{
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
                            "Q2 light grid header");

    lightGridSources = std::make_shared<AutoBuffer>(device, allocator);
    lightGridSources->Create(sizeof(ShLightGridSource) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                             VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                                 VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                             "Q2 light grid sources");

    lightGridObbs = std::make_shared<AutoBuffer>(device, allocator);
    lightGridObbs->Create(sizeof(ShLightGridObb) * Q2_LIGHT_GRID_SOURCE_CAPACITY,
                          VK_BUFFER_USAGE_STORAGE_BUFFER_BIT | VK_BUFFER_USAGE_TRANSFER_SRC_BIT |
                              VK_BUFFER_USAGE_SHADER_DEVICE_ADDRESS_BIT,
                          "Q2 light grid OBBs");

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
        gridHeaderCopyPending[i] = true;
        gridSourcesCopyPending[i] = false;
        pendingSlotGridHash[i] = 0;
        pendingSlotGridHashValid[i] = false;
        pendingSlotGridSeed[i] = 0;
        pendingSlotGridSeedValid[i] = false;
        std::fill_n(static_cast<uint32_t *>(prevToCurIndex->GetMapped(i)),
                    kLightArrayMaxSize, uint32_t(LIGHT_INDEX_NONE));
    }
    deviceGridHash = 0;
    deviceGridHashValid = false;
    deviceGridSeed = 0;
    deviceGridSeedValid = false;
}

void qray::LightManager::BeginLightGridFrame()
{
    nativeGridSources.clear();
    gridReachOverrides.clear();
    gridReachOverridesActive = false;
}

void qray::LightManager::ResetLightGridState()
{
    nativeGridSources.clear();
    gridReachOverrides.clear();
    gridReachOverridesActive = false;
    finalizedGridSources.clear();
    prevFinalizedGridSources.clear();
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
    lightGridOracle.Reset();
    lightGridStats = {};
    lightGridOracleDirty = false;
    for (int i = 0; i < 3; i++)
    {
        finalizedGridViewOrigin[i] = 0.0f;
    }
    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        gridHeaderCopyPending[i] = false;
        gridSourcesCopyPending[i] = false;
        publishedGridSources[i] = 0;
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
    const int vertCount = std::clamp(static_cast<int>(std::lround(encoded.data_2[3])), 0,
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

void ApplyGridReachOverride(LightGridSource &source, bool active, const std::unordered_map<uint64_t, float> &overrides)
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

uint64_t ComputeLightGridContentHash(bool enabled, const float snapOrigin[3],
                                     const ShLightGridSource *pSources,
                                     const ShLightGridObb *pObbs, uint32_t count)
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
    for (uint32_t i = 0; i < count; i++)
    {
        hash = Fnv1aMixBytes(hash, pSources[i].originReach, sizeof(pSources[i].originReach));
        hash = Fnv1aMixPod(hash, pSources[i].radius);
        hash = Fnv1aMixPod(hash, pSources[i].power);
        hash = Fnv1aMixPod(hash, pSources[i].lightIndex);
        hash = Fnv1aMixPod(hash, pSources[i].pad);
        if (pObbs != nullptr)
        {
            hash = Fnv1aMixPod(hash, pObbs[i]);
        }
    }
    return hash;
}

void FillLightGridHeaderWords(uint32_t *pHeader, const float snapOrigin[3], uint32_t gridSeed,
                              QrLightGridStats &stats)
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
}

void EncodeFinalizedGridEntry(const qray::LightGridSource &source, uint32_t lightIndex,
                              const float snapOrigin[3], const qray::ShLightEncoded *pEncodedLights,
                              const qray::ShDtalMember *pDtalMembers, uint32_t dtalCount,
                              qray::ShLightGridSource &outSrc)
{
    const uint32_t cascadeMask = ComputeLightGridCascadeMask(source, snapOrigin);
    const uint32_t dirBits = (lightIndex < kLightArrayMaxSize && pEncodedLights != nullptr)
        ? ComputeLightGridDirectionalBits(pEncodedLights[lightIndex], source.origin, pDtalMembers, dtalCount)
        : 0u;

    outSrc.originReach[0] = source.origin[0];
    outSrc.originReach[1] = source.origin[1];
    outSrc.originReach[2] = source.origin[2];
    outSrc.originReach[3] = source.reach;
    outSrc.radius = source.radius;
    outSrc.power = source.power;
    outSrc.lightIndex = lightIndex;
    outSrc.pad = (cascadeMask & 0xFFu) | dirBits;
}

} // namespace

void qray::LightManager::FinalizeLightGrid(uint32_t frameIndex, bool enabled,
                                           const float viewOrigin[3], uint32_t frameId)
{
    assert(frameIndex < MAX_FRAMES_IN_FLIGHT);
    std::lock_guard<std::mutex> registryLock(registryMutex);

    uint32_t *pHeader = static_cast<uint32_t *>(lightGridHeader->GetMapped(frameIndex));

    finalizedGridSources.clear();
    const uint32_t count = enabled
        ? std::min<uint32_t>(uint32_t(nativeGridSources.size()), Q2_LIGHT_GRID_SOURCE_CAPACITY)
        : 0u;
    finalizedGridEnabled = enabled && count > 0u;
    lastGridEnabled = enabled;

    lightGridStats = {};
    lightGridStats.cells = LightGrid::kCells;
    lightGridStats.cascades = LightGrid::kCascades;
    lightGridStats.enabled = finalizedGridEnabled ? 1u : 0u;
    lightGridStats.sources = count;

    float snapOrigin[3] = {};
    ComputeGridSnapOrigin(viewOrigin, finalizedGridViewOrigin, snapOrigin);

    ShLightGridSource *pDst = static_cast<ShLightGridSource *>(lightGridSources->GetMapped(frameIndex));
    ShLightGridObb *pDstObbs = static_cast<ShLightGridObb *>(lightGridObbs->GetMapped(frameIndex));
    if (count > 0u)
    {
        const uint32_t gen = BeginResolveCache(resolveCache, resolveCacheGeneration);
        const ShLightEncoded *pEncodedLights =
            static_cast<const ShLightEncoded *>(lightsBuffer->GetMapped(frameIndex));
        const ShDtalMember *pDtalMembers =
            static_cast<const ShDtalMember *>(dtalMembersBuffer->GetMapped(frameIndex));

        finalizedGridSources.reserve(count);
        for (uint32_t i = 0; i < count; i++)
        {
            LightGridSource source = nativeGridSources[i];
            ApplyGridReachOverride(source, gridReachOverridesActive, gridReachOverrides);

            const uint32_t lightIndex = ResolveLightUid(frameIndex, source.uid, resolveCache.data(), gen);
            source.power = ResolveGridSourcePower(source.power, lightIndex, pEncodedLights);
            if (lightIndex < kLightArrayMaxSize && pEncodedLights != nullptr)
            {
                source.obb = BuildLightGridSourceObb(pEncodedLights[lightIndex], source,
                                                     pDtalMembers, dtalMemberCount);
            }
            finalizedGridSources.push_back(source);
            EncodeFinalizedGridEntry(source, lightIndex, snapOrigin, pEncodedLights, pDtalMembers,
                                     dtalMemberCount, pDst[i]);
            EncodeShLightGridObb(source.obb, pDstObbs[i]);
        }
    }

    const uint64_t contentHash =
        ComputeLightGridContentHash(finalizedGridEnabled, snapOrigin, pDst, pDstObbs, count);
    const uint32_t gridSeed = finalizedGridEnabled ? ComputeLightGridFrameSeed(contentHash, frameId) : 0u;
    FillLightGridHeaderWords(pHeader, snapOrigin, gridSeed, lightGridStats);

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

    publishedGridSources[frameIndex] = count;
    gridSourcesCopyPending[frameIndex] = sourcesCopyNeeded;
    gridHeaderCopyPending[frameIndex] = headerCopyNeeded;
    pendingSlotGridHash[frameIndex] = contentHash;
    pendingSlotGridHashValid[frameIndex] = true;
    pendingSlotGridSeed[frameIndex] = gridSeed;
    pendingSlotGridSeedValid[frameIndex] = true;

    UpdateDirtyLightAabbs(frameId);
}

void qray::LightManager::ClearDirtyLightAabbs()
{
    activeDirtyLightAabbs.clear();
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

float ComputeDirtyLightHalfExtent(float reach)
{
    return std::clamp(std::isfinite(reach) ? reach : 4.0f, 2.0f, 12.0f);
}

} // namespace

void qray::LightManager::AddOrMergeDirtyLightAabb(const float bmin[3], const float bmax[3],
                                                  uint32_t frameId, uint32_t screenStaleFrames,
                                                  bool probeStale, uint32_t ttlFrames)
{
    constexpr float kMergePad = 0.5f;
    const uint32_t frameTag = frameId + 1u;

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
        entry.screenStaleFrames = std::max(entry.screenStaleFrames, screenStaleFrames);
        entry.probeStale = entry.probeStale || probeStale;
        entry.ttlFrames = std::max(entry.ttlFrames, ttlFrames);
        entry.min[3] = EncodeDirtyAabbMode(entry.screenStaleFrames, entry.probeStale);
        entry.max[3] = std::bit_cast<float>(frameTag);
        return;
    }

    ActiveDirtyLightAabb created = {};
    for (int k = 0; k < 3; k++)
    {
        created.min[k] = bmin[k];
        created.max[k] = bmax[k];
    }
    created.screenStaleFrames = screenStaleFrames;
    created.probeStale = probeStale;
    created.ttlFrames = ttlFrames;
    created.min[3] = EncodeDirtyAabbMode(screenStaleFrames, probeStale);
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

void qray::LightManager::AgeDirtyLightAabbs()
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
        if (entry.screenStaleFrames > 0u)
        {
            entry.screenStaleFrames--;
        }
        entry.min[3] = EncodeDirtyAabbMode(entry.screenStaleFrames, entry.probeStale);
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

    const float rCur = ComputeDirtyLightHalfExtent(cur.reach);
    const float rPrev = std::max(ComputeDirtyLightHalfExtent(prev.reach),
                                 ComputeDirtyLightHalfExtent(peak.peakReach));
    float bmin[3] = {};
    float bmax[3] = {};
    for (int k = 0; k < 3; k++)
    {
        bmin[k] = std::min(prev.origin[k] - rPrev, cur.origin[k] - rCur);
        bmax[k] = std::max(prev.origin[k] + rPrev, cur.origin[k] + rCur);
    }
    if (powerJumped)
    {
        AddOrMergeDirtyLightAabb(bmin, bmax, frameId, 2u, true, kDirtyLightTtlFrames);
        peak = { cur.power, cur.reach };
    }
    else
    {
        AddOrMergeDirtyLightAabb(bmin, bmax, frameId, 1u, false, 4u);
    }
}

void qray::LightManager::UpdateDirtyLightAabbs(uint32_t frameId)
{
    AgeDirtyLightAabbs();

    if (!lastGridEnabled)
    {
        prevFinalizedGridSources.clear();
        prevFinalizedGridSourcesValid = false;
        peakGridSources.clear();
        return;
    }

    if (!prevFinalizedGridSourcesValid)
    {
        prevFinalizedGridSources = finalizedGridSources;
        prevFinalizedGridSourcesValid = true;
        peakGridSources.clear();
        for (const LightGridSource &cur : finalizedGridSources)
        {
            peakGridSources[cur.uid] = { cur.power, cur.reach };
        }
        return;
    }

    struct PrevEntry
    {
        LightGridSource src;
        bool            matched;
    };
    std::unordered_map<uint64_t, PrevEntry> prevMap;
    prevMap.reserve(prevFinalizedGridSources.size() + 8u);
    for (const LightGridSource &src : prevFinalizedGridSources)
    {
        prevMap.emplace(src.uid, PrevEntry{ src, false });
    }

    for (const LightGridSource &cur : finalizedGridSources)
    {
        auto it = prevMap.find(cur.uid);
        if (it == prevMap.end())
        {
            const float rCur = ComputeDirtyLightHalfExtent(cur.reach);
            const float bmin[3] = { cur.origin[0] - rCur, cur.origin[1] - rCur, cur.origin[2] - rCur };
            const float bmax[3] = { cur.origin[0] + rCur, cur.origin[1] + rCur, cur.origin[2] + rCur };
            AddOrMergeDirtyLightAabb(bmin, bmax, frameId, 2u, true, kDirtyLightTtlFrames);
            peakGridSources[cur.uid] = { cur.power, cur.reach };
            continue;
        }

        it->second.matched = true;
        RecordDynamicLightDeltaAabb(cur, it->second.src, frameId);
    }

    for (const auto &kv : prevMap)
    {
        if (kv.second.matched)
        {
            continue;
        }
        const LightGridSource &prev = kv.second.src;
        auto peakIt = peakGridSources.find(kv.first);
        const float peakReach = (peakIt != peakGridSources.end()) ? peakIt->second.peakReach : prev.reach;
        const float rPrev = std::max(ComputeDirtyLightHalfExtent(prev.reach),
                                     ComputeDirtyLightHalfExtent(peakReach));
        const float bmin[3] = { prev.origin[0] - rPrev, prev.origin[1] - rPrev, prev.origin[2] - rPrev };
        const float bmax[3] = { prev.origin[0] + rPrev, prev.origin[1] + rPrev, prev.origin[2] + rPrev };
        AddOrMergeDirtyLightAabb(bmin, bmax, frameId, 2u, true, kDirtyLightTtlFrames);
        if (peakIt != peakGridSources.end())
        {
            peakGridSources.erase(peakIt);
        }
    }

    prevFinalizedGridSources = finalizedGridSources;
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
        const uint32_t count = std::min(numClusters, LIGHT_STATS_CLUSTER_COUNT);

        for (uint32_t cluster = 0; cluster < count; cluster++)
        {
            if ((pBits[cluster >> 3] & (1u << (cluster & 7u))) == 0)
            {
                words[cluster >> 5] &= ~(1u << (cluster & 31u));
            }
        }
    }

    for (uint32_t i = 0; i < MAX_FRAMES_IN_FLIGHT; i++)
    {
        memcpy(clusterSkyVis->GetMapped(i), words, sizeof(words));
        clusterSkyVisCopyPending[i] = true;
    }
}

void qray::LightManager::ResetLightStats(VkCommandBuffer cmd, uint32_t frameIndex, uint32_t frameId)
{
    if (!lightStatsFullAllocated)
    {
        return;
    }

    const uint32_t slot = frameId % LIGHT_STATS_SLOT_COUNT;

    const VkDeviceSize slotSize = GetLightStatsSlotSize();
    const uint32_t clusterCount = std::min(statsClusterTarget, LIGHT_STATS_CLUSTER_COUNT);
    const VkDeviceSize clusterSize = slotSize / LIGHT_STATS_CLUSTER_COUNT;
    const VkDeviceSize fillSize = clusterSize * clusterCount;

    for (uint32_t i = 0; i < LIGHT_STATS_SLOT_COUNT; i++)
    {
        if (i != slot && statsClusterCleared[i] >= clusterCount)
        {
            continue;
        }

        vkCmdFillBuffer(cmd, lightStats.GetBuffer(), slotSize * i, fillSize, 0);
        statsClusterCleared[i] = clusterCount;
    }
}

void qray::LightManager::BarrierQ2ClusterLists(VkCommandBuffer cmd, uint32_t frameIndex)
{
    const VkBuffer buffers[] =
    {
        lightListOffsets->GetDeviceLocal(),
        lightListLights->GetDeviceLocal(),
        lightStatsFullAllocated ? lightStats.GetBuffer() : lightStatsStub.GetBuffer(),
    };

    VkBufferMemoryBarrier2 barriers[std::size(buffers)] = {};

    for (uint32_t i = 0; i < std::size(buffers); i++)
    {
        barriers[i].sType = VK_STRUCTURE_TYPE_BUFFER_MEMORY_BARRIER_2;
        barriers[i].srcStageMask = VK_PIPELINE_STAGE_2_TRANSFER_BIT | VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
        barriers[i].srcAccessMask = VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT | VK_ACCESS_2_TRANSFER_WRITE_BIT;
        barriers[i].dstStageMask = VK_PIPELINE_STAGE_2_COMPUTE_SHADER_BIT | VK_PIPELINE_STAGE_2_RAY_TRACING_SHADER_BIT_KHR;
        barriers[i].dstAccessMask = VK_ACCESS_2_SHADER_STORAGE_READ_BIT | VK_ACCESS_2_SHADER_STORAGE_WRITE_BIT;
        barriers[i].buffer = buffers[i];
        barriers[i].offset = 0;
        barriers[i].size = VK_WHOLE_SIZE;
    }

    VkDependencyInfo dependency =
    {
        .sType = VK_STRUCTURE_TYPE_DEPENDENCY_INFO,
        .bufferMemoryBarrierCount = static_cast<uint32_t>(std::size(barriers)),
        .pBufferMemoryBarriers = barriers
    };

    svkCmdPipelineBarrier2KHR(cmd, &dependency);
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

    auto *pPrevToCur = static_cast<uint32_t *>(prevToCurIndex->GetMapped(curFrameIndex));
    pPrevToCur[lightIndexInPrevFrame] = lightIndexInCurFrame.GetArrayIndex();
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
