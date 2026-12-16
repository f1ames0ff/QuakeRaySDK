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

#include "EditorPhysicsDebug.h"

#include "EditorGui.h"
#include "EditorViewport.h"

#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
#include <qray/physics.h>
#endif

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <unordered_map>
#include <unordered_set>
#include <utility>
#include <vector>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr int kCircleSegments = 20;

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

Vec3 Sub3(const Vec3 &a, const Vec3 &b)
{
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}

Vec3 Add3(const Vec3 &a, const Vec3 &b)
{
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

Vec3 Scale3(const Vec3 &a, float s)
{
    return { a.x * s, a.y * s, a.z * s };
}

float Dot3(const Vec3 &a, const Vec3 &b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

Vec3 Cross3(const Vec3 &a, const Vec3 &b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

float LenSq3(const Vec3 &a)
{
    return Dot3(a, a);
}

Vec3 Norm3(const Vec3 &a)
{
    const float lenSq = LenSq3(a);
    if (lenSq <= 1e-12f)
    {
        return { 0.0f, 0.0f, 1.0f };
    }
    const float inv = 1.0f / std::sqrt(lenSq);
    return { a.x * inv, a.y * inv, a.z * inv };
}

void EmitClippedLine(ImDrawList *drawList, const EditorCameraBasis &cam, const float a[3],
                     const float b[3], uint32_t color, float thickness)
{
    if (drawList == nullptr)
    {
        return;
    }
    float seg[4] = {};
    if (ProjectClippedEdge(cam, a, b, seg))
    {
        drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]), ImU32(color), thickness);
    }
}

