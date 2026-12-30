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

#include "EditorDtalPipeline.h"

#include "EditorLightSelection.h"
#include "EditorOverlayPipeline.h"
#include "EditorSpatial.h"

#include <algorithm>
#include <bit>
#include <cctype>
#include <cmath>
#include <limits>
#include <list>
#include <memory>
#include <mutex>
#include <unordered_map>

namespace
{

constexpr int kMaxEmissivePolysPerFace = 64;
constexpr float kDtalPi = 3.14159265358979323846f;
constexpr float kDirectionalMaxOuterAngle = 0.5f * kDtalPi + 1.0e-4f;
constexpr float kCompoundNormalPairMinDot = -0.8660254f;
constexpr float kCompoundNormalSumMinRatio = 0.15f;
constexpr float kCompoundMemberMinDot = 1.0e-4f;
constexpr float kCompoundGlowWeldUnits = 2.0f;
constexpr float kCompoundFaceTouchUnits = 1.0f;
constexpr float kCompoundGlowBridgeUnits = 12.0f;
constexpr float kCompoundAngledDotThreshold = 0.996f;
constexpr float kCompoundNonPlanarSpanEps = 0.05f;
constexpr float kCompoundFrontClearanceUnits = 0.25f;
constexpr float kCompoundUvSingleTileMaxSpan = 1.05f;
constexpr float kDynamicCoplanarNormalMinDot = 0.996f;
constexpr float kDynamicCoplanarPlaneEps = 0.25f;
constexpr float kDynamicCoplanarWeldEps = 0.25f;
constexpr float kDynamicCoplanarMinOverlapUnits = 0.05f;
constexpr float kDynamicCoplanarMinFillRatio = 0.65f;
constexpr float kDynamicCoplanarUvAxisEps = 0.05f;
constexpr float kDynamicMinEmitArea = 0.5f;
constexpr float kDynamicMinInputTriArea = 1.0e-3f;
constexpr size_t kMaxDynamicCoplanarScanTris = 512u;
constexpr uint8_t kCoplanarKindFitted = 0;
constexpr uint8_t kCoplanarKindGlowClipped = 1;
constexpr uint8_t kCoplanarKindSquared = 2;

std::string LowerAscii(const std::string &text)
{
    std::string out = text;
    for (char &ch : out)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    return out;
}

float Dot3(const float a[3], const float b[3])
{
    return a[0] * b[0] + a[1] * b[1] + a[2] * b[2];
}

void Cross3(const float a[3], const float b[3], float out[3])
{
    out[0] = a[1] * b[2] - a[2] * b[1];
    out[1] = a[2] * b[0] - a[0] * b[2];
    out[2] = a[0] * b[1] - a[1] * b[0];
}

float Length3(const float v[3])
{
    return std::sqrt(Dot3(v, v));
}

bool Normalize3(float v[3])
{
    const float len = Length3(v);
    if (!(len > 1e-9f))
    {
        return false;
    }
    v[0] /= len;
    v[1] /= len;
    v[2] /= len;
    return true;
}

int ClipUvPolyEdge(const QrFloat2D *in, int n, int axis, float edge, bool keepGreater,
                   QrFloat2D *out)
{
    int m = 0;
    for (int i = 0; i < n; i++)
    {
        const QrFloat2D a = in[i];
        const QrFloat2D b = in[(i + 1) % n];
        const float da = keepGreater ? (a.data[axis] - edge) : (edge - a.data[axis]);
        const float db = keepGreater ? (b.data[axis] - edge) : (edge - b.data[axis]);
        const bool ia = da >= 0.0f;
        const bool ib = db >= 0.0f;

        if (ia)
        {
            if (m >= MAX_TEXTURED_AREA_LIGHT_VERTS)
            {
                return 0;
            }
            out[m++] = a;
        }
        if (ia != ib)
        {
            const float t = da / (da - db);
            if (m >= MAX_TEXTURED_AREA_LIGHT_VERTS)
            {
                return 0;
            }
            out[m++] = { a.data[0] + t * (b.data[0] - a.data[0]),
                         a.data[1] + t * (b.data[1] - a.data[1]) };
        }
    }
    return m;
}

int ClipUvPolyToRect(const QrFloat2D *in, int n, const float uvMin[2], const float uvMax[2],
                     QrFloat2D *out)
{
    QrFloat2D tmp[MAX_TEXTURED_AREA_LIGHT_VERTS];
    int m = ClipUvPolyEdge(in, n, 0, uvMin[0], true, tmp);
    if (m < 3)
    {
        return 0;
    }
    m = ClipUvPolyEdge(tmp, m, 0, uvMax[0], false, out);
    if (m < 3)
    {
        return 0;
    }
    m = ClipUvPolyEdge(out, m, 1, uvMin[1], true, tmp);
    if (m < 3)
    {
        return 0;
    }
    return ClipUvPolyEdge(tmp, m, 1, uvMax[1], false, out);
}

float UvPolyAreaAndCentroid(const QrFloat2D *uv, int n, float outCentroidUv[2])
{
    double area2 = 0.0;
    double cx = 0.0;
    double cy = 0.0;
    for (int i = 0; i < n; i++)
    {
        const QrFloat2D &a = uv[i];
        const QrFloat2D &b = uv[(i + 1) % n];
        const double cross = double(a.data[0]) * double(b.data[1]) -
                             double(b.data[0]) * double(a.data[1]);
        area2 += cross;
        cx += (double(a.data[0]) + double(b.data[0])) * cross;
        cy += (double(a.data[1]) + double(b.data[1])) * cross;
    }

    if (std::fabs(area2) > 1e-12)
    {
        outCentroidUv[0] = float(cx / (3.0 * area2));
        outCentroidUv[1] = float(cy / (3.0 * area2));
    }
    else
    {
        outCentroidUv[0] = uv[0].data[0];
        outCentroidUv[1] = uv[0].data[1];
    }
    return float(0.5 * std::fabs(area2));
}

void InsertClippedGlowPoly(std::vector<EditorClippedGlowPoly> &outPolys,
                           const EditorClippedGlowPoly &poly)
{
    outPolys.push_back(poly);
    std::sort(outPolys.begin(), outPolys.end(),
              [](const EditorClippedGlowPoly &a, const EditorClippedGlowPoly &b) {
                  return a.area > b.area;
              });
    if (outPolys.size() > size_t(kMaxEmissivePolysPerFace))
    {
        outPolys.pop_back();
    }
}

void ComputeUvTileRange(const std::vector<QrFloat2D> &surfUv, int outMin[2], int outMax[2])
{
    float uvMin[2] = { surfUv[0].data[0], surfUv[0].data[1] };
    float uvMax[2] = { surfUv[0].data[0], surfUv[0].data[1] };
    for (size_t i = 1; i < surfUv.size(); i++)
    {
        for (int k = 0; k < 2; k++)
        {
            uvMin[k] = std::min(uvMin[k], surfUv[i].data[k]);
            uvMax[k] = std::max(uvMax[k], surfUv[i].data[k]);
        }
    }
    for (int k = 0; k < 2; k++)
    {
        outMin[k] = int(std::floor(uvMin[k]));
        outMax[k] = int(std::fmax(std::ceil(uvMax[k]) - 1.0, double(outMin[k])));
    }
}

bool DoesUvTileBoxOverlap(float tx, float ty, const float uvMin[2], const float uvMax[2],
                          const EditorMaterialEmission &emission)
{
    return uvMax[0] >= tx + emission.glowUvMin[0] && uvMin[0] <= tx + emission.glowUvMax[0] &&
           uvMax[1] >= ty + emission.glowUvMin[1] && uvMin[1] <= ty + emission.glowUvMax[1];
}

bool DoesUvRangeOverlapGlow(const QrFloat2D *uvs, size_t count,
                            const EditorMaterialEmission &emission)
{
    if (!emission.hasGlow || count == 0u || uvs == nullptr)
    {
        return true;
    }
    float uvMin[2] = { uvs[0].data[0], uvs[0].data[1] };
    float uvMax[2] = { uvs[0].data[0], uvs[0].data[1] };
    for (size_t i = 0; i < count; i++)
    {
        const float u = uvs[i].data[0];
        const float v = uvs[i].data[1];
        if (!std::isfinite(u) || !std::isfinite(v))
        {
            return false;
        }
        uvMin[0] = std::min(uvMin[0], u);
        uvMax[0] = std::max(uvMax[0], u);
        uvMin[1] = std::min(uvMin[1], v);
        uvMax[1] = std::max(uvMax[1], v);
    }
    const int tMinX = int(std::floor(uvMin[0]));
    const int tMaxX = int(std::fmax(std::ceil(uvMax[0]) - 1.0, double(tMinX)));
    const int tMinY = int(std::floor(uvMin[1]));
    const int tMaxY = int(std::fmax(std::ceil(uvMax[1]) - 1.0, double(tMinY)));
    const double span =
        (double(tMaxX) - double(tMinX) + 1.0) * (double(tMaxY) - double(tMinY) + 1.0);
    if (!(span > 0.0) || span > double(kMaxEmissivePolysPerFace))
    {
        return false;
    }
    for (int ty = tMinY; ty <= tMaxY; ty++)
    {
        for (int tx = tMinX; tx <= tMaxX; tx++)
        {
            if (DoesUvTileBoxOverlap(float(tx), float(ty), uvMin, uvMax, emission))
            {
                return true;
            }
        }
    }
    return false;
}

void MeasureFace(const std::vector<QrFloat3D> &corners, float &area, float center[3])
{
    area = 0.0f;
    center[0] = 0.0f;
    center[1] = 0.0f;
    center[2] = 0.0f;
    for (size_t corner = 2; corner < corners.size(); corner++)
    {
        float a[3];
        float b[3];
        float cross[3];
        for (int axis = 0; axis < 3; axis++)
        {
            a[axis] = corners[corner - 1].data[axis] - corners[0].data[axis];
            b[axis] = corners[corner].data[axis] - corners[0].data[axis];
        }
        Cross3(a, b, cross);
        const float triangleArea = 0.5f * Length3(cross);
        if (!(triangleArea > 0.0f))
        {
            continue;
        }
        area += triangleArea;
        for (int axis = 0; axis < 3; axis++)
        {
            center[axis] += triangleArea * (corners[0].data[axis] + corners[corner - 1].data[axis] +
                                            corners[corner].data[axis]) /
                            3.0f;
        }
    }
    if (area > 0.0f)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            center[axis] /= area;
        }
    }
}

void AccumulateUvLeastSquares(const std::vector<QrFloat3D> &corners,
                              const std::vector<QrFloat2D> &texCoords, size_t count,
                              double m[3][3], double rhs[3][3])
{
    double ss = 0.0;
    double st = 0.0;
    double tt = 0.0;
    double ssum = 0.0;
    double tsum = 0.0;
    double sx[3] = {};
    double tx[3] = {};
    double psum[3] = {};
    for (size_t i = 0; i < count; i++)
    {
        const double u = texCoords[i].data[0];
        const double v = texCoords[i].data[1];
        ss += u * u;
        st += u * v;
        tt += v * v;
        ssum += u;
        tsum += v;
        for (int axis = 0; axis < 3; axis++)
        {
            const double p = corners[i].data[axis];
            sx[axis] += u * p;
            tx[axis] += v * p;
            psum[axis] += p;
        }
    }
    m[0][0] = ss;
    m[0][1] = st;
    m[0][2] = ssum;
    m[1][0] = st;
    m[1][1] = tt;
    m[1][2] = tsum;
    m[2][0] = ssum;
    m[2][1] = tsum;
    m[2][2] = double(count);
    for (int axis = 0; axis < 3; axis++)
    {
        rhs[0][axis] = sx[axis];
        rhs[1][axis] = tx[axis];
        rhs[2][axis] = psum[axis];
    }
}

void SwapRows3x3(double m[3][3], double rhs[3][3], int rowA, int rowB)
{
    if (rowA == rowB)
    {
        return;
    }
    for (int k = 0; k < 3; k++)
    {
        std::swap(m[rowA][k], m[rowB][k]);
        std::swap(rhs[rowA][k], rhs[rowB][k]);
    }
}

bool Solve3x3Gaussian(double m[3][3], double rhs[3][3])
{
    for (int col = 0; col < 3; col++)
    {
        int pivot = col;
        for (int row = col + 1; row < 3; row++)
        {
            if (std::fabs(m[row][col]) > std::fabs(m[pivot][col]))
            {
                pivot = row;
            }
        }
        if (std::fabs(m[pivot][col]) < 1e-9)
        {
            return false;
        }
        SwapRows3x3(m, rhs, col, pivot);
        const double inv = 1.0 / m[col][col];
        for (int k = 0; k < 3; k++)
        {
            m[col][k] *= inv;
            rhs[col][k] *= inv;
        }
        for (int row = 0; row < 3; row++)
        {
            if (row == col || std::fabs(m[row][col]) < 1e-10)
            {
                continue;
            }
            const double factor = m[row][col];
            for (int k = 0; k < 3; k++)
            {
                m[row][k] -= factor * m[col][k];
                rhs[row][k] -= factor * rhs[col][k];
            }
        }
    }
    return true;
}

bool FitFaceUvToPosition(const std::vector<QrFloat3D> &corners,
                         const std::vector<QrFloat2D> &texCoords, float A[3], float B[3],
                         float C[3])
{
    const size_t count = std::min(corners.size(), texCoords.size());
    if (count < 3)
    {
        return false;
    }
    double m[3][3] = {};
    double rhs[3][3] = {};
    AccumulateUvLeastSquares(corners, texCoords, count, m, rhs);
    if (!Solve3x3Gaussian(m, rhs))
    {
        return false;
    }
    for (int axis = 0; axis < 3; axis++)
    {
        A[axis] = float(rhs[0][axis]);
        B[axis] = float(rhs[1][axis]);
        C[axis] = float(rhs[2][axis]);
    }
    return true;
}

void EmissiveCone(float focusDegrees, float softDegrees, bool projector, float &angleInner,
                  float &angleOuter)
{
    angleInner = 0.0f;
    angleOuter = 0.0f;
    float outerDegrees = focusDegrees;
    if (!(outerDegrees > 0.0f) || outerDegrees > 90.0f)
    {
        if (!projector)
        {
            return;
        }
        outerDegrees = 45.0f;
    }
    if (softDegrees < 0.0f)
    {
        softDegrees = projector ? 45.0f : outerDegrees * 0.1f;
    }
    softDegrees = std::clamp(softDegrees, 0.05f, outerDegrees);
    angleOuter = outerDegrees * (kDtalPi / 180.0f);
    angleInner = (outerDegrees - softDegrees) * (kDtalPi / 180.0f);
}

bool BuildSquaredAreaLight(const float center[3], float area, QrTexturedAreaLightUploadInfo &info)
{
    info.material = QR_NO_MATERIAL;
    info.numVerts = 4;
    float axis[3] = {
        std::fabs(info.normal.data[2]) > 0.9f ? 1.0f : 0.0f,
        0.0f,
        std::fabs(info.normal.data[2]) > 0.9f ? 0.0f : 1.0f,
    };
    float u[3];
    Cross3(axis, info.normal.data, u);
    if (!Normalize3(u))
    {
        return false;
    }
    float v[3];
    Cross3(info.normal.data, u, v);
    const float side = std::sqrt(area);
    for (int k = 0; k < 3; k++)
    {
        info.A.data[k] = u[k] * side;
        info.B.data[k] = v[k] * side;
        info.C.data[k] = center[k] - 0.5f * side * u[k] - 0.5f * side * v[k];
    }
    info.uvVerts[0] = { 0.0f, 0.0f };
    info.uvVerts[1] = { 1.0f, 0.0f };
    info.uvVerts[2] = { 1.0f, 1.0f };
    info.uvVerts[3] = { 0.0f, 1.0f };
    return true;
}

bool EmitClippedGlowLights(const EditorMaterialEmission &emission,
                           const EditorEmissiveLight &baseLight,
                           const std::vector<QrFloat2D> &surfUv,
                           std::vector<EditorEmissiveLight> &outLights, uint32_t &glowCount)
{
    std::vector<EditorClippedGlowPoly> polys;
    if (!ClipFaceUvToGlowPolygons(surfUv, baseLight.info.A.data, baseLight.info.B.data,
                                   baseLight.info.C.data, emission, polys))
    {
        return false;
    }

    for (const EditorClippedGlowPoly &poly : polys)
    {
        EditorEmissiveLight piece = baseLight;
        piece.info.uniqueID = kEditorFirstEmissiveLightUniqueID + outLights.size();
        piece.info.numVerts = poly.numVerts;
        std::copy_n(poly.uvVerts, MAX_TEXTURED_AREA_LIGHT_VERTS, piece.info.uvVerts);
        piece.info.area = poly.area;
        piece.info.meanEmiss = emission.glowMean;
        if (emission.glowUniform && piece.info.projector <= 0.5f && piece.info.lightShafts == 0u)
        {
            piece.info.material = QR_NO_MATERIAL;
        }
        piece.info.fit = 1;
        std::copy_n(poly.center, 3, piece.center);

        const float *c = piece.info.color.data;
        piece.power =
            poly.area * emission.glowMean * (0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]);
        outLights.push_back(piece);
        glowCount++;
    }
    return true;
}

struct SurfaceEmissiveSpec
{
    const EditorMaterialEmission &emission;
    QrMaterial lightMaterial = QR_NO_MATERIAL;
    float color[3] = { 1.0f, 1.0f, 1.0f };
    float rawColor[3] = { 1.0f, 1.0f, 1.0f };
    float gain = 0.0f;
    float proxyGain = 1.0f;
    float meanEmiss = 1.0f;
    float angleInner = 0.0f;
    float angleOuter = 0.0f;
    bool projector = false;
    bool lightShafts = false;
    float lightShaftsPower = 1.0f;
    float lightShaftsDistance = 0.0f;
    float lightShaftsFalloff = 1.0f;
    bool masked = false;
    bool explicitDtal = false;
    int aliasMaxPolys = 0;
    bool allowModelDtal = false;
    bool isOverlayOnly = false;
    float dtalMinArea = 0.0f;
    float dtalProxyMinArea = 0.0f;
    float materialMinArea = 0.0f;
    int32_t dtalGroups = 0;
    float dtalSpacing = 128.0f;
    bool dtalProxy = false;
    float normalOffset = 0.0f;
    std::string textureName;
};

struct AliasPieceCandidate
{
    EditorEmissiveLight light;
    uint8_t kind = 0;
    EditorMaterialEmission emission;
};

struct AliasInstanceGroup
{
    uint32_t aliasInstanceId = 0;
    int maxPolys = 0;
    std::vector<AliasPieceCandidate> pieces;
};

struct DtalCollectState
{
    const EditorScene &scene;
    std::vector<EditorEmissiveLight> &lights;
    std::vector<EditorGeneratedLightBase> &proxies;
    EditorDtalBuildCounts &counts;
    std::vector<AliasInstanceGroup> &aliasGroups;
    std::unordered_map<uint32_t, size_t> &aliasGroupIndex;
    const std::function<bool(size_t, size_t)> *isFaceDtalEnabled = nullptr;
};

bool IsLevelLightModelTexture(const std::string &textureName)
{
    if (textureName.empty())
    {
        return false;
    }
    const std::string lowerTexName = LowerAscii(textureName);
    const size_t slashPos = lowerTexName.find_last_of('/');
    const size_t start = (slashPos == std::string::npos) ? 0 : slashPos + 1;
    const size_t baseColonPos = lowerTexName.find(':', start);
    const std::string base = lowerTexName.substr(
        start, baseColonPos == std::string::npos ? std::string::npos : baseColonPos - start);

    static constexpr const char *kLevelLightModels[] = {
        "flame.mdl",      "flame2.mdl",  "lavaball.mdl", "proj_balllava.mdl",
        "laser.mdl",      "s_light.spr", "b_light.spr",
    };
    for (const char *modelName : kLevelLightModels)
    {
        if (base == modelName)
        {
            return true;
        }
    }
    return false;
}

int AliasModelMaxPolys(const EditorRenderSettings &settings, const std::string &textureName)
{
    int maxPolys = std::clamp(settings.dtalModelMaxPolys, 0, 32);
    if (IsLevelLightModelTexture(textureName))
    {
        maxPolys = std::min(maxPolys, std::clamp(settings.levelLightMaxPolys, 0, 32));
    }
    return maxPolys;
}

bool IsDtalAliasModelFace(const SurfaceEmissiveSpec &spec, const EditorSurfaceFace &face)
{
    return face.aliasInstanceId != 0 && !spec.isOverlayOnly;
}

bool AllowsDegenerateGlowFallback(bool masked, const EditorMaterialEmission &emission,
                                  const QrFloat2D *texCoords, size_t count)
{
    return !(masked && emission.hasGlow && !DoesUvRangeOverlapGlow(texCoords, count, emission));
}

bool TryAssignFittedUvAreaLight(const std::vector<QrFloat3D> &positions,
                                const std::vector<QrFloat2D> &texCoords, const float normal[3],
                                float normalOffset, QrTexturedAreaLightUploadInfo &info)
{
    float fitA[3] = {};
    float fitB[3] = {};
    float fitC[3] = {};
    if (positions.size() > MAX_TEXTURED_AREA_LIGHT_VERTS ||
        !FitFaceUvToPosition(positions, texCoords, fitA, fitB, fitC))
    {
        return false;
    }
    info.numVerts = int(positions.size());
    info.A = { fitA[0], fitA[1], fitA[2] };
    info.B = { fitB[0], fitB[1], fitB[2] };
    info.C = { fitC[0] + normal[0] * normalOffset, fitC[1] + normal[1] * normalOffset,
               fitC[2] + normal[2] * normalOffset };
    for (int corner = 0; corner < info.numVerts; corner++)
    {
        info.uvVerts[corner] = texCoords[size_t(corner)];
    }
    return true;
}

bool PopulateFaceAreaLightGeometry(const SurfaceEmissiveSpec &spec, const EditorSurfaceFace &face,
                                   float area, EditorEmissiveLight &light,
                                   std::vector<EditorEmissiveLight> &outLights,
                                   EditorDtalBuildCounts &counts)
{
    if (TryAssignFittedUvAreaLight(face.positions, face.texCoords, face.normal, spec.normalOffset,
                                   light.info))
    {
        if (spec.masked &&
            EmitClippedGlowLights(spec.emission, light, face.texCoords, outLights,
                                  counts.glowClipped))
        {
            return false;
        }
        counts.fitted++;
        return true;
    }

    if (AllowsDegenerateGlowFallback(spec.masked, spec.emission, face.texCoords.data(),
                                     face.texCoords.size()) &&
        BuildSquaredAreaLight(light.center, area, light.info))
    {
        counts.squared++;
        return true;
    }
    return false;
}

void CollectFaceEmissiveLights(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                               const EditorSurfaceFace &face,
                               std::vector<EditorEmissiveLight> &outLights,
                               EditorDtalBuildCounts &counts)
{
    if (face.positions.size() < 3)
    {
        return;
    }

    float area = 0.0f;
    float center[3] = { 0.0f, 0.0f, 0.0f };
    MeasureFace(face.positions, area, center);
    if (!(area > 0.0f))
    {
        return;
    }

    for (int axis = 0; axis < 3 && spec.normalOffset != 0.0f; axis++)
    {
        center[axis] += face.normal[axis] * spec.normalOffset;
    }

    EditorEmissiveLight light;
    light.surfaceIndex = surfaceIndex;
    light.cluster = face.cluster;
    light.isAliasModel = IsDtalAliasModelFace(spec, face);
    std::copy_n(center, 3, light.center);

    QrTexturedAreaLightUploadInfo &info = light.info;
    info.uniqueID = kEditorFirstEmissiveLightUniqueID + outLights.size();
    info.color = { spec.color[0] * spec.gain, spec.color[1] * spec.gain, spec.color[2] * spec.gain };
    info.normal = { face.normal[0], face.normal[1], face.normal[2] };
    info.area = area;
    info.meanEmiss = spec.meanEmiss;
    info.material = spec.lightMaterial;
    info.angleInner = spec.angleInner;
    info.angleOuter = spec.angleOuter;
    info.projector = spec.projector ? 1.0f : 0.0f;
    info.isStatic = light.isAliasModel ? 0 : 1;
    info.lightShafts = spec.lightShafts ? 1 : 0;
    info.lightShaftsPower = std::max(0.0f, spec.lightShaftsPower);
    info.lightShaftsDistance = std::max(0.0f, spec.lightShaftsDistance);
    info.lightShaftsFalloff = std::max(0.01f, spec.lightShaftsFalloff);

    if (!PopulateFaceAreaLightGeometry(spec, face, area, light, outLights, counts))
    {
        return;
    }

    info.fit = 1;
    light.power = area * spec.meanEmiss *
                  (0.2125f * info.color.data[0] + 0.7154f * info.color.data[1] +
                   0.0721f * info.color.data[2]);
    outLights.push_back(light);
}

void CollectAliasFacePieces(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                            const EditorSurfaceFace &face,
                            std::vector<AliasPieceCandidate> &outPieces)
{
    std::vector<EditorEmissiveLight> scratch;
    EditorDtalBuildCounts faceCounts;
    CollectFaceEmissiveLights(spec, surfaceIndex, face, scratch, faceCounts);
    const uint8_t kind = faceCounts.glowClipped > 0 ? 1 : (faceCounts.squared > 0 ? 2 : 0);
    for (const EditorEmissiveLight &piece : scratch)
    {
        outPieces.push_back({ piece, kind, spec.emission });
    }
}

void NudgeProxyPositionOutOfSolid(const EditorScene &scene, const float dir[3], float radiusUnits,
                                   float pos[3])
{
    if (scene.worldClusters.numLeafs == 0)
    {
        return;
    }
    for (int step = 0; step < 4; step++)
    {
        const uint32_t cluster = ResolveEditorLightCluster(scene, pos);
        if (cluster != 0 && cluster != QR_CLUSTER_NONE)
        {
            break;
        }
        pos[0] += dir[0] * radiusUnits;
        pos[1] += dir[1] * radiusUnits;
        pos[2] += dir[2] * radiusUnits;
    }
}

void RecordEmissiveLightPiece(EditorEmissiveLight &piece, uint8_t kind,
                              std::vector<EditorEmissiveLight> &outLights,
                              EditorDtalBuildCounts &counts)
{
    piece.info.uniqueID = kEditorFirstEmissiveLightUniqueID + outLights.size();
    outLights.push_back(piece);
    if (kind == 1)
    {
        counts.glowClipped++;
    }
    else if (kind == 2)
    {
        counts.squared++;
    }
    else
    {
        counts.fitted++;
    }
}

struct ProxyLightInput
{
    size_t surfaceIndex = 0;
    size_t faceIndex = 0;
    const float *faceNormal = nullptr;
    const float *proxyCenter = nullptr;
    float proxyArea = 0.0f;
};

