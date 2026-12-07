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

#include "EditorApp.h"
#include "EditorDecorations.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorLightSelection.h"
#include "EditorViewport.h"

#include <imgui.h>

#include <algorithm>
#include <array>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <filesystem>
#include <string>
#include <string_view>
#include <system_error>
#include <vector>

namespace
{

constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;
constexpr float kRadToDeg = 180.0f / kPi;
constexpr uint8_t kDecorationGizmoArcMask = 0b111u;

bool s_browseTargetsSelectedModel = false;

std::string DecLower(std::string_view text)
{
    std::string out(text);
    for (char &c : out)
    {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool DecContainsIgnoreCase(std::string_view haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }
    return DecLower(haystack).find(DecLower(needle)) != std::string::npos;
}

std::string DecBasename(std::string_view path)
{
    const size_t slash = path.find_last_of("/\\");
    return slash == std::string_view::npos ? std::string(path) : std::string(path.substr(slash + 1u));
}

bool IsSupportedModelFile(const std::filesystem::path &path)
{
    const std::string ext = DecLower(path.extension().string());
    if (ext == ".mdl")
    {
        return true;
    }
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter())
    {
        for (const std::string &extra : adapter->extraModelExtensions)
        {
            if (DecLower(extra) == ext)
            {
                return true;
            }
        }
    }
    return false;
}

std::string UniqueDecorationName(const std::vector<EditorModelDecoration> &list,
                                 const std::string &modelPath)
{
    std::string stem = std::filesystem::path(modelPath).stem().string();
    if (stem.empty())
    {
        stem = "model";
    }
    for (int idx = 1; idx < 10000; idx++)
    {
        const std::string candidate = stem + "_" + std::to_string(idx);
        const bool exists = std::any_of(list.begin(), list.end(),
                                        [&candidate](const EditorModelDecoration &dec) {
                                            return dec.name == candidate;
                                        });
        if (!exists)
        {
            return candidate;
        }
    }
    return stem;
}

EditorGizmoBasis BuildDecorationGizmoBasis(const EditorModelDecoration &dec)
{
    EditorGizmoBasis basis;
    std::copy_n(dec.origin, 3, basis.origin);
    return basis;
}

void RotateVecAroundUnitAxis(const float axis[3], const float vec[3], float degrees, float out[3])
{
    const float rad = degrees * kDegToRad;
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const float dot = axis[0] * vec[0] + axis[1] * vec[1] + axis[2] * vec[2];
    const float cross[3] = {
        axis[1] * vec[2] - axis[2] * vec[1],
        axis[2] * vec[0] - axis[0] * vec[2],
        axis[0] * vec[1] - axis[1] * vec[0],
    };

    float res[3] = {};
    for (int i = 0; i < 3; i++)
    {
        res[i] = vec[i] * cs + cross[i] * sn + axis[i] * dot * (1.0f - cs);
    }
    std::copy_n(res, 3, out);
}

void RotateVecBetweenEulerAngles(const float oldAngles[3], const float newAngles[3],
                                 const float inVec[3], float outVec[3])
{
    float oldRot[3][3] = {};
    float newRot[3][3] = {};
    BuildEditorDecorationRotation3x3(oldAngles, oldRot);
    BuildEditorDecorationRotation3x3(newAngles, newRot);

    const float local[3] = {
        oldRot[0][0] * inVec[0] + oldRot[1][0] * inVec[1] + oldRot[2][0] * inVec[2],
        oldRot[0][1] * inVec[0] + oldRot[1][1] * inVec[1] + oldRot[2][1] * inVec[2],
        oldRot[0][2] * inVec[0] + oldRot[1][2] * inVec[1] + oldRot[2][2] * inVec[2],
    };
    const float world[3] = {
        newRot[0][0] * local[0] + newRot[0][1] * local[1] + newRot[0][2] * local[2],
        newRot[1][0] * local[0] + newRot[1][1] * local[1] + newRot[1][2] * local[2],
        newRot[2][0] * local[0] + newRot[2][1] * local[1] + newRot[2][2] * local[2],
    };
    std::copy_n(world, 3, outVec);
}

void DrawWireAabbBox(ImDrawList *draw, const EditorCameraBasis &cam, const float bmin[3],
                     const float bmax[3], ImU32 color, float thickness)
{
    const float corners[8][3] = {
        { bmin[0], bmin[1], bmin[2] }, { bmax[0], bmin[1], bmin[2] },
        { bmax[0], bmax[1], bmin[2] }, { bmin[0], bmax[1], bmin[2] },
        { bmin[0], bmin[1], bmax[2] }, { bmax[0], bmin[1], bmax[2] },
        { bmax[0], bmax[1], bmax[2] }, { bmin[0], bmax[1], bmax[2] },
    };
    static constexpr int kEdges[12][2] = {
        { 0, 1 }, { 1, 2 }, { 2, 3 }, { 3, 0 },
        { 4, 5 }, { 5, 6 }, { 6, 7 }, { 7, 4 },
        { 0, 4 }, { 1, 5 }, { 2, 6 }, { 3, 7 },
    };

    ImVec2 pts[8] = {};
    bool valid[8] = {};
    for (int i = 0; i < 8; i++)
    {
        valid[i] = ProjectEditorGizmoWorldPoint(cam, corners[i], pts[i].x, pts[i].y);
    }
    for (const auto &e : kEdges)
    {
        if (valid[e[0]] && valid[e[1]])
        {
            draw->AddLine(pts[e[0]], pts[e[1]], color, thickness);
        }
    }
}

void DrawDecorationPlacementPrompt(ImDrawList *draw, std::string_view modelPath, uint32_t width)
{
    const float scale = EditorGuiScale();
    const std::string text =
        "Click a surface to place: " + DecBasename(modelPath) + "  (Esc cancels)";
    const ImVec2 sz = ImGui::CalcTextSize(text.c_str());
    const float px = 0.5f * float(width) - sz.x * 0.5f;
    const float py = 36.0f * scale;
    draw->AddRectFilled(ImVec2(px - 10.0f * scale, py - 5.0f * scale),
                        ImVec2(px + sz.x + 10.0f * scale, py + sz.y + 5.0f * scale),
                        IM_COL32(20, 24, 30, 210), 4.0f * scale);
    draw->AddText(ImVec2(px, py), IM_COL32(255, 220, 110, 255), text.c_str());
}

struct ModelDirEntry
{
    std::string name;
    std::string fullPath;
    bool isDir = false;
};

std::vector<ModelDirEntry> ListModelDirectory(const std::string &dir)
{
    std::vector<ModelDirEntry> entries;
    std::error_code ec;
    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
    {
        return entries;
    }

    for (const std::filesystem::directory_entry &e : std::filesystem::directory_iterator(dir, ec))
    {
        const bool isDir = e.is_directory(ec);
        const bool isFile = !isDir && e.is_regular_file(ec) && IsSupportedModelFile(e.path());
        if (!isDir && !isFile)
        {
            continue;
        }
        entries.push_back(ModelDirEntry{
            e.path().filename().string(),
            e.path().lexically_normal().string(),
            isDir,
        });
    }

    std::sort(entries.begin(), entries.end(), [](const ModelDirEntry &a, const ModelDirEntry &b) {
        if (a.isDir != b.isDir)
        {
            return a.isDir;
        }
        return DecLower(a.name) < DecLower(b.name);
    });
    return entries;
}

void SetModelBrowseDir(std::string &dir, char *buf, size_t bufSize, const std::string &target)
{
    std::error_code ec;
    const std::filesystem::path absPath = std::filesystem::absolute(target, ec).lexically_normal();
    dir = ec ? target : absPath.string();
    std::snprintf(buf, bufSize, "%s", dir.c_str());
}

std::string ImportExternalModelIntoMod(const std::string &srcFile, const std::string &gamePath,
                                       const std::string &scenePath, bool &outCopied)
{
    outCopied = false;
    std::error_code ec;
    const std::filesystem::path srcAbs = std::filesystem::weakly_canonical(srcFile, ec);
    if (srcFile.empty() || !std::filesystem::is_regular_file(srcAbs, ec))
    {
        return {};
    }

    std::filesystem::path modRoot;
    if (!gamePath.empty() && std::filesystem::is_directory(gamePath, ec))
    {
        modRoot = std::filesystem::weakly_canonical(gamePath, ec);
    }
    else if (!scenePath.empty())
    {
        const std::filesystem::path sceneParent = std::filesystem::path(scenePath).parent_path();
        if (!sceneParent.empty() && std::filesystem::is_directory(sceneParent, ec))
        {
            modRoot = std::filesystem::weakly_canonical(sceneParent, ec);
            if (DecLower(modRoot.filename().string()) == "maps")
            {
                modRoot = modRoot.parent_path();
            }
        }
    }

    if (!modRoot.empty())
    {
        const std::filesystem::path rel = srcAbs.lexically_relative(modRoot);
        const std::string relStr = NormalizeEditorAssetPath(rel.string());
        if (!relStr.empty() && relStr.rfind("..", 0) != 0 && rel.is_relative() &&
            relStr.find('/') != std::string::npos)
        {
            return relStr;
        }

        const std::string ext = DecLower(srcAbs.extension().string());
        const char *targetSubdir = (ext == ".mdl") ? "progs" : "models";
        const std::filesystem::path dstDir = modRoot / targetSubdir;
        std::filesystem::create_directories(dstDir, ec);
        const std::filesystem::path dstPath = dstDir / srcAbs.filename();

        if (!std::filesystem::exists(dstPath, ec) ||
            !std::filesystem::equivalent(srcAbs, dstPath, ec))
        {
            std::filesystem::copy_file(srcAbs, dstPath,
                                       std::filesystem::copy_options::overwrite_existing, ec);
            if (!ec)
            {
                outCopied = true;
            }
        }
        return NormalizeEditorAssetPath(std::string(targetSubdir) + "/" +
                                        srcAbs.filename().string());
    }

    return NormalizeEditorAssetPath(srcAbs.string());
}

void ApplyStaticModelDecorationPose(EditorModelDecoration &dec, const EditorPreviewModel *model,
                                    const std::vector<std::string> &lightModels, bool canAutoAnimate)
{
    dec.fps = 0.0f;
    if (canAutoAnimate && model != nullptr &&
        EditorModelPathMatchesLightModelList(dec.model, lightModels) &&
        EditorDecorationModelCanAnimate(*model, dec.frame))
    {
        dec.animate = true;
    }
}

void RotateLightVectorIfValid(EditorLight &light, const float axis[3], float deltaDeg)
{
    if (!light.spot)
    {
        return;
    }
    RotateVecAroundUnitAxis(axis, light.direction, deltaDeg, light.direction);
}

void RotateLightVectorEuler(EditorLight &light, const float oldAngles[3], const float newAngles[3])
{
    if (!light.spot)
    {
        return;
    }
    RotateVecBetweenEulerAngles(oldAngles, newAngles, light.direction, light.direction);
}

const EditorModelDecoration *BaselineDecorationAt(
    int32_t index, const std::vector<EditorModelDecoration> &live,
    const std::vector<EditorModelDecoration> &baseline)
{
    if (index < 0 || size_t(index) >= live.size() || live.size() != baseline.size())
    {
        return nullptr;
    }
    return &baseline[size_t(index)];
}

} // namespace

