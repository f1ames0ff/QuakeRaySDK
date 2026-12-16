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

#include "EditorDismember.h"

#include <qray/dismember_preset.h>
#include <qray/mesh_cut.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstring>
#include <fstream>
#include <sstream>
#include <string_view>
#include <unordered_map>
#include <utility>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;

struct Vec3
{
    float x = 0.0f;
    float y = 0.0f;
    float z = 0.0f;
};

inline Vec3 Add3(const Vec3 &a, const Vec3 &b)
{
    return { a.x + b.x, a.y + b.y, a.z + b.z };
}

inline Vec3 Sub3(const Vec3 &a, const Vec3 &b)
{
    return { a.x - b.x, a.y - b.y, a.z - b.z };
}

inline Vec3 Scale3(const Vec3 &a, float s)
{
    return { a.x * s, a.y * s, a.z * s };
}

inline float Dot3(const Vec3 &a, const Vec3 &b)
{
    return a.x * b.x + a.y * b.y + a.z * b.z;
}

inline Vec3 Cross3(const Vec3 &a, const Vec3 &b)
{
    return { a.y * b.z - a.z * b.y, a.z * b.x - a.x * b.z, a.x * b.y - a.y * b.x };
}

inline float Len3(const Vec3 &a)
{
    return std::sqrt(Dot3(a, a));
}

inline Vec3 Norm3(const Vec3 &a, const Vec3 &fallback)
{
    const float len = Len3(a);
    return len > 1e-6f ? Scale3(a, 1.0f / len) : fallback;
}

std::string LowerAscii(std::string_view sv)
{
    std::string out(sv);
    for (char &ch : out)
    {
        if (ch >= 'A' && ch <= 'Z')
        {
            ch = char(ch - 'A' + 'a');
        }
    }
    return out;
}

void CopyCStrTrunc(char *dst, size_t cap, const std::string &src)
{
    if (!dst || cap == 0)
    {
        return;
    }
    const size_t n = std::min(cap - 1, src.size());
    if (n > 0)
    {
        std::memcpy(dst, src.data(), n);
    }
    dst[n] = '\0';
}

qr_cut_plane_def_t ToQrCutDef(const EditorCutPlaneDef &in)
{
    qr_cut_plane_def_t out{};
    CopyCStrTrunc(out.name, sizeof(out.name), in.name);
    out.parent_piece = in.parentPiece;
    out.kind = uint8_t(in.kind);
    out.zone = uint8_t(in.zone);
    std::copy_n(in.pos, 3, out.pos);
    std::copy_n(in.normal, 3, out.normal);
    std::copy_n(in.rotDeg, 3, out.rot_deg);
    out.has_rot = in.hasRot ? 1u : 0u;
    std::copy_n(in.halfSize, 2, out.half_size);
    out.depth = in.depth;
    return out;
}

EditorCutPlaneDef FromQrCutDef(const qr_cut_plane_def_t &in)
{
    EditorCutPlaneDef out;
    out.name = in.name;
    out.parentPiece = in.parent_piece;
    out.kind = EditorCutKind(in.kind);
    out.zone = EditorCutZone(in.zone);
    std::copy_n(in.pos, 3, out.pos);
    std::copy_n(in.normal, 3, out.normal);
    std::copy_n(in.rot_deg, 3, out.rotDeg);
    out.hasRot = (in.has_rot != 0u);
    out.halfSize[0] = std::clamp(in.half_size[0], 2.0f, 256.0f);
    out.halfSize[1] = std::clamp(in.half_size[1], 2.0f, 256.0f);
    out.depth = std::clamp(in.depth, 4.0f, 256.0f);
    return out;
}

qr_dismember_preset_t ToQrPreset(const EditorDismemberPreset &in)
{
    qr_dismember_preset_t out{};
    CopyCStrTrunc(out.model_name, sizeof(out.model_name), NormalizeDismemberModelName(in.modelName));
    out.topology_hash = in.topologyHash;
    out.tier_override = uint8_t(in.tier);
    out.ref_frame = std::max(0, in.refFrame);
    out.num_cuts = uint32_t(std::min(in.cuts.size(), size_t(QR_CUT_MAX_PLANES)));
    for (uint32_t i = 0; i < out.num_cuts; i++)
    {
        out.cuts[i] = ToQrCutDef(in.cuts[i]);
    }
    return out;
}

EditorDismemberPreset FromQrPreset(const qr_dismember_preset_t &in)
{
    EditorDismemberPreset out;
    out.modelName = in.model_name;
    out.topologyHash = in.topology_hash;
    out.tier = EditorDismemberTier(in.tier_override);
    out.refFrame = in.ref_frame;
    const uint32_t n = std::min<uint32_t>(in.num_cuts, uint32_t(kEditorMaxCutPlanes));
    out.cuts.reserve(n);
    for (uint32_t i = 0; i < n; i++)
    {
        out.cuts.push_back(FromQrCutDef(in.cuts[i]));
    }
    return out;
}

void SyncCopiedCutOrientation(EditorCutPlaneDef &cut)
{
    if (cut.hasRot)
    {
        SyncCutNormalFromRot(cut);
    }
    else
    {
        SyncCutRotFromNormal(cut);
    }
}

struct SubMeshMeta
{
    std::string materialName;
    bool alphaTested = false;
};

struct ScopedPiece
{
    qr_cut_piece_t raw{};
    int32_t pieceIndex = 0;
    int32_t parentPiece = -1;
    int32_t cutIndex = -1;

    ScopedPiece() = default;
    ~ScopedPiece() { Reset(); }
    ScopedPiece(const ScopedPiece &) = delete;
    ScopedPiece &operator=(const ScopedPiece &) = delete;

    ScopedPiece(ScopedPiece &&other) noexcept
        : raw(other.raw), pieceIndex(other.pieceIndex), parentPiece(other.parentPiece), cutIndex(other.cutIndex)
    {
        other.raw = {};
        other.pieceIndex = 0;
        other.parentPiece = -1;
        other.cutIndex = -1;
    }

    ScopedPiece &operator=(ScopedPiece &&other) noexcept
    {
        if (this != &other)
        {
            Reset();
            raw = other.raw;
            pieceIndex = other.pieceIndex;
            parentPiece = other.parentPiece;
            cutIndex = other.cutIndex;
            other.raw = {};
            other.pieceIndex = 0;
            other.parentPiece = -1;
            other.cutIndex = -1;
        }
        return *this;
    }

    void Reset()
    {
        QR_MeshCut_FreePiece(&raw);
        raw = {};
    }
};

uint32_t CountPieceTris(const qr_cut_piece_t &piece)
{
    uint32_t sum = 0;
    for (uint32_t s = 0; s < piece.num_surfaces; s++)
    {
        sum += piece.surfaces[s].num_indices / 3u;
    }
    return sum;
}

QrVertex CutVertToQrVertex(const qr_cut_vert_t &cv)
{
    QrVertex v{};
    std::copy_n(cv.skin.bind_pos, 3, v.position);
    std::copy_n(cv.skin.bind_normal, 3, v.normal);
    std::copy_n(cv.uv, 2, v.texCoord);
    v.packedColor = cv.color;
    return v;
}

