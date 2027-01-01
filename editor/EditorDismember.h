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

#include <array>
#include <cstdint>
#include <string>
#include <vector>

#include <qray/qray.h>

#include "Scene.h"

inline constexpr size_t kEditorMaxCutPlanes = 16;

enum class EditorCutKind : uint8_t
{
    Limb = 0,
    Weapon = 1,
    Torso = 2,
};

enum class EditorCutZone : uint8_t
{
    Auto = 0,
    Upper = 1,
    Lower = 2,
    FullOnly = 3,
};

enum class EditorDismemberTier : uint8_t
{
    Auto = 0,
    Normal = 1,
    Large = 2,
    NoGib = 3,
};

enum class EditorDismemberPreviewZone : uint8_t
{
    AllCuts = 0,
    Upper = 1,
    Lower = 2,
    Full = 3,
};

struct EditorCutPlaneDef
{
    std::string name = "limb_1";
    int32_t parentPiece = 0; // 0 = Body, 1..k = piece detached by cuts[k-1]
    EditorCutKind kind = EditorCutKind::Limb;
    EditorCutZone zone = EditorCutZone::Auto;
    float pos[3] = { 0.0f, 0.0f, 12.0f };
    float normal[3] = { 0.0f, 0.0f, 1.0f };
    float rotDeg[3] = { 0.0f, 0.0f, 0.0f };
    bool hasRot = false;
    float halfSize[2] = { 14.0f, 14.0f };
    float depth = 36.0f;

    bool operator==(const EditorCutPlaneDef &) const = default;
};

struct EditorDismemberPreset
{
    std::string modelName;
    uint64_t topologyHash = 0; // 0 = wildcard for modelName
    EditorDismemberTier tier = EditorDismemberTier::Auto;
    int32_t refFrame = 0;
    std::vector<EditorCutPlaneDef> cuts;

    bool operator==(const EditorDismemberPreset &) const = default;
};

// Reads and writes `qray.dismember.yaml` in the schema consumed by `Quake/qr_dismember_preset.c`.
class EditorDismemberDocument
{
public:
    bool Load(const std::string &path, std::string &error);
    bool LoadFromText(std::string text);

    bool Exists() const { return m_exists; }
    const std::string &Text() const { return m_text; }

    std::vector<EditorDismemberPreset> ReadAll() const;
    static std::string FormatPresetsYaml(const std::vector<EditorDismemberPreset> &presets);

private:
    std::string m_text;
    bool m_exists = false;
};

struct EditorSlicedSubMesh
{
    std::string materialName;
    bool alphaTested = false;
    std::vector<QrVertex> vertices;
    std::vector<uint32_t> indices;
};

struct EditorSlicedPiece
{
    int32_t pieceIndex = 0; // 0 = body, >0 = detached by cutIndex
    int32_t cutIndex = -1;
    std::vector<EditorSlicedSubMesh> subMeshes;
    std::vector<QrVertex> capVertices;
    std::vector<uint32_t> capIndices;
    std::vector<float> refPositionsXYZ; // parallel to flattened surface vertices for click-pick
    float explodeOffsetLocal[3] = {};
    float refCentroid[3] = {};
    float posedCentroidLocal[3] = {};
    float colliderComLocal[3] = {};
    float colliderHalfExtents[3] = {};
    float boundsMinLocal[3] = {};
    float boundsMaxLocal[3] = {};
    bool hasColliderBounds = false;
    std::vector<QrFloat3D> hullPointsLocal;
    std::vector<std::array<float, 6>> colliderWireEdgesLocal;
    bool colliderIsBoxFallback = false;
    uint32_t surfaceTriangleCount = 0;
    uint32_t capTriangleCount = 0;
};

struct EditorDismemberEvalResult
{
    std::vector<EditorSlicedPiece> pieces;
    std::vector<uint32_t> cutDetachedTris; // per preset cut index
    std::vector<std::vector<std::array<float, 6>>> cutSeamSegmentsLocal; // [x0,y0,z0,x1,y1,z1]
    std::vector<int32_t> cutEffectiveParentPiece; // per cut: sliced pieceIndex (or intended parent)
    std::vector<std::array<float, 3>> cutVisualOffsetLocal; // per cut: parent explodeOffsetLocal
};

struct EditorModelRayHit
{
    bool hit = false;
    int32_t pieceIndex = 0;
    float distance = 0.0f;
    float worldPoint[3] = {};
    float localPoint[3] = {};
    float refPoint[3] = {};
};

std::string NormalizeDismemberModelName(std::string_view raw);
void NormalizeCutNormal(float normal[3]);
void ComputeCutBasisVectors(const float normal[3], float outU[3], float outV[3]);
float WrapAngleDeg360(float deg);
void EulerXYZDegToBasis(const float rotDeg[3], float outU[3], float outV[3], float outN[3]);
void BasisToEulerXYZDeg(const float u[3], const float v[3], const float n[3],
                        float outRotDeg[3], const float *optRefRotDeg = nullptr);
void ComputeCutPlaneBasis(const EditorCutPlaneDef &cut, float outU[3], float outV[3],
                          float outN[3]);
void SyncCutNormalFromRot(EditorCutPlaneDef &cut);
void SyncCutRotFromNormal(EditorCutPlaneDef &cut);
void NormalToPitchYawDeg(const float normal[3], float &outPitchDeg, float &outYawDeg);
void PitchYawDegToNormal(float pitchDeg, float yawDeg, float outNormal[3]);
EditorCutPlaneDef MakeDefaultCutPlane(size_t index, const EditorPreviewModelFrame *refFrame);
void MirrorCutPlaneLeftRight(EditorCutPlaneDef &cut);

// Copies tier, clamped refFrame, and cuts onto target while keeping target identity intact.
void ApplyCopiedDismemberPreset(const EditorDismemberPreset &source, int32_t maxFrame,
                                EditorDismemberPreset &target);

// Copies cut plane geometry and orientation onto target while preserving target.name.
void ApplyCopiedCutPlane(const EditorCutPlaneDef &source, int32_t targetCutIndex,
                         EditorCutPlaneDef &target);

bool IsLikelyCharacterCatalogModel(const std::string &assetPath);
bool EvaluateDismemberPreview(const EditorPreviewModel &model, const EditorDismemberPreset &preset,
                              int32_t animFrameIndex, float explodeUnits,
                              EditorDismemberPreviewZone previewZone,
                              EditorDismemberEvalResult &outResult);

EditorModelRayHit RaycastDismemberPieces(const std::vector<EditorSlicedPiece> &pieces,
                                          const float worldCenter[3], float scale,
                                          const float rotation[3][3], const float rayOrigin[3],
                                          const float rayDir[3]);

bool EstimateBoundedCutAtHit(const EditorPreviewModel &model, int32_t refFrameIndex,
                             const EditorModelRayHit &hit, size_t nextCutIndex,
                             EditorCutPlaneDef &outCut);

EditorTexture BuildProceduralMeatCapTexture();
EditorTexture BuildNeutralGreyClayTexture();