const EditorAliasInstance *EditorApp::FindAliasInstanceForDecoration(int32_t decIdx) const
{
    if (decIdx < 0 || size_t(decIdx) >= m_runtime.decorations.size())
    {
        return nullptr;
    }
    for (const EditorAliasInstance &inst : m_scene.aliasInstances)
    {
        if (inst.isDecoration && inst.decorationIndex == decIdx)
        {
            return &inst;
        }
    }
    return nullptr;
}

int32_t EditorApp::FindAttachedLightIndexForDecoration(int32_t decIdx) const
{
    const EditorAliasInstance *inst = FindAliasInstanceForDecoration(decIdx);
    if (inst == nullptr)
    {
        return -1;
    }
    for (size_t i = 0; i < m_scene.lights.size(); i++)
    {
        const EditorLight &l = m_scene.lights[i];
        if (l.emitterUniqueID == 0u && EditorMapLightMatchesAliasInstance(l, *inst))
        {
            return int32_t(i);
        }
    }
    return -1;
}

void EditorApp::TransformAttachedLightForDecoration(int32_t lightIdx, const float oldOrigin[3],
                                                    const float newOrigin[3],
                                                    const float *rotAxis, float deltaDeg,
                                                    float scaleRatio)
{
    if (lightIdx < 0 || size_t(lightIdx) >= m_scene.lights.size())
    {
        return;
    }
    EditorLight &light = m_scene.lights[size_t(lightIdx)];
    if (light.emitterUniqueID != 0u)
    {
        return;
    }

    const float off[3] = {
        light.hasOffset ? light.offset[0] : 0.0f,
        light.hasOffset ? light.offset[1] : 0.0f,
        light.hasOffset ? light.offset[2] : 0.0f,
    };
    float rel[3] = {
        light.position[0] + off[0] - oldOrigin[0],
        light.position[1] + off[1] - oldOrigin[1],
        light.position[2] + off[2] - oldOrigin[2],
    };

    if (std::isfinite(scaleRatio) && scaleRatio > 1.0e-4f && std::fabs(scaleRatio - 1.0f) > 1.0e-4f)
    {
        rel[0] *= scaleRatio;
        rel[1] *= scaleRatio;
        rel[2] *= scaleRatio;
    }
    if (rotAxis != nullptr && std::fabs(deltaDeg) > 1.0e-5f)
    {
        RotateVecAroundUnitAxis(rotAxis, rel, deltaDeg, rel);
        RotateLightVectorIfValid(light, rotAxis, deltaDeg);
    }

    for (int axis = 0; axis < 3; axis++)
    {
        light.position[axis] = newOrigin[axis] + rel[axis] - off[axis];
    }
    light.cluster = ResolveEditorLightCluster(m_scene, light.position);
    if (light.cluster == 0u || light.cluster == QR_CLUSTER_LIGHT_NO_CLUSTER)
    {
        light.cluster = ResolveEditorLightCluster(m_scene, newOrigin);
    }
    m_levelTouched = true;
    m_sessionDirty = true;
}

bool EditorApp::AddDecorationModel(const std::string &modelPath, const float origin[3],
                                     const float angles[3])
{
    const std::string norm = NormalizeEditorAssetPath(modelPath);
    if (norm.empty())
    {
        return false;
    }

    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    std::string loadError;
    const EditorPreviewModel *model =
        m_runtime.GetOrLoadDecorationModel(norm, m_assets, pal, &loadError);
    if (model == nullptr)
    {
        Notify(loadError.empty() ? ("Cannot load model " + norm) : loadError);
        PrintMessage(("models: " + loadError).c_str(), this);
        return false;
    }

    EditorModelDecoration dec;
    dec.name = UniqueDecorationName(m_runtime.decorations, norm);
    dec.model = norm;
    std::copy_n(origin, 3, dec.origin);
    std::copy_n(angles, 3, dec.angles);
    dec.scale = 1.0f;
    dec.skin = 0;
    dec.frame = 0;
    dec.enabled = true;
    ApplyStaticModelDecorationPose(dec, model, ActiveLightModels(), true);

    m_runtime.decorations.push_back(std::move(dec));
    m_selectedDecoration = int32_t(m_runtime.decorations.size()) - 1;
    MarkDecorationsEdited(true);
    PrintMessage(("models: added " + norm + " (animate=" +
                  (m_runtime.decorations.back().animate ? "true" : "false") + ")")
                     .c_str(),
                 this);
    return true;
}