void AppendProxyLightForFace(const SurfaceEmissiveSpec &spec, const ProxyLightInput &in,
                             const EditorScene &scene,
                             std::vector<EditorGeneratedLightBase> &outProxies)
{
    const float radiusUnits = std::max(std::sqrt(in.proxyArea / 12.566370614f), 1.0f);
    float pos[3] = {
        in.proxyCenter[0] / in.proxyArea,
        in.proxyCenter[1] / in.proxyArea,
        in.proxyCenter[2] / in.proxyArea,
    };
    float dir[3] = { in.faceNormal[0], in.faceNormal[1], in.faceNormal[2] };
    if (!Normalize3(dir))
    {
        dir[0] = 0.0f;
        dir[1] = 0.0f;
        dir[2] = 1.0f;
    }
    NudgeProxyPositionOutOfSolid(scene, dir, radiusUnits, pos);

    EditorGeneratedLightBase proxy;
    proxy.name = spec.textureName;
    proxy.uniqueID =
        (uint64_t(1) << 60) | (uint64_t(in.surfaceIndex + 1) << 32) | uint64_t(in.faceIndex);
    std::copy_n(pos, 3, proxy.position);
    std::copy_n(spec.rawColor, 3, proxy.baseColor);
    proxy.baseGain = spec.proxyGain * spec.meanEmiss;
    proxy.defaultRadiusMeters = radiusUnits / kEditorUnitsPerMeter;
    proxy.modelSizeMeters = 0.0f;
    proxy.lightShafts = spec.lightShafts;
    proxy.lightShaftsPower = spec.lightShaftsPower;
    proxy.lightShaftsDistance = spec.lightShaftsDistance;
    proxy.lightShaftsFalloff = spec.lightShaftsFalloff;
    proxy.isAliasModel = false;

    if (spec.angleOuter > 0.0f && spec.angleOuter <= 1.5707963f)
    {
        constexpr float kRadToDeg = 180.0f / kDtalPi;
        proxy.spot = true;
        std::copy_n(dir, 3, proxy.direction);
        proxy.angleInner = spec.angleInner * kRadToDeg;
        proxy.angleOuter = spec.angleOuter * kRadToDeg;
    }
    outProxies.push_back(std::move(proxy));
}

struct ClusterFaceContribution
{
    float normal[3] = {};
    float area = 0.0f;
    size_t faceIndex = 0;
};

struct ClusterPolyLoop
{
    std::vector<QrFloat3D> pts;
    float normal[3] = {};
    float boundsMin[3] = {};
    float boundsMax[3] = {};
};

struct BrushDtalCluster
{
    EditorEmissiveLight light;
    uint8_t kind = 0;
    size_t firstFaceIndex = 0;
    float boundsMin[3] = {};
    float boundsMax[3] = {};
    float uvMin[2] = {};
    float uvMax[2] = {};
    float dominantUvMin[2] = {};
    float dominantUvMax[2] = {};
    float dominantArea = 0.0f;
    float centroidSum[3] = {};
    bool hasAngledFaces = false;
    std::vector<ClusterFaceContribution> members;
    std::vector<ClusterPolyLoop> loops;
    std::vector<QrFloat3D> worldCorners;
    bool active = true;
};

bool IsDirectionalConeLight(const QrTexturedAreaLightUploadInfo &info)
{
    return info.projector > 0.5f ||
           (info.angleOuter > 0.0f && info.angleOuter <= kDirectionalMaxOuterAngle);
}

void ComputePointsBounds(const std::vector<QrFloat3D> &pts, float outMin[3], float outMax[3])
{
    for (size_t i = 0; i < pts.size(); i++)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            outMin[axis] = i == 0 ? pts[i].data[axis] : std::min(outMin[axis], pts[i].data[axis]);
            outMax[axis] = i == 0 ? pts[i].data[axis] : std::max(outMax[axis], pts[i].data[axis]);
        }
    }
}

void InitBrushDtalCluster(const EditorEmissiveLight &piece, uint8_t kind, size_t faceIndex,
                          BrushDtalCluster &out)
{
    out = {};
    out.light = piece;
    out.kind = kind;
    out.firstFaceIndex = faceIndex;
    out.active = true;

    const int n = std::clamp(piece.info.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    out.worldCorners.reserve(size_t(n));
    for (int k = 0; k < n; k++)
    {
        const float u = piece.info.uvVerts[size_t(k)].data[0];
        const float v = piece.info.uvVerts[size_t(k)].data[1];
        QrFloat3D p{};
        for (int axis = 0; axis < 3; axis++)
        {
            p.data[axis] = piece.info.A.data[axis] * u + piece.info.B.data[axis] * v +
                           piece.info.C.data[axis];
            out.boundsMin[axis] =
                k == 0 ? p.data[axis] : std::min(out.boundsMin[axis], p.data[axis]);
            out.boundsMax[axis] =
                k == 0 ? p.data[axis] : std::max(out.boundsMax[axis], p.data[axis]);
        }
        out.uvMin[0] = k == 0 ? u : std::min(out.uvMin[0], u);
        out.uvMax[0] = k == 0 ? u : std::max(out.uvMax[0], u);
        out.uvMin[1] = k == 0 ? v : std::min(out.uvMin[1], v);
        out.uvMax[1] = k == 0 ? v : std::max(out.uvMax[1], v);
        out.worldCorners.push_back(p);
    }

    std::copy_n(out.uvMin, 2, out.dominantUvMin);
    std::copy_n(out.uvMax, 2, out.dominantUvMax);
    out.dominantArea = piece.info.area;
    for (int axis = 0; axis < 3; axis++)
    {
        out.centroidSum[axis] = piece.center[axis] * piece.info.area;
    }

    ClusterFaceContribution member;
    std::copy_n(piece.info.normal.data, 3, member.normal);
    Normalize3(member.normal);
    member.area = piece.info.area;
    member.faceIndex = faceIndex;
    out.members.push_back(member);

    if (out.worldCorners.size() >= 3)
    {
        ClusterPolyLoop loop;
        loop.pts = out.worldCorners;
        std::copy_n(member.normal, 3, loop.normal);
        std::copy_n(out.boundsMin, 3, loop.boundsMin);
        std::copy_n(out.boundsMax, 3, loop.boundsMax);
        out.loops.push_back(std::move(loop));
    }
}

bool AabbBoundsWithinGap(const float minA[3], const float maxA[3], const float minB[3],
                         const float maxB[3], float maxGap)
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (minA[axis] > maxB[axis] + maxGap || minB[axis] > maxA[axis] + maxGap)
        {
            return false;
        }
    }
    return true;
}

float SegmentToSegmentDistSq3D(const float a0[3], const float a1[3],
                               const float b0[3], const float b1[3])
{
    const float d1[3] = { a1[0] - a0[0], a1[1] - a0[1], a1[2] - a0[2] };
    const float d2[3] = { b1[0] - b0[0], b1[1] - b0[1], b1[2] - b0[2] };
    const float r[3] = { a0[0] - b0[0], a0[1] - b0[1], a0[2] - b0[2] };
    const float a = Dot3(d1, d1);
    const float e = Dot3(d2, d2);
    const float f = Dot3(d2, r);
    float s = 0.0f;
    float t = 0.0f;
    if (a <= 1.0e-8f && e <= 1.0e-8f)
    {
        return Dot3(r, r);
    }
    if (a <= 1.0e-8f)
    {
        t = std::clamp(f / e, 0.0f, 1.0f);
    }
    else
    {
        const float c = Dot3(d1, r);
        if (e <= 1.0e-8f)
        {
            s = std::clamp(-c / a, 0.0f, 1.0f);
        }
        else
        {
            const float b = Dot3(d1, d2);
            const float denom = a * e - b * b;
            s = (denom > 1.0e-8f) ? std::clamp((b * f - c * e) / denom, 0.0f, 1.0f) : 0.0f;
            t = (b * s + f) / e;
            if (t < 0.0f)
            {
                t = 0.0f;
                s = std::clamp(-c / a, 0.0f, 1.0f);
            }
            else if (t > 1.0f)
            {
                t = 1.0f;
                s = std::clamp((b - c) / a, 0.0f, 1.0f);
            }
        }
    }
    const float diff[3] = {
        (a0[0] + d1[0] * s) - (b0[0] + d2[0] * t),
        (a0[1] + d1[1] * s) - (b0[1] + d2[1] * t),
        (a0[2] + d1[2] * s) - (b0[2] + d2[2] * t),
    };
    return Dot3(diff, diff);
}

bool IsPointInsideLoopPlane(const float p[3], const std::vector<QrFloat3D> &loop,
                            const float normal[3])
{
    const size_t n = loop.size();
    if (n < 3)
    {
        return false;
    }
    int pos = 0;
    int neg = 0;
    for (size_t i = 0; i < n; i++)
    {
        const float *a = loop[i].data;
        const float *b = loop[(i + 1) % n].data;
        const float edge[3] = { b[0] - a[0], b[1] - a[1], b[2] - a[2] };
        const float toP[3] = { p[0] - a[0], p[1] - a[1], p[2] - a[2] };
        float inward[3] = {};
        Cross3(normal, edge, inward);
        const float d = Dot3(inward, toP);
        if (d > 1.0e-4f)
        {
            pos++;
        }
        else if (d < -1.0e-4f)
        {
            neg++;
        }
        if (pos > 0 && neg > 0)
        {
            return false;
        }
    }
    return pos > 0 || neg > 0;
}

bool EdgeLoopsWithinDistSq(const std::vector<QrFloat3D> &a, const std::vector<QrFloat3D> &b,
                           float maxDistSq)
{
    const size_t na = a.size();
    const size_t nb = b.size();
    if (na < 2 || nb < 2)
    {
        return false;
    }
    for (size_t i = 0; i < na; i++)
    {
        const float *a0 = a[i].data;
        const float *a1 = a[(i + 1) % na].data;
        for (size_t j = 0; j < nb; j++)
        {
            if (SegmentToSegmentDistSq3D(a0, a1, b[j].data, b[(j + 1) % nb].data) <= maxDistSq)
            {
                return true;
            }
        }
    }
    return false;
}

bool VerticesInsideLoopWithinDistSq(const std::vector<QrFloat3D> &pts,
                                    const std::vector<QrFloat3D> &loop, const float loopNormal[3],
                                    float maxDistSq)
{
    if (loop.size() < 3)
    {
        return false;
    }
    for (const QrFloat3D &p : pts)
    {
        const float rel[3] = {
            p.data[0] - loop[0].data[0],
            p.data[1] - loop[0].data[1],
            p.data[2] - loop[0].data[2],
        };
        const float h = Dot3(rel, loopNormal);
        if (h * h <= maxDistSq && IsPointInsideLoopPlane(p.data, loop, loopNormal))
        {
            return true;
        }
    }
    return false;
}

bool LoopPairWithinDistSq(const std::vector<QrFloat3D> &a, const float normalA[3],
                          const std::vector<QrFloat3D> &b, const float normalB[3],
                          float maxDistSq)
{
    if (EdgeLoopsWithinDistSq(a, b, maxDistSq))
    {
        return true;
    }
    if (VerticesInsideLoopWithinDistSq(a, b, normalB, maxDistSq))
    {
        return true;
    }
    return VerticesInsideLoopWithinDistSq(b, a, normalA, maxDistSq);
}

bool ClusterLoopsWithinDist(const std::vector<ClusterPolyLoop> &loopsA,
                            const std::vector<ClusterPolyLoop> &loopsB, float maxDist)
{
    const float maxDistSq = maxDist * maxDist;
    for (const ClusterPolyLoop &la : loopsA)
    {
        for (const ClusterPolyLoop &lb : loopsB)
        {
            if (!AabbBoundsWithinGap(la.boundsMin, la.boundsMax, lb.boundsMin, lb.boundsMax,
                                     maxDist))
            {
                continue;
            }
            if (LoopPairWithinDistSq(la.pts, la.normal, lb.pts, lb.normal, maxDistSq))
            {
                return true;
            }
        }
    }
    return false;
}

bool BrushFacesShareSeam(const BrushDtalCluster &a, const BrushDtalCluster &b,
                         const std::vector<EditorSurfaceFace> &surfaceFaces)
{
    const float touchDistSq = kCompoundFaceTouchUnits * kCompoundFaceTouchUnits;
    for (const ClusterFaceContribution &ma : a.members)
    {
        if (ma.faceIndex >= surfaceFaces.size())
        {
            continue;
        }
        const EditorSurfaceFace &fa = surfaceFaces[ma.faceIndex];
        float minA[3] = {};
        float maxA[3] = {};
        ComputePointsBounds(fa.positions, minA, maxA);
        for (const ClusterFaceContribution &mb : b.members)
        {
            if (ma.faceIndex == mb.faceIndex || mb.faceIndex >= surfaceFaces.size())
            {
                continue;
            }
            const EditorSurfaceFace &fb = surfaceFaces[mb.faceIndex];
            float minB[3] = {};
            float maxB[3] = {};
            ComputePointsBounds(fb.positions, minB, maxB);
            if (!AabbBoundsWithinGap(minA, maxA, minB, maxB, kCompoundFaceTouchUnits))
            {
                continue;
            }
            if (LoopPairWithinDistSq(fa.positions, fa.normal, fb.positions, fb.normal, touchDistSq))
            {
                return true;
            }
        }
    }
    return false;
}

bool AreBrushClustersAdjacentForDirectionalMerge(
    const BrushDtalCluster &a, const BrushDtalCluster &b,
    const std::vector<EditorSurfaceFace> *surfaceFaces)
{
    if (!AabbBoundsWithinGap(a.boundsMin, a.boundsMax, b.boundsMin, b.boundsMax,
                             kCompoundGlowBridgeUnits))
    {
        return false;
    }
    if (ClusterLoopsWithinDist(a.loops, b.loops, kCompoundGlowWeldUnits))
    {
        return true;
    }
    if (surfaceFaces != nullptr &&
        ClusterLoopsWithinDist(a.loops, b.loops, kCompoundGlowBridgeUnits) &&
        BrushFacesShareSeam(a, b, *surfaceFaces))
    {
        return true;
    }
    return false;
}

bool ComputeCombinedDirectionalNormal(const BrushDtalCluster &a, const BrushDtalCluster &b,
                                      float outNormal[3])
{
    float sum[3] = {};
    float areaSum = 0.0f;
    for (const ClusterFaceContribution &m : a.members)
    {
        sum[0] += m.normal[0] * m.area;
        sum[1] += m.normal[1] * m.area;
        sum[2] += m.normal[2] * m.area;
        areaSum += m.area;
    }
    for (const ClusterFaceContribution &m : b.members)
    {
        sum[0] += m.normal[0] * m.area;
        sum[1] += m.normal[1] * m.area;
        sum[2] += m.normal[2] * m.area;
        areaSum += m.area;
    }
    const float len = Length3(sum);
    if (!(areaSum > 0.0f) || !(len > kCompoundNormalSumMinRatio * areaSum))
    {
        return false;
    }
    outNormal[0] = sum[0] / len;
    outNormal[1] = sum[1] / len;
    outNormal[2] = sum[2] / len;
    for (const ClusterFaceContribution &m : a.members)
    {
        if (Dot3(m.normal, outNormal) <= kCompoundMemberMinDot)
        {
            return false;
        }
    }
    for (const ClusterFaceContribution &m : b.members)
    {
        if (Dot3(m.normal, outNormal) <= kCompoundMemberMinDot)
        {
            return false;
        }
    }
    return true;
}

bool CanMergeDirectionalClusters(const BrushDtalCluster &a, const BrushDtalCluster &b,
                                 const std::vector<EditorSurfaceFace> *surfaceFaces)
{
    if (!a.active || !b.active ||
        Dot3(a.light.info.normal.data, b.light.info.normal.data) < kCompoundNormalPairMinDot)
    {
        return false;
    }
    if (!AreBrushClustersAdjacentForDirectionalMerge(a, b, surfaceFaces))
    {
        return false;
    }
    float combined[3] = {};
    return ComputeCombinedDirectionalNormal(a, b, combined);
}

bool CanMergeBrushDtalClusters(const BrushDtalCluster &a, const BrushDtalCluster &b, float maxGap)
{
    if (!a.active || !b.active || Dot3(a.light.info.normal.data, b.light.info.normal.data) < 0.5f)
    {
        return false;
    }
    return AabbBoundsWithinGap(a.boundsMin, a.boundsMax, b.boundsMin, b.boundsMax, maxGap);
}

void BuildTangentBasisFromNormal(const float normal[3], const float hintA[3], float outU[3],
                                 float outV[3])
{
    const float proj = Dot3(hintA, normal);
    for (int k = 0; k < 3; k++)
    {
        outU[k] = hintA[k] - normal[k] * proj;
    }
    if (!Normalize3(outU))
    {
        const float fallback[3] = {
            std::fabs(normal[2]) > 0.9f ? 1.0f : 0.0f,
            0.0f,
            std::fabs(normal[2]) > 0.9f ? 0.0f : 1.0f,
        };
        Cross3(fallback, normal, outU);
        if (!Normalize3(outU))
        {
            outU[0] = 1.0f;
            outU[1] = 0.0f;
            outU[2] = 0.0f;
        }
    }
    Cross3(normal, outU, outV);
    if (!Normalize3(outV))
    {
        outV[0] = 0.0f;
        outV[1] = 1.0f;
        outV[2] = 0.0f;
    }
}

struct AffineFit3D
{
    float A[3] = {};
    float B[3] = {};
    float C[3] = {};
};

struct CoplanarPiece
{
    EditorEmissiveLight light;
    std::vector<QrFloat3D> worldVerts;
    std::vector<QrFloat2D> uvVerts;
    float normal[3] = {};
    float area = 0.0f;
    float boundsMin[3] = {};
    float boundsMax[3] = {};
    uint8_t kind = kCoplanarKindFitted;
    bool hasAffineUv = false;
    bool valid = true;
};

struct CoplanarMergedOutput
{
    EditorEmissiveLight light;
    uint8_t kind = kCoplanarKindFitted;
};

struct Vec2d
{
    double x = 0.0;
    double y = 0.0;
};

struct CoplanarMabrResult
{
    float Q[4][3] = {};
    float uAxis[3] = {};
    float vAxis[3] = {};
    float center[3] = {};
    double spanU = 0.0;
    double spanV = 0.0;
    double area = 0.0;
};

struct CoplanarRect2D
{
    double uAxis[2] = { 1.0, 0.0 };
    double vAxis[2] = { 0.0, 1.0 };
    double uMin = 0.0;
    double uMax = 0.0;
    double vMin = 0.0;
    double vMax = 0.0;
    double area = 0.0;
};

struct CoplanarComponent
{
    std::vector<size_t> members;
    float normal[3] = {};
    float origin[3] = {};
    float sumNormal[3] = {};
    float sumArea = 0.0f;
    size_t refMember = 0;
};

struct CoplanarSubcluster
{
    std::vector<size_t> members;
    float sumArea = 0.0f;
};

double Cross2D(const Vec2d &a, const Vec2d &b, const Vec2d &c)
{
    return (b.x - a.x) * (c.y - a.y) - (b.y - a.y) * (c.x - a.x);
}

void Build2DConvexHull(std::vector<Vec2d> pts, std::vector<Vec2d> &outHull)
{
    outHull.clear();
    std::sort(pts.begin(), pts.end(), [](const Vec2d &a, const Vec2d &b) {
        return a.x < b.x - 1.0e-9 || (std::fabs(a.x - b.x) <= 1.0e-9 && a.y < b.y);
    });
    std::vector<Vec2d> uniquePts;
    uniquePts.reserve(pts.size());
    for (const Vec2d &v : pts)
    {
        if (uniquePts.empty() ||
            std::hypot(v.x - uniquePts.back().x, v.y - uniquePts.back().y) > 1.0e-5)
        {
            uniquePts.push_back(v);
        }
    }
    if (uniquePts.size() < 3)
    {
        return;
    }
    std::vector<Vec2d> lower;
    lower.reserve(uniquePts.size());
    for (const Vec2d &v : uniquePts)
    {
        while (lower.size() >= 2 &&
               Cross2D(lower[lower.size() - 2], lower.back(), v) <= 1.0e-10)
        {
            lower.pop_back();
        }
        lower.push_back(v);
    }
    std::vector<Vec2d> upper;
    upper.reserve(uniquePts.size());
    for (size_t i = uniquePts.size(); i-- > 0;)
    {
        const Vec2d &v = uniquePts[i];
        while (upper.size() >= 2 &&
               Cross2D(upper[upper.size() - 2], upper.back(), v) <= 1.0e-10)
        {
            upper.pop_back();
        }
        upper.push_back(v);
    }
    lower.pop_back();
    upper.pop_back();
    outHull = std::move(lower);
    outHull.insert(outHull.end(), upper.begin(), upper.end());
}

bool ComputeMinimumAreaRect2D(const std::vector<Vec2d> &hull, CoplanarRect2D &out)
{
    if (hull.size() < 3)
    {
        return false;
    }
    double bestArea = std::numeric_limits<double>::infinity();
    CoplanarRect2D best;
    for (size_t i = 0; i < hull.size(); i++)
    {
        const Vec2d &a = hull[i];
        const Vec2d &b = hull[(i + 1) % hull.size()];
        const double dx = b.x - a.x;
        const double dy = b.y - a.y;
        const double len = std::hypot(dx, dy);
        if (!(len > 1.0e-9))
        {
            continue;
        }
        const double ux = dx / len;
        const double uy = dy / len;
        const double vx = -uy;
        const double vy = ux;
        double uMin = 0.0;
        double uMax = 0.0;
        double vMin = 0.0;
        double vMax = 0.0;
        for (size_t k = 0; k < hull.size(); k++)
        {
            const double u = hull[k].x * ux + hull[k].y * uy;
            const double v = hull[k].x * vx + hull[k].y * vy;
            if (k == 0)
            {
                uMin = uMax = u;
                vMin = vMax = v;
            }
            else
            {
                uMin = std::min(uMin, u);
                uMax = std::max(uMax, u);
                vMin = std::min(vMin, v);
                vMax = std::max(vMax, v);
            }
        }
        const double area = (uMax - uMin) * (vMax - vMin);
        if (area < bestArea - 1.0e-9)
        {
            bestArea = area;
            best.uAxis[0] = ux;
            best.uAxis[1] = uy;
            best.vAxis[0] = vx;
            best.vAxis[1] = vy;
            best.uMin = uMin;
            best.uMax = uMax;
            best.vMin = vMin;
            best.vMax = vMax;
            best.area = area;
        }
    }
    if (!(best.area > 1.0e-9) || !std::isfinite(best.area))
    {
        return false;
    }
    out = best;
    return true;
}

bool IsFiniteAffineMap(const float A[3], const float B[3], const float C[3])
{
    for (int a = 0; a < 3; a++)
    {
        if (!std::isfinite(A[a]) || !std::isfinite(B[a]) || !std::isfinite(C[a]))
        {
            return false;
        }
    }
    float cross[3] = {};
    Cross3(A, B, cross);
    const float jacobian = Length3(cross);
    return jacobian > 1.0e-6f && std::isfinite(jacobian);
}

bool InvertAffineUvOnPlane(const float A[3], const float B[3], const float C[3], const float P[3],
                           double outUv[2])
{
    const double a11 = double(A[0]) * A[0] + double(A[1]) * A[1] + double(A[2]) * A[2];
    const double a12 = double(A[0]) * B[0] + double(A[1]) * B[1] + double(A[2]) * B[2];
    const double a22 = double(B[0]) * B[0] + double(B[1]) * B[1] + double(B[2]) * B[2];
    const double det = a11 * a22 - a12 * a12;
    if (!(a11 > 1.0e-12) || !(a22 > 1.0e-12) || !(det > 1.0e-9 * a11 * a22))
    {
        return false;
    }
    const double r[3] = { double(P[0]) - C[0], double(P[1]) - C[1], double(P[2]) - C[2] };
    const double b1 = double(A[0]) * r[0] + double(A[1]) * r[1] + double(A[2]) * r[2];
    const double b2 = double(B[0]) * r[0] + double(B[1]) * r[1] + double(B[2]) * r[2];
    outUv[0] = (a22 * b1 - a12 * b2) / det;
    outUv[1] = (a11 * b2 - a12 * b1) / det;
    return std::isfinite(outUv[0]) && std::isfinite(outUv[1]);
}

void InitCoplanarPieceBounds(CoplanarPiece &piece)
{
    piece.valid = false;
    if (piece.worldVerts.size() < 3 || !Normalize3(piece.normal))
    {
        return;
    }
    if (!(piece.area > 0.0f) || !std::isfinite(piece.area))
    {
        return;
    }
    ComputePointsBounds(piece.worldVerts, piece.boundsMin, piece.boundsMax);
    piece.valid = true;
}

bool PointWithinPlane(const float p[3], const float planeOrigin[3], const float normal[3],
                      float maxDistSq)
{
    const float rel[3] = { p[0] - planeOrigin[0], p[1] - planeOrigin[1], p[2] - planeOrigin[2] };
    const float d = Dot3(rel, normal);
    return d * d <= maxDistSq;
}

bool PieceWithinPlane(const CoplanarPiece &piece, const float planeOrigin[3],
                      const float planeNormal[3], float maxDistSq)
{
    for (const QrFloat3D &p : piece.worldVerts)
    {
        if (!PointWithinPlane(p.data, planeOrigin, planeNormal, maxDistSq))
        {
            return false;
        }
    }
    return true;
}

float DistPointToSegmentSq3D(const float p[3], const float s0[3], const float s1[3])
{
    const float d[3] = { s1[0] - s0[0], s1[1] - s0[1], s1[2] - s0[2] };
    const float lenSq = Dot3(d, d);
    const float rel[3] = { p[0] - s0[0], p[1] - s0[1], p[2] - s0[2] };
    const float t = lenSq > 1.0e-12f ? std::clamp(Dot3(rel, d) / lenSq, 0.0f, 1.0f) : 0.0f;
    const float diff[3] = {
        p[0] - (s0[0] + d[0] * t),
        p[1] - (s0[1] + d[1] * t),
        p[2] - (s0[2] + d[2] * t),
    };
    return Dot3(diff, diff);
}

bool SegmentsOverlapCoplanar(const QrFloat3D &a0v, const QrFloat3D &a1v, const QrFloat3D &b0v,
                             const QrFloat3D &b1v)
{
    const float *a0 = a0v.data;
    const float *a1 = a1v.data;
    const float *b0 = b0v.data;
    const float *b1 = b1v.data;
    const float da[3] = { a1[0] - a0[0], a1[1] - a0[1], a1[2] - a0[2] };
    const float db[3] = { b1[0] - b0[0], b1[1] - b0[1], b1[2] - b0[2] };
    const float lenA = Length3(da);
    const float lenB = Length3(db);
    if (!(lenA > 1.0e-4f) || !(lenB > 1.0e-4f))
    {
        return false;
    }
    const float ua[3] = { da[0] / lenA, da[1] / lenA, da[2] / lenA };
    const float ub[3] = { db[0] / lenB, db[1] / lenB, db[2] / lenB };
    if (std::fabs(Dot3(ua, ub)) < 0.995f)
    {
        return false;
    }
    const float rel0[3] = { b0[0] - a0[0], b0[1] - a0[1], b0[2] - a0[2] };
    const float rel1[3] = { b1[0] - a0[0], b1[1] - a0[1], b1[2] - a0[2] };
    const float t0 = Dot3(rel0, ua);
    const float t1 = Dot3(rel1, ua);
    const float ovStart = std::max(0.0f, std::min(t0, t1));
    const float ovEnd = std::min(lenA, std::max(t0, t1));
    if (ovEnd - ovStart < kDynamicCoplanarMinOverlapUnits)
    {
        return false;
    }
    const float p0[3] = { a0[0] + ua[0] * ovStart, a0[1] + ua[1] * ovStart,
                          a0[2] + ua[2] * ovStart };
    const float p1[3] = { a0[0] + ua[0] * ovEnd, a0[1] + ua[1] * ovEnd, a0[2] + ua[2] * ovEnd };
    const float weldSq = kDynamicCoplanarWeldEps * kDynamicCoplanarWeldEps;
    return DistPointToSegmentSq3D(p0, b0, b1) <= weldSq && DistPointToSegmentSq3D(p1, b0, b1) <= weldSq;
}