bool InitInitialQrPiece(const EditorPreviewModel &model, int32_t animIdx, int32_t refIdx,
                        std::vector<SubMeshMeta> &outMeta, ScopedPiece &outBody)
{
    outMeta.clear();
    outBody.Reset();
    if (model.frames.empty())
    {
        return false;
    }
    const size_t ai = std::clamp<size_t>(size_t(std::max(0, animIdx)), 0, model.frames.size() - 1);
    const size_t ri = std::clamp<size_t>(size_t(std::max(0, refIdx)), 0, model.frames.size() - 1);
    const EditorPreviewModelFrame &animF = model.frames[ai];
    const EditorPreviewModelFrame &refF = model.frames[ri];

    std::vector<QrVertex> templateVerts;
    std::vector<float> refXyz;
    std::vector<qr_cut_surf_in_t> surfIns;
    std::vector<std::vector<uint32_t>> indexOwners;

    auto appendSection = [&](const std::vector<QrVertex> &animVerts,
                             const std::vector<uint32_t> &indices,
                             const std::vector<QrVertex> *optRefVerts, const float *optRefCenter,
                             const std::string &matName, bool alphaTested) {
        if (animVerts.empty() || indices.empty())
        {
            return;
        }
        const uint32_t firstV = uint32_t(templateVerts.size());
        const uint32_t numV = uint32_t(animVerts.size());
        templateVerts.insert(templateVerts.end(), animVerts.begin(), animVerts.end());
        refXyz.reserve(templateVerts.size() * 3u);
        for (size_t v = 0; v < animVerts.size(); v++)
        {
            const QrVertex &rv = optRefVerts ? (*optRefVerts)[v] : animVerts[v];
            const float *rc = optRefVerts ? optRefCenter : animF.center;
            refXyz.push_back(rv.position[0] + rc[0]);
            refXyz.push_back(rv.position[1] + rc[1]);
            refXyz.push_back(rv.position[2] + rc[2]);
        }
        indexOwners.push_back(indices);
        surfIns.push_back({ firstV, numV, uint32_t(indexOwners.back().size()),
                            indexOwners.back().data() });
        outMeta.push_back({ matName, alphaTested });
    };

    if (model.hasMultiSections && !animF.sections.empty())
    {
        for (size_t s = 0; s < animF.sections.size(); s++)
        {
            const EditorPreviewModelSection &sec = animF.sections[s];
            const bool matchRef = (s < refF.sections.size() &&
                                   refF.sections[s].vertices.size() == sec.vertices.size());
            appendSection(sec.vertices, sec.indices,
                          matchRef ? &refF.sections[s].vertices : nullptr, refF.center,
                          sec.materialName, sec.alphaTested);
        }
    }
    else
    {
        const bool matchRef = (refF.vertices.size() == animF.vertices.size());
        const std::string matName = model.skins.empty() ? std::string() : model.skins.front().name;
        appendSection(animF.vertices, animF.indices, matchRef ? &refF.vertices : nullptr,
                      refF.center, matName, model.holey);
    }

    if (surfIns.empty())
    {
        return false;
    }

    qr_cut_mesh_in_t cin{};
    cin.rig = nullptr;
    cin.template_verts = templateVerts.data();
    cin.num_template_verts = uint32_t(templateVerts.size());
    cin.surfaces = surfIns.data();
    cin.num_surfaces = uint32_t(surfIns.size());
    cin.meat_uv_box[0] = 0.0f;
    cin.meat_uv_box[1] = 0.0f;
    cin.meat_uv_box[2] = 1.0f;
    cin.meat_uv_box[3] = 1.0f;
    cin.ref_positions_xyz = refXyz.data();
    return QR_MeshCut_BuildInitialPiece(&cin, &outBody.raw) != 0;
}

void ComputePieceCentroids(const qr_cut_piece_t &p, Vec3 &outRef, Vec3 &outPosed)
{
    Vec3 rs{}, ps{};
    size_t count = 0;
    for (uint32_t s = 0; s < p.num_surfaces; s++)
    {
        const qr_cut_surface_t &ss = p.surfaces[s];
        for (uint32_t v = 0; v < ss.num_verts; v++)
        {
            const qr_cut_vert_t &cv = ss.verts[v];
            rs = Add3(rs, { cv.ref_pos[0], cv.ref_pos[1], cv.ref_pos[2] });
            ps = Add3(ps, { cv.skin.bind_pos[0], cv.skin.bind_pos[1], cv.skin.bind_pos[2] });
            count++;
        }
    }
    if (count > 0)
    {
        const float inv = 1.0f / float(count);
        outRef = Scale3(rs, inv);
        outPosed = Scale3(ps, inv);
    }
}

void ComputePieceRefStats(const qr_cut_piece_t &p, float &outArea, Vec3 &outCentroid,
                          float &outMinZ, float &outMaxZ)
{
    outArea = 0.0f;
    outMinZ = 1e30f;
    outMaxZ = -1e30f;
    bool anyZ = false;
    Vec3 weightedSum{};

    for (uint32_t s = 0; s < p.num_surfaces; s++)
    {
        const qr_cut_surface_t &ss = p.surfaces[s];
        for (uint32_t v = 0; v < ss.num_verts; v++)
        {
            outMinZ = std::min(outMinZ, ss.verts[v].ref_pos[2]);
            outMaxZ = std::max(outMaxZ, ss.verts[v].ref_pos[2]);
            anyZ = true;
        }
        for (uint32_t i = 0; i + 2 < ss.num_indices; i += 3)
        {
            const uint32_t i0 = ss.indices[i];
            const uint32_t i1 = ss.indices[i + 1];
            const uint32_t i2 = ss.indices[i + 2];
            if (i0 >= ss.num_verts || i1 >= ss.num_verts || i2 >= ss.num_verts)
            {
                continue;
            }
            const Vec3 a{ ss.verts[i0].ref_pos[0], ss.verts[i0].ref_pos[1], ss.verts[i0].ref_pos[2] };
            const Vec3 b{ ss.verts[i1].ref_pos[0], ss.verts[i1].ref_pos[1], ss.verts[i1].ref_pos[2] };
            const Vec3 c{ ss.verts[i2].ref_pos[0], ss.verts[i2].ref_pos[1], ss.verts[i2].ref_pos[2] };
            const float area = 0.5f * Len3(Cross3(Sub3(b, a), Sub3(c, a)));
            const Vec3 ctr = Scale3(Add3(Add3(a, b), c), 1.0f / 3.0f);
            outArea += area;
            weightedSum = Add3(weightedSum, Scale3(ctr, area));
        }
    }
    if (!anyZ)
    {
        outMinZ = outMaxZ = 0.0f;
    }
    outCentroid = (outArea > 1e-5f) ? Scale3(weightedSum, 1.0f / outArea) : Vec3{};
}