void EditorApp::DuplicateSelectedDecoration()
{
    if (m_selectedDecoration < 0 || size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return;
    }
    EditorModelDecoration copy = m_runtime.decorations[size_t(m_selectedDecoration)];
    copy.name = UniqueDecorationName(m_runtime.decorations, copy.model);
    copy.origin[0] += 16.0f;
    m_runtime.decorations.push_back(std::move(copy));
    m_selectedDecoration = int32_t(m_runtime.decorations.size()) - 1;
    MarkDecorationsEdited(true);
    Notify("Duplicated placed model");
}

void EditorApp::CopySelectedDecoration()
{
    if (m_selectedDecoration < 0 || size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return;
    }
    m_decorClipboard = m_runtime.decorations[size_t(m_selectedDecoration)];
    m_hasDecorClipboard = true;
    Notify("Copied model decoration");
}

void EditorApp::PasteCopiedDecoration()
{
    if (!m_hasDecorClipboard)
    {
        return;
    }
    EditorModelDecoration copy = m_decorClipboard;
    copy.name = UniqueDecorationName(m_runtime.decorations, copy.model);
    if (m_hasPickPoint)
    {
        std::copy_n(m_pickPoint, 3, copy.origin);
    }
    else
    {
        copy.origin[0] += 16.0f;
    }
    m_runtime.decorations.push_back(std::move(copy));
    m_selectedDecoration = int32_t(m_runtime.decorations.size()) - 1;
    MarkDecorationsEdited(true);
    Notify("Pasted model decoration");
}

void EditorApp::RemoveSelectedDecoration()
{
    if (m_selectedDecoration < 0 || size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return;
    }
    if (m_decorGizmoDragging)
    {
        FinishDecorationGizmoDrag(false);
    }
    if (m_decorGrabDragging)
    {
        FinishDecorationGrab(false);
    }
    const int32_t removedIdx = m_selectedDecoration;
    m_runtime.decorations.erase(m_runtime.decorations.begin() + removedIdx);
    if (m_runtime.decorations.empty())
    {
        m_selectedDecoration = -1;
    }
    else
    {
        m_selectedDecoration = std::min(removedIdx, int32_t(m_runtime.decorations.size()) - 1);
    }
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    MarkDecorationsEdited(true);
}

void EditorApp::FocusSelectedDecoration()
{
    if (m_selectedDecoration < 0 || size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return;
    }
    const EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];
    m_cameraPosition[0] = dec.origin[0] - 96.0f;
    m_cameraPosition[1] = dec.origin[1] - 96.0f;
    m_cameraPosition[2] = dec.origin[2] + 64.0f;

    const float dx = dec.origin[0] - m_cameraPosition[0];
    const float dy = dec.origin[1] - m_cameraPosition[1];
    const float dz = dec.origin[2] - m_cameraPosition[2];
    const float horiz = std::hypot(dx, dy);
    if (horiz > 1.0e-4f || std::fabs(dz) > 1.0e-4f)
    {
        m_cameraYaw = std::atan2(dy, dx);
        m_cameraPitch = std::clamp(std::atan2(dz, std::max(horiz, 1.0e-4f)), -1.45f, 1.45f);
    }
}

void EditorApp::UpdateDecorationGizmoHover()
{
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;

    if (m_editorMode != EditorMode::Decorations)
    {
        return;
    }

    if (m_decorGizmoDragging)
    {
        m_hoverDecorGizmoPart =
            m_decorGizmoRotating ? EditorGizmoPart::Arc : EditorGizmoPart::Axis;
        m_hoverDecorGizmoAxis = m_decorGizmoAxis;
        return;
    }
    if (m_decorGrabDragging)
    {
        m_hoverDecorGizmoPart = EditorGizmoPart::Center;
        m_hoverDecorGizmoAxis = -1;
        return;
    }

    if (m_showPanel && m_ui.WantsMouse())
    {
        return;
    }

    if (m_showPanel && m_selectedDecoration >= 0 &&
        size_t(m_selectedDecoration) < m_runtime.decorations.size())
    {
        const EditorGizmoBasis basis =
            BuildDecorationGizmoBasis(m_runtime.decorations[size_t(m_selectedDecoration)]);
        const EditorGizmoHit hit = HitTestEditorGizmo(CameraBasis(), basis, kDecorationGizmoArcMask,
                                                      m_ui.MouseX(), m_ui.MouseY());
        m_hoverDecorGizmoPart = hit.part;
        m_hoverDecorGizmoAxis = hit.axis;
    }

    if (m_hoverDecorGizmoPart == EditorGizmoPart::None)
    {
        float dir[3] = {};
        if (CursorDirection(dir))
        {
            float dist = 0.0f;
            m_hoverDecoration = PickEditorDecorationBounds(
                m_runtime.decorations, m_scene.aliasInstances, m_cameraPosition, dir, dist);
        }
    }
}

bool EditorApp::BeginDecorationGizmoDrag(float cursorX, float cursorY)
{
    if (m_editorMode != EditorMode::Decorations || m_selectedDecoration < 0 ||
        size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return false;
    }

    const EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];
    const EditorGizmoBasis basis = BuildDecorationGizmoBasis(dec);
    const EditorGizmoHit hit =
        HitTestEditorGizmo(CameraBasis(), basis, kDecorationGizmoArcMask, cursorX, cursorY);

    if (hit.part == EditorGizmoPart::None || hit.part == EditorGizmoPart::Center)
    {
        return false;
    }

    m_decorGizmoDragging = true;
    m_decorGizmoRotating = (hit.part == EditorGizmoPart::Arc);
    m_decorGizmoAxis = hit.axis;
    m_decorGizmoStart[0] = cursorX;
    m_decorGizmoStart[1] = cursorY;
    std::copy_n(basis.axes[hit.axis], 3, m_decorGizmoAxisVector);
    std::copy_n(dec.origin, 3, m_decorGizmoOriginStart);
    std::copy_n(dec.angles, 3, m_decorGizmoAnglesStart);

    if (m_decorGizmoRotating)
    {
        std::copy_n(hit.arcTangent, 2, m_decorGizmoDir);
        m_decorGizmoPixelsPerUnit = 1.0f;
    }
    else
    {
        std::copy_n(hit.dir, 2, m_decorGizmoDir);
        m_decorGizmoPixelsPerUnit = hit.pixelsPerUnit;
    }

    m_decorGizmoAttachedLightIndex = FindAttachedLightIndexForDecoration(m_selectedDecoration);
    if (m_decorGizmoAttachedLightIndex >= 0 &&
        size_t(m_decorGizmoAttachedLightIndex) < m_scene.lights.size())
    {
        const EditorLight &l = m_scene.lights[size_t(m_decorGizmoAttachedLightIndex)];
        std::copy_n(l.position, 3, m_decorGizmoLightStartPos);
        std::copy_n(l.direction, 3, m_decorGizmoLightStartDir);
    }

    m_runtime.liveDynamicDecorationIndex = m_selectedDecoration;
    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                             &m_baseMaterialsDocument);
    if (m_instance != nullptr)
    {
        UploadStaticGeometry();
    }
    return true;
}