bool PiecesShareEdge(const CoplanarPiece &a, const CoplanarPiece &b)
{
    if (!AabbBoundsWithinGap(a.boundsMin, a.boundsMax, b.boundsMin, b.boundsMax,
                             kDynamicCoplanarWeldEps))
    {
        return false;
    }
    const size_t na = a.worldVerts.size();
    const size_t nb = b.worldVerts.size();
    if (na < 3 || nb < 3)
    {
        return false;
    }
    for (size_t i = 0; i < na; i++)
    {
        const QrFloat3D &a0 = a.worldVerts[i];
        const QrFloat3D &a1 = a.worldVerts[(i + 1) % na];
        for (size_t j = 0; j < nb; j++)
        {
            if (SegmentsOverlapCoplanar(a0, a1, b.worldVerts[j], b.worldVerts[(j + 1) % nb]))
            {
                return true;
            }
        }
    }
    return false;
}

bool AffineAxesMatch(const QrTexturedAreaLightUploadInfo &a, const QrTexturedAreaLightUploadInfo &b)
{
    if (!(Length3(a.A.data) > 1.0e-4f) || !(Length3(b.A.data) > 1.0e-4f) ||
        !(Length3(a.B.data) > 1.0e-4f) || !(Length3(b.B.data) > 1.0e-4f))
    {
        return false;
    }
    const float diffA[3] = { b.A.data[0] - a.A.data[0], b.A.data[1] - a.A.data[1],
                             b.A.data[2] - a.A.data[2] };
    const float diffB[3] = { b.B.data[0] - a.B.data[0], b.B.data[1] - a.B.data[1],
                             b.B.data[2] - a.B.data[2] };
    return Length3(diffA) <= kDynamicCoplanarUvAxisEps &&
           Length3(diffB) <= kDynamicCoplanarUvAxisEps;
}

bool ArePiecesUvCompatible(const CoplanarPiece &a, const CoplanarPiece &b, int outShift[2])
{
    outShift[0] = 0;
    outShift[1] = 0;
    const QrTexturedAreaLightUploadInfo &la = a.light.info;
    const QrTexturedAreaLightUploadInfo &lb = b.light.info;
    if (la.material == QR_NO_MATERIAL && lb.material == QR_NO_MATERIAL)
    {
        return true;
    }
    if (la.material != lb.material || !a.hasAffineUv || !b.hasAffineUv || !AffineAxesMatch(la, lb))
    {
        return false;
    }
    const float delta[3] = { lb.C.data[0] - la.C.data[0], lb.C.data[1] - la.C.data[1],
                             lb.C.data[2] - la.C.data[2] };
    const float zeroOrigin[3] = { 0.0f, 0.0f, 0.0f };
    double rawShift[2] = {};
    if (!InvertAffineUvOnPlane(la.A.data, la.B.data, zeroOrigin, delta, rawShift))
    {
        return false;
    }
    if (std::fabs(rawShift[0]) > 1.0e5 || std::fabs(rawShift[1]) > 1.0e5)
    {
        return false;
    }
    const int du = int(std::lround(rawShift[0]));
    const int dv = int(std::lround(rawShift[1]));
    const float expected[3] = {
        la.A.data[0] * float(du) + la.B.data[0] * float(dv),
        la.A.data[1] * float(du) + la.B.data[1] * float(dv),
        la.A.data[2] * float(du) + la.B.data[2] * float(dv),
    };
    const float residual[3] = { delta[0] - expected[0], delta[1] - expected[1],
                                delta[2] - expected[2] };
    if (Length3(residual) > kDynamicCoplanarPlaneEps)
    {
        return false;
    }
    outShift[0] = du;
    outShift[1] = dv;
    return true;
}

bool ComputeMabrForPieces(const std::vector<CoplanarPiece> &pieces,
                          const std::vector<size_t> &members, const float normal[3],
                          const float origin[3], CoplanarMabrResult &out)
{
    if (members.empty())
    {
        return false;
    }
    const float hint[3] = {
        pieces[members[0]].light.info.A.data[0],
        pieces[members[0]].light.info.A.data[1],
        pieces[members[0]].light.info.A.data[2],
    };
    float e1[3] = {};
    float e2[3] = {};
    BuildTangentBasisFromNormal(normal, hint, e1, e2);

    std::vector<Vec2d> pts;
    size_t totalVerts = 0;
    for (size_t idx : members)
    {
        totalVerts += pieces[idx].worldVerts.size();
    }
    pts.reserve(totalVerts);
    double sumH = 0.0;
    double sumWeight = 0.0;
    for (size_t idx : members)
    {
        const CoplanarPiece &piece = pieces[idx];
        double pieceH = 0.0;
        for (const QrFloat3D &p : piece.worldVerts)
        {
            const double rx = double(p.data[0]) - double(origin[0]);
            const double ry = double(p.data[1]) - double(origin[1]);
            const double rz = double(p.data[2]) - double(origin[2]);
            pts.push_back({ rx * e1[0] + ry * e1[1] + rz * e1[2],
                            rx * e2[0] + ry * e2[1] + rz * e2[2] });
            pieceH += rx * normal[0] + ry * normal[1] + rz * normal[2];
        }
        if (!piece.worldVerts.empty())
        {
            sumH += (pieceH / double(piece.worldVerts.size())) * double(piece.area);
            sumWeight += double(piece.area);
        }
    }
    std::vector<Vec2d> hull;
    Build2DConvexHull(std::move(pts), hull);
    CoplanarRect2D rect;
    if (!ComputeMinimumAreaRect2D(hull, rect))
    {
        return false;
    }
    const double shiftH = sumWeight > 1.0e-9 ? (sumH / sumWeight) : 0.0;
    const double u3[3] = {
        rect.uAxis[0] * double(e1[0]) + rect.uAxis[1] * double(e2[0]),
        rect.uAxis[0] * double(e1[1]) + rect.uAxis[1] * double(e2[1]),
        rect.uAxis[0] * double(e1[2]) + rect.uAxis[1] * double(e2[2]),
    };
    const double v3[3] = {
        rect.vAxis[0] * double(e1[0]) + rect.vAxis[1] * double(e2[0]),
        rect.vAxis[0] * double(e1[1]) + rect.vAxis[1] * double(e2[1]),
        rect.vAxis[0] * double(e1[2]) + rect.vAxis[1] * double(e2[2]),
    };
    const double base[3] = {
        double(origin[0]) + shiftH * double(normal[0]),
        double(origin[1]) + shiftH * double(normal[1]),
        double(origin[2]) + shiftH * double(normal[2]),
    };
    const double cornerU[4] = { rect.uMin, rect.uMax, rect.uMax, rect.uMin };
    const double cornerV[4] = { rect.vMin, rect.vMin, rect.vMax, rect.vMax };
    for (int c = 0; c < 4; c++)
    {
        for (int a = 0; a < 3; a++)
        {
            out.Q[c][a] = float(base[a] + cornerU[c] * u3[a] + cornerV[c] * v3[a]);
        }
    }
    const double centerU = 0.5 * (rect.uMin + rect.uMax);
    const double centerV = 0.5 * (rect.vMin + rect.vMax);
    for (int a = 0; a < 3; a++)
    {
        out.uAxis[a] = float(u3[a]);
        out.vAxis[a] = float(v3[a]);
        out.center[a] = float(base[a] + centerU * u3[a] + centerV * v3[a]);
    }
    out.spanU = rect.uMax - rect.uMin;
    out.spanV = rect.vMax - rect.vMin;
    out.area = rect.area;
    return true;
}

bool CanAppendToCoplanarComponent(const std::vector<CoplanarPiece> &pieces,
                                  const CoplanarComponent &comp, size_t candIdx, size_t curIdx,
                                  int outShift[2])
{
    const CoplanarPiece &cand = pieces[candIdx];
    const CoplanarPiece &ref = pieces[comp.refMember];
    const CoplanarPiece &cur = pieces[curIdx];
    if (!cand.valid)
    {
        return false;
    }
    if (Dot3(ref.normal, cand.normal) < kDynamicCoplanarNormalMinDot ||
        Dot3(comp.normal, cand.normal) < kDynamicCoplanarNormalMinDot)
    {
        return false;
    }
    const float planeEpsSq = kDynamicCoplanarPlaneEps * kDynamicCoplanarPlaneEps;
    if (!PieceWithinPlane(cand, comp.origin, comp.normal, planeEpsSq))
    {
        return false;
    }
    if (!PiecesShareEdge(cur, cand))
    {
        return false;
    }
    return ArePiecesUvCompatible(ref, cand, outShift);
}

void UpdateCoplanarComponentPlane(CoplanarComponent &comp, const CoplanarPiece &piece)
{
    comp.sumArea += piece.area;
    for (int a = 0; a < 3; a++)
    {
        comp.sumNormal[a] += piece.normal[a] * piece.area;
    }
    float normalized[3] = { comp.sumNormal[0], comp.sumNormal[1], comp.sumNormal[2] };
    if (Normalize3(normalized))
    {
        std::copy_n(normalized, 3, comp.normal);
    }
}

void CollectCoplanarComponents(const std::vector<CoplanarPiece> &pieces,
                               std::vector<CoplanarComponent> &outComponents)
{
    outComponents.clear();
    std::vector<bool> visited(pieces.size(), false);
    for (size_t start = 0; start < pieces.size(); start++)
    {
        if (visited[start] || !pieces[start].valid)
        {
            continue;
        }
        visited[start] = true;
        CoplanarComponent comp;
        comp.refMember = start;
        comp.members.push_back(start);
        std::copy_n(pieces[start].worldVerts[0].data, 3, comp.origin);
        std::copy_n(pieces[start].normal, 3, comp.normal);
        for (int a = 0; a < 3; a++)
        {
            comp.sumNormal[a] = pieces[start].normal[a] * pieces[start].area;
        }
        comp.sumArea = pieces[start].area;
        for (size_t q = 0; q < comp.members.size(); q++)
        {
            const size_t curIdx = comp.members[q];
            for (size_t candIdx = 0; candIdx < pieces.size(); candIdx++)
            {
                if (visited[candIdx])
                {
                    continue;
                }
                int shift[2] = { 0, 0 };
                if (!CanAppendToCoplanarComponent(pieces, comp, candIdx, curIdx, shift))
                {
                    continue;
                }
                visited[candIdx] = true;
                comp.members.push_back(candIdx);
                UpdateCoplanarComponentPlane(comp, pieces[candIdx]);
            }
        }
        outComponents.push_back(std::move(comp));
    }
}

bool IsFiniteBoundedUv(const double uv[2])
{
    return std::isfinite(uv[0]) && std::isfinite(uv[1]) && std::fabs(uv[0]) <= 1.0e7 &&
           std::fabs(uv[1]) <= 1.0e7;
}

bool FillMergedMaskedUv(const std::vector<CoplanarPiece> &pieces,
                        const std::vector<size_t> &members, const CoplanarMabrResult &mabr,
                        QrTexturedAreaLightUploadInfo &info)
{
    const CoplanarPiece &ref = pieces[members[0]];
    std::vector<QrFloat3D> fitPos;
    std::vector<QrFloat2D> fitUv;
    for (size_t idx : members)
    {
        int sh[2] = { 0, 0 };
        if (!ArePiecesUvCompatible(ref, pieces[idx], sh))
        {
            return false;
        }
        for (size_t k = 0; k < pieces[idx].uvVerts.size(); k++)
        {
            fitPos.push_back(pieces[idx].worldVerts[k]);
            fitUv.push_back({ { float(double(pieces[idx].uvVerts[k].data[0]) + sh[0]),
                                float(double(pieces[idx].uvVerts[k].data[1]) + sh[1]) } });
        }
    }
    AffineFit3D fit;
    if (!FitFaceUvToPosition(fitPos, fitUv, fit.A, fit.B, fit.C) ||
        !IsFiniteAffineMap(fit.A, fit.B, fit.C))
    {
        return false;
    }
    double uvQ[4][2] = {};
    for (int c = 0; c < 4; c++)
    {
        if (!InvertAffineUvOnPlane(fit.A, fit.B, fit.C, mabr.Q[c], uvQ[c]) ||
            !IsFiniteBoundedUv(uvQ[c]))
        {
            return false;
        }
    }
    const double crossUv = (uvQ[1][0] - uvQ[0][0]) * (uvQ[3][1] - uvQ[0][1]) -
                           (uvQ[1][1] - uvQ[0][1]) * (uvQ[3][0] - uvQ[0][0]);
    if (!(std::fabs(crossUv) > 1.0e-9))
    {
        return false;
    }
    int order[4] = { 0, 1, 2, 3 };
    if (crossUv < 0.0)
    {
        order[1] = 3;
        order[3] = 1;
    }
    std::copy_n(fit.A, 3, info.A.data);
    std::copy_n(fit.B, 3, info.B.data);
    std::copy_n(fit.C, 3, info.C.data);
    for (int k = 0; k < 4; k++)
    {
        info.uvVerts[k] = { float(uvQ[order[k]][0]), float(uvQ[order[k]][1]) };
    }
    return true;
}

void SummarizeCoplanarMembers(const std::vector<CoplanarPiece> &pieces,
                              const std::vector<size_t> &members, float &outSumArea,
                              float &outSumPower, uint32_t &outFallbackCluster)
{
    outSumArea = 0.0f;
    outSumPower = 0.0f;
    outFallbackCluster = QR_CLUSTER_NONE;
    for (size_t idx : members)
    {
        outSumArea += pieces[idx].area;
        outSumPower += pieces[idx].light.power;
        const uint32_t cluster = pieces[idx].light.cluster;
        if (outFallbackCluster == QR_CLUSTER_NONE && cluster != 0u && cluster != QR_CLUSTER_NONE)
        {
            outFallbackCluster = cluster;
        }
    }
}

bool BuildMergedCoplanarLight(const std::vector<CoplanarPiece> &pieces,
                              const std::vector<size_t> &members, const float normal[3],
                              const float origin[3], EditorEmissiveLight &outLight)
{
    if (members.size() < 2)
    {
        return false;
    }
    CoplanarMabrResult mabr;
    if (!ComputeMabrForPieces(pieces, members, normal, origin, mabr))
    {
        return false;
    }
    float sumArea = 0.0f;
    float sumPower = 0.0f;
    uint32_t fallbackCluster = QR_CLUSTER_NONE;
    SummarizeCoplanarMembers(pieces, members, sumArea, sumPower, fallbackCluster);
    if (!(mabr.area > 1.0e-9) || !(sumArea > 0.0f) ||
        float(sumArea / mabr.area) < kDynamicCoplanarMinFillRatio)
    {
        return false;
    }
    EditorEmissiveLight light = pieces[members[0]].light;
    std::copy_n(normal, 3, light.info.normal.data);
    light.info.area = sumArea;
    light.power = sumPower;
    std::copy_n(mabr.center, 3, light.center);
    light.info.fit = 1;
    light.info.numVerts = 4;
    for (int k = 0; k < MAX_TEXTURED_AREA_LIGHT_VERTS; k++)
    {
        light.info.uvVerts[k] = { 0.0f, 0.0f };
    }
    if (light.info.material != QR_NO_MATERIAL)
    {
        if (!FillMergedMaskedUv(pieces, members, mabr, light.info))
        {
            return false;
        }
    }
    else
    {
        const float spanU = float(mabr.spanU);
        const float spanV = float(mabr.spanV);
        for (int a = 0; a < 3; a++)
        {
            light.info.A.data[a] = mabr.uAxis[a] * spanU;
            light.info.B.data[a] = mabr.vAxis[a] * spanV;
        }
        std::copy_n(mabr.Q[0], 3, light.info.C.data);
        light.info.uvVerts[0] = { 0.0f, 0.0f };
        light.info.uvVerts[1] = { 1.0f, 0.0f };
        light.info.uvVerts[2] = { 1.0f, 1.0f };
        light.info.uvVerts[3] = { 0.0f, 1.0f };
    }
    if (light.cluster == 0u || light.cluster == QR_CLUSTER_NONE)
    {
        light.cluster = fallbackCluster;
    }
    outLight = light;
    return true;
}

bool SubclustersShareEdge(const std::vector<CoplanarPiece> &pieces, const CoplanarSubcluster &a,
                          const CoplanarSubcluster &b)
{
    for (size_t ia : a.members)
    {
        for (size_t ib : b.members)
        {
            if (PiecesShareEdge(pieces[ia], pieces[ib]))
            {
                return true;
            }
        }
    }
    return false;
}

bool FindBestCoplanarSubmerge(const std::vector<CoplanarPiece> &pieces,
                              const std::vector<CoplanarSubcluster> &subs,
                              const CoplanarComponent &comp, size_t &outI, size_t &outJ)
{
    outI = size_t(-1);
    outJ = size_t(-1);
    float bestFill = -1.0f;
    double bestArea = -1.0;
    std::vector<size_t> combined;
    for (size_t i = 0; i < subs.size(); i++)
    {
        for (size_t j = i + 1; j < subs.size(); j++)
        {
            if (!SubclustersShareEdge(pieces, subs[i], subs[j]))
            {
                continue;
            }
            combined.clear();
            combined.insert(combined.end(), subs[i].members.begin(), subs[i].members.end());
            combined.insert(combined.end(), subs[j].members.begin(), subs[j].members.end());
            CoplanarMabrResult mabr;
            if (!ComputeMabrForPieces(pieces, combined, comp.normal, comp.origin, mabr))
            {
                continue;
            }
            const float sumArea = subs[i].sumArea + subs[j].sumArea;
            const float fill = sumArea / float(mabr.area);
            if (fill < kDynamicCoplanarMinFillRatio)
            {
                continue;
            }
            if (fill > bestFill + 1.0e-4f ||
                (std::fabs(fill - bestFill) <= 1.0e-4f && mabr.area > bestArea))
            {
                bestFill = fill;
                bestArea = mabr.area;
                outI = i;
                outJ = j;
            }
        }
    }
    return outI != size_t(-1) && outJ != size_t(-1);
}

void SplitAndEmitCoplanarComponent(const std::vector<CoplanarPiece> &pieces,
                                   const CoplanarComponent &comp, float minArea,
                                   std::vector<CoplanarMergedOutput> &outOutputs)
{
    std::vector<CoplanarSubcluster> subs;
    subs.reserve(comp.members.size());
    for (size_t idx : comp.members)
    {
        CoplanarSubcluster sub;
        sub.members.push_back(idx);
        sub.sumArea = pieces[idx].area;
        subs.push_back(std::move(sub));
    }
    size_t mergeI = 0;
    size_t mergeJ = 0;
    while (FindBestCoplanarSubmerge(pieces, subs, comp, mergeI, mergeJ))
    {
        subs[mergeI].members.insert(subs[mergeI].members.end(), subs[mergeJ].members.begin(),
                                    subs[mergeJ].members.end());
        subs[mergeI].sumArea += subs[mergeJ].sumArea;
        subs.erase(subs.begin() + ptrdiff_t(mergeJ));
    }
    for (const CoplanarSubcluster &sub : subs)
    {
        if (sub.members.size() >= 2)
        {
            EditorEmissiveLight merged;
            if (BuildMergedCoplanarLight(pieces, sub.members, comp.normal, comp.origin, merged))
            {
                if (!(minArea > 0.0f) || merged.info.area > minArea)
                {
                    outOutputs.push_back({ merged, pieces[sub.members[0]].kind });
                }
                continue;
            }
        }
        for (size_t idx : sub.members)
        {
            const CoplanarPiece &piece = pieces[idx];
            if (!(minArea > 0.0f) || piece.light.info.area > minArea)
            {
                outOutputs.push_back({ piece.light, piece.kind });
            }
        }
    }
}

void BuildMergedCoplanarPieces(const std::vector<CoplanarPiece> &pieces, float minArea,
                               std::vector<CoplanarMergedOutput> &outOutputs)
{
    outOutputs.clear();
    std::vector<CoplanarComponent> components;
    CollectCoplanarComponents(pieces, components);
    for (const CoplanarPiece &p : pieces)
    {
        if (!p.valid && (!(minArea > 0.0f) || p.light.info.area > minArea))
        {
            outOutputs.push_back({ p.light, p.kind });
        }
    }
    for (const CoplanarComponent &comp : components)
    {
        if (comp.members.size() == 1)
        {
            const CoplanarPiece &p = pieces[comp.members[0]];
            if (!(minArea > 0.0f) || p.light.info.area > minArea)
            {
                outOutputs.push_back({ p.light, p.kind });
            }
            continue;
        }
        EditorEmissiveLight merged;
        if (BuildMergedCoplanarLight(pieces, comp.members, comp.normal, comp.origin, merged))
        {
            if (!(minArea > 0.0f) || merged.info.area > minArea)
            {
                outOutputs.push_back({ merged, pieces[comp.members[0]].kind });
            }
            continue;
        }
        SplitAndEmitCoplanarComponent(pieces, comp, minArea, outOutputs);
    }
}

void ComputeClusterTangentExtents(const std::vector<QrFloat3D> &corners, const float center[3],
                                  const float uAxis[3], const float vAxis[3], float outBounds[4])
{
    for (size_t i = 0; i < corners.size(); i++)
    {
        const float rel[3] = {
            corners[i].data[0] - center[0],
            corners[i].data[1] - center[1],
            corners[i].data[2] - center[2],
        };
        const float du = Dot3(rel, uAxis);
        const float dv = Dot3(rel, vAxis);
        if (i == 0)
        {
            outBounds[0] = du;
            outBounds[1] = du;
            outBounds[2] = dv;
            outBounds[3] = dv;
            continue;
        }
        outBounds[0] = std::min(outBounds[0], du);
        outBounds[1] = std::max(outBounds[1], du);
        outBounds[2] = std::min(outBounds[2], dv);
        outBounds[3] = std::max(outBounds[3], dv);
    }
}

void SelectClusterUvRect(const EditorMaterialEmission &emission, const BrushDtalCluster &dst,
                         float outUv[4])
{
    if (emission.hasGlow)
    {
        outUv[0] = emission.glowUvMin[0];
        outUv[1] = emission.glowUvMax[0];
        outUv[2] = emission.glowUvMin[1];
        outUv[3] = emission.glowUvMax[1];
        return;
    }
    const float spanU = dst.uvMax[0] - dst.uvMin[0];
    const float spanV = dst.uvMax[1] - dst.uvMin[1];
    const float domSpanU = dst.dominantUvMax[0] - dst.dominantUvMin[0];
    const float domSpanV = dst.dominantUvMax[1] - dst.dominantUvMin[1];
    if (dst.hasAngledFaces &&
        (spanU > kCompoundUvSingleTileMaxSpan || spanV > kCompoundUvSingleTileMaxSpan) &&
        domSpanU > 1.0e-4f && domSpanV > 1.0e-4f)
    {
        outUv[0] = dst.dominantUvMin[0];
        outUv[1] = dst.dominantUvMax[0];
        outUv[2] = dst.dominantUvMin[1];
        outUv[3] = dst.dominantUvMax[1];
        return;
    }
    if (spanU > 1.0e-4f && spanV > 1.0e-4f)
    {
        outUv[0] = dst.uvMin[0];
        outUv[1] = dst.uvMax[0];
        outUv[2] = dst.uvMin[1];
        outUv[3] = dst.uvMax[1];
        return;
    }
    outUv[0] = 0.0f;
    outUv[1] = 1.0f;
    outUv[2] = 0.0f;
    outUv[3] = 1.0f;
}

void ResolveMergedPlaneCenterAndCluster(const EditorScene *scene, BrushDtalCluster &dst)
{
    const float areaSum = std::max(dst.light.info.area, 1.0e-4f);
    const float avgCenter[3] = {
        dst.centroidSum[0] / areaSum,
        dst.centroidSum[1] / areaSum,
        dst.centroidSum[2] / areaSum,
    };

    float hMin = 0.0f;
    float hMax = 0.0f;
    const float *normal = dst.light.info.normal.data;
    for (size_t i = 0; i < dst.worldCorners.size(); i++)
    {
        const float rel[3] = {
            dst.worldCorners[i].data[0] - avgCenter[0],
            dst.worldCorners[i].data[1] - avgCenter[1],
            dst.worldCorners[i].data[2] - avgCenter[2],
        };
        const float h = Dot3(rel, normal);
        hMin = i == 0 ? h : std::min(hMin, h);
        hMax = i == 0 ? h : std::max(hMax, h);
    }

    const float shift = (hMax - hMin > kCompoundNonPlanarSpanEps)
                            ? (hMax + kCompoundFrontClearanceUnits)
                            : 0.0f;
    for (int k = 0; k < 3; k++)
    {
        dst.light.center[k] = avgCenter[k] + normal[k] * shift;
    }

    if (scene != nullptr && scene->worldClusters.numLeafs > 0)
    {
        const uint32_t shiftedCluster = ResolveEditorLightCluster(*scene, dst.light.center);
        if (shiftedCluster != 0u && shiftedCluster != QR_CLUSTER_NONE)
        {
            dst.light.cluster = shiftedCluster;
        }
    }
}

void RebuildMergedClusterQuad(const EditorMaterialEmission &emission, const EditorScene *scene,
                              BrushDtalCluster &dst)
{
    if (dst.worldCorners.empty())
    {
        return;
    }
    ResolveMergedPlaneCenterAndCluster(scene, dst);

    float uAxis[3] = {};
    float vAxis[3] = {};
    BuildTangentBasisFromNormal(dst.light.info.normal.data, dst.light.info.A.data, uAxis, vAxis);

    float bounds[4] = {};
    ComputeClusterTangentExtents(dst.worldCorners, dst.light.center, uAxis, vAxis, bounds);

    float uv[4] = {};
    SelectClusterUvRect(emission, dst, uv);

    const float spanU = std::max(bounds[1] - bounds[0], 1.0e-2f);
    const float spanV = std::max(bounds[3] - bounds[2], 1.0e-2f);
    const float duUv = std::max(uv[1] - uv[0], 1.0e-4f);
    const float dvUv = std::max(uv[3] - uv[2], 1.0e-4f);

    for (int k = 0; k < 3; k++)
    {
        dst.light.info.A.data[k] = uAxis[k] * (spanU / duUv);
        dst.light.info.B.data[k] = vAxis[k] * (spanV / dvUv);
        const float p0 = dst.light.center[k] + uAxis[k] * bounds[0] + vAxis[k] * bounds[2];
        dst.light.info.C.data[k] =
            p0 - dst.light.info.A.data[k] * uv[0] - dst.light.info.B.data[k] * uv[2];
    }

    dst.light.info.numVerts = 4;
    dst.light.info.uvVerts[0] = { uv[0], uv[2] };
    dst.light.info.uvVerts[1] = { uv[1], uv[2] };
    dst.light.info.uvVerts[2] = { uv[1], uv[3] };
    dst.light.info.uvVerts[3] = { uv[0], uv[3] };
    dst.light.info.fit = 1;
}