bool CutActiveForPreviewZone(const EditorCutPlaneDef &cut, EditorDismemberPreviewZone pzone,
                             float zSplit, const qr_cut_piece_t *detached)
{
    if (pzone == EditorDismemberPreviewZone::AllCuts || cut.kind == EditorCutKind::Weapon)
    {
        return true;
    }
    if (cut.kind == EditorCutKind::Torso)
    {
        if (pzone == EditorDismemberPreviewZone::Full)
            return true;
        if (cut.zone == EditorCutZone::Upper)
            return pzone == EditorDismemberPreviewZone::Upper;
        if (cut.zone == EditorCutZone::Lower)
            return pzone == EditorDismemberPreviewZone::Lower;
        return false;
    }
    if (pzone == EditorDismemberPreviewZone::Full)
    {
        return true;
    }
    if (cut.zone == EditorCutZone::FullOnly)
    {
        return false;
    }
    if (cut.zone == EditorCutZone::Upper)
    {
        return pzone == EditorDismemberPreviewZone::Upper;
    }
    if (cut.zone == EditorCutZone::Lower)
    {
        return pzone == EditorDismemberPreviewZone::Lower;
    }
    float cz = cut.pos[2];
    if (detached != nullptr)
    {
        Vec3 rc{}, pc{};
        ComputePieceCentroids(*detached, rc, pc);
        cz = rc.z;
    }
    const bool isUpper = (cz >= zSplit);
    return (pzone == EditorDismemberPreviewZone::Upper) ? isUpper : !isUpper;
}

void AccumulatePieceVertBounds(const std::vector<QrVertex> &verts, double sumP[3],
                               float minP[3], float maxP[3], size_t &totalV)
{
    for (const QrVertex &qv : verts)
    {
        for (int a = 0; a < 3; a++)
        {
            sumP[a] += double(qv.position[a]);
            minP[a] = std::min(minP[a], qv.position[a]);
            maxP[a] = std::max(maxP[a], qv.position[a]);
        }
        totalV++;
    }
}

void SamplePieceHullVerts(const std::vector<QrVertex> &verts, const float com[3], size_t step,
                          size_t &cursor, std::vector<QrFloat3D> &outHull)
{
    for (const QrVertex &qv : verts)
    {
        if ((cursor % step) == 0u && outHull.size() < QR_CUT_MAX_HULL_POINTS)
        {
            outHull.push_back(QrFloat3D{ {
                qv.position[0] - com[0],
                qv.position[1] - com[1],
                qv.position[2] - com[2],
            } });
        }
        cursor++;
    }
}

void PopulateSlicedPieceColliderStats(EditorSlicedPiece &out)
{
    double sumP[3] = {};
    float minP[3] = { 1e30f, 1e30f, 1e30f };
    float maxP[3] = { -1e30f, -1e30f, -1e30f };
    size_t totalV = 0u;
    for (const EditorSlicedSubMesh &sm : out.subMeshes)
    {
        AccumulatePieceVertBounds(sm.vertices, sumP, minP, maxP, totalV);
    }
    AccumulatePieceVertBounds(out.capVertices, sumP, minP, maxP, totalV);
    if (totalV == 0u)
    {
        return;
    }

    out.hasColliderBounds = true;
    for (int a = 0; a < 3; a++)
    {
        out.colliderComLocal[a] = float(sumP[a] / double(totalV));
        out.boundsMinLocal[a] = minP[a];
        out.boundsMaxLocal[a] = maxP[a];
        out.colliderHalfExtents[a] = std::max(2.0f, 0.5f * (maxP[a] - minP[a]));
    }

    const size_t step = std::max<size_t>(1u, totalV / QR_CUT_MAX_HULL_POINTS);
    size_t cursor = 0u;
    out.hullPointsLocal.reserve(std::min<size_t>(totalV, QR_CUT_MAX_HULL_POINTS));
    for (const EditorSlicedSubMesh &sm : out.subMeshes)
    {
        SamplePieceHullVerts(sm.vertices, out.colliderComLocal, step, cursor, out.hullPointsLocal);
    }
    SamplePieceHullVerts(out.capVertices, out.colliderComLocal, step, cursor, out.hullPointsLocal);
}

EditorSlicedPiece FinalizeSlicedPiece(const ScopedPiece &src, const std::vector<SubMeshMeta> &meta,
                                      const Vec3 &bodyCenter, const EditorCutPlaneDef *cut,
                                      const float parentExplode[3], float explodeUnits)
{
    EditorSlicedPiece out;
    out.pieceIndex = src.pieceIndex;
    out.cutIndex = src.cutIndex;
    Vec3 refC{}, posedC{};
    ComputePieceCentroids(src.raw, refC, posedC);
    out.refCentroid[0] = refC.x;
    out.refCentroid[1] = refC.y;
    out.refCentroid[2] = refC.z;
    out.posedCentroidLocal[0] = posedC.x;
    out.posedCentroidLocal[1] = posedC.y;
    out.posedCentroidLocal[2] = posedC.z;

    if (cut != nullptr && explodeUnits > 0.0f)
    {
        Vec3 cn = Norm3({ cut->normal[0], cut->normal[1], cut->normal[2] }, { 0.0f, 0.0f, 1.0f });
        const Vec3 radialRaw = Sub3(posedC, bodyCenter);
        if (Dot3(radialRaw, cn) < 0.0f)
        {
            cn = Scale3(cn, -1.0f);
        }
        const Vec3 rad = Norm3(radialRaw, cn);
        const Vec3 dir = Norm3(Add3(Scale3(cn, 0.70f), Scale3(rad, 0.30f)), cn);
        const float dirArr[3] = { dir.x, dir.y, dir.z };
        for (int a = 0; a < 3; a++)
        {
            out.explodeOffsetLocal[a] = parentExplode[a] + dirArr[a] * explodeUnits;
        }
    }

    out.subMeshes.reserve(src.raw.num_surfaces);
    for (uint32_t s = 0; s < src.raw.num_surfaces; s++)
    {
        const qr_cut_surface_t &ss = src.raw.surfaces[s];
        EditorSlicedSubMesh osm;
        if (s < meta.size())
        {
            osm.materialName = meta[s].materialName;
            osm.alphaTested = meta[s].alphaTested;
        }
        osm.vertices.reserve(ss.num_verts);
        for (uint32_t v = 0; v < ss.num_verts; v++)
        {
            osm.vertices.push_back(CutVertToQrVertex(ss.verts[v]));
            out.refPositionsXYZ.push_back(ss.verts[v].ref_pos[0]);
            out.refPositionsXYZ.push_back(ss.verts[v].ref_pos[1]);
            out.refPositionsXYZ.push_back(ss.verts[v].ref_pos[2]);
        }
        if (ss.indices && ss.num_indices > 0u)
        {
            osm.indices.assign(ss.indices, ss.indices + ss.num_indices);
        }
        out.surfaceTriangleCount += uint32_t(osm.indices.size() / 3);
        out.subMeshes.push_back(std::move(osm));
    }

    const qr_cut_surface_t &cap = src.raw.meat_cap;
    if (cap.verts && cap.num_verts > 0u)
    {
        out.capVertices.reserve(cap.num_verts);
        for (uint32_t v = 0; v < cap.num_verts; v++)
        {
            out.capVertices.push_back(CutVertToQrVertex(cap.verts[v]));
        }
    }
    if (cap.indices && cap.num_indices > 0u)
    {
        out.capIndices.assign(cap.indices, cap.indices + cap.num_indices);
    }
    out.capTriangleCount = uint32_t(out.capIndices.size() / 3);
    PopulateSlicedPieceColliderStats(out);
    return out;
}

struct RayTriQuery
{
    Vec3 orig;
    Vec3 dir;
    Vec3 v0;
    Vec3 v1;
    Vec3 v2;
};

struct RayTriHit
{
    float t = 0.0f;
    float u = 0.0f;
    float v = 0.0f;
};