void EditorApp::UpdateDecorationGizmoDrag(float cursorX, float cursorY)
{
    if (!m_decorGizmoDragging || m_selectedDecoration < 0 ||
        size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return;
    }

    EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];

    if (m_decorGizmoRotating)
    {
        const float dx = cursorX - m_decorGizmoStart[0];
        const float dy = cursorY - m_decorGizmoStart[1];
        const float alongTangent = dx * m_decorGizmoDir[0] + dy * m_decorGizmoDir[1];
        const float deltaDeg = std::round(alongTangent * 0.6f);
        RotateEditorDecorationAnglesAroundAxis(m_decorGizmoAnglesStart, m_decorGizmoAxisVector,
                                               deltaDeg, dec.angles);

        if (m_decorGizmoAttachedLightIndex >= 0 &&
            size_t(m_decorGizmoAttachedLightIndex) < m_scene.lights.size())
        {
            EditorLight &light = m_scene.lights[size_t(m_decorGizmoAttachedLightIndex)];
            std::copy_n(m_decorGizmoLightStartPos, 3, light.position);
            std::copy_n(m_decorGizmoLightStartDir, 3, light.direction);
            TransformAttachedLightForDecoration(m_decorGizmoAttachedLightIndex,
                                                m_decorGizmoOriginStart, m_decorGizmoOriginStart,
                                                m_decorGizmoAxisVector, deltaDeg, 1.0f);
        }
        return;
    }

    if (m_decorGizmoPixelsPerUnit <= 0.0f)
    {
        return;
    }

    const float travelled = (cursorX - m_decorGizmoStart[0]) * m_decorGizmoDir[0] +
                            (cursorY - m_decorGizmoStart[1]) * m_decorGizmoDir[1];
    const float delta = std::round(travelled / m_decorGizmoPixelsPerUnit);
    for (int axis = 0; axis < 3; axis++)
    {
        dec.origin[axis] = m_decorGizmoOriginStart[axis] + delta * m_decorGizmoAxisVector[axis];
    }

    if (m_decorGizmoAttachedLightIndex >= 0 &&
        size_t(m_decorGizmoAttachedLightIndex) < m_scene.lights.size())
    {
        EditorLight &light = m_scene.lights[size_t(m_decorGizmoAttachedLightIndex)];
        std::copy_n(m_decorGizmoLightStartPos, 3, light.position);
        TransformAttachedLightForDecoration(m_decorGizmoAttachedLightIndex, m_decorGizmoOriginStart,
                                            dec.origin, nullptr, 0.0f, 1.0f);
    }
}

void EditorApp::FinishDecorationGizmoDrag(bool kept)
{
    if (!m_decorGizmoDragging)
    {
        return;
    }
    m_decorGizmoDragging = false;
    m_runtime.liveDynamicDecorationIndex = -1;

    if (!kept && m_selectedDecoration >= 0 &&
        size_t(m_selectedDecoration) < m_runtime.decorations.size())
    {
        EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];
        std::copy_n(m_decorGizmoOriginStart, 3, dec.origin);
        std::copy_n(m_decorGizmoAnglesStart, 3, dec.angles);
        if (m_decorGizmoAttachedLightIndex >= 0 &&
            size_t(m_decorGizmoAttachedLightIndex) < m_scene.lights.size())
        {
            EditorLight &light = m_scene.lights[size_t(m_decorGizmoAttachedLightIndex)];
            std::copy_n(m_decorGizmoLightStartPos, 3, light.position);
            std::copy_n(m_decorGizmoLightStartDir, 3, light.direction);
            light.cluster = ResolveEditorLightCluster(m_scene, light.position);
        }
        Notify("Cancelled model move/rotate");
        const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
        m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                                 &m_baseMaterialsDocument);
        m_decorationsChanged = true;
    }
    else if (kept)
    {
        MarkDecorationsEdited(true);
    }

    m_decorGizmoAttachedLightIndex = -1;
}

bool EditorApp::BeginDecorationGrab()
{
    if (m_editorMode != EditorMode::Decorations || m_selectedDecoration < 0 ||
        size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        return false;
    }

    const EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];
    float sx = 0.0f;
    float sy = 0.0f;
    if (!ProjectPoint(dec.origin, sx, sy) ||
        std::hypot(m_ui.MouseX() - sx, m_ui.MouseY() - sy) > kEditorGizmoCenterGrabPixels)
    {
        return false;
    }

    m_decorGrabDragging = true;
    m_decorGrabMoved = false;
    m_decorGrabIndex = m_selectedDecoration;
    m_decorGrabStart[0] = m_ui.MouseX();
    m_decorGrabStart[1] = m_ui.MouseY();
    std::copy_n(dec.origin, 3, m_decorGrabOriginStart);

    m_decorGrabAttachedLightIndex = FindAttachedLightIndexForDecoration(m_selectedDecoration);
    if (m_decorGrabAttachedLightIndex >= 0 &&
        size_t(m_decorGrabAttachedLightIndex) < m_scene.lights.size())
    {
        std::copy_n(m_scene.lights[size_t(m_decorGrabAttachedLightIndex)].position, 3,
                    m_decorGrabLightStartPos);
    }

    m_runtime.liveDynamicDecorationIndex = m_selectedDecoration;
    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                             &m_baseMaterialsDocument);
    if (m_instance != nullptr)
    {
        UploadStaticGeometry();
    }
    return true;
}

void EditorApp::UpdateDecorationGrab()
{
    if (!m_decorGrabDragging || m_decorGrabIndex < 0 ||
        size_t(m_decorGrabIndex) >= m_runtime.decorations.size())
    {
        return;
    }

    if (!m_looking)
    {
        const float travel = std::abs(m_ui.MouseX() - m_decorGrabStart[0]) +
                             std::abs(m_ui.MouseY() - m_decorGrabStart[1]);
        if (travel < kEditorGizmoClickPixels)
        {
            return;
        }
    }

    float dir[3] = {};
    if (!CursorDirection(dir))
    {
        return;
    }

    m_decorGrabMoved = true;
    const EditorFacePick facePick = PickSceneFace(m_scene, m_cameraPosition, dir, &m_materials);
    const float dist = (facePick.surface >= 0) ? facePick.distance : 128.0f;

    EditorModelDecoration &dec = m_runtime.decorations[size_t(m_decorGrabIndex)];
    for (int axis = 0; axis < 3; axis++)
    {
        dec.origin[axis] = m_cameraPosition[axis] + dir[axis] * dist;
    }

    if (m_decorGrabAttachedLightIndex >= 0 &&
        size_t(m_decorGrabAttachedLightIndex) < m_scene.lights.size())
    {
        EditorLight &light = m_scene.lights[size_t(m_decorGrabAttachedLightIndex)];
        std::copy_n(m_decorGrabLightStartPos, 3, light.position);
        TransformAttachedLightForDecoration(m_decorGrabAttachedLightIndex, m_decorGrabOriginStart,
                                            dec.origin, nullptr, 0.0f, 1.0f);
    }
}

void EditorApp::FinishDecorationGrab(bool kept)
{
    if (!m_decorGrabDragging)
    {
        return;
    }
    const bool moved = m_decorGrabMoved;
    const int32_t idx = m_decorGrabIndex;
    m_decorGrabDragging = false;
    m_decorGrabMoved = false;
    m_decorGrabIndex = -1;
    m_runtime.liveDynamicDecorationIndex = -1;

    if (!kept && idx >= 0 && size_t(idx) < m_runtime.decorations.size())
    {
        std::copy_n(m_decorGrabOriginStart, 3, m_runtime.decorations[size_t(idx)].origin);
        if (m_decorGrabAttachedLightIndex >= 0 &&
            size_t(m_decorGrabAttachedLightIndex) < m_scene.lights.size())
        {
            EditorLight &light = m_scene.lights[size_t(m_decorGrabAttachedLightIndex)];
            std::copy_n(m_decorGrabLightStartPos, 3, light.position);
            light.cluster = ResolveEditorLightCluster(m_scene, light.position);
        }
    }
    else if (kept && moved)
    {
        MarkDecorationsEdited(true);
        m_decorGrabAttachedLightIndex = -1;
        return;
    }

    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                             &m_baseMaterialsDocument);
    m_decorationsChanged = true;
    m_decorGrabAttachedLightIndex = -1;
}