void MergeTwoBrushDtalClusters(const EditorMaterialEmission &emission, const EditorScene *scene,
                               BrushDtalCluster &dst, const BrushDtalCluster &src)
{
    const float areaSum = std::max(dst.light.info.area + src.light.info.area, 1.0e-4f);
    if (Dot3(dst.light.info.normal.data, src.light.info.normal.data) < kCompoundAngledDotThreshold)
    {
        dst.hasAngledFaces = true;
    }
    dst.hasAngledFaces = dst.hasAngledFaces || src.hasAngledFaces;

    for (int axis = 0; axis < 3; axis++)
    {
        dst.centroidSum[axis] += src.centroidSum[axis];
        dst.boundsMin[axis] = std::min(dst.boundsMin[axis], src.boundsMin[axis]);
        dst.boundsMax[axis] = std::max(dst.boundsMax[axis], src.boundsMax[axis]);
    }

    if (src.dominantArea > dst.dominantArea)
    {
        std::copy_n(src.dominantUvMin, 2, dst.dominantUvMin);
        std::copy_n(src.dominantUvMax, 2, dst.dominantUvMax);
        dst.dominantArea = src.dominantArea;
    }

    dst.members.insert(dst.members.end(), src.members.begin(), src.members.end());
    dst.loops.insert(dst.loops.end(), src.loops.begin(), src.loops.end());
    dst.worldCorners.insert(dst.worldCorners.end(), src.worldCorners.begin(),
                            src.worldCorners.end());

    float combinedNormal[3] = {};
    if (ComputeCombinedDirectionalNormal(dst, BrushDtalCluster{}, combinedNormal))
    {
        std::copy_n(combinedNormal, 3, dst.light.info.normal.data);
    }

    dst.uvMin[0] = std::min(dst.uvMin[0], src.uvMin[0]);
    dst.uvMin[1] = std::min(dst.uvMin[1], src.uvMin[1]);
    dst.uvMax[0] = std::max(dst.uvMax[0], src.uvMax[0]);
    dst.uvMax[1] = std::max(dst.uvMax[1], src.uvMax[1]);

    dst.light.info.area = areaSum;
    dst.light.power += src.light.power;
    if (dst.light.cluster == 0u || dst.light.cluster == QR_CLUSTER_NONE)
    {
        dst.light.cluster = src.light.cluster;
    }
    RebuildMergedClusterQuad(emission, scene, dst);
}

bool FindBestDirectionalMergePair(const std::vector<BrushDtalCluster> &clusters,
                                  const std::vector<EditorSurfaceFace> *surfaceFaces, size_t &outA,
                                  size_t &outB)
{
    outA = size_t(-1);
    outB = size_t(-1);
    float bestDot = -2.0f;
    float bestAreaSum = -1.0f;
    for (size_t i = 0; i < clusters.size(); i++)
    {
        if (!clusters[i].active)
        {
            continue;
        }
        for (size_t j = i + 1; j < clusters.size(); j++)
        {
            if (!CanMergeDirectionalClusters(clusters[i], clusters[j], surfaceFaces))
            {
                continue;
            }
            const float d = Dot3(clusters[i].light.info.normal.data,
                                 clusters[j].light.info.normal.data);
            const float areaSum = clusters[i].light.info.area + clusters[j].light.info.area;
            if (d > bestDot + 1.0e-4f || (std::fabs(d - bestDot) <= 1.0e-4f && areaSum > bestAreaSum))
            {
                bestDot = d;
                bestAreaSum = areaSum;
                outA = i;
                outB = j;
            }
        }
    }
    return outA != size_t(-1) && outB != size_t(-1);
}

void MergeDirectionalBrushClusters(const EditorMaterialEmission &emission, const EditorScene *scene,
                                   const std::vector<EditorSurfaceFace> *surfaceFaces,
                                   std::vector<BrushDtalCluster> &clusters)
{
    size_t idxA = 0;
    size_t idxB = 0;
    while (FindBestDirectionalMergePair(clusters, surfaceFaces, idxA, idxB))
    {
        MergeTwoBrushDtalClusters(emission, scene, clusters[idxA], clusters[idxB]);
        clusters[idxB].active = false;
    }
}

size_t FindNearestMergePartner(const std::vector<BrushDtalCluster> &clusters, size_t idx,
                               float maxGap)
{
    float minDistSq = std::numeric_limits<float>::infinity();
    size_t partner = size_t(-1);
    const BrushDtalCluster &c = clusters[idx];
    for (size_t j = 0; j < clusters.size(); j++)
    {
        if (idx == j || !CanMergeBrushDtalClusters(c, clusters[j], maxGap))
        {
            continue;
        }
        const float dx = clusters[j].light.center[0] - c.light.center[0];
        const float dy = clusters[j].light.center[1] - c.light.center[1];
        const float dz = clusters[j].light.center[2] - c.light.center[2];
        const float distSq = dx * dx + dy * dy + dz * dz;
        if (distSq < minDistSq)
        {
            minDistSq = distSq;
            partner = j;
        }
    }
    return partner;
}

bool FindBestDtalMergePair(const std::vector<BrushDtalCluster> &clusters, float targetArea,
                           bool groupAll, float maxGap, size_t &outA, size_t &outB)
{
    outA = size_t(-1);
    outB = size_t(-1);
    float bestArea = std::numeric_limits<float>::infinity();
    for (size_t i = 0; i < clusters.size(); i++)
    {
        const BrushDtalCluster &c = clusters[i];
        if (!c.active || (!groupAll && !(c.light.info.area < targetArea)) ||
            !(c.light.info.area < bestArea))
        {
            continue;
        }
        const size_t partner = FindNearestMergePartner(clusters, i, maxGap);
        if (partner != size_t(-1))
        {
            bestArea = c.light.info.area;
            outA = i;
            outB = partner;
        }
    }
    return outA != size_t(-1) && outB != size_t(-1);
}

void AppendBrushClusterOrProxy(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                               BrushDtalCluster &cluster, DtalCollectState &state)
{
    if (!cluster.active)
    {
        return;
    }

    const float area = cluster.light.info.area;
    if (spec.dtalMinArea > 0.0f && area < spec.dtalMinArea)
    {
        const float proxyFloor = std::min(spec.dtalMinArea, spec.dtalProxyMinArea);
        if (spec.dtalProxy && area > 0.0f && area >= proxyFloor)
        {
            const float weightedCenter[3] = {
                cluster.light.center[0] * area,
                cluster.light.center[1] * area,
                cluster.light.center[2] * area,
            };
            const ProxyLightInput proxyIn{
                surfaceIndex,
                cluster.firstFaceIndex,
                cluster.light.info.normal.data,
                weightedCenter,
                area,
            };
            AppendProxyLightForFace(spec, proxyIn, state.scene, state.proxies);
        }
        return;
    }

    RecordEmissiveLightPiece(cluster.light, cluster.kind, state.lights, state.counts);
}

void EmitSurfaceBrushDtalClusters(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                                  const EditorSurface &surface,
                                  std::vector<BrushDtalCluster> &clusters, DtalCollectState &state)
{
    const bool directionalMode =
        spec.projector || (spec.angleOuter > 0.0f && spec.angleOuter <= kDirectionalMaxOuterAngle);
    if (directionalMode)
    {
        MergeDirectionalBrushClusters(spec.emission, &state.scene, &surface.faces, clusters);
    }

    const float targetArea = std::max(spec.dtalMinArea, spec.materialMinArea);
    const bool groupAll = spec.dtalGroups > 0;
    const float maxGap =
        (spec.dtalGroups >= 2)
            ? std::max(16.0f, spec.dtalSpacing)
            : ((spec.dtalGroups == 1) ? std::clamp(spec.dtalSpacing * 0.25f, 8.0f, 48.0f) : 16.0f);

    if (targetArea > 0.0f || groupAll)
    {
        size_t idxA = 0;
        size_t idxB = 0;
        while (FindBestDtalMergePair(clusters, targetArea, groupAll, maxGap, idxA, idxB))
        {
            MergeTwoBrushDtalClusters(spec.emission, &state.scene, clusters[idxA], clusters[idxB]);
            clusters[idxB].active = false;
        }
    }

    for (BrushDtalCluster &cluster : clusters)
    {
        AppendBrushClusterOrProxy(spec, surfaceIndex, cluster, state);
    }
}

bool IsSurfaceFaceDtalEnabled(const DtalCollectState &state, size_t surfaceIndex, size_t faceIndex)
{
    if (state.isFaceDtalEnabled == nullptr || !(*state.isFaceDtalEnabled))
    {
        return true;
    }
    return (*state.isFaceDtalEnabled)(surfaceIndex, faceIndex);
}

bool AllowsAliasModelDtal(const SurfaceEmissiveSpec &spec)
{
    if (!spec.allowModelDtal)
    {
        return false;
    }
    if (spec.explicitDtal)
    {
        return true;
    }
    return (spec.masked || spec.emission.uniform) && spec.emission.meanBase > 0.0f;
}

void CollectBrushEmissiveFacePieces(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                                    const EditorSurfaceFace &face, size_t faceIndex,
                                    std::vector<EditorEmissiveLight> &scratch,
                                    std::vector<BrushDtalCluster> &brushClusters)
{
    scratch.clear();
    EditorDtalBuildCounts faceCounts;
    CollectFaceEmissiveLights(spec, surfaceIndex, face, scratch, faceCounts);
    uint8_t kind = 0;
    if (faceCounts.glowClipped > 0)
    {
        kind = 1;
    }
    else if (faceCounts.squared > 0)
    {
        kind = 2;
    }
    for (const EditorEmissiveLight &piece : scratch)
    {
        BrushDtalCluster cluster;
        InitBrushDtalCluster(piece, kind, faceIndex, cluster);
        brushClusters.push_back(std::move(cluster));
    }
}

void AppendSurfaceEmissiveFaces(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                                const EditorSurface &surface, DtalCollectState &state)
{
    std::vector<BrushDtalCluster> brushClusters;
    std::vector<EditorEmissiveLight> scratch;

    for (size_t faceIndex = 0; faceIndex < surface.faces.size(); faceIndex++)
    {
        if (!IsSurfaceFaceDtalEnabled(state, surfaceIndex, faceIndex))
        {
            continue;
        }
        const EditorSurfaceFace &face = surface.faces[faceIndex];
        if (!IsDtalAliasModelFace(spec, face))
        {
            CollectBrushEmissiveFacePieces(spec, surfaceIndex, face, faceIndex, scratch,
                                           brushClusters);
            continue;
        }
        if (!AllowsAliasModelDtal(spec))
        {
            continue;
        }
        auto [it, inserted] =
            state.aliasGroupIndex.emplace(face.aliasInstanceId, state.aliasGroups.size());
        if (inserted)
        {
            state.aliasGroups.push_back(
                AliasInstanceGroup{ face.aliasInstanceId, spec.aliasMaxPolys, {} });
        }
        CollectAliasFacePieces(spec, surfaceIndex, face, state.aliasGroups[it->second].pieces);
    }

    if (!brushClusters.empty())
    {
        EmitSurfaceBrushDtalClusters(spec, surfaceIndex, surface, brushClusters, state);
    }
}

bool NearFloatRel(float a, float b)
{
    return std::fabs(a - b) <= 1.0e-4f * (1.0f + std::fabs(a) + std::fabs(b));
}

bool NearVec3Rel(const float a[3], const float b[3])
{
    return NearFloatRel(a[0], b[0]) && NearFloatRel(a[1], b[1]) && NearFloatRel(a[2], b[2]);
}

bool SameAliasBucketKey(const AliasPieceCandidate &a, const AliasPieceCandidate &b)
{
    const QrTexturedAreaLightUploadInfo &la = a.light.info;
    const QrTexturedAreaLightUploadInfo &lb = b.light.info;
    return la.material == lb.material && (la.projector > 0.5f) == (lb.projector > 0.5f) &&
           std::fabs(la.angleOuter - lb.angleOuter) <= 1.0e-4f &&
           la.lightShafts == lb.lightShafts && a.emission.hasGlow == b.emission.hasGlow;
}

bool SameAliasNonDirBucketKey(const AliasPieceCandidate &a, const AliasPieceCandidate &b)
{
    const QrTexturedAreaLightUploadInfo &la = a.light.info;
    const QrTexturedAreaLightUploadInfo &lb = b.light.info;
    return la.material == lb.material && (la.projector > 0.5f) == (lb.projector > 0.5f) &&
           NearFloatRel(la.angleInner, lb.angleInner) &&
           NearFloatRel(la.angleOuter, lb.angleOuter) && la.lightShafts == lb.lightShafts &&
           NearFloatRel(la.lightShaftsPower, lb.lightShaftsPower) &&
           NearFloatRel(la.lightShaftsDistance, lb.lightShaftsDistance) &&
           NearFloatRel(la.lightShaftsFalloff, lb.lightShaftsFalloff) &&
           NearFloatRel(la.meanEmiss, lb.meanEmiss) && NearVec3Rel(la.color.data, lb.color.data) &&
           a.emission.hasGlow == b.emission.hasGlow;
}

bool BuildCoplanarPieceFromAlias(const AliasPieceCandidate &cand, CoplanarPiece &out)
{
    const QrTexturedAreaLightUploadInfo &info = cand.light.info;
    const int n = std::clamp(info.numVerts, 0, MAX_TEXTURED_AREA_LIGHT_VERTS);
    if (n < 3)
    {
        return false;
    }
    out = {};
    out.light = cand.light;
    out.kind = cand.kind;
    std::copy_n(info.normal.data, 3, out.normal);
    out.area = info.area;
    out.hasAffineUv = (cand.kind != kCoplanarKindSquared) &&
                      IsFiniteAffineMap(info.A.data, info.B.data, info.C.data);
    out.worldVerts.reserve(size_t(n));
    out.uvVerts.reserve(size_t(n));
    for (int k = 0; k < n; k++)
    {
        const QrFloat2D uv = info.uvVerts[k];
        out.uvVerts.push_back(uv);
        out.worldVerts.push_back(
            { { info.C.data[0] + info.A.data[0] * uv.data[0] + info.B.data[0] * uv.data[1],
                info.C.data[1] + info.A.data[1] * uv.data[0] + info.B.data[1] * uv.data[1],
                info.C.data[2] + info.A.data[2] * uv.data[0] + info.B.data[2] * uv.data[1] } });
    }
    InitCoplanarPieceBounds(out);
    return out.valid;
}

void MergeAliasCoplanarBucket(std::vector<AliasPieceCandidate> &bucket)
{
    if (bucket.size() <= 1)
    {
        return;
    }
    const EditorMaterialEmission bucketEmission = bucket[0].emission;
    std::vector<CoplanarPiece> pieces;
    pieces.reserve(bucket.size());
    for (const AliasPieceCandidate &cand : bucket)
    {
        CoplanarPiece piece;
        if (!BuildCoplanarPieceFromAlias(cand, piece))
        {
            piece = {};
            piece.light = cand.light;
            piece.kind = cand.kind;
            piece.valid = false;
        }
        pieces.push_back(std::move(piece));
    }
    std::vector<CoplanarMergedOutput> outputs;
    BuildMergedCoplanarPieces(pieces, 0.0f, outputs);
    bucket.clear();
    bucket.reserve(outputs.size());
    for (const CoplanarMergedOutput &out : outputs)
    {
        bucket.push_back({ out.light, out.kind, bucketEmission });
    }
}

void MergeAliasDirectionalGroup(std::vector<AliasPieceCandidate> &pieces)
{
    std::vector<AliasPieceCandidate> merged;
    merged.reserve(pieces.size());
    std::vector<bool> consumed(pieces.size(), false);

    for (size_t i = 0; i < pieces.size(); i++)
    {
        if (consumed[i])
        {
            continue;
        }
        if (!IsDirectionalConeLight(pieces[i].light.info))
        {
            std::vector<AliasPieceCandidate> bucket;
            for (size_t j = i; j < pieces.size(); j++)
            {
                if (!consumed[j] && SameAliasNonDirBucketKey(pieces[i], pieces[j]))
                {
                    consumed[j] = true;
                    bucket.push_back(pieces[j]);
                }
            }
            MergeAliasCoplanarBucket(bucket);
            for (const AliasPieceCandidate &cand : bucket)
            {
                merged.push_back(cand);
            }
            continue;
        }

        std::vector<BrushDtalCluster> bucket;
        for (size_t j = i; j < pieces.size(); j++)
        {
            if (!consumed[j] && SameAliasBucketKey(pieces[i], pieces[j]))
            {
                consumed[j] = true;
                BrushDtalCluster c;
                InitBrushDtalCluster(pieces[j].light, pieces[j].kind, j, c);
                bucket.push_back(std::move(c));
            }
        }
        MergeDirectionalBrushClusters(pieces[i].emission, nullptr, nullptr, bucket);
        for (const BrushDtalCluster &c : bucket)
        {
            if (c.active)
            {
                merged.push_back({ c.light, c.kind, pieces[i].emission });
            }
        }
    }
    pieces = std::move(merged);
}

void AppendCappedAliasInstanceLights(std::vector<AliasInstanceGroup> &aliasGroups,
                                     int32_t modelBudget,
                                     std::vector<EditorEmissiveLight> &outLights,
                                     EditorDtalBuildCounts &counts,
                                     std::vector<uint32_t> &outQualifiedAliasIds)
{
    int32_t remainingBudget = std::max<int32_t>(0, modelBudget);
    for (AliasInstanceGroup &group : aliasGroups)
    {
        if (remainingBudget <= 0 || group.maxPolys <= 0 || group.pieces.empty())
        {
            continue;
        }
        MergeAliasDirectionalGroup(group.pieces);
        std::stable_sort(group.pieces.begin(), group.pieces.end(),
                         [](const AliasPieceCandidate &a, const AliasPieceCandidate &b) {
                             return a.light.info.area > b.light.info.area;
                         });

        const int32_t takeCount =
            std::min<int32_t>(int32_t(group.pieces.size()), std::min(group.maxPolys, remainingBudget));
        if (takeCount > 0)
        {
            outQualifiedAliasIds.push_back(group.aliasInstanceId);
        }
        for (int32_t i = 0; i < takeCount; i++)
        {
            RecordEmissiveLightPiece(group.pieces[size_t(i)].light, group.pieces[size_t(i)].kind,
                                     outLights, counts);
            remainingBudget--;
        }
    }
}

void CollectAliasBases(const EditorScene &scene, const EditorMaterialTable &materials,
                       const EditorRenderSettings &settings,
                       const std::vector<uint32_t> &qualifiedAliasIds,
                       std::vector<EditorGeneratedLightBase> &outBases)
{
    if (!(settings.truelight < 2.0f))
    {
        return;
    }

    for (const EditorAliasInstance &inst : scene.aliasInstances)
    {
        if (inst.uniqueID == 0 ||
            std::find(qualifiedAliasIds.begin(), qualifiedAliasIds.end(), inst.aliasInstanceId) !=
                qualifiedAliasIds.end())
        {
            continue;
        }
        if (settings.truelight > 0.0f && settings.levelLights &&
            IsLevelLightModelTexture(inst.textureName))
        {
            continue;
        }
        int32_t matIdx = materials.IndexOf(inst.textureName);
        if (matIdx < 0)
        {
            matIdx = materials.IndexOf(inst.modelName);
        }
        if (matIdx < 0)
        {
            continue;
        }
        const EditorMaterialParams &params = materials.At(size_t(matIdx));
        if (!params.enabled || !params.luma || !(params.lightBrightness > 0.0f))
        {
            continue;
        }

        EditorGeneratedLightBase base;
        base.name = inst.textureName;
        base.uniqueID = inst.uniqueID;
        std::copy_n(inst.origin, 3, base.position);
        std::copy_n(params.lightColor, 3, base.baseColor);
        base.baseGain = params.lightBrightness * settings.emissionLightIntensity;
        base.defaultRadiusMeters = 0.1f;
        base.modelSizeMeters = std::max(inst.modelSizeMeters, 0.001f);
        base.lightShafts = params.lightShafts;
        base.lightShaftsPower = params.lightShaftsPower;
        base.lightShaftsDistance = params.lightShaftsDistance;
        base.lightShaftsFalloff = params.lightShaftsFalloff;
        base.isAliasModel = true;
        outBases.push_back(std::move(base));
    }
}

struct SurfaceLightModeParams
{
    bool masked = false;
    float brightness = 0.0f;
    float minArea = 0.0f;
    bool proxy = false;
    float normalOffset = 0.0f;
    float color[3] = { 1.0f, 1.0f, 1.0f };
};

void ResolveAutoEmissiveFallback(const EditorScene &scene, const EditorSurface &surface,
                                 EditorMaterialEmission &emission)
{
    const bool zeroColor =
        (emission.color[0] + emission.color[1] + emission.color[2]) < 1.0e-3f;
    if (emission.valid && emission.meanBase > 1.0e-6f && !zeroColor)
    {
        return;
    }

    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (tex != nullptr && tex->hasSurfaceLightColor)
    {
        std::copy_n(tex->surfaceLightColor, 3, emission.color);
    }
    else if (zeroColor || !emission.valid || emission.meanBase <= 1.0e-6f)
    {
        emission.color[0] = 1.0f;
        emission.color[1] = 1.0f;
        emission.color[2] = 1.0f;
    }

    emission.valid = true;
    emission.mean = std::max(emission.mean, 0.25f);
    emission.meanBase = std::max(emission.meanBase, 0.25f);
}

const EditorTexture *FindEffectiveSurfaceAlbedoTexture(const EditorScene &scene,
                                                       const EditorSurface &surface,
                                                       const EditorMaterialParams &params)
{
    if (!params.baseTexture.empty())
    {
        if (const EditorTexture *baseTex = FindEditorSceneTextureByName(scene, params.baseTexture))
        {
            return baseTex;
        }
    }
    return FindEditorSurfaceTexture(scene, surface);
}

bool PopulateUniformEmissiveDtalInfo(const EditorScene &scene, const EditorSurface &surface,
                                     const EditorMaterialParams &params,
                                     EditorMaterialEmission &emission)
{
    const EditorTexture *albedoTex = FindEffectiveSurfaceAlbedoTexture(scene, surface, params);
    if (!IsEditorUniformFullTextureEmissive(params, albedoTex))
    {
        return false;
    }
    if (emission.valid && emission.uniform && emission.meanBase > 1.0e-6f)
    {
        return true;
    }

    if (!ComputeEditorTextureMeanAlbedoRgb(albedoTex, params.baseFactor, emission.color))
    {
        if (albedoTex != nullptr && albedoTex->hasSurfaceLightColor)
        {
            std::copy_n(albedoTex->surfaceLightColor, 3, emission.color);
        }
        else
        {
            emission.color[0] = 1.0f;
            emission.color[1] = 1.0f;
            emission.color[2] = 1.0f;
        }
    }

    emission.valid = true;
    emission.uniform = true;
    emission.mean = 1.0f;
    emission.meanBase = 1.0f;
    emission.hasGlow = false;
    return true;
}

SurfaceLightModeParams ResolveSurfaceLightModeParams(const EditorScene &scene,
                                                     const EditorSurface &surface,
                                                     const EditorMaterialParams &params,
                                                     const EditorRenderSettings &settings,
                                                     bool explicitDtal,
                                                     EditorMaterialEmission &emission)
{
    SurfaceLightModeParams out;
    out.masked = emission.valid && !emission.uniform && emission.meanBase > 1.0e-6f;
    const bool uniformEmissive =
        !out.masked && PopulateUniformEmissiveDtalInfo(scene, surface, params, emission);
    if (!explicitDtal && !uniformEmissive)
    {
        ResolveAutoEmissiveFallback(scene, surface, emission);
    }
    out.brightness = explicitDtal ? params.lightBrightness : (params.emissiveFactor * 0.35f);
    out.minArea = explicitDtal ? settings.dtalMinArea : std::max(settings.dtalMinArea, 64.0f);
    out.proxy = explicitDtal ? settings.dtalProxy : false;
    out.normalOffset = ComputeEditorSurfaceEmissiveNormalOffset(scene, surface, params);
    const float *baseColor =
        explicitDtal ? ((params.hasLightColor || (!out.masked && !uniformEmissive))
                            ? params.lightColor
                            : emission.color)
                     : emission.color;
    std::copy_n(baseColor, 3, out.color);
    return out;
}

struct UvAffine2D
{
    float m00 = 1.0f;
    float m01 = 0.0f;
    float tx = 0.0f;
    float m10 = 0.0f;
    float m11 = 1.0f;
    float ty = 0.0f;
};

void ComposeUvAffine(UvAffine2D &a, float n00, float n01, float nx, float n10, float n11, float ny)
{
    const UvAffine2D next{
        n00 * a.m00 + n01 * a.m10,
        n00 * a.m01 + n01 * a.m11,
        n00 * a.tx + n01 * a.ty + nx,
        n10 * a.m00 + n11 * a.m10,
        n10 * a.m01 + n11 * a.m11,
        n10 * a.tx + n11 * a.ty + ny,
    };
    a = next;
}

void AccumulateTcModAffine(const EditorTcMod &mod, float timeSeconds, UvAffine2D &xform)
{
    switch (mod.type)
    {
    case EditorTcModType::Scale:
        ComposeUvAffine(xform, mod.params[0], 0.0f, 0.0f, 0.0f, mod.params[1], 0.0f);
        break;
    case EditorTcModType::Scroll:
        ComposeUvAffine(xform, 1.0f, 0.0f, mod.params[0] * timeSeconds, 0.0f, 1.0f,
                        mod.params[1] * timeSeconds);
        break;
    case EditorTcModType::Rotate:
    {
        const float rad = -mod.params[0] * timeSeconds * (kDtalPi / 180.0f);
        const float c = std::cos(rad);
        const float s = std::sin(rad);
        ComposeUvAffine(xform, c, -s, 0.5f - 0.5f * c + 0.5f * s, s, c,
                        0.5f - 0.5f * s - 0.5f * c);
        break;
    }
    case EditorTcModType::Stretch:
    {
        const float w = EvaluateEditorWave(mod.wave, mod.params[0], mod.params[1], mod.params[2],
                                           mod.params[3], timeSeconds);
        const float inv = 1.0f / std::max(0.001f, w);
        const float shift = 0.5f * (1.0f - inv);
        ComposeUvAffine(xform, inv, 0.0f, shift, 0.0f, inv, shift);
        break;
    }
    case EditorTcModType::Turb:
    {
        const float amp = mod.params[1] * 0.5f;
        const float phase = (mod.params[2] + timeSeconds * mod.params[3]) * 2.0f * kDtalPi;
        ComposeUvAffine(xform, 1.0f, 0.0f, std::sin(phase) * amp, 0.0f, 1.0f,
                        std::cos(phase) * amp);
        break;
    }
    }
}