bool RayTriangleIntersect(const RayTriQuery &q, RayTriHit &out)
{
    const Vec3 e1 = Sub3(q.v1, q.v0);
    const Vec3 e2 = Sub3(q.v2, q.v0);
    const Vec3 pvec = Cross3(q.dir, e2);
    const float det = Dot3(e1, pvec);
    if (std::fabs(det) < 1e-7f)
    {
        return false;
    }
    const float invDet = 1.0f / det;
    const Vec3 tvec = Sub3(q.orig, q.v0);
    const float u = Dot3(tvec, pvec) * invDet;
    if (u < -1e-4f || u > 1.0f + 1e-4f)
    {
        return false;
    }
    const Vec3 qvec = Cross3(tvec, e1);
    const float v = Dot3(q.dir, qvec) * invDet;
    if (v < -1e-4f || u + v > 1.0f + 1e-4f)
    {
        return false;
    }
    const float t = Dot3(e2, qvec) * invDet;
    if (t <= 1e-4f)
    {
        return false;
    }
    out.t = t;
    out.u = std::clamp(u, 0.0f, 1.0f);
    out.v = std::clamp(v, 0.0f, 1.0f - out.u);
    return true;
}

Vec3 LocalToWorldPos(const float worldCenter[3], float scale, const float rotation[3][3],
                     const float local[3], const float explodeOffset[3])
{
    const float lx = local[0] + explodeOffset[0];
    const float ly = local[1] + explodeOffset[1];
    const float lz = local[2] + explodeOffset[2];
    return {
        worldCenter[0] + scale * (rotation[0][0] * lx + rotation[0][1] * ly + rotation[0][2] * lz),
        worldCenter[1] + scale * (rotation[1][0] * lx + rotation[1][1] * ly + rotation[1][2] * lz),
        worldCenter[2] + scale * (rotation[2][0] * lx + rotation[2][1] * ly + rotation[2][2] * lz),
    };
}

struct WeldKey
{
    int32_t x = 0;
    int32_t y = 0;
    int32_t z = 0;
    bool operator==(const WeldKey &o) const = default;
};

struct WeldKeyHash
{
    size_t operator()(const WeldKey &k) const noexcept
    {
        const uint64_t h1 = uint64_t(uint32_t(k.x)) * 73856093ull;
        const uint64_t h2 = uint64_t(uint32_t(k.y)) * 19349663ull;
        const uint64_t h3 = uint64_t(uint32_t(k.z)) * 83492791ull;
        return size_t(h1 ^ h2 ^ h3);
    }
};

uint32_t WeldRefPoint(const Vec3 &rp, float gridSize, std::vector<Vec3> &canonRef,
                      std::unordered_map<WeldKey, uint32_t, WeldKeyHash> &map)
{
    const WeldKey key{
        int32_t(std::llround(rp.x / gridSize)),
        int32_t(std::llround(rp.y / gridSize)),
        int32_t(std::llround(rp.z / gridSize)),
    };
    const auto it = map.find(key);
    if (it != map.end())
    {
        return it->second;
    }
    const uint32_t id = uint32_t(canonRef.size());
    canonRef.push_back(rp);
    map.emplace(key, id);
    return id;
}

} // namespace

std::string NormalizeDismemberModelName(std::string_view raw)
{
    const std::string tmp(raw);
    char norm[256]{};
    QR_DismemberPresets_NormalizeModelName(tmp.c_str(), norm, sizeof(norm));
    return std::string(norm);
}

void NormalizeCutNormal(float normal[3])
{
    const float lenSq = normal[0] * normal[0] + normal[1] * normal[1] + normal[2] * normal[2];
    if (lenSq > 1e-12f)
    {
        const float inv = 1.0f / std::sqrt(lenSq);
        normal[0] *= inv;
        normal[1] *= inv;
        normal[2] *= inv;
    }
    else
    {
        normal[0] = 0.0f;
        normal[1] = 0.0f;
        normal[2] = 1.0f;
    }
}

void ComputeCutBasisVectors(const float normal[3], float outU[3], float outV[3])
{
    qr_cut_plane_def_t tmp{};
    std::copy_n(normal, 3, tmp.normal);
    float nOut[3]{};
    QR_DismemberPresets_ComputeCutBasis(&tmp, outU, outV, nOut);
}

float WrapAngleDeg360(float deg)
{
    if (!std::isfinite(deg))
    {
        return 0.0f;
    }
    float w = std::fmod(deg, 360.0f);
    if (w < 0.0f)
    {
        w += 360.0f;
    }
    if (w >= 359.9999f || std::fabs(w) < 1e-5f)
    {
        w = 0.0f;
    }
    return w;
}

void EulerXYZDegToBasis(const float rotDeg[3], float outU[3], float outV[3], float outN[3])
{
    QR_DismemberPresets_EulerXYZDegToBasis(rotDeg, outU, outV, outN);
}

void BasisToEulerXYZDeg(const float u[3], const float v[3], const float n[3],
                        float outRotDeg[3], const float *optRefRotDeg)
{
    QR_DismemberPresets_BasisToEulerXYZDeg(u, v, n, outRotDeg, optRefRotDeg);
}

void ComputeCutPlaneBasis(const EditorCutPlaneDef &cut, float outU[3], float outV[3], float outN[3])
{
    const qr_cut_plane_def_t def = ToQrCutDef(cut);
    QR_DismemberPresets_ComputeCutBasis(&def, outU, outV, outN);
}

void SyncCutNormalFromRot(EditorCutPlaneDef &cut)
{
    for (int a = 0; a < 3; a++)
    {
        cut.rotDeg[a] = WrapAngleDeg360(cut.rotDeg[a]);
    }
    float u[3] = {}, v[3] = {};
    EulerXYZDegToBasis(cut.rotDeg, u, v, cut.normal);
    cut.hasRot = true;
}

void SyncCutRotFromNormal(EditorCutPlaneDef &cut)
{
    NormalizeCutNormal(cut.normal);
    float u[3] = {}, v[3] = {};
    ComputeCutBasisVectors(cut.normal, u, v);
    BasisToEulerXYZDeg(u, v, cut.normal, cut.rotDeg);
}

void NormalToPitchYawDeg(const float normal[3], float &outPitchDeg, float &outYawDeg)
{
    float n[3] = { normal[0], normal[1], normal[2] };
    NormalizeCutNormal(n);
    const float horiz = std::hypot(n[0], n[1]);
    outPitchDeg = std::clamp(std::atan2(n[2], horiz) * kRadToDeg, -90.0f, 90.0f);
    outYawDeg = (horiz > 1e-5f) ? (std::atan2(n[1], n[0]) * kRadToDeg) : 0.0f;
}

void PitchYawDegToNormal(float pitchDeg, float yawDeg, float outNormal[3])
{
    const float clampedPitch = std::clamp(pitchDeg, -90.0f, 90.0f);
    if (std::fabs(clampedPitch) >= 89.999f)
    {
        outNormal[0] = 0.0f;
        outNormal[1] = 0.0f;
        outNormal[2] = (clampedPitch >= 0.0f) ? 1.0f : -1.0f;
        return;
    }
    const float pr = clampedPitch * kDegToRad;
    const float yr = yawDeg * kDegToRad;
    const float cp = std::cos(pr);
    outNormal[0] = cp * std::cos(yr);
    outNormal[1] = cp * std::sin(yr);
    outNormal[2] = std::sin(pr);
    NormalizeCutNormal(outNormal);
}

