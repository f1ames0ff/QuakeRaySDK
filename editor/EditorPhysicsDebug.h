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
#include <functional>
#include <string>
#include <vector>

#include "EditorDecorations.h"
#include "EditorDismember.h"
#include "Scene.h"

struct ImDrawList;

struct EditorPhysicsSimPoseRef
{
    float offset[3] = {};
    float angles[3] = {}; // Euler XYZ in radians, matching EditorApp::PhysicsSimPiece
};

struct EditorPreviewModelColliderCache
{
    bool valid = false;
    float comLocal[3] = {};
    float halfExtents[3] = {};
    float boundsMinLocal[3] = {};
    float boundsMaxLocal[3] = {};
    std::vector<std::array<float, 6>> hullEdgesLocal;
    bool isBoxFallback = false;
};

struct EditorPreviewColliderPose
{
    const float *worldCenter = nullptr;
    const float (*rotation)[3] = nullptr;
    float scale = 1.0f;
};

struct EditorSlicedPieceOverlayPose
{
    const float *worldCenter = nullptr;
    const float (*rotation)[3] = nullptr;
    float scale = 1.0f;
    bool simActive = false;
    float simFloorZ = -24.0f;
    int32_t selectedCut = -1;
    bool highlightSelected = true;
};

// Pure-C++ 3D incremental convex hull wireframe with coplanar diagonal suppression and box fallback.
bool BuildEditorConvexHullWireframeFallback(const std::vector<QrFloat3D> &pointsLocal,
                                            const float halfExtents[3],
                                            std::vector<std::array<float, 6>> &outEdges,
                                            bool &outIsBoxFallback);

// Builds convex hull wireframe edges in local COM space using Jolt when linked, else C++ fallback.
bool BuildEditorConvexHullWireframe(const std::vector<QrFloat3D> &pointsLocal,
                                    const float halfExtents[3],
                                    std::vector<std::array<float, 6>> &outEdges,
                                    bool &outIsBoxFallback);

// Lazily builds and caches the real convex-hull / box-fallback wireframe for a sliced piece.
void EnsureSlicedPieceColliderWireframe(EditorSlicedPiece &piece);

// Lazily computes edge connectivity for ConvexHull colliders supplied with vertices only.
void EnsureColliderHullEdges(EditorCollisionCollider &collider);

// Builds a cached convex hull + OBB collider summary for a single preview model frame.
void BuildPreviewModelFrameCollider(const EditorPreviewModel &model, int32_t frameIndex,
                                    EditorPreviewModelColliderCache &outCache);

// Collects all active Jolt bodies (ragdolls, dynamic/frozen chunks, kinematic brushes, test boxes).
uint32_t CollectLiveJoltSceneColliders(std::vector<EditorCollisionCollider> &outColliders);

// Collects fallback AABB colliders for scene props and placed decorations not owned by host shells.
void CollectScenePropFallbackColliders(
    const EditorScene &scene, const std::vector<EditorModelDecoration> &decorations,
    const std::function<const EditorPreviewModel *(const std::string &)> &resolveDecorModel,
    std::vector<EditorCollisionCollider> &outColliders);

struct EditorWireStyle
{
    uint32_t color = 0u;
    float thickness = 1.5f;
};

void DrawEditorWireAabb(ImDrawList *drawList, const EditorCameraBasis &cam,
                        const float boundsMin[3], const float boundsMax[3], uint32_t color,
                        float thickness);

void DrawEditorWireObb(ImDrawList *drawList, const EditorCameraBasis &cam, const float center[3],
                       const float halfExtents[3], const float rotation[3][3], uint32_t color,
                       float thickness);

void DrawEditorWireSphere(ImDrawList *drawList, const EditorCameraBasis &cam, const float center[3],
                          float radius, const float rotation[3][3], uint32_t color,
                          float thickness);

void DrawEditorWireCapsule(ImDrawList *drawList, const EditorCameraBasis &cam,
                           const float center[3], float radius, float halfHeight,
                           const float rotation[3][3], EditorWireStyle style);

void DrawEditorCollisionCollider(ImDrawList *drawList, const EditorCameraBasis &cam,
                                 const EditorCollisionCollider &collider, float lineScale = 1.0f);

void DrawEditorSlicedPieceColliders(ImDrawList *drawList, const EditorCameraBasis &cam,
                                    const std::vector<EditorSlicedPiece> &pieces,
                                    const std::vector<EditorPhysicsSimPoseRef> &simPoses,
                                    const std::vector<EditorCutPlaneDef> &cuts,
                                    const EditorSlicedPieceOverlayPose &pose);

void DrawEditorPreviewModelCollider(ImDrawList *drawList, const EditorCameraBasis &cam,
                                    const EditorPreviewModelColliderCache &cache,
                                    const EditorPreviewColliderPose &pose);