const std::vector<EditorTcMod> *FindSurfaceAnimatedTcMods(const EditorScene &scene,
                                                          const EditorMaterialTable &materials,
                                                          size_t surfaceIndex)
{
    if (surfaceIndex >= scene.surfaces.size())
    {
        return nullptr;
    }
    const EditorSurface &surface = scene.surfaces[surfaceIndex];
    const EditorTexture *tex = FindEditorSurfaceTexture(scene, surface);
    if (tex == nullptr)
    {
        return nullptr;
    }
    const uint32_t disabledMask = materials.For(surface).disabledStagesMask;
    for (size_t i = 0; i < tex->shaderStages.size() && i < 32u; ++i)
    {
        if (i == tex->baseStageIndex || ((disabledMask >> i) & 1u) != 0u)
        {
            continue;
        }
        const EditorOverlayStage &stage = tex->shaderStages[i];
        if (!stage.isLightmap && !stage.tcMods.empty())
        {
            return &stage.tcMods;
        }
    }
    return nullptr;
}

void ApplySurfaceAnimatedTcModsToAreaLight(const EditorScene &scene,
                                           const EditorMaterialTable &materials,
                                           size_t surfaceIndex, float timeSeconds,
                                           QrTexturedAreaLightUploadInfo &info)
{
    if (info.fit == 0 || info.numVerts < 3)
    {
        return;
    }
    const std::vector<EditorTcMod> *tcMods =
        FindSurfaceAnimatedTcMods(scene, materials, surfaceIndex);
    if (tcMods == nullptr)
    {
        return;
    }

    UvAffine2D m;
    for (const EditorTcMod &mod : *tcMods)
    {
        AccumulateTcModAffine(mod, timeSeconds, m);
    }
    const float det = m.m00 * m.m11 - m.m01 * m.m10;
    if (std::abs(det) < 1.0e-6f)
    {
        return;
    }
    const float invDet = 1.0f / det;
    const QrFloat3D oldA = info.A;
    const QrFloat3D oldB = info.B;
    for (int axis = 0; axis < 3; axis++)
    {
        const float newA = (m.m11 * oldA.data[axis] - m.m10 * oldB.data[axis]) * invDet;
        const float newB = (-m.m01 * oldA.data[axis] + m.m00 * oldB.data[axis]) * invDet;
        info.A.data[axis] = newA;
        info.B.data[axis] = newB;
        info.C.data[axis] -= m.tx * newA + m.ty * newB;
    }
    const int n = std::min(info.numVerts, int(MAX_TEXTURED_AREA_LIGHT_VERTS));
    for (int v = 0; v < n; v++)
    {
        const float u = info.uvVerts[v].data[0];
        const float w = info.uvVerts[v].data[1];
        info.uvVerts[v].data[0] = m.m00 * u + m.m01 * w + m.tx;
        info.uvVerts[v].data[1] = m.m10 * u + m.m11 * w + m.ty;
    }
}

struct ModelTriRank
{
    uint32_t triIndex = 0;
    float area = 0.0f;
    float center[3] = {};
    float normal[3] = {};
};

std::vector<ModelTriRank> CollectRankedModelTriangles(const std::vector<QrVertex> &vertices,
                                                      const std::vector<uint32_t> &indices,
                                                      const EditorMaterialEmission *glowFilter,
                                                      float minArea = kDynamicMinInputTriArea)
{
    std::vector<ModelTriRank> ranked;
    ranked.reserve(indices.size() / 3u);
    for (size_t i = 0; i + 2 < indices.size(); i += 3u)
    {
        const uint32_t i0 = indices[i + 0];
        const uint32_t i1 = indices[i + 1];
        const uint32_t i2 = indices[i + 2];
        if (i0 >= vertices.size() || i1 >= vertices.size() || i2 >= vertices.size())
        {
            continue;
        }
        if (glowFilter != nullptr && glowFilter->hasGlow)
        {
            const QrFloat2D triUvs[3] = {
                { vertices[i0].texCoord[0], vertices[i0].texCoord[1] },
                { vertices[i1].texCoord[0], vertices[i1].texCoord[1] },
                { vertices[i2].texCoord[0], vertices[i2].texCoord[1] },
            };
            if (!DoesUvRangeOverlapGlow(triUvs, 3u, *glowFilter))
            {
                continue;
            }
        }
        const float *p0 = vertices[i0].position;
        const float *p1 = vertices[i1].position;
        const float *p2 = vertices[i2].position;
        const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
        const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
        ModelTriRank rank;
        rank.triIndex = uint32_t(i);
        Cross3(e1, e2, rank.normal);
        rank.area = 0.5f * Length3(rank.normal);
        if (!(rank.area > minArea) || !Normalize3(rank.normal))
        {
            continue;
        }
        const float vNorm[3] = {
            vertices[i0].normal[0] + vertices[i1].normal[0] + vertices[i2].normal[0],
            vertices[i0].normal[1] + vertices[i1].normal[1] + vertices[i2].normal[1],
            vertices[i0].normal[2] + vertices[i1].normal[2] + vertices[i2].normal[2],
        };
        if (Dot3(vNorm, vNorm) > 1.0e-4f && Dot3(rank.normal, vNorm) < 0.0f)
        {
            rank.normal[0] = -rank.normal[0];
            rank.normal[1] = -rank.normal[1];
            rank.normal[2] = -rank.normal[2];
        }
        for (int axis = 0; axis < 3; axis++)
        {
            rank.center[axis] = (p0[axis] + p1[axis] + p2[axis]) / 3.0f;
        }
        ranked.push_back(rank);
    }
    std::stable_sort(ranked.begin(), ranked.end(),
                     [](const ModelTriRank &a, const ModelTriRank &b) { return a.area > b.area; });
    return ranked;
}

void ApplyGeneratedOverrideEffects(const EditorEmitterLightOverride &ov, EditorLight &light)
{
    if (ov.hasLightShafts)
    {
        light.lightShafts = ov.lightShafts;
    }
    if (ov.hasLightShaftsPower)
    {
        light.lightShaftsPower = std::clamp(ov.lightShaftsPower, 0.0f, 16.0f);
    }
    if (ov.hasLightShaftsDistance)
    {
        light.lightShaftsDistance = std::clamp(ov.lightShaftsDistance, 0.0f, 25.0f);
    }
    if (ov.hasLightShaftsFalloff)
    {
        light.lightShaftsFalloff = std::clamp(ov.lightShaftsFalloff, 0.0f, 4.0f);
    }
    if (ov.hasHeatHaze)
    {
        light.heatHaze = ov.heatHaze;
    }
    if (ov.hasHeatHazeStrength)
    {
        light.heatHazeStrength = std::clamp(ov.heatHazeStrength, 0.0f, 16.0f);
    }
    if (ov.hasHeatHazeRadius)
    {
        light.heatHazeRadius = std::clamp(ov.heatHazeRadius, 0.05f, 25.0f);
    }
    if (ov.hasHeatHazeHeight)
    {
        light.heatHazeHeight = std::clamp(ov.heatHazeHeight, 0.05f, 25.0f);
    }
}

void ApplyGeneratedOverrideSpotAndOffset(const EditorGeneratedLightBase &base,
                                         const EditorEmitterLightOverride *ov, EditorLight &light)
{
    light.spot = base.spot;
    std::copy_n(base.direction, 3, light.direction);
    light.angleInner = base.angleInner;
    light.angleOuter = base.angleOuter;
    light.lightShafts = base.lightShafts;
    light.lightShaftsPower = base.lightShaftsPower;
    light.lightShaftsDistance = base.lightShaftsDistance;
    light.lightShaftsFalloff = base.lightShaftsFalloff;
    light.groupEdit = true;
    light.hasStyle = false;

    if (ov != nullptr)
    {
        if (ov->hasSpot)
        {
            light.spot = ov->spot;
        }
        if (ov->hasDir && !ov->groupEdit)
        {
            std::copy_n(ov->dir, 3, light.direction);
        }
        if (ov->hasAngles)
        {
            light.angleInner = ov->angleInner;
            light.angleOuter = ov->angleOuter;
        }
        if (ov->hasOffset)
        {
            light.hasOffset = true;
            std::copy_n(ov->offset, 3, light.offset);
        }
        light.hasStyle = ov->hasStyle;
        if (ov->hasStyle)
        {
            light.style = ov->style;
        }
        light.forceRasterize = ov->forceRasterize;
        light.groupEdit = ov->groupEdit;
        light.enabled = ov->enabled;
        ApplyGeneratedOverrideEffects(*ov, light);
    }

    ClampEditorLightCone(light);
}

void ApplyGeneratedOverrideRadiometry(const EditorGeneratedLightBase &base,
                                      const EditorEmitterLightOverride *ov,
                                      const EditorRenderSettings &settings, EditorLight &light)
{
    (void)settings;
    const float ovRadius = (ov != nullptr && ov->hasRadius) ? ov->radius : base.defaultRadiusMeters;
    const float radiusScale = base.modelSizeMeters > 0.0f ? base.modelSizeMeters : 1.0f;
    light.radius = std::max(ovRadius * radiusScale * kEditorUnitsPerMeter, 0.5f);

    const float *rgb = base.baseColor;
    float ovPower = 1.0f;

    if (ov != nullptr)
    {
        if (ov->hasColor)
        {
            rgb = ov->color;
            light.hasColor = true;
        }
        if (ov->hasIntensity)
        {
            ovPower = ov->intensity;
        }
    }

    const float power = std::max(0.0f, ovPower * base.baseGain);
    SetEditorLightTint(light, rgb);
    SetEditorLightPower(light, power);
}

} // namespace

bool ClipFaceUvToGlowPolygons(const std::vector<QrFloat2D> &surfUv, const float A[3],
                               const float B[3], const float C[3],
                               const EditorMaterialEmission &emission,
                               std::vector<EditorClippedGlowPoly> &outPolys)
{
    outPolys.clear();
    if (!emission.hasGlow || surfUv.size() < 3 || surfUv.size() > MAX_TEXTURED_AREA_LIGHT_VERTS)
    {
        return false;
    }

    int tileMin[2] = {};
    int tileMax[2] = {};
    ComputeUvTileRange(surfUv, tileMin, tileMax);
    const double tileSpanX = double(tileMax[0]) - double(tileMin[0]) + 1.0;
    const double tileSpanY = double(tileMax[1]) - double(tileMin[1]) + 1.0;
    if (tileSpanX <= 0.0 || tileSpanY <= 0.0 ||
        tileSpanX * tileSpanY > double(kMaxEmissivePolysPerFace))
    {
        return false;
    }

    float cross[3] = {};
    Cross3(A, B, cross);
    const float jacobian = Length3(cross);

    for (int ty = tileMin[1]; ty <= tileMax[1]; ty++)
    {
        for (int tx = tileMin[0]; tx <= tileMax[0]; tx++)
        {
            const float uvMinTile[2] = { float(tx) + emission.glowUvMin[0],
                                         float(ty) + emission.glowUvMin[1] };
            const float uvMaxTile[2] = { float(tx) + emission.glowUvMax[0],
                                         float(ty) + emission.glowUvMax[1] };

            EditorClippedGlowPoly poly;
            poly.numVerts = ClipUvPolyToRect(surfUv.data(), int(surfUv.size()), uvMinTile,
                                             uvMaxTile, poly.uvVerts);
            if (poly.numVerts < 3)
            {
                continue;
            }
            float uvCentroid[2] = {};
            const float uvArea = UvPolyAreaAndCentroid(poly.uvVerts, poly.numVerts, uvCentroid);
            if (uvArea <= 1e-9f)
            {
                continue;
            }
            poly.area = uvArea * jacobian;
            for (int k = 0; k < 3; k++)
            {
                poly.center[k] = A[k] * uvCentroid[0] + B[k] * uvCentroid[1] + C[k];
            }
            InsertClippedGlowPoly(outPolys, poly);
        }
    }
    return true;
}

namespace
{

struct SurfaceBuildContext
{
    const EditorScene &scene;
    const EditorMaterialTable &materials;
    const EditorRenderSettings &settings;
    const EditorDtalMaterialLookup &lookup;
    float intensityScale = 0.0f;
    std::vector<AliasInstanceGroup> &aliasGroups;
    std::unordered_map<uint32_t, size_t> &aliasGroupIndex;
    EditorDtalBuildResult &out;
    std::vector<EditorGeneratedLightBase> &proxyBases;
    std::vector<EditorGeneratedLightBase> &surfaceDlightBases;
};

struct SurfaceDlightFaceSample
{
    size_t faceIndex = 0;
    float area = 0.0f;
    float center[3] = {};
    float normal[3] = { 0.0f, 0.0f, 1.0f };
    float radius = kEditorDefaultSurfaceDlightRadiusUnits;
    const std::vector<QrFloat3D> *positions = nullptr;
    std::vector<QrFloat3D> fallbackPositions;
};

struct DlightSurfaceCluster
{
    double areaSum = 0.0;
    double weightedCenter[3] = {};
    double weightedNormal[3] = {};
    float centroid[3] = {};
    float maxRadius = 0.0f;
    size_t minFaceIndex = 0;
    bool active = true;
    std::vector<size_t> members;
};

float DistSq3(const float a[3], const float b[3])
{
    const float dx = a[0] - b[0];
    const float dy = a[1] - b[1];
    const float dz = a[2] - b[2];
    return dx * dx + dy * dy + dz * dz;
}

bool MeasureIndexedFaceTriangles(const EditorSurface &surface, const EditorSurfaceFace &face,
                                 std::vector<QrFloat3D> &outPositions, float &outArea,
                                 float outCenter[3], float outNormal[3])
{
    outPositions.clear();
    outArea = 0.0f;
    outCenter[0] = outCenter[1] = outCenter[2] = 0.0f;
    outNormal[0] = outNormal[1] = outNormal[2] = 0.0f;
    const size_t endIdx = size_t(face.firstIndex) + size_t(face.indexCount);
    if (face.indexCount < 3u || endIdx > surface.indices.size())
    {
        return false;
    }
    for (uint32_t offset = 0; offset + 2u < face.indexCount; offset += 3u)
    {
        const uint32_t i0 = surface.indices[size_t(face.firstIndex) + offset + 0u];
        const uint32_t i1 = surface.indices[size_t(face.firstIndex) + offset + 1u];
        const uint32_t i2 = surface.indices[size_t(face.firstIndex) + offset + 2u];
        if (i0 >= surface.vertices.size() || i1 >= surface.vertices.size() ||
            i2 >= surface.vertices.size())
        {
            continue;
        }
        const float *p0 = surface.vertices[i0].position;
        const float *p1 = surface.vertices[i1].position;
        const float *p2 = surface.vertices[i2].position;
        outPositions.push_back({ p0[0], p0[1], p0[2] });
        outPositions.push_back({ p1[0], p1[1], p1[2] });
        outPositions.push_back({ p2[0], p2[1], p2[2] });
        const float e1[3] = { p1[0] - p0[0], p1[1] - p0[1], p1[2] - p0[2] };
        const float e2[3] = { p2[0] - p0[0], p2[1] - p0[1], p2[2] - p0[2] };
        float cross[3] = {};
        Cross3(e1, e2, cross);
        const float triArea = 0.5f * Length3(cross);
        if (!(triArea > 0.0f))
        {
            continue;
        }
        outArea += triArea;
        for (int axis = 0; axis < 3; axis++)
        {
            outCenter[axis] += triArea * (p0[axis] + p1[axis] + p2[axis]) / 3.0f;
            outNormal[axis] += cross[axis];
        }
    }
    if (!(outArea > 0.0f))
    {
        return false;
    }
    for (int axis = 0; axis < 3; axis++)
    {
        outCenter[axis] /= outArea;
    }
    return true;
}

bool ComputeFaceNormalFallback(const std::vector<QrFloat3D> &positions, float outNormal[3])
{
    for (size_t i = 2; i < positions.size(); i++)
    {
        const float e1[3] = {
            positions[i - 1].data[0] - positions[0].data[0],
            positions[i - 1].data[1] - positions[0].data[1],
            positions[i - 1].data[2] - positions[0].data[2],
        };
        const float e2[3] = {
            positions[i].data[0] - positions[0].data[0],
            positions[i].data[1] - positions[0].data[1],
            positions[i].data[2] - positions[0].data[2],
        };
        Cross3(e1, e2, outNormal);
        if (Normalize3(outNormal))
        {
            return true;
        }
    }
    return false;
}

bool BuildSurfaceDlightFaceSample(const EditorSurface &surface, size_t surfaceIndex,
                                  size_t faceIndex, const EditorDtalMaterialLookup &lookup,
                                  SurfaceDlightFaceSample &out)
{
    const EditorSurfaceFace &face = surface.faces[faceIndex];
    out = {};
    out.faceIndex = faceIndex;
    float fallbackNormal[3] = {};
    if (face.positions.size() >= 3u)
    {
        MeasureFace(face.positions, out.area, out.center);
        out.positions = &face.positions;
    }
    else if (!MeasureIndexedFaceTriangles(surface, face, out.fallbackPositions, out.area,
                                          out.center, fallbackNormal))
    {
        return false;
    }
    if (!(out.area > 0.0f) || !std::isfinite(out.area))
    {
        return false;
    }
    std::copy_n(face.normal, 3, out.normal);
    if (!Normalize3(out.normal))
    {
        std::copy_n(fallbackNormal, 3, out.normal);
        if (!Normalize3(out.normal))
        {
            const std::vector<QrFloat3D> &posRef =
                out.positions != nullptr ? *out.positions : out.fallbackPositions;
            if (!ComputeFaceNormalFallback(posRef, out.normal))
            {
                out.normal[0] = 0.0f;
                out.normal[1] = 0.0f;
                out.normal[2] = 1.0f;
            }
        }
    }
    const float rawRadius = lookup.faceDlightRadius
                                ? lookup.faceDlightRadius(surfaceIndex, faceIndex)
                                : kEditorDefaultSurfaceDlightRadiusUnits;
    out.radius = std::isfinite(rawRadius) ? std::max(0.0f, rawRadius)
                                          : kEditorDefaultSurfaceDlightRadiusUnits;
    return true;
}

bool CheckMergedDlightMemberRadii(const DlightSurfaceCluster &a, const DlightSurfaceCluster &b,
                                  const std::vector<SurfaceDlightFaceSample> &samples,
                                  float limitSq, const float mergedCentroid[3])
{
    for (const size_t idx : a.members)
    {
        if (DistSq3(samples[idx].center, mergedCentroid) > limitSq)
        {
            return false;
        }
    }
    for (const size_t idx : b.members)
    {
        if (DistSq3(samples[idx].center, mergedCentroid) > limitSq)
        {
            return false;
        }
    }
    return true;
}

bool CanMergeDlightClusterPair(const DlightSurfaceCluster &a, const DlightSurfaceCluster &b,
                               const std::vector<SurfaceDlightFaceSample> &samples,
                               float &outDistSq)
{
    const float rUv = std::max(a.maxRadius, b.maxRadius);
    const float tol = (rUv > 0.0f) ? 1.0e-4f : 1.0e-5f;
    const float limit = rUv + tol;
    const float limitSq = limit * limit;
    outDistSq = DistSq3(a.centroid, b.centroid);
    if (outDistSq > limitSq)
    {
        return false;
    }
    const double areaSum = a.areaSum + b.areaSum;
    if (!(areaSum > 0.0))
    {
        return false;
    }
    const float mergedCentroid[3] = {
        float((a.weightedCenter[0] + b.weightedCenter[0]) / areaSum),
        float((a.weightedCenter[1] + b.weightedCenter[1]) / areaSum),
        float((a.weightedCenter[2] + b.weightedCenter[2]) / areaSum),
    };
    return CheckMergedDlightMemberRadii(a, b, samples, limitSq, mergedCentroid);
}

struct DlightMergeCandidate
{
    bool valid = false;
    float distSq = std::numeric_limits<float>::infinity();
    size_t minA = 0;
    size_t minB = 0;
    size_t idxA = 0;
    size_t idxB = 0;
};

void ConsiderDlightMergeCandidate(const DlightSurfaceCluster &ci, const DlightSurfaceCluster &cj,
                                  size_t i, size_t j, float distSq, DlightMergeCandidate &best)
{
    const size_t minA = std::min(ci.minFaceIndex, cj.minFaceIndex);
    const size_t minB = std::max(ci.minFaceIndex, cj.minFaceIndex);
    const bool closer = !best.valid || distSq < best.distSq - 1.0e-6f;
    const bool tieBetter = best.valid && std::fabs(distSq - best.distSq) <= 1.0e-6f &&
                           std::make_pair(minA, minB) < std::make_pair(best.minA, best.minB);
    if (!closer && !tieBetter)
    {
        return;
    }
    best.valid = true;
    best.distSq = distSq;
    best.minA = minA;
    best.minB = minB;
    best.idxA = (ci.minFaceIndex <= cj.minFaceIndex) ? i : j;
    best.idxB = (best.idxA == i) ? j : i;
}

bool TryFindBestDlightMergePair(const std::vector<DlightSurfaceCluster> &clusters,
                                const std::vector<SurfaceDlightFaceSample> &samples,
                                size_t &outA, size_t &outB)
{
    DlightMergeCandidate best;
    for (size_t i = 0; i < clusters.size(); i++)
    {
        if (!clusters[i].active)
        {
            continue;
        }
        for (size_t j = i + 1u; j < clusters.size(); j++)
        {
            float distSq = 0.0f;
            if (!clusters[j].active ||
                !CanMergeDlightClusterPair(clusters[i], clusters[j], samples, distSq))
            {
                continue;
            }
            ConsiderDlightMergeCandidate(clusters[i], clusters[j], i, j, distSq, best);
        }
    }
    if (!best.valid)
    {
        return false;
    }
    outA = best.idxA;
    outB = best.idxB;
    return true;
}

void MergeDlightClusterInto(DlightSurfaceCluster &dst, DlightSurfaceCluster &src)
{
    dst.areaSum += src.areaSum;
    for (int axis = 0; axis < 3; axis++)
    {
        dst.weightedCenter[axis] += src.weightedCenter[axis];
        dst.weightedNormal[axis] += src.weightedNormal[axis];
        dst.centroid[axis] = float(dst.weightedCenter[axis] / dst.areaSum);
    }
    dst.maxRadius = std::max(dst.maxRadius, src.maxRadius);
    dst.minFaceIndex = std::min(dst.minFaceIndex, src.minFaceIndex);
    dst.members.insert(dst.members.end(), src.members.begin(), src.members.end());
    src.active = false;
    src.members.clear();
}

void PickBoxDlightOutwardNormal(const DlightSurfaceCluster &cluster,
                                const std::vector<SurfaceDlightFaceSample> &samples,
                                float outDir[3])
{
    const SurfaceDlightFaceSample *best = &samples[cluster.members.front()];
    for (size_t i = 1u; i < cluster.members.size(); i++)
    {
        const SurfaceDlightFaceSample &cand = samples[cluster.members[i]];
        const float areaEps = 1.0e-4f * std::max(1.0f, best->area);
        if (cand.area > best->area + areaEps)
        {
            best = &cand;
        }
        else if (std::fabs(cand.area - best->area) <= areaEps)
        {
            if (cand.normal[2] < best->normal[2] - 1.0e-4f ||
                (std::fabs(cand.normal[2] - best->normal[2]) <= 1.0e-4f &&
                 cand.faceIndex < best->faceIndex))
            {
                best = &cand;
            }
        }
    }
    std::copy_n(best->normal, 3, outDir);
    if (!Normalize3(outDir))
    {
        outDir[0] = 0.0f;
        outDir[1] = 0.0f;
        outDir[2] = -1.0f;
    }
}

bool IsPointInsideExpandedAabb(const float pos[3], const float boundsMin[3],
                               const float boundsMax[3], float eps)
{
    for (int axis = 0; axis < 3; axis++)
    {
        if (pos[axis] < boundsMin[axis] - eps || pos[axis] > boundsMax[axis] + eps)
        {
            return false;
        }
    }
    return true;
}

void ExpandBoundsAndMaxProj(const QrFloat3D &p, const float pos[3], const float dir[3],
                            bool &hasVert, float boundsMin[3], float boundsMax[3], float &maxProj)
{
    const float rel[3] = {
        p.data[0] - pos[0],
        p.data[1] - pos[1],
        p.data[2] - pos[2],
    };
    maxProj = std::max(maxProj, Dot3(rel, dir));
    for (int axis = 0; axis < 3; axis++)
    {
        boundsMin[axis] = hasVert ? std::min(boundsMin[axis], p.data[axis]) : p.data[axis];
        boundsMax[axis] = hasVert ? std::max(boundsMax[axis], p.data[axis]) : p.data[axis];
    }
    hasVert = true;
}

void PushBoxDlightOutsideBounds(const EditorScene &scene, const DlightSurfaceCluster &cluster,
                                const std::vector<SurfaceDlightFaceSample> &samples,
                                const float dir[3], float pos[3])
{
    float boundsMin[3] = { pos[0], pos[1], pos[2] };
    float boundsMax[3] = { pos[0], pos[1], pos[2] };
    bool hasVert = false;
    float maxProj = 0.0f;
    for (const size_t idx : cluster.members)
    {
        const SurfaceDlightFaceSample &s = samples[idx];
        const std::vector<QrFloat3D> &pts =
            s.positions != nullptr ? *s.positions : s.fallbackPositions;
        for (const QrFloat3D &p : pts)
        {
            ExpandBoundsAndMaxProj(p, pos, dir, hasVert, boundsMin, boundsMax, maxProj);
        }
    }
    const bool insideBounds = hasVert && IsPointInsideExpandedAabb(pos, boundsMin, boundsMax, 1.0e-3f);
    const uint32_t cl = ResolveEditorLightCluster(scene, pos);
    const bool isSolid = scene.worldClusters.numLeafs > 0u && (cl == 0u || cl == QR_CLUSTER_NONE);
    if (isSolid || insideBounds)
    {
        const float push = std::max(0.0f, maxProj) + 3.0f;
        for (int axis = 0; axis < 3; axis++)
        {
            pos[axis] += dir[axis] * push;
        }
    }
}

struct DlightClusterPlacement
{
    float pos[3] = {};
    float dir[3] = { 0.0f, 0.0f, 1.0f };
    float coherence = 0.0f;
    float radiusUnits = 1.0f;
};

void ComputeDlightClusterPlacement(const EditorScene &scene, const SurfaceEmissiveSpec &spec,
                                   const DlightSurfaceCluster &cluster,
                                   const std::vector<SurfaceDlightFaceSample> &samples,
                                   DlightClusterPlacement &out)
{
    const float wVec[3] = {
        float(cluster.weightedNormal[0]),
        float(cluster.weightedNormal[1]),
        float(cluster.weightedNormal[2]),
    };
    const float wLen = Length3(wVec);
    const float totalArea = float(cluster.areaSum);
    out.coherence = wLen / std::max(totalArea, 1.0e-6f);
    out.radiusUnits = std::max(std::sqrt(totalArea / 12.566370614f), 1.0f);
    std::copy_n(cluster.centroid, 3, out.pos);

    if (out.coherence >= 0.25f)
    {
        std::copy_n(wVec, 3, out.dir);
        if (!Normalize3(out.dir))
        {
            out.dir[0] = 0.0f;
            out.dir[1] = 0.0f;
            out.dir[2] = 1.0f;
        }
        const float offset =
            std::max(spec.normalOffset, std::clamp(out.radiusUnits * 0.35f, 2.0f, 8.0f));
        for (int axis = 0; axis < 3; axis++)
        {
            out.pos[axis] += out.dir[axis] * offset;
        }
    }
    else
    {
        PickBoxDlightOutwardNormal(cluster, samples, out.dir);
        PushBoxDlightOutsideBounds(scene, cluster, samples, out.dir, out.pos);
    }
    NudgeProxyPositionOutOfSolid(scene, out.dir, std::max(out.radiusUnits, 4.0f), out.pos);
}

void EmitMergedSurfaceDlightBases(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                                  const EditorScene &scene, const EditorSurface &surface,
                                  const std::vector<DlightSurfaceCluster> &clusters,
                                  const std::vector<SurfaceDlightFaceSample> &samples,
                                  std::vector<EditorGeneratedLightBase> &outBases)
{
    std::vector<size_t> activeOrder;
    activeOrder.reserve(clusters.size());
    for (size_t i = 0; i < clusters.size(); i++)
    {
        if (clusters[i].active && !clusters[i].members.empty())
        {
            activeOrder.push_back(i);
        }
    }
    std::sort(activeOrder.begin(), activeOrder.end(), [&](size_t a, size_t b) {
        return clusters[a].minFaceIndex < clusters[b].minFaceIndex;
    });

    for (const size_t idx : activeOrder)
    {
        const DlightSurfaceCluster &cluster = clusters[idx];
        DlightClusterPlacement placement;
        ComputeDlightClusterPlacement(scene, spec, cluster, samples, placement);

        EditorGeneratedLightBase base;
        base.name = surface.textureName;
        base.uniqueID = (uint64_t(3) << 60) | (uint64_t(surfaceIndex + 1) << 32) |
                        uint64_t(cluster.minFaceIndex);
        std::copy_n(placement.pos, 3, base.position);
        std::copy_n(spec.rawColor, 3, base.baseColor);
        const float meanFactor = spec.meanEmiss > 0.0f ? spec.meanEmiss : 1.0f;
        base.baseGain = std::max(spec.proxyGain * meanFactor, 0.05f);
        base.defaultRadiusMeters = placement.radiusUnits / kEditorUnitsPerMeter;
        base.modelSizeMeters = 0.0f;
        base.lightShafts = spec.lightShafts;
        base.lightShaftsPower = spec.lightShaftsPower;
        base.lightShaftsDistance = spec.lightShaftsDistance;
        base.lightShaftsFalloff = spec.lightShaftsFalloff;
        base.isAliasModel = false;
        if (placement.coherence >= 0.35f && spec.angleOuter > 0.0f &&
            spec.angleOuter <= 1.5707963f)
        {
            constexpr float kRadToDeg = 180.0f / kDtalPi;
            base.spot = true;
            std::copy_n(placement.dir, 3, base.direction);
            base.angleInner = spec.angleInner * kRadToDeg;
            base.angleOuter = spec.angleOuter * kRadToDeg;
        }
        outBases.push_back(std::move(base));
    }
}

void AppendSurfaceDlightClusters(const SurfaceEmissiveSpec &spec, size_t surfaceIndex,
                                 const EditorScene &scene, const EditorSurface &surface,
                                 const EditorDtalMaterialLookup &lookup,
                                 const std::function<bool(size_t, size_t)> &dlightPred,
                                 std::vector<EditorGeneratedLightBase> &outBases)
{
    std::vector<SurfaceDlightFaceSample> samples;
    std::vector<DlightSurfaceCluster> clusters;
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        if (!dlightPred || !dlightPred(surfaceIndex, f))
        {
            continue;
        }
        SurfaceDlightFaceSample sample;
        if (!BuildSurfaceDlightFaceSample(surface, surfaceIndex, f, lookup, sample))
        {
            continue;
        }
        const size_t sIdx = samples.size();
        DlightSurfaceCluster cluster;
        cluster.areaSum = double(sample.area);
        for (int axis = 0; axis < 3; axis++)
        {
            cluster.weightedCenter[axis] = double(sample.area) * double(sample.center[axis]);
            cluster.weightedNormal[axis] = double(sample.area) * double(sample.normal[axis]);
            cluster.centroid[axis] = sample.center[axis];
        }
        cluster.maxRadius = sample.radius;
        cluster.minFaceIndex = f;
        cluster.members.push_back(sIdx);
        samples.push_back(std::move(sample));
        clusters.push_back(std::move(cluster));
    }
    if (clusters.empty())
    {
        return;
    }