EditorCutPlaneDef MakeDefaultCutPlane(size_t index, const EditorPreviewModelFrame *refFrame)
{
    EditorCutPlaneDef cut;
    cut.name = "limb_" + std::to_string(index + 1);
    cut.parentPiece = 0;
    cut.kind = EditorCutKind::Limb;
    cut.zone = EditorCutZone::Auto;
    if (refFrame != nullptr)
    {
        cut.pos[0] = refFrame->center[0];
        cut.pos[1] = refFrame->center[1] + 6.0f;
        cut.pos[2] = refFrame->center[2] + 4.0f;
        const float span = std::clamp(refFrame->radius * 0.45f, 8.0f, 24.0f);
        cut.halfSize[0] = span;
        cut.halfSize[1] = span;
        cut.depth = std::clamp(refFrame->radius * 0.9f, 16.0f, 48.0f);
    }
    else
    {
        cut.pos[0] = 0.0f;
        cut.pos[1] = 8.0f;
        cut.pos[2] = 12.0f;
    }
    cut.normal[0] = 0.0f;
    cut.normal[1] = 1.0f;
    cut.normal[2] = 0.0f;
    SyncCutRotFromNormal(cut);
    cut.hasRot = true;
    return cut;
}

void MirrorCutPlaneLeftRight(EditorCutPlaneDef &cut)
{
    cut.pos[1] = -cut.pos[1];
    if (cut.hasRot)
    {
        cut.rotDeg[0] = -cut.rotDeg[0];
        cut.rotDeg[2] = -cut.rotDeg[2];
        SyncCutNormalFromRot(cut);
    }
    else
    {
        cut.normal[1] = -cut.normal[1];
        NormalizeCutNormal(cut.normal);
        SyncCutRotFromNormal(cut);
    }

    const std::string low = LowerAscii(cut.name);
    auto replaceTag = [&](const char *from, const char *to) {
        const size_t pos = low.find(from);
        if (pos != std::string::npos)
        {
            cut.name.replace(pos, std::char_traits<char>::length(from), to);
            return true;
        }
        return false;
    };
    if (!replaceTag("left", "right") && !replaceTag("right", "left"))
    {
        if (!replaceTag("_l", "_r"))
        {
            replaceTag("_r", "_l");
        }
    }
    if (cut.name.size() > 31)
    {
        cut.name.resize(31);
    }
}

void ApplyCopiedDismemberPreset(const EditorDismemberPreset &source, int32_t maxFrame,
                                EditorDismemberPreset &target)
{
    target.tier = source.tier;
    target.refFrame =
        (maxFrame >= 0) ? std::clamp(source.refFrame, 0, maxFrame) : std::max(0, source.refFrame);

    const size_t count = std::min(source.cuts.size(), kEditorMaxCutPlanes);
    target.cuts.resize(count);
    for (size_t i = 0; i < count; i++)
    {
        target.cuts[i] = source.cuts[i];
        EditorCutPlaneDef &cut = target.cuts[i];
        cut.parentPiece = std::clamp(cut.parentPiece, 0, int32_t(i));
        SyncCopiedCutOrientation(cut);
    }
}

void ApplyCopiedCutPlane(const EditorCutPlaneDef &source, int32_t targetCutIndex,
                         EditorCutPlaneDef &target)
{
    const std::string preservedName = target.name;
    target = source;
    target.name = preservedName;
    target.parentPiece = std::clamp(source.parentPiece, 0, std::max(0, targetCutIndex));
    SyncCopiedCutOrientation(target);
}

bool EditorDismemberDocument::Load(const std::string &path, std::string &error)
{
    m_text.clear();
    m_exists = false;
    if (path.empty())
    {
        return true;
    }

    std::ifstream in(path, std::ios::binary);
    if (!in)
    {
        return true;
    }

    std::ostringstream ss;
    ss << in.rdbuf();
    if (!in.good() && !in.eof())
    {
        error = "failed to read " + path;
        return false;
    }
    m_text = ss.str();
    m_exists = true;
    return true;
}

bool EditorDismemberDocument::LoadFromText(std::string text)
{
    m_text = std::move(text);
    m_exists = !m_text.empty();
    return true;
}

std::vector<EditorDismemberPreset> EditorDismemberDocument::ReadAll() const
{
    std::vector<EditorDismemberPreset> out;
    if (m_text.empty())
    {
        return out;
    }

    qr_dismember_preset_t *arr = nullptr;
    uint32_t count = 0u;
    if (!QR_DismemberPresets_ParseYamlToArray(m_text.data(), m_text.size(), 0u, &arr, &count))
    {
        return out;
    }
    out.reserve(count);
    for (uint32_t i = 0u; i < count; i++)
    {
        out.push_back(FromQrPreset(arr[i]));
    }
    QR_DismemberPresets_FreeArray(arr);
    return out;
}

std::string EditorDismemberDocument::FormatPresetsYaml(
    const std::vector<EditorDismemberPreset> &presets)
{
    std::vector<qr_dismember_preset_t> qrPresets;
    qrPresets.reserve(presets.size());
    for (const EditorDismemberPreset &p : presets)
    {
        const std::string norm = NormalizeDismemberModelName(p.modelName);
        if (!norm.empty())
        {
            qrPresets.push_back(ToQrPreset(p));
        }
    }

    char *yamlText = nullptr;
    size_t yamlLen = 0u;
    if (!QR_DismemberPresets_FormatArrayYaml(qrPresets.data(), uint32_t(qrPresets.size()),
                                             &yamlText, &yamlLen) ||
        !yamlText)
    {
        return "# QuakeRay Authored Model Dismemberment Presets\nversion: 1\nmodels:\n";
    }
    std::string out(yamlText, yamlLen);
    QR_DismemberPresets_FreeBuffer(yamlText);
    return out;
}

bool IsLikelyCharacterCatalogModel(const std::string &assetPath)
{
    const std::string lower = LowerAscii(assetPath);
    const size_t slash = lower.find_last_of('/');
    const std::string file = (slash == std::string::npos) ? lower : lower.substr(slash + 1);
    if (file.empty() || file[0] == '*' || file.rfind("w_", 0) == 0 || file.rfind("v_", 0) == 0 ||
        file.rfind("g_", 0) == 0 || file.rfind("b_", 0) == 0 || file.rfind("s_", 0) == 0 ||
        file.rfind("gib", 0) == 0 || file.rfind("h_", 0) == 0 || file.rfind("end", 0) == 0)
    {
        return false;
    }
    static constexpr const char *kSkipWords[] = {
        "ammo",     "armor",   "backpack", "belt",    "bolt",     "box",     "crate",
        "flame",    "grenade", "key",      "lavaball", "med",     "missile", "nail",
        "orb",      "pent",    "potion",   "quad",    "ring",     "rocket",  "rune",
        "shell",    "shield",  "spike",    "suit",    "torch",    "trees",
    };
    for (const char *kw : kSkipWords)
    {
        if (file.find(kw) != std::string::npos)
        {
            return false;
        }
    }
    return true;
}

struct PreviewSliceOutput
{
    ScopedPiece kept;
    ScopedPiece det;
    qr_cut_seam_seg_t *seams = nullptr;
    uint32_t seamCount = 0u;
};