void AppendBoxWireEdges(const float halfExtents[3], std::vector<std::array<float, 6>> &outEdges)
{
    const float hx = std::max(2.0f, halfExtents != nullptr ? halfExtents[0] : 2.0f);
    const float hy = std::max(2.0f, halfExtents != nullptr ? halfExtents[1] : 2.0f);
    const float hz = std::max(2.0f, halfExtents != nullptr ? halfExtents[2] : 2.0f);
    const float c[8][3] = {
        { -hx, -hy, -hz }, { +hx, -hy, -hz }, { +hx, +hy, -hz }, { -hx, +hy, -hz },
        { -hx, -hy, +hz }, { +hx, -hy, +hz }, { +hx, +hy, +hz }, { -hx, +hy, +hz },
    };
    static constexpr int kBoxEdges[12][2] = {
        { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
        { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    outEdges.clear();
    outEdges.reserve(12);
    for (const auto &e : kBoxEdges)
    {
        const float *a = c[e[0]];
        const float *b = c[e[1]];
        outEdges.push_back({ a[0], a[1], a[2], b[0], b[1], b[2] });
    }
}

void DeduplicateHullPoints(const std::vector<QrFloat3D> &inPts, std::vector<Vec3> &outPts)
{
    outPts.clear();
    for (const QrFloat3D &p : inPts)
    {
        const Vec3 v{ p.data[0], p.data[1], p.data[2] };
        bool dup = false;
        for (const Vec3 &existing : outPts)
        {
            if (LenSq3(Sub3(v, existing)) < 1e-4f)
            {
                dup = true;
                break;
            }
        }
        if (!dup)
        {
            outPts.push_back(v);
        }
    }
}

bool FindFurthestPointPair(const std::vector<Vec3> &pts, size_t &outA, size_t &outB)
{
    float bestDistSq = 0.0f;
    outA = 0u;
    outB = 1u;
    for (size_t i = 0; i < pts.size(); i++)
    {
        for (size_t j = i + 1; j < pts.size(); j++)
        {
            const float d2 = LenSq3(Sub3(pts[j], pts[i]));
            if (d2 > bestDistSq)
            {
                bestDistSq = d2;
                outA = i;
                outB = j;
            }
        }
    }
    return bestDistSq > 1e-4f;
}

bool FindTrianglePeakVertex(const std::vector<Vec3> &pts, size_t a, size_t b, size_t &outC)
{
    const Vec3 ab = Sub3(pts[b], pts[a]);
    float bestAreaSq = 0.0f;
    for (size_t i = 0; i < pts.size(); i++)
    {
        const float areaSq = LenSq3(Cross3(ab, Sub3(pts[i], pts[a])));
        if (areaSq > bestAreaSq)
        {
            bestAreaSq = areaSq;
            outC = i;
        }
    }
    return bestAreaSq > 1e-5f;
}

bool FindTetrahedronApexVertex(const std::vector<Vec3> &pts, size_t a, size_t b, size_t c,
                               size_t &outD)
{
    const Vec3 ab = Sub3(pts[b], pts[a]);
    const Vec3 ac = Sub3(pts[c], pts[a]);
    const Vec3 planeN = Norm3(Cross3(ab, ac));
    float bestHeight = 0.0f;
    for (size_t i = 0; i < pts.size(); i++)
    {
        const float h = std::fabs(Dot3(planeN, Sub3(pts[i], pts[a])));
        if (h > bestHeight)
        {
            bestHeight = h;
            outD = i;
        }
    }
    return bestHeight > 1e-3f;
}

bool FindInitialHullTetrahedron(const std::vector<Vec3> &pts, size_t idx[4])
{
    return pts.size() >= 4u && FindFurthestPointPair(pts, idx[0], idx[1]) &&
           FindTrianglePeakVertex(pts, idx[0], idx[1], idx[2]) &&
           FindTetrahedronApexVertex(pts, idx[0], idx[1], idx[2], idx[3]);
}

struct HullFace
{
    size_t v[3] = {};
    Vec3 normal{};
    bool alive = true;
};

HullFace MakeOrientedFace(const std::vector<Vec3> &pts, size_t a, size_t b, size_t c,
                          const Vec3 &interior)
{
    HullFace f{ { a, b, c }, {}, true };
    Vec3 n = Cross3(Sub3(pts[b], pts[a]), Sub3(pts[c], pts[a]));
    if (Dot3(n, Sub3(pts[a], interior)) < 0.0f)
    {
        std::swap(f.v[1], f.v[2]);
        n = Scale3(n, -1.0f);
    }
    f.normal = Norm3(n);
    return f;
}

uint64_t PackDirectedEdge(size_t a, size_t b)
{
    return (uint64_t(uint32_t(a)) << 32) | uint64_t(uint32_t(b));
}

uint64_t PackUndirectedEdge(size_t a, size_t b)
{
    const size_t lo = std::min(a, b);
    const size_t hi = std::max(a, b);
    return (uint64_t(uint32_t(lo)) << 32) | uint64_t(uint32_t(hi));
}

void ExpandHullWithPoint(const std::vector<Vec3> &pts, size_t pIdx, const Vec3 &interior,
                         std::vector<HullFace> &faces)
{
    std::vector<uint8_t> visible(faces.size(), 0u);
    std::unordered_set<uint64_t> visibleDirectedEdges;
    bool anyVisible = false;
    for (size_t fi = 0; fi < faces.size(); fi++)
    {
        const HullFace &f = faces[fi];
        if (!f.alive)
        {
            continue;
        }
        if (Dot3(f.normal, Sub3(pts[pIdx], pts[f.v[0]])) > 1e-4f)
        {
            visible[fi] = 1u;
            anyVisible = true;
            for (int e = 0; e < 3; e++)
            {
                visibleDirectedEdges.insert(PackDirectedEdge(f.v[e], f.v[(e + 1) % 3]));
            }
        }
    }
    if (!anyVisible)
    {
        return;
    }

    std::vector<std::pair<size_t, size_t>> horizon;
    for (size_t fi = 0; fi < faces.size(); fi++)
    {
        if (!visible[fi])
        {
            continue;
        }
        HullFace &f = faces[fi];
        for (int e = 0; e < 3; e++)
        {
            const size_t a = f.v[e];
            const size_t b = f.v[(e + 1) % 3];
            if (visibleDirectedEdges.count(PackDirectedEdge(b, a)) == 0u)
            {
                horizon.emplace_back(a, b);
            }
        }
        f.alive = false;
    }

    for (const auto &[a, b] : horizon)
    {
        faces.push_back(MakeOrientedFace(pts, a, b, pIdx, interior));
    }
}

void ExtractNonCoplanarHullSegments(const std::vector<Vec3> &pts, const std::vector<HullFace> &faces,
                                    std::vector<std::array<float, 6>> &outEdges)
{
    struct EdgeFacePair
    {
        size_t a = 0;
        size_t b = 0;
        Vec3 n0{};
        Vec3 n1{};
        int count = 0;
    };
    std::unordered_map<uint64_t, EdgeFacePair> edgeMap;
    for (const HullFace &f : faces)
    {
        if (!f.alive)
        {
            continue;
        }
        for (int e = 0; e < 3; e++)
        {
            const size_t a = f.v[e];
            const size_t b = f.v[(e + 1) % 3];
            const uint64_t key = PackUndirectedEdge(a, b);
            EdgeFacePair &slot = edgeMap[key];
            if (slot.count == 0)
            {
                slot.a = a;
                slot.b = b;
                slot.n0 = f.normal;
            }
            else if (slot.count == 1)
            {
                slot.n1 = f.normal;
            }
            slot.count++;
        }
    }

    outEdges.clear();
    outEdges.reserve(edgeMap.size());
    for (const auto &kv : edgeMap)
    {
        const EdgeFacePair &ep = kv.second;
        if (ep.count >= 2 && Dot3(ep.n0, ep.n1) >= 0.998f)
        {
            continue;
        }
        const Vec3 &pa = pts[ep.a];
        const Vec3 &pb = pts[ep.b];
        outEdges.push_back({ pa.x, pa.y, pa.z, pb.x, pb.y, pb.z });
    }
}

void QuatToMat33(const float q[4], float outRot[3][3])
{
    const float x = q[0];
    const float y = q[1];
    const float z = q[2];
    const float w = q[3];
    const float normSq = x * x + y * y + z * z + w * w;
    if (normSq <= 1e-8f)
    {
        outRot[0][0] = outRot[1][1] = outRot[2][2] = 1.0f;
        outRot[0][1] = outRot[0][2] = outRot[1][0] = 0.0f;
        outRot[1][2] = outRot[2][0] = outRot[2][1] = 0.0f;
        return;
    }
    const float s = 2.0f / normSq;
    const float xx = x * x * s, yy = y * y * s, zz = z * z * s;
    const float xy = x * y * s, xz = x * z * s, yz = y * z * s;
    const float wx = w * x * s, wy = w * y * s, wz = w * z * s;
    outRot[0][0] = 1.0f - (yy + zz);
    outRot[0][1] = xy - wz;
    outRot[0][2] = xz + wy;
    outRot[1][0] = xy + wz;
    outRot[1][1] = 1.0f - (xx + zz);
    outRot[1][2] = yz - wx;
    outRot[2][0] = xz - wy;
    outRot[2][1] = yz + wx;
    outRot[2][2] = 1.0f - (xx + yy);
}

void TransformLocalToWorld(const float center[3], const float rotation[3][3], const float local[3],
                           float scale, float outWorld[3])
{
    for (int r = 0; r < 3; r++)
    {
        outWorld[r] = center[r] + scale * (rotation[r][0] * local[0] + rotation[r][1] * local[1] +
                                           rotation[r][2] * local[2]);
    }
}

void RotatePointEulerRad(const float p[3], const float anglesRad[3], float out[3])
{
    const float cx = std::cos(anglesRad[0]), sx = std::sin(anglesRad[0]);
    const float cy = std::cos(anglesRad[1]), sy = std::sin(anglesRad[1]);
    const float cz = std::cos(anglesRad[2]), sz = std::sin(anglesRad[2]);
    const float x1 = p[0];
    const float y1 = p[1] * cx - p[2] * sx;
    const float z1 = p[1] * sx + p[2] * cx;
    const float x2 = x1 * cy + z1 * sy;
    const float y2 = y1;
    const float z2 = -x1 * sy + z1 * cy;
    out[0] = x2 * cz - y2 * sz;
    out[1] = x2 * sz + y2 * cz;
    out[2] = z2;
}

void EulerRadToMat33(const float anglesRad[3], float outRot[3][3])
{
    for (int col = 0; col < 3; col++)
    {
        const float basis[3] = {
            col == 0 ? 1.0f : 0.0f,
            col == 1 ? 1.0f : 0.0f,
            col == 2 ? 1.0f : 0.0f,
        };
        float rotated[3] = {};
        RotatePointEulerRad(basis, anglesRad, rotated);
        for (int row = 0; row < 3; row++)
        {
            outRot[row][col] = rotated[row];
        }
    }
}

void MulMat33(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; r++)
    {
        for (int c = 0; c < 3; c++)
        {
            out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
        }
    }
}

uint32_t ResolveColliderWireColor(const EditorCollisionCollider &col)
{
    if (col.hasCustomColor)
    {
        return IM_COL32(col.colorRgba[0], col.colorRgba[1], col.colorRgba[2],
                        col.colorRgba[3] != 0u ? col.colorRgba[3] : 190u);
    }
    if (col.highlighted)
    {
        return IM_COL32(255, 215, 60, 230);
    }
    switch (col.category)
    {
    case EditorCollisionCategory::DestructionChunk:
        if (col.sleeping)
        {
            return IM_COL32(115, 165, 215, 145);
        }
        return IM_COL32(55, 220, 255, 195);
    case EditorCollisionCategory::RagdollPart:
        if (col.sleeping)
        {
            return IM_COL32(215, 125, 120, 140);
        }
        return IM_COL32(255, 105, 95, 195);
    case EditorCollisionCategory::KinematicBrush:
        return IM_COL32(180, 130, 255, 185);
    case EditorCollisionCategory::WorldClip:
        return IM_COL32(255, 160, 65, 175);
    case EditorCollisionCategory::MapProp:
        return IM_COL32(80, 220, 160, 165);
    case EditorCollisionCategory::Custom:
    default:
        return IM_COL32(235, 220, 100, 185);
    }
}

uint32_t ScaleColorAlpha(uint32_t rgba, uint8_t newAlpha)
{
    return (rgba & 0x00FFFFFFu) | (uint32_t(newAlpha) << 24);
}

struct WireDrawCtx
{
    ImDrawList *drawList = nullptr;
    const EditorCameraBasis *cam = nullptr;
    uint32_t color = 0u;
    float thickness = 1.5f;
};

void DrawWireCirclePlane(const WireDrawCtx &ctx, const float center[3], const float axisU[3],
                         const float axisV[3], float radius, int segments)
{
    float prev[3] = {};
    for (int i = 0; i <= segments; i++)
    {
        const float ang = (2.0f * kPi * float(i)) / float(segments);
        const float cs = std::cos(ang) * radius;
        const float sn = std::sin(ang) * radius;
        const float curr[3] = {
            center[0] + axisU[0] * cs + axisV[0] * sn,
            center[1] + axisU[1] * cs + axisV[1] * sn,
            center[2] + axisU[2] * cs + axisV[2] * sn,
        };
        if (i > 0)
        {
            EmitClippedLine(ctx.drawList, *ctx.cam, prev, curr, ctx.color, ctx.thickness);
        }
        std::copy_n(curr, 3, prev);
    }
}

void DrawWireSemicircleArc(const WireDrawCtx &ctx, const float capCenter[3], const float radial[3],
                           const float poleDir[3], float radius)
{
    constexpr int kHalfSegs = 10;
    float prev[3] = {};
    for (int i = 0; i <= kHalfSegs; i++)
    {
        const float ang = (kPi * float(i)) / float(kHalfSegs);
        const float cr = std::cos(ang) * radius;
        const float sp = std::sin(ang) * radius;
        const float curr[3] = {
            capCenter[0] + radial[0] * cr + poleDir[0] * sp,
            capCenter[1] + radial[1] * cr + poleDir[1] * sp,
            capCenter[2] + radial[2] * cr + poleDir[2] * sp,
        };
        if (i > 0)
        {
            EmitClippedLine(ctx.drawList, *ctx.cam, prev, curr, ctx.color, ctx.thickness);
        }
        std::copy_n(curr, 3, prev);
    }
}

void DrawColliderEdges(ImDrawList *drawList, const EditorCameraBasis &cam,
                       const EditorCollisionCollider &col, uint32_t color, float thickness)
{
    for (const auto &[ia, ib] : col.edges)
    {
        if (ia >= col.vertices.size() || ib >= col.vertices.size())
        {
            continue;
        }
        if (col.verticesInLocalSpace)
        {
            float wa[3] = {}, wb[3] = {};
            TransformLocalToWorld(col.center, col.rotation, col.vertices[ia].data, 1.0f, wa);
            TransformLocalToWorld(col.center, col.rotation, col.vertices[ib].data, 1.0f, wb);
            EmitClippedLine(drawList, cam, wa, wb, color, thickness);
        }
        else
        {
            EmitClippedLine(drawList, cam, col.vertices[ia].data, col.vertices[ib].data, color,
                            thickness);
        }
    }
}

#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
EditorCollisionCategory MapJoltCategory(qr_physics_debug_category_t cat)
{
    switch (cat)
    {
    case QR_PHYS_DEBUG_CAT_RAGDOLL_PART:
        return EditorCollisionCategory::RagdollPart;
    case QR_PHYS_DEBUG_CAT_CHUNK_DYNAMIC:
    case QR_PHYS_DEBUG_CAT_CHUNK_FROZEN:
        return EditorCollisionCategory::DestructionChunk;
    case QR_PHYS_DEBUG_CAT_KINEMATIC_BRUSH:
        return EditorCollisionCategory::KinematicBrush;
    case QR_PHYS_DEBUG_CAT_GENERIC_BODY:
    default:
        return EditorCollisionCategory::Custom;
    }
}

EditorCollisionShapeKind MapJoltShape(qr_physics_debug_shape_t shape)
{
    switch (shape)
    {
    case QR_PHYS_DEBUG_SHAPE_BOX:
        return EditorCollisionShapeKind::Obb;
    case QR_PHYS_DEBUG_SHAPE_SPHERE:
        return EditorCollisionShapeKind::Sphere;
    case QR_PHYS_DEBUG_SHAPE_CAPSULE:
        return EditorCollisionShapeKind::Capsule;
    case QR_PHYS_DEBUG_SHAPE_CONVEX_HULL:
        return EditorCollisionShapeKind::ConvexHull;
    case QR_PHYS_DEBUG_SHAPE_AABB:
    default:
        return EditorCollisionShapeKind::Aabb;
    }
}

void ApplyJoltColorFlags(uint32_t flags, EditorCollisionCollider &out)
{
    if ((flags & QR_PHYS_DEBUG_FLAG_WALL_PINNED) != 0u)
    {
        out.hasCustomColor = true;
        out.colorRgba[0] = 255u;
        out.colorRgba[1] = 70u;
        out.colorRgba[2] = 155u;
        out.colorRgba[3] = 215u;
    }
    else if ((flags & QR_PHYS_DEBUG_FLAG_WEAPON_PROP) != 0u)
    {
        out.hasCustomColor = true;
        out.colorRgba[0] = 190u;
        out.colorRgba[1] = 115u;
        out.colorRgba[2] = 255u;
        out.colorRgba[3] = out.sleeping ? 150u : 200u;
    }
    else if ((flags & QR_PHYS_DEBUG_FLAG_HEAVY_REMNANT) != 0u)
    {
        out.hasCustomColor = true;
        out.colorRgba[0] = 255u;
        out.colorRgba[1] = 165u;
        out.colorRgba[2] = 65u;
        out.colorRgba[3] = out.sleeping ? 150u : 205u;
    }
}

EditorCollisionCollider ConvertJoltCollider(const qr_physics_debug_collider_t &src,
                                            const std::vector<qr_physics_debug_segment_t> &edges)
{
    EditorCollisionCollider dst;
    dst.category = MapJoltCategory(src.category);
    dst.shape = MapJoltShape(src.shape_type);
    dst.ownerUniqueId = src.source_id;
    dst.hasBounds = true;
    std::copy_n(src.bounds_min_qu, 3, dst.boundsMin);
    std::copy_n(src.bounds_max_qu, 3, dst.boundsMax);
    std::copy_n(src.pos_qu, 3, dst.center);
    std::copy_n(src.half_extents_qu, 3, dst.halfExtents);
    QuatToMat33(src.rot_quat, dst.rotation);
    dst.radius = src.radius_qu;
    dst.halfHeight = src.half_height_qu;
    dst.sleeping = (src.flags & QR_PHYS_DEBUG_FLAG_SLEEPING) != 0u;
    dst.verticesInLocalSpace = false;
    ApplyJoltColorFlags(src.flags, dst);

    if (src.num_hull_edges > 0u && size_t(src.first_hull_edge) < edges.size())
    {
        const size_t endIdx = std::min(edges.size(), size_t(src.first_hull_edge) + src.num_hull_edges);
        dst.vertices.reserve((endIdx - src.first_hull_edge) * 2u);
        dst.edges.reserve(endIdx - src.first_hull_edge);
        for (size_t i = src.first_hull_edge; i < endIdx; i++)
        {
            const uint32_t v0 = uint32_t(dst.vertices.size());
            dst.vertices.push_back(QrFloat3D{ { edges[i].p0_qu[0], edges[i].p0_qu[1], edges[i].p0_qu[2] } });
            dst.vertices.push_back(QrFloat3D{ { edges[i].p1_qu[0], edges[i].p1_qu[1], edges[i].p1_qu[2] } });
            dst.edges.emplace_back(v0, v0 + 1u);
        }
    }
    return dst;
}
#endif

void TransformPieceLocalPoint(const EditorSlicedPiece &pc, const EditorPhysicsSimPoseRef *sim,
                              const float p[3], float outLocal[3])
{
    if (sim != nullptr)
    {
        const float rel[3] = {
            p[0] - pc.posedCentroidLocal[0],
            p[1] - pc.posedCentroidLocal[1],
            p[2] - pc.posedCentroidLocal[2],
        };
        float rot[3] = {};
        RotatePointEulerRad(rel, sim->angles, rot);
        outLocal[0] = pc.posedCentroidLocal[0] + rot[0] + sim->offset[0];
        outLocal[1] = pc.posedCentroidLocal[1] + rot[1] + sim->offset[1];
        outLocal[2] = pc.posedCentroidLocal[2] + rot[2] + sim->offset[2];
        return;
    }
    outLocal[0] = p[0] + pc.explodeOffsetLocal[0];
    outLocal[1] = p[1] + pc.explodeOffsetLocal[1];
    outLocal[2] = p[2] + pc.explodeOffsetLocal[2];
}

uint32_t ResolvePieceColliderColor(const EditorSlicedPiece &pc,
                                   const std::vector<EditorCutPlaneDef> &cuts, int32_t selectedCut,
                                   bool highlightSelected)
{
    if (highlightSelected && selectedCut >= 0 && pc.cutIndex == selectedCut)
    {
        return IM_COL32(255, 205, 55, 235);
    }
    if (pc.pieceIndex == 0)
    {
        return IM_COL32(85, 230, 145, 195);
    }
    if (pc.cutIndex >= 0 && size_t(pc.cutIndex) < cuts.size() &&
        cuts[size_t(pc.cutIndex)].kind == EditorCutKind::Weapon)
    {
        return IM_COL32(195, 120, 255, 200);
    }
    return IM_COL32(55, 215, 255, 200);
}

void DrawSimFloorGrid(ImDrawList *drawList, const EditorCameraBasis &cam,
                      const EditorSlicedPieceOverlayPose &pose, float lineScale)
{
    const float span = 32.0f;
    const float c[4][3] = {
        { -span, -span, pose.simFloorZ },
        { +span, -span, pose.simFloorZ },
        { +span, +span, pose.simFloorZ },
        { -span, +span, pose.simFloorZ },
    };
    float w[4][3] = {};
    for (int i = 0; i < 4; i++)
    {
        TransformLocalToWorld(pose.worldCenter, pose.rotation, c[i], pose.scale, w[i]);
    }
    const uint32_t col = IM_COL32(160, 185, 210, 95);
    for (int i = 0; i < 4; i++)
    {
        EmitClippedLine(drawList, cam, w[i], w[(i + 1) % 4], col, 1.1f * lineScale);
    }
    EmitClippedLine(drawList, cam, w[0], w[2], ScaleColorAlpha(col, 60u), 1.0f * lineScale);
    EmitClippedLine(drawList, cam, w[1], w[3], ScaleColorAlpha(col, 60u), 1.0f * lineScale);
}

const EditorAliasInstance *FindDecorationAliasMatch(const EditorScene &scene, size_t decIndex)
{
    for (const EditorAliasInstance &inst : scene.aliasInstances)
    {
        if (inst.isDecoration && inst.decorationIndex == int32_t(decIndex))
        {
            return &inst;
        }
    }
    return nullptr;
}

bool ResolveDecorationFallbackBounds(
    const EditorModelDecoration &dec, const EditorAliasInstance *aliasMatch,
    const std::function<const EditorPreviewModel *(const std::string &)> &resolveDecorModel,
    float outMin[3], float outMax[3])
{
    const EditorPreviewModel *model = resolveDecorModel ? resolveDecorModel(dec.model) : nullptr;
    float sizeM = 0.0f;
    if (model != nullptr && ComputeEditorDecorationBounds(dec, *model, outMin, outMax, sizeM))
    {
        return true;
    }
    if (aliasMatch != nullptr && aliasMatch->hasBounds)
    {
        std::copy_n(aliasMatch->boundsMin, 3, outMin);
        std::copy_n(aliasMatch->boundsMax, 3, outMax);
        return true;
    }
    return false;
}

void AppendDecorationFallbackColliders(
    const EditorScene &scene, const std::vector<EditorModelDecoration> &decorations,
    const std::function<const EditorPreviewModel *(const std::string &)> &resolveDecorModel,
    const std::unordered_set<uint64_t> &coveredIds,
    std::vector<EditorCollisionCollider> &outColliders)
{
    for (size_t di = 0; di < decorations.size(); di++)
    {
        const EditorModelDecoration &dec = decorations[di];
        if (!dec.enabled)
        {
            continue;
        }
        const EditorAliasInstance *aliasMatch = FindDecorationAliasMatch(scene, di);
        const uint64_t ownerId = aliasMatch != nullptr ? aliasMatch->uniqueID : 0u;
        if (ownerId != 0u && coveredIds.count(ownerId) != 0u)
        {
            continue;
        }

        float bmin[3] = {};
        float bmax[3] = {};
        if (!ResolveDecorationFallbackBounds(dec, aliasMatch, resolveDecorModel, bmin, bmax))
        {
            continue;
        }
        EditorCollisionCollider col;
        col.label = dec.name.empty() ? dec.model : dec.name;
        col.category = EditorCollisionCategory::MapProp;
        col.shape = EditorCollisionShapeKind::Aabb;
        col.ownerUniqueId = ownerId;
        col.hasBounds = true;
        std::copy_n(bmin, 3, col.boundsMin);
        std::copy_n(bmax, 3, col.boundsMax);
        outColliders.push_back(std::move(col));
    }
}

} // namespace

bool BuildEditorConvexHullWireframeFallback(const std::vector<QrFloat3D> &pointsLocal,
                                            const float halfExtents[3],
                                            std::vector<std::array<float, 6>> &outEdges,
                                            bool &outIsBoxFallback)
{
    outEdges.clear();
    outIsBoxFallback = false;

    std::vector<Vec3> pts;
    DeduplicateHullPoints(pointsLocal, pts);
    size_t tet[4] = {};
    if (!FindInitialHullTetrahedron(pts, tet))
    {
        AppendBoxWireEdges(halfExtents, outEdges);
        outIsBoxFallback = true;
        return true;
    }

    const Vec3 interior = Scale3(
        Add3(Add3(pts[tet[0]], pts[tet[1]]), Add3(pts[tet[2]], pts[tet[3]])), 0.25f);
    std::vector<HullFace> faces;
    faces.push_back(MakeOrientedFace(pts, tet[0], tet[1], tet[2], interior));
    faces.push_back(MakeOrientedFace(pts, tet[0], tet[1], tet[3], interior));
    faces.push_back(MakeOrientedFace(pts, tet[1], tet[2], tet[3], interior));
    faces.push_back(MakeOrientedFace(pts, tet[2], tet[0], tet[3], interior));

    for (size_t i = 0; i < pts.size(); i++)
    {
        if (i == tet[0] || i == tet[1] || i == tet[2] || i == tet[3])
        {
            continue;
        }
        ExpandHullWithPoint(pts, i, interior, faces);
    }

    ExtractNonCoplanarHullSegments(pts, faces, outEdges);
    if (outEdges.empty())
    {
        AppendBoxWireEdges(halfExtents, outEdges);
        outIsBoxFallback = true;
    }
    return true;
}

bool BuildEditorConvexHullWireframe(const std::vector<QrFloat3D> &pointsLocal,
                                    const float halfExtents[3],
                                    std::vector<std::array<float, 6>> &outEdges,
                                    bool &outIsBoxFallback)
{
#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
    outEdges.clear();
    outIsBoxFallback = false;
    std::vector<float> flatPts;
    flatPts.reserve(pointsLocal.size() * 3u);
    for (const QrFloat3D &p : pointsLocal)
    {
        flatPts.push_back(p.data[0]);
        flatPts.push_back(p.data[1]);
        flatPts.push_back(p.data[2]);
    }
    qr_chunk_collider_debug_in_t in{};
    in.points_local_qu = flatPts.empty() ? nullptr : flatPts.data();
    in.num_points = uint32_t(pointsLocal.size());
    if (halfExtents != nullptr)
    {
        std::copy_n(halfExtents, 3, in.half_extents_qu);
    }
    in.meters_per_unit = 0.025f;

    std::vector<qr_physics_debug_segment_t> segs(256u);
    qr_chunk_collider_debug_out_t out{};
    uint32_t totalEdges = 0u;
    out.edges = segs.data();
    out.max_edges = uint32_t(segs.size());
    out.out_total_edges = &totalEdges;
    if (QR_PhysicsCore_BuildChunkDebugCollider(&in, &out) != 0)
    {
        if (totalEdges > segs.size())
        {
            segs.resize(totalEdges);
            out.edges = segs.data();
            out.max_edges = totalEdges;
            QR_PhysicsCore_BuildChunkDebugCollider(&in, &out);
        }
        const uint32_t count = std::min<uint32_t>(totalEdges, uint32_t(segs.size()));
        outEdges.reserve(count);
        for (uint32_t i = 0u; i < count; i++)
        {
            outEdges.push_back({ segs[i].p0_qu[0], segs[i].p0_qu[1], segs[i].p0_qu[2],
                                 segs[i].p1_qu[0], segs[i].p1_qu[1], segs[i].p1_qu[2] });
        }
        outIsBoxFallback = (out.collider.shape_type != QR_PHYS_DEBUG_SHAPE_CONVEX_HULL);
        return true;
    }
#endif
    return BuildEditorConvexHullWireframeFallback(pointsLocal, halfExtents, outEdges,
                                                outIsBoxFallback);
}

void EnsureSlicedPieceColliderWireframe(EditorSlicedPiece &piece)
{
    if (!piece.hasColliderBounds || !piece.colliderWireEdgesLocal.empty())
    {
        return;
    }
    BuildEditorConvexHullWireframe(piece.hullPointsLocal, piece.colliderHalfExtents,
                                   piece.colliderWireEdgesLocal, piece.colliderIsBoxFallback);
}

void EnsureColliderHullEdges(EditorCollisionCollider &collider)
{
    if (collider.shape != EditorCollisionShapeKind::ConvexHull || !collider.edges.empty() ||
        collider.vertices.empty())
    {
        return;
    }

    double sum[3] = {};
    float mn[3] = { 1e30f, 1e30f, 1e30f };
    float mx[3] = { -1e30f, -1e30f, -1e30f };
    for (const QrFloat3D &v : collider.vertices)
    {
        for (int a = 0; a < 3; a++)
        {
            sum[a] += double(v.data[a]);
            mn[a] = std::min(mn[a], v.data[a]);
            mx[a] = std::max(mx[a], v.data[a]);
        }
    }
    const float inv = 1.0f / float(collider.vertices.size());
    const float com[3] = { float(sum[0]) * inv, float(sum[1]) * inv, float(sum[2]) * inv };
    const float he[3] = {
        std::max(2.0f, 0.5f * (mx[0] - mn[0])),
        std::max(2.0f, 0.5f * (mx[1] - mn[1])),
        std::max(2.0f, 0.5f * (mx[2] - mn[2])),
    };

    std::vector<QrFloat3D> localPts;
    localPts.reserve(collider.vertices.size());
    for (const QrFloat3D &v : collider.vertices)
    {
        localPts.push_back(QrFloat3D{ { v.data[0] - com[0], v.data[1] - com[1], v.data[2] - com[2] } });
    }

    std::vector<std::array<float, 6>> segments;
    bool isBox = false;
    if (!BuildEditorConvexHullWireframe(localPts, he, segments, isBox) || segments.empty())
    {
        return;
    }

    collider.vertices.clear();
    collider.edges.clear();
    collider.vertices.reserve(segments.size() * 2u);
    collider.edges.reserve(segments.size());
    for (const std::array<float, 6> &seg : segments)
    {
        const uint32_t i0 = uint32_t(collider.vertices.size());
        collider.vertices.push_back(
            QrFloat3D{ { seg[0] + com[0], seg[1] + com[1], seg[2] + com[2] } });
        collider.vertices.push_back(
            QrFloat3D{ { seg[3] + com[0], seg[4] + com[1], seg[5] + com[2] } });
        collider.edges.emplace_back(i0, i0 + 1u);
    }
}

void BuildPreviewModelFrameCollider(const EditorPreviewModel &model, int32_t frameIndex,
                                    EditorPreviewModelColliderCache &outCache)
{
    outCache = EditorPreviewModelColliderCache{};
    if (model.frames.empty())
    {
        return;
    }
    const size_t fi = std::clamp<size_t>(size_t(std::max(0, frameIndex)), 0u, model.frames.size() - 1u);
    const EditorPreviewModelFrame &frame = model.frames[fi];

    std::vector<const std::vector<QrVertex> *> vertLists;
    if (model.hasMultiSections && !frame.sections.empty())
    {
        for (const EditorPreviewModelSection &sec : frame.sections)
        {
            vertLists.push_back(&sec.vertices);
        }
    }
    else
    {
        vertLists.push_back(&frame.vertices);
    }

    double sum[3] = {};
    float mn[3] = { 1e30f, 1e30f, 1e30f };
    float mx[3] = { -1e30f, -1e30f, -1e30f };
    size_t totalV = 0u;
    for (const auto *list : vertLists)
    {
        for (const QrVertex &v : *list)
        {
            for (int a = 0; a < 3; a++)
            {
                sum[a] += double(v.position[a]);
                mn[a] = std::min(mn[a], v.position[a]);
                mx[a] = std::max(mx[a], v.position[a]);
            }
            totalV++;
        }
    }
    if (totalV == 0u)
    {
        return;
    }

    outCache.valid = true;
    for (int a = 0; a < 3; a++)
    {
        outCache.comLocal[a] = float(sum[a] / double(totalV));
        outCache.boundsMinLocal[a] = mn[a];
        outCache.boundsMaxLocal[a] = mx[a];
        outCache.halfExtents[a] = std::max(2.0f, 0.5f * (mx[a] - mn[a]));
    }

    const size_t step = std::max<size_t>(1u, totalV / 48u);
    size_t cursor = 0u;
    std::vector<QrFloat3D> hullPts;
    hullPts.reserve(std::min<size_t>(totalV, 48u));
    for (const auto *list : vertLists)
    {
        for (const QrVertex &v : *list)
        {
            if ((cursor % step) == 0u && hullPts.size() < 48u)
            {
                hullPts.push_back(QrFloat3D{ {
                    v.position[0] - outCache.comLocal[0],
                    v.position[1] - outCache.comLocal[1],
                    v.position[2] - outCache.comLocal[2],
                } });
            }
            cursor++;
        }
    }
    BuildEditorConvexHullWireframe(hullPts, outCache.halfExtents, outCache.hullEdgesLocal,
                                   outCache.isBoxFallback);
}

uint32_t CollectLiveJoltSceneColliders(std::vector<EditorCollisionCollider> &outColliders)
{
    outColliders.clear();
#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
    uint32_t totalCols = 0u;
    uint32_t totalEdges = 0u;
    qr_physics_debug_query_t countQ{};
    countQ.category_mask = QR_PHYS_DEBUG_ALL;
    countQ.out_total_colliders = &totalCols;
    countQ.out_total_hull_edges = &totalEdges;
    QR_PhysicsCore_CollectDebugColliders(&countQ);
    if (totalCols == 0u)
    {
        return 0u;
    }

    std::vector<qr_physics_debug_collider_t> rawCols(totalCols);
    std::vector<qr_physics_debug_segment_t> rawEdges(std::max<uint32_t>(totalEdges, 1u));
    qr_physics_debug_query_t fillQ{};
    fillQ.category_mask = QR_PHYS_DEBUG_ALL;
    fillQ.colliders = rawCols.data();
    fillQ.max_colliders = uint32_t(rawCols.size());
    fillQ.hull_edges = rawEdges.data();
    fillQ.max_hull_edges = uint32_t(rawEdges.size());
    fillQ.out_total_colliders = &totalCols;
    fillQ.out_total_hull_edges = &totalEdges;
    const uint32_t filled = QR_PhysicsCore_CollectDebugColliders(&fillQ);
    outColliders.reserve(filled);
    for (uint32_t i = 0u; i < filled; i++)
    {
        outColliders.push_back(ConvertJoltCollider(rawCols[i], rawEdges));
    }
    return filled;
#else
    return 0u;
#endif
}

void CollectScenePropFallbackColliders(
    const EditorScene &scene, const std::vector<EditorModelDecoration> &decorations,
    const std::function<const EditorPreviewModel *(const std::string &)> &resolveDecorModel,
    std::vector<EditorCollisionCollider> &outColliders)
{
    outColliders.clear();
    std::unordered_set<uint64_t> coveredIds;
    for (const EditorCollisionCollider &col : scene.collisionColliders)
    {
        if (col.ownerUniqueId != 0u)
        {
            coveredIds.insert(col.ownerUniqueId);
        }
    }

    if (!scene.hostOwnsMapPropColliders)
    {
        for (const EditorAliasInstance &inst : scene.aliasInstances)
        {
            if (!inst.hasBounds || inst.isDecoration)
            {
                continue;
            }
            if (inst.uniqueID != 0u && coveredIds.count(inst.uniqueID) != 0u)
            {
                continue;
            }
            EditorCollisionCollider col;
            col.label = inst.modelName.empty() ? inst.className : inst.modelName;
            col.category = EditorCollisionCategory::MapProp;
            col.shape = EditorCollisionShapeKind::Aabb;
            col.ownerUniqueId = inst.uniqueID;
            col.hasBounds = true;
            std::copy_n(inst.boundsMin, 3, col.boundsMin);
            std::copy_n(inst.boundsMax, 3, col.boundsMax);
            outColliders.push_back(std::move(col));
        }
    }

    AppendDecorationFallbackColliders(scene, decorations, resolveDecorModel, coveredIds,
                                      outColliders);
}

void DrawEditorWireAabb(ImDrawList *drawList, const EditorCameraBasis &cam,
                        const float boundsMin[3], const float boundsMax[3], uint32_t color,
                        float thickness)
{
    if (drawList == nullptr || boundsMin == nullptr || boundsMax == nullptr)
    {
        return;
    }
    const float corners[8][3] = {
        { boundsMin[0], boundsMin[1], boundsMin[2] },
        { boundsMax[0], boundsMin[1], boundsMin[2] },
        { boundsMax[0], boundsMax[1], boundsMin[2] },
        { boundsMin[0], boundsMax[1], boundsMin[2] },
        { boundsMin[0], boundsMin[1], boundsMax[2] },
        { boundsMax[0], boundsMin[1], boundsMax[2] },
        { boundsMax[0], boundsMax[1], boundsMax[2] },
        { boundsMin[0], boundsMax[1], boundsMax[2] },
    };
    static constexpr int kEdges[12][2] = {
        { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
        { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    for (const auto &e : kEdges)
    {
        EmitClippedLine(drawList, cam, corners[e[0]], corners[e[1]], color, thickness);
    }
}

void DrawEditorWireObb(ImDrawList *drawList, const EditorCameraBasis &cam, const float center[3],
                       const float halfExtents[3], const float rotation[3][3], uint32_t color,
                       float thickness)
{
    if (drawList == nullptr || center == nullptr || halfExtents == nullptr || rotation == nullptr)
    {
        return;
    }
    const float sx[8] = { -1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f, -1.0f };
    const float sy[8] = { -1.0f, -1.0f, 1.0f, 1.0f, -1.0f, -1.0f, 1.0f, 1.0f };
    const float sz[8] = { -1.0f, -1.0f, -1.0f, -1.0f, 1.0f, 1.0f, 1.0f, 1.0f };
    float corners[8][3] = {};
    for (int i = 0; i < 8; i++)
    {
        const float local[3] = {
            sx[i] * halfExtents[0],
            sy[i] * halfExtents[1],
            sz[i] * halfExtents[2],
        };
        TransformLocalToWorld(center, rotation, local, 1.0f, corners[i]);
    }
    static constexpr int kEdges[12][2] = {
        { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
        { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };
    for (const auto &e : kEdges)
    {
        EmitClippedLine(drawList, cam, corners[e[0]], corners[e[1]], color, thickness);
    }
}

void DrawEditorWireSphere(ImDrawList *drawList, const EditorCameraBasis &cam, const float center[3],
                          float radius, const float rotation[3][3], uint32_t color,
                          float thickness)
{
    if (drawList == nullptr || center == nullptr || rotation == nullptr || !(radius > 1e-4f))
    {
        return;
    }
    const WireDrawCtx ctx{ drawList, &cam, color, thickness };
    const float ax[3] = { rotation[0][0], rotation[1][0], rotation[2][0] };
    const float ay[3] = { rotation[0][1], rotation[1][1], rotation[2][1] };
    const float az[3] = { rotation[0][2], rotation[1][2], rotation[2][2] };
    DrawWireCirclePlane(ctx, center, ax, ay, radius, kCircleSegments);
    DrawWireCirclePlane(ctx, center, ax, az, radius, kCircleSegments);
    DrawWireCirclePlane(ctx, center, ay, az, radius, kCircleSegments);
}

void DrawEditorWireCapsule(ImDrawList *drawList, const EditorCameraBasis &cam,
                           const float center[3], float radius, float halfHeight,
                           const float rotation[3][3], EditorWireStyle style)
{
    if (drawList == nullptr || center == nullptr || rotation == nullptr || !(radius > 1e-4f))
    {
        return;
    }
    const WireDrawCtx ctx{ drawList, &cam, style.color, style.thickness };
    const float ax[3] = { rotation[0][0], rotation[1][0], rotation[2][0] };
    const float ay[3] = { rotation[0][1], rotation[1][1], rotation[2][1] };
    const float az[3] = { rotation[0][2], rotation[1][2], rotation[2][2] };
    const float top[3] = {
        center[0] + ay[0] * halfHeight,
        center[1] + ay[1] * halfHeight,
        center[2] + ay[2] * halfHeight,
    };
    const float bot[3] = {
        center[0] - ay[0] * halfHeight,
        center[1] - ay[1] * halfHeight,
        center[2] - ay[2] * halfHeight,
    };
    const float negAy[3] = { -ay[0], -ay[1], -ay[2] };

    DrawWireCirclePlane(ctx, top, ax, az, radius, kCircleSegments);
    DrawWireCirclePlane(ctx, bot, ax, az, radius, kCircleSegments);
    DrawWireSemicircleArc(ctx, top, ax, ay, radius);
    DrawWireSemicircleArc(ctx, top, az, ay, radius);
    DrawWireSemicircleArc(ctx, bot, ax, negAy, radius);
    DrawWireSemicircleArc(ctx, bot, az, negAy, radius);

    const float *dirs[2] = { ax, az };
    for (int d = 0; d < 2; d++)
    {
        for (float sgn : { -1.0f, 1.0f })
        {
            const float p0[3] = {
                bot[0] + dirs[d][0] * (sgn * radius),
                bot[1] + dirs[d][1] * (sgn * radius),
                bot[2] + dirs[d][2] * (sgn * radius),
            };
            const float p1[3] = {
                top[0] + dirs[d][0] * (sgn * radius),
                top[1] + dirs[d][1] * (sgn * radius),
                top[2] + dirs[d][2] * (sgn * radius),
            };
            EmitClippedLine(drawList, cam, p0, p1, style.color, style.thickness);
        }
    }
}

void DrawEditorCollisionCollider(ImDrawList *drawList, const EditorCameraBasis &cam,
                                 const EditorCollisionCollider &collider, float lineScale)
{
    if (drawList == nullptr)
    {
        return;
    }
    const float scale = std::max(0.5f, lineScale);
    const uint32_t primaryColor = ResolveColliderWireColor(collider);
    const float primaryThick = (collider.highlighted ? 2.1f : 1.5f) * scale;
    const float aabbThick = 1.05f * scale;
    const uint32_t faintAabbColor = ScaleColorAlpha(primaryColor, 78u);

    switch (collider.shape)
    {
    case EditorCollisionShapeKind::Obb:
        DrawEditorWireObb(drawList, cam, collider.center, collider.halfExtents, collider.rotation,
                          primaryColor, primaryThick);
        break;
    case EditorCollisionShapeKind::Sphere:
        DrawEditorWireSphere(drawList, cam, collider.center, collider.radius, collider.rotation,
                             primaryColor, primaryThick);
        break;
    case EditorCollisionShapeKind::Capsule:
        DrawEditorWireCapsule(drawList, cam, collider.center, collider.radius, collider.halfHeight,
                              collider.rotation, { primaryColor, primaryThick });
        break;
    case EditorCollisionShapeKind::ConvexHull:
    case EditorCollisionShapeKind::WireMesh:
        DrawColliderEdges(drawList, cam, collider, primaryColor, primaryThick);
        break;
    case EditorCollisionShapeKind::Aabb:
    default:
        if (collider.hasBounds)
        {
            DrawEditorWireAabb(drawList, cam, collider.boundsMin, collider.boundsMax, primaryColor,
                               primaryThick);
        }
        else
        {
            const float bmin[3] = {
                collider.center[0] - collider.halfExtents[0],
                collider.center[1] - collider.halfExtents[1],
                collider.center[2] - collider.halfExtents[2],
            };
            const float bmax[3] = {
                collider.center[0] + collider.halfExtents[0],
                collider.center[1] + collider.halfExtents[1],
                collider.center[2] + collider.halfExtents[2],
            };
            DrawEditorWireAabb(drawList, cam, bmin, bmax, primaryColor, primaryThick);
        }
        break;
    }

    if (collider.hasBounds && collider.shape != EditorCollisionShapeKind::Aabb &&
        collider.shape != EditorCollisionShapeKind::WireMesh)
    {
        DrawEditorWireAabb(drawList, cam, collider.boundsMin, collider.boundsMax, faintAabbColor,
                           aabbThick);
    }
}

void DrawEditorSlicedPieceColliders(ImDrawList *drawList, const EditorCameraBasis &cam,
                                    const std::vector<EditorSlicedPiece> &pieces,
                                    const std::vector<EditorPhysicsSimPoseRef> &simPoses,
                                    const std::vector<EditorCutPlaneDef> &cuts,
                                    const EditorSlicedPieceOverlayPose &pose)
{
    if (drawList == nullptr || pose.worldCenter == nullptr || pose.rotation == nullptr)
    {
        return;
    }
    const float lineScale = EditorGuiScale();
    if (pose.simActive)
    {
        DrawSimFloorGrid(drawList, cam, pose, lineScale);
    }

    for (size_t pi = 0; pi < pieces.size(); pi++)
    {
        const EditorSlicedPiece &pc = pieces[pi];
        if (!pc.hasColliderBounds)
        {
            continue;
        }
        const EditorPhysicsSimPoseRef *sim =
            (pose.simActive && pi < simPoses.size()) ? &simPoses[pi] : nullptr;
        const uint32_t col =
            ResolvePieceColliderColor(pc, cuts, pose.selectedCut, pose.highlightSelected);
        const float hullThick = (pose.highlightSelected && pose.selectedCut >= 0 &&
                                 pc.cutIndex == pose.selectedCut)
                                    ? 1.95f * lineScale
                                    : 1.45f * lineScale;

        for (const std::array<float, 6> &seg : pc.colliderWireEdgesLocal)
        {
            const float l0[3] = {
                pc.colliderComLocal[0] + seg[0],
                pc.colliderComLocal[1] + seg[1],
                pc.colliderComLocal[2] + seg[2],
            };
            const float l1[3] = {
                pc.colliderComLocal[0] + seg[3],
                pc.colliderComLocal[1] + seg[4],
                pc.colliderComLocal[2] + seg[5],
            };
            float p0[3] = {}, p1[3] = {}, w0[3] = {}, w1[3] = {};
            TransformPieceLocalPoint(pc, sim, l0, p0);
            TransformPieceLocalPoint(pc, sim, l1, p1);
            TransformLocalToWorld(pose.worldCenter, pose.rotation, p0, pose.scale, w0);
            TransformLocalToWorld(pose.worldCenter, pose.rotation, p1, pose.scale, w1);
            EmitClippedLine(drawList, cam, w0, w1, col, hullThick);
        }

        const float boxLocalCenter[3] = {
            0.5f * (pc.boundsMinLocal[0] + pc.boundsMaxLocal[0]),
            0.5f * (pc.boundsMinLocal[1] + pc.boundsMaxLocal[1]),
            0.5f * (pc.boundsMinLocal[2] + pc.boundsMaxLocal[2]),
        };
        float pCenter[3] = {}, worldBoxCenter[3] = {};
        TransformPieceLocalPoint(pc, sim, boxLocalCenter, pCenter);
        TransformLocalToWorld(pose.worldCenter, pose.rotation, pCenter, pose.scale, worldBoxCenter);

        float boxRot[3][3] = {};
        if (sim != nullptr)
        {
            float simRot[3][3] = {};
            EulerRadToMat33(sim->angles, simRot);
            MulMat33(pose.rotation, simRot, boxRot);
        }
        else
        {
            for (int r = 0; r < 3; r++)
            {
                std::copy_n(pose.rotation[r], 3, boxRot[r]);
            }
        }
        const float scaledHe[3] = {
            pc.colliderHalfExtents[0] * pose.scale,
            pc.colliderHalfExtents[1] * pose.scale,
            pc.colliderHalfExtents[2] * pose.scale,
        };
        DrawEditorWireObb(drawList, cam, worldBoxCenter, scaledHe, boxRot,
                          ScaleColorAlpha(col, 95u), 1.05f * lineScale);
    }
}

void DrawEditorPreviewModelCollider(ImDrawList *drawList, const EditorCameraBasis &cam,
                                    const EditorPreviewModelColliderCache &cache,
                                    const EditorPreviewColliderPose &pose)
{
    if (drawList == nullptr || !cache.valid || pose.worldCenter == nullptr ||
        pose.rotation == nullptr)
    {
        return;
    }
    const float lineScale = EditorGuiScale();
    const uint32_t col = IM_COL32(85, 230, 145, 195);
    for (const std::array<float, 6> &seg : cache.hullEdgesLocal)
    {
        const float l0[3] = {
            cache.comLocal[0] + seg[0],
            cache.comLocal[1] + seg[1],
            cache.comLocal[2] + seg[2],
        };
        const float l1[3] = {
            cache.comLocal[0] + seg[3],
            cache.comLocal[1] + seg[4],
            cache.comLocal[2] + seg[5],
        };
        float w0[3] = {}, w1[3] = {};
        TransformLocalToWorld(pose.worldCenter, pose.rotation, l0, pose.scale, w0);
        TransformLocalToWorld(pose.worldCenter, pose.rotation, l1, pose.scale, w1);
        EmitClippedLine(drawList, cam, w0, w1, col, 1.45f * lineScale);
    }

    const float boxLocalCenter[3] = {
        0.5f * (cache.boundsMinLocal[0] + cache.boundsMaxLocal[0]),
        0.5f * (cache.boundsMinLocal[1] + cache.boundsMaxLocal[1]),
        0.5f * (cache.boundsMinLocal[2] + cache.boundsMaxLocal[2]),
    };
    float worldBoxCenter[3] = {};
    TransformLocalToWorld(pose.worldCenter, pose.rotation, boxLocalCenter, pose.scale,
                          worldBoxCenter);
    const float scaledHe[3] = {
        cache.halfExtents[0] * pose.scale,
        cache.halfExtents[1] * pose.scale,
        cache.halfExtents[2] * pose.scale,
    };
    DrawEditorWireObb(drawList, cam, worldBoxCenter, scaledHe, pose.rotation,
                      ScaleColorAlpha(col, 95u), 1.05f * lineScale);
}