    size_t mergeA = 0;
    size_t mergeB = 0;
    while (TryFindBestDlightMergePair(clusters, samples, mergeA, mergeB))
    {
        MergeDlightClusterInto(clusters[mergeA], clusters[mergeB]);
    }
    EmitMergedSurfaceDlightBases(spec, surfaceIndex, scene, surface, clusters, samples, outBases);
}

SurfaceEmissiveSpec BuildFallbackDlightSpec(const SurfaceBuildContext &ctx,
                                            const EditorSurface &surface,
                                            const EditorMaterialParams &params,
                                            EditorMaterialEmission &emission)
{
    float rawColor[3] = { 1.0f, 1.0f, 1.0f };
    const float emissSum = emission.color[0] + emission.color[1] + emission.color[2];
    if (params.hasLightColor)
    {
        std::copy_n(params.lightColor, 3, rawColor);
    }
    else if (emission.valid && emissSum > 1.0e-3f)
    {
        std::copy_n(emission.color, 3, rawColor);
    }
    else
    {
        const EditorTexture *albedoTex =
            FindEffectiveSurfaceAlbedoTexture(ctx.scene, surface, params);
        if (!ComputeEditorTextureMeanAlbedoRgb(albedoTex, params.baseFactor, rawColor))
        {
            if (albedoTex != nullptr && albedoTex->hasSurfaceLightColor)
            {
                std::copy_n(albedoTex->surfaceLightColor, 3, rawColor);
            }
        }
    }

    const float brightness = params.lightBrightness > 0.0f ? params.lightBrightness : 1.0f;
    float angleInner = 0.0f;
    float angleOuter = 0.0f;
    bool lightShafts = false;
    float shaftsPower = 1.0f;
    float shaftsDistance = 0.0f;
    float shaftsFalloff = 1.0f;
    if (params.luma || params.lightProjector || params.lightShafts)
    {
        EmissiveCone(params.lightFocus, params.lightFocusSoft, params.lightProjector, angleInner,
                     angleOuter);
        lightShafts = params.lightShafts;
        shaftsPower = params.lightShaftsPower;
        shaftsDistance = params.lightShaftsDistance;
        shaftsFalloff = params.lightShaftsFalloff;
    }

    return SurfaceEmissiveSpec{
        emission,
        QR_NO_MATERIAL,
        { rawColor[0], rawColor[1], rawColor[2] },
        { rawColor[0], rawColor[1], rawColor[2] },
        0.0f,
        brightness * std::max(0.0f, ctx.settings.emissionLightIntensity),
        1.0f,
        angleInner,
        angleOuter,
        params.lightProjector,
        lightShafts,
        shaftsPower,
        shaftsDistance,
        shaftsFalloff,
        false,
        false,
        0,
        false,
        surface.isOverlayOnly,
        0.0f,
        0.0f,
        0.0f,
        0,
        128.0f,
        false,
        ComputeEditorSurfaceEmissiveNormalOffset(ctx.scene, surface, params),
        surface.textureName,
    };
}

bool SurfaceSlotHasAnyDlightFace(size_t surfaceIndex, const EditorSurface &surface,
                                 const std::function<bool(size_t, size_t)> &dlightPred)
{
    if (!dlightPred)
    {
        return false;
    }
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        if (dlightPred(surfaceIndex, f))
        {
            return true;
        }
    }
    return false;
}

SurfaceEmissiveSpec BuildSurfaceEmissiveSpec(const SurfaceBuildContext &ctx,
                                             const EditorSurface &surface,
                                             const EditorMaterialParams &params,
                                             QrMaterial material,
                                             EditorMaterialEmission &emission,
                                             bool explicitDtal)
{
    const SurfaceLightModeParams mode =
        ResolveSurfaceLightModeParams(ctx.scene, surface, params, ctx.settings, explicitDtal,
                                      emission);

    float angleInner = 0.0f;
    float angleOuter = 0.0f;
    bool projector = false;
    bool lightShafts = false;
    float shaftsPower = 1.0f;
    float shaftsDistance = 0.0f;
    float shaftsFalloff = 1.0f;
    float materialMinArea = 0.0f;
    if (explicitDtal)
    {
        EmissiveCone(params.lightFocus, params.lightFocusSoft, params.lightProjector, angleInner,
                     angleOuter);
        projector = params.lightProjector;
        lightShafts = params.lightShafts;
        shaftsPower = params.lightShaftsPower;
        shaftsDistance = params.lightShaftsDistance;
        shaftsFalloff = params.lightShaftsFalloff;
        materialMinArea = params.lightMinArea;
    }

    const bool unbindUniformMask = mode.masked && !emission.hasGlow && emission.glowUniform &&
                                   !projector && !lightShafts;
    const QrMaterial maskMat = (mode.masked && !unbindUniformMask) ? material : QR_NO_MATERIAL;
    const float meanEmiss = mode.masked ? emission.mean : 1.0f;
    const bool allowModelDtal =
        IsLevelLightModelTexture(surface.textureName) ? ctx.settings.levelLights
                                                      : ctx.settings.modelLights;

    return SurfaceEmissiveSpec{
        emission,
        maskMat,
        { mode.color[0], mode.color[1], mode.color[2] },
        { mode.color[0], mode.color[1], mode.color[2] },
        mode.brightness * ctx.intensityScale,
        mode.brightness * ctx.settings.emissionLightIntensity,
        meanEmiss,
        angleInner,
        angleOuter,
        projector,
        lightShafts,
        shaftsPower,
        shaftsDistance,
        shaftsFalloff,
        mode.masked,
        explicitDtal,
        AliasModelMaxPolys(ctx.settings, surface.textureName),
        allowModelDtal,
        surface.isOverlayOnly,
        mode.minArea,
        ctx.settings.dtalProxyMinArea,
        materialMinArea,
        ctx.settings.dtalGroups,
        ctx.settings.dtalSpacing,
        mode.proxy,
        mode.normalOffset,
        surface.textureName,
    };
}

void CollectSurfaceSlotForSceneEmissiveLights(const SurfaceBuildContext &ctx, size_t surfaceIndex,
                                             const EditorSurface &surface,
                                             const EditorMaterialParams &params,
                                             const std::function<bool(size_t, size_t)> &dtalPred,
                                             const std::function<bool(size_t, size_t)> &dlightPred)
{
    const bool explicitDtal = EditorSurfaceUsesDtalLighting(ctx.settings.truelight, params) &&
                              params.lightBrightness > 0.0f;
    const bool autoEmissive = !explicitDtal && ctx.settings.emissiveNee &&
                              EditorSurfaceHasAutoEmissiveSource(ctx.scene, surface, params);
    const bool hasDtal = (ctx.settings.truelight > 0.0f) && (explicitDtal || autoEmissive);
    const bool hasDlight = SurfaceSlotHasAnyDlightFace(surfaceIndex, surface, dlightPred);
    if (!hasDtal && !hasDlight)
    {
        return;
    }

    const QrMaterial material =
        ctx.lookup.surfaceMaterial ? ctx.lookup.surfaceMaterial(surface, params) : QR_NO_MATERIAL;
    EditorMaterialEmission emission =
        ctx.lookup.materialEmission ? ctx.lookup.materialEmission(material) : EditorMaterialEmission{};
    const SurfaceEmissiveSpec spec =
        (explicitDtal || autoEmissive)
            ? BuildSurfaceEmissiveSpec(ctx, surface, params, material, emission, explicitDtal)
            : BuildFallbackDlightSpec(ctx, surface, params, emission);

    if (hasDtal)
    {
        DtalCollectState collectState{
            ctx.scene, ctx.out.emissiveLights, ctx.proxyBases, ctx.out.counts, ctx.aliasGroups,
            ctx.aliasGroupIndex, &dtalPred,
        };
        AppendSurfaceEmissiveFaces(spec, surfaceIndex, surface, collectState);
    }
    if (hasDlight)
    {
        AppendSurfaceDlightClusters(spec, surfaceIndex, ctx.scene, surface, ctx.lookup, dlightPred,
                                    ctx.surfaceDlightBases);
    }
}

std::vector<int32_t> CollectSortedSurfaceDtalSlots(const SurfaceBuildContext &ctx,
                                                   size_t surfaceIndex,
                                                   const EditorSurface &surface)
{
    const bool allowDtal = ctx.settings.truelight > 0.0f;
    std::vector<int32_t> slots;
    for (size_t f = 0; f < surface.faces.size(); f++)
    {
        const bool dlightOn =
            ctx.lookup.isFaceDlightEnabled && ctx.lookup.isFaceDlightEnabled(surfaceIndex, f);
        const bool dtalOn =
            allowDtal &&
            (!ctx.lookup.isFaceDtalEnabled || ctx.lookup.isFaceDtalEnabled(surfaceIndex, f));
        if (!dtalOn && !dlightOn)
        {
            continue;
        }
        const int32_t slot = ctx.lookup.faceMaterialGroup(surfaceIndex, f);
        if (std::find(slots.begin(), slots.end(), slot) == slots.end())
        {
            slots.push_back(slot);
        }
    }
    std::sort(slots.begin(), slots.end());
    return slots;
}

std::function<bool(size_t, size_t)> MakeSurfaceSlotDtalPredicate(const SurfaceBuildContext &ctx,
                                                                 int32_t slot)
{
    return [&ctx, slot](size_t s, size_t f) {
        if (ctx.lookup.isFaceDlightEnabled && ctx.lookup.isFaceDlightEnabled(s, f))
        {
            return false;
        }
        if (ctx.lookup.isFaceDtalEnabled && !ctx.lookup.isFaceDtalEnabled(s, f))
        {
            return false;
        }
        return (slot < 0 && !ctx.lookup.faceMaterialGroup) ||
               ctx.lookup.faceMaterialGroup(s, f) == slot;
    };
}

std::function<bool(size_t, size_t)> MakeSurfaceUngroupedDtalPredicate(
    const SurfaceBuildContext &ctx)
{
    return [&ctx](size_t s, size_t f) {
        if (ctx.lookup.isFaceDlightEnabled && ctx.lookup.isFaceDlightEnabled(s, f))
        {
            return false;
        }
        if (ctx.lookup.isFaceDtalEnabled && !ctx.lookup.isFaceDtalEnabled(s, f))
        {
            return false;
        }
        return true;
    };
}

std::function<bool(size_t, size_t)> MakeSurfaceSlotDlightPredicate(const SurfaceBuildContext &ctx,
                                                                   int32_t slot, bool grouped)
{
    return [&ctx, slot, grouped](size_t s, size_t f) {
        if (!ctx.lookup.isFaceDlightEnabled || !ctx.lookup.isFaceDlightEnabled(s, f))
        {
            return false;
        }
        return !grouped || ctx.lookup.faceMaterialGroup(s, f) == slot;
    };
}

void CollectSurfaceForSceneEmissiveLights(const SurfaceBuildContext &ctx, size_t surfaceIndex)
{
    const EditorSurface &surface = ctx.scene.surfaces[surfaceIndex];
    if (surface.faces.empty() || surface.kind == EditorSurfaceKind::Sky)
    {
        return;
    }

    const EditorMaterialParams &baseParams = ctx.materials.For(surface);
    if (!ctx.lookup.faceMaterialGroup || !ctx.lookup.resolveGroupMaterial)
    {
        CollectSurfaceSlotForSceneEmissiveLights(
            ctx, surfaceIndex, surface, baseParams, MakeSurfaceUngroupedDtalPredicate(ctx),
            MakeSurfaceSlotDlightPredicate(ctx, -1, false));
        return;
    }

    const std::vector<int32_t> slots =
        CollectSortedSurfaceDtalSlots(ctx, surfaceIndex, surface);
    if (slots.empty())
    {
        return;
    }
    if (slots.size() == 1u && slots.front() < 0)
    {
        CollectSurfaceSlotForSceneEmissiveLights(
            ctx, surfaceIndex, surface, baseParams, MakeSurfaceUngroupedDtalPredicate(ctx),
            MakeSurfaceSlotDlightPredicate(ctx, -1, false));
        return;
    }

    for (const int32_t slot : slots)
    {
        const EditorMaterialParams slotParams =
            (slot < 0) ? baseParams : ctx.lookup.resolveGroupMaterial(baseParams, slot);
        CollectSurfaceSlotForSceneEmissiveLights(
            ctx, surfaceIndex, surface, slotParams, MakeSurfaceSlotDtalPredicate(ctx, slot),
            MakeSurfaceSlotDlightPredicate(ctx, slot, true));
    }
}

struct DynamicTriEmitParams
{
    const EditorDynamicMeshDtalRequest &request;
    const float *colorPtr = nullptr;
    float gain = 0.0f;
    bool masked = false;
    float innerRad = 0.0f;
    float outerRad = 0.0f;
};

bool ShouldUnbindDynamicUniformGlow(const EditorMaterialEmission &emission,
                                    const EditorMaterialParams &params)
{
    return emission.glowUniform && !params.lightProjector && !params.lightShafts;
}

void ApplyDynamicEmitFields(const DynamicTriEmitParams &emit, const ModelTriRank &tri,
                            const float center[3], EditorEmissiveLight &light)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    const EditorMaterialParams &params = *request.params;
    light = {};
    light.cluster = request.cluster;
    light.isAliasModel = true;
    std::copy_n(center, 3, light.center);
    QrTexturedAreaLightUploadInfo &info = light.info;
    info.uniqueID = 0;
    info.color = { emit.colorPtr[0] * emit.gain, emit.colorPtr[1] * emit.gain,
                   emit.colorPtr[2] * emit.gain };
    info.normal = { tri.normal[0], tri.normal[1], tri.normal[2] };
    info.area = tri.area;
    const bool unbindUnclipped =
        !request.emission.hasGlow && ShouldUnbindDynamicUniformGlow(request.emission, params);
    info.meanEmiss = emit.masked ? request.emission.mean : 1.0f;
    info.material = (emit.masked && !unbindUnclipped) ? request.lightMaterial : QR_NO_MATERIAL;
    info.angleInner = emit.innerRad;
    info.angleOuter = emit.outerRad;
    info.projector = params.lightProjector ? 1.0f : 0.0f;
    info.isStatic = 0;
    info.lightShafts = params.lightShafts ? 1u : 0u;
    info.lightShaftsPower = std::max(0.0f, params.lightShaftsPower);
    info.lightShaftsDistance = std::max(0.0f, params.lightShaftsDistance);
    info.lightShaftsFalloff = std::max(0.01f, params.lightShaftsFalloff);
}

enum class DynamicTriGeomStatus
{
    Rejected,
    GlowClipped,
    SingleReady,
};

DynamicTriGeomStatus PopulateDynamicTriAreaLightGeometry(const DynamicTriEmitParams &emit,
                                                         const ModelTriRank &tri,
                                                         const std::vector<QrFloat3D> &triPos,
                                                         const std::vector<QrFloat2D> &triUv,
                                                         EditorEmissiveLight &light,
                                                         std::vector<EditorEmissiveLight> &outLights)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    if (TryAssignFittedUvAreaLight(triPos, triUv, tri.normal, 0.0f, light.info))
    {
        light.info.fit = 1;
        uint32_t glowCount = 0;
        if (emit.masked &&
            EmitClippedGlowLights(request.emission, light, triUv, outLights, glowCount))
        {
            return glowCount > 0 ? DynamicTriGeomStatus::GlowClipped
                                 : DynamicTriGeomStatus::Rejected;
        }
        return DynamicTriGeomStatus::SingleReady;
    }

    if (AllowsDegenerateGlowFallback(emit.masked, request.emission, triUv.data(), 3u) &&
        BuildSquaredAreaLight(tri.center, tri.area, light.info))
    {
        light.info.fit = 1;
        if (emit.masked && request.emission.hasGlow)
        {
            light.info.meanEmiss = request.emission.glowMean;
        }
        return DynamicTriGeomStatus::SingleReady;
    }
    return DynamicTriGeomStatus::Rejected;
}

bool AppendDynamicMeshTriangleLights(const DynamicTriEmitParams &emit, const ModelTriRank &tri,
                                     std::vector<QrFloat3D> &triPos, std::vector<QrFloat2D> &triUv,
                                     std::vector<EditorEmissiveLight> &outLights)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    for (int corner = 0; corner < 3; corner++)
    {
        const QrVertex &v = (*request.vertices)[(*request.indices)[tri.triIndex + size_t(corner)]];
        triPos[size_t(corner)] = { v.position[0], v.position[1], v.position[2] };
        triUv[size_t(corner)] = { v.texCoord[0], v.texCoord[1] };
    }

    EditorEmissiveLight light;
    ApplyDynamicEmitFields(emit, tri, tri.center, light);
    QrTexturedAreaLightUploadInfo &info = light.info;
    info.uniqueID = request.nextUniqueId != nullptr ? ((*request.nextUniqueId)++)
                                                    : (kEditorFirstEmissiveLightUniqueID + outLights.size());

    const DynamicTriGeomStatus status =
        PopulateDynamicTriAreaLightGeometry(emit, tri, triPos, triUv, light, outLights);
    if (status != DynamicTriGeomStatus::SingleReady)
    {
        return status == DynamicTriGeomStatus::GlowClipped;
    }

    const float *c = info.color.data;
    light.power =
        info.area * info.meanEmiss * (0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]);
    outLights.push_back(light);
    return true;
}

bool AddClippedDynamicGlowPieces(const DynamicTriEmitParams &emit, const ModelTriRank &tri,
                                 const std::vector<QrFloat2D> &triUv, const AffineFit3D &fit,
                                 std::vector<CoplanarPiece> &outPieces)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    std::vector<EditorClippedGlowPoly> polys;
    if (!ClipFaceUvToGlowPolygons(triUv, fit.A, fit.B, fit.C, request.emission, polys))
    {
        return false;
    }
    for (const EditorClippedGlowPoly &poly : polys)
    {
        EditorEmissiveLight light;
        ApplyDynamicEmitFields(emit, tri, poly.center, light);
        light.info.area = poly.area;
        light.info.meanEmiss = request.emission.glowMean;
        if (ShouldUnbindDynamicUniformGlow(request.emission, *request.params))
        {
            light.info.material = QR_NO_MATERIAL;
        }
        light.info.numVerts = poly.numVerts;
        light.info.A = { fit.A[0], fit.A[1], fit.A[2] };
        light.info.B = { fit.B[0], fit.B[1], fit.B[2] };
        light.info.C = { fit.C[0], fit.C[1], fit.C[2] };
        for (int k = 0; k < poly.numVerts; k++)
        {
            light.info.uvVerts[k] = poly.uvVerts[k];
        }
        light.info.fit = 1;
        std::copy_n(poly.center, 3, light.center);
        const float *c = light.info.color.data;
        light.power = poly.area * request.emission.glowMean *
                      (0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]);

        CoplanarPiece piece;
        piece.light = light;
        piece.kind = kCoplanarKindGlowClipped;
        std::copy_n(tri.normal, 3, piece.normal);
        piece.area = poly.area;
        piece.hasAffineUv = true;
        piece.worldVerts.reserve(size_t(poly.numVerts));
        piece.uvVerts.reserve(size_t(poly.numVerts));
        for (int k = 0; k < poly.numVerts; k++)
        {
            const float u = poly.uvVerts[k].data[0];
            const float v = poly.uvVerts[k].data[1];
            piece.worldVerts.push_back({ { fit.C[0] + fit.A[0] * u + fit.B[0] * v,
                                           fit.C[1] + fit.A[1] * u + fit.B[1] * v,
                                           fit.C[2] + fit.A[2] * u + fit.B[2] * v } });
            piece.uvVerts.push_back(poly.uvVerts[k]);
        }
        InitCoplanarPieceBounds(piece);
        outPieces.push_back(std::move(piece));
    }
    return true;
}

void AddUnclippedDynamicPiece(const DynamicTriEmitParams &emit, const ModelTriRank &tri,
                              const std::vector<QrFloat3D> &triPos,
                              const std::vector<QrFloat2D> &triUv, const AffineFit3D &fit,
                              bool fitted, std::vector<CoplanarPiece> &outPieces)
{
    EditorEmissiveLight light;
    ApplyDynamicEmitFields(emit, tri, tri.center, light);
    QrTexturedAreaLightUploadInfo &info = light.info;
    if (fitted)
    {
        info.numVerts = 3;
        std::copy_n(fit.A, 3, info.A.data);
        std::copy_n(fit.B, 3, info.B.data);
        std::copy_n(fit.C, 3, info.C.data);
        for (int corner = 0; corner < 3; corner++)
        {
            info.uvVerts[corner] = triUv[size_t(corner)];
        }
    }
    else if (!BuildSquaredAreaLight(tri.center, tri.area, info))
    {
        return;
    }
    info.fit = 1;

    const float *c = info.color.data;
    light.power =
        info.area * info.meanEmiss * (0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]);

    CoplanarPiece piece;
    piece.light = light;
    piece.kind = fitted ? kCoplanarKindFitted : kCoplanarKindSquared;
    std::copy_n(tri.normal, 3, piece.normal);
    piece.area = tri.area;
    piece.hasAffineUv = fitted;
    piece.worldVerts = triPos;
    piece.uvVerts = triUv;
    InitCoplanarPieceBounds(piece);
    outPieces.push_back(std::move(piece));
}