void EditorApp::HandleDecorationsModePick(const EditorFacePick &facePick, const float direction[3])
{
    if (m_decorPlacing)
    {
        const bool hit = facePick.surface >= 0 && size_t(facePick.surface) < m_scene.surfaces.size();
        const float dist = hit ? std::max(8.0f, facePick.distance) : 128.0f;
        float normal[3] = { 0.0f, 0.0f, 1.0f };
        if (hit)
        {
            const EditorSurface &surf = m_scene.surfaces[size_t(facePick.surface)];
            if (facePick.face >= 0 && size_t(facePick.face) < surf.faces.size())
            {
                std::copy_n(surf.faces[size_t(facePick.face)].normal, 3, normal);
            }
        }
        const float origin[3] = {
            m_cameraPosition[0] + direction[0] * dist + normal[0] * m_decorPlaceNormalOffset,
            m_cameraPosition[1] + direction[1] * dist + normal[1] * m_decorPlaceNormalOffset,
            m_cameraPosition[2] + direction[2] * dist + normal[2] * m_decorPlaceNormalOffset,
        };
        float angles[3] = { 0.0f, 0.0f, 0.0f };
        if (m_decorPlaceAlignToNormal && hit && std::hypot(normal[0], normal[1]) > 0.25f)
        {
            angles[1] = std::atan2(normal[1], normal[0]) * kRadToDeg;
        }
        if (m_decorCatalogSelected >= 0 && size_t(m_decorCatalogSelected) < m_modelCatalog.size())
        {
            AddDecorationModel(m_modelCatalog[size_t(m_decorCatalogSelected)].path, origin, angles);
        }
        m_decorPlacing = false;
        SetCursorMode(true);
        return;
    }

    int32_t pickedIdx = -1;
    float bestDist = (facePick.surface >= 0) ? facePick.distance : 1.0e30f;

    if (facePick.surface >= 0 && size_t(facePick.surface) < m_scene.surfaces.size())
    {
        const EditorSurface &surf = m_scene.surfaces[size_t(facePick.surface)];
        if (facePick.face >= 0 && size_t(facePick.face) < surf.faces.size())
        {
            const uint32_t aliasId = surf.faces[size_t(facePick.face)].aliasInstanceId;
            if (aliasId != 0u)
            {
                for (const EditorAliasInstance &inst : m_scene.aliasInstances)
                {
                    if (inst.aliasInstanceId == aliasId && inst.isDecoration)
                    {
                        pickedIdx = inst.decorationIndex;
                        break;
                    }
                }
            }
        }
    }

    float aabbDist = 0.0f;
    const int32_t aabbIdx = PickEditorDecorationBounds(
        m_runtime.decorations, m_scene.aliasInstances, m_cameraPosition, direction, aabbDist);
    if (aabbIdx >= 0 && (pickedIdx < 0 || aabbDist <= bestDist + 2.0f))
    {
        pickedIdx = aabbIdx;
    }

    m_selectedDecoration = pickedIdx;
}

void EditorApp::DrawDecorationsEditorViewportExtras(ImDrawList *drawList,
                                                    const EditorCameraBasis &cam)
{
    if (drawList == nullptr || m_choosingMode || m_editorMode != EditorMode::Decorations ||
        m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;

    for (size_t i = 0; i < m_runtime.decorations.size(); i++)
    {
        const EditorModelDecoration &dec = m_runtime.decorations[i];
        const bool isSel = (m_selectedDecoration == int32_t(i));
        const bool isHov = (m_hoverDecoration == int32_t(i));
        if (!isSel && !isHov)
        {
            float sx = 0.0f;
            float sy = 0.0f;
            if (ProjectEditorGizmoWorldPoint(cam, dec.origin, sx, sy))
            {
                const ImU32 col = dec.enabled ? IM_COL32(130, 220, 255, 190)
                                              : IM_COL32(128, 128, 128, 130);
                drawList->AddCircle(ImVec2(sx, sy), 5.0f * EditorGuiScale(), col, 12, 1.5f);
            }
            continue;
        }

        const EditorPreviewModel *model =
            m_runtime.GetOrLoadDecorationModel(dec.model, m_assets, pal, nullptr);
        float bmin[3] = { dec.origin[0] - 8.0f, dec.origin[1] - 8.0f, dec.origin[2] - 8.0f };
        float bmax[3] = { dec.origin[0] + 8.0f, dec.origin[1] + 8.0f, dec.origin[2] + 8.0f };
        float dummySize = 0.0f;
        if (model != nullptr)
        {
            ComputeEditorDecorationBounds(dec, *model, bmin, bmax, dummySize);
        }
        const ImU32 boxColor =
            isSel ? IM_COL32(255, 255, 255, 230) : IM_COL32(255, 214, 64, 220);
        DrawWireAabbBox(drawList, cam, bmin, bmax, boxColor, isSel ? 2.0f : 1.5f);
    }

    if (m_selectedDecoration >= 0 &&
        size_t(m_selectedDecoration) < m_runtime.decorations.size() && m_showPanel)
    {
        const EditorModelDecoration &selected =
            m_runtime.decorations[size_t(m_selectedDecoration)];
        const EditorGizmoBasis basis = BuildDecorationGizmoBasis(selected);
        DrawEditorGizmo(drawList, cam, basis, kDecorationGizmoArcMask, m_hoverDecorGizmoPart,
                        m_hoverDecorGizmoAxis);
    }

    if (m_decorPlacing && m_decorCatalogSelected >= 0 &&
        size_t(m_decorCatalogSelected) < m_modelCatalog.size())
    {
        DrawDecorationPlacementPrompt(drawList, m_modelCatalog[size_t(m_decorCatalogSelected)].path,
                                      m_clientWidth);
    }
}

void EditorApp::DrawDecorationBrowseDialog()
{
    if (!m_decorBrowseOpen)
    {
        return;
    }

    const float scale = EditorGuiScale();
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(640.0f * scale, 460.0f * scale), ImGuiCond_Appearing);

    bool open = true;
    std::string chosenFile;

    if (ImGui::Begin("Browse / Import Model", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        const float btnW = std::max(EditorGuiFitButtonWidth("Go", 54.0f),
                                    EditorGuiFitButtonWidth("Up", 54.0f));
        const float spacing = ImGui::GetStyle().ItemSpacing.x;
        const float inputW =
            std::max(120.0f, ImGui::GetContentRegionAvail().x - (btnW + spacing) * 2.0f);

        ImGui::SetNextItemWidth(inputW);
        if (ImGui::InputText("##decor_dir", m_decorBrowsePathInput, sizeof(m_decorBrowsePathInput),
                             ImGuiInputTextFlags_EnterReturnsTrue))
        {
            SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                              sizeof(m_decorBrowsePathInput), m_decorBrowsePathInput);
        }
        ImGui::SameLine();
        if (ImGui::Button("Go##decor_dir_go", ImVec2(btnW, 0.0f)))
        {
            SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                              sizeof(m_decorBrowsePathInput), m_decorBrowsePathInput);
        }
        ImGui::SameLine();
        if (ImGui::Button("Up##decor_dir_up", ImVec2(btnW, 0.0f)))
        {
            const std::filesystem::path parent =
                std::filesystem::path(m_decorBrowseDir).parent_path();
            if (!parent.empty())
            {
                SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                                  sizeof(m_decorBrowsePathInput), parent.string());
            }
        }

        if (!m_gamePath.empty() &&
            ImGui::Button("Game Dir", ImVec2(EditorGuiFitButtonWidth("Game Dir"), 0.0f)))
        {
            SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                              sizeof(m_decorBrowsePathInput), m_gamePath);
        }

        const float footerH = ImGui::GetFrameHeightWithSpacing() * 2.0f +
                              ImGui::GetStyle().ItemSpacing.y * 2.0f;
        const float listH = ImGui::GetContentRegionAvail().y - footerH;
        if (ImGui::BeginChild("##decor_fs_list", ImVec2(0.0f, std::max(120.0f, listH)), true))
        {
            for (const ModelDirEntry &entry : ListModelDirectory(m_decorBrowseDir))
            {
                const std::string label =
                    entry.isDir ? ("[DIR] " + entry.name) : entry.name;
                const bool sel = !entry.isDir && m_decorBrowseSelectedFile == entry.fullPath;
                const bool clicked = ImGui::Selectable(label.c_str(), sel,
                                                       ImGuiSelectableFlags_AllowDoubleClick);
                const bool dblClick = clicked && ImGui::IsMouseDoubleClicked(0);
                if (entry.isDir && dblClick)
                {
                    SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                                      sizeof(m_decorBrowsePathInput), entry.fullPath);
                    m_decorBrowseSelectedFile.clear();
                }
                else if (!entry.isDir && clicked)
                {
                    m_decorBrowseSelectedFile = entry.fullPath;
                    if (dblClick)
                    {
                        chosenFile = entry.fullPath;
                    }
                }
            }
        }
        ImGui::EndChild();

        ImGui::Spacing();
        const float btnH = std::max(28.0f * scale, ImGui::GetFrameHeight());
        ImGui::BeginDisabled(m_decorBrowseSelectedFile.empty());
        if (ImGui::Button("Select / Import",
                          ImVec2(EditorGuiFitButtonWidth("Select / Import", 130.0f), btnH)))
        {
            chosenFile = m_decorBrowseSelectedFile;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 100.0f), btnH)))
        {
            open = false;
        }
    }
    ImGui::End();

    if (!open)
    {
        m_decorBrowseOpen = false;
        return;
    }

    if (!chosenFile.empty())
    {
        m_decorBrowseOpen = false;
        bool copied = false;
        const std::string relPath =
            ImportExternalModelIntoMod(chosenFile, m_gamePath, m_scenePath, copied);
        if (!relPath.empty())
        {
            RebuildAssetMounts();
            RebuildModelCatalog();
            const std::string needle = DecLower(relPath);
            for (size_t i = 0; i < m_modelCatalog.size(); i++)
            {
                if (DecLower(m_modelCatalog[i].path) == needle)
                {
                    m_decorCatalogSelected = int32_t(i);
                    break;
                }
            }

            if (s_browseTargetsSelectedModel && m_selectedDecoration >= 0 &&
                size_t(m_selectedDecoration) < m_runtime.decorations.size())
            {
                EditorModelDecoration &dec =
                    m_runtime.decorations[size_t(m_selectedDecoration)];
                dec.model = relPath;
                const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
                const EditorPreviewModel *model =
                    m_runtime.GetOrLoadDecorationModel(dec.model, m_assets, pal, nullptr);
                ApplyStaticModelDecorationPose(dec, model, ActiveLightModels(), true);
                MarkDecorationsEdited(true);
            }
            Notify(copied ? ("Imported model to " + relPath) : ("Selected " + relPath));
        }
    }
}