int TrySliceEditorCutPiece(const ScopedPiece &src, const qr_cut_plane_def_t &cutDef,
                           const float bodyCentroidArr[3], int isRoot, PreviewSliceOutput &out)
{
    static constexpr float kEditorMeatUvBox[4] = { 0.0f, 0.0f, 1.0f, 1.0f };
    QR_MeshCut_FreeSeamSegs(out.seams);
    out.seams = nullptr;
    out.seamCount = 0u;
    out.kept.Reset();
    out.det.Reset();
    const qr_cut_slice_plane_req_t sreq{
        nullptr, &src.raw, &cutDef, bodyCentroidArr, kEditorMeatUvBox, isRoot,
    };
    qr_cut_slice_plane_out_t sout{ &out.kept.raw, &out.det.raw, &out.seams, &out.seamCount };
    return QR_MeshCut_SliceByBoundedPlaneEx(&sreq, &sout);
}

int SlicePreviewCutWithFallbacks(const EditorDismemberPreset &preset, size_t cutIndex,
                                 const std::vector<ScopedPiece> &work,
                                 const float bodyCentroidArr[3], size_t &ioPar,
                                 PreviewSliceOutput &out)
{
    const EditorCutPlaneDef &cut = preset.cuts[cutIndex];
    const qr_cut_plane_def_t cutDef = ToQrCutDef(cut);
    int sliced = TrySliceEditorCutPiece(work[ioPar], cutDef, bodyCentroidArr, (ioPar == 0) ? 1 : 0, out);
    if (!sliced && ioPar != 0)
    {
        ioPar = 0;
        sliced = TrySliceEditorCutPiece(work[0], cutDef, bodyCentroidArr, 1, out);
    }
    if (!sliced && cut.parentPiece == 0 && cut.kind != EditorCutKind::Weapon)
    {
        for (size_t k = 1; k <= cutIndex; k++)
        {
            if (preset.cuts[k - 1].kind == EditorCutKind::Weapon || CountPieceTris(work[k].raw) == 0u)
            {
                continue;
            }
            sliced = TrySliceEditorCutPiece(work[k], cutDef, bodyCentroidArr, 0, out);
            if (sliced)
            {
                ioPar = k;
                break;
            }
        }
    }
    return sliced;
}

struct PreviewZoneFilter
{
    const float *bodyCentroidArr = nullptr;
    float zSplit = 0.0f;
    EditorDismemberPreviewZone zone = EditorDismemberPreviewZone::AllCuts;
};

void EvaluateSinglePreviewCut(const EditorDismemberPreset &preset, size_t i,
                              const PreviewZoneFilter &zoneCfg,
                              std::vector<ScopedPiece> &work, std::vector<uint32_t> &remap,
                              EditorDismemberEvalResult &outResult)
{
    const EditorCutPlaneDef &cut = preset.cuts[i];
    const size_t rawPar =
        (cut.parentPiece > 0 && size_t(cut.parentPiece) <= i) ? size_t(cut.parentPiece) : 0;
    size_t par = remap[rawPar];
    if (CountPieceTris(work[par].raw) == 0u)
    {
        par = 0;
    }
    const size_t origPar = par;

    PreviewSliceOutput sliceOut;
    if (!SlicePreviewCutWithFallbacks(preset, i, work, zoneCfg.bodyCentroidArr, par, sliceOut))
    {
        QR_MeshCut_FreeSeamSegs(sliceOut.seams);
        outResult.cutEffectiveParentPiece[i] = int32_t(origPar);
        remap[i + 1] = uint32_t(origPar);
        return;
    }

    outResult.cutEffectiveParentPiece[i] = int32_t(par);
    outResult.cutDetachedTris[i] = CountPieceTris(sliceOut.det.raw);
    if (sliceOut.seams && sliceOut.seamCount > 0u)
    {
        outResult.cutSeamSegmentsLocal[i].reserve(sliceOut.seamCount);
        for (uint32_t s = 0u; s < sliceOut.seamCount; s++)
        {
            const qr_cut_seam_seg_t &sg = sliceOut.seams[s];
            outResult.cutSeamSegmentsLocal[i].push_back(
                { sg.p0[0], sg.p0[1], sg.p0[2], sg.p1[0], sg.p1[1], sg.p1[2] });
        }
    }
    QR_MeshCut_FreeSeamSegs(sliceOut.seams);

    if (!CutActiveForPreviewZone(cut, zoneCfg.zone, zoneCfg.zSplit, &sliceOut.det.raw))
    {
        remap[i + 1] = uint32_t(par);
        return;
    }

    sliceOut.kept.pieceIndex = work[par].pieceIndex;
    sliceOut.kept.parentPiece = work[par].parentPiece;
    sliceOut.kept.cutIndex = work[par].cutIndex;
    sliceOut.det.pieceIndex = int32_t(i + 1);
    sliceOut.det.parentPiece = int32_t(par);
    sliceOut.det.cutIndex = int32_t(i);
    work[par] = std::move(sliceOut.kept);
    work[i + 1] = std::move(sliceOut.det);
    remap[i + 1] = uint32_t(i + 1);
}

void FinalizeExplodedPreviewPieces(const EditorDismemberPreset &preset,
                                   const std::vector<SubMeshMeta> &meta,
                                   float explodeUnits, const std::vector<ScopedPiece> &work,
                                   EditorDismemberEvalResult &outResult)
{
    Vec3 bodyRef{}, bodyPosed{};
    ComputePieceCentroids(work[0].raw, bodyRef, bodyPosed);
    std::vector<std::array<float, 3>> explodeOffsets(work.size(), { 0.0f, 0.0f, 0.0f });
    for (size_t i = 0; i < work.size(); i++)
    {
        if (CountPieceTris(work[i].raw) == 0u)
        {
            continue;
        }
        const EditorCutPlaneDef *cutPtr =
            (work[i].cutIndex >= 0 && size_t(work[i].cutIndex) < preset.cuts.size())
                ? &preset.cuts[size_t(work[i].cutIndex)]
                : nullptr;
        const float *parOff = (work[i].parentPiece >= 0 && size_t(work[i].parentPiece) < work.size())
                                  ? explodeOffsets[size_t(work[i].parentPiece)].data()
                                  : explodeOffsets[0].data();
        EditorSlicedPiece piece =
            FinalizeSlicedPiece(work[i], meta, bodyPosed, cutPtr, parOff, explodeUnits);
        std::copy_n(piece.explodeOffsetLocal, 3, explodeOffsets[i].data());
        outResult.pieces.push_back(std::move(piece));
    }

    for (size_t i = 0; i < preset.cuts.size(); i++)
    {
        const int32_t effPar = outResult.cutEffectiveParentPiece[i];
        if (effPar >= 0 && size_t(effPar) < explodeOffsets.size())
        {
            outResult.cutVisualOffsetLocal[i] = explodeOffsets[size_t(effPar)];
        }
    }
}