std::vector<CoplanarPiece> CollectDynamicCoplanarPieces(const DynamicTriEmitParams &emit,
                                                        const std::vector<ModelTriRank> &ranked)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    const bool clipGlow =
        emit.masked && request.emission.hasGlow &&
        request.emission.glowUvMax[0] > request.emission.glowUvMin[0] &&
        request.emission.glowUvMax[1] > request.emission.glowUvMin[1];
    std::vector<CoplanarPiece> pieces;
    const size_t scanCount = std::min<size_t>(ranked.size(), kMaxDynamicCoplanarScanTris);
    pieces.reserve(scanCount);
    std::vector<QrFloat3D> triPos(3);
    std::vector<QrFloat2D> triUv(3);
    for (size_t t = 0; t < scanCount; t++)
    {
        const ModelTriRank &tri = ranked[t];
        for (int corner = 0; corner < 3; corner++)
        {
            const QrVertex &v =
                (*request.vertices)[(*request.indices)[tri.triIndex + size_t(corner)]];
            triPos[size_t(corner)] = { v.position[0], v.position[1], v.position[2] };
            triUv[size_t(corner)] = { v.texCoord[0], v.texCoord[1] };
        }
        AffineFit3D fit;
        const bool fitted = FitFaceUvToPosition(triPos, triUv, fit.A, fit.B, fit.C) &&
                            IsFiniteAffineMap(fit.A, fit.B, fit.C);
        if (clipGlow && fitted)
        {
            if (AddClippedDynamicGlowPieces(emit, tri, triUv, fit, pieces))
            {
                continue;
            }
            if (!DoesUvRangeOverlapGlow(triUv.data(), 3u, request.emission))
            {
                continue;
            }
        }
        if (clipGlow && !fitted && !AllowsDegenerateGlowFallback(emit.masked, request.emission, triUv.data(), 3u))
        {
            continue;
        }
        AddUnclippedDynamicPiece(emit, tri, triPos, triUv, fit, fitted, pieces);
    }
    return pieces;
}

void BuildMergedCoplanarDynamicLights(const DynamicTriEmitParams &emit,
                                      const std::vector<ModelTriRank> &ranked, int32_t maxPolys,
                                      int32_t &budget, std::vector<EditorEmissiveLight> &outLights)
{
    const EditorDynamicMeshDtalRequest &request = emit.request;
    std::vector<CoplanarPiece> pieces = CollectDynamicCoplanarPieces(emit, ranked);
    if (pieces.empty())
    {
        return;
    }
    std::vector<CoplanarMergedOutput> outputs;
    BuildMergedCoplanarPieces(pieces, kDynamicMinEmitArea, outputs);
    std::stable_sort(outputs.begin(), outputs.end(),
                     [](const CoplanarMergedOutput &a, const CoplanarMergedOutput &b) {
                         return a.light.info.area > b.light.info.area;
                     });
    const int32_t take =
        std::min<int32_t>(int32_t(outputs.size()), std::min(maxPolys, budget));
    for (int32_t t = 0; t < take; t++)
    {
        EditorEmissiveLight item = outputs[size_t(t)].light;
        item.info.uniqueID = request.nextUniqueId != nullptr
                                 ? ((*request.nextUniqueId)++)
                                 : (kEditorFirstEmissiveLightUniqueID + outLights.size());
        outLights.push_back(item);
        budget--;
    }
}

bool CanBuildDynamicMeshAreaLights(const EditorDynamicMeshDtalRequest &request, int32_t &outBudget,
                                   int32_t &outMaxPolys)
{
    if (request.settings == nullptr || request.params == nullptr || request.vertices == nullptr ||
        request.indices == nullptr)
    {
        return false;
    }
    const EditorRenderSettings &settings = *request.settings;
    const EditorMaterialParams &params = *request.params;
    if (!(settings.truelight > 0.0f) || !settings.modelLights || !params.enabled || !params.luma ||
        !(params.lightBrightness > 0.0f))
    {
        return false;
    }
    outBudget = request.budgetRemaining != nullptr
                    ? *request.budgetRemaining
                    : std::max<int32_t>(0, settings.dtalModelBudget);
    outMaxPolys = std::clamp(settings.dtalModelMaxPolys, 0, 32);
    return outBudget > 0 && outMaxPolys > 0;
}

constexpr uint32_t kDtalGroupMaxMembers = 32u;
constexpr float kDtalGroupMaxRadiusMeters = 0.65f;
constexpr float kDtalSpatialCellSizeMeters = 1.30f;
constexpr int32_t kDefaultDtalMaxGroups = 2048;
constexpr float kDtalGroupRelTol = 1.0e-2f;
constexpr float kDtalGroupMinConeNormalDot = 0.98f;
constexpr float kDtalGroupMaxPlaneOffsetMeters = 0.02f;
constexpr float kDtalGroupMaxAdjacencyGapMeters = 0.025f;

struct DtalGroupCandidate
{
    QrTexturedAreaLightUploadInfo info = {};
    QrFloat3D worldVerts[MAX_TEXTURED_AREA_LIGHT_VERTS] = {};
    int numVerts = 0;
    float center[3] = {};
    float bmin[3] = {};
    float bmax[3] = {};
    float unitNormal[3] = { 0.0f, 0.0f, 1.0f };
    uint32_t cluster = QR_CLUSTER_NONE;
};

struct DtalSpatialCellKey
{
    int64_t x = 0;
    int64_t y = 0;
    int64_t z = 0;
    bool operator==(const DtalSpatialCellKey &other) const = default;
};

struct DtalSpatialCellKeyHash
{
    size_t operator()(const DtalSpatialCellKey &k) const noexcept
    {
        uint64_t h = uint64_t(k.x) * 0x9e3779b97f4a7c15ull;
        h ^= uint64_t(k.y) * 0xbf58476d1ce4e5b9ull;
        h ^= uint64_t(k.z) * 0x94d049bb133111ebull;
        return static_cast<size_t>(h ^ (h >> 32u));
    }
};

DtalSpatialCellKey SpatialCellForPoint(const float p[3])
{
    return DtalSpatialCellKey{
        int64_t(std::floor(double(p[0]) / double(kDtalSpatialCellSizeMeters))),
        int64_t(std::floor(double(p[1]) / double(kDtalSpatialCellSizeMeters))),
        int64_t(std::floor(double(p[2]) / double(kDtalSpatialCellSizeMeters))),
    };
}

bool RelNear1Pct(float a, float b)
{
    return std::fabs(a - b) <= kDtalGroupRelTol * (1.0f + std::fabs(a) + std::fabs(b));
}

bool IsDtalGroupShaftCompatible(const QrTexturedAreaLightUploadInfo &a,
                                const QrTexturedAreaLightUploadInfo &b)
{
    if ((a.lightShafts != 0u) != (b.lightShafts != 0u))
    {
        return false;
    }
    if (a.lightShafts == 0u)
    {
        return true;
    }
    return RelNear1Pct(a.lightShaftsPower, b.lightShaftsPower) &&
           RelNear1Pct(a.lightShaftsDistance, b.lightShaftsDistance) &&
           RelNear1Pct(a.lightShaftsFalloff, b.lightShaftsFalloff);
}

bool AreDtalGroupCandidatesCompatible(const DtalGroupCandidate &a, const DtalGroupCandidate &b)
{
    const QrTexturedAreaLightUploadInfo &la = a.info;
    const QrTexturedAreaLightUploadInfo &lb = b.info;
    if (a.cluster != b.cluster || la.material != lb.material || !IsDtalGroupShaftCompatible(la, lb))
    {
        return false;
    }
    for (int c = 0; c < 3; c++)
    {
        if (!RelNear1Pct(la.color.data[c], lb.color.data[c]))
        {
            return false;
        }
    }
    if (!RelNear1Pct(la.meanEmiss, lb.meanEmiss) || !RelNear1Pct(la.angleInner, lb.angleInner) ||
        !RelNear1Pct(la.angleOuter, lb.angleOuter))
    {
        return false;
    }
    return Dot3(a.unitNormal, b.unitNormal) >= kDtalGroupMinConeNormalDot;
}

uint64_t MakeDtalGroupBucketKey(const QrTexturedAreaLightUploadInfo &info, uint32_t cluster)
{
    const uint64_t base = (uint64_t(info.material) << 1u) | (info.lightShafts != 0u ? 1ull : 0ull);
    return base ^ (uint64_t(cluster) * 0x9e3779b97f4a7c15ull);
}

bool InitDtalGroupCandidate(const QrTexturedAreaLightUploadInfo &info, uint32_t cluster,
                            DtalGroupCandidate &out)
{
    if (info.projector > 0.5f || info.numVerts < 3 ||
        info.numVerts > MAX_TEXTURED_AREA_LIGHT_VERTS || !std::isfinite(info.area) ||
        !(info.area > 1.0e-6f))
    {
        return false;
    }
    out = {};
    out.info = info;
    out.numVerts = info.numVerts;
    out.cluster = cluster;
    double cx = 0.0;
    double cy = 0.0;
    double cz = 0.0;
    for (int axis = 0; axis < 3; axis++)
    {
        out.bmin[axis] = std::numeric_limits<float>::max();
        out.bmax[axis] = -std::numeric_limits<float>::max();
    }
    for (int k = 0; k < info.numVerts; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        for (int axis = 0; axis < 3; axis++)
        {
            const float coord = info.C.data[axis] + info.A.data[axis] * u + info.B.data[axis] * v;
            out.worldVerts[k].data[axis] = coord;
            out.bmin[axis] = std::min(out.bmin[axis], coord);
            out.bmax[axis] = std::max(out.bmax[axis], coord);
        }
        cx += double(out.worldVerts[k].data[0]);
        cy += double(out.worldVerts[k].data[1]);
        cz += double(out.worldVerts[k].data[2]);
    }
    const double invN = 1.0 / double(info.numVerts);
    out.center[0] = float(cx * invN);
    out.center[1] = float(cy * invN);
    out.center[2] = float(cz * invN);

    float n[3] = { info.normal.data[0], info.normal.data[1], info.normal.data[2] };
    if (Normalize3(n))
    {
        std::copy_n(n, 3, out.unitNormal);
    }
    return true;
}

bool IsCandidateCoplanarWithSeed(const DtalGroupCandidate &seed, const DtalGroupCandidate &cand)
{
    if (Dot3(seed.unitNormal, cand.unitNormal) < kDtalGroupMinConeNormalDot)
    {
        return false;
    }
    for (int k = 0; k < cand.numVerts; k++)
    {
        const float dx = cand.worldVerts[k].data[0] - seed.center[0];
        const float dy = cand.worldVerts[k].data[1] - seed.center[1];
        const float dz = cand.worldVerts[k].data[2] - seed.center[2];
        const float planeDist =
            std::fabs(dx * seed.unitNormal[0] + dy * seed.unitNormal[1] + dz * seed.unitNormal[2]);
        if (planeDist > kDtalGroupMaxPlaneOffsetMeters)
        {
            return false;
        }
    }
    return true;
}

bool IsCandidateAdjacentToBounds(const DtalGroupCandidate &cand, const float clusterMin[3],
                                 const float clusterMax[3])
{
    float gapSq = 0.0f;
    for (int axis = 0; axis < 3; axis++)
    {
        const float gap =
            std::max({ 0.0f, cand.bmin[axis] - clusterMax[axis], clusterMin[axis] - cand.bmax[axis] });
        gapSq += gap * gap;
    }
    return gapSq <= kDtalGroupMaxAdjacencyGapMeters * kDtalGroupMaxAdjacencyGapMeters;
}

float MaxVertexDistSqToCenter(const DtalGroupCandidate &cand, const float center[3])
{
    float maxDistSq = 0.0f;
    for (int k = 0; k < cand.numVerts; k++)
    {
        const float dx = cand.worldVerts[k].data[0] - center[0];
        const float dy = cand.worldVerts[k].data[1] - center[1];
        const float dz = cand.worldVerts[k].data[2] - center[2];
        maxDistSq = std::max(maxDistSq, dx * dx + dy * dy + dz * dz);
    }
    return maxDistSq;
}

void BuildDtalGroupAliasTable(std::vector<QrDtalMemberUpload> &members, size_t base, size_t count,
                              double totalArea)
{
    if (count == 0u || !(totalArea > 0.0))
    {
        return;
    }
    std::vector<double> scaled(count, 0.0);
    std::vector<size_t> small;
    std::vector<size_t> large;
    small.reserve(count);
    large.reserve(count);
    for (size_t i = 0; i < count; i++)
    {
        QrDtalMemberUpload &m = members[base + i];
        const double prob = double(m.area) / totalArea;
        m.marginalProb = float(prob);
        m.prob = 1.0f;
        m.aliasIndex = uint32_t(i);
        scaled[i] = prob * double(count);
        if (scaled[i] < 1.0)
        {
            small.push_back(i);
        }
        else
        {
            large.push_back(i);
        }
    }
    while (!small.empty() && !large.empty())
    {
        const size_t s = small.back();
        const size_t l = large.back();
        small.pop_back();
        large.pop_back();
        members[base + s].prob = std::clamp(float(scaled[s]), 0.0f, 1.0f);
        members[base + s].aliasIndex = uint32_t(l);
        scaled[l] = (scaled[l] + scaled[s]) - 1.0;
        if (scaled[l] < 1.0)
        {
            small.push_back(l);
        }
        else
        {
            large.push_back(l);
        }
    }
}

void FinalizeDtalGroup(const std::vector<DtalGroupCandidate> &candidates,
                       const std::vector<size_t> &cluster, EditorPreparedEmissiveBatch &out)
{
    const size_t memberBase = out.members.size();
    double totalArea = 0.0;
    double weightedCenter[3] = {};
    double normalSum[3] = {};
    float bmin[3] = { std::numeric_limits<float>::max(), std::numeric_limits<float>::max(),
                      std::numeric_limits<float>::max() };
    float bmax[3] = { -std::numeric_limits<float>::max(), -std::numeric_limits<float>::max(),
                      -std::numeric_limits<float>::max() };
    uint64_t minUniqueId = std::numeric_limits<uint64_t>::max();

    for (size_t idx : cluster)
    {
        const DtalGroupCandidate &cand = candidates[idx];
        const double w = double(cand.info.area);
        totalArea += w;
        minUniqueId = std::min(minUniqueId, cand.info.uniqueID);
        for (int axis = 0; axis < 3; axis++)
        {
            weightedCenter[axis] += w * double(cand.center[axis]);
            normalSum[axis] += w * double(cand.unitNormal[axis]);
        }
        for (int k = 0; k < cand.numVerts; k++)
        {
            for (int axis = 0; axis < 3; axis++)
            {
                bmin[axis] = std::min(bmin[axis], cand.worldVerts[k].data[axis]);
                bmax[axis] = std::max(bmax[axis], cand.worldVerts[k].data[axis]);
            }
        }
        QrDtalMemberUpload member = {};
        member.A = cand.info.A;
        member.area = cand.info.area;
        member.B = cand.info.B;
        member.numVerts = float(cand.numVerts);
        member.C = cand.info.C;
        member.normal = { cand.unitNormal[0], cand.unitNormal[1], cand.unitNormal[2] };
        std::copy_n(cand.info.uvVerts, MAX_TEXTURED_AREA_LIGHT_VERTS, member.uv);
        out.members.push_back(member);
    }

    BuildDtalGroupAliasTable(out.members, memberBase, cluster.size(), totalArea);

    const float center[3] = {
        float(weightedCenter[0] / totalArea),
        float(weightedCenter[1] / totalArea),
        float(weightedCenter[2] / totalArea),
    };
    float maxDistSq = 0.0f;
    for (size_t idx : cluster)
    {
        maxDistSq = std::max(maxDistSq, MaxVertexDistSqToCenter(candidates[idx], center));
    }
    float groupNormal[3] = { float(normalSum[0]), float(normalSum[1]), float(normalSum[2]) };
    if (!Normalize3(groupNormal))
    {
        groupNormal[0] = 0.0f;
        groupNormal[1] = 0.0f;
        groupNormal[2] = 1.0f;
    }

    const QrTexturedAreaLightUploadInfo &rep = candidates[cluster[0]].info;
    const float lum =
        0.2126f * rep.color.data[0] + 0.7152f * rep.color.data[1] + 0.0722f * rep.color.data[2];
    QrDtalGroupUploadInfo group = {};
    group.uniqueID = minUniqueId;
    group.color = rep.color;
    group.center = { center[0], center[1], center[2] };
    group.normal = { groupNormal[0], groupNormal[1], groupNormal[2] };
    group.boundsMin = { bmin[0], bmin[1], bmin[2] };
    group.boundsMax = { bmax[0], bmax[1], bmax[2] };
    group.material = rep.material;
    group.area = float(totalArea);
    group.meanEmiss = rep.meanEmiss;
    group.angleInner = rep.angleInner;
    group.angleOuter = rep.angleOuter;
    group.projector = 0.0f;
    group.reach = 0.0f;
    group.estimatedPower = float(totalArea) * rep.meanEmiss * lum;
    group.boundsRadius = std::sqrt(maxDistSq);
    group.memberBase = uint32_t(memberBase);
    group.memberCount = uint32_t(cluster.size());
    group.lightShafts = rep.lightShafts;
    group.lightShaftsPower = rep.lightShaftsPower;
    group.lightShaftsDistance = rep.lightShaftsDistance;
    group.lightShaftsFalloff = rep.lightShaftsFalloff;
    out.groups.push_back(group);
}

void EmitClusterOrSingletons(const std::vector<DtalGroupCandidate> &candidates,
                             const std::vector<size_t> &cluster, EditorPreparedEmissiveBatch &out)
{
    if (cluster.size() >= 2u && out.groups.size() < size_t(out.maxGroups) &&
        out.members.size() + cluster.size() <= QR_DTAL_MAX_UPLOAD_MEMBERS)
    {
        FinalizeDtalGroup(candidates, cluster, out);
        return;
    }
    for (size_t idx : cluster)
    {
        out.singletons.push_back(candidates[idx].info);
    }
}

struct DtalClusterAccum
{
    std::vector<size_t> members;
    double areaSum = 0.0;
    double weightedCenter[3] = {};
    float bmin[3] = {};
    float bmax[3] = {};
};

bool CanAddToDtalCluster(const std::vector<DtalGroupCandidate> &candidates,
                         const DtalClusterAccum &acc, const DtalGroupCandidate &cand)
{
    if (acc.members.size() >= kDtalGroupMaxMembers ||
        !IsCandidateCoplanarWithSeed(candidates[acc.members[0]], cand) ||
        !IsCandidateAdjacentToBounds(cand, acc.bmin, acc.bmax))
    {
        return false;
    }
    const double nextArea = acc.areaSum + double(cand.info.area);
    if (!(nextArea > 0.0))
    {
        return false;
    }
    const float nextCenter[3] = {
        float((acc.weightedCenter[0] + double(cand.center[0]) * double(cand.info.area)) / nextArea),
        float((acc.weightedCenter[1] + double(cand.center[1]) * double(cand.info.area)) / nextArea),
        float((acc.weightedCenter[2] + double(cand.center[2]) * double(cand.info.area)) / nextArea),
    };
    const float maxRadSq = kDtalGroupMaxRadiusMeters * kDtalGroupMaxRadiusMeters;
    if (MaxVertexDistSqToCenter(cand, nextCenter) > maxRadSq)
    {
        return false;
    }
    for (size_t idx : acc.members)
    {
        if (MaxVertexDistSqToCenter(candidates[idx], nextCenter) > maxRadSq)
        {
            return false;
        }
    }
    return true;
}

using DtalSpatialGrid =
    std::unordered_map<DtalSpatialCellKey, std::vector<size_t>, DtalSpatialCellKeyHash>;

bool TryGrowDtalClusterFromCell(const std::vector<DtalGroupCandidate> &candidates,
                                const std::vector<size_t> &bucket, const std::vector<size_t> &slots,
                                std::vector<uint8_t> &assigned, DtalClusterAccum &acc,
                                size_t existingMembers)
{
    bool addedAny = false;
    for (size_t slot : slots)
    {
        if (assigned[slot] != 0u || acc.members.size() >= kDtalGroupMaxMembers ||
            existingMembers + acc.members.size() >= QR_DTAL_MAX_UPLOAD_MEMBERS)
        {
            continue;
        }
        const DtalGroupCandidate &cand = candidates[bucket[slot]];
        if (!CanAddToDtalCluster(candidates, acc, cand))
        {
            continue;
        }
        assigned[slot] = 1u;
        acc.members.push_back(bucket[slot]);
        const double w = double(cand.info.area);
        acc.areaSum += w;
        for (int axis = 0; axis < 3; axis++)
        {
            acc.weightedCenter[axis] += w * double(cand.center[axis]);
            acc.bmin[axis] = std::min(acc.bmin[axis], cand.bmin[axis]);
            acc.bmax[axis] = std::max(acc.bmax[axis], cand.bmax[axis]);
        }
        addedAny = true;
    }
    return addedAny;
}

void GrowDtalClusterFromNeighbors(const std::vector<DtalGroupCandidate> &candidates,
                                  const std::vector<size_t> &bucket, const DtalSpatialGrid &grid,
                                  std::vector<uint8_t> &assigned, DtalClusterAccum &acc,
                                  size_t existingMembers)
{
    const DtalSpatialCellKey baseCell = SpatialCellForPoint(candidates[acc.members[0]].center);
    bool added = false;
    do
    {
        added = false;
        for (int64_t dz = -1; dz <= 1 && acc.members.size() < kDtalGroupMaxMembers; dz++)
        {
            for (int64_t dy = -1; dy <= 1 && acc.members.size() < kDtalGroupMaxMembers; dy++)
            {
                for (int64_t dx = -1; dx <= 1 && acc.members.size() < kDtalGroupMaxMembers; dx++)
                {
                    const auto it = grid.find(
                        DtalSpatialCellKey{ baseCell.x + dx, baseCell.y + dy, baseCell.z + dz });
                    if (it != grid.end() &&
                        TryGrowDtalClusterFromCell(candidates, bucket, it->second, assigned, acc,
                                                   existingMembers))
                    {
                        added = true;
                    }
                }
            }
        }
    } while (added && acc.members.size() < kDtalGroupMaxMembers);
}

void ClusterDtalCompatibilityBucket(const std::vector<DtalGroupCandidate> &candidates,
                                    const std::vector<size_t> &bucket,
                                    EditorPreparedEmissiveBatch &out)
{
    if (bucket.size() <= 1u || out.maxGroups <= 0)
    {
        for (size_t idx : bucket)
        {
            out.singletons.push_back(candidates[idx].info);
        }
        return;
    }

    DtalSpatialGrid grid;
    grid.reserve(bucket.size());
    for (size_t slot = 0; slot < bucket.size(); slot++)
    {
        grid[SpatialCellForPoint(candidates[bucket[slot]].center)].push_back(slot);
    }

    std::vector<uint8_t> assigned(bucket.size(), 0u);
    DtalClusterAccum acc;
    acc.members.reserve(kDtalGroupMaxMembers);
    for (size_t slot = 0; slot < bucket.size(); slot++)
    {
        if (assigned[slot] != 0u)
        {
            continue;
        }
        assigned[slot] = 1u;
        const DtalGroupCandidate &seed = candidates[bucket[slot]];
        acc.members.clear();
        acc.members.push_back(bucket[slot]);
        acc.areaSum = double(seed.info.area);
        for (int axis = 0; axis < 3; axis++)
        {
            acc.weightedCenter[axis] = acc.areaSum * double(seed.center[axis]);
            acc.bmin[axis] = seed.bmin[axis];
            acc.bmax[axis] = seed.bmax[axis];
        }
        if (out.groups.size() < size_t(out.maxGroups) &&
            out.members.size() + 2u <= QR_DTAL_MAX_UPLOAD_MEMBERS)
        {
            GrowDtalClusterFromNeighbors(candidates, bucket, grid, assigned, acc,
                                         out.members.size());
        }
        EmitClusterOrSingletons(candidates, acc.members, out);
    }
}

void AppendStaticDtalCandidate(const QrTexturedAreaLightUploadInfo &info, uint32_t cluster,
                               std::vector<DtalGroupCandidate> &candidates,
                               std::vector<std::vector<size_t>> &subBuckets,
                               std::unordered_map<uint64_t, std::vector<size_t>> &bucketLookup,
                               EditorPreparedEmissiveBatch &out)
{
    DtalGroupCandidate cand;
    if (out.maxGroups <= 0 || !InitDtalGroupCandidate(info, cluster, cand))
    {
        out.singletons.push_back(info);
        return;
    }
    const size_t candIndex = candidates.size();
    candidates.push_back(cand);
    std::vector<size_t> &subBucketIds = bucketLookup[MakeDtalGroupBucketKey(info, cluster)];
    for (size_t subId : subBucketIds)
    {
        const size_t repIndex = subBuckets[subId][0];
        if (AreDtalGroupCandidatesCompatible(candidates[repIndex], cand))
        {
            subBuckets[subId].push_back(candIndex);
            return;
        }
    }
    const size_t newSubId = subBuckets.size();
    subBuckets.push_back({ candIndex });
    subBucketIds.push_back(newSubId);
}

} // namespace

bool EditorSurfaceHasAnimatedTcMods(const EditorScene &scene,
                                    const EditorMaterialTable &materials, size_t surfaceIndex)
{
    const std::vector<EditorTcMod> *tcMods =
        FindSurfaceAnimatedTcMods(scene, materials, surfaceIndex);
    if (tcMods == nullptr)
    {
        return false;
    }
    for (const EditorTcMod &mod : *tcMods)
    {
        if (mod.type == EditorTcModType::Scroll || mod.type == EditorTcModType::Rotate ||
            mod.type == EditorTcModType::Stretch || mod.type == EditorTcModType::Turb)
        {
            return true;
        }
    }
    return false;
}

void ApplyEditorSurfaceAnimatedTcModsToAreaLight(const EditorScene &scene,
                                                 const EditorMaterialTable &materials,
                                                 size_t surfaceIndex, float timeSeconds,
                                                 QrTexturedAreaLightUploadInfo &info)
{
    ApplySurfaceAnimatedTcModsToAreaLight(scene, materials, surfaceIndex, timeSeconds, info);
}

void BuildPreparedEditorEmissiveBatch(const EditorScene &scene,
                                      const EditorMaterialTable &materials,
                                      const std::vector<EditorEmissiveLight> &emissiveLights,
                                      int32_t maxGroups, EditorPreparedEmissiveBatch &out)
{
    out.groups.clear();
    out.members.clear();
    out.singletons.clear();
    out.animatedIndices.clear();
    out.maxGroups = maxGroups;

    std::vector<DtalGroupCandidate> candidates;
    std::vector<std::vector<size_t>> subBuckets;
    std::unordered_map<uint64_t, std::vector<size_t>> bucketLookup;
    candidates.reserve(emissiveLights.size());

    for (size_t i = 0; i < emissiveLights.size(); i++)
    {
        const EditorEmissiveLight &entry = emissiveLights[i];
        if (EditorSurfaceHasAnimatedTcMods(scene, materials, entry.surfaceIndex))
        {
            out.animatedIndices.push_back(i);
            continue;
        }
        QrTexturedAreaLightUploadInfo info = entry.info;
        EditorMetersAreaLight(info);
        if (info.material == QR_NO_MATERIAL)
        {
            for (int c = 0; c < 3; c++)
            {
                info.color.data[c] *= info.meanEmiss;
            }
            info.meanEmiss = 1.0f;
        }
        AppendStaticDtalCandidate(info, entry.cluster, candidates, subBuckets, bucketLookup, out);
    }

    for (const std::vector<size_t> &bucket : subBuckets)
    {
        ClusterDtalCompatibilityBucket(candidates, bucket, out);
    }
}