void EditorApp::DrawDecorationsEditorPanel()
{
    if (!EditorGuiBeginPanel("MODELS EDITOR", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    DrawPanelActionBar(false);
    EditorGuiBeginScroll("##ModelsScroll");

    const float scale = EditorGuiScale();
    EditorGuiSectionHeader("Model Library", "Models from mod archives, folders, or imported .mdl files.");

    const float rescanW = EditorGuiFitButtonWidth("Rescan");
    const float browseW = EditorGuiFitButtonWidth("Browse / Import...");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float searchW =
        std::max(100.0f * scale, ImGui::GetContentRegionAvail().x - rescanW - browseW - spacing * 2.0f);

    ImGui::SetNextItemWidth(searchW);
    ImGui::InputTextWithHint("##decor_search", "Filter models...", m_decorCatalogSearch,
                             sizeof(m_decorCatalogSearch));
    ImGui::SameLine();
    if (ImGui::Button("Rescan##decor", ImVec2(rescanW, 0.0f)))
    {
        RebuildAssetMounts();
        RebuildModelCatalog();
    }
    ImGui::SameLine();
    if (ImGui::Button("Browse / Import...##decor", ImVec2(browseW, 0.0f)))
    {
        s_browseTargetsSelectedModel = false;
        if (m_decorBrowseDir.empty())
        {
            const std::string fallback =
                !m_gamePath.empty() ? m_gamePath
                                    : std::filesystem::path(m_scenePath).parent_path().string();
            SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                              sizeof(m_decorBrowsePathInput),
                              fallback.empty() ? "." : fallback);
        }
        m_decorBrowseSelectedFile.clear();
        m_decorBrowseOpen = true;
    }

    std::vector<int32_t> visibleCatalog;
    visibleCatalog.reserve(m_modelCatalog.size());
    for (size_t i = 0; i < m_modelCatalog.size(); i++)
    {
        if (DecContainsIgnoreCase(m_modelCatalog[i].path, m_decorCatalogSearch))
        {
            visibleCatalog.push_back(int32_t(i));
        }
    }

    if (m_decorCatalogSelected < 0 && !visibleCatalog.empty())
    {
        m_decorCatalogSelected = visibleCatalog.front();
        for (int32_t idx : visibleCatalog)
        {
            if (DecLower(m_modelCatalog[size_t(idx)].path).find("flame.mdl") != std::string::npos)
            {
                m_decorCatalogSelected = idx;
                break;
            }
        }
    }

    const float catHeight = 148.0f * scale;
    if (ImGui::BeginChild("##DecorCatalog", ImVec2(0.0f, catHeight), ImGuiChildFlags_Borders))
    {
        if (visibleCatalog.empty())
        {
            ImGui::TextDisabled("No matching models found. Use Browse / Import... to add .mdl files.");
        }
        for (int32_t idx : visibleCatalog)
        {
            const EditorAssetCatalogEntry &entry = m_modelCatalog[size_t(idx)];
            const bool selected = (m_decorCatalogSelected == idx);
            const std::string label = entry.path + "  [" + entry.source + "]";
            if (ImGui::Selectable((label + "##cat_" + std::to_string(idx)).c_str(), selected))
            {
                m_decorCatalogSelected = idx;
            }
        }
    }
    ImGui::EndChild();

    const bool hasCatSel =
        m_decorCatalogSelected >= 0 && size_t(m_decorCatalogSelected) < m_modelCatalog.size();
    {
        const bool btnEn[2] = { hasCatSel, hasCatSel };
        const char *btnLabels[2] = {
            m_decorPlacing ? "Cancel Place" : "Place on Click",
            "Add at Camera",
        };
        const int32_t action = EditorGuiButtonRow(btnLabels, btnEn, 2);
        if (action == 0)
        {
            m_decorPlacing = !m_decorPlacing;
            SetCursorMode(!m_decorPlacing);
        }
        else if (action == 1 && hasCatSel)
        {
            float side[3] = {};
            float up[3] = {};
            float forward[3] = {};
            ViewBasis(side, up, forward);
            const float spawn[3] = {
                m_cameraPosition[0] + forward[0] * 72.0f,
                m_cameraPosition[1] + forward[1] * 72.0f,
                m_cameraPosition[2] + forward[2] * 72.0f,
            };
            const float zeroAngles[3] = {};
            AddDecorationModel(m_modelCatalog[size_t(m_decorCatalogSelected)].path, spawn,
                               zeroAngles);
        }
    }

    EditorGuiCheckbox("Align yaw to wall normal", &m_decorPlaceAlignToNormal,
                      { false, true, "Rotate placed model to face out from angled walls." });
    EditorGuiSliderFloat("Normal offset (u)", &m_decorPlaceNormalOffset, -16.0f, 32.0f,
                         { false, true, "Offset along surface normal when placing on click.",
                           "%.1f" });

    ImGui::Spacing();
    EditorGuiSectionHeader("Placed Models", "Saved per level in qray.models.yaml (models:).");

    const bool hasSel =
        m_selectedDecoration >= 0 && size_t(m_selectedDecoration) < m_runtime.decorations.size();
    {
        const bool actEn[5] = { hasSel, hasSel, m_hasDecorClipboard, hasSel, hasSel };
        const char *actLabels[5] = { "Duplicate", "Copy", "Paste", "Focus", "Delete" };
        const int32_t act = EditorGuiButtonRow(actLabels, actEn, 5);
        if (act == 0)
        {
            DuplicateSelectedDecoration();
        }
        else if (act == 1)
        {
            CopySelectedDecoration();
        }
        else if (act == 2)
        {
            PasteCopiedDecoration();
        }
        else if (act == 3)
        {
            FocusSelectedDecoration();
        }
        else if (act == 4)
        {
            RemoveSelectedDecoration();
        }
    }

    if (m_runtime.decorations.empty())
    {
        ImGui::TextDisabled("No placed models on this level yet.");
        EditorGuiEndScroll();
        EditorGuiEndPanel();
        return;
    }

    if (m_selectedDecoration < 0 ||
        size_t(m_selectedDecoration) >= m_runtime.decorations.size())
    {
        m_selectedDecoration = 0;
    }

    const float listHeight = std::min(156.0f * scale,
                                      std::max(64.0f * scale,
                                               float(m_runtime.decorations.size()) * 24.0f * scale));
    if (ImGui::BeginChild("##PlacedDecorList", ImVec2(0.0f, listHeight), ImGuiChildFlags_Borders))
    {
        for (size_t i = 0; i < m_runtime.decorations.size(); i++)
        {
            const EditorModelDecoration &d = m_runtime.decorations[i];
            std::string label =
                std::to_string(i + 1) + ": " +
                (d.name.empty() ? DecBasename(d.model) : d.name) + " (" + DecBasename(d.model) +
                ")";
            if (!d.enabled)
            {
                label += " [off]";
            }
            const bool selected = (m_selectedDecoration == int32_t(i));
            if (ImGui::Selectable((label + "##dec_" + std::to_string(i)).c_str(), selected))
            {
                m_selectedDecoration = int32_t(i);
            }
        }
    }
    ImGui::EndChild();

    EditorModelDecoration &dec = m_runtime.decorations[size_t(m_selectedDecoration)];
    const EditorModelDecoration *base =
        BaselineDecorationAt(m_selectedDecoration, m_runtime.decorations, m_baselineDecorations);
    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    const EditorPreviewModel *model =
        m_runtime.GetOrLoadDecorationModel(dec.model, m_assets, pal, nullptr);

    EditorGuiSectionHeader("Selected Model");
    bool needsRebuild = false;

    bool resetEn = false;
    if (EditorGuiCheckbox("enabled", &dec.enabled,
                          { base != nullptr && dec.enabled != base->enabled, true,
                            "Show or hide this placed model.", nullptr, &resetEn }))
    {
        needsRebuild = true;
    }
    if (resetEn && base != nullptr)
    {
        dec.enabled = base->enabled;
        needsRebuild = true;
    }

    {
        const float labelW = kEditorGuiLabelWidth * scale;
        const float resetW = (kEditorGuiResetSize + 8.0f) * scale;
        char nameBuf[96] = {};
        std::snprintf(nameBuf, sizeof(nameBuf), "%s", dec.name.c_str());
        ImGui::AlignTextToFramePadding();
        ImGui::TextUnformatted("name");
        ImGui::SameLine(labelW);
        ImGui::SetNextItemWidth(std::max(40.0f, ImGui::GetContentRegionAvail().x - resetW));
        if (ImGui::InputText("##dec_name", nameBuf, sizeof(nameBuf)))
        {
            dec.name = nameBuf;
            m_modelsTouched = true;
            m_sessionDirty = true;
        }
        bool nameReset = false;
        ImGui::SameLine();
        if (EditorGuiResetButton("##reset_dec_name", base != nullptr && dec.name != base->name) &&
            base != nullptr)
        {
            dec.name = base->name;
            nameReset = true;
        }
        if (nameReset)
        {
            m_modelsTouched = true;
            m_sessionDirty = true;
        }
    }

    {
        bool browseClicked = false;
        bool resetModel = false;
        std::string editedModel = dec.model;
        if (EditorGuiTexturePath("model", editedModel, &browseClicked,
                                 { base != nullptr && dec.model != base->model, true,
                                   "Relative model path inside mod/game.", nullptr,
                                   &resetModel }))
        {
            dec.model = NormalizeEditorAssetPath(editedModel);
            model = m_runtime.GetOrLoadDecorationModel(dec.model, m_assets, pal, nullptr);
            needsRebuild = true;
        }
        if (resetModel && base != nullptr)
        {
            dec.model = base->model;
            model = m_runtime.GetOrLoadDecorationModel(dec.model, m_assets, pal, nullptr);
            needsRebuild = true;
        }
        if (browseClicked)
        {
            s_browseTargetsSelectedModel = true;
            if (m_decorBrowseDir.empty())
            {
                const std::string fallback =
                    !m_gamePath.empty() ? m_gamePath
                                        : std::filesystem::path(m_scenePath).parent_path().string();
                SetModelBrowseDir(m_decorBrowseDir, m_decorBrowsePathInput,
                                  sizeof(m_decorBrowsePathInput),
                                  fallback.empty() ? "." : fallback);
            }
            m_decorBrowseSelectedFile.clear();
            m_decorBrowseOpen = true;
        }
    }

    const int32_t attachedLightIdx = FindAttachedLightIndexForDecoration(m_selectedDecoration);

    {
        float prevOrigin[3] = {};
        std::copy_n(dec.origin, 3, prevOrigin);
        bool resetOrigin = false;
        const bool originChanged =
            base != nullptr && (dec.origin[0] != base->origin[0] ||
                                dec.origin[1] != base->origin[1] || dec.origin[2] != base->origin[2]);
        const bool edited = EditorGuiVec3Input(
            "origin", dec.origin, 1.0f,
            { originChanged, true, "World position in Quake units.", "%.1f", &resetOrigin });
        if (resetOrigin && base != nullptr)
        {
            std::copy_n(base->origin, 3, dec.origin);
        }
        if (edited || resetOrigin)
        {
            TransformAttachedLightForDecoration(attachedLightIdx, prevOrigin, dec.origin, nullptr,
                                                0.0f, 1.0f);
            needsRebuild = true;
        }
    }

    {
        float prevAngles[3] = {};
        std::copy_n(dec.angles, 3, prevAngles);
        bool resetAngles = false;
        const bool anglesChanged =
            base != nullptr && (dec.angles[0] != base->angles[0] ||
                                dec.angles[1] != base->angles[1] || dec.angles[2] != base->angles[2]);
        const bool edited = EditorGuiVec3Input(
            "angles", dec.angles, 1.0f,
            { anglesChanged, true, "Pitch / Yaw / Roll in degrees.", "%.1f", &resetAngles });
        if (resetAngles && base != nullptr)
        {
            std::copy_n(base->angles, 3, dec.angles);
        }
        if (edited || resetAngles)
        {
            if (attachedLightIdx >= 0 && size_t(attachedLightIdx) < m_scene.lights.size())
            {
                EditorLight &light = m_scene.lights[size_t(attachedLightIdx)];
                const float off[3] = {
                    light.hasOffset ? light.offset[0] : 0.0f,
                    light.hasOffset ? light.offset[1] : 0.0f,
                    light.hasOffset ? light.offset[2] : 0.0f,
                };
                const float rel[3] = {
                    light.position[0] + off[0] - dec.origin[0],
                    light.position[1] + off[1] - dec.origin[1],
                    light.position[2] + off[2] - dec.origin[2],
                };
                float rotRel[3] = {};
                RotateVecBetweenEulerAngles(prevAngles, dec.angles, rel, rotRel);
                for (int axis = 0; axis < 3; axis++)
                {
                    light.position[axis] = dec.origin[axis] + rotRel[axis] - off[axis];
                }
                RotateLightVectorEuler(light, prevAngles, dec.angles);
                light.cluster = ResolveEditorLightCluster(m_scene, light.position);
                if (light.cluster == 0u || light.cluster == QR_CLUSTER_LIGHT_NO_CLUSTER)
                {
                    light.cluster = ResolveEditorLightCluster(m_scene, dec.origin);
                }
                m_levelTouched = true;
                m_sessionDirty = true;
            }
            needsRebuild = true;
        }
    }

    {
        const float spacingX = ImGui::GetStyle().ItemSpacing.x;
        const float halfW = (ImGui::GetContentRegionAvail().x - spacingX) * 0.5f;
        if (ImGui::Button("Snap to Surface", ImVec2(halfW, 0.0f)))
        {
            const float prevOrigin[3] = { dec.origin[0], dec.origin[1], dec.origin[2] };
            const float start[3] = { dec.origin[0], dec.origin[1], dec.origin[2] + 8.0f };
            static constexpr float kDown[3] = { 0.0f, 0.0f, -1.0f };
            const EditorFacePick hit = PickSceneFace(m_scene, start, kDown, &m_materials);
            if (hit.surface >= 0)
            {
                dec.origin[2] = start[2] - hit.distance;
                TransformAttachedLightForDecoration(attachedLightIdx, prevOrigin, dec.origin,
                                                    nullptr, 0.0f, 1.0f);
                needsRebuild = true;
            }
        }
        ImGui::SameLine();
        if (ImGui::Button("Reset Rotation", ImVec2(halfW, 0.0f)))
        {
            const float prevAngles[3] = { dec.angles[0], dec.angles[1], dec.angles[2] };
            dec.angles[0] = 0.0f;
            dec.angles[1] = 0.0f;
            dec.angles[2] = 0.0f;
            if (attachedLightIdx >= 0 && size_t(attachedLightIdx) < m_scene.lights.size())
            {
                EditorLight &light = m_scene.lights[size_t(attachedLightIdx)];
                const float off[3] = {
                    light.hasOffset ? light.offset[0] : 0.0f,
                    light.hasOffset ? light.offset[1] : 0.0f,
                    light.hasOffset ? light.offset[2] : 0.0f,
                };
                const float rel[3] = {
                    light.position[0] + off[0] - dec.origin[0],
                    light.position[1] + off[1] - dec.origin[1],
                    light.position[2] + off[2] - dec.origin[2],
                };
                float rotRel[3] = {};
                RotateVecBetweenEulerAngles(prevAngles, dec.angles, rel, rotRel);
                for (int axis = 0; axis < 3; axis++)
                {
                    light.position[axis] = dec.origin[axis] + rotRel[axis] - off[axis];
                }
                RotateLightVectorEuler(light, prevAngles, dec.angles);
                light.cluster = ResolveEditorLightCluster(m_scene, light.position);
                if (light.cluster == 0u || light.cluster == QR_CLUSTER_LIGHT_NO_CLUSTER)
                {
                    light.cluster = ResolveEditorLightCluster(m_scene, dec.origin);
                }
                m_levelTouched = true;
                m_sessionDirty = true;
            }
            needsRebuild = true;
        }
    }

    {
        const float prevScale = ClampEditorDecorationScale(dec.scale);
        bool resetScale = false;
        const bool scaleEdited = EditorGuiSliderFloat(
            "scale", &dec.scale, 0.05f, 10.0f,
            { base != nullptr && dec.scale != base->scale, true,
              "Uniform scale multiplier.", "%.2f", &resetScale });
        if (resetScale && base != nullptr)
        {
            dec.scale = base->scale;
        }
        dec.scale = ClampEditorDecorationScale(dec.scale);
        if (scaleEdited || resetScale)
        {
            TransformAttachedLightForDecoration(attachedLightIdx, dec.origin, dec.origin, nullptr,
                                                0.0f, dec.scale / prevScale);
            needsRebuild = true;
        }
    }

    const int32_t maxSkin =
        model != nullptr && model->hasMultiSections
            ? std::max(0, int32_t(model->skinPresets.size()) - 1)
            : (model != nullptr ? std::max(0, int32_t(model->skins.size()) - 1) : 16);
    const int32_t maxFrame =
        model != nullptr ? std::max(0, int32_t(model->frames.size()) - 1) : 255;

    bool resetSkin = false;
    if (EditorGuiSliderInt("skin", &dec.skin, 0, maxSkin,
                           { base != nullptr && dec.skin != base->skin, true,
                             "Model skin index.", nullptr, &resetSkin }))
    {
        needsRebuild = true;
    }
    if (resetSkin && base != nullptr)
    {
        dec.skin = base->skin;
        needsRebuild = true;
    }

    bool resetFrame = false;
    if (EditorGuiSliderInt("frame", &dec.frame, 0, maxFrame,
                           { base != nullptr && dec.frame != base->frame, true,
                             "Pose or frame-group index.", nullptr, &resetFrame }))
    {
        needsRebuild = true;
    }
    if (resetFrame && base != nullptr)
    {
        dec.frame = base->frame;
        needsRebuild = true;
    }

    const bool canAnim =
        model != nullptr && EditorDecorationModelCanAnimate(*model, dec.frame);
    bool resetAnim = false;
    if (EditorGuiCheckbox("animate", &dec.animate,
                          { base != nullptr && dec.animate != base->animate, canAnim,
                            "Animate pose sequence using native timings or FPS override.",
                            nullptr, &resetAnim }))
    {
        needsRebuild = true;
    }
    if (resetAnim && base != nullptr)
    {
        dec.animate = base->animate;
        needsRebuild = true;
    }

    bool resetFps = false;
    if (EditorGuiSliderFloat("fps (0=Native)", &dec.fps, 0.0f, 60.0f,
                             { base != nullptr && dec.fps != base->fps, dec.animate && canAnim,
                               "0 uses the model's native MDL intervals/fps.", "%.1f",
                               &resetFps }))
    {
        if (dec.fps < 0.0f)
        {
            dec.fps = 0.0f;
        }
        m_modelsTouched = true;
        m_sessionDirty = true;
    }
    if (resetFps && base != nullptr)
    {
        dec.fps = base->fps;
        m_modelsTouched = true;
        m_sessionDirty = true;
    }

    if (model != nullptr)
    {
        const std::string timing = DescribeEditorDecorationNativeTiming(*model, dec.frame);
        ImGui::TextDisabled("Timing: %s", timing.c_str());
    }

    ImGui::Spacing();
    EditorGuiSectionHeader("Scene Links");
    const EditorAliasInstance *alias = FindAliasInstanceForDecoration(m_selectedDecoration);
    const char *lightBtnLabel = (attachedLightIdx >= 0) ? "Select Attached Light" : "Generate Light";
    const bool hasLightBtn = alias != nullptr && dec.enabled;
    const bool hasMatBtn = alias != nullptr && !alias->textureName.empty();
    {
        const bool linkEn[2] = { hasLightBtn, hasMatBtn };
        const char *linkLabels[2] = { lightBtnLabel, "Edit Material" };
        const int32_t linkAct = EditorGuiButtonRow(linkLabels, linkEn, 2);
        if (linkAct == 0 && alias != nullptr)
        {
            if (attachedLightIdx >= 0)
            {
                SelectLight(attachedLightIdx, false);
                m_editorMode = EditorMode::Light;
                m_lightTab = 0;
            }
            else
            {
                GenerateOrRestoreLightForAliasInstance(alias->aliasInstanceId, false);
            }
        }
        else if (linkAct == 1 && alias != nullptr)
        {
            const int32_t matIdx = m_materials.IndexOf(alias->textureName);
            if (matIdx >= 0)
            {
                m_selectedMaterial = matIdx;
                m_editorMode = EditorMode::Material;
                m_materialTab = 0;
            }
        }
    }

    if (ImGui::Button("Generate lights from map",
                      ImVec2(EditorGuiFitButtonWidth("Generate lights from map"), 0.0f)))
    {
        m_regenPrompt = 1;
        m_loggedRegenLayout = 0;
    }

    if (needsRebuild)
    {
        MarkDecorationsEdited(true);
    }

    EditorGuiEndScroll();
    EditorGuiEndPanel();
}