bool EvaluateDismemberPreview(const EditorPreviewModel &model, const EditorDismemberPreset &preset,
                              int32_t animFrameIndex, float explodeUnits,
                              EditorDismemberPreviewZone previewZone,
                              EditorDismemberEvalResult &outResult)
{
    outResult = EditorDismemberEvalResult{};
    std::vector<SubMeshMeta> meta;
    ScopedPiece initialBody;
    if (!InitInitialQrPiece(model, animFrameIndex, preset.refFrame, meta, initialBody))
    {
        return false;
    }

    float zMin = 0.0f, zMax = 0.0f, wholeArea = 0.0f;
    Vec3 wholeBodyRefCentroid{};
    ComputePieceRefStats(initialBody.raw, wholeArea, wholeBodyRefCentroid, zMin, zMax);
    const float zSplit = 0.5f * (zMin + zMax);
    const float bodyCentroidArr[3] = {
        wholeBodyRefCentroid.x,
        wholeBodyRefCentroid.y,
        wholeBodyRefCentroid.z,
    };

    std::vector<ScopedPiece> work(1 + preset.cuts.size());
    std::vector<uint32_t> remap(1 + preset.cuts.size(), 0);
    work[0] = std::move(initialBody);
    work[0].pieceIndex = 0;

    outResult.cutDetachedTris.assign(preset.cuts.size(), 0);
    outResult.cutSeamSegmentsLocal.assign(preset.cuts.size(), {});
    outResult.cutEffectiveParentPiece.assign(preset.cuts.size(), 0);
    outResult.cutVisualOffsetLocal.assign(preset.cuts.size(), { 0.0f, 0.0f, 0.0f });

    const PreviewZoneFilter zoneCfg{ bodyCentroidArr, zSplit, previewZone };
    for (size_t i = 0; i < preset.cuts.size(); i++)
    {
        EvaluateSinglePreviewCut(preset, i, zoneCfg, work, remap, outResult);
    }

    FinalizeExplodedPreviewPieces(preset, meta, explodeUnits, work, outResult);
    return !outResult.pieces.empty();
}

EditorModelRayHit RaycastDismemberPieces(const std::vector<EditorSlicedPiece> &pieces,
                                          const float worldCenter[3], float scale,
                                          const float rotation[3][3], const float rayOrigin[3],
                                          const float rayDir[3])
{
    EditorModelRayHit best;
    best.distance = 1e30f;
    const Vec3 ro{ rayOrigin[0], rayOrigin[1], rayOrigin[2] };
    const Vec3 rd = Norm3({ rayDir[0], rayDir[1], rayDir[2] }, { 1.0f, 0.0f, 0.0f });

    for (const EditorSlicedPiece &pc : pieces)
    {
        size_t refBaseVertex = 0;
        for (const EditorSlicedSubMesh &sm : pc.subMeshes)
        {
            for (size_t i = 0; i + 2 < sm.indices.size(); i += 3)
            {
                const uint32_t i0 = sm.indices[i];
                const uint32_t i1 = sm.indices[i + 1];
                const uint32_t i2 = sm.indices[i + 2];
                if (i0 >= sm.vertices.size() || i1 >= sm.vertices.size() ||
                    i2 >= sm.vertices.size())
                {
                    continue;
                }
                const Vec3 w0 = LocalToWorldPos(worldCenter, scale, rotation,
                                                sm.vertices[i0].position, pc.explodeOffsetLocal);
                const Vec3 w1 = LocalToWorldPos(worldCenter, scale, rotation,
                                                sm.vertices[i1].position, pc.explodeOffsetLocal);
                const Vec3 w2 = LocalToWorldPos(worldCenter, scale, rotation,
                                                sm.vertices[i2].position, pc.explodeOffsetLocal);
                RayTriHit hitRec{};
                const RayTriQuery q{ ro, rd, w0, w1, w2 };
                if (!RayTriangleIntersect(q, hitRec) || hitRec.t >= best.distance)
                {
                    continue;
                }
                const float t = hitRec.t;
                const float u = hitRec.u;
                const float v = hitRec.v;
                const float w = 1.0f - u - v;
                best.hit = true;
                best.distance = t;
                best.pieceIndex = pc.pieceIndex;
                const Vec3 wp = Add3(ro, Scale3(rd, t));
                best.worldPoint[0] = wp.x;
                best.worldPoint[1] = wp.y;
                best.worldPoint[2] = wp.z;
                for (int a = 0; a < 3; a++)
                {
                    best.localPoint[a] = w * sm.vertices[i0].position[a] +
                                         u * sm.vertices[i1].position[a] +
                                         v * sm.vertices[i2].position[a];
                    const float r0 = pc.refPositionsXYZ[(refBaseVertex + i0) * 3 + size_t(a)];
                    const float r1 = pc.refPositionsXYZ[(refBaseVertex + i1) * 3 + size_t(a)];
                    const float r2 = pc.refPositionsXYZ[(refBaseVertex + i2) * 3 + size_t(a)];
                    best.refPoint[a] = w * r0 + u * r1 + v * r2;
                }
            }
            refBaseVertex += sm.vertices.size();
        }
    }
    return best;
}

struct RefMeshBuildState
{
    std::vector<Vec3> refPts;
    std::unordered_map<WeldKey, uint32_t, WeldKeyHash> grid;
    std::vector<std::vector<uint32_t>> adj;
    size_t countAll = 0;
    Vec3 sumAll{};
};

void IngestRefSection(const std::vector<QrVertex> &verts, const std::vector<uint32_t> &indices,
                      const float center[3], RefMeshBuildState &state)
{
    std::vector<uint32_t> v2w(verts.size(), 0);
    for (size_t i = 0; i < verts.size(); i++)
    {
        const Vec3 p{ verts[i].position[0] + center[0], verts[i].position[1] + center[1],
                      verts[i].position[2] + center[2] };
        state.sumAll = Add3(state.sumAll, p);
        state.countAll++;
        v2w[i] = WeldRefPoint(p, 0.05f, state.refPts, state.grid);
    }
    if (state.adj.size() < state.refPts.size())
    {
        state.adj.resize(state.refPts.size());
    }
    for (size_t i = 0; i + 2 < indices.size(); i += 3)
    {
        const uint32_t i0 = indices[i];
        const uint32_t i1 = indices[i + 1];
        const uint32_t i2 = indices[i + 2];
        if (i0 >= v2w.size() || i1 >= v2w.size() || i2 >= v2w.size())
        {
            continue;
        }
        const uint32_t w0 = v2w[i0];
        const uint32_t w1 = v2w[i1];
        const uint32_t w2 = v2w[i2];
        state.adj[w0].push_back(w1);
        state.adj[w0].push_back(w2);
        state.adj[w1].push_back(w0);
        state.adj[w1].push_back(w2);
        state.adj[w2].push_back(w0);
        state.adj[w2].push_back(w1);
    }
}

std::vector<Vec3> CollectLocalRefPatch(const RefMeshBuildState &state, const Vec3 &hitRef)
{
    std::vector<Vec3> localPts;
    if (state.refPts.empty())
    {
        return localPts;
    }
    uint32_t seedW = 0;
    float bestD2 = 1e30f;
    for (size_t i = 0; i < state.refPts.size(); i++)
    {
        const Vec3 diff = Sub3(state.refPts[i], hitRef);
        const float d2 = Dot3(diff, diff);
        if (d2 < bestD2)
        {
            bestD2 = d2;
            seedW = uint32_t(i);
        }
    }
    const Vec3 seedPos = state.refPts[seedW];
    const float maxLocalR2 = 18.0f * 18.0f;
    std::vector<uint8_t> vis(state.refPts.size(), 0);
    std::vector<std::pair<uint32_t, int>> bfs{ { seedW, 0 } };
    vis[seedW] = 1;
    for (size_t head = 0; head < bfs.size(); head++)
    {
        const auto [cur, depth] = bfs[head];
        localPts.push_back(state.refPts[cur]);
        if (depth >= 4)
        {
            continue;
        }
        for (uint32_t nb : state.adj[cur])
        {
            if (!vis[nb] && Dot3(Sub3(state.refPts[nb], seedPos), Sub3(state.refPts[nb], seedPos)) <= maxLocalR2)
            {
                vis[nb] = 1;
                bfs.emplace_back(nb, depth + 1);
            }
        }
    }
    return localPts;
}