void BuildEditorSceneEmissiveLights(const EditorScene &scene,
                                    const EditorMaterialTable &materials,
                                    const EditorRenderSettings &settings,
                                    const EditorDtalMaterialLookup &lookup,
                                    EditorDtalBuildResult &out)
{
    out = EditorDtalBuildResult{};
    std::vector<uint32_t> qualifiedAliasIds;
    std::vector<EditorGeneratedLightBase> proxyBases;
    std::vector<EditorGeneratedLightBase> surfaceDlightBases;

    if (settings.truelight > 0.0f || lookup.isFaceDlightEnabled)
    {
        const float globalFactor =
            ComputeEditorGlobalLightScale(settings) * std::max(0.0f, settings.emissionLightIntensity);
        const float intensityScale = kEditorEmissionLightScale * globalFactor;

        std::vector<AliasInstanceGroup> aliasGroups;
        std::unordered_map<uint32_t, size_t> aliasGroupIndex;
        SurfaceBuildContext ctx{
            scene, materials, settings, lookup, intensityScale, aliasGroups, aliasGroupIndex, out,
            proxyBases, surfaceDlightBases,
        };
        for (size_t surfaceIndex = 0; surfaceIndex < scene.surfaces.size(); surfaceIndex++)
        {
            CollectSurfaceForSceneEmissiveLights(ctx, surfaceIndex);
        }

        if (settings.truelight > 0.0f)
        {
            AppendCappedAliasInstanceLights(aliasGroups, settings.dtalModelBudget,
                                            out.emissiveLights, out.counts, qualifiedAliasIds);
        }
    }

    CollectAliasBases(scene, materials, settings, qualifiedAliasIds, out.generatedLightBases);
    if (settings.truelight > 0.0f)
    {
        for (EditorGeneratedLightBase &proxy : proxyBases)
        {
            out.generatedLightBases.push_back(std::move(proxy));
        }
    }
    for (EditorGeneratedLightBase &dlight : surfaceDlightBases)
    {
        out.generatedLightBases.push_back(std::move(dlight));
    }
}

QrResult UploadEditorEmissiveLights(QrInstance instance, const EditorScene &scene,
                                    const EditorMaterialTable &materials,
                                    const std::vector<EditorEmissiveLight> &emissiveLights,
                                    float timeSeconds,
                                    const std::vector<EditorEmissiveLight> *extraDynamicLights)
{
    const size_t staticCount = emissiveLights.size();
    const size_t extraCount = extraDynamicLights != nullptr ? extraDynamicLights->size() : 0u;
    if (instance == nullptr || (staticCount + extraCount) == 0u)
    {
        return QR_SUCCESS;
    }

    // Quake 3 q3map_surfacelight area lights stay steady while rgbGen wave shader stages animate
    // visually on surface overlays via UploadWorldOverlays; modulating area-light RGB with wave
    // stages drives lights below IsColorTooDim and causes 7-10 Hz room strobing and cluster churn.
    EditorPreparedEmissiveBatch prepared;
    BuildPreparedEditorEmissiveBatch(scene, materials, emissiveLights, kDefaultDtalMaxGroups,
                                     prepared);

    if (!prepared.groups.empty())
    {
        const QrDtalGroupUploadBatch batch{
            uint32_t(prepared.groups.size()),
            prepared.groups.data(),
            uint32_t(prepared.members.size()),
            prepared.members.data(),
        };
        const QrResult groupResult = qrUploadDtalGroups(instance, &batch);
        if (groupResult != QR_SUCCESS)
        {
            return groupResult;
        }
    }

    if (prepared.animatedIndices.empty() && extraCount == 0u)
    {
        return prepared.singletons.empty()
                   ? QR_SUCCESS
                   : qrUploadTexturedAreaLights(instance, prepared.singletons.data(),
                                                uint32_t(prepared.singletons.size()));
    }

    std::vector<QrTexturedAreaLightUploadInfo> infos;
    infos.reserve(prepared.singletons.size() + prepared.animatedIndices.size() + extraCount);
    infos.insert(infos.end(), prepared.singletons.begin(), prepared.singletons.end());
    for (size_t idx : prepared.animatedIndices)
    {
        const EditorEmissiveLight &entry = emissiveLights[idx];
        QrTexturedAreaLightUploadInfo info = entry.info;
        ApplySurfaceAnimatedTcModsToAreaLight(scene, materials, entry.surfaceIndex, timeSeconds,
                                              info);
        EditorMetersAreaLight(info);
        infos.push_back(info);
    }

    if (extraDynamicLights != nullptr)
    {
        for (const EditorEmissiveLight &dyn : *extraDynamicLights)
        {
            QrTexturedAreaLightUploadInfo info = dyn.info;
            EditorMetersAreaLight(info);
            infos.push_back(info);
        }
    }

    return infos.empty() ? QR_SUCCESS
                         : qrUploadTexturedAreaLights(instance, infos.data(), uint32_t(infos.size()));
}

void MergeDynamicDirectionalCandidates(const EditorMaterialEmission &emission,
                                      std::vector<EditorEmissiveLight> &candidates)
{
    const uint8_t kind = emission.hasGlow ? 1 : 0;
    std::vector<BrushDtalCluster> clusters;
    clusters.reserve(candidates.size());
    for (size_t i = 0; i < candidates.size(); i++)
    {
        BrushDtalCluster c;
        InitBrushDtalCluster(candidates[i], kind, i, c);
        clusters.push_back(std::move(c));
    }
    MergeDirectionalBrushClusters(emission, nullptr, nullptr, clusters);

    candidates.clear();
    for (const BrushDtalCluster &c : clusters)
    {
        if (c.active)
        {
            candidates.push_back(c.light);
        }
    }
}

namespace
{

constexpr size_t kMaxDynamicDtalCacheEntries = 256u;

struct CachedDynamicMeshCluster
{
    EditorEmissiveLight light;
    bool usesGlowMean = false;
};

using CachedDynamicMeshClusterList = std::vector<CachedDynamicMeshCluster>;
using CachedDynamicMeshClusterPtr = std::shared_ptr<const CachedDynamicMeshClusterList>;

struct DynamicMeshDtalCacheKey
{
    uint64_t modelKey = 0;
    uint32_t skin = 0;
    uint32_t frame = 0;
    uint64_t vertexCount = 0;
    uint64_t indexCount = 0;
    uint64_t triangleHash = 0;
    uint32_t glowUvBits[4] = {};
    uint8_t  masked = 0;
    uint8_t  hasGlow = 0;
    uint8_t  directionalMode = 0;
    uint8_t  hasMaskedMaterial = 0;

    bool operator==(const DynamicMeshDtalCacheKey &other) const = default;
};

uint64_t MixHash64(uint64_t h, uint64_t v)
{
    v += 0x9e3779b97f4a7c15ull;
    v = (v ^ (v >> 30u)) * 0xbf58476d1ce4e5b9ull;
    v = (v ^ (v >> 27u)) * 0x94d049bb133111ebull;
    v ^= v >> 31u;
    h ^= v + 0x9e3779b97f4a7c15ull + (h << 6u) + (h >> 2u);
    return h;
}

struct DynamicMeshDtalCacheKeyHash
{
    size_t operator()(const DynamicMeshDtalCacheKey &k) const noexcept
    {
        uint64_t h = 0x517cc1b727220a95ull;
        h = MixHash64(h, k.modelKey);
        h = MixHash64(h, (uint64_t(k.skin) << 32u) | uint64_t(k.frame));
        h = MixHash64(h, k.vertexCount);
        h = MixHash64(h, k.indexCount);
        h = MixHash64(h, k.triangleHash);
        h = MixHash64(h, (uint64_t(k.glowUvBits[0]) << 32u) | uint64_t(k.glowUvBits[1]));
        h = MixHash64(h, (uint64_t(k.glowUvBits[2]) << 32u) | uint64_t(k.glowUvBits[3]));
        const uint64_t flags = uint64_t(k.masked) | (uint64_t(k.hasGlow) << 8u) |
                               (uint64_t(k.directionalMode) << 16u) |
                               (uint64_t(k.hasMaskedMaterial) << 24u);
        h = MixHash64(h, flags);
        return static_cast<size_t>(h);
    }
};

uint64_t ComputeDynamicMeshTriangleHash(const std::vector<QrVertex> &vertices,
                                        const std::vector<uint32_t> &indices)
{
    uint64_t h = MixHash64(0x9e3779b97f4a7c15ull, uint64_t(vertices.size()));
    h = MixHash64(h, uint64_t(indices.size()));

    for (const QrVertex &v : vertices)
    {
        const uint64_t px = (uint64_t(std::bit_cast<uint32_t>(v.position[0])) << 32u) |
                            uint64_t(std::bit_cast<uint32_t>(v.position[1]));
        const uint64_t pz = (uint64_t(std::bit_cast<uint32_t>(v.position[2])) << 32u) |
                            uint64_t(std::bit_cast<uint32_t>(v.normal[0]));
        const uint64_t nn = (uint64_t(std::bit_cast<uint32_t>(v.normal[1])) << 32u) |
                            uint64_t(std::bit_cast<uint32_t>(v.normal[2]));
        const uint64_t uv = (uint64_t(std::bit_cast<uint32_t>(v.texCoord[0])) << 32u) |
                            uint64_t(std::bit_cast<uint32_t>(v.texCoord[1]));
        h = MixHash64(h, px);
        h = MixHash64(h, pz);
        h = MixHash64(h, nn);
        h = MixHash64(h, uv);
    }

    size_t i = 0;
    for (; i + 1 < indices.size(); i += 2)
    {
        const uint64_t pair = (uint64_t(indices[i]) << 32u) | uint64_t(indices[i + 1]);
        h = MixHash64(h, pair);
    }
    if (i < indices.size())
    {
        h = MixHash64(h, uint64_t(indices[i]));
    }
    return h;
}

class DynamicMeshDtalCache
{
public:
    CachedDynamicMeshClusterPtr Find(const DynamicMeshDtalCacheKey &key)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto it = index.find(key);
        if (it == index.end())
        {
            return nullptr;
        }
        lru.splice(lru.begin(), lru, it->second);
        return it->second->clusters;
    }

    void Insert(const DynamicMeshDtalCacheKey &key, CachedDynamicMeshClusterPtr clusters)
    {
        std::lock_guard<std::mutex> lock(mutex);
        const auto existing = index.find(key);
        if (existing != index.end())
        {
            existing->second->clusters = std::move(clusters);
            lru.splice(lru.begin(), lru, existing->second);
            return;
        }
        if (index.size() >= kMaxDynamicDtalCacheEntries && !lru.empty())
        {
            index.erase(lru.back().key);
            lru.pop_back();
        }
        lru.push_front(CacheNode{ key, std::move(clusters) });
        index.emplace(key, lru.begin());
    }

private:
    struct CacheNode
    {
        DynamicMeshDtalCacheKey key;
        CachedDynamicMeshClusterPtr clusters;
    };

    std::mutex mutex;
    std::list<CacheNode> lru;
    std::unordered_map<DynamicMeshDtalCacheKey, std::list<CacheNode>::iterator,
                       DynamicMeshDtalCacheKeyHash> index;
};

DynamicMeshDtalCache &GetDynamicMeshDtalCache()
{
    static DynamicMeshDtalCache cache;
    return cache;
}

DynamicMeshDtalCacheKey MakeDynamicMeshDtalCacheKey(const EditorDynamicMeshDtalRequest &request,
                                                    bool masked, bool directionalMode)
{
    DynamicMeshDtalCacheKey key;
    key.modelKey = request.modelKey;
    key.skin = request.skin;
    key.frame = request.frame;
    key.vertexCount = uint64_t(request.vertices->size());
    key.indexCount = uint64_t(request.indices->size());
    key.triangleHash = ComputeDynamicMeshTriangleHash(*request.vertices, *request.indices);
    key.masked = masked ? 1u : 0u;
    key.hasGlow = (masked && request.emission.hasGlow) ? 1u : 0u;
    key.directionalMode = directionalMode ? 1u : 0u;
    const bool unbindUniform =
        ShouldUnbindDynamicUniformGlow(request.emission, *request.params);
    key.hasMaskedMaterial =
        (masked && request.lightMaterial != QR_NO_MATERIAL && !unbindUniform) ? 1u : 0u;
    if (key.hasGlow != 0u)
    {
        key.glowUvBits[0] = std::bit_cast<uint32_t>(request.emission.glowUvMin[0]);
        key.glowUvBits[1] = std::bit_cast<uint32_t>(request.emission.glowUvMin[1]);
        key.glowUvBits[2] = std::bit_cast<uint32_t>(request.emission.glowUvMax[0]);
        key.glowUvBits[3] = std::bit_cast<uint32_t>(request.emission.glowUvMax[1]);
    }
    return key;
}

void TransformVector3x3(const float m[3][4], const float in[3], float out[3])
{
    out[0] = m[0][0] * in[0] + m[0][1] * in[1] + m[0][2] * in[2];
    out[1] = m[1][0] * in[0] + m[1][1] * in[1] + m[1][2] * in[2];
    out[2] = m[2][0] * in[0] + m[2][1] * in[1] + m[2][2] * in[2];
}

void TransformPoint3x4(const float m[3][4], const float in[3], float out[3])
{
    out[0] = m[0][0] * in[0] + m[0][1] * in[1] + m[0][2] * in[2] + m[0][3];
    out[1] = m[1][0] * in[0] + m[1][1] * in[1] + m[1][2] * in[2] + m[1][3];
    out[2] = m[2][0] * in[0] + m[2][1] * in[1] + m[2][2] * in[2] + m[2][3];
}

void TransformAreaLightBy3x4(const QrTransform &xform, QrTexturedAreaLightUploadInfo &info,
                             float center[3])
{
    const auto &m = xform.matrix;
    const float origA[3] = { info.A.data[0], info.A.data[1], info.A.data[2] };
    const float origB[3] = { info.B.data[0], info.B.data[1], info.B.data[2] };
    const float origC[3] = { info.C.data[0], info.C.data[1], info.C.data[2] };
    const float origCenter[3] = { center[0], center[1], center[2] };
    const float origNormal[3] = { info.normal.data[0], info.normal.data[1], info.normal.data[2] };

    TransformVector3x3(m, origA, info.A.data);
    TransformVector3x3(m, origB, info.B.data);
    TransformPoint3x4(m, origC, info.C.data);
    TransformPoint3x4(m, origCenter, center);

    float cof0[3] = {};
    float cof1[3] = {};
    float cof2[3] = {};
    Cross3(m[1], m[2], cof0);
    Cross3(m[2], m[0], cof1);
    Cross3(m[0], m[1], cof2);
    const float det = Dot3(m[0], cof0);

    float newNormal[3] = {
        Dot3(cof0, origNormal),
        Dot3(cof1, origNormal),
        Dot3(cof2, origNormal),
    };
    if (det < 0.0f)
    {
        newNormal[0] = -newNormal[0];
        newNormal[1] = -newNormal[1];
        newNormal[2] = -newNormal[2];
    }
    if (Normalize3(newNormal))
    {
        std::copy_n(newNormal, 3, info.normal.data);
    }

    float origCross[3] = {};
    float newCross[3] = {};
    Cross3(origA, origB, origCross);
    Cross3(info.A.data, info.B.data, newCross);
    const float origJ = Length3(origCross);
    const float newJ = Length3(newCross);
    if (origJ > 1.0e-12f && newJ > 0.0f)
    {
        info.area *= newJ / origJ;
    }
    else if (std::fabs(det) > 1.0e-12f)
    {
        info.area *= std::pow(std::fabs(det), 2.0f / 3.0f);
    }
}

void PrepareSentinelDynamicBuildRequest(const EditorDynamicMeshDtalRequest &request, bool masked,
                                        EditorMaterialParams &buildParams,
                                        EditorDynamicMeshDtalRequest &buildReq)
{
    // Use distinct sentinel mean/glowMean values while building cached geometry so each
    // emitted cluster records accurately whether it used glowMean or mean.
    buildReq = request;
    buildParams = *request.params;
    buildParams.hasLightColor = true;
    buildParams.lightColor[0] = 1.0f;
    buildParams.lightColor[1] = 1.0f;
    buildParams.lightColor[2] = 1.0f;
    buildParams.lightBrightness = 1.0f;
    buildReq.params = &buildParams;
    const bool keepMaskedMat =
        masked && request.lightMaterial != QR_NO_MATERIAL &&
        !(ShouldUnbindDynamicUniformGlow(request.emission, *request.params) &&
          !request.emission.hasGlow);
    buildReq.lightMaterial = keepMaskedMat ? 1u : QR_NO_MATERIAL;
    buildReq.cluster = QR_CLUSTER_NONE;
    buildReq.budgetRemaining = nullptr;
    buildReq.nextUniqueId = nullptr;
    buildReq.modelTransform = nullptr;
    if (masked && buildReq.emission.hasGlow)
    {
        buildReq.emission.mean = 1.0f;
        buildReq.emission.glowMean = 2.0f;
    }
}

void CollectDynamicMeshCandidates(const DynamicTriEmitParams &emit,
                                  const std::vector<ModelTriRank> &ranked, bool directionalMode,
                                  std::vector<EditorEmissiveLight> &candidates)
{
    if (!directionalMode)
    {
        int32_t dummyBudget = 512;
        BuildMergedCoplanarDynamicLights(emit, ranked, 512, dummyBudget, candidates);
        return;
    }

    const size_t scanCount = std::min<size_t>(ranked.size(), 512u);
    candidates.reserve(scanCount);
    std::vector<QrFloat3D> triPos(3);
    std::vector<QrFloat2D> triUv(3);
    for (size_t t = 0; t < scanCount; t++)
    {
        AppendDynamicMeshTriangleLights(emit, ranked[t], triPos, triUv, candidates);
    }
    if (candidates.empty())
    {
        return;
    }
    MergeDynamicDirectionalCandidates(emit.request.emission, candidates);
    std::stable_sort(candidates.begin(), candidates.end(),
                     [](const EditorEmissiveLight &a, const EditorEmissiveLight &b) {
                         return a.info.area > b.info.area;
                     });
}

CachedDynamicMeshClusterPtr BuildDynamicMeshDtalClustersUncached(
    const EditorDynamicMeshDtalRequest &request, bool masked, bool directionalMode)
{
    auto result = std::make_shared<CachedDynamicMeshClusterList>();
    const EditorMaterialEmission *glowFilter =
        (masked && request.emission.hasGlow) ? &request.emission : nullptr;
    const float minInputArea = directionalMode ? kDynamicMinEmitArea : kDynamicMinInputTriArea;
    const std::vector<ModelTriRank> ranked =
        CollectRankedModelTriangles(*request.vertices, *request.indices, glowFilter, minInputArea);
    if (ranked.empty())
    {
        return result;
    }

    EditorMaterialParams buildParams;
    EditorDynamicMeshDtalRequest buildReq;
    PrepareSentinelDynamicBuildRequest(request, masked, buildParams, buildReq);
    const DynamicTriEmitParams emit{
        buildReq,
        buildParams.lightColor,
        1.0f,
        masked,
        0.0f,
        0.0f,
    };

    std::vector<EditorEmissiveLight> candidates;
    CollectDynamicMeshCandidates(emit, ranked, directionalMode, candidates);
    if (candidates.empty())
    {
        return result;
    }

    result->reserve(candidates.size());
    const bool useSentinelGlow = masked && buildReq.emission.hasGlow;
    for (const EditorEmissiveLight &cand : candidates)
    {
        const bool usesGlowMean = useSentinelGlow && cand.info.meanEmiss > 1.5f;
        result->push_back(CachedDynamicMeshCluster{ cand, usesGlowMean });
    }
    return result;
}

struct CachedDynamicLightAppendArgs
{
    const EditorDynamicMeshDtalRequest &request;
    const CachedDynamicMeshClusterList &cached;
    bool masked = false;
    float innerRad = 0.0f;
    float outerRad = 0.0f;
    int32_t maxPolys = 0;
};

struct DynamicLightTintAndId
{
    const float *color = nullptr;
    float gain = 0.0f;
    uint64_t uniqueId = 0;
};

void PopulateDynamicLightFromCachedEntry(const CachedDynamicLightAppendArgs &args,
                                         const CachedDynamicMeshCluster &entry,
                                         const DynamicLightTintAndId &tint,
                                         EditorEmissiveLight &item)
{
    const EditorDynamicMeshDtalRequest &request = args.request;
    const EditorMaterialParams &params = *request.params;
    item = entry.light;
    if (request.modelTransform != nullptr)
    {
        TransformAreaLightBy3x4(*request.modelTransform, item.info, item.center);
    }
    item.cluster = request.cluster;
    item.isAliasModel = true;

    QrTexturedAreaLightUploadInfo &info = item.info;
    info.uniqueID = tint.uniqueId;
    info.color = { tint.color[0] * tint.gain, tint.color[1] * tint.gain, tint.color[2] * tint.gain };
    const bool unbindUniform =
        ShouldUnbindDynamicUniformGlow(request.emission, params) &&
        (entry.usesGlowMean || !request.emission.hasGlow);
    info.meanEmiss = args.masked
                         ? (entry.usesGlowMean ? request.emission.glowMean : request.emission.mean)
                         : 1.0f;
    info.material = (args.masked && !unbindUniform) ? request.lightMaterial : QR_NO_MATERIAL;
    info.angleInner = args.innerRad;
    info.angleOuter = args.outerRad;
    info.projector = params.lightProjector ? 1.0f : 0.0f;
    info.isStatic = 0;
    info.lightShafts = params.lightShafts ? 1u : 0u;
    info.lightShaftsPower = std::max(0.0f, params.lightShaftsPower);
    info.lightShaftsDistance = std::max(0.0f, params.lightShaftsDistance);
    info.lightShaftsFalloff = std::max(0.01f, params.lightShaftsFalloff);

    const float *c = info.color.data;
    item.power =
        info.area * info.meanEmiss * (0.2125f * c[0] + 0.7154f * c[1] + 0.0721f * c[2]);
}

void AppendCappedCachedDynamicMeshLights(const CachedDynamicLightAppendArgs &args, int32_t &budget,
                                         std::vector<EditorEmissiveLight> &outLights)
{
    const EditorDynamicMeshDtalRequest &request = args.request;
    const EditorRenderSettings &settings = *request.settings;
    const EditorMaterialParams &params = *request.params;
    const bool hasEmissionColor = request.emission.valid && request.emission.meanBase > 1.0e-6f;
    const float *colorPtr =
        (params.hasLightColor || !hasEmissionColor) ? params.lightColor : request.emission.color;
    const float globalFactor =
        ComputeEditorGlobalLightScale(settings) * std::max(0.0f, settings.emissionLightIntensity);
    const float gain = params.lightBrightness * kEditorEmissionLightScale * globalFactor;

    const int32_t take =
        std::min<int32_t>(int32_t(args.cached.size()), std::min(args.maxPolys, budget));
    for (int32_t t = 0; t < take; t++)
    {
        const uint64_t uniqueId = request.nextUniqueId != nullptr
                                      ? ((*request.nextUniqueId)++)
                                      : (kEditorFirstEmissiveLightUniqueID + outLights.size());
        EditorEmissiveLight item;
        PopulateDynamicLightFromCachedEntry(args, args.cached[size_t(t)],
                                            DynamicLightTintAndId{ colorPtr, gain, uniqueId },
                                            item);
        outLights.push_back(item);
        budget--;
    }
}

} // namespace

void BuildEditorDynamicMeshAreaLights(const EditorDynamicMeshDtalRequest &request,
                                      std::vector<EditorEmissiveLight> &outLights)
{
    int32_t budget = 0;
    int32_t maxPolys = 0;
    if (!CanBuildDynamicMeshAreaLights(request, budget, maxPolys))
    {
        return;
    }

    const EditorMaterialParams &params = *request.params;
    const bool masked =
        request.emission.valid && !request.emission.uniform && request.emission.meanBase > 1.0e-6f;
    float innerRad = 0.0f;
    float outerRad = 0.0f;
    EmissiveCone(params.lightFocus, params.lightFocusSoft, params.lightProjector, innerRad,
                 outerRad);
    const bool directionalMode =
        params.lightProjector || (outerRad > 0.0f && outerRad <= kDirectionalMaxOuterAngle);

    const DynamicMeshDtalCacheKey cacheKey =
        MakeDynamicMeshDtalCacheKey(request, masked, directionalMode);
    DynamicMeshDtalCache &cache = GetDynamicMeshDtalCache();
    CachedDynamicMeshClusterPtr cached = cache.Find(cacheKey);
    if (!cached)
    {
        cached = BuildDynamicMeshDtalClustersUncached(request, masked, directionalMode);
        cache.Insert(cacheKey, cached);
    }
    if (cached->empty())
    {
        return;
    }

    const CachedDynamicLightAppendArgs appendArgs{
        request, *cached, masked, innerRad, outerRad, maxPolys,
    };
    AppendCappedCachedDynamicMeshLights(appendArgs, budget, outLights);

    if (request.budgetRemaining != nullptr)
    {
        *request.budgetRemaining = budget;
    }
}

const EditorEmitterLightOverride *FindEditorEmitterOverride(
    const std::vector<EditorEmitterLightOverride> &overrides, const std::string &name,
    uint64_t uniqueID)
{
    if (name.empty())
    {
        return nullptr;
    }

    std::vector<std::string> candidates;
    BuildEmitterOverrideCandidates(name, candidates);

    if (uniqueID != 0)
    {
        const std::string suffix = "#" + std::to_string(uniqueID);
        for (const std::string &base : candidates)
        {
            if (const EditorEmitterLightOverride *found =
                    FindEmitterOverrideExact(overrides, base + suffix))
            {
                return found;
            }
        }
    }

    for (const std::string &base : candidates)
    {
        if (const EditorEmitterLightOverride *found = FindEmitterOverrideExact(overrides, base))
        {
            return found;
        }
    }
    return nullptr;
}

EditorLight ResolveEditorSingleGeneratedLight(const EditorGeneratedLightBase &base,
                                              const EditorEmitterLightOverride *ov,
                                              const EditorRenderSettings &settings,
                                              const EditorScene &scene)
{
    EditorLight light;
    std::copy_n(base.position, 3, light.position);
    light.className = base.name;
    light.emitterUniqueID = base.uniqueID;
    light.modelSizeMeters = base.modelSizeMeters;

    ApplyGeneratedOverrideSpotAndOffset(base, ov, light);
    ApplyGeneratedOverrideRadiometry(base, ov, settings, light);

    const float offX = light.hasOffset ? light.offset[0] : 0.0f;
    const float offY = light.hasOffset ? light.offset[1] : 0.0f;
    const float offZ = light.hasOffset ? light.offset[2] : 0.0f;
    const float effectivePos[3] = {
        light.position[0] + offX,
        light.position[1] + offY,
        light.position[2] + offZ,
    };
    light.cluster = ResolveEditorLightCluster(scene, effectivePos);
    if (light.cluster == 0 || light.cluster == QR_CLUSTER_NONE)
    {
        light.cluster = ResolveEditorLightCluster(scene, light.position);
    }
    return light;
}
