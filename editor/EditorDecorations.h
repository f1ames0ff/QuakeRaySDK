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

#include <cstdint>
#include <string>
#include <string_view>
#include <vector>

#include "Scene.h"

struct EditorModelDecoration
{
    std::string name;
    std::string model;
    float origin[3] = {};
    float angles[3] = {}; // { pitch, yaw, roll } degrees in Quake R_RotateForEntity order
    float scale = 1.0f;
    int32_t skin = 0;
    int32_t frame = 0;
    bool animate = false;
    float fps = 0.0f; // <= 0 uses the model's native frame/group timing
    bool enabled = true;

    bool operator==(const EditorModelDecoration &) const = default;
};

struct EditorDecorationPoseRef
{
    const std::vector<QrVertex> *vertices = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
    const std::vector<EditorPreviewModelSection> *sections = nullptr;
    float center[3] = {};
    float radius = 16.0f;
    bool valid = false;
};

class EditorDecorationsDocument
{
public:
    bool Load(const std::string &path, std::string &error);
    bool LoadFromText(std::string text);

    bool Exists() const { return m_exists; }
    const std::string &Text() const { return m_text; }

    struct ReadResult
    {
        bool present = false;
        bool hasModels = false;
        std::vector<EditorModelDecoration> models;
    };

    ReadResult ReadLevel(const std::string &level) const;

    std::string WriteMerged(const std::string &level,
                            const std::vector<EditorModelDecoration> &models,
                            bool includeEmpty = false) const;

private:
    std::string m_text;
    bool m_exists = false;
};

std::string RenderEditorLevelModelsSection(const std::string &level,
                                           const std::vector<EditorModelDecoration> &models,
                                           bool includeEmpty = false);

float ClampEditorDecorationScale(float scale);

void BuildEditorDecorationRotation3x3(const float anglesDeg[3], float outRot[3][3]);
void ExtractEditorDecorationAnglesDeg3x3(const float rot[3][3], float outAnglesDeg[3]);
void RotateEditorDecorationAnglesAroundAxis(const float startAnglesDeg[3],
                                            const float unitAxis[3], float angleDegrees,
                                            float outAnglesDeg[3]);

void TransformEditorDecorationPoint(const EditorModelDecoration &dec, const float localPos[3],
                                    const float frameCenter[3], float outWorld[3]);
void TransformEditorDecorationNormal(const float rot[3][3], const float localNormal[3],
                                     float outNormal[3]);

bool EditorDecorationModelCanAnimate(const EditorPreviewModel &model, int32_t frameIndex);
std::string DescribeEditorDecorationNativeTiming(const EditorPreviewModel &model,
                                                 int32_t frameIndex);

EditorDecorationPoseRef ResolveEditorDecorationPose(const EditorModelDecoration &dec,
                                                    const EditorPreviewModel &model,
                                                    double timeSeconds, uint32_t instanceSeed,
                                                    bool forceStaticPose = false);

bool ComputeEditorDecorationBounds(const EditorModelDecoration &dec,
                                   const EditorPreviewModel &model, float outMin[3],
                                   float outMax[3], float &outModelSizeMeters);

int32_t PickEditorDecorationBounds(const std::vector<EditorModelDecoration> &decorations,
                                   const std::vector<EditorAliasInstance> &aliasInstances,
                                   const float rayOrigin[3], const float rayDir[3],
                                   float &outDistance);