Vec3 EstimateCutOutwardNormal(const std::vector<Vec3> &localPts, const Vec3 &hitRef,
                              const Vec3 &wholeCenter)
{
    Vec3 outward = Sub3(hitRef, wholeCenter);
    if (!localPts.empty())
    {
        Vec3 distalSum{};
        size_t distalCount = 0;
        const Vec3 radialDir = Norm3(outward, { 0.0f, 1.0f, 0.0f });
        for (const Vec3 &p : localPts)
        {
            if (Dot3(Sub3(p, hitRef), radialDir) >= 0.5f)
            {
                distalSum = Add3(distalSum, p);
                distalCount++;
            }
        }
        if (distalCount > 0)
        {
            outward = Sub3(Scale3(distalSum, 1.0f / float(distalCount)), hitRef);
        }
    }
    return Norm3(outward, { 0.0f, 1.0f, 0.0f });
}

void ApplySlicePlaneBounds(const std::vector<Vec3> &localPts, const Vec3 &hitRef,
                           const Vec3 &unitN, EditorCutPlaneDef &outCut)
{
    float uArr[3] = {}, vArr[3] = {};
    ComputeCutBasisVectors(outCut.normal, uArr, vArr);
    const Vec3 axU{ uArr[0], uArr[1], uArr[2] };
    const Vec3 axV{ vArr[0], vArr[1], vArr[2] };

    float minU = 1e30f, maxU = -1e30f;
    float minV = 1e30f, maxV = -1e30f;
    bool anySlice = false;
    auto accumulateBounds = [&](bool requireSlab) {
        for (const Vec3 &p : localPts)
        {
            const Vec3 rel = Sub3(p, hitRef);
            if (requireSlab && std::fabs(Dot3(rel, unitN)) > 5.5f)
            {
                continue;
            }
            const float uVal = Dot3(rel, axU);
            const float vVal = Dot3(rel, axV);
            minU = std::min(minU, uVal);
            maxU = std::max(maxU, uVal);
            minV = std::min(minV, vVal);
            maxV = std::max(maxV, vVal);
            anySlice = true;
        }
    };
    accumulateBounds(true);
    if (!anySlice)
    {
        accumulateBounds(false);
    }

    if (anySlice)
    {
        const float midU = 0.5f * (minU + maxU);
        const float midV = 0.5f * (minV + maxV);
        const Vec3 centered = Add3(hitRef, Add3(Scale3(axU, midU), Scale3(axV, midV)));
        outCut.pos[0] = centered.x;
        outCut.pos[1] = centered.y;
        outCut.pos[2] = centered.z;
        outCut.halfSize[0] = std::clamp(0.5f * (maxU - minU) + 3.0f, 5.0f, 32.0f);
        outCut.halfSize[1] = std::clamp(0.5f * (maxV - minV) + 3.0f, 5.0f, 32.0f);
    }
    else
    {
        outCut.pos[0] = hitRef.x;
        outCut.pos[1] = hitRef.y;
        outCut.pos[2] = hitRef.z;
        outCut.halfSize[0] = 8.0f;
        outCut.halfSize[1] = 8.0f;
    }
}

bool EstimateBoundedCutAtHit(const EditorPreviewModel &model, int32_t refFrameIndex,
                             const EditorModelRayHit &hit, size_t nextCutIndex,
                             EditorCutPlaneDef &outCut)
{
    if (!hit.hit || model.frames.empty())
    {
        return false;
    }
    const size_t ri =
        std::clamp<size_t>(size_t(std::max(0, refFrameIndex)), 0, model.frames.size() - 1);
    const EditorPreviewModelFrame &rf = model.frames[ri];
    const Vec3 modelCenter{ rf.center[0], rf.center[1], rf.center[2] };
    const Vec3 hitRef{ hit.refPoint[0], hit.refPoint[1], hit.refPoint[2] };

    RefMeshBuildState state;
    if (model.hasMultiSections && !rf.sections.empty())
    {
        for (const auto &sec : rf.sections)
        {
            IngestRefSection(sec.vertices, sec.indices, rf.center, state);
        }
    }
    else
    {
        IngestRefSection(rf.vertices, rf.indices, rf.center, state);
    }

    const std::vector<Vec3> localPts = CollectLocalRefPatch(state, hitRef);
    const Vec3 wholeCenter =
        state.countAll > 0 ? Scale3(state.sumAll, 1.0f / float(state.countAll)) : modelCenter;
    outCut = MakeDefaultCutPlane(nextCutIndex, &rf);

    const Vec3 unitN = EstimateCutOutwardNormal(localPts, hitRef, wholeCenter);
    outCut.normal[0] = unitN.x;
    outCut.normal[1] = unitN.y;
    outCut.normal[2] = unitN.z;

    ApplySlicePlaneBounds(localPts, hitRef, unitN, outCut);
    outCut.depth = 16.0f;
    if (hit.pieceIndex > 0)
    {
        outCut.parentPiece = hit.pieceIndex;
    }
    SyncCutRotFromNormal(outCut);
    outCut.hasRot = true;
    return true;
}

EditorTexture BuildProceduralMeatCapTexture()
{
    EditorTexture tex;
    tex.name = "__qray_physics_meat_cap";
    tex.width = 64;
    tex.height = 64;
    tex.isExternal = true;
    tex.rgba.resize(64u * 64u * 4u);
    uint32_t seed = 0x51A7C0DEu;
    for (uint32_t y = 0; y < 64u; y++)
    {
        for (uint32_t x = 0; x < 64u; x++)
        {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            const float n = float(seed & 0xFFu) / 255.0f;
            const float ring = 0.5f + 0.5f * std::sin(float(x) * 0.35f + float(y) * 0.25f);
            const uint8_t r = uint8_t(std::clamp(95.0f + n * 58.0f + ring * 26.0f, 0.0f, 255.0f));
            const uint8_t g = uint8_t(std::clamp(14.0f + n * 16.0f + ring * 10.0f, 0.0f, 255.0f));
            const uint8_t b = uint8_t(std::clamp(16.0f + n * 14.0f + ring * 8.0f, 0.0f, 255.0f));
            const size_t idx = (size_t(y) * 64u + size_t(x)) * 4u;
            tex.rgba[idx + 0] = r;
            tex.rgba[idx + 1] = g;
            tex.rgba[idx + 2] = b;
            tex.rgba[idx + 3] = 255u;
        }
    }
    return tex;
}

EditorTexture BuildNeutralGreyClayTexture()
{
    EditorTexture tex;
    tex.name = "__qray_physics_grey_clay";
    tex.width = 16;
    tex.height = 16;
    tex.isExternal = true;
    tex.rgba.resize(16u * 16u * 4u);
    for (size_t i = 0; i < 16u * 16u; i++)
    {
        tex.rgba[i * 4u + 0] = 185u;
        tex.rgba[i * 4u + 1] = 185u;
        tex.rgba[i * 4u + 2] = 185u;
        tex.rgba[i * 4u + 3] = 255u;
    }
    return tex;
}
