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

#include <qray/profiler_overlay.h>

#include <qray/effects_policy.h>
#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
#include <qray/physics.h>
#endif

#include "EditorAiWorkerClient.h"
#include "EditorGizmo.h"
#include "EditorGui.h"
#include "EditorLightSelection.h"
#include "EditorNativeEffectPreview.h"
#include "EditorSpatial.h"

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <ctime>
#include <filesystem>
#include <fstream>
#include <iterator>
#include <string>
#include <thread>
#include <utility>
#include <vector>

#include <imgui.h>

#if !defined(_WIN32)
#include <unistd.h>
#endif

namespace
{

uint64_t LightUniqueID(size_t index)
{
    return EditorLightUniqueID(index);
}

// Texture names are matched without case: Quake data mixes "FLOOR1_1" and "floor1_1" spellings
// for the same image.
std::string LowercaseName(const std::string &name)
{
    std::string lowered(name);

    for (char &character : lowered)
    {
        if (character >= 'A' && character <= 'Z')
        {
            character = char(character - 'A' + 'a');
        }
    }

    return lowered;
}

uint64_t CustomLightUniqueID(size_t index)
{
    return EditorCustomLightUniqueID(index);
}

// -1 is the Entity tab's NONE: the game's own combo offers it for a map light that must stay
// unmodulated, so the editor has to name it rather than clamp it to steady.
const char *EditorStyleName(int32_t style)
{
    if (style < 0 || style >= kEditorStyleCount)
    {
        return "none";
    }

    return kEditorStyleNames[style];
}

// A light the editor invents starts where the game's Custom tab starts: RT_CUSTOM_RADIUS_DEFAULT
// (0.4 m, 16 units at 40 units per metre) and twice the unit a level's `intensity` key states,
// which is the 200 the map's `light` key defaults to.
constexpr float kEditorNewLightRadiusUnits = 0.4f * kEditorUnitsPerMeter;
constexpr float kEditorNewLightIntensity = 2.0f * kEditorCustomLightIntensityUnits;

// A light is picked when the ray passes this close to its origin, the way QRE_LightUnderCrosshair
// accepts a light the crosshair is near rather than exactly on.
constexpr float kLightPickRadiusUnits = 24.0f;

// The game's DrawNotification lifetime: six seconds, fading out over the last one. The editor
// keeps the same numbers so a toast does not outlive the save it reports.
constexpr float kNotifySeconds = 6.0f;
constexpr float kNotifyFadeSeconds = 1.0f;

// QRE_UpdateLightDrag leaves the grabbed light this far in front of whatever the ray hits, and
// hangs it this far ahead of the camera when the ray hits nothing at all.
constexpr float kGrabSurfaceOffsetUnits = 8.0f;
constexpr float kGrabAirDistanceUnits = 128.0f;

void EffectiveLightPosition(const EditorLight &light, float outPos[3])
{
    outPos[0] = light.position[0] + (light.hasOffset ? light.offset[0] : 0.0f);
    outPos[1] = light.position[1] + (light.hasOffset ? light.offset[1] : 0.0f);
    outPos[2] = light.position[2] + (light.hasOffset ? light.offset[2] : 0.0f);
}

void ComputeGizmoAxis(const EditorLight &light, int32_t axis, float outDir[3])
{
    outDir[0] = 0.0f;
    outDir[1] = 0.0f;
    outDir[2] = 0.0f;
    outDir[axis] = 1.0f;

    if (light.spot && axis < 2)
    {
        const float length = std::sqrt(light.direction[0] * light.direction[0] +
                                       light.direction[1] * light.direction[1]);

        if (length > 1e-6f)
        {
            outDir[0] = (axis == 0 ? light.direction[0] : -light.direction[1]) / length;
            outDir[1] = (axis == 0 ? light.direction[1] : light.direction[0]) / length;
        }
    }
}

EditorGizmoBasis BuildCustomLightGizmoBasis(const EditorLight &light)
{
    EditorGizmoBasis basis;
    EffectiveLightPosition(light, basis.origin);
    for (int32_t axis = 0; axis < 3; ++axis)
    {
        ComputeGizmoAxis(light, axis, basis.axes[axis]);
    }
    return basis;
}

uint8_t CustomLightGizmoArcMask(const EditorLight &light)
{
    return light.spot ? 0b110u : 0u;
}

EditorApp::GizmoPart ToAppGizmoPart(EditorGizmoPart part)
{
    switch (part)
    {
    case EditorGizmoPart::Center:
        return EditorApp::GizmoPart::Center;
    case EditorGizmoPart::Axis:
        return EditorApp::GizmoPart::Axis;
    case EditorGizmoPart::Arc:
        return EditorApp::GizmoPart::SpotArc;
    case EditorGizmoPart::None:
    default:
        return EditorApp::GizmoPart::None;
    }
}

EditorGizmoPart ToSharedGizmoPart(EditorApp::GizmoPart part)
{
    switch (part)
    {
    case EditorApp::GizmoPart::Center:
        return EditorGizmoPart::Center;
    case EditorApp::GizmoPart::Axis:
        return EditorGizmoPart::Axis;
    case EditorApp::GizmoPart::SpotArc:
        return EditorGizmoPart::Arc;
    case EditorApp::GizmoPart::None:
    default:
        return EditorGizmoPart::None;
    }
}

void RotateAroundAxis(const float axis[3], const float vec[3], float degrees, float out[3])
{
    constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
    const float rad = degrees * kDegToRad;
    const float cs = std::cos(rad);
    const float sn = std::sin(rad);
    const float dot = axis[0] * vec[0] + axis[1] * vec[1] + axis[2] * vec[2];
    const float cross[3] = {
        axis[1] * vec[2] - axis[2] * vec[1],
        axis[2] * vec[0] - axis[0] * vec[2],
        axis[0] * vec[1] - axis[1] * vec[0],
    };

    for (int i = 0; i < 3; i++)
    {
        out[i] = vec[i] * cs + cross[i] * sn + axis[i] * dot * (1.0f - cs);
    }

    const float len = std::sqrt(out[0] * out[0] + out[1] * out[1] + out[2] * out[2]);

    if (len > 1e-6f)
    {
        out[0] /= len;
        out[1] /= len;
        out[2] /= len;
    }
}

// The vertical field of view the frame is drawn with. Picking and the selection overlay invert it,
// so they must not carry their own copy -- EditorApp::FovYRadians is the only source, and it
// ports the game's fov/fov_adapt conversion rather than naming a lens of its own.

const char *SurfaceKindName(EditorSurfaceKind kind)
{
    switch (kind)
    {
    case EditorSurfaceKind::Fence:
        return "fence";
    case EditorSurfaceKind::Water:
        return "water";
    case EditorSurfaceKind::Slime:
        return "slime";
    case EditorSurfaceKind::Lava:
        return "lava";
    case EditorSurfaceKind::Teleport:
        return "teleport";
    case EditorSurfaceKind::Sky:
        return "sky";
    default:
        return "opaque";
    }
}


struct FileBlob
{
    std::vector<uint8_t> bytes;
};

std::string ResolveDefaultAssetPath(const std::string &relativePath)
{
    std::error_code ec;

    if (std::filesystem::exists(relativePath, ec))
    {
        return relativePath;
    }

    const std::string exeDir = EditorExecutableDirectory();

    if (!exeDir.empty())
    {
        const std::filesystem::path candidate = std::filesystem::path(exeDir) / relativePath;

        if (std::filesystem::exists(candidate, ec))
        {
            return candidate.string();
        }
    }

    return relativePath;
}

std::string NormalizeAssetKey(const std::string &name)
{
    std::string normalized = LowercaseName(name);

    for (char &character : normalized)
    {
        if (character == '\\')
        {
            character = '/';
        }
    }

    return normalized;
}

bool HasZipPackExtension(const std::filesystem::path &path)
{
    const std::string ext = LowercaseName(path.extension().string());
    if (ext == ".pkz" || ext == ".pk3")
    {
        return true;
    }
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter())
    {
        for (const std::string &extraExt : adapter->extraArchiveExtensions)
        {
            if (LowercaseName(extraExt) == ext)
            {
                return true;
            }
        }
    }
    return false;
}

bool HasPakExtension(const std::filesystem::path &path)
{
    return LowercaseName(path.extension().string()) == ".pak";
}

void NormalizeFolder(std::string &folder)
{
    if (!folder.empty())
    {
        const char last = folder.back();

        if (last != '/' && last != '\\')
        {
            folder.push_back('/');
        }
    }
}

void LookAt(const float eye[3], const float target[3], const float up[3], float view[16])
{
    float forward[3] = {
        target[0] - eye[0],
        target[1] - eye[1],
        target[2] - eye[2],
    };

    const float forwardLength = std::sqrt(forward[0] * forward[0] +
                                          forward[1] * forward[1] +
                                          forward[2] * forward[2]);
    forward[0] /= forwardLength;
    forward[1] /= forwardLength;
    forward[2] /= forwardLength;

    float side[3] = {
        forward[1] * up[2] - forward[2] * up[1],
        forward[2] * up[0] - forward[0] * up[2],
        forward[0] * up[1] - forward[1] * up[0],
    };

    const float sideLength = std::sqrt(side[0] * side[0] +
                                       side[1] * side[1] +
                                       side[2] * side[2]);
    side[0] /= sideLength;
    side[1] /= sideLength;
    side[2] /= sideLength;

    const float correctedUp[3] = {
        side[1] * forward[2] - side[2] * forward[1],
        side[2] * forward[0] - side[0] * forward[2],
        side[0] * forward[1] - side[1] * forward[0],
    };

    view[0] = side[0];
    view[1] = correctedUp[0];
    view[2] = -forward[0];
    view[3] = 0.0f;

    view[4] = side[1];
    view[5] = correctedUp[1];
    view[6] = -forward[1];
    view[7] = 0.0f;

    view[8] = side[2];
    view[9] = correctedUp[2];
    view[10] = -forward[2];
    view[11] = 0.0f;

    view[12] = -(side[0] * eye[0] + side[1] * eye[1] + side[2] * eye[2]);
    view[13] = -(correctedUp[0] * eye[0] + correctedUp[1] * eye[1] + correctedUp[2] * eye[2]);
    view[14] = forward[0] * eye[0] + forward[1] * eye[1] + forward[2] * eye[2];
    view[15] = 1.0f;
}

}

EditorApp::EditorApp(void *nativeInstance)
    : m_nativeInstance(nativeInstance)
    , m_scene(m_runtime.scene)
    , m_materials(m_runtime.materials)
    , m_materialBakes(m_runtime.materialBakes)
    , m_settings(m_runtime.settings)
    , m_sun(m_runtime.sun)
    , m_customLights(m_runtime.customLights)
    , m_levelEffects(m_runtime.levelEffects)
    , m_localLightVolumes(m_runtime.localLightVolumes)
    , m_emissiveLights(m_runtime.emissiveLights)
    , m_generatedLightBases(m_runtime.generatedLightBases)
    , m_emitterLightOverrides(m_runtime.emitterLightOverrides)
    , m_textureMaterials(m_runtime.textureMaterials)
    , m_textureEmissions(m_runtime.textureEmissions)
    , m_textureIndexByName(m_runtime.textureIndexByName)
    , m_missingExternalTextures(m_runtime.missingExternalTextures)
{
}

EditorApp::~EditorApp()
{
    Shutdown();
}

void EditorApp::PrintMessage(const char *message, void *)
{
    if (message != nullptr)
    {
        EditorDebugLog(message);

        if (FILE *file = std::fopen("editor.log", "a"))
        {
            std::fprintf(file, "%s\n", message);
            std::fclose(file);
        }
    }
}

void EditorApp::OpenFile(const char *path, void *, const void **data, uint32_t *size,
                         void **fileHandle)
{
    *data = nullptr;
    *size = 0;
    *fileHandle = nullptr;

    if (path == nullptr)
    {
        return;
    }

    std::ifstream file(path, std::ios::binary | std::ios::ate);

    if (!file)
    {
        return;
    }

    const std::streamsize length = file.tellg();

    if (length <= 0)
    {
        return;
    }

    FileBlob *blob = new FileBlob();
    blob->bytes.resize(size_t(length));
    file.seekg(0);
    file.read(reinterpret_cast<char *>(blob->bytes.data()), length);

    if (!file)
    {
        delete blob;
        return;
    }

    *data = blob->bytes.data();
    *size = uint32_t(blob->bytes.size());
    *fileHandle = blob;
}

void EditorApp::CloseFile(void *fileHandle, void *)
{
    delete static_cast<FileBlob *>(fileHandle);
}

bool EditorApp::CreateWindowInstance(int showCommand)
{
    return m_window.Create("QuakeRay Editor " QR_SDK_VERSION, 1280, 720, m_nativeInstance,
                           showCommand);
}

bool EditorApp::CreateRenderer()
{
    EditorSurfaceStorage surfaceStorage = {};

    QrInstanceCreateInfo createInfo = {};
    createInfo.pAppName = "QuakeRay Editor";
    createInfo.pAppGUID = "5a7f79c2-38a2-4f3d-9a34-9b0c4f2a9c71";
    m_window.BindSurface(createInfo, surfaceStorage);
    createInfo.pfnPrint = PrintMessage;
    createInfo.pfnOpenFile = OpenFile;
    createInfo.pfnCloseFile = CloseFile;
    createInfo.pUserLoadFileData = this;
    createInfo.pShaderFolderPath = m_shaderFolder.c_str();
    createInfo.pBlueNoiseFilePath = m_blueNoisePath.c_str();
    createInfo.pWaterNormalTexturePath =
        m_waterNormalPath.empty() ? nullptr : m_waterNormalPath.c_str();
    createInfo.primaryRaysMaxAlbedoLayers = 2;
    createInfo.indirectIlluminationMaxAlbedoLayers = 1;
    createInfo.rayCullBackFacingTriangles = 1;
    createInfo.allowGeometryWithSkyFlag = 1;
    createInfo.rasterizedMaxVertexCount = 1u << 20;
    createInfo.rasterizedMaxIndexCount = 1u << 21;
    createInfo.rasterizedVertexColorGamma = 1;
    createInfo.rasterizedSkyCubemapSize = 256;
    createInfo.maxTextureCount = 4096;
    createInfo.textureSamplerForceMinificationFilterLinear = 1;
    createInfo.textureSamplerForceNormalMapFilterLinear = 1;
    createInfo.originalAlbedoAlphaTextureIsSRGB = 1;
    createInfo.originalRoughnessMetallicEmissionTextureIsSRGB = 0;
    createInfo.originalNormalTextureIsSRGB = 0;
    createInfo.overridenAlbedoAlphaTextureIsSRGB = 1;
    createInfo.overridenRoughnessMetallicEmissionTextureIsSRGB = 0;
    createInfo.overridenNormalTextureIsSRGB = 0;

    const QrResult result = qrCreateInstance(&createInfo, &m_instance);
    PrintMessage(("instance: " + std::string(qrGetResultDescription(result))).c_str(), this);

    if (result != QR_SUCCESS)
    {
        EditorShowError(&m_window, "QuakeRay Editor", qrGetResultDescription(result));
        return false;
    }

    return true;
}

bool EditorApp::CreateMaterial()
{
    if (m_instance == nullptr)
    {
        return false;
    }

    const uint8_t albedo[16] = {
        220, 190, 150, 255, 120, 100, 80, 255,
        120, 100, 80, 255, 220, 190, 150, 255,
    };

    QrMaterialCreateInfo info = {};
    info.size = { 2, 2 };
    info.textures.pDataAlbedoAlpha = albedo;
    info.filter = QR_SAMPLER_FILTER_LINEAR;
    info.addressModeU = QR_SAMPLER_ADDRESS_MODE_REPEAT;
    info.addressModeV = QR_SAMPLER_ADDRESS_MODE_REPEAT;

    const QrResult result = qrCreateMaterial(m_instance, &info, &m_material);
    PrintMessage(("material: " + std::string(qrGetResultDescription(result))).c_str(), this);
    return result == QR_SUCCESS;
}

QrGeometryPassThroughType EditorApp::PassThroughTypeForSurface(EditorSurfaceKind kind)
{
    return EditorSceneRuntime::PassThroughTypeForSurface(kind);
}

namespace
{

bool AnySceneSurfaceUsesTexture(const EditorScene &scene, int32_t textureIndex)
{
    for (const EditorSurface &surf : scene.surfaces)
    {
        if (surf.texture == textureIndex)
        {
            return true;
        }
    }
    return false;
}

} // namespace

void EditorApp::DeferDestroyMaterial(QrMaterial &mat)
{
    if (mat != QR_NO_MATERIAL)
    {
        m_deferredDestroyMaterials.push_back(mat);
        mat = QR_NO_MATERIAL;
    }
}

void EditorApp::FlushDeferredDestroyMaterials()
{
    if (m_instance != nullptr)
    {
        for (QrMaterial mat : m_deferredDestroyMaterials)
        {
            if (mat != QR_NO_MATERIAL)
            {
                qrDestroyMaterial(m_instance, mat);
            }
        }
    }
    m_deferredDestroyMaterials.clear();
}

int32_t EditorApp::RegisterOrUpdateGeneratedTexture(const std::string &relPath, uint32_t width,
                                                    uint32_t height,
                                                    const std::vector<uint8_t> &rgba)
{
    const std::string key = NormalizeAssetKey(relPath);
    if (key.empty() || width == 0 || height == 0 || rgba.size() != size_t(width) * size_t(height) * 4u)
    {
        return -1;
    }

    m_missingExternalTextures.erase(key);
    m_textureBrowserCatalogBuilt = false;

    const int32_t existing = TextureIndexByName(key);
    if (existing >= 0 && size_t(existing) < m_scene.textures.size())
    {
        EditorTexture &tex = m_scene.textures[size_t(existing)];
        tex.width = width;
        tex.height = height;
        tex.rgba = rgba;
        tex.fullbright.clear();
        tex.roughnessMask.clear();
        tex.metallicMask.clear();

        if (m_instance != nullptr && size_t(existing) < m_textureMaterials.size())
        {
            DeferDestroyMaterial(m_textureMaterials[size_t(existing)]);
            EditorMaterialEmission emission;
            EditorSceneRuntime::CreatePoolMaterial(m_instance, tex,
                                                   m_textureMaterials[size_t(existing)], emission);
            if (size_t(existing) < m_textureEmissions.size())
            {
                m_textureEmissions[size_t(existing)] = emission;
            }
            m_materialBakes.InvalidateTexture(m_instance, existing);
            m_previewMaterialBakes.InvalidateTexture(m_instance, existing);
            m_runtime.dynamicMaterialBakes.InvalidateTexture(m_instance, existing);
            m_runtime.overlayCache.InvalidateImage(m_instance, key);
            if (tex.name != key)
            {
                m_runtime.overlayCache.InvalidateImage(m_instance, tex.name);
            }
            m_materialsChanged = true;
        }
        return existing;
    }

    const int32_t newIndex = int32_t(m_scene.textures.size());
    EditorTexture tex;
    tex.name = key;
    tex.width = width;
    tex.height = height;
    tex.rgba = rgba;
    tex.isExternal = true;
    m_scene.textures.push_back(std::move(tex));

    QrMaterial material = QR_NO_MATERIAL;
    EditorMaterialEmission emission;
    if (m_instance != nullptr)
    {
        m_runtime.overlayCache.InvalidateImage(m_instance, key);
        EditorSceneRuntime::CreatePoolMaterial(m_instance, m_scene.textures.back(), material,
                                               emission);
    }

    m_textureMaterials.push_back(material);
    m_textureEmissions.push_back(emission);
    m_textureIndexByName.emplace(key, newIndex);
    static constexpr const char kPrefix[] = "textures/";
    const bool hasTexPrefix = (key.rfind(kPrefix, 0) == 0);
    if (hasTexPrefix)
    {
        m_textureIndexByName.emplace(key.substr(sizeof(kPrefix) - 1), newIndex);
    }
    const std::string stem = StripEditorImageExtension(key);
    if (!stem.empty())
    {
        m_textureIndexByName.emplace(stem, newIndex);
        if (hasTexPrefix)
        {
            m_textureIndexByName.emplace(stem.substr(sizeof(kPrefix) - 1), newIndex);
        }
    }
    return newIndex;
}

QrMaterial EditorApp::SurfaceMaterial(const EditorSurface &surface) const
{
    return m_runtime.SurfaceMaterial(surface, m_material);
}

int32_t EditorApp::TextureIndexByName(const std::string &name) const
{
    return m_runtime.TextureIndexByName(name);
}

int32_t EditorApp::ResolveOrLoadTexture(const std::string &name)
{
    return m_runtime.ResolveOrLoadTexture(m_instance, m_assets, name);
}

EditorMaterialEmission EditorApp::MaterialEmissionOf(QrMaterial material) const
{
    return m_runtime.MaterialEmissionOf(material);
}

QrMaterial EditorApp::SurfaceMaterialWithOverride(const EditorSurface &surface,
                                                 const EditorMaterialParams &params)
{
    return m_runtime.SurfaceMaterialWithOverride(m_instance, m_assets, surface, params, m_material);
}

void EditorApp::DestroyPoolMaterials()
{
    m_runtime.DestroyPoolMaterials(m_instance);
    m_textureBrowserCatalogBuilt = false;
}

void EditorApp::UploadScrollingSky(double timeSeconds, float skyDistance)
{
    m_runtime.UploadSky(m_instance, m_cameraPosition, timeSeconds, skyDistance);
}

bool EditorApp::CreateTextureMaterials()
{
    if (m_instance == nullptr)
    {
        return false;
    }

    m_previewMaterialBakes.Destroy(m_instance);
    m_textureBrowserCatalogBuilt = false;
    return m_runtime.CreateTextureMaterials(
        m_instance, m_assets, [this](const char *msg) { PrintMessage(msg, this); });
}

namespace
{

std::string FileExtensionLower(const std::string &path)
{
    const std::filesystem::path fsPath(path);
    return LowercaseName(fsPath.extension().string());
}

std::string LevelKeyFromPath(const std::string &scenePath)
{
    return LowercaseName(std::filesystem::path(scenePath).stem().string());
}

bool HasAdapterModMarkers(const std::filesystem::path &dir)
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (adapter == nullptr)
    {
        return false;
    }
    std::error_code ec;
    for (const std::string &subdir : adapter->extraModSubdirs)
    {
        if (std::filesystem::is_directory(dir / subdir, ec))
        {
            return true;
        }
    }
    for (const std::string &cfg : adapter->extraModConfigFiles)
    {
        if (std::filesystem::is_regular_file(dir / cfg, ec))
        {
            return true;
        }
    }
    return false;
}

bool IsQuakeModDirectory(const std::filesystem::path &dir)
{
    std::error_code ec;

    if (!std::filesystem::is_directory(dir, ec))
    {
        return false;
    }

    if (std::filesystem::is_directory(dir / "maps", ec) ||
        std::filesystem::is_regular_file(dir / "config.cfg", ec) ||
        std::filesystem::is_regular_file(dir / "qray.materials.yaml", ec) ||
        std::filesystem::is_regular_file(dir / "qray.lights.yaml", ec) ||
        std::filesystem::is_regular_file(dir / "qray.models.yaml", ec) ||
        HasAdapterModMarkers(dir))
    {
        return true;
    }

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(dir, ec))
    {
        if (!entry.is_regular_file(ec))
        {
            continue;
        }

        if (HasPakExtension(entry.path()) || HasZipPackExtension(entry.path()))
        {
            return true;
        }
    }

    return false;
}

bool IsSceneUnderModMapsDir(const std::string &scenePath, const std::string &gamePath)
{
    if (gamePath.empty() || scenePath.empty())
    {
        return false;
    }

    std::error_code ec;
    const std::filesystem::path sceneParent =
        std::filesystem::weakly_canonical(std::filesystem::path(scenePath).parent_path(), ec);
    const std::filesystem::path modMaps =
        std::filesystem::weakly_canonical(std::filesystem::path(gamePath) / "maps", ec);
    return !ec && sceneParent == modMaps;
}

EditorSessionPaths BuildEffectiveSessionPaths(const std::string &materialsOverride,
                                              const std::string &lightsOverride,
                                              const std::string &modelsOverride,
                                              const std::string &effectsOverride,
                                              const std::string &gamePath,
                                              const std::string &scenePath)
{
    std::string matTarget = materialsOverride;
    std::string lightTarget = lightsOverride;
    std::string modelsTarget = modelsOverride;
    std::string effectsTarget = effectsOverride;

    std::error_code ec;
    const std::string sceneDir = EditorDirectoryOf(scenePath);
    const bool useGameDir =
        !gamePath.empty() &&
        (scenePath.empty() || sceneDir.empty() || !std::filesystem::is_regular_file(scenePath, ec) ||
         IsSceneUnderModMapsDir(scenePath, gamePath));

    if (matTarget.empty() && useGameDir)
    {
        matTarget = (std::filesystem::path(gamePath) / "qray.materials.yaml").string();
    }

    if (lightTarget.empty() && useGameDir)
    {
        lightTarget = (std::filesystem::path(gamePath) / "qray.lights.yaml").string();
    }

    if (modelsTarget.empty() && useGameDir)
    {
        modelsTarget = (std::filesystem::path(gamePath) / "qray.models.yaml").string();
    }

    if (effectsTarget.empty() && useGameDir)
    {
        effectsTarget = (std::filesystem::path(gamePath) / "qray.effects.yaml").string();
    }

    return BuildEditorSessionPaths(matTarget, lightTarget, scenePath, modelsTarget,
                                   effectsTarget);
}

void MountAdapterAncestorBaseDirs(EditorAssetSource &assets, const std::string &directory)
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (adapter == nullptr)
    {
        return;
    }
    for (const std::string &baseDir : adapter->extraBaseGameDirs)
    {
        std::string direct = directory;
        direct.push_back('/');
        direct.append(baseDir);
        MountEditorGameDirectory(assets, direct);
        std::string debugDir = directory;
        debugDir.append("/Debug/");
        debugDir.append(baseDir);
        MountEditorGameDirectory(assets, debugDir);
    }
}

void MountSceneAncestors(EditorAssetSource &assets, const std::string &scenePath)
{
    const std::string sceneDirectory = EditorDirectoryOf(scenePath);
    std::string base = sceneDirectory.empty() ? std::string(".") : sceneDirectory;
    std::error_code error;
    const std::filesystem::path absolute = std::filesystem::absolute(base, error);

    if (!error)
    {
        base = absolute.lexically_normal().string();
    }

    std::string directory = base;

    for (int level = 0; level < 6; level++)
    {
        const std::string candidates[3] = {
            directory,
            directory + "/id1",
            directory + "/Debug/id1",
        };

        for (const std::string &candidate : candidates)
        {
            MountEditorGameDirectory(assets, candidate);
        }
        MountAdapterAncestorBaseDirs(assets, directory);

        const size_t slash = directory.find_last_of("\\/");

        if (slash == std::string::npos)
        {
            break;
        }

        directory = slash == 0 ? directory.substr(0, 1) : directory.substr(0, slash);
    }
}

void CollectModsInRoot(const std::filesystem::path &root, std::vector<std::string> &out)
{
    std::error_code ec;

    if (!std::filesystem::is_directory(root, ec))
    {
        return;
    }

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(root, ec))
    {
        if (!entry.is_directory(ec) || !IsQuakeModDirectory(entry.path()))
        {
            continue;
        }

        const std::string norm = entry.path().lexically_normal().string();

        if (std::find(out.begin(), out.end(), norm) == out.end())
        {
            out.push_back(norm);
        }
    }
}

bool LoadNextEditorScene(const std::string &path, const EditorAssetSource &assets,
                         bool multiplayerMode, const uint8_t *palette, EditorScene &outScene,
                         std::string &error)
{
    EditorSceneLoadOptions options;
    options.assets = &assets;
    options.multiplayer = multiplayerMode;
    options.parseBspLights = true;
    std::error_code ec;
    bool ok = false;

    if (std::filesystem::is_regular_file(path, ec))
    {
        ok = LoadEditorScene(path, palette, outScene, error, options);
    }
    else if (FileExtensionLower(path) == ".bsp" ||
             (GetEditorFormatAdapter() != nullptr &&
              std::any_of(GetEditorFormatAdapter()->extraMapExtensions.begin(),
                          GetEditorFormatAdapter()->extraMapExtensions.end(),
                          [&path](const std::string &extraExt) {
                              return LowercaseName(extraExt) == FileExtensionLower(path);
                          })))
    {
        std::vector<uint8_t> bytes;

        if (!assets.ReadFile(path, bytes))
        {
            error = "cannot find BSP asset " + path;
            return false;
        }

        ok = LoadEditorSceneBspMemory(bytes, path, palette, outScene, error, options);
    }
    else
    {
        ok = LoadEditorScene(path, palette, outScene, error, options);
    }

    if (ok)
    {
        SplitEditorSceneOverlayInstances(outScene);
        BuildEditorSceneSurfaceIslands(outScene);
    }
    return ok;
}

std::filesystem::path CanonicalOrLexicalPath(const std::filesystem::path &path)
{
    std::error_code ec;
    const std::filesystem::path canon = std::filesystem::weakly_canonical(path, ec);
    return ec ? path.lexically_normal() : canon;
}

void MountDirectoryIfNew(EditorAssetSource &assets, const std::filesystem::path &dir,
                         std::vector<std::filesystem::path> &mounted)
{
    std::error_code ec;

    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
    {
        return;
    }

    const std::filesystem::path canon = CanonicalOrLexicalPath(dir);

    if (std::find(mounted.begin(), mounted.end(), canon) != mounted.end())
    {
        return;
    }

    mounted.push_back(canon);
    MountEditorGameDirectory(assets, dir.string());
}

bool IsDefaultEditorScenePath(const std::string &scenePath)
{
    if (scenePath.empty())
    {
        return true;
    }

    const std::string filename =
        LowercaseName(std::filesystem::path(scenePath).filename().string());
    return filename == "editor_scene.obj";
}

void InitBrowserDirectory(std::string &dir, char *input, size_t inputSize,
                          const std::string &scenePath, const std::string &gamePath,
                          const std::string &defaultGameDir)
{
    std::error_code ec;

    if (!dir.empty() && std::filesystem::is_directory(dir, ec))
    {
        std::snprintf(input, inputSize, "%s", dir.c_str());
        return;
    }

    if (!IsDefaultEditorScenePath(scenePath))
    {
        const std::filesystem::path p = std::filesystem::path(scenePath).parent_path();

        if (!p.empty() && std::filesystem::is_directory(p, ec))
        {
            dir = std::filesystem::absolute(p, ec).lexically_normal().string();
        }
    }

    if (dir.empty() && !gamePath.empty() && std::filesystem::is_directory(gamePath, ec))
    {
        dir = std::filesystem::absolute(gamePath, ec).lexically_normal().string();
    }

    if (dir.empty() && !defaultGameDir.empty() && std::filesystem::is_directory(defaultGameDir, ec))
    {
        dir = std::filesystem::absolute(defaultGameDir, ec).lexically_normal().string();
    }

    if (dir.empty())
    {
        dir = std::filesystem::current_path(ec).string();
    }

    std::snprintf(input, inputSize, "%s", dir.c_str());
}

void MountAdapterGameBaseDirs(EditorAssetSource &assets, const std::filesystem::path &modPath,
                              std::vector<std::filesystem::path> &mounted)
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (adapter == nullptr)
    {
        return;
    }
    for (const std::string &baseDir : adapter->extraBaseGameDirs)
    {
        MountDirectoryIfNew(assets, modPath.parent_path() / baseDir, mounted);
        MountDirectoryIfNew(assets, modPath.parent_path().parent_path() / baseDir, mounted);
    }
}

} // namespace

void EditorApp::RebuildAssetMounts()
{
    m_assets.Clear();
    m_palette.clear();

    std::error_code ec;

    if (!m_gamePath.empty())
    {
        std::vector<std::filesystem::path> mountedDirs;
        const std::filesystem::path modPath = std::filesystem::path(m_gamePath).lexically_normal();

        MountDirectoryIfNew(m_assets, modPath, mountedDirs);
        MountDirectoryIfNew(m_assets, modPath.parent_path() / "id1", mountedDirs);
        MountDirectoryIfNew(m_assets, modPath.parent_path().parent_path() / "id1", mountedDirs);
        MountAdapterGameBaseDirs(m_assets, modPath, mountedDirs);

        if (!m_initialGamePath.empty())
        {
            MountDirectoryIfNew(m_assets, std::filesystem::path(m_initialGamePath).lexically_normal(),
                                mountedDirs);
        }
    }

    if (!m_scenePath.empty() && (std::filesystem::exists(m_scenePath, ec) || m_gamePath.empty()))
    {
        MountSceneAncestors(m_assets, m_scenePath);
    }

    std::vector<uint8_t> palette;
    const bool hasZipPack = std::any_of(m_assets.Archives().begin(), m_assets.Archives().end(),
                                        [](const std::string &a) { return HasZipPackExtension(a); });

    if (m_assets.ReadFile("gfx/palette.lmp", palette) && palette.size() >= 768)
    {
        m_palette.assign(palette.begin(), palette.begin() + 768);
    }
    else if (!hasZipPack && (!m_gamePath.empty() || !m_scenePath.empty()))
    {
        PrintMessage("palette gfx/palette.lmp not found, using BSP embedded palettes", this);
    }

    m_textureBrowserCatalogBuilt = false;
    RebuildMapCatalog();
    RebuildModelCatalog();
    RefreshDiscoveredMods();
}

void EditorApp::RebuildMapCatalog()
{
    m_mapCatalog.clear();
    m_selectedCatalogMap = -1;

    std::vector<EditorAssetCatalogEntry> entries;

    if (!m_gamePath.empty())
    {
        EditorAssetSource modOnlyAssets;
        MountEditorGameDirectory(modOnlyAssets, m_gamePath);
        modOnlyAssets.ListMapAssets(entries);
    }
    else
    {
        m_assets.ListMapAssets(entries);
    }

    const std::string activeKey = m_scenePath.empty() ? std::string() : LevelKeyFromPath(m_scenePath);

    for (size_t i = 0; i < entries.size(); i++)
    {
        const EditorAssetCatalogEntry &entry = entries[i];
        MapCatalogItem item;
        item.levelKey = LevelKeyFromPath(entry.path);
        item.path = entry.path;
        item.source = entry.source;
        item.isBrushSubmodel = item.levelKey.rfind("b_", 0) == 0;
        m_mapCatalog.push_back(std::move(item));

        if (!activeKey.empty() && m_mapCatalog.back().levelKey == activeKey &&
            m_selectedCatalogMap < 0)
        {
            m_selectedCatalogMap = int32_t(i);
        }
    }

    if (m_selectedCatalogMap < 0 && !m_mapCatalog.empty())
    {
        for (size_t i = 0; i < m_mapCatalog.size(); i++)
        {
            if (!m_mapCatalog[i].isBrushSubmodel)
            {
                m_selectedCatalogMap = int32_t(i);
                break;
            }
        }
        if (m_selectedCatalogMap < 0)
        {
            m_selectedCatalogMap = 0;
        }
    }

    RefreshMapCatalogSavedFlags();
    PrintMessage(("maps: " + std::to_string(m_mapCatalog.size()) + " map asset(s) discovered").c_str(),
                 this);
}

namespace
{

constexpr uint64_t kPreviewModelUniqueId = 0x70000001ULL;
constexpr uint64_t kPreviewLightUniqueId = kEditorPreviewLightUniqueID;
constexpr float kPreviewWorldRadius = 6.5f;

void ComputePreviewOrbitRotation(const EditorCameraBasis &cam, float yaw, float pitch,
                                 float outRotation[3][3])
{
    ComputeEntityFxOrbitRotation(cam, yaw, pitch, outRotation);
}

uint32_t ResolvePreviewModelCluster(const EditorScene &scene, const float worldCenter[3],
                                    const float cameraPosition[3])
{
    uint32_t cluster = ResolveEditorLightCluster(scene, worldCenter);
    if (cluster == 0 || cluster == QR_CLUSTER_NONE)
    {
        cluster = ResolveEditorLightCluster(scene, cameraPosition);
    }
    return cluster == QR_CLUSTER_NONE ? 0 : cluster;
}

float ComputePreviewDistance(const EditorCameraBasis &cam, float zoom)
{
    const float clampedZoom = std::clamp(zoom, 0.10f, 12.0f);
    const float baseDist = kPreviewWorldRadius / (0.48f * std::max(cam.tanHalfFovY, 0.2f));
    return std::max(0.8f, baseDist / clampedZoom);
}

} // namespace

void EditorApp::RebuildModelCatalog()
{
    m_modelCatalog.clear();
    m_selectedModelCatalog = -1;
    m_assets.ListModelAssets(m_modelCatalog);

    if (!m_previewModelPath.empty())
    {
        const std::string needle = LowercaseName(m_previewModelPath);
        for (size_t i = 0; i < m_modelCatalog.size(); i++)
        {
            if (LowercaseName(m_modelCatalog[i].path) == needle)
            {
                m_selectedModelCatalog = int32_t(i);
                break;
            }
        }
    }

    PrintMessage(("models: " + std::to_string(m_modelCatalog.size()) + " model asset(s) discovered")
                     .c_str(),
                 this);
}

bool EditorApp::IsModelPreviewActive() const
{
    const bool effectsEntityTab =
        m_editorMode == EditorMode::Effects && IsEditorEffectsEntityTab(m_effectsTab);
    const bool modeWantsModel =
        (m_editorMode == EditorMode::Material && m_materialTab == 1) ||
        m_editorMode == EditorMode::Physics || effectsEntityTab;
    return m_sceneLoaded && modeWantsModel && m_previewModelLoaded &&
           !m_previewModel.frames.empty() &&
           (!m_previewModel.skins.empty() || m_previewModel.hasMultiSections) && !m_choosingMode;
}

bool EditorApp::IsPreviewStageActive() const
{
    return IsModelPreviewActive() || IsEntityFxPreviewActive();
}

bool EditorApp::IsPreviewAutoRotateEnabled() const
{
    return m_editorMode == EditorMode::Effects ? m_entityFx.previewAutoRotate : m_previewAutoRotate;
}

bool EditorApp::IsModelOrbitMode() const
{
    return IsPreviewStageActive() && m_showPanel && !HasModalOpen();
}

void EditorApp::ResetPreviewView()
{
    m_previewYaw = -0.35f;
    m_previewPitch = 0.12f;
    m_previewZoom = 1.0f;
    m_previewPan[0] = 0.0f;
    m_previewPan[1] = 0.0f;
}

int32_t EditorApp::EnsurePreviewSkinTexture(const EditorTexture &skin)
{
    const std::string key = NormalizeAssetKey(skin.name);
    if (key.empty())
    {
        return -1;
    }

    if (const int32_t existing = TextureIndexByName(key); existing >= 0)
    {
        return existing;
    }

    const int32_t newIndex = int32_t(m_scene.textures.size());
    EditorTexture copy = skin;
    copy.isExternal = true;
    m_scene.textures.push_back(std::move(copy));

    QrMaterial material = QR_NO_MATERIAL;
    EditorMaterialEmission emission;
    if (m_instance != nullptr)
    {
        EditorSceneRuntime::CreatePoolMaterial(m_instance, m_scene.textures.back(), material,
                                               emission);
    }

    m_textureMaterials.push_back(material);
    m_textureEmissions.push_back(emission);
    m_textureIndexByName.emplace(key, newIndex);
    return newIndex;
}

int32_t EditorApp::EnsureModelSkinMaterial(const std::string &skinName)
{
    if (const int32_t existing = m_materials.IndexOf(skinName); existing >= 0)
    {
        return existing;
    }

    const int32_t idx = m_materials.Ensure(skinName);
    EditorMaterialParams params = m_runtime.DefaultMaterialParamsFor(skinName, &m_assets);
    if (!m_materialsDocument.ReadMaterial(skinName, params))
    {
        m_baseMaterialsDocument.ReadMaterial(skinName, params);
    }
    m_materials.At(size_t(idx)) = params;
    m_undoHistory.RegisterInitialMaterialIfAbsent(skinName, params);

    const int32_t baseIdx = m_baselineMaterials.Ensure(skinName);
    m_baselineMaterials.At(size_t(baseIdx)) = params;
    return idx;
}

int32_t EditorApp::EnsureExtraMaterial(const EditorExtraMaterialEntry &entry)
{
    return EnsureModelSkinMaterial(entry.materialName);
}

void EditorApp::RebuildExtraMaterialCatalog()
{
    m_extraMaterialCatalog.clear();
    m_extraMaterialCategories.clear();
    m_extraMaterialPreviewByName.clear();

    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (adapter != nullptr && adapter->populateMaterialCatalog != nullptr)
    {
        adapter->populateMaterialCatalog(m_assets, m_scene, m_extraMaterialCatalog);
        NormalizeAndSortExtraMaterialCatalog(m_extraMaterialCatalog, m_extraMaterialCategories);
    }
    for (const EditorExtraMaterialEntry &entry : m_extraMaterialCatalog)
    {
        if (!entry.previewTexture.empty())
        {
            m_extraMaterialPreviewByName.emplace(LowercaseName(entry.materialName),
                                                 entry.previewTexture);
        }
    }
    if (m_extraMaterialCategories.empty() ||
        m_matExtraCategoryFilter >= int32_t(m_extraMaterialCategories.size()))
    {
        m_matExtraCategoryFilter = 0;
    }
    if (m_extraMaterialCatalog.empty())
    {
        m_selectedExtraMaterial = -1;
        m_matSourceMode = 0;
    }
    else if (m_selectedExtraMaterial < 0 ||
             size_t(m_selectedExtraMaterial) >= m_extraMaterialCatalog.size())
    {
        m_selectedExtraMaterial = 0;
    }
}

std::string EditorApp::FindExtraMaterialPreviewTexture(const std::string &matName) const
{
    const std::string key = LowercaseName(NormalizeEditorAssetPath(matName));
    if (const auto it = m_extraMaterialPreviewByName.find(key);
        it != m_extraMaterialPreviewByName.end())
    {
        return it->second;
    }
    return {};
}

int32_t EditorApp::ResolveMaterialTextureWithCatalogFallback(const std::string &name)
{
    if (name.empty())
    {
        return -1;
    }
    int32_t idx = ResolveOrLoadTexture(name);
    if (idx >= 0)
    {
        return idx;
    }
    const std::string preview = FindExtraMaterialPreviewTexture(name);
    if (!preview.empty())
    {
        idx = ResolveOrLoadTexture(preview);
    }
    return idx;
}

int32_t EditorApp::ResolveMaterialDiffuseTexture(const std::string &matName,
                                                 const EditorMaterialParams &params)
{
    if (!params.baseTexture.empty())
    {
        const int32_t baseIdx = ResolveOrLoadTexture(params.baseTexture);
        if (baseIdx >= 0)
        {
            return baseIdx;
        }
    }
    return ResolveMaterialTextureWithCatalogFallback(matName);
}

int32_t EditorApp::ActivePreviewSkinCount() const
{
    if (m_previewModel.hasMultiSections)
    {
        return int32_t(m_previewModel.skinPresets.size());
    }
    return int32_t(m_previewModel.skins.size());
}

const char *EditorApp::ActivePreviewSkinName(int32_t index) const
{
    if (m_previewModel.hasMultiSections)
    {
        if (index >= 0 && size_t(index) < m_previewModel.skinPresets.size())
        {
            return m_previewModel.skinPresets[size_t(index)].name.c_str();
        }
        return "default";
    }
    if (index >= 0 && size_t(index) < m_previewModel.skins.size())
    {
        return m_previewModel.skins[size_t(index)].name.c_str();
    }
    return "";
}

std::string EditorApp::ActivePreviewSectionMaterialName(
    const EditorPreviewModelSection &section) const
{
    if (m_previewModel.hasMultiSections && !m_previewModel.skinPresets.empty())
    {
        const size_t skinIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelSkin)), 0,
                                                  m_previewModel.skinPresets.size() - 1);
        const auto &map = m_previewModel.skinPresets[skinIdx].surfaceMaterials;
        const auto it = map.find(LowercaseName(section.surfaceName));
        if (it != map.end() && !it->second.empty())
        {
            return it->second;
        }
    }
    return section.materialName;
}

void EditorApp::SelectPreviewModelSection(int32_t sectionIndex)
{
    if (!m_previewModelLoaded || !m_previewModel.hasMultiSections || m_previewModel.frames.empty())
    {
        m_previewModelSection = 0;
        return;
    }

    const size_t frameIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                               m_previewModel.frames.size() - 1);
    const auto &sections = m_previewModel.frames[frameIdx].sections;
    if (sections.empty())
    {
        m_previewModelSection = 0;
        m_previewMaterialIndex = -1;
        return;
    }

    m_previewModelSection = std::clamp(sectionIndex, 0, int32_t(sections.size()) - 1);
    const std::string matName =
        ActivePreviewSectionMaterialName(sections[size_t(m_previewModelSection)]);
    m_previewMaterialIndex = matName.empty() ? -1 : EnsureModelSkinMaterial(matName);
    m_selectedLumaBlock = 0;
    m_selectedGlossBlock = 0;
    m_selectedSssBlock = 0;
}

void EditorApp::SelectPreviewModelSkin(int32_t skinIndex)
{
    if (!m_previewModelLoaded)
    {
        m_previewModelSkin = 0;
        m_previewMaterialIndex = -1;
        return;
    }

    if (m_previewModel.hasMultiSections)
    {
        const int32_t count = ActivePreviewSkinCount();
        m_previewModelSkin = count > 0 ? std::clamp(skinIndex, 0, count - 1) : 0;
        SelectPreviewModelSection(m_previewModelSection);
        return;
    }

    if (m_previewModel.skins.empty())
    {
        m_previewModelSkin = 0;
        m_previewMaterialIndex = -1;
        return;
    }

    m_previewModelSkin =
        std::clamp(skinIndex, 0, int32_t(m_previewModel.skins.size()) - 1);
    const std::string &skinName = m_previewModel.skins[size_t(m_previewModelSkin)].name;
    m_previewMaterialIndex = EnsureModelSkinMaterial(skinName);
    m_selectedLumaBlock = 0;
    m_selectedGlossBlock = 0;
    m_selectedSssBlock = 0;
}

bool EditorApp::SelectPreviewModel(int32_t catalogIndex)
{
    if (catalogIndex < 0 || size_t(catalogIndex) >= m_modelCatalog.size())
    {
        return false;
    }

    const std::string &modelPath = m_modelCatalog[size_t(catalogIndex)].path;
    EditorPreviewModel loaded;
    std::string error;

    if (!LoadEditorPreviewModel(modelPath, m_assets, m_palette.empty() ? nullptr : m_palette.data(),
                                loaded, error))
    {
        PrintMessage(("preview model failed: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    for (const EditorTexture &skin : loaded.skins)
    {
        EnsurePreviewSkinTexture(skin);
        EnsureModelSkinMaterial(skin.name);
    }
    for (const EditorTexture &tex : loaded.surfaceTextures)
    {
        EnsurePreviewSkinTexture(tex);
        EnsureModelSkinMaterial(tex.name);
    }
    for (const EditorPreviewModelSkinPreset &preset : loaded.skinPresets)
    {
        for (const auto &kv : preset.surfaceMaterials)
        {
            if (!kv.second.empty())
            {
                EnsureModelSkinMaterial(kv.second);
            }
        }
    }

    m_previewModel = std::move(loaded);
    m_previewModelLoaded = true;
    m_selectedModelCatalog = catalogIndex;
    m_previewModelPath = modelPath;
    m_previewModelFrame = 0;
    m_previewModelSection = 0;
    SelectPreviewModelSkin(0);
    ResetPreviewView();
    m_physics.previewModelColliderCache = {};
    m_physics.previewModelColliderKey.clear();
    m_physics.evalDirty = true;
    if (m_editorMode == EditorMode::Physics)
    {
        SyncPhysicsPresetForCurrentModel();
    }

    PrintMessage(("preview model: " + modelPath + " (" +
                  std::to_string(ActivePreviewSkinCount()) + " skins, " +
                  std::to_string(m_previewModel.frames.size()) + " frames)")
                     .c_str(),
                 this);
    m_previewSubFrame = 0;
    m_previewAnimTime = 0.0f;
    return true;
}

namespace
{

std::string NormalizeModelLookupKey(std::string_view raw)
{
    std::string s = LowercaseName(NormalizeEditorAssetPath(raw));
    if (s.rfind("skins/", 0u) == 0u)
    {
        s.erase(0u, 6u);
    }
    if (s.size() > 5u && s.compare(s.size() - 5u, 5u, ".skin") == 0)
    {
        s.resize(s.size() - 5u);
    }
    return s;
}

} // namespace

namespace
{

int32_t FindModelCatalogEntryIndex(const std::vector<EditorAssetCatalogEntry> &catalog,
                                   const std::string &wantLower)
{
    for (size_t i = 0u; i < catalog.size(); ++i)
    {
        if (LowercaseName(NormalizeEditorAssetPath(catalog[i].path)) == wantLower)
        {
            return int32_t(i);
        }
    }
    return -1;
}

} // namespace

bool EditorApp::LoadStandalonePreviewModel(const std::string &modelPath)
{
    EditorPreviewModel loaded;
    std::string error;
    if (!LoadEditorPreviewModel(modelPath, m_assets,
                                m_palette.empty() ? nullptr : m_palette.data(), loaded, error))
    {
        PrintMessage(("preview model failed: " + error).c_str(), this);
        Notify(error);
        return false;
    }
    for (const EditorTexture &skin : loaded.skins)
    {
        EnsurePreviewSkinTexture(skin);
        EnsureModelSkinMaterial(skin.name);
    }
    for (const EditorTexture &tex : loaded.surfaceTextures)
    {
        EnsurePreviewSkinTexture(tex);
        EnsureModelSkinMaterial(tex.name);
    }
    for (const EditorPreviewModelSkinPreset &preset : loaded.skinPresets)
    {
        for (const auto &kv : preset.surfaceMaterials)
        {
            if (!kv.second.empty())
            {
                EnsureModelSkinMaterial(kv.second);
            }
        }
    }
    m_previewModel = std::move(loaded);
    m_previewModelLoaded = true;
    m_selectedModelCatalog = -1;
    m_previewModelPath = modelPath;
    m_previewModelFrame = 0;
    m_previewModelSection = 0;
    m_previewSubFrame = 0;
    m_previewAnimTime = 0.0f;
    SelectPreviewModelSkin(0);
    ResetPreviewView();
    return true;
}

void EditorApp::ApplyPreviewModelAnimAndSkin(const std::string &animName,
                                             const std::string &skinName)
{
    if (!animName.empty())
    {
        const std::string wantAnim = LowercaseName(animName);
        for (size_t i = 0u; i < m_previewModel.frames.size(); ++i)
        {
            if (LowercaseName(m_previewModel.frames[i].name) == wantAnim)
            {
                m_previewModelFrame = int32_t(i);
                break;
            }
        }
    }
    if (!skinName.empty() && !m_previewModel.skinPresets.empty())
    {
        const std::string wantExact = LowercaseName(NormalizeEditorAssetPath(skinName));
        const std::string wantNorm = NormalizeModelLookupKey(skinName);
        for (size_t i = 0u; i < m_previewModel.skinPresets.size(); ++i)
        {
            const std::string presetLower =
                LowercaseName(NormalizeEditorAssetPath(m_previewModel.skinPresets[i].name));
            if (presetLower == wantExact || NormalizeModelLookupKey(presetLower) == wantNorm)
            {
                SelectPreviewModelSkin(int32_t(i));
                break;
            }
        }
    }
}

bool EditorApp::SelectPreviewModelByPath(const std::string &modelPath, const std::string &skinName,
                                         const std::string &animName)
{
    if (modelPath.empty())
    {
        return false;
    }
    const std::string want = LowercaseName(NormalizeEditorAssetPath(modelPath));
    const int32_t catalogIndex = FindModelCatalogEntryIndex(m_modelCatalog, want);
    const bool loaded = catalogIndex >= 0 ? SelectPreviewModel(catalogIndex)
                                          : LoadStandalonePreviewModel(modelPath);
    if (!loaded)
    {
        return false;
    }
    ApplyPreviewModelAnimAndSkin(animName, skinName);
    m_previewSubFrame = 0;
    m_previewAnimTime = 0.0f;
    return true;
}

bool EditorApp::SelectLevelEntityPart(int32_t entityIndex, int32_t partIndex)
{
    if (entityIndex < 0 || size_t(entityIndex) >= m_scene.levelEntities.size())
    {
        return false;
    }
    const EditorLevelEntity &ent = m_scene.levelEntities[size_t(entityIndex)];
    if (ent.parts.empty())
    {
        return false;
    }
    const int32_t clampedPart = std::clamp(partIndex, 0, int32_t(ent.parts.size()) - 1);
    m_selectedLevelEntity = entityIndex;
    m_selectedLevelEntityPart = clampedPart;
    const EditorLevelEntityPart &part = ent.parts[size_t(clampedPart)];
    if (part.modelPath.empty())
    {
        return false;
    }
    return SelectPreviewModelByPath(part.modelPath, part.skinName, part.animName);
}

void EditorApp::FocusCameraOnLevelEntity(int32_t entityIndex)
{
    if (entityIndex < 0 || size_t(entityIndex) >= m_scene.levelEntities.size())
    {
        return;
    }
    const EditorLevelEntity &ent = m_scene.levelEntities[size_t(entityIndex)];
    const float cosPitch = std::cos(m_cameraPitch);
    const float forward[3] = {
        cosPitch * std::cos(m_cameraYaw),
        cosPitch * std::sin(m_cameraYaw),
        std::sin(m_cameraPitch),
    };
    constexpr float kFocusDist = 140.0f;
    for (int a = 0; a < 3; ++a)
    {
        m_cameraPosition[a] = ent.origin[a] - forward[a] * kFocusDist;
        m_pickPoint[a] = ent.origin[a];
    }
    m_hasPickPoint = true;
    m_pickCluster = ResolveEditorLightCluster(m_scene, ent.origin);
}

int32_t EditorApp::FindBoundLightIndexForEntityName(const std::string &entityName)
{
    if (entityName.empty())
    {
        return -1;
    }
    const std::string target = LowercaseName(entityName);
    auto search = [&](const std::vector<EditorLight> &lights) -> int32_t {
        for (size_t i = 0u; i < lights.size(); ++i)
        {
            if (!lights[i].entityName.empty() && LowercaseName(lights[i].entityName) == target)
            {
                return int32_t(i);
            }
        }
        return -1;
    };
    int32_t idx = search(m_scene.lights);
    if (idx < 0 && !m_scene.bspLightsExtracted)
    {
        EnsureBspLightsExtracted();
        idx = search(m_scene.lights);
    }
    return idx;
}

void EditorApp::ComputePreviewStageCenterAndRotation(float outCenter[3],
                                                     float outRotation[3][3]) const
{
    const EditorCameraBasis cam = CameraBasis();
    const float clientW = cam.viewportWidth > 1.0f ? cam.viewportWidth : 1.0f;
    const float viewportW = (m_panelVisible && m_panelLeft > 64.0f) ? m_panelLeft : clientW;
    const float ndcX = ((0.5f * viewportW) / clientW) * 2.0f - 1.0f;
    const float dist = ComputePreviewDistance(cam, m_previewZoom);
    const float rightOffset = ndcX * dist * cam.tanHalfFovX + m_previewPan[0];
    const float upOffset = m_previewPan[1];

    for (int axis = 0; axis < 3; axis++)
    {
        outCenter[axis] = cam.origin[axis] + cam.forward[axis] * dist +
                          cam.right[axis] * rightOffset + cam.up[axis] * upOffset;
    }

    ComputePreviewOrbitRotation(cam, m_previewYaw, m_previewPitch, outRotation);
}

void EditorApp::ComputePreviewPose(float outCenter[3], float &outScale,
                                     float outRotation[3][3]) const
{
    ComputePreviewStageCenterAndRotation(outCenter, outRotation);
    const float radius = ComputeStablePreviewModelRadius(m_previewModel);
    outScale = kPreviewWorldRadius / radius;
}

EntityFxPreviewFrame EditorApp::ComputeEntityFxPreviewFrame() const
{
    float centerUnits[3] = {};
    float modelScale = 1.0f;
    float rotation[3][3] = {};
    float frameCenterRaw[3] = {};
    const bool hasModel = ShouldRenderEntityFxPreviewModel();
    ComputePreviewStageCenterAndRotation(centerUnits, rotation);
    if (hasModel)
    {
        const float radius = ComputeStablePreviewModelRadius(m_previewModel);
        modelScale = kPreviewWorldRadius / radius;
        if (!m_previewModel.frames.empty())
        {
            const size_t frameIdx = std::clamp<size_t>(
                size_t(std::max(0, m_previewModelFrame)), 0u, m_previewModel.frames.size() - 1u);
            std::copy_n(m_previewModel.frames[frameIdx].center, 3, frameCenterRaw);
        }
    }
    else
    {
        const float refRadius =
            m_entityFx.nativeReferenceRadiusUnits > 1e-3f ? m_entityFx.nativeReferenceRadiusUnits
                                                          : 16.0f;
        modelScale = kPreviewWorldRadius / refRadius;
    }
    return BuildEntityFxPreviewFrame(centerUnits, modelScale, rotation, frameCenterRaw,
                                     m_entityFx.previewMotionOffsetUnits, hasModel);
}

QrMaterial EditorApp::ResolvePreviewMaterial(const std::string &skinName,
                                             const EditorMaterialParams &params,
                                             bool forceEnvBase)
{
    const auto resolve = [this](const std::string &n) {
        return m_runtime.ResolveOrLoadTexture(m_instance, m_assets, n, false);
    };

    const QrMaterial baked = m_previewMaterialBakes.Get(m_instance, skinName, params, m_scene,
                                                        m_textureMaterials, resolve, forceEnvBase);

    if (baked != QR_NO_MATERIAL)
    {
        return baked;
    }

    int32_t index = ResolveOrLoadTexture(params.baseTexture);
    if (index < 0)
    {
        index = m_runtime.ResolveOrLoadTexture(m_instance, m_assets, skinName, true);
    }

    if (index >= 0 && size_t(index) < m_textureMaterials.size() &&
        m_textureMaterials[size_t(index)] != QR_NO_MATERIAL)
    {
        return m_textureMaterials[size_t(index)];
    }

    return m_material;
}

namespace
{

void ApplyPreviewPoseTransform(const float rotation[3][3], float scale,
                               const float worldCenter[3], QrGeometryUploadInfo &upload)
{
    for (int row = 0; row < 3; row++)
    {
        for (int col = 0; col < 3; col++)
        {
            upload.transform.matrix[row][col] = rotation[row][col] * scale;
        }
        upload.transform.matrix[row][3] = worldCenter[row];
    }
}

void TransformPreviewVerticesToWorld(const float rotation[3][3], float scale,
                                     const float worldCenter[3], std::vector<QrVertex> &verts)
{
    for (QrVertex &v : verts)
    {
        const float lx = v.position[0];
        const float ly = v.position[1];
        const float lz = v.position[2];
        for (int row = 0; row < 3; row++)
        {
            v.position[row] = worldCenter[row] +
                              scale * (rotation[row][0] * lx + rotation[row][1] * ly +
                                       rotation[row][2] * lz);
        }

        const float nx = v.normal[0];
        const float ny = v.normal[1];
        const float nz = v.normal[2];
        float wn[3] = {};
        for (int row = 0; row < 3; row++)
        {
            wn[row] = rotation[row][0] * nx + rotation[row][1] * ny + rotation[row][2] * nz;
        }
        const float nlen = std::sqrt(wn[0] * wn[0] + wn[1] * wn[1] + wn[2] * wn[2]);
        if (nlen > 1.0e-6f)
        {
            v.normal[0] = wn[0] / nlen;
            v.normal[1] = wn[1] / nlen;
            v.normal[2] = wn[2] / nlen;
        }
    }
}

struct PreviewSectionUploadPose
{
    uint32_t cluster = 0;
    int32_t skinIndex = 0;
    float scale = 1.0f;
    float rotation[3][3] = {};
    float worldCenter[3] = {};
};

std::string ResolveSectionMaterialForPreset(const EditorPreviewModel &model,
                                            const EditorPreviewModelSection &sec, int32_t skinIndex)
{
    if (model.skinPresets.empty())
    {
        return sec.materialName;
    }
    const size_t clampedSkin =
        std::clamp<size_t>(size_t(std::max(0, skinIndex)), 0, model.skinPresets.size() - 1);
    const auto &map = model.skinPresets[clampedSkin].surfaceMaterials;
    std::string surfLower = sec.surfaceName;
    for (char &ch : surfLower)
    {
        ch = static_cast<char>(std::tolower(static_cast<unsigned char>(ch)));
    }
    const auto it = map.find(surfLower);
    return (it != map.end() && !it->second.empty()) ? it->second : sec.materialName;
}

struct PreviewSectionUploadContext
{
    QrInstance instance = nullptr;
    const EditorPreviewModel *model = nullptr;
    const PreviewSectionUploadPose *pose = nullptr;
    const EditorCameraBasis *cam = nullptr;
    float timeSeconds = 0.0f;
    const EditorMaterialTable *materials = nullptr;
    QrMaterial cutoutBackingMaterial = QR_NO_MATERIAL;
    const std::function<QrMaterial(const std::string &, const EditorMaterialParams &, bool)>
        *resolveMat = nullptr;
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> *resolveOverlayMat =
        nullptr;
    const std::function<bool(QrMaterial)> *hasMaterialEmission = nullptr;
    uint64_t baseUniqueId = 0x70000000u;
    uint64_t baseBackingUniqueId = 0x71000000u;
};

struct PreviewSectionState
{
    size_t secIndex = 0;
    std::string matName;
    EditorMaterialParams params;
    bool promoteOverlayToTraced = false;
    bool baseStageDisabled = false;
    bool hasEnabledUnderlay = false;
};

struct PreviewOverlaySliceRange
{
    size_t firstStage = 0;
    size_t endStage = 0;
    float normalOffset = 0.0f;
    bool cutoutUnderlay = false;
};

bool HasPreviewMaterialEmission(const EditorMaterialBakes &previewBakes,
                                const EditorSceneRuntime &runtime, QrMaterial mat)
{
    return previewBakes.EmissionOf(mat).valid || runtime.MaterialEmissionOf(mat).valid;
}

void ClearPreviewEmissionIfUnmasked(const EditorMaterialBakes &previewBakes,
                                    const EditorSceneRuntime &runtime,
                                    const EditorMaterialParams &params,
                                    QrGeometryUploadInfo &upload)
{
    if (!HasEditorUniformFullTextureEmissive(params) &&
        !HasPreviewMaterialEmission(previewBakes, runtime,
                                    upload.geomMaterial.layerMaterials[0]))
    {
        upload.defaultEmission = 0.0f;
    }
}

void UploadPreviewTracedSection(const PreviewSectionUploadContext &ctx,
                                const EditorPreviewModelSection &sec,
                                const PreviewSectionState &state, std::vector<QrVertex> &verts)
{
    const PreviewSectionUploadPose &pose = *ctx.pose;
    const bool isEnvBase =
        sec.baseStageIndex < sec.stages.size() && sec.stages[sec.baseStageIndex].isEnvironment;
    QrGeometryUploadInfo upload = {};
    upload.uniqueID = ctx.baseUniqueId + uint64_t(state.secIndex);
    upload.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT |
                   (sec.hasAuthoredNormals ? 0u : QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    upload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    upload.vertexCount = uint32_t(verts.size());
    upload.pVertices = verts.data();
    upload.indexCount = uint32_t(sec.indices.size());
    upload.pIndices = sec.indices.data();
    upload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = (*ctx.resolveMat)(state.matName, state.params, isEnvBase);
    ApplyEditorMaterial(state.params,
                        sec.alphaTested ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                                        : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE,
                        upload);
    if (!HasEditorUniformFullTextureEmissive(state.params) &&
        ctx.hasMaterialEmission != nullptr &&
        !(*ctx.hasMaterialEmission)(upload.geomMaterial.layerMaterials[0]))
    {
        upload.defaultEmission = 0.0f;
    }
    ApplyPreviewPoseTransform(pose.rotation, pose.scale, pose.worldCenter, upload);
    EditorMetersGeometryTransformOnly(upload);
    qrUploadGeometry(ctx.instance, &upload);

    if (!state.hasEnabledUnderlay || ctx.cutoutBackingMaterial == QR_NO_MATERIAL)
    {
        return;
    }
    std::vector<QrVertex> backingVerts = verts;
    OffsetEditorVerticesAlongSmoothNormals(backingVerts, sec.indices, -1.6f);
    QrGeometryUploadInfo backingUpload = {};
    backingUpload.uniqueID = ctx.baseBackingUniqueId + uint64_t(state.secIndex);
    backingUpload.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT |
                          (sec.hasAuthoredNormals ? 0u : QR_GEOMETRY_UPLOAD_GENERATE_NORMALS_BIT);
    backingUpload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    backingUpload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    backingUpload.passThroughType = QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    backingUpload.vertexCount = uint32_t(backingVerts.size());
    backingUpload.pVertices = backingVerts.data();
    backingUpload.indexCount = uint32_t(sec.indices.size());
    backingUpload.pIndices = sec.indices.data();
    backingUpload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    backingUpload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    backingUpload.texCoordScale[0] = 1.0f;
    backingUpload.texCoordScale[1] = 1.0f;
    backingUpload.defaultRoughness = 0.9f;
    backingUpload.geomMaterial.layerMaterials[0] = ctx.cutoutBackingMaterial;
    ApplyPreviewPoseTransform(pose.rotation, pose.scale, pose.worldCenter, backingUpload);
    EditorMetersGeometryTransformOnly(backingUpload);
    qrUploadGeometry(ctx.instance, &backingUpload);
}

void UploadPreviewSectionOverlaySlice(const PreviewSectionUploadContext &ctx,
                                      const EditorPreviewModelSection &sec,
                                      const PreviewSectionState &state,
                                      const std::vector<QrVertex> &verts,
                                      const PreviewOverlaySliceRange &slice)
{
    if (slice.firstStage >= slice.endStage)
    {
        return;
    }
    std::vector<QrVertex> overlayVerts = verts;
    std::vector<uint32_t> overlayIndices = sec.indices;
    if (slice.normalOffset != 0.0f)
    {
        OffsetEditorVerticesAlongSmoothNormals(overlayVerts, overlayIndices, slice.normalOffset);
    }
    TransformPreviewVerticesToWorld(ctx.pose->rotation, ctx.pose->scale, ctx.pose->worldCenter,
                                    overlayVerts);
    DeformEditorAutoSpriteVertices(overlayVerts, overlayIndices, sec.autoSprite, sec.autoSprite2,
                                   *ctx.cam);

    EditorOverlayUploadInput input;
    input.cutoutUnderlay = slice.cutoutUnderlay;
    input.tracedBase = sec.tracedBase;
    input.metallicEnvBase = sec.metallicEnvBase;
    input.suppressEnvironmentStages = EditorMaterialSuppressesEnvironmentStages(state.params);
    input.promotedOverlayToTraced =
        state.promoteOverlayToTraced &&
        !(state.params.type == EditorMaterialType::Water && state.params.waterKeepOverlays);
    input.surfaceLight = sec.surfaceLight;
    input.colorScale = state.params.baseFactor;
    input.alphaScale =
        (state.params.type == EditorMaterialType::Glass) ? state.params.transparency : 1.0f;
    input.disabledStagesMask = state.params.disabledStagesMask;
    input.baseTextureOverride = state.params.baseTexture;
    input.alphaMatteMode = state.params.alphaMatteMode;
    input.alphaMatteThreshold = state.params.alphaMatteThreshold;
    input.alphaMatteSoftness = state.params.alphaMatteSoftness;
    input.texCoordScale[0] = state.params.textureScaleU;
    input.texCoordScale[1] = state.params.textureScaleV;
    input.texCoordOffset[0] = state.params.textureOffsetU;
    input.texCoordOffset[1] = state.params.textureOffsetV;
    input.baseStageIndex = sec.baseStageIndex;
    input.firstStage = slice.firstStage;
    input.endStage = slice.endStage;
    input.stages = &sec.stages;
    input.vertices = &overlayVerts;
    input.indices = &overlayIndices;
    UploadEditorOverlayStageSet(ctx.instance, input, *ctx.cam, ctx.timeSeconds,
                                *ctx.resolveOverlayMat);
}

bool PreviewSectionHasEnabledUnderlay(const EditorPreviewModelSection &sec,
                                      uint32_t disabledStagesMask)
{
    if (!sec.cutoutFrameUnderlay || sec.baseStageIndex == 0u ||
        sec.baseStageIndex > sec.stages.size())
    {
        return false;
    }
    for (size_t i = 0u; i < sec.baseStageIndex; i++)
    {
        if (!sec.stages[i].isLightmap &&
            (i >= 32u || ((disabledStagesMask >> i) & 1u) == 0u))
        {
            return true;
        }
    }
    return false;
}

void UploadPreviewSectionOverlays(const PreviewSectionUploadContext &ctx,
                                  const EditorPreviewModelSection &sec,
                                  const PreviewSectionState &state,
                                  const std::vector<QrVertex> &verts)
{
    if (!sec.usesOverlay || sec.stages.empty())
    {
        return;
    }
    if (sec.cutoutFrameUnderlay && sec.baseStageIndex > 0u &&
        sec.baseStageIndex <= sec.stages.size())
    {
        const PreviewOverlaySliceRange underlaySlice{
            0u, sec.baseStageIndex, !state.baseStageDisabled ? -0.8f : 0.0f, !state.baseStageDisabled,
        };
        UploadPreviewSectionOverlaySlice(ctx, sec, state, verts, underlaySlice);
        if (sec.baseStageIndex + 1u < sec.stages.size())
        {
            const PreviewOverlaySliceRange upperSlice{
                sec.baseStageIndex + 1u, sec.stages.size(), !state.baseStageDisabled ? 0.25f : 0.0f,
                false,
            };
            UploadPreviewSectionOverlaySlice(ctx, sec, state, verts, upperSlice);
        }
        return;
    }
    const size_t firstStage =
        (sec.tracedBase && sec.baseStageIndex < sec.stages.size()) ? (sec.baseStageIndex + 1u) : 0u;
    const float offset = ((sec.tracedBase || state.promoteOverlayToTraced) && !state.baseStageDisabled)
                             ? 0.25f
                             : 0.0f;
    const PreviewOverlaySliceRange slice{ firstStage, sec.stages.size(), offset, false };
    UploadPreviewSectionOverlaySlice(ctx, sec, state, verts, slice);
}

void UploadOnePreviewModelSection(const PreviewSectionUploadContext &ctx, size_t secIndex,
                                  const EditorPreviewModelSection &sec,
                                  std::vector<QrVertex> &verts)
{
    if (sec.vertices.empty() || sec.indices.empty())
    {
        return;
    }
    const std::string matName = ResolveSectionMaterialForPreset(*ctx.model, sec, ctx.pose->skinIndex);
    if (!matName.empty() && ctx.model->hiddenMaterials.count(LowercaseName(matName)) != 0u)
    {
        return;
    }

    EditorMaterialParams secParams;
    const int32_t matIdx = ctx.materials->IndexOf(matName);
    if (matIdx >= 0 && size_t(matIdx) < ctx.materials->Count())
    {
        secParams = ctx.materials->At(size_t(matIdx));
    }
    if (!secParams.enabled)
    {
        return;
    }

    verts = sec.vertices;
    for (QrVertex &v : verts)
    {
        v.cluster = ctx.pose->cluster;
    }
    const EditorWaveDeformParams deform{
        sec.deformWave, sec.deformSpread, sec.deformBase,
        sec.deformAmplitude, sec.deformPhase, sec.deformFrequency,
    };
    DeformEditorWaveVertices(verts, deform, ctx.timeSeconds);

    const bool baseDisabled = sec.baseStageIndex < sec.stages.size() && sec.baseStageIndex < 32u &&
                              ((secParams.disabledStagesMask >> sec.baseStageIndex) & 1u) != 0u;
    const PreviewSectionState state{
        secIndex,
        matName,
        secParams,
        sec.isNonTracedOverlay && EditorMaterialPromotesOverlayToTraced(secParams),
        baseDisabled,
        PreviewSectionHasEnabledUnderlay(sec, secParams.disabledStagesMask),
    };

    if ((!sec.isNonTracedOverlay || state.promoteOverlayToTraced) && !state.baseStageDisabled)
    {
        UploadPreviewTracedSection(ctx, sec, state, verts);
    }
    UploadPreviewSectionOverlays(ctx, sec, state, verts);
}

void UploadPreviewModelSections(const PreviewSectionUploadContext &ctx,
                                const std::vector<EditorPreviewModelSection> &sections)
{
    std::vector<QrVertex> verts;
    for (size_t s = 0; s < sections.size(); s++)
    {
        UploadOnePreviewModelSection(ctx, s, sections[s], verts);
    }
}

void Mat3MulApp(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out[r][c] = a[r][0] * b[0][c] + a[r][1] * b[1][c] + a[r][2] * b[2][c];
        }
    }
}

void Mat3TransposeMulApp(const float a[3][3], const float b[3][3], float out[3][3])
{
    for (int r = 0; r < 3; ++r)
    {
        for (int c = 0; c < 3; ++c)
        {
            out[r][c] = a[0][r] * b[0][c] + a[1][r] * b[1][c] + a[2][r] * b[2][c];
        }
    }
}

void Mat3TransposeMulVecApp(const float m[3][3], const float v[3], float out[3])
{
    for (int r = 0; r < 3; ++r)
    {
        out[r] = m[0][r] * v[0] + m[1][r] * v[1] + m[2][r] * v[2];
    }
}

int32_t MatchPresetSkinIndexApp(const EditorPreviewModel &model, const std::string &skinName)
{
    if (skinName.empty() || model.skinPresets.empty())
    {
        return 0;
    }
    const std::string wantExact = LowercaseName(NormalizeEditorAssetPath(skinName));
    const std::string wantNorm = NormalizeModelLookupKey(skinName);
    for (size_t i = 0u; i < model.skinPresets.size(); ++i)
    {
        const std::string p =
            LowercaseName(NormalizeEditorAssetPath(model.skinPresets[i].name));
        if (p == wantExact || NormalizeModelLookupKey(p) == wantNorm)
        {
            return int32_t(i);
        }
    }
    return 0;
}

} // namespace

QrMaterial EditorApp::GetCutoutBackingMaterial()
{
    return m_runtime.overlayCache.GetCutoutBackingMaterial(m_instance);
}

QrMaterial EditorApp::GetOverlayStageMaterial(const EditorOverlayMaterialRequest &request)
{
    const std::vector<const std::vector<EditorTexture> *> extraLists = {
        &m_previewModel.surfaceTextures,
        &m_previewModel.skins,
    };
    EditorOverlayMaterialRequest resolved = request;
    resolved.extraTextureLists = &extraLists;
    return m_runtime.overlayCache.GetOverlayStageMaterial(m_instance, m_assets, m_scene, resolved);
}

QrMaterial EditorApp::GetOverlayStageMaterial(const std::string &imageName, bool clampMap,
                                              bool cleanAdditiveBlack, bool addScreenEmission)
{
    const EditorOverlayMaterialRequest request{
        imageName, clampMap, cleanAdditiveBlack, addScreenEmission, nullptr,
    };
    return GetOverlayStageMaterial(request);
}

void EditorApp::DestroyOverlayMaterials()
{
    m_runtime.DestroyOverlayMaterials(m_instance);
}

void EditorApp::UploadOverlayGeometry(float timeSeconds)
{
    if (m_instance == nullptr ||
        (m_scene.overlaySurfaces.empty() && !m_runtime.HasForceRasterizedSurfaces() &&
         m_runtime.overlayState.authoredDecals.empty()))
    {
        return;
    }

    const std::vector<const std::vector<EditorTexture> *> extraLists = {
        &m_previewModel.surfaceTextures,
        &m_previewModel.skins,
    };
    const EditorCameraBasis cam = CameraBasis();
    m_runtime.UploadWorldOverlays(m_instance, m_assets, cam, timeSeconds, &extraLists);
}

struct EditorApp::PreviewSiblingPoseContext
{
    float timeSeconds = 0.0f;
    uint32_t cluster = 0u;
    float scale = 1.0f;
    const float *worldCenter = nullptr;
    const float (*rotation)[3] = nullptr;
    const EditorPreviewModelFrame *rootFrame = nullptr;
    const std::vector<EditorPreviewModelJointPose> *baseJoints = nullptr;
    const std::vector<EditorPreviewModelJointPose> *animJoints = nullptr;
    const EditorLevelEntityPart *selPart = nullptr;
    EditorCameraBasis cam;
    QrMaterial cutoutBacking = QR_NO_MATERIAL;
    const uint8_t *palettePtr = nullptr;
};

struct EditorApp::ActivePreviewFrameState
{
    const EditorPreviewModelFrame *frame = nullptr;
    const std::vector<EditorPreviewModelSection> *sections = nullptr;
    const std::vector<QrVertex> *vertices = nullptr;
    const std::vector<uint32_t> *indices = nullptr;
    const std::vector<EditorPreviewModelJointPose> *joints = nullptr;
};

void EditorApp::ComputeAssemblySiblingWorldPose(const EditorLevelEntity &ent,
                                                const EditorLevelEntityPart &sib,
                                                const PreviewSiblingPoseContext &ctx,
                                                bool applyBindJoint, float outCenter[3],
                                                float outRot[3][3], float &outScale)
{
    float sibWorldPos[3] = { sib.origin[0], sib.origin[1], sib.origin[2] };
    float sibWorldRot[3][3] = {};
    std::memcpy(sibWorldRot, sib.rotation, sizeof(sibWorldRot));
    if (applyBindJoint && !sib.bindJoint.empty() && ctx.baseJoints != nullptr &&
        ctx.animJoints != nullptr)
    {
        ComputeEditorJointDeltaTransform(*ctx.baseJoints, *ctx.animJoints, sib.bindJoint,
                                         ent.origin, ent.rotation, sibWorldPos, sibWorldRot);
    }

    const EditorLevelEntityPart &selPart = *ctx.selPart;
    const float relW[3] = {
        sibWorldPos[0] - selPart.origin[0],
        sibWorldPos[1] - selPart.origin[1],
        sibWorldPos[2] - selPart.origin[2],
    };
    float relLocal[3] = {};
    Mat3TransposeMulVecApp(selPart.rotation, relW, relLocal);
    const float invSelScale = 1.0f / std::max(selPart.scale, 1.0e-5f);
    relLocal[0] = relLocal[0] * invSelScale - ctx.rootFrame->center[0];
    relLocal[1] = relLocal[1] * invSelScale - ctx.rootFrame->center[1];
    relLocal[2] = relLocal[2] * invSelScale - ctx.rootFrame->center[2];

    float relRot[3][3] = {};
    Mat3TransposeMulApp(selPart.rotation, sibWorldRot, relRot);
    Mat3MulApp(ctx.rotation, relRot, outRot);
    for (int row = 0; row < 3; ++row)
    {
        outCenter[row] = ctx.worldCenter[row] +
                         ctx.scale * (ctx.rotation[row][0] * relLocal[0] +
                                      ctx.rotation[row][1] * relLocal[1] +
                                      ctx.rotation[row][2] * relLocal[2]);
    }
    const float relScale = selPart.scale > 1.0e-5f ? (sib.scale / selPart.scale) : sib.scale;
    outScale = ctx.scale * relScale;
}

void EditorApp::UploadSinglePreviewAssemblySibling(const PreviewSiblingPoseContext &ctx,
                                                   const EditorLevelEntity &ent, size_t partIdx)
{
    const EditorLevelEntityPart &sib = ent.parts[partIdx];
    if (sib.hidden || sib.modelPath.empty())
    {
        return;
    }
    const EditorPreviewModel *sibModel =
        m_runtime.GetOrLoadDecorationModel(sib.modelPath, m_assets, ctx.palettePtr, nullptr);
    if (sibModel == nullptr || sibModel->frames.empty() || !sibModel->hasMultiSections ||
        sibModel->frames[0].sections.empty())
    {
        return;
    }

    float finalCenter[3] = {};
    float finalRot[3][3] = {};
    float finalScale = ctx.scale;
    ComputeAssemblySiblingWorldPose(ent, sib, ctx, m_selectedLevelEntityPart == 0, finalCenter,
                                    finalRot, finalScale);
    const int32_t sibSkin = MatchPresetSkinIndexApp(*sibModel, sib.skinName);
    const std::function<bool(QrMaterial)> hasMaterialEmission = [this](QrMaterial mat) {
        return HasPreviewMaterialEmission(m_previewMaterialBakes, m_runtime, mat);
    };
    const std::function<QrMaterial(const std::string &, const EditorMaterialParams &, bool)>
        resolveSibMat = [this, sibModel](const std::string &name,
                                         const EditorMaterialParams &p, bool forceEnvBase) {
            const std::string want = LowercaseName(NormalizeEditorAssetPath(name));
            for (const EditorTexture &tex : sibModel->surfaceTextures)
            {
                if (LowercaseName(NormalizeEditorAssetPath(tex.name)) == want)
                {
                    EnsurePreviewSkinTexture(tex);
                    break;
                }
            }
            return ResolvePreviewMaterial(name, p, forceEnvBase);
        };
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> resolveSibOverlay =
        [this, sibModel](const EditorOverlayMaterialRequest &request) {
            const std::vector<const std::vector<EditorTexture> *> extraLists = {
                &sibModel->surfaceTextures,
                &sibModel->skins,
            };
            EditorOverlayMaterialRequest req = request;
            req.extraTextureLists = &extraLists;
            return m_runtime.overlayCache.GetOverlayStageMaterial(m_instance, m_assets, m_scene,
                                                                  req);
        };
    PreviewSectionUploadPose sibPose{ ctx.cluster, sibSkin, finalScale, {}, {} };
    std::memcpy(sibPose.rotation, finalRot, sizeof(sibPose.rotation));
    std::memcpy(sibPose.worldCenter, finalCenter, sizeof(sibPose.worldCenter));
    const PreviewSectionUploadContext sibCtx{
        m_instance,
        sibModel,
        &sibPose,
        &ctx.cam,
        ctx.timeSeconds,
        &m_materials,
        ctx.cutoutBacking,
        &resolveSibMat,
        &resolveSibOverlay,
        &hasMaterialEmission,
        0x70800000ull + (uint64_t(partIdx & 0xFFu) << 12u),
        0x71800000ull + (uint64_t(partIdx & 0xFFu) << 12u),
    };
    UploadPreviewModelSections(sibCtx, sibModel->frames[0].sections);
}

void EditorApp::UploadPreviewAssemblySiblings(
    float timeSeconds, uint32_t cluster, float scale, const float worldCenter[3],
    const float rotation[3][3], const EditorPreviewModelFrame &rootFrame,
    const std::vector<EditorPreviewModelJointPose> *animJoints)
{
    if (!m_previewFullAssembly || m_selectedLevelEntity < 0 ||
        size_t(m_selectedLevelEntity) >= m_scene.levelEntities.size())
    {
        return;
    }
    const EditorLevelEntity &ent = m_scene.levelEntities[size_t(m_selectedLevelEntity)];
    if (ent.parts.size() <= 1u || m_selectedLevelEntityPart < 0 ||
        size_t(m_selectedLevelEntityPart) >= ent.parts.size())
    {
        return;
    }
    const EditorLevelEntityPart &selPart = ent.parts[size_t(m_selectedLevelEntityPart)];
    if (LowercaseName(NormalizeEditorAssetPath(selPart.modelPath)) !=
        LowercaseName(NormalizeEditorAssetPath(m_previewModelPath)))
    {
        return;
    }

    const std::vector<EditorPreviewModelJointPose> *baseJoints =
        (!m_previewModel.frames.empty() && !m_previewModel.frames[0].joints.empty())
            ? &m_previewModel.frames[0].joints
            : &rootFrame.joints;
    const PreviewSiblingPoseContext ctx{
        timeSeconds,
        cluster,
        scale,
        worldCenter,
        rotation,
        &rootFrame,
        baseJoints,
        animJoints,
        &selPart,
        CameraBasis(),
        GetCutoutBackingMaterial(),
        m_palette.empty() ? nullptr : m_palette.data(),
    };
    for (size_t partIdx = 0u; partIdx < ent.parts.size(); ++partIdx)
    {
        if (int32_t(partIdx) != m_selectedLevelEntityPart)
        {
            UploadSinglePreviewAssemblySibling(ctx, ent, partIdx);
        }
    }
}

void EditorApp::UploadPreviewMultiSectionModel(const ActivePreviewFrameState &frameState,
                                               float timeSeconds, uint32_t cluster, float scale,
                                               const float worldCenter[3],
                                               const float rotation[3][3])
{
    PreviewSectionUploadPose pose{ cluster, m_previewModelSkin, scale, {}, {} };
    std::memcpy(pose.rotation, rotation, sizeof(pose.rotation));
    std::memcpy(pose.worldCenter, worldCenter, sizeof(pose.worldCenter));
    const EditorCameraBasis cam = CameraBasis();
    const QrMaterial cutoutBacking = GetCutoutBackingMaterial();
    const std::function<QrMaterial(const std::string &, const EditorMaterialParams &, bool)>
        resolveMat = [this](const std::string &name, const EditorMaterialParams &p,
                            bool forceEnvBase) {
            return ResolvePreviewMaterial(name, p, forceEnvBase);
        };
    const std::function<QrMaterial(const EditorOverlayMaterialRequest &)> resolveOverlayMat =
        [this](const EditorOverlayMaterialRequest &request) {
            return GetOverlayStageMaterial(request);
        };
    const std::function<bool(QrMaterial)> hasMaterialEmission = [this](QrMaterial mat) {
        return HasPreviewMaterialEmission(m_previewMaterialBakes, m_runtime, mat);
    };
    const PreviewSectionUploadContext secCtx{
        m_instance, &m_previewModel, &pose, &cam, timeSeconds,
        &m_materials, cutoutBacking, &resolveMat, &resolveOverlayMat,
        &hasMaterialEmission,
    };
    UploadPreviewModelSections(secCtx, *frameState.sections);
    if (m_editorMode == EditorMode::Material && m_materialTab == 1)
    {
        UploadPreviewAssemblySiblings(timeSeconds, cluster, scale, worldCenter, rotation,
                                      *frameState.frame, frameState.joints);
    }
}

void EditorApp::UploadPreviewSingleMeshModel(const ActivePreviewFrameState &frameState,
                                             uint32_t cluster, float scale,
                                             const float worldCenter[3],
                                             const float rotation[3][3])
{
    if (m_previewModel.skins.empty() || frameState.vertices->empty() || frameState.indices->empty())
    {
        return;
    }
    const size_t skinIdx =
        std::clamp<size_t>(size_t(std::max(0, m_previewModelSkin)), 0,
                           m_previewModel.skins.size() - 1);
    const std::string &skinName = m_previewModel.skins[skinIdx].name;
    EditorMaterialParams params;
    if (m_previewMaterialIndex >= 0 && size_t(m_previewMaterialIndex) < m_materials.Count())
    {
        params = m_materials.At(size_t(m_previewMaterialIndex));
    }

    std::vector<QrVertex> verts = *frameState.vertices;
    for (QrVertex &v : verts)
    {
        v.cluster = cluster;
    }

    QrGeometryUploadInfo upload = {};
    upload.uniqueID = kPreviewModelUniqueId;
    upload.flags = QR_GEOMETRY_UPLOAD_EMISSION_RAY_ONLY_BIT;
    upload.geomType = QR_GEOMETRY_TYPE_DYNAMIC;
    upload.visibilityType = QR_GEOMETRY_VISIBILITY_TYPE_FIRST_PERSON;
    upload.vertexCount = uint32_t(verts.size());
    upload.pVertices = verts.data();
    upload.indexCount = uint32_t(frameState.indices->size());
    upload.pIndices = frameState.indices->data();
    upload.layerColors[0] = { 1.0f, 1.0f, 1.0f, 1.0f };
    upload.layerBlendingTypes[0] = QR_GEOMETRY_MATERIAL_BLEND_TYPE_OPAQUE;
    upload.geomMaterial.layerMaterials[0] = ResolvePreviewMaterial(skinName, params);

    const QrGeometryPassThroughType passThrough =
        m_previewModel.holey ? QR_GEOMETRY_PASS_THROUGH_TYPE_ALPHA_TESTED
                             : QR_GEOMETRY_PASS_THROUGH_TYPE_OPAQUE;
    ApplyEditorMaterial(params, passThrough, upload);
    ClearPreviewEmissionIfUnmasked(m_previewMaterialBakes, m_runtime, params, upload);
    ApplyPreviewPoseTransform(rotation, scale, worldCenter, upload);
    EditorMetersGeometryTransformOnly(upload);
    const QrResult result = qrUploadGeometry(m_instance, &upload);
    if (result != QR_SUCCESS)
    {
        static bool logged = false;
        if (!logged)
        {
            logged = true;
            PrintMessage(("preview model upload: " + std::string(qrGetResultDescription(result)))
                             .c_str(),
                         this);
        }
    }
}

void EditorApp::UploadPreviewModel(float timeSeconds)
{
    if (!IsModelPreviewActive() || m_instance == nullptr)
    {
        return;
    }
    if (IsEntityFxPreviewActive() && !ShouldRenderEntityFxPreviewModel())
    {
        return;
    }

    const size_t frameIdx =
        std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                           m_previewModel.frames.size() - 1);
    const EditorPreviewModelFrame &frame = m_previewModel.frames[frameIdx];
    const EditorPreviewModelGroupPose *groupPose = nullptr;
    if (!frame.groupPoses.empty())
    {
        const size_t subIdx = std::clamp<size_t>(size_t(std::max(0, m_previewSubFrame)), 0u,
                                                 frame.groupPoses.size() - 1u);
        groupPose = &frame.groupPoses[subIdx];
    }
    const ActivePreviewFrameState frameState{
        &frame,
        groupPose != nullptr ? &groupPose->sections : &frame.sections,
        groupPose != nullptr ? &groupPose->vertices : &frame.vertices,
        groupPose != nullptr ? &groupPose->indices : &frame.indices,
        (groupPose != nullptr && !groupPose->joints.empty()) ? &groupPose->joints : &frame.joints,
    };

    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    if (IsEntityFxPreviewActive())
    {
        const EntityFxPreviewFrame fxFrame = ComputeEntityFxPreviewFrame();
        std::copy_n(fxFrame.worldCenter, 3, worldCenter);
        scale = fxFrame.visualScale;
        std::memcpy(rotation, fxFrame.rotation, sizeof(rotation));
    }
    else
    {
        ComputePreviewPose(worldCenter, scale, rotation);
    }
    const uint32_t cluster = ResolvePreviewModelCluster(m_scene, worldCenter, m_cameraPosition);

    m_previewMaterialBakes.BeginPass();
    if (m_editorMode == EditorMode::Physics)
    {
        UploadPhysicsPreviewModel(worldCenter, scale, rotation, cluster);
    }
    else if (m_previewModel.hasMultiSections && !frameState.sections->empty())
    {
        UploadPreviewMultiSectionModel(frameState, timeSeconds, cluster, scale, worldCenter,
                                       rotation);
    }
    else
    {
        UploadPreviewSingleMeshModel(frameState, cluster, scale, worldCenter, rotation);
    }
    m_previewMaterialBakes.EndPass(m_instance);
}

void EditorApp::BuildPreviewLight(EditorLight &outLight) const
{
    float worldCenter[3] = {};
    float scale = 1.0f;
    float rotation[3][3] = {};
    if (IsEntityFxPreviewActive())
    {
        const EntityFxPreviewFrame fxFrame = ComputeEntityFxPreviewFrame();
        std::copy_n(fxFrame.worldCenter, 3, worldCenter);
    }
    else
    {
        ComputePreviewPose(worldCenter, scale, rotation);
    }
    (void)scale;
    (void)rotation;

    const EditorCameraBasis cam = CameraBasis();
    const float dx = worldCenter[0] - cam.origin[0];
    const float dy = worldCenter[1] - cam.origin[1];
    const float dz = worldCenter[2] - cam.origin[2];
    const float toCamera = std::max(8.0f, std::sqrt(dx * dx + dy * dy + dz * dz) * 0.55f);

    outLight = EditorLight{};
    outLight.position[0] = worldCenter[0] - cam.forward[0] * toCamera + cam.right[0] * 6.0f +
                           cam.up[0] * 5.0f;
    outLight.position[1] = worldCenter[1] - cam.forward[1] * toCamera + cam.right[1] * 6.0f +
                           cam.up[1] * 5.0f;
    outLight.position[2] = worldCenter[2] - cam.forward[2] * toCamera + cam.right[2] * 6.0f +
                           cam.up[2] * 5.0f;
    outLight.radius = 4.0f;
    outLight.cluster = ResolvePreviewModelCluster(m_scene, worldCenter, m_cameraPosition);
    const float fillColor[3] = { 1.0f, 0.98f, 0.95f };
    // Match preview model distance (~0.33 m at default zoom) so irradiance stays comparable
    // to normal scene lighting (~6 W/m^2) rather than overexposing at close range.
    const float lightDistSqMeters =
        (toCamera * toCamera + 6.0f * 6.0f + 5.0f * 5.0f + outLight.radius * outLight.radius) /
        (kEditorUnitsPerMeter * kEditorUnitsPerMeter);
    const float intensity = std::clamp(6.0f * lightDistSqMeters / 0.1f, 4.0f, 250.0f);
    SetEditorLightTint(outLight, fillColor);
    SetEditorLightIntensity(outLight, intensity);
}

void EditorApp::UploadPreviewLight(QrResult &lastResult)
{
    EditorLight light;
    BuildPreviewLight(light);
    UploadLight(light, kPreviewLightUniqueId, lastResult);
}

void EditorApp::RefreshMapCatalogSavedFlags()
{
    const EditorSessionPaths paths = BuildEffectiveSessionPaths(
        m_materialsOverride, m_lightsOverride, m_modelsOverride, m_effectsOverride, m_gamePath,
        m_scenePath);

    EditorLevelDocument tempDoc;
    const EditorLevelDocument *doc = &m_levelDocument;

    if (!m_sceneLoaded && !paths.lights.empty())
    {
        std::string ignoreError;
        tempDoc.Load(paths.lights, ignoreError);
        doc = &tempDoc;
    }

    EditorDecorationsDocument tempModelsDoc;
    const EditorDecorationsDocument *modelsDoc = &m_modelsDocument;

    if (!m_sceneLoaded && !paths.models.empty())
    {
        std::string ignoreError;
        tempModelsDoc.Load(paths.models, ignoreError);
        modelsDoc = &tempModelsDoc;
    }

    for (MapCatalogItem &item : m_mapCatalog)
    {
        item.hasSavedSettings =
            doc->ReadLevel(item.levelKey).present || modelsDoc->ReadLevel(item.levelKey).present;
    }
}

void EditorApp::RefreshDiscoveredMods()
{
    m_discoveredMods.clear();
    std::error_code ec;

    if (!m_gamePath.empty())
    {
        const std::filesystem::path modRoot =
            std::filesystem::path(m_gamePath).lexically_normal().parent_path();
        CollectModsInRoot(modRoot, m_discoveredMods);
    }

    if (!m_defaultGameDir.empty())
    {
        const std::filesystem::path defaultPath(m_defaultGameDir);
        CollectModsInRoot(defaultPath, m_discoveredMods);
        CollectModsInRoot(defaultPath.parent_path(), m_discoveredMods);
    }

    if (!m_modBrowserDir.empty())
    {
        const std::filesystem::path browserPath(m_modBrowserDir);
        CollectModsInRoot(browserPath, m_discoveredMods);
        CollectModsInRoot(browserPath.parent_path(), m_discoveredMods);
    }

    if (!m_scenePath.empty() && std::filesystem::exists(m_scenePath, ec))
    {
        const std::filesystem::path parent =
            std::filesystem::path(m_scenePath).lexically_normal().parent_path();
        CollectModsInRoot(parent, m_discoveredMods);
        CollectModsInRoot(parent.parent_path(), m_discoveredMods);
    }

    std::sort(m_discoveredMods.begin(), m_discoveredMods.end(),
              [](const std::string &a, const std::string &b) {
                  return LowercaseName(a) < LowercaseName(b);
              });
}

void EditorApp::UnloadSceneResources()
{
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    FinishEffectGizmoDrag(false);
    FinishLocalVolumeGizmoDrag(false);
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    CancelMarqueeSelection();
    ClearSelection();
    m_hoverSurface = -1;
    m_hoverFace = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;
    m_hoverGizmoPart = GizmoPart::None;
    m_hoverGizmoAxis = -1;
    m_selectedEffect = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_effectPlacing = false;
    m_selectedDecoration = -1;
    m_hoverDecoration = -1;
    m_decorPlacing = false;
    m_decorBrowseOpen = false;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_decorationsChanged = false;
    m_runtime.ClearOverlayRuntimeState();
    ClearOverlayModeTransientState();
    m_overlaysChanged = false;
    m_overlaysNeedStaticReupload = false;
    m_baselineOverlayState = EditorOverlayLevelState{};
    m_runtime.ClearSurfaceRuntimeState();
    ClearSurfaceSelection();
    m_surfacesChanged = false;
    m_baselineSurfaceState = EditorSurfaceLevelState{};
    m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
    m_entityFx.textureBrowserSlotIndex = -1;
    m_levelMaterialNames.clear();
    m_extraMaterialCatalog.clear();
    m_extraMaterialCategories.clear();
    m_extraMaterialPreviewByName.clear();
    m_matSourceMode = 0;
    m_matExtraCategoryFilter = 0;
    m_selectedExtraMaterial = -1;
    m_levelEffects.clear();
    m_runtime.hasSavedEffects = false;
    m_selectedParticleEmitter = -1;
    m_selectedVectorField = -1;
    m_selectedLocalVolume = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    m_localLightVolumes.clear();
    m_runtime.hasSavedLocalVolumes = false;
    m_customPlacing = false;
    m_customCloning = -1;
    m_placingSun = false;
    m_torchMode = false;
    m_testShockwaveActive = false;
    m_testShockwaveElapsed = 0.0f;
    m_testWaterDropsActive = false;
    m_testWaterDropsElapsed = 0.0f;
    m_textureBrowserMaterial.clear();
    m_textureBrowserSelection = -1;
    m_textureBrowserRequested = false;
    ShutdownAiTextureGeneratorDialog();
    FlushDeferredDestroyMaterials();
    m_materialsChanged = false;
    m_previewModelDragging = false;
    m_previewPanDragging = false;
    m_previewModelLoaded = false;
    m_previewMaterialIndex = -1;
    m_previewModel = EditorPreviewModel{};
    m_selectedLevelEntity = -1;
    m_selectedLevelEntityPart = 0;
    m_previewSubFrame = 0;
    m_previewAnimTime = 0.0f;
    m_previewLevelEntityDtalLights.clear();
    ResetNativeEntityFxPreviewState(true);
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->resetNativeEffectPreview != nullptr)
    {
        adapter->resetNativeEffectPreview();
    }
    ResetPhysicsRuntimeResources();

    m_previewMaterialBakes.Destroy(m_instance);
    m_runtime.DestroyGpuResources(m_instance);
    m_textureBrowserCatalogBuilt = false;
    m_hasLightBuildSettings = false;
    m_selectedMaterial = -1;
}

bool EditorApp::OpenSceneNow(const std::string &path)
{
    if (path.empty())
    {
        return false;
    }

    const std::string previousScenePath = m_scenePath;
    m_scenePath = path;
    RebuildAssetMounts();

    EditorScene nextScene;
    std::string error;

    if (!LoadNextEditorScene(m_scenePath, m_assets, m_multiplayerMode,
                             m_palette.empty() ? nullptr : m_palette.data(), nextScene, error))
    {
        m_scenePath = previousScenePath;
        RebuildAssetMounts();
        PrintMessage(("scene load failed: " + error).c_str(), this);

        if (m_running)
        {
            Notify(error);
        }

        if (!m_sceneLoaded && previousScenePath.empty())
        {
            EditorShowError(&m_window, "QuakeRay Editor", error.c_str());
        }

        return false;
    }

    UnloadSceneResources();
    m_scene = std::move(nextScene);
    m_runtime.CaptureBaseSceneCounts();
    m_sessionPaths = BuildEffectiveSessionPaths(m_materialsOverride, m_lightsOverride,
                                                 m_modelsOverride, m_effectsOverride, m_gamePath,
                                                 m_scenePath);

    PrintMessage(("scene loaded: " + m_scenePath + " (" + std::to_string(m_scene.lights.size()) +
                  " lights)")
                     .c_str(),
                 this);

    m_materials.Rebuild(m_scene);
    m_levelMaterialNames.clear();
    m_levelMaterialNames.reserve(m_materials.Count());
    for (size_t i = 0; i < m_materials.Count(); i++)
    {
        m_levelMaterialNames.insert(LowercaseName(m_materials.NameAt(i)));
    }
    m_selectedMaterial = m_materials.Empty() ? -1 : 0;
    RebuildExtraMaterialCatalog();

    m_sun = EditorSunState{};
    m_settings.skyType = EditorRenderSettings{}.skyType;
    m_settings.volumeType = EditorRenderSettings{}.volumeType;
    m_settings.lightShafts = EditorRenderSettings{}.lightShafts;
    m_settings.godRays = EditorRenderSettings{}.godRays;

    if (!m_skyGlobals.Empty())
    {
        ApplyEditorSkyScope(m_skyGlobals, false, m_settings, m_sun);
    }

    m_settings.fogEnabled = false;
    m_settings.fogColor[0] = 1.0f;
    m_settings.fogColor[1] = 1.0f;
    m_settings.fogColor[2] = 1.0f;
    m_settings.fogDensity = 0.0f;

    m_runtime.ApplySceneRenderDefaults();

    LoadMaterialsSession();
    LoadDismemberSession();
    LoadModelsSession();
    LoadEffectsSession();
    LoadGameConfigGlobals();
    LoadLightsSession();
    LoadEffectsSession();

    if (m_instance != nullptr && (!UploadScene() || !UploadWorldClusters()))
    {
        UnloadSceneResources();
        m_sceneLoaded = false;
        return false;
    }

    m_sceneLoaded = true;
    m_hideEmptySceneChooser = false;
    m_openLevelDialog = false;
    m_openModDialog = false;
    ResetCameraToScene();
    ApplyBaselineCapture();
    ResetUndoHistory();
    RefreshMapCatalogSavedFlags();

    if (m_renderedFrames > 0 && m_maxFrames == 0)
    {
        m_choosingMode = false;
        SetCursorMode(true);
        Notify("loaded " + m_sessionPaths.level);
    }

    return true;
}

bool EditorApp::LoadScene()
{
    return OpenSceneNow(m_scenePath);
}

void EditorApp::CloseSceneNow()
{
    UnloadSceneResources();
    m_sceneLoaded = false;
    m_scenePath.clear();
    m_sessionPaths = BuildEffectiveSessionPaths(m_materialsOverride, m_lightsOverride,
                                                 m_modelsOverride, m_effectsOverride, m_gamePath,
                                                 m_scenePath);
    m_touchedMaterials.clear();
    m_levelTouched = false;
    m_modelsTouched = false;
    m_sessionDirty = false;
    m_levelFingerprint.clear();
    m_modelsFingerprint.clear();
    m_modelsDocument = EditorDecorationsDocument{};
    m_choosingMode = false;
    m_hideEmptySceneChooser = false;
    m_panelVisible = false;
    m_selectedCatalogMap = -1;
    SetCursorMode(false);
    ApplyBaselineCapture();
    ClearUndoHistory();
    PrintMessage("scene closed", this);
    Notify("level closed");
}

bool EditorApp::ReloadSceneNow()
{
    if (m_scenePath.empty())
    {
        return false;
    }

    const std::string target = m_scenePath;
    return OpenSceneNow(target);
}

namespace
{

std::string SelectDefaultModMap(const std::vector<EditorApp::MapCatalogItem> &catalog)
{
    for (const EditorApp::MapCatalogItem &item : catalog)
    {
        if (item.levelKey == "start")
        {
            return item.path;
        }
    }

    for (const EditorApp::MapCatalogItem &item : catalog)
    {
        if (!item.isBrushSubmodel)
        {
            return item.path;
        }
    }

    return catalog.empty() ? std::string{} : catalog.front().path;
}

} // namespace

bool EditorApp::OpenModNow(const std::string &modPath, bool useModYamlPaths)
{
    std::error_code ec;

    if (modPath.empty() || !std::filesystem::is_directory(modPath, ec))
    {
        Notify("invalid mod directory");
        return false;
    }

    CloseSceneNow();

    std::filesystem::path normalized = std::filesystem::path(modPath).lexically_normal();
    m_gamePath = normalized.string();

    while (m_gamePath.size() > 1 && (m_gamePath.back() == '/' || m_gamePath.back() == '\\'))
    {
        m_gamePath.pop_back();
    }

    if (useModYamlPaths)
    {
        m_materialsOverride = (std::filesystem::path(m_gamePath) / "qray.materials.yaml").string();
        m_lightsOverride = (std::filesystem::path(m_gamePath) / "qray.lights.yaml").string();
        m_modelsOverride = (std::filesystem::path(m_gamePath) / "qray.models.yaml").string();
        m_effectsOverride = (std::filesystem::path(m_gamePath) / "qray.effects.yaml").string();
    }

    m_gameConfigApplied = false;
    m_skyGlobals = EditorLevelSky{};
    m_skyLevel = EditorLevelSky{};
    m_skyGlobal = true;
    m_settings = EditorRenderSettings{};
    m_sun = EditorSunState{};

    m_openLevelSearch[0] = '\0';
    m_selectedBrowserFile.clear();
    m_selectedModSubdir.clear();
    m_fileBrowserDir = m_gamePath;
    std::snprintf(m_fileBrowserPathInput, sizeof(m_fileBrowserPathInput), "%s",
                  m_fileBrowserDir.c_str());

    RebuildAssetMounts();
    RebuildExtraMaterialCatalog();
    LoadGameConfigGlobals();
    m_sessionPaths = BuildEffectiveSessionPaths(m_materialsOverride, m_lightsOverride,
                                                 m_modelsOverride, m_effectsOverride, m_gamePath,
                                                 m_scenePath);
    ApplyBaselineCapture();

    const std::string modName = std::filesystem::path(m_gamePath).filename().string();
    PrintMessage(("mod loaded: " + m_gamePath + " (" + std::to_string(m_mapCatalog.size()) +
                  " maps)")
                     .c_str(),
                 this);
    m_openModDialog = false;

    const std::string defaultMapPath = SelectDefaultModMap(m_mapCatalog);

    if (!defaultMapPath.empty())
    {
        OpenSceneNow(defaultMapPath);
        if (m_maxFrames == 0)
        {
            OpenLevelBrowserDialog();
        }
    }
    else
    {
        Notify("mod has no map archives or maps: " + modName);
    }

    return true;
}

void EditorApp::UnloadModNow()
{
    CloseSceneNow();
    m_gamePath.clear();
    m_selectedModSubdir.clear();
    m_gameConfigApplied = false;
    m_skyGlobals = EditorLevelSky{};
    m_skyLevel = EditorLevelSky{};
    m_skyGlobal = true;
    m_settings = EditorRenderSettings{};
    m_sun = EditorSunState{};
    RebuildAssetMounts();
    m_sessionPaths = BuildEffectiveSessionPaths(m_materialsOverride, m_lightsOverride,
                                                 m_modelsOverride, m_effectsOverride, m_gamePath,
                                                 m_scenePath);
    ApplyBaselineCapture();
    PrintMessage("mod unloaded", this);
    Notify("mod unloaded");
}

void EditorApp::OpenLevelBrowserDialog()
{
    m_openLevelDialog = true;
    m_openModDialog = false;
    InitBrowserDirectory(m_fileBrowserDir, m_fileBrowserPathInput, sizeof(m_fileBrowserPathInput),
                         m_scenePath, m_gamePath, m_defaultGameDir);
    m_openLevelTab = m_mapCatalog.empty() ? 1 : 0;

    if (m_looking)
    {
        m_looking = false;
        m_window.SetMouseCapture(false);
        m_ui.SetCursorVisible(true);
    }
}

void EditorApp::OpenModBrowserDialog()
{
    m_openModDialog = true;
    m_openLevelDialog = false;
    m_selectedModSubdir.clear();
    InitBrowserDirectory(m_modBrowserDir, m_modBrowserPathInput, sizeof(m_modBrowserPathInput),
                         m_scenePath, m_gamePath, m_defaultGameDir);

    if (!m_gamePath.empty())
    {
        std::error_code ec;
        const std::filesystem::path parent =
            std::filesystem::path(m_gamePath).lexically_normal().parent_path();

        if (!parent.empty() && std::filesystem::is_directory(parent, ec))
        {
            m_modBrowserDir = parent.string();
            std::snprintf(m_modBrowserPathInput, sizeof(m_modBrowserPathInput), "%s",
                          m_modBrowserDir.c_str());
        }

        m_selectedModSubdir = m_gamePath;
    }

    RefreshDiscoveredMods();

    if (m_looking)
    {
        m_looking = false;
        m_window.SetMouseCapture(false);
        m_ui.SetCursorVisible(true);
    }
}

bool EditorApp::UploadScene()
{
    if (m_instance == nullptr)
    {
        return false;
    }

    if (!CreateTextureMaterials())
    {
        return false;
    }

    return UploadStaticGeometry();
}

namespace
{
struct SavedLightToken
{
    int32_t oldIndex = -1;
    uint64_t uid = 0;
    std::string className;
};

std::vector<SavedLightToken> CaptureLightSelectionTokens(const std::vector<EditorLight> &lights,
                                                         const std::vector<int32_t> &selectedLights,
                                                         int32_t selectedLight)
{
    std::vector<SavedLightToken> savedSel;
    auto pushSaved = [&](int32_t idx) {
        if (idx >= 0 && size_t(idx) < lights.size())
        {
            savedSel.push_back(
                { idx, lights[size_t(idx)].emitterUniqueID, lights[size_t(idx)].className });
        }
    };
    for (int32_t idx : selectedLights)
    {
        pushSaved(idx);
    }
    if (savedSel.empty() && selectedLight >= 0)
    {
        pushSaved(selectedLight);
    }
    return savedSel;
}

int32_t MatchSavedLightTokenIndex(const std::vector<EditorLight> &lights,
                                  const SavedLightToken &token)
{
    if (token.uid != 0)
    {
        for (size_t i = 0; i < lights.size(); i++)
        {
            if (lights[i].emitterUniqueID == token.uid && lights[i].className == token.className)
            {
                return int32_t(i);
            }
        }
        return -1;
    }
    if (token.oldIndex >= 0 && size_t(token.oldIndex) < lights.size())
    {
        return token.oldIndex;
    }
    return -1;
}
} // namespace

bool EditorApp::UploadStaticGeometry()
{
    if (m_instance == nullptr)
    {
        return false;
    }

    const std::vector<SavedLightToken> savedSel =
        CaptureLightSelectionTokens(m_scene.lights, m_selectedLights, m_selectedLight);
    const bool ok = m_runtime.UploadStaticGeometry(
        m_instance, m_assets, m_material, [this](const char *msg) { PrintMessage(msg, this); });
    if (!ok)
    {
        return false;
    }

    m_lastLightBuildSettings = m_settings;
    m_hasLightBuildSettings = true;

    m_selectedLights.clear();
    m_selectedLight = -1;
    for (const SavedLightToken &s : savedSel)
    {
        const int32_t matched = MatchSavedLightTokenIndex(m_scene.lights, s);
        if (matched >= 0 &&
            std::find(m_selectedLights.begin(), m_selectedLights.end(), matched) ==
                m_selectedLights.end())
        {
            m_selectedLights.push_back(matched);
        }
    }
    SyncPrimaryLightSelection();
    return true;
}

bool EditorApp::UploadWorldClusters()
{
    return m_runtime.UploadWorldClusters(
        m_instance, [this](const char *msg) { PrintMessage(msg, this); });
}

void EditorApp::AdvanceCelestialClock(float deltaSeconds)
{
    m_runtime.AdvanceCelestialClock(deltaSeconds);
}

namespace
{

bool ShouldAnimateEditorLightStyles(EditorApp::EditorMode mode, bool previewLightStyles,
                                    const std::vector<EditorParticleEmitterDef> &emitters)
{
    if (!previewLightStyles)
    {
        return false;
    }
    if (mode == EditorApp::EditorMode::Effects)
    {
        return true;
    }
    for (const EditorParticleEmitterDef &em : emitters)
    {
        if (em.enabled && em.lightStyleMode != QR_PARTICLE_LIGHT_STYLE_NONE)
        {
            return true;
        }
    }
    return false;
}

void SyncPreviewLightStyleScales(EditorApp::EditorMode mode, bool previewLightStyles,
                                 const std::vector<EditorParticleEmitterDef> &emitters,
                                 EditorFrameParams &outFrameParams)
{
    if (ShouldAnimateEditorLightStyles(mode, previewLightStyles, emitters))
    {
        return;
    }
    for (float &scale : outFrameParams.textures.lightStyleScales)
    {
        scale = 1.0f;
    }
}

} // namespace

void EditorApp::AdvancePreviewEffects(float deltaSeconds)
{
    if (m_testShockwaveActive)
    {
        m_testShockwaveElapsed += deltaSeconds;
        if (m_testShockwaveElapsed >= 0.85f)
        {
            m_testShockwaveActive = false;
            m_testShockwaveElapsed = 0.0f;
        }
    }
    if (m_testWaterDropsActive)
    {
        m_testWaterDropsElapsed += deltaSeconds;
        const float duration = std::clamp(m_settings.waterDropsDuration, 1.0f, 12.0f);
        if (!m_settings.waterDropsEnabled || m_testWaterDropsElapsed >= duration)
        {
            m_testWaterDropsActive = false;
            m_testWaterDropsElapsed = 0.0f;
        }
    }
}
void EditorApp::AdvancePreviewGroupAnimation(float deltaSeconds)
{
    if (!IsModelPreviewActive() || !m_previewAnimate || m_editorMode != EditorMode::Material ||
        m_materialTab != 1 || m_previewModel.frames.empty())
    {
        return;
    }
    const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0u,
                                           m_previewModel.frames.size() - 1u);
    const auto &gps = m_previewModel.frames[fIdx].groupPoses;
    if (gps.size() <= 1u)
    {
        return;
    }
    m_previewAnimTime += std::max(0.0f, deltaSeconds);
    double total = 0.0;
    for (const EditorPreviewModelGroupPose &gp : gps)
    {
        total += std::max(0.01, double(gp.intervalSeconds));
    }
    double t = total > 0.0 ? std::fmod(double(m_previewAnimTime), total) : 0.0;
    for (size_t i = 0u; i < gps.size(); ++i)
    {
        const double step = std::max(0.01, double(gps[i].intervalSeconds));
        if (t < step)
        {
            m_previewSubFrame = int32_t(i);
            return;
        }
        t -= step;
    }
}

void EditorApp::DrawPerfOverlayIfEnabled()
{
    if (!m_showPerfOverlay)
    {
        return;
    }
    QrProfilerOverlayDrawInfo perf = {};
    perf.tab = QrProfilerTab(std::clamp(m_perfOverlayTab, 0, int(QR_PROFILER_TAB_COUNT) - 1));
    perf.y = 72.0f; // below the menu bar
    perf.hint =
        "Ctrl+Shift+Left/Right or Ctrl+Shift+1..6: switch tab   View > Performance Overlay: hide";
    qrProfilerOverlayDraw(&perf);
}

void EditorApp::AdvancePreviewModelMotion(float deltaSeconds)
{
    if (IsPreviewStageActive() && IsPreviewAutoRotateEnabled() && !m_previewModelDragging &&
        !m_previewPanDragging)
    {
        m_previewYaw += deltaSeconds * 0.65f;
    }
    AdvancePreviewGroupAnimation(deltaSeconds);
}

void EditorApp::RenderSceneFrameContents(float deltaSeconds)
{
    const bool drawInteractive = m_sceneLoaded && !IsLiveSyncPlayProcess();
    if (drawInteractive)
    {
        AdvanceCelestialClock(deltaSeconds);
        AdvancePreviewEffects(deltaSeconds);
        AdvancePreviewModelMotion(deltaSeconds);
        AdvancePhysicsPreview(deltaSeconds);
        AdvanceEntityFxPreview(deltaSeconds);
        StepMapEntityEffects(deltaSeconds);
        UpdateLightGrab();
        UpdateDecorationGrab();
        UpdateOverlayGrab();
        UploadSun();
        UploadLights();
        m_runtime.StepAndUploadLevelEffects(m_instance, m_cameraPosition, deltaSeconds);
        RefreshEntityFxPreviewEmitters();
        m_runtime.UploadParticleSystems(
            m_instance, m_assets, false,
            [this](const char *msg) { PrintMessage(msg, this); });
    }

    m_ui.BeginFrame(deltaSeconds, m_clientWidth, m_clientHeight);
    const bool wasPanelOpen = m_showPanel;
    const bool wasModalOpen = HasModalOpen();
    DrawEditorOverlay(deltaSeconds);

    if (drawInteractive && m_maxFrames == 0 && !HasModalOpen() && !m_showPanel &&
        (wasPanelOpen || wasModalOpen))
    {
        SetCursorMode(false);
    }

    if (drawInteractive)
    {
        UpdateHoverPick();
        DrawSelectionOverlay();
        UpdateCamera(deltaSeconds);
    }

    DrawSessionPrompt();
    DrawResetPrompt();
    DrawRegenPrompt();
    DrawNotification();

    if (drawInteractive)
    {
        DrawViewportOverlay();
    }

    DrawPerfOverlayIfEnabled();
    const bool submitUi = !ShouldSuppressUiForScreenshot();
    m_ui.EndFrame(m_instance, m_clientWidth, m_clientHeight, submitUi);
}

namespace
{

int32_t ClampUndoIndex(int32_t idx, size_t count, int32_t fallback = -1)
{
    if (idx >= 0 && size_t(idx) < count)
    {
        return idx;
    }
    if (fallback >= 0 && size_t(fallback) < count)
    {
        return fallback;
    }
    return -1;
}

std::vector<int32_t> FilterValidUndoIndices(const std::vector<int32_t> &indices, size_t count)
{
    std::vector<int32_t> out;
    out.reserve(indices.size());
    for (int32_t idx : indices)
    {
        if (idx >= 0 && size_t(idx) < count)
        {
            out.push_back(idx);
        }
    }
    return out;
}

bool OverlayStateUsesTracedPromotion(const EditorOverlayLevelState &state)
{
    for (const EditorOverlayInstanceOverride &ov : state.overrides)
    {
        if (ov.promoteToTraced)
        {
            return true;
        }
    }
    for (const EditorAuthoredDecal &decal : state.authoredDecals)
    {
        if (decal.promoteToTraced)
        {
            return true;
        }
    }
    return false;
}

bool AnyOverlaySurfaceMaterialPromotesToTraced(const EditorScene &scene,
                                              const EditorMaterialTable &materials)
{
    for (const EditorOverlaySurface &surf : scene.overlaySurfaces)
    {
        const int32_t idx = materials.IndexOf(surf.shaderName);
        if (idx >= 0 && EditorMaterialPromotesOverlayToTraced(materials.At(size_t(idx))))
        {
            return true;
        }
    }
    return false;
}

bool OverlayLevelStateAffectsStaticGeometry(const EditorOverlayLevelState &a,
                                            const EditorOverlayLevelState &b,
                                            const EditorScene &scene,
                                            const EditorMaterialTable &materials)
{
    return a != b && (OverlayStateUsesTracedPromotion(a) || OverlayStateUsesTracedPromotion(b) ||
                      AnyOverlaySurfaceMaterialPromotesToTraced(scene, materials));
}

} // namespace

bool EditorApp::IsUndoGestureInProgress() const
{
    return ImGui::IsAnyItemActive() || m_gizmoDragging || m_grabDragging || m_effectGizmoDragging ||
           m_localVolumeGizmoDragging || m_particleGizmo.dragging || m_physics.gizmo.IsDragging() ||
           m_entityFx.gizmo.IsDragging() || m_decorGizmoDragging || m_decorGrabDragging ||
           m_overlayGizmoDragging || m_overlayGrabDragging || m_placingSun;
}

void EditorApp::CancelActiveViewportDrags()
{
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    FinishEffectGizmoDrag(false);
    FinishPhysicsGizmoDrag(false);
    FinishEntityFxGizmoDrag(false);
    FinishLocalVolumeGizmoDrag(false);
    FinishParticleGizmoDrag(false);
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    CancelMarqueeSelection();

    if (m_placingSun)
    {
        m_sun = m_placingSunBackup;
        m_placingSun = false;
        if (!m_showPanel && m_maxFrames == 0)
        {
            SetCursorMode(true);
        }
    }

    m_customPlacing = false;
    m_customCloning = -1;
    m_effectPlacing = false;
    m_physics.clickToCutMode = false;
    m_decorPlacing = false;
    m_overlayPlacing = false;
}

EditorUndoSnapshot EditorApp::CaptureUndoSnapshot() const
{
    EditorUndoSnapshot snap;
    snap.state.modifiedMaterials = m_undoHistory.CaptureModifiedMaterials(m_materials);
    snap.state.settings = m_settings;
    snap.state.sun = m_sun;
    snap.state.skyGlobals = m_skyGlobals;
    snap.state.skyLevel = m_skyLevel;
    snap.state.skyRendered = m_skyRendered;
    snap.state.skyGlobal = m_skyGlobal;
    snap.state.mapLights = m_scene.lights;
    snap.state.customLights = m_customLights;
    snap.state.emitterLightOverrides = m_emitterLightOverrides;
    snap.state.levelEffects = m_levelEffects;
    snap.state.hasSavedEffects = m_runtime.hasSavedEffects;
    snap.state.entityEffects = m_entityFx.bindings;
    snap.state.particleEmitters = m_runtime.particleEmitters;
    snap.state.vectorFields = m_runtime.vectorFields;
    snap.state.decorations = m_runtime.decorations;
    snap.state.hasSavedDecorations = m_runtime.hasSavedDecorations;
    snap.state.localLightVolumes = m_localLightVolumes;
    snap.state.hasSavedLocalVolumes = m_runtime.hasSavedLocalVolumes;
    snap.state.overlayState = m_runtime.overlayState;
    snap.state.hasSavedOverlays = m_runtime.hasSavedOverlays;
    snap.state.surfaceState = m_runtime.surfaceState;
    snap.state.hasSavedSurfaces = m_runtime.hasSavedSurfaces;

    snap.selection.selectedMaterial = m_selectedMaterial;
    snap.selection.selectedLight = m_selectedLight;
    snap.selection.selectedLights = m_selectedLights;
    snap.selection.selectedCustomLight = m_selectedCustomLight;
    snap.selection.selectedCustomLights = m_selectedCustomLights;
    snap.selection.selectedEffect = m_selectedEffect;
    snap.selection.selectedEntityFxBinding = m_entityFx.selectedBinding;
    snap.selection.selectedEntityFxSlot = m_entityFx.selectedSlot;
    snap.selection.selectedParticleEmitter = m_selectedParticleEmitter;
    snap.selection.selectedVectorField = m_selectedVectorField;
    snap.selection.selectedDecoration = m_selectedDecoration;
    snap.selection.selectedLocalVolume = m_selectedLocalVolume;
    snap.selection.selectedOverlay = m_selectedOverlay;
    snap.selection.selectedOverlays = m_selectedOverlays;
    snap.selection.selectedAuthoredDecal = m_selectedAuthoredDecal;
    snap.selection.selectedAuthoredDecals = m_selectedAuthoredDecals;
    snap.selection.selectedSurfaceIslands = m_selectedSurfaceIslands;
    snap.selection.selectedSurfaceFaces = m_selectedSurfaceFaces;
    return snap;
}

void EditorApp::ResetUndoHistory()
{
    m_pendingUndoDelta = 0;
    m_undoResetPending = false;
    if (m_sceneLoaded)
    {
        m_undoHistory.Reset(m_materials, CaptureUndoSnapshot());
    }
    else
    {
        m_undoHistory.Clear();
    }
}

void EditorApp::ClearUndoHistory()
{
    m_pendingUndoDelta = 0;
    m_undoResetPending = false;
    m_undoHistory.Clear();
}

void EditorApp::CommitPendingUndoSnapshotIfNeeded()
{
    if (!m_sceneLoaded || !m_undoHistory.IsInitialized() || m_undoResetPending ||
        m_materialsChanged || m_decorationsChanged || m_overlaysChanged || m_surfacesChanged ||
        IsUndoGestureInProgress())
    {
        return;
    }
    m_undoHistory.CommitIfChanged(CaptureUndoSnapshot());
}

void EditorApp::RebuildDirtyFlagsAfterUndo()
{
    m_touchedMaterials = CollectDirtyMaterialNames(
        m_materials, m_baselineMaterials,
        [this](const std::string &name) {
            return m_runtime.DefaultMaterialParamsFor(name, &m_assets);
        });
    const bool levelDirty = !m_levelFingerprint.empty() && LevelFingerprint() != m_levelFingerprint;
    const bool modelsDirty = !m_modelsFingerprint.empty() && ModelsFingerprint() != m_modelsFingerprint;
    const bool emitterOverridesDirty = m_emitterLightOverrides != m_baselineEmitterOverrides;
    const bool systemDirty = HasUnsavedSystemSettings();

    m_levelTouched = levelDirty || emitterOverridesDirty;
    m_modelsTouched = modelsDirty;
    m_sessionDirty = !m_touchedMaterials.empty() || m_levelTouched || m_modelsTouched ||
                     systemDirty || HasUnsavedEffectsChanges();
}

void EditorApp::RestoreUndoSurfaceSelection(const EditorUndoSelection &selection)
{
    if (m_selectedSurface >= int32_t(m_scene.surfaces.size()))
    {
        m_selectedSurface = -1;
        m_selectedFace = -1;
    }
    m_selectedSurfaceIslands = FilterValidUndoIndices(selection.selectedSurfaceIslands,
                                                     m_scene.surfaceIslands.size());
    m_selectedSurfaceFaces.clear();
    for (const auto &sf : selection.selectedSurfaceFaces)
    {
        if (sf.first >= 0 && size_t(sf.first) < m_scene.surfaces.size() && sf.second >= 0 &&
            size_t(sf.second) < m_scene.surfaces[size_t(sf.first)].faces.size())
        {
            m_selectedSurfaceFaces.push_back(sf);
        }
    }
    if (m_selectedSurface >= 0)
    {
        return;
    }
    if (!m_selectedSurfaceIslands.empty())
    {
        const EditorSurfaceIsland &island =
            m_scene.surfaceIslands[size_t(m_selectedSurfaceIslands.front())];
        m_selectedSurface = int32_t(island.surfaceIndex);
        m_selectedFace = island.faceIndices.empty() ? -1 : int32_t(island.faceIndices.front());
    }
    else if (!m_selectedSurfaceFaces.empty())
    {
        m_selectedSurface = m_selectedSurfaceFaces.front().first;
        m_selectedFace = m_selectedSurfaceFaces.front().second;
    }
}

void EditorApp::ClearAllViewportHoverState()
{
    m_hoverSurface = -1;
    m_hoverFace = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    m_hoverOverlay = -1;
    m_hoverAuthoredDecal = -1;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;
}

void EditorApp::RestoreUndoSelectionAndClearHover(const EditorUndoSelection &selection)
{
    const int32_t defaultMat = m_materials.Empty() ? -1 : 0;
    m_selectedMaterial =
        ClampUndoIndex(selection.selectedMaterial, m_materials.Count(), defaultMat);
    m_selectedLights = FilterValidUndoIndices(selection.selectedLights, m_scene.lights.size());
    const int32_t lightFallback = m_selectedLights.empty() ? -1 : m_selectedLights.front();
    m_selectedLight =
        ClampUndoIndex(selection.selectedLight, m_scene.lights.size(), lightFallback);
    m_selectedCustomLights =
        FilterValidUndoIndices(selection.selectedCustomLights, m_customLights.size());
    const int32_t customFallback =
        m_selectedCustomLights.empty() ? -1 : m_selectedCustomLights.front();
    m_selectedCustomLight =
        ClampUndoIndex(selection.selectedCustomLight, m_customLights.size(), customFallback);
    SyncPrimaryLightSelection();

    m_selectedEffect = ClampUndoIndex(selection.selectedEffect, m_levelEffects.size());
    m_entityFx.selectedBinding =
        ClampUndoIndex(selection.selectedEntityFxBinding, m_entityFx.bindings.size());
    m_entityFx.selectedSlot =
        (m_entityFx.selectedBinding >= 0 &&
         size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
            ? ClampUndoIndex(
                  selection.selectedEntityFxSlot,
                  m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots.size())
            : -1;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    m_selectedParticleEmitter =
        ClampUndoIndex(selection.selectedParticleEmitter, m_runtime.particleEmitters.size());
    m_selectedVectorField =
        ClampUndoIndex(selection.selectedVectorField, m_runtime.vectorFields.size());
    m_selectedDecoration =
        ClampUndoIndex(selection.selectedDecoration, m_runtime.decorations.size());
    m_selectedLocalVolume =
        ClampUndoIndex(selection.selectedLocalVolume, m_localLightVolumes.size());
    const size_t baseOverlayCount = m_runtime.BaseOverlaySurfaceCount();
    m_selectedOverlays = FilterValidUndoIndices(selection.selectedOverlays, baseOverlayCount);
    const int32_t overlayFallback = m_selectedOverlays.empty() ? -1 : m_selectedOverlays.front();
    m_selectedOverlay =
        ClampUndoIndex(selection.selectedOverlay, baseOverlayCount, overlayFallback);
    const size_t authoredCount = m_runtime.overlayState.authoredDecals.size();
    m_selectedAuthoredDecals =
        FilterValidUndoIndices(selection.selectedAuthoredDecals, authoredCount);
    const int32_t authoredFallback =
        m_selectedAuthoredDecals.empty() ? -1 : m_selectedAuthoredDecals.front();
    m_selectedAuthoredDecal =
        ClampUndoIndex(selection.selectedAuthoredDecal, authoredCount, authoredFallback);

    RestoreUndoSurfaceSelection(selection);
    ClearAllViewportHoverState();
}

void EditorApp::ApplyUndoSnapshotStateFields(const EditorUndoSnapshot &snapshot)
{
    m_settings = snapshot.state.settings;
    m_sun = snapshot.state.sun;
    m_skyGlobals = snapshot.state.skyGlobals;
    m_skyLevel = snapshot.state.skyLevel;
    m_skyRendered = snapshot.state.skyRendered;
    m_skyGlobal = snapshot.state.skyGlobal;
    m_scene.lights = snapshot.state.mapLights;
    m_customLights = snapshot.state.customLights;
    m_emitterLightOverrides = snapshot.state.emitterLightOverrides;
    m_levelEffects = snapshot.state.levelEffects;
    m_runtime.hasSavedEffects = snapshot.state.hasSavedEffects;
    m_entityFx.bindings = snapshot.state.entityEffects;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    m_runtime.particleEmitters = snapshot.state.particleEmitters;
    m_runtime.vectorFields = snapshot.state.vectorFields;
    m_localLightVolumes = snapshot.state.localLightVolumes;
    m_runtime.hasSavedLocalVolumes = snapshot.state.hasSavedLocalVolumes;
    m_runtime.overlayState = snapshot.state.overlayState;
    m_runtime.hasSavedOverlays = snapshot.state.hasSavedOverlays;
    m_runtime.surfaceState = snapshot.state.surfaceState;
    m_runtime.hasSavedSurfaces = snapshot.state.hasSavedSurfaces;
}

void EditorApp::FinalizeUndoSnapshotSceneSync(bool materialsChanged, bool decorationsChanged,
                                              bool overlayStaticChanged, bool surfacesChanged)
{
    if (materialsChanged || decorationsChanged || overlayStaticChanged || surfacesChanged)
    {
        m_runtime.mediumVolumesDirty = true;
        m_materialsChanged = false;
        m_decorationsChanged = false;
        m_overlaysChanged = false;
        m_overlaysNeedStaticReupload = false;
        m_surfacesChanged = false;
        if (m_instance != nullptr)
        {
            UploadStaticGeometry();
        }
        return;
    }

    m_overlaysChanged = false;
    m_overlaysNeedStaticReupload = false;
    RefreshGeneratedLightsIfSettingsChanged();
    if (m_materialsChanged && m_instance != nullptr)
    {
        m_materialsChanged = false;
        UploadStaticGeometry();
    }
}

void EditorApp::ApplyUndoSnapshot(const EditorUndoSnapshot &snapshot)
{
    CancelActiveViewportDrags();

    const bool decorationsChanged =
        m_runtime.decorations != snapshot.state.decorations ||
        m_runtime.hasSavedDecorations != snapshot.state.hasSavedDecorations;
    const bool particlesChanged =
        m_runtime.particleEmitters != snapshot.state.particleEmitters ||
        m_runtime.vectorFields != snapshot.state.vectorFields;
    const bool localVolumesChanged =
        m_localLightVolumes != snapshot.state.localLightVolumes ||
        m_runtime.hasSavedLocalVolumes != snapshot.state.hasSavedLocalVolumes;
    const bool overlaysChanged =
        m_runtime.overlayState != snapshot.state.overlayState ||
        m_runtime.hasSavedOverlays != snapshot.state.hasSavedOverlays;
    const bool surfacesChanged =
        m_runtime.surfaceState != snapshot.state.surfaceState ||
        m_runtime.hasSavedSurfaces != snapshot.state.hasSavedSurfaces;
    const bool overlayStaticChanged = OverlayLevelStateAffectsStaticGeometry(
        m_runtime.overlayState, snapshot.state.overlayState, m_scene, m_materials);

    m_runtime.decorations = snapshot.state.decorations;
    m_runtime.hasSavedDecorations = snapshot.state.hasSavedDecorations;
    m_runtime.liveDynamicDecorationIndex = -1;

    if (decorationsChanged)
    {
        const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
        m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                                 &m_baseMaterialsDocument);
        SyncNewDecorationMaterialsToBaseline();
    }

    const bool materialsChanged = ApplyEditorUndoMaterials(
        m_materials, m_undoHistory.MaterialOrigin(), snapshot.state.modifiedMaterials);
    ApplyUndoSnapshotStateFields(snapshot);

    if (overlaysChanged)
    {
        m_runtime.RebuildAuthoredDecalCache();
    }
    if (surfacesChanged)
    {
        m_runtime.RebuildSurfaceMask();
    }
    if (particlesChanged)
    {
        m_runtime.particlesDirty = true;
    }
    if (localVolumesChanged)
    {
        m_runtime.mediumVolumesDirty = true;
    }

    FinalizeUndoSnapshotSceneSync(materialsChanged, decorationsChanged, overlayStaticChanged,
                                  surfacesChanged);
    RebuildDirtyFlagsAfterUndo();
    RestoreUndoSelectionAndClearHover(snapshot.selection);
}

void EditorApp::RequestUndo()
{
    if (!m_sceneLoaded)
    {
        return;
    }
    m_pendingUndoDelta--;
}

void EditorApp::RequestRedo()
{
    if (!m_sceneLoaded)
    {
        return;
    }
    m_pendingUndoDelta++;
}

void EditorApp::FlushPendingSceneUpdatesIfDirty()
{
    if (m_materialsChanged || m_decorationsChanged)
    {
        FlushPendingSceneUpdates();
    }
}

const EditorUndoSnapshot *EditorApp::StepUndoHistory(int32_t requestedDelta,
                                                     std::string &outLabel,
                                                     int32_t &outStepsDone)
{
    const bool isRedo = requestedDelta > 0;
    const EditorUndoSnapshot *target = nullptr;
    outStepsDone = 0;

    for (int32_t i = 0; i < std::abs(requestedDelta); i++)
    {
        std::string stepLabel;
        const EditorUndoSnapshot *step =
            isRedo ? m_undoHistory.Redo(&stepLabel) : m_undoHistory.Undo(&stepLabel);
        if (step == nullptr)
        {
            break;
        }
        target = step;
        outLabel = std::move(stepLabel);
        outStepsDone++;
    }
    return target;
}

void EditorApp::ProcessPendingUndoRedo()
{
    if (!m_sceneLoaded)
    {
        m_pendingUndoDelta = 0;
        return;
    }

    if (m_undoResetPending && !IsUndoGestureInProgress())
    {
        FlushPendingSceneUpdatesIfDirty();
        m_undoResetPending = false;
        ResetUndoHistory();
    }

    if (m_pendingUndoDelta == 0 || IsUndoGestureInProgress())
    {
        m_pendingUndoDelta = 0;
        return;
    }

    const int32_t requestedDelta = m_pendingUndoDelta;
    m_pendingUndoDelta = 0;

    if (requestedDelta < 0)
    {
        FlushPendingSceneUpdatesIfDirty();
        CommitPendingUndoSnapshotIfNeeded();
    }

    std::string lastLabel;
    int32_t stepsDone = 0;
    const EditorUndoSnapshot *target = StepUndoHistory(requestedDelta, lastLabel, stepsDone);
    const std::string actionVerb = (requestedDelta > 0) ? "Redo" : "Undo";

    if (target == nullptr)
    {
        Notify((requestedDelta > 0) ? "Nothing to redo" : "Nothing to undo");
        return;
    }

    ApplyUndoSnapshot(*target);

    const std::string summary =
        stepsDone == 1 ? lastLabel : (std::to_string(stepsDone) + " steps");
    PrintMessage(("history: " + actionVerb + " " + summary + " (" +
                  std::to_string(m_undoHistory.UndoCount()) + " undo, " +
                  std::to_string(m_undoHistory.RedoCount()) + " redo)")
                     .c_str(),
                 this);
    Notify(actionVerb + ": " + summary);
}

void EditorApp::FlushPendingSceneUpdates()
{
    if (!m_sceneLoaded || ImGui::IsAnyItemActive())
    {
        return;
    }

    if (m_decorationsChanged)
    {
        m_decorationsChanged = false;
        m_materialsChanged = true;
    }

    if (m_overlaysChanged)
    {
        m_overlaysChanged = false;
        if (m_overlaysNeedStaticReupload)
        {
            m_overlaysNeedStaticReupload = false;
            m_materialsChanged = true;
        }
    }

    if (m_surfacesChanged)
    {
        m_surfacesChanged = false;
        m_runtime.RebuildSurfaceMask();
        m_materialsChanged = true;
    }

    if (!m_materialsChanged)
    {
        RefreshGeneratedLightsIfSettingsChanged();
    }

    if (m_materialsChanged || m_runtime.HasForceRasterizedSetChanged())
    {
        m_materialsChanged = false;
        if (UploadStaticGeometry())
        {
            PrintMessage("materials applied: static scene re-uploaded", this);
        }
    }
}

void EditorApp::MaintainFlyLookCapture()
{
    if (!m_sceneLoaded || !m_looking || !m_hasFocus || m_showPanel || HasModalOpen() ||
        m_maxFrames != 0 || m_window.IsMouseCaptured())
    {
        return;
    }

    m_ui.SetCursorVisible(false);
    m_window.SetMouseCapture(true);
    if (m_window.IsMouseCaptured())
    {
        m_window.WarpCursorToCenter(m_lastMouseX, m_lastMouseY);
    }
}

void EditorApp::UpdatePendingUndoResetOrCommit()
{
    if (m_undoResetPending && m_sceneLoaded && !m_materialsChanged && !m_decorationsChanged &&
        !m_overlaysChanged && !m_surfacesChanged && !IsUndoGestureInProgress())
    {
        m_undoResetPending = false;
        ResetUndoHistory();
        return;
    }
    CommitPendingUndoSnapshotIfNeeded();
}

void EditorApp::Frame()
{
    if (m_instance == nullptr)
    {
        return;
    }

    ProcessDeferredSessionAction();

    if (!m_running || (m_playProcess.IsActive() && !m_entityFx.liveSyncPlayLevel) ||
        m_rendererSuspended)
    {
        return;
    }

    const auto now = std::chrono::steady_clock::now();
    const double rawDeltaSeconds = std::chrono::duration<double>(now - m_lastFrameTime).count();
    float deltaSeconds = float(rawDeltaSeconds);
    m_lastFrameTime = now;
    m_frameTimeSeconds = std::chrono::duration<double>(now - m_startTime).count();

    if (!(deltaSeconds > 0.0f) || deltaSeconds > 0.25f)
    {
        deltaSeconds = 1.0f / 60.0f;
    }

    m_frameTimeMs = deltaSeconds * 1000.0f;

    FlushDeferredDestroyMaterials();
    ProcessPendingUndoRedo();
    FlushPendingSceneUpdates();
    UpdatePendingUndoResetOrCommit();
    MaintainFlyLookCapture();

    m_window.GetClientSize(m_clientWidth, m_clientHeight);

    if (m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    QrStartFrameInfo startInfo = {
        .presentMode = QR_PRESENT_MODE_VSYNC,
        .maxFrameLatency = 1,
        .requestShaderReload = 0,
        .wantFullscreenExclusive = 0,
        .hasFocus = 1,
    };

    if (qrStartFrame(m_instance, &startInfo) != QR_SUCCESS)
    {
        return;
    }

    m_fpsCounter.Sample(rawDeltaSeconds);
    // Same profiler contract as every runtime host: the frame scope brackets the whole frame,
    // qrDrawFrame is timed in SubmitSceneFrame, and the overlay samples the published window.
    qrProfilerFrameBegin(m_showPerfOverlay ? QR_TRUE : QR_FALSE);
    RenderSceneFrameContents(deltaSeconds);
    CommitPendingUndoSnapshotIfNeeded();
    SubmitSceneFrame();
    qrProfilerFrameEnd(nullptr, 0);
    qrProfilerTryPublish(QR_PROFILER_DEFAULT_WINDOW_SEC);
    qrProfilerOverlayUpdate(m_instance, m_showPerfOverlay ? QR_TRUE : QR_FALSE, QR_PROFILER_DEFAULT_WINDOW_SEC);
}

namespace
{
void SyncHdrDisplayStatusToSettings(QrInstance instance, EditorRenderSettings &settings)
{
    if (instance == nullptr)
    {
        return;
    }

    QrHdrDisplayStatus hdrStatus = {};
    if (qrGetHdrDisplayStatus(instance, &hdrStatus) == QR_SUCCESS)
    {
        settings.hdrDisplaySupported = hdrStatus.hdrSupported != 0;
        settings.hdrDisplayActive = hdrStatus.hdrActive != 0;
        settings.hdrDisplayActiveMode = int32_t(hdrStatus.activeMode);
    }
}

float ComputeSceneExtent(const EditorScene &scene)
{
    float extent = 10.0f;
    if (!scene.hasBounds)
    {
        return extent;
    }
    for (int axis = 0; axis < 3; axis++)
    {
        extent = std::max(extent, scene.boundsMax[axis] - scene.boundsMin[axis]);
    }
    return extent;
}

void UpdateTestWaterDropsEffect(bool active, const EditorRenderSettings &settings, double elapsed,
                                EditorFrameParams &frameParams, QrDrawFrameInfo &draw)
{
    if (!active || !settings.waterDropsEnabled)
    {
        return;
    }
    const float duration = std::clamp(settings.waterDropsDuration, 1.0f, 12.0f);
    const float t = std::clamp(float(elapsed) / duration, 0.0f, 1.0f);
    const float u = std::clamp((t - 0.15f) / 0.85f, 0.0f, 1.0f);
    const float wetness = 1.0f - (u * u * (3.0f - 2.0f * u));
    frameParams.waterDrops.isActive = wetness > 0.001f ? 1 : 0;
    frameParams.waterDrops.wetness = wetness;
    frameParams.waterDrops.elapsed = elapsed;
    frameParams.waterDrops.tint = { 1.0f, 1.0f, 1.0f };
    draw.postEffectParams.pWaterDrops = &frameParams.waterDrops;
}
} // namespace

void EditorApp::SubmitDynamicSceneLayers(double currentTime, float cameraFar, bool isolateModel)
{
    UploadScrollingSky(currentTime, cameraFar);
    if (!isolateModel)
    {
        UploadOverlayGeometry(float(currentTime));
    }
    UploadPreviewModel(float(currentTime));
    UploadNativeEffectPreviewGeometry();
    m_previewLevelEntityDtalLights.clear();
    if (!isolateModel)
    {
        const uint8_t *palettePtr = m_palette.size() >= 768 ? m_palette.data() : nullptr;
        const EditorRuntimeLogFn logFn = [this](const char *msg) { PrintMessage(msg, this); };
        m_runtime.UploadDynamicDecorations(m_instance, m_assets, CameraBasis(), float(currentTime),
                                           m_material, logFn, palettePtr);
        if (m_showDynamicLevelEntities && !m_scene.levelEntities.empty())
        {
            EditorLevelEntityPreviewOptions entOpts;
            entOpts.categoryMask = m_levelEntityCategoryMask;
            entOpts.animate = m_previewAnimate;
            entOpts.palette768 = palettePtr;
            entOpts.activeMaterialsDoc = &m_materialsDocument;
            entOpts.baseMaterialsDoc = &m_baseMaterialsDocument;
            entOpts.outDynamicDtalLights = &m_previewLevelEntityDtalLights;
            entOpts.log = logFn;
            m_runtime.UploadPreviewLevelEntities(m_instance, m_assets, CameraBasis(),
                                                 float(currentTime), m_material, entOpts);
        }
    }
    UploadEmissiveLights();
    UploadDistortions();
}

void EditorApp::SubmitSceneFrame()
{
    const float cosPitch = std::cos(m_cameraPitch);
    const float eye[3] = { m_cameraPosition[0], m_cameraPosition[1], m_cameraPosition[2] };
    const float forward[3] = {
        cosPitch * std::cos(m_cameraYaw),
        cosPitch * std::sin(m_cameraYaw),
        std::sin(m_cameraPitch),
    };

    float target[3] = {
        eye[0] + forward[0],
        eye[1] + forward[1],
        eye[2] + forward[2],
    };

    const float up[3] = { 0.0f, 0.0f, 1.0f };
    const float sceneExtent = ComputeSceneExtent(m_scene);
    const bool previewActive = IsPreviewStageActive();
    const bool isolateModel = previewActive && m_previewIsolateModel;
    const float worldNear = std::clamp(sceneExtent * 0.0005f, 1.0f, 2.5f);

    QrDrawFrameInfo draw = {};
    LookAt(eye, target, up, draw.view);
    draw.worldUpVector = { 0.0f, 0.0f, 1.0f };
    draw.fovYRadians = FovYRadians();
    draw.cameraNear = previewActive ? 0.2f : worldNear;
    draw.cameraFar = std::max(1000.0f, sceneExtent * 8.0f);
    draw.rayLength = draw.cameraFar;
    draw.rayCullMaskWorld = isolateModel ? QR_DRAW_FRAME_RAY_CULL_SKY_BIT
                                         : (QR_DRAW_FRAME_RAY_CULL_WORLD_0_BIT |
                                            QR_DRAW_FRAME_RAY_CULL_WORLD_1_BIT |
                                            QR_DRAW_FRAME_RAY_CULL_SKY_BIT);
    const bool liveSyncUiOnly = IsLiveSyncPlayProcess();
    draw.currentTime = m_frameTimeSeconds;
    draw.renderUiOnly = (m_sceneLoaded && !liveSyncUiOnly) ? 0 : 1;
    draw.enableCpuProfiling = m_showPerfOverlay ? 1 : 0;

    m_runtime.PopulateDrawFrame(m_instance, eye, m_clientWidth, m_clientHeight, m_frameParams, draw);
    SyncHdrDisplayStatusToSettings(m_instance, m_runtime.settings);
    SyncPreviewLightStyleScales(m_editorMode, m_previewLightStyles, m_runtime.particleEmitters,
                                m_frameParams);
    UpdateTestWaterDropsEffect(m_testWaterDropsActive, m_settings, m_testWaterDropsElapsed,
                               m_frameParams, draw);

    if (m_sceneLoaded && !liveSyncUiOnly)
    {
        SubmitDynamicSceneLayers(draw.currentTime, draw.cameraFar, isolateModel);
    }

    TryRequestScreenshot();

    const double   drawStart = qrProfilerBegin();
    const QrResult drawResult = EditorDrawFrame(m_instance, &draw);
    qrProfilerEnd(QR_PROFILER_SCOPE_DRAWFRAME, drawStart);
    if (m_showPerfOverlay)
    {
        QrFrameStats stats = {};
        if (qrGetFrameStatsEx(m_instance, &stats) == QR_SUCCESS && stats.cpuTimingValid)
            qrProfilerRecordRenderer(&stats);
    }

    if (drawResult != QR_SUCCESS)
    {
        static bool loggedDrawFailure = false;

        if (!loggedDrawFailure)
        {
            loggedDrawFailure = true;
            PrintMessage(("draw: " + std::string(qrGetResultDescription(drawResult))).c_str(), this);
        }
    }

    AdvanceRenderedFrameCount();
}

bool EditorApp::HasModalOpen() const
{
    return !m_sceneLoaded || m_choosingMode || m_openLevelDialog || m_openModDialog ||
           m_decorBrowseOpen || !m_textureBrowserMaterial.empty() || IsAiTextureDialogOpen() ||
           m_sessionPrompt != 0 || m_resetPrompt != 0 || m_regenPrompt != 0;
}

EditorCameraBasis EditorApp::CameraBasis() const
{
    EditorCameraBasis cam;
    std::copy_n(m_cameraPosition, 3, cam.origin);
    ViewBasis(cam.right, cam.up, cam.forward);
    cam.viewportWidth = float(m_clientWidth);
    cam.viewportHeight = float(m_clientHeight);
    const float aspect = cam.viewportHeight > 0.0f ? cam.viewportWidth / cam.viewportHeight : 1.0f;
    cam.tanHalfFovY = std::tan(0.5f * FovYRadians());
    cam.tanHalfFovX = cam.tanHalfFovY * aspect;
    return cam;
}

void EditorApp::SetCursorMode(bool panelOpen)
{
    m_previewModelDragging = false;
    m_previewPanDragging = false;
    CancelMarqueeSelection();

    if (!m_sceneLoaded)
    {
        m_showPanel = false;
        m_looking = false;
        m_panelVisible = false;
        std::fill(std::begin(m_keys), std::end(m_keys), false);
        m_window.SetMouseCapture(false);
        m_ui.SetCursorVisible(true);
        return;
    }

    m_showPanel = panelOpen;
    m_looking = !panelOpen && m_maxFrames == 0 && m_hasFocus && !HasModalOpen();
    std::fill(std::begin(m_keys), std::end(m_keys), false);

    if (panelOpen)
    {
        FinishGizmoDrag(false);
        FinishLightGrab(false);
        FinishEffectGizmoDrag(false);
        FinishPhysicsGizmoDrag(false);
        FinishEntityFxGizmoDrag(false);
        FinishLocalVolumeGizmoDrag(false);
        FinishDecorationGizmoDrag(false);
        FinishDecorationGrab(false);
        m_hoverSurface = -1;
        m_hoverFace = -1;
        m_hoverLight = -1;
        m_hoverCustomLight = -1;
        m_hoverGizmoPart = GizmoPart::None;
        m_hoverGizmoAxis = -1;
        m_hoverEffect = -1;
        m_hoverEffectGizmoAxis = -1;
        m_hoverLocalVolume = -1;
        m_hoverLocalVolumeGizmoHandle = -1;
        m_hoverDecoration = -1;
        m_hoverDecorGizmoPart = EditorGizmoPart::None;
        m_hoverDecorGizmoAxis = -1;
        m_window.SetMouseCapture(false);
        m_ui.SetCursorVisible(true);
        return;
    }

    if (m_looking)
    {
        m_ui.SetCursorVisible(false);
        m_window.SetMouseCapture(true);
        m_window.WarpCursorToCenter(m_lastMouseX, m_lastMouseY);
    }
    else
    {
        m_window.SetMouseCapture(false);
        m_ui.SetCursorVisible(true);
    }
}

void EditorApp::HandleMouseMoveEvent(const EditorEvent &event)
{
    const int32_t x = int32_t(std::lround(event.x));
    const int32_t y = int32_t(std::lround(event.y));

    if (m_looking)
    {
        if (x == m_lastMouseX && y == m_lastMouseY)
        {
            return;
        }

        const float dx = float(x - m_lastMouseX);
        const float dy = float(y - m_lastMouseY);
        m_lastMouseX = x;
        m_lastMouseY = y;

        constexpr float kDegToRad = 3.14159265358979323846f / 180.0f;
        const float sens = m_settings.mouseSensitivity;
        m_cameraYaw -= dx * sens * m_settings.mouseYaw * kDegToRad;
        m_cameraPitch = std::clamp(
            m_cameraPitch - dy * sens * m_settings.mousePitch * kDegToRad, -1.55f, 1.55f);

        const int32_t cx = int32_t(m_clientWidth / 2);
        const int32_t cy = int32_t(m_clientHeight / 2);

        if (std::abs(x - cx) > int32_t(m_clientWidth / 4) ||
            std::abs(y - cy) > int32_t(m_clientHeight / 4))
        {
            m_window.WarpCursorToCenter(m_lastMouseX, m_lastMouseY);
        }

        return;
    }

    if (!m_looking && m_editorMode == EditorMode::Physics &&
        UpdatePhysicsGizmoDrag(event.x, event.y))
    {
        return;
    }

    if (!m_looking && UpdateEntityFxGizmoDragFromEvent(event))
    {
        return;
    }

    if (!m_looking && m_previewPanDragging)
    {
        UpdatePreviewPanDrag(x, y);
        return;
    }

    if (!m_looking && m_previewModelDragging)
    {
        UpdatePreviewOrbitDrag(x, y);
        return;
    }

    m_lastMouseX = x;
    m_lastMouseY = y;

    if (m_marqueePending)
    {
        m_marqueeEnd[0] = event.x;
        m_marqueeEnd[1] = event.y;
        if (IsMarqueeDragPastThreshold(m_marqueeStart[0], m_marqueeStart[1], m_marqueeEnd[0],
                                       m_marqueeEnd[1]))
        {
            m_marqueeDragging = true;
        }
        return;
    }

    UpdateGizmoDrag(event.x, event.y);
    UpdateDecorationGizmoDrag(event.x, event.y);
    UpdateOverlayGizmoDrag(event.x, event.y);
    UpdateParticleGizmoDrag(event.x, event.y);
    UpdateEffectGizmoDrag(event.x, event.y);
    UpdateLocalVolumeGizmoDrag(float(event.x), float(event.y));
}

void EditorApp::UpdatePreviewOrbitDrag(int32_t x, int32_t y)
{
    const float dx = float(x - m_lastMouseX);
    const float dy = float(y - m_lastMouseY);
    m_lastMouseX = x;
    m_lastMouseY = y;

    m_previewYaw += dx * 0.008f;
    m_previewPitch = std::clamp(m_previewPitch + dy * 0.008f, -1.45f, 1.45f);
}

void EditorApp::UpdatePreviewPanDrag(int32_t x, int32_t y)
{
    const float dx = float(x - m_lastMouseX);
    const float dy = float(y - m_lastMouseY);
    m_lastMouseX = x;
    m_lastMouseY = y;

    const EditorCameraBasis cam = CameraBasis();
    const float dist = ComputePreviewDistance(cam, m_previewZoom);
    const float unitsPerPx =
        (2.0f * dist * cam.tanHalfFovY) / std::max(cam.viewportHeight, 1.0f);
    m_previewPan[0] = std::clamp(m_previewPan[0] + dx * unitsPerPx, -40.0f, 40.0f);
    m_previewPan[1] = std::clamp(m_previewPan[1] - dy * unitsPerPx, -40.0f, 40.0f);
}

void EditorApp::HandleFlyMouseButton(const EditorEvent &event)
{
    if (!m_looking && event.down)
    {
        SetCursorMode(false);
        return;
    }

    if (event.button == 0 && event.down)
    {
        Pick();

        if (m_editorMode == EditorMode::Material && m_selectedSurface >= 0)
        {
            m_materialTab = 0;
            SetCursorMode(true);
        }
        else if (m_editorMode == EditorMode::Light && SelectedLight() != nullptr)
        {
            SetCursorMode(true);
        }
        else if (m_editorMode == EditorMode::Decorations && m_selectedDecoration >= 0)
        {
            SetCursorMode(true);
        }
        else if (m_editorMode == EditorMode::Overlays && !m_overlayPlacing &&
                 (m_selectedOverlay >= 0 || m_selectedAuthoredDecal >= 0))
        {
            SetCursorMode(true);
        }
    }
}

void EditorApp::HandlePreviewOrbitMouseButton(const EditorEvent &event)
{
    if (event.button == 1 || event.button == 2)
    {
        if (event.down && !m_ui.WantsMouse())
        {
            m_previewPanDragging = true;
            m_lastMouseX = int32_t(std::lround(event.x));
            m_lastMouseY = int32_t(std::lround(event.y));
        }
        else if (!event.down)
        {
            m_previewPanDragging = false;
        }
        return;
    }

    if (event.button != 0)
    {
        return;
    }

    if (IsEntityFxPreviewActive())
    {
        HandleEntityFxViewportMouseButton(event);
        return;
    }

    if (m_editorMode == EditorMode::Physics && HandlePhysicsViewportMouseButton(event))
    {
        return;
    }

    if (event.down && !m_ui.WantsMouse())
    {
        m_previewModelDragging = true;
        m_lastMouseX = int32_t(std::lround(event.x));
        m_lastMouseY = int32_t(std::lround(event.y));
    }
    else if (!event.down)
    {
        m_previewModelDragging = false;
    }
}

bool EditorApp::TryHandleCameraSpeedWheel(const EditorEvent &event)
{
    if (event.type != EditorEventType::MouseWheel)
    {
        return false;
    }
    const bool shiftHeld = event.modifiers.shift || m_keys[size_t(EditorKey::Shift)];
    if (event.wheelY == 0.0f || !shiftHeld || HasModalOpen() || IsModelOrbitMode() ||
        (m_showPanel && m_ui.WantsMouse()))
    {
        return false;
    }
    m_cameraSpeed = AdjustEditorCameraSpeedForWheel(m_cameraSpeed, event.wheelY);
    return true;
}

void EditorApp::HandleMouseWheelEvent(const EditorEvent &event)
{
    if ((IsModelOrbitMode() || IsEntityFxPreviewActive()) && !m_ui.WantsMouse() &&
        event.wheelY != 0.0f)
    {
        m_previewZoom = std::clamp(m_previewZoom * std::pow(1.12f, event.wheelY), 0.10f, 12.0f);
    }
}

bool EditorApp::TryBeginEffectsViewportManipulator()
{
    if (IsEditorEffectsVolumeTab(m_effectsTab))
    {
        return !m_effectPlacing && BeginEffectGizmoDrag(m_ui.MouseX(), m_ui.MouseY());
    }
    if (IsEditorEffectsParticleTab(m_effectsTab))
    {
        if (BeginParticleGizmoDrag(m_ui.MouseX(), m_ui.MouseY()))
        {
            return true;
        }
        return TryPickParticleViewportItem(m_ui.MouseX(), m_ui.MouseY());
    }
    return false;
}

bool EditorApp::TryBeginOverlayViewportManipulator()
{
    if (m_overlayPlacing)
    {
        return false;
    }
    if (BeginOverlayGizmoDrag(m_ui.MouseX(), m_ui.MouseY()))
    {
        return true;
    }
    return BeginOverlayGrab();
}

bool EditorApp::TryBeginLightViewportManipulator()
{
    if (IsEditorLightLocalGiTab(m_lightTab))
    {
        if (BeginLocalVolumeGizmoDrag(m_ui.MouseX(), m_ui.MouseY()))
        {
            return true;
        }
        return TryPickLocalVolumeViewport(m_ui.MouseX(), m_ui.MouseY());
    }
    if (!HasMultiLightSelection() && BeginGizmoDrag(m_ui.MouseX(), m_ui.MouseY()))
    {
        return true;
    }
    return BeginLightGrab();
}

bool EditorApp::TryBeginModeViewportManipulator(bool additive)
{
    if (additive)
    {
        return false;
    }
    switch (m_editorMode)
    {
    case EditorMode::Effects:
        return TryBeginEffectsViewportManipulator();
    case EditorMode::Decorations:
        return BeginDecorationGizmoDrag(m_ui.MouseX(), m_ui.MouseY()) || BeginDecorationGrab();
    case EditorMode::Overlays:
        return TryBeginOverlayViewportManipulator();
    case EditorMode::Light:
        return TryBeginLightViewportManipulator();
    default:
        return false;
    }
}

void EditorApp::HandleViewportLeftPress(const EditorEvent &event)
{
    if (IsEntityFxPreviewActive())
    {
        HandleEntityFxViewportMouseButton(event);
        return;
    }
    const bool additive = event.modifiers.ctrl || event.modifiers.shift ||
                          m_keys[size_t(EditorKey::Ctrl)] || m_keys[size_t(EditorKey::Shift)];
    if (TryBeginModeViewportManipulator(additive))
    {
        return;
    }

    if (m_editorMode == EditorMode::Light && IsEditorLightLocalGiTab(m_lightTab))
    {
        return;
    }

    if ((m_editorMode == EditorMode::Light && !m_placingSun && !m_customPlacing &&
         m_customCloning < 0) ||
        (m_editorMode == EditorMode::Overlays && !m_overlayPlacing) ||
        (m_editorMode == EditorMode::Material && !IsModelPreviewActive()))
    {
        m_marqueePending = true;
        m_marqueeDragging = false;
        m_marqueeAdditive = additive;
        m_marqueeStart[0] = event.x;
        m_marqueeStart[1] = event.y;
        m_marqueeEnd[0] = event.x;
        m_marqueeEnd[1] = event.y;
        m_window.SetMouseCapture(true);
        return;
    }

    m_pendingAdditivePick = additive;
    Pick();
    m_pendingAdditivePick = false;
}

void EditorApp::HandleViewportLeftRelease(const EditorEvent &event)
{
    if (IsEntityFxPreviewActive())
    {
        HandleEntityFxViewportMouseButton(event);
        return;
    }
    if (m_marqueePending)
    {
        m_marqueeEnd[0] = event.x;
        m_marqueeEnd[1] = event.y;
        const bool commitMarquee = m_marqueeDragging;
        const bool additiveRelease = m_marqueeAdditive || event.modifiers.ctrl ||
                                     event.modifiers.shift || m_keys[size_t(EditorKey::Ctrl)] ||
                                     m_keys[size_t(EditorKey::Shift)];
        if (commitMarquee)
        {
            CommitMarqueeSelection();
        }
        CancelMarqueeSelection();
        if (!commitMarquee)
        {
            m_pendingAdditivePick = additiveRelease;
            Pick();
            m_pendingAdditivePick = false;
        }
    }
    FinishGizmoDrag(true);
    FinishLightGrab(true);
    FinishEffectGizmoDrag(true);
    FinishLocalVolumeGizmoDrag(true);
    FinishDecorationGizmoDrag(true);
    FinishDecorationGrab(true);
    FinishOverlayGizmoDrag(true);
    FinishOverlayGrab(true);
}

void EditorApp::HandleMouseButtonEvent(const EditorEvent &event)
{
    if (!m_sceneLoaded)
    {
        return;
    }
    if (IsModelOrbitMode())
    {
        HandlePreviewOrbitMouseButton(event);
        return;
    }
    if (!m_showPanel && !HasModalOpen())
    {
        HandleFlyMouseButton(event);
        return;
    }
    if (event.button != 0)
    {
        return;
    }
    if (event.down && !m_ui.WantsMouse())
    {
        HandleViewportLeftPress(event);
    }
    else if (!event.down)
    {
        HandleViewportLeftRelease(event);
    }
}

void EditorApp::HandleModeCopyShortcut()
{
    if (m_editorMode == EditorMode::Light)
    {
        CopySelectedLights();
    }
    else if (m_editorMode == EditorMode::Effects && IsEditorEffectsVolumeTab(m_effectsTab))
    {
        CopySelectedEffect();
    }
    else if (m_editorMode == EditorMode::Decorations)
    {
        CopySelectedDecoration();
    }
    else if (m_editorMode == EditorMode::Overlays)
    {
        CopySelectedAuthoredDecal();
    }
    else if (m_editorMode == EditorMode::Physics)
    {
        CopyPhysicsPreset();
    }
}

void EditorApp::HandleModePasteShortcut()
{
    if (m_editorMode == EditorMode::Light)
    {
        PasteCopiedLights();
    }
    else if (m_editorMode == EditorMode::Effects && IsEditorEffectsVolumeTab(m_effectsTab))
    {
        PasteCopiedEffect();
    }
    else if (m_editorMode == EditorMode::Decorations)
    {
        PasteCopiedDecoration();
    }
    else if (m_editorMode == EditorMode::Overlays)
    {
        PasteCopiedAuthoredDecal();
    }
    else if (m_editorMode == EditorMode::Physics)
    {
        PastePhysicsPreset();
    }
}

void EditorApp::HandleModeCtrlShortcut(EditorKey key)
{
    if (!m_sceneLoaded)
    {
        return;
    }

    if (key == EditorKey::S && HasUnsavedEditorChanges())
    {
        SaveSessionToDisk();
    }
    else if (key == EditorKey::P && CanPlayCurrentLevel() && !m_playProcess.IsActive() &&
             !m_rendererSuspended)
    {
        RequestPlayLevel();
    }
    else if (key == EditorKey::C)
    {
        HandleModeCopyShortcut();
    }
    else if (key == EditorKey::V)
    {
        HandleModePasteShortcut();
    }
    else if (key == EditorKey::D && m_editorMode == EditorMode::Overlays)
    {
        DuplicateSelectedAuthoredDecals();
    }
}

bool EditorApp::HasActiveViewportDrag() const
{
    return HasActiveGizmoDrag() || m_placingSun || m_marqueePending || m_marqueeDragging;
}

bool EditorApp::HasActiveGizmoDrag() const
{
    return m_gizmoDragging || m_grabDragging || m_effectGizmoDragging ||
           m_localVolumeGizmoDragging || m_particleGizmo.dragging || m_physics.gizmo.IsDragging() ||
           m_entityFx.gizmo.IsDragging() || m_decorGizmoDragging || m_decorGrabDragging ||
           m_overlayGizmoDragging || m_overlayGrabDragging || m_placingSun || m_marqueePending ||
           m_marqueeDragging;
}

void EditorApp::HandleUndoRedoShortcut(bool shift)
{
    if (!m_sceneLoaded || HasModalOpen())
    {
        return;
    }
    if (HasActiveViewportDrag())
    {
        CancelActiveViewportDrags();
        return;
    }
    if (!ImGui::IsAnyItemActive())
    {
        if (shift)
        {
            RequestRedo();
        }
        else
        {
            RequestUndo();
        }
    }
}

bool EditorApp::HandlePerfOverlayShortcut(EditorKey key, bool shift)
{
    if (!shift)
        return false;
    // Ctrl+Shift+P toggles the shared performance overlay; while it is shown Ctrl+Shift+Left/Right
    // and Ctrl+Shift+1..6 switch its tab (the same bindings as the runtime hosts).
    if (key == EditorKey::P)
    {
        m_showPerfOverlay = !m_showPerfOverlay;
        return true;
    }
    if (!m_showPerfOverlay)
        return false;
    const int tabs = int(QR_PROFILER_TAB_COUNT);
    if (key == EditorKey::Left || key == EditorKey::Right)
    {
        m_perfOverlayTab = (m_perfOverlayTab + (key == EditorKey::Right ? 1 : tabs - 1)) % tabs;
        return true;
    }
    if (key >= EditorKey::Num1 && key <= EditorKey::Num6)
    {
        m_perfOverlayTab = int(key) - int(EditorKey::Num1);
        return true;
    }
    return false;
}

bool EditorApp::HandleEffectsCopyPasteShortcut(EditorKey key, bool shift)
{
    // Ctrl+Shift+C / Ctrl+Shift+V copy and paste the settings of an effect onto the
    // selected one (Ctrl+C / Ctrl+V keep duplicating the whole effect).
    if (!shift || !m_sceneLoaded || m_editorMode != EditorMode::Effects ||
        !IsEditorEffectsVolumeTab(m_effectsTab))
        return false;
    if (key == EditorKey::C)
    {
        CopySelectedEffectSettings();
        return true;
    }
    if (key == EditorKey::V)
    {
        PasteEffectSettingsToSelection();
        return true;
    }
    return false;
}

void EditorApp::HandleCtrlShortcut(EditorKey key, bool shift)
{
    if (HandlePerfOverlayShortcut(key, shift))
        return;

    switch (key)
    {
    case EditorKey::Z:
        HandleUndoRedoShortcut(shift);
        break;
    case EditorKey::O:
        OpenLevelBrowserDialog();
        break;
    case EditorKey::M:
        OpenModBrowserDialog();
        break;
    case EditorKey::W:
        if (m_sceneLoaded)
        {
            RequestSessionAction(PendingSessionAction::CloseScene);
        }
        break;
    case EditorKey::R:
        if (m_sceneLoaded)
        {
            RequestSessionAction(PendingSessionAction::ReloadScene);
        }
        break;
    default:
        if (!HandleEffectsCopyPasteShortcut(key, shift))
            HandleModeCtrlShortcut(key);
        break;
    }
}

void EditorApp::HandleEffectsDeleteKey()
{
    if (IsEditorEffectsVolumeTab(m_effectsTab))
    {
        RemoveSelectedEffect();
    }
    else if (m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Emitters))
    {
        RemoveSelectedParticleEmitter();
    }
    else if (m_effectsTab == static_cast<int32_t>(EditorEffectsTab::Fields))
    {
        RemoveSelectedVectorField();
    }
}

void EditorApp::HandleOverlaysUnmodifiedKey(EditorKey key)
{
    if (key == EditorKey::Delete)
    {
        RemoveSelectedOverlaysOrDecals();
    }
    else if (key == EditorKey::H)
    {
        ToggleHideSelectedOverlaysOrDecals();
    }
    else if (key == EditorKey::F)
    {
        FocusSelectedOverlayOrDecal();
    }
}

void EditorApp::HandleMaterialUnmodifiedKey(EditorKey key)
{
    if (key == EditorKey::Delete)
    {
        DisableSelectedSurfaces();
    }
    else if (key == EditorKey::H)
    {
        ToggleHideSelectedSurfaces();
    }
    else if (key == EditorKey::F)
    {
        FocusSelectedSurface();
    }
}

void EditorApp::HandleUnmodifiedEditorKey(EditorKey key)
{
    if (key == EditorKey::Home)
    {
        ResetCameraToScene();
        return;
    }
    if (key == EditorKey::Space && IsEntityFxPreviewActive())
    {
        TriggerEntityFxPreviewEvent();
        return;
    }

    if (m_editorMode == EditorMode::Overlays)
    {
        HandleOverlaysUnmodifiedKey(key);
        return;
    }
    if (m_editorMode == EditorMode::Material)
    {
        HandleMaterialUnmodifiedKey(key);
        return;
    }
    if (key != EditorKey::Delete)
    {
        return;
    }
    if (m_editorMode == EditorMode::Light)
    {
        RemoveSelectedLights();
    }
    else if (m_editorMode == EditorMode::Effects)
    {
        HandleEffectsDeleteKey();
    }
    else if (m_editorMode == EditorMode::Decorations)
    {
        RemoveSelectedDecoration();
    }
}

bool EditorApp::CanDispatchCtrlShortcut(bool ctrl, bool alt) const
{
    return ctrl && !alt && !m_ui.WantsTextInput() && m_sessionPrompt == 0 &&
           m_resetPrompt == 0 && m_regenPrompt == 0;
}

void EditorApp::HandleKeyEvent(const EditorEvent &event)
{
    const size_t keyIndex = size_t(event.key);

    if (keyIndex < size_t(EditorKey::Count))
    {
        m_keys[keyIndex] = event.down;
    }

    if (event.key == EditorKey::Escape && !event.down && m_escapeForwardedToUi)
    {
        m_escapeForwardedToUi = false;
        m_ui.HandleEvent(event);
        return;
    }

    if (!event.down || event.repeat)
    {
        return;
    }

    if (event.key == EditorKey::Escape)
    {
        HandleEditorModeKeyDown(int(event.key));
        return;
    }

    const bool ctrl = event.modifiers.ctrl || m_keys[size_t(EditorKey::Ctrl)];
    const bool shift = event.modifiers.shift || m_keys[size_t(EditorKey::Shift)];
    const bool alt = event.modifiers.alt || m_keys[size_t(EditorKey::Alt)];

    if (CanDispatchCtrlShortcut(ctrl, alt))
    {
        HandleCtrlShortcut(event.key, shift);
        return;
    }

    if (!m_ui.WantsTextInput() && !HasModalOpen() && m_sceneLoaded)
    {
        HandleUnmodifiedEditorKey(event.key);
    }
}

void EditorApp::HandleFocusLost()
{
    m_hasFocus = false;
    m_escapeForwardedToUi = false;
    std::fill(std::begin(m_keys), std::end(m_keys), false);

    m_looking = false;
    m_previewModelDragging = false;
    m_previewPanDragging = false;
    m_window.SetMouseCapture(false);
    m_ui.SetCursorVisible(true);

    FinishGizmoDrag(false);
    FinishLightGrab(false);
    FinishEffectGizmoDrag(false);
    FinishEntityFxGizmoDrag(false);
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    CancelMarqueeSelection();
}

namespace
{
bool IsCursorModeToggleEvent(const EditorEvent &event, bool hasModal, bool showPanel,
                             bool wantsTextInput)
{
    return event.type == EditorEventType::Key && event.down && !event.repeat && !hasModal &&
           (event.key == EditorKey::Tab || event.key == EditorKey::F1) &&
           (!showPanel || !wantsTextInput);
}

bool ShouldForwardEventToUi(const EditorEvent &event, bool showPanel, bool hasModalOpen)
{
    const bool forwardToUi = showPanel || hasModalOpen;
    const bool isEscapeKey =
        event.type == EditorEventType::Key && event.key == EditorKey::Escape;
    return forwardToUi && !isEscapeKey;
}
} // namespace

void EditorApp::HandleFocusEvent(bool focused)
{
    m_hasFocus = focused;

    if (!focused)
    {
        HandleFocusLost();
    }
    else if (!m_showPanel && m_maxFrames == 0 && !HasModalOpen())
    {
        SetCursorMode(false);
    }
}

bool EditorApp::HandlePlayProcessEvent(const EditorEvent &event)
{
    if ((!m_playProcess.IsActive() && !m_rendererSuspended) || m_entityFx.liveSyncPlayLevel)
    {
        return false;
    }

    if (event.type == EditorEventType::Focus)
    {
        m_ui.HandleEvent(event);
        if (event.down)
        {
            m_hasFocus = true;
        }
        else
        {
            HandleFocusLost();
        }
    }
    else if (m_playProcess.IsActive() && event.type == EditorEventType::Key && event.down &&
             !event.repeat && event.key == EditorKey::R && event.modifiers.ctrl &&
             event.modifiers.shift)
    {
        EditorDetachProcess(m_playProcess);
        PrintMessage("play level: detached by user request (Ctrl+Shift+R)", this);
        Notify("detached from game, resuming editor");
    }
    return true;
}

void EditorApp::RestoreFocusFromInputEvent(const EditorEvent &event)
{
    if (m_hasFocus || !event.down ||
        (event.type != EditorEventType::Key && event.type != EditorEventType::MouseButton))
    {
        return;
    }

    m_hasFocus = true;
    EditorEvent focusEvent = {};
    focusEvent.type = EditorEventType::Focus;
    focusEvent.down = true;
    m_ui.HandleEvent(focusEvent);
}

void EditorApp::HandleEvent(const EditorEvent &event)
{
    if (event.type == EditorEventType::Close)
    {
        if (m_rendererSuspended)
        {
            m_running = false;
            return;
        }
        RequestExit();
        return;
    }

    if (HandlePlayProcessEvent(event))
    {
        return;
    }

    if (event.type == EditorEventType::Focus)
    {
        m_ui.HandleEvent(event);
        HandleFocusEvent(event.down);
        return;
    }

    RestoreFocusFromInputEvent(event);

    if (IsCursorModeToggleEvent(event, HasModalOpen(), m_showPanel, m_ui.WantsTextInput()))
    {
        SetCursorMode(!m_showPanel);
        return;
    }

    if (TryHandleCameraSpeedWheel(event))
    {
        return;
    }

    if (ShouldForwardEventToUi(event, m_showPanel, HasModalOpen()))
    {
        m_ui.HandleEvent(event);
    }

    switch (event.type)
    {
    case EditorEventType::MouseMove:
        HandleMouseMoveEvent(event);
        break;

    case EditorEventType::MouseButton:
        HandleMouseButtonEvent(event);
        break;

    case EditorEventType::MouseWheel:
        HandleMouseWheelEvent(event);
        break;

    case EditorEventType::Key:
        HandleKeyEvent(event);
        break;

    default:
        break;
    }
}

bool EditorApp::CreateUi()
{
    std::string error;

    m_fontPath = ResolveDefaultAssetPath("fonts/Roboto-Regular.ttf");
    const std::string iconFontPath = ResolveDefaultAssetPath("fonts/fa-solid-900.ttf");

    if (!m_ui.Initialize(&m_window, m_instance, m_fontPath, error, iconFontPath))
    {
        PrintMessage(("ui: " + error).c_str(), this);
        return false;
    }

    PrintMessage("ui ready", this);
    return true;
}

void EditorApp::ResetCameraToScene()
{
    if (m_scene.hasCamera)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            m_cameraPosition[axis] = m_scene.cameraPosition[axis];
        }

        m_cameraYaw = m_scene.cameraYawDegrees * 0.01745329252f;
        m_cameraPitch = 0.0f;
        return;
    }

    float center[3] = { 0.0f, 0.0f, 0.0f };
    float extent = 10.0f;

    if (m_scene.hasBounds)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            center[axis] = (m_scene.boundsMin[axis] + m_scene.boundsMax[axis]) * 0.5f;
            extent = std::max(extent, m_scene.boundsMax[axis] - m_scene.boundsMin[axis]);
        }
    }

    m_cameraPosition[0] = center[0] + extent * 0.8f;
    m_cameraPosition[1] = center[1] - extent * 1.0f;
    m_cameraPosition[2] = center[2] + extent * 0.6f;

    const float dx = center[0] - m_cameraPosition[0];
    const float dy = center[1] - m_cameraPosition[1];
    const float dz = center[2] - m_cameraPosition[2];

    m_cameraYaw = std::atan2(dy, dx);
    m_cameraPitch = std::atan2(dz, std::sqrt(dx * dx + dy * dy));
    m_cameraSpeed = std::max(64.0f, extent * 0.5f);
}

void EditorApp::UpdateCamera(float deltaSeconds)
{
    if (m_showPanel || HasModalOpen())
    {
        return;
    }

    const float cosPitch = std::cos(m_cameraPitch);

    const float forward[3] = {
        cosPitch * std::cos(m_cameraYaw),
        cosPitch * std::sin(m_cameraYaw),
        std::sin(m_cameraPitch),
    };

    const float right[3] = {
        std::sin(m_cameraYaw),
        -std::cos(m_cameraYaw),
        0.0f,
    };

    float speed = m_cameraSpeed * deltaSeconds;

    if (m_keys[size_t(EditorKey::Shift)])
    {
        speed *= 3.0f;
    }

    float movement[3] = { 0.0f, 0.0f, 0.0f };

    const auto addAxis = [&](EditorKey key, const float *axis, float scale) {
        if (m_keys[size_t(key)])
        {
            movement[0] += axis[0] * scale;
            movement[1] += axis[1] * scale;
            movement[2] += axis[2] * scale;
        }
    };

    addAxis(EditorKey::W, forward, speed);
    addAxis(EditorKey::S, forward, -speed);
    addAxis(EditorKey::D, right, speed);
    addAxis(EditorKey::A, right, -speed);

    if (m_keys[size_t(EditorKey::E)] || m_keys[size_t(EditorKey::Space)])
    {
        movement[2] += speed;
    }

    if (m_keys[size_t(EditorKey::Q)] || m_keys[size_t(EditorKey::Ctrl)])
    {
        movement[2] -= speed;
    }

    for (int axis = 0; axis < 3; axis++)
    {
        m_cameraPosition[axis] += movement[axis];
    }
}

void EditorApp::SunDirection(float direction[3]) const
{
    EditorSunDirectionToSun(m_sun, direction);
}

void EditorApp::UploadSun()
{
    m_runtime.UploadSun(m_instance, [this](const char *msg) { PrintMessage(msg, this); });
}

void EditorApp::TriggerTestShockwave()
{
    const float cosPitch = std::cos(m_cameraPitch);
    const float forward[3] = {
        cosPitch * std::cos(m_cameraYaw),
        cosPitch * std::sin(m_cameraYaw),
        std::sin(m_cameraPitch),
    };
    QrFloat3D origin = { m_cameraPosition[0], m_cameraPosition[1], m_cameraPosition[2] };
    EditorMetersPoint(origin);
    for (int axis = 0; axis < 3; axis++)
    {
        m_testShockwaveOriginMeters[axis] = origin.data[axis] + forward[axis] * 4.0f;
    }
    m_testShockwaveActive = true;
    m_testShockwaveElapsed = 0.0f;
}

void EditorApp::TriggerTestWaterDrops()
{
    m_settings.waterDropsEnabled = true;
    m_testWaterDropsActive = true;
    m_testWaterDropsElapsed = 0.0f;
}

namespace
{

QrDistortionPrimitive MakePreviewHeatHazePrimitive(const float camPos[3], float yaw, float pitch)
{
    const float cosPitch = std::cos(pitch);
    const float forward[3] = {
        cosPitch * std::cos(yaw),
        cosPitch * std::sin(yaw),
        std::sin(pitch),
    };
    QrFloat3D origin = { camPos[0], camPos[1], camPos[2] };
    EditorMetersPoint(origin);

    QrDistortionPrimitive prim = {};
    prim.type = QR_DISTORTION_TYPE_HEAT_HAZE;
    prim.position = {
        origin.data[0] + forward[0] * 3.0f,
        origin.data[1] + forward[1] * 3.0f,
        origin.data[2] + forward[2] * 3.0f,
    };
    prim.radius = 0.75f;
    prim.height = 1.5f;
    prim.strength = 1.0f;
    prim.frequency = 1.0f;
    prim.speed = 1.0f;
    prim.dispersion = 0.25f;
    prim.fade = 1.0f;
    return prim;
}

QrDistortionPrimitive MakeTestShockwavePrimitive(const float originMeters[3], float elapsed)
{
    constexpr float kShockwaveDuration = 0.85f;
    const float t = std::clamp(elapsed / kShockwaveDuration, 0.0f, 1.0f);
    const float inv = 1.0f - t;
    const float ease = 1.0f - inv * inv * inv;
    QrDistortionPrimitive prim = {};
    prim.type = QR_DISTORTION_TYPE_SHOCKWAVE;
    prim.position = { originMeters[0], originMeters[1], originMeters[2] };
    prim.radius = 0.2f + (4.2f - 0.2f) * ease;
    prim.height = 0.60f;
    prim.strength = 1.85f;
    prim.frequency = 1.0f;
    prim.speed = 1.0f;
    prim.dispersion = 0.85f;
    prim.rimHighlight = 0.35f;
    prim.fade = std::pow(std::clamp(1.0f - ease, 0.0f, 1.0f), 1.25f);
    return prim;
}

} // namespace

void EditorApp::UploadDistortions()
{
    if (m_instance == nullptr)
    {
        return;
    }

    std::vector<QrDistortionPrimitive> extras;
    if (m_previewHeatHaze)
    {
        extras.push_back(MakePreviewHeatHazePrimitive(m_cameraPosition, m_cameraYaw, m_cameraPitch));
    }
    if (m_testShockwaveActive)
    {
        extras.push_back(MakeTestShockwavePrimitive(m_testShockwaveOriginMeters,
                                                    m_testShockwaveElapsed));
    }
    if (IsEntityFxPreviewActive())
    {
        m_entityFx.previewRuntime.CollectDistortions(extras);
        if (m_entityFx.showNativePreview && m_entityFx.nativePreview.hasEffect)
        {
            const qray::fx::EffectBinding *binding =
                (m_entityFx.selectedBinding >= 0 &&
                 size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
                    ? &m_entityFx.bindings[size_t(m_entityFx.selectedBinding)]
                    : nullptr;
            const NativeEffectPreviewModifiers mods =
                ComputeNativeEffectPreviewModifiers(binding, m_entityFx.applyHideInPreview);
            std::vector<QrDistortionPrimitive> nativeDistortions;
            BuildNativeEffectPreviewDistortions(m_entityFx.nativePreview,
                                                ComputeEntityFxPreviewFrame(), mods,
                                                nativeDistortions);
            extras.insert(extras.end(), nativeDistortions.begin(), nativeDistortions.end());
        }
    }

    const QrResult result =
        m_runtime.UploadDistortions(m_instance, extras.empty() ? nullptr : &extras);
    if (result != QR_SUCCESS)
    {
        static bool loggedDistortionError = false;
        if (!loggedDistortionError)
        {
            loggedDistortionError = true;
            PrintMessage(("distortions: " + std::string(qrGetResultDescription(result))).c_str(),
                         this);
        }
    }
}

void EditorApp::UploadLight(const EditorLight &light, uint64_t uniqueID, QrResult &lastResult)
{
    lastResult = EditorSceneRuntime::UploadSingleLight(m_instance, light, uniqueID);
}

void EditorApp::UploadLights()
{
    const auto logFn = [this](const char *msg) { PrintMessage(msg, this); };
    const bool animateStyles = ShouldAnimateEditorLightStyles(
        m_editorMode, m_previewLightStyles, m_runtime.particleEmitters);
    QrResult lastResult = m_runtime.UploadLights(m_instance, m_frameTimeSeconds, animateStyles, logFn);

    if (m_torchMode && lastResult == QR_SUCCESS)
    {
        UploadTorchLight(lastResult);
    }

    const bool showFillLight = (m_editorMode == EditorMode::Effects)
                                   ? (IsPreviewStageActive() && m_entityFx.previewLight)
                                   : (IsModelPreviewActive() && m_previewLight);
    if (showFillLight && lastResult == QR_SUCCESS)
    {
        UploadPreviewLight(lastResult);
    }
    if (IsEntityFxPreviewActive() && m_instance != nullptr)
    {
        m_entityFx.previewRuntime.SubmitLights(m_instance);
        UploadNativeEffectPreviewLights(lastResult);
    }

    if (lastResult != QR_SUCCESS)
    {
        static bool logged = false;

        if (!logged)
        {
            logged = true;
            PrintMessage(("lights: " + std::string(qrGetResultDescription(lastResult))).c_str(),
                         this);
        }
    }
}

namespace
{
std::string NormalizeEmitterBase(const std::string &name)
{
    return NormalizeEmitterNameBase(name);
}

void BuildEmitterLookupCandidates(const std::string &name, std::vector<std::string> &outNames)
{
    BuildEmitterOverrideCandidates(name, outNames);
}

const EditorEmitterLightOverride *FindOverrideByExactName(
    const std::vector<EditorEmitterLightOverride> &list, const std::string &key)
{
    return FindEmitterOverrideExact(list, key);
}

const EditorGeneratedLightBase *FindGeneratedBaseForLight(
    const std::vector<EditorGeneratedLightBase> &bases, const EditorLight &light)
{
    for (const EditorGeneratedLightBase &b : bases)
    {
        if (b.uniqueID == light.emitterUniqueID && b.name == light.className)
        {
            return &b;
        }
    }
    return nullptr;
}

void CopyEffectiveRadiometry(const EditorLight &light, const EditorGeneratedLightBase *basePtr,
                             const EditorEmitterLightOverride *ov,
                             EditorEmitterLightOverride &out)
{
    out.radius =
        basePtr != nullptr ? basePtr->defaultRadiusMeters : (light.radius / kEditorUnitsPerMeter);
    if (basePtr != nullptr)
    {
        std::copy_n(basePtr->baseColor, 3, out.color);
    }

    if (ov == nullptr)
    {
        return;
    }

    out.hasRadius = ov->hasRadius;
    if (ov->hasRadius)
    {
        out.radius = ov->radius;
    }
    out.hasIntensity = ov->hasIntensity;
    if (ov->hasIntensity)
    {
        out.intensity = ov->intensity;
    }
    out.hasOffset = ov->hasOffset;
    if (ov->hasOffset)
    {
        std::copy_n(ov->offset, 3, out.offset);
    }
    out.hasColor = ov->hasColor;
    if (ov->hasColor)
    {
        std::copy_n(ov->color, 3, out.color);
    }
}

void CopyEffectiveSpotAndFlags(const EditorLight &light, const EditorGeneratedLightBase *basePtr,
                               const EditorEmitterLightOverride *ov, bool hasOwnInstance,
                               EditorEmitterLightOverride &out)
{
    out.spot = basePtr != nullptr ? basePtr->spot : light.spot;
    std::copy_n(basePtr != nullptr ? basePtr->direction : light.direction, 3, out.dir);
    out.angleInner = basePtr != nullptr ? basePtr->angleInner : light.angleInner;
    out.angleOuter = basePtr != nullptr ? basePtr->angleOuter : light.angleOuter;
    out.groupEdit = !hasOwnInstance;
    out.enabled = light.enabled;

    if (ov == nullptr)
    {
        return;
    }

    out.hasStyle = ov->hasStyle;
    out.style = ov->hasStyle ? ov->style : 0;
    out.hasSpot = ov->hasSpot;
    if (ov->hasSpot)
    {
        out.spot = ov->spot;
    }
    out.hasDir = ov->hasDir;
    if (ov->hasDir)
    {
        std::copy_n(ov->dir, 3, out.dir);
    }
    out.hasAngles = ov->hasAngles;
    if (ov->hasAngles)
    {
        out.angleInner = ov->angleInner;
        out.angleOuter = ov->angleOuter;
    }
    out.forceRasterize = ov->forceRasterize;
    out.enabled = ov->enabled;
    if (hasOwnInstance || !ov->groupEdit)
    {
        out.groupEdit = false;
    }
}

void CopyEffectiveShafts(const EditorLight &light, const EditorGeneratedLightBase *basePtr,
                         const EditorEmitterLightOverride *ov, EditorEmitterLightOverride &out)
{
    out.lightShafts = basePtr != nullptr ? basePtr->lightShafts : light.lightShafts;
    out.lightShaftsPower = basePtr != nullptr ? basePtr->lightShaftsPower : light.lightShaftsPower;
    out.lightShaftsDistance =
        basePtr != nullptr ? basePtr->lightShaftsDistance : light.lightShaftsDistance;
    out.lightShaftsFalloff =
        basePtr != nullptr ? basePtr->lightShaftsFalloff : light.lightShaftsFalloff;

    if (ov == nullptr)
    {
        return;
    }

    out.hasLightShafts = ov->hasLightShafts;
    if (ov->hasLightShafts)
    {
        out.lightShafts = ov->lightShafts;
    }
    out.hasLightShaftsPower = ov->hasLightShaftsPower;
    if (ov->hasLightShaftsPower)
    {
        out.lightShaftsPower = ov->lightShaftsPower;
    }
    out.hasLightShaftsDistance = ov->hasLightShaftsDistance;
    if (ov->hasLightShaftsDistance)
    {
        out.lightShaftsDistance = ov->lightShaftsDistance;
    }
    out.hasLightShaftsFalloff = ov->hasLightShaftsFalloff;
    if (ov->hasLightShaftsFalloff)
    {
        out.lightShaftsFalloff = ov->lightShaftsFalloff;
    }
}

void CopyEffectiveHeatHaze(const EditorEmitterLightOverride *ov, EditorEmitterLightOverride &out)
{
    out.heatHaze = false;
    out.heatHazeStrength = 1.0f;
    out.heatHazeRadius = 0.75f;
    out.heatHazeHeight = 1.5f;

    if (ov == nullptr)
    {
        return;
    }

    out.hasHeatHaze = ov->hasHeatHaze;
    if (ov->hasHeatHaze)
    {
        out.heatHaze = ov->heatHaze;
    }
    out.hasHeatHazeStrength = ov->hasHeatHazeStrength;
    if (ov->hasHeatHazeStrength)
    {
        out.heatHazeStrength = ov->heatHazeStrength;
    }
    out.hasHeatHazeRadius = ov->hasHeatHazeRadius;
    if (ov->hasHeatHazeRadius)
    {
        out.heatHazeRadius = ov->heatHazeRadius;
    }
    out.hasHeatHazeHeight = ov->hasHeatHazeHeight;
    if (ov->hasHeatHazeHeight)
    {
        out.heatHazeHeight = ov->heatHazeHeight;
    }
}

void CopyEffectiveEffects(const EditorLight &light, const EditorGeneratedLightBase *basePtr,
                          const EditorEmitterLightOverride *ov, EditorEmitterLightOverride &out)
{
    CopyEffectiveShafts(light, basePtr, ov, out);
    CopyEffectiveHeatHaze(ov, out);
}

void MaybeAppendEmitterLightsYaml(std::string &merged,
                                  const std::vector<EditorEmitterLightOverride> &current,
                                  const std::vector<EditorEmitterLightOverride> &baseline)
{
    if (RenderEmitterLightsBlock(current) != RenderEmitterLightsBlock(baseline))
    {
        merged = MergeEmitterLightsYaml(merged, current);
    }
}

} // namespace

void EditorApp::BuildEmissiveLights()
{
    m_lastLightBuildSettings = m_settings;
    m_hasLightBuildSettings = true;

    const std::vector<SavedLightToken> savedSel =
        CaptureLightSelectionTokens(m_scene.lights, m_selectedLights, m_selectedLight);
    m_runtime.BuildEmissiveLights(
        m_instance, m_assets, m_material, [this](const char *msg) { PrintMessage(msg, this); });

    m_selectedLights.clear();
    m_selectedLight = -1;
    for (const SavedLightToken &s : savedSel)
    {
        const int32_t matched = MatchSavedLightTokenIndex(m_scene.lights, s);
        if (matched >= 0 &&
            std::find(m_selectedLights.begin(), m_selectedLights.end(), matched) ==
                m_selectedLights.end())
        {
            m_selectedLights.push_back(matched);
        }
    }
    SyncPrimaryLightSelection();
}

const EditorEmitterLightOverride *EditorApp::FindEmitterOverride(const std::string &name,
                                                                 uint64_t uniqueID) const
{
    return FindEditorEmitterOverride(m_emitterLightOverrides, name, uniqueID);
}

bool EditorApp::HasOwnEmitterInstanceOverride(int32_t lightIndex) const
{
    if (lightIndex < 0 || size_t(lightIndex) >= m_scene.lights.size())
    {
        return false;
    }

    const EditorLight &light = m_scene.lights[size_t(lightIndex)];
    if (light.emitterUniqueID == 0 || light.className.empty())
    {
        return false;
    }

    std::vector<std::string> candidates;
    BuildEmitterLookupCandidates(light.className, candidates);
    const std::string suffix = "#" + std::to_string(light.emitterUniqueID);

    for (const std::string &base : candidates)
    {
        if (FindOverrideByExactName(m_emitterLightOverrides, base + suffix) != nullptr)
        {
            return true;
        }
    }
    return false;
}

EditorEmitterLightOverride EditorApp::EffectiveEmitterOverride(int32_t lightIndex) const
{
    EditorEmitterLightOverride out;
    if (lightIndex < 0 || size_t(lightIndex) >= m_scene.lights.size())
    {
        return out;
    }

    const EditorLight &light = m_scene.lights[size_t(lightIndex)];
    const EditorEmitterLightOverride *ov =
        FindEmitterOverride(light.className, light.emitterUniqueID);
    const EditorGeneratedLightBase *basePtr = FindGeneratedBaseForLight(m_generatedLightBases, light);
    const bool hasOwn = HasOwnEmitterInstanceOverride(lightIndex);

    out.name = NormalizeEmitterBase(light.className);
    CopyEffectiveRadiometry(light, basePtr, ov, out);
    CopyEffectiveSpotAndFlags(light, basePtr, ov, hasOwn, out);
    CopyEffectiveEffects(light, basePtr, ov, out);
    return out;
}

void EditorApp::ApplyEntityEmitterEdit(int32_t lightIndex,
                                       const EditorEmitterLightOverride &edited,
                                       bool reapply)
{
    if (lightIndex < 0 || size_t(lightIndex) >= m_scene.lights.size())
    {
        return;
    }

    const EditorLight &light = m_scene.lights[size_t(lightIndex)];
    if (light.emitterUniqueID == 0 || light.className.empty())
    {
        return;
    }

    const bool ownInstance = HasOwnEmitterInstanceOverride(lightIndex) || !edited.groupEdit;
    std::vector<std::string> candidates;
    BuildEmitterLookupCandidates(light.className, candidates);
    std::string targetKey = candidates.empty() ? NormalizeEmitterBase(light.className) : candidates.front();
    if (ownInstance)
    {
        targetKey += "#" + std::to_string(light.emitterUniqueID);
    }

    EditorEmitterLightOverride *slot = nullptr;
    for (EditorEmitterLightOverride &ov : m_emitterLightOverrides)
    {
        if (LowercaseName(ov.name) == targetKey)
        {
            slot = &ov;
            break;
        }
    }

    if (slot == nullptr)
    {
        m_emitterLightOverrides.emplace_back();
        slot = &m_emitterLightOverrides.back();
    }

    *slot = edited;
    slot->name = targetKey;
    slot->groupEdit = !ownInstance;
    if (reapply)
    {
        ReapplyGeneratedLights();
    }
}

void EditorApp::SetEntityLightGroupEdit(int32_t lightIndex, bool groupEdit)
{
    if (lightIndex < 0 || size_t(lightIndex) >= m_scene.lights.size())
    {
        return;
    }

    const EditorLight &light = m_scene.lights[size_t(lightIndex)];
    if (light.emitterUniqueID == 0 || light.className.empty())
    {
        return;
    }

    std::vector<std::string> candidates;
    BuildEmitterLookupCandidates(light.className, candidates);
    const std::string suffix = "#" + std::to_string(light.emitterUniqueID);

    if (groupEdit)
    {
        m_emitterLightOverrides.erase(
            std::remove_if(m_emitterLightOverrides.begin(), m_emitterLightOverrides.end(),
                           [&candidates, &suffix](const EditorEmitterLightOverride &ov) {
                               const std::string lower = LowercaseName(ov.name);
                               for (const std::string &base : candidates)
                               {
                                   if (lower == base + suffix)
                                   {
                                       return true;
                                   }
                               }
                               return false;
                           }),
            m_emitterLightOverrides.end());
        ReapplyGeneratedLights();
        return;
    }

    EditorEmitterLightOverride own = EffectiveEmitterOverride(lightIndex);
    own.groupEdit = false;
    ApplyEntityEmitterEdit(lightIndex, own);
}

void EditorApp::ResetEntityEmitterLight(int32_t lightIndex)
{
    if (lightIndex < 0 || size_t(lightIndex) >= m_scene.lights.size())
    {
        return;
    }

    const EditorLight &light = m_scene.lights[size_t(lightIndex)];
    if (light.emitterUniqueID == 0)
    {
        if (m_mapLightGroupEdit && !light.className.empty())
        {
            const std::string targetLower = LowercaseName(light.className);
            for (size_t i = 0; i < m_scene.lights.size(); ++i)
            {
                if (m_scene.lights[i].emitterUniqueID == 0 &&
                    LowercaseName(m_scene.lights[i].className) == targetLower)
                {
                    if (const EditorLight *base =
                            BaselineMapLightAt(int32_t(i), m_scene.lights, m_baselineMapLights))
                    {
                        m_scene.lights[i] = *base;
                    }
                }
            }
        }
        else if (const EditorLight *base =
                     BaselineMapLightAt(lightIndex, m_scene.lights, m_baselineMapLights))
        {
            m_scene.lights[size_t(lightIndex)] = *base;
        }
        ClearDirtyFlagIfClean();
        return;
    }

    if (ResetSingleEmitterOverride(light.className, light.emitterUniqueID, m_emitterLightOverrides,
                                   m_baselineEmitterOverrides))
    {
        ReapplyGeneratedLights();
    }
    ClearDirtyFlagIfClean();
}

void EditorApp::ReapplyGeneratedLights()
{
    const std::vector<SavedLightToken> savedSel =
        CaptureLightSelectionTokens(m_scene.lights, m_selectedLights, m_selectedLight);
    m_runtime.ReapplyGeneratedLights();

    m_selectedLights.clear();
    m_selectedLight = -1;
    for (const SavedLightToken &s : savedSel)
    {
        const int32_t matched = MatchSavedLightTokenIndex(m_scene.lights, s);
        if (matched >= 0 &&
            std::find(m_selectedLights.begin(), m_selectedLights.end(), matched) ==
                m_selectedLights.end())
        {
            m_selectedLights.push_back(matched);
        }
    }
    SyncPrimaryLightSelection();
}

void EditorApp::RestoreSceneLightsAfterSessionReload()
{
    ReapplyGeneratedLights();
    SyncPrimaryLightSelection();
}

void EditorApp::ClearDirtyFlagIfClean()
{
    if (m_sceneLoaded && m_touchedMaterials.empty() && LevelFingerprint() == m_levelFingerprint &&
        ModelsFingerprint() == m_modelsFingerprint && !HasUnsavedSystemSettings() &&
        !HasUnsavedEffectsChanges())
    {
        m_levelTouched = false;
        m_modelsTouched = false;
        m_sessionDirty = false;
    }
}

namespace
{

bool DidDtalCoreSettingsChange(const EditorRenderSettings &a, const EditorRenderSettings &b)
{
    return a.truelight != b.truelight || a.levelLights != b.levelLights ||
           a.modelLights != b.modelLights || a.dtalProxy != b.dtalProxy ||
           a.dtalMinArea != b.dtalMinArea || a.dtalProxyMinArea != b.dtalProxyMinArea ||
           a.dtalGroups != b.dtalGroups || a.dtalSpacing != b.dtalSpacing ||
           a.emissionLightIntensity != b.emissionLightIntensity ||
           a.emissiveNee != b.emissiveNee || a.brightness != b.brightness ||
           a.globalLightMult != b.globalLightMult;
}

bool DidDtalLimitSettingsChange(const EditorRenderSettings &a, const EditorRenderSettings &b)
{
    return a.dtalMaxPolys != b.dtalMaxPolys || a.dtalMaxGroups != b.dtalMaxGroups ||
           a.dtalModelMinArea != b.dtalModelMinArea ||
           a.dtalProxyModelMinArea != b.dtalProxyModelMinArea ||
           a.dtalModelMaxPolys != b.dtalModelMaxPolys ||
           a.levelLightMaxPolys != b.levelLightMaxPolys ||
           a.dtalModelBudget != b.dtalModelBudget;
}

} // namespace

void EditorApp::RefreshGeneratedLightsIfSettingsChanged()
{
    if (!m_hasLightBuildSettings)
    {
        BuildEmissiveLights();
        return;
    }

    const EditorRenderSettings &prev = m_lastLightBuildSettings;
    const bool rebuildChanged =
        DidDtalCoreSettingsChange(m_settings, prev) || DidDtalLimitSettingsChange(m_settings, prev);

    if (rebuildChanged)
    {
        if (m_settings.emissiveNee != prev.emissiveNee || m_settings.truelight != prev.truelight)
        {
            m_materialsChanged = true;
        }
        BuildEmissiveLights();
    }
}


void EditorApp::UploadEmissiveLights()
{
    m_runtime.UploadEmissiveLights(
        m_instance, float(m_frameTimeSeconds),
        m_previewLevelEntityDtalLights.empty() ? nullptr : &m_previewLevelEntityDtalLights,
        [this](const char *msg) { PrintMessage(msg, this); });
}

void EditorApp::ViewBasis(float side[3], float up[3], float forward[3]) const
{
    // The same basis LookAt builds the view matrix from, so a ray cast here and a vertex
    // projected with the same basis agree with what the frame draws.
    const float cosPitch = std::cos(m_cameraPitch);

    forward[0] = cosPitch * std::cos(m_cameraYaw);
    forward[1] = cosPitch * std::sin(m_cameraYaw);
    forward[2] = std::sin(m_cameraPitch);

    const float worldUp[3] = { 0.0f, 0.0f, 1.0f };

    side[0] = forward[1] * worldUp[2] - forward[2] * worldUp[1];
    side[1] = forward[2] * worldUp[0] - forward[0] * worldUp[2];
    side[2] = forward[0] * worldUp[1] - forward[1] * worldUp[0];

    const float sideLength = std::sqrt(side[0] * side[0] + side[1] * side[1] + side[2] * side[2]);

    if (sideLength > 1e-6f)
    {
        side[0] /= sideLength;
        side[1] /= sideLength;
        side[2] /= sideLength;
    }
    else
    {
        side[0] = 1.0f;
        side[1] = 0.0f;
        side[2] = 0.0f;
    }

    up[0] = side[1] * forward[2] - side[2] * forward[1];
    up[1] = side[2] * forward[0] - side[0] * forward[2];
    up[2] = side[0] * forward[1] - side[1] * forward[0];
}

float EditorApp::FovYRadians() const
{
    return EditorFovYRadians(m_settings, float(m_clientWidth), float(m_clientHeight));
}

namespace
{
// One light of either list, so the pick walks the map's lights and the editor's own in the
// same pass and reports which list the winner came from.
struct EditorLightRef
{
    const EditorLight *light = nullptr;
    bool custom = false;
    int32_t index = -1;
};

void CollectEditorLights(const std::vector<EditorLight> &mapLights,
                         const std::vector<EditorLight> &customLights,
                         bool includeMapLights,
                         std::vector<EditorLightRef> &outLights)
{
    outLights.clear();
    outLights.reserve((includeMapLights ? mapLights.size() : 0) + customLights.size());

    for (size_t index = 0; includeMapLights && index < mapLights.size(); index++)
    {
        outLights.push_back({ &mapLights[index], false, int32_t(index) });
    }

    for (size_t index = 0; index < customLights.size(); index++)
    {
        outLights.push_back({ &customLights[index], true, int32_t(index) });
    }
}
} // namespace

int32_t EditorApp::PickLight(const float origin[3], const float direction[3], float &outDistance,
                             bool &outCustom) const
{
    // QRE_LightUnderCrosshair accepts the light nearest the crosshair ray rather than one exactly
    // under it, because a light is drawn as a small gizmo, not as a surface.
    int32_t bestLight = -1;
    bool bestCustom = false;
    float bestDistance = 0.0f;

    std::vector<EditorLightRef> lights;
    CollectEditorLights(m_scene.lights, m_customLights, true, lights);

    for (const EditorLightRef &candidate : lights)
    {
        const EditorLight &light = *candidate.light;
        float pos[3] = {};
        EffectiveLightPosition(light, pos);
        const float toLight[3] = {
            pos[0] - origin[0],
            pos[1] - origin[1],
            pos[2] - origin[2],
        };

        const float along = toLight[0] * direction[0] + toLight[1] * direction[1] +
                            toLight[2] * direction[2];

        if (along <= 0.0f)
        {
            continue;
        }

        const float perpendicular[3] = {
            toLight[0] - direction[0] * along,
            toLight[1] - direction[1] * along,
            toLight[2] - direction[2] * along,
        };

        const float distanceSquared = perpendicular[0] * perpendicular[0] +
                                      perpendicular[1] * perpendicular[1] +
                                      perpendicular[2] * perpendicular[2];
        const float pickRadius = std::max(light.radius, kLightPickRadiusUnits);

        if (distanceSquared > pickRadius * pickRadius)
        {
            continue;
        }

        if (bestLight < 0 || along < bestDistance)
        {
            bestLight = candidate.index;
            bestCustom = candidate.custom;
            bestDistance = along;
        }
    }

    outDistance = bestDistance;
    outCustom = bestCustom;
    return bestLight;
}

void EditorApp::ClearSelection()
{
    m_selectedSurface = -1;
    m_selectedFace = -1;
    m_selectedSurfaceIslands.clear();
    m_selectedSurfaceFaces.clear();
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    m_hasPickPoint = false;
    m_pickCluster = 0;
}

void EditorApp::ClearSurfaceSelection()
{
    m_selectedSurface = -1;
    m_selectedFace = -1;
    m_selectedSurfaceIslands.clear();
    m_selectedSurfaceFaces.clear();
}

void EditorApp::MarkSurfacesEdited()
{
    m_surfacesChanged = true;
    m_levelTouched = true;
    m_sessionDirty = true;
}

void EditorApp::ClearLightSelection()
{
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    if (m_editorMode == EditorMode::Light)
    {
        m_hasPickPoint = false;
        m_pickCluster = 0;
    }
}

EditorLight *EditorApp::SelectedLight()
{
    if (m_selectedLight >= 0 && size_t(m_selectedLight) < m_scene.lights.size())
    {
        return &m_scene.lights[size_t(m_selectedLight)];
    }

    if (m_selectedCustomLight >= 0 && size_t(m_selectedCustomLight) < m_customLights.size())
    {
        return &m_customLights[size_t(m_selectedCustomLight)];
    }

    return nullptr;
}

std::string EditorApp::SelectedLightLabel() const
{
    if (m_selectedLight >= 0 && size_t(m_selectedLight) < m_scene.lights.size())
    {
        return "light " + std::to_string(m_selectedLight);
    }

    if (m_selectedCustomLight >= 0 && size_t(m_selectedCustomLight) < m_customLights.size())
    {
        return "custom " + std::to_string(m_selectedCustomLight);
    }

    return "no light";
}

uint64_t EditorApp::SelectedLightUniqueID() const
{
    if (m_selectedLight >= 0 && size_t(m_selectedLight) < m_scene.lights.size())
    {
        return LightUniqueID(size_t(m_selectedLight));
    }

    if (m_selectedCustomLight >= 0 && size_t(m_selectedCustomLight) < m_customLights.size())
    {
        return CustomLightUniqueID(size_t(m_selectedCustomLight));
    }

    return 0;
}

// A copy the author has to find again: the game editor steps a Duplicate 32 units up, which is
// just enough to see the second light next to the first.
constexpr float kDuplicateStepUnits = 32.0f;

// Stands a light off the surface it was cloned onto, so it does not sit inside the face.
constexpr float kCloneOffsetUnits = 8.0f;

void EditorApp::AddCustomLight(const EditorLight *source, LightSpawn spawn)
{
    EditorLight light;

    if (source != nullptr)
    {
        light = *source;
        // The copy is a light of its own: it keeps the authored colour, cone and style but gets
        // its own position slot, so the two can be aimed separately.
        light.className.clear();
    }
    else
    {
        SetEditorLightIntensity(light, kEditorNewLightIntensity);
        light.radius = kEditorNewLightRadiusUnits;
    }

    float ray[3] = {};
    float rayLength = 0.0f;

    if (spawn == LightSpawn::Clone && m_hasPickPoint)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            ray[axis] = m_pickPoint[axis] - m_cameraPosition[axis];
        }

        rayLength = std::sqrt(ray[0] * ray[0] + ray[1] * ray[1] + ray[2] * ray[2]);
    }

    if (rayLength > 1e-4f)
    {
        // Clone lands on what the author looks at, aimed the same way as Place at pick: a copy
        // that kept the original's aim would light the space behind the picked face.
        for (int axis = 0; axis < 3; axis++)
        {
            ray[axis] /= rayLength;
            light.position[axis] = m_pickPoint[axis] - ray[axis] * kCloneOffsetUnits;
            light.direction[axis] = ray[axis];
        }
    }
    else if (spawn == LightSpawn::Duplicate && source != nullptr)
    {
        // A duplicate is not aimed at anything new, so it keeps the original's direction and
        // only steps out of it.
        light.position[2] += kDuplicateStepUnits;
    }
    else
    {
        // A fresh light lands where the camera looks: inside the map and in front of the
        // author, rather than at the world origin, where there is usually a wall.
        float side[3] = {};
        float up[3] = {};
        float forward[3] = {};
        ViewBasis(side, up, forward);

        constexpr float kSpawnDistanceUnits = 96.0f;

        for (int axis = 0; axis < 3; axis++)
        {
            light.position[axis] = m_cameraPosition[axis] + forward[axis] * kSpawnDistanceUnits;
        }
    }

    light.cluster = ResolveEditorLightCluster(m_scene, light.position);

    if (light.cluster == QR_CLUSTER_NONE && m_pickCluster != 0)
    {
        light.cluster = m_pickCluster;
    }

    m_customLights.push_back(light);
    SelectLight(int32_t(m_customLights.size()) - 1, true);

    PrintMessage((SelectedLightLabel() + ": added at " + std::to_string(int32_t(light.position[0])) +
                  " " + std::to_string(int32_t(light.position[1])) + " " +
                  std::to_string(int32_t(light.position[2])) + " cluster " +
                  std::to_string(light.cluster))
                     .c_str(),
                 this);
}

void EditorApp::DuplicateSelectedLight()
{
    const EditorLight *selected = SelectedLight();

    if (selected == nullptr)
    {
        PrintMessage("duplicate: pick a light first", this);
        return;
    }

    AddCustomLight(selected, LightSpawn::Duplicate);
    PrintMessage((SelectedLightLabel() + ": duplicated").c_str(), this);
}

void EditorApp::CloneSelectedLight()
{
    const EditorLight *selected = SelectedLight();

    if (selected == nullptr)
    {
        PrintMessage("clone: pick a light first", this);
        return;
    }

    AddCustomLight(selected, LightSpawn::Clone);
    PrintMessage((SelectedLightLabel() + ": cloned").c_str(), this);
}

void EditorApp::CopySelectedLights()
{
    std::vector<EditorLight> copied = BuildCopiedLights(
        m_scene.lights, m_selectedLights, m_selectedLight, m_customLights,
        m_selectedCustomLights, m_selectedCustomLight);
    if (copied.empty())
    {
        Notify("copy: select light(s) first");
        return;
    }

    float side[3] = {};
    float up[3] = {};
    float forward[3] = {};
    ViewBasis(side, up, forward);

    m_lightClipboard.lights = std::move(copied);
    std::copy_n(m_cameraPosition, 3, m_lightClipboard.copyCameraPos);
    std::copy_n(forward, 3, m_lightClipboard.copyCameraForward);
    m_lightClipboard.pasteCount = 0u;

    const std::string msg = "copied " + std::to_string(m_lightClipboard.lights.size()) +
                            (m_lightClipboard.lights.size() == 1 ? " light" : " lights");
    PrintMessage(("light: " + msg).c_str(), this);
    Notify(msg);
}

void EditorApp::PasteCopiedLights()
{
    if (m_lightClipboard.lights.empty())
    {
        Notify("paste: light clipboard is empty");
        return;
    }

    float side[3] = {};
    float up[3] = {};
    float forward[3] = {};
    ViewBasis(side, up, forward);

    std::vector<EditorLight> pasted =
        BuildPastedLights(m_lightClipboard, m_cameraPosition, forward);
    if (pasted.empty())
    {
        return;
    }

    std::vector<int32_t> newIndices;
    newIndices.reserve(pasted.size());
    for (EditorLight &light : pasted)
    {
        light.cluster = ResolveEditorLightCluster(m_scene, light.position);
        if (light.cluster == QR_CLUSTER_NONE && m_pickCluster != 0)
        {
            light.cluster = m_pickCluster;
        }
        const int32_t idx = int32_t(m_customLights.size());
        m_customLights.push_back(std::move(light));
        newIndices.push_back(idx);
    }

    m_selectedLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights = std::move(newIndices);
    m_selectedCustomLight = m_selectedCustomLights.back();
    m_lightTab = static_cast<int32_t>(EditorLightTab::Custom);

    const EditorLight &last = m_customLights[size_t(m_selectedCustomLight)];
    m_hasPickPoint = true;
    m_pickCluster = last.cluster;
    std::copy_n(last.position, 3, m_pickPoint);

    const std::string msg = "pasted " + std::to_string(pasted.size()) +
                            (pasted.size() == 1 ? " light" : " lights");
    PrintMessage(("light: " + msg).c_str(), this);
    Notify(msg);
}

namespace
{
std::vector<int32_t> CollectUniqueIndicesDesc(const std::vector<int32_t> &multi, int32_t single,
                                            size_t limit)
{
    std::vector<int32_t> out = multi;
    if (out.empty() && single >= 0)
    {
        out.push_back(single);
    }

    out.erase(std::remove_if(out.begin(), out.end(),
                             [limit](int32_t idx) { return idx < 0 || size_t(idx) >= limit; }),
              out.end());
    std::sort(out.begin(), out.end(), std::greater<int32_t>());
    out.erase(std::unique(out.begin(), out.end()), out.end());
    return out;
}

std::string FormatLightRemoveMessage(size_t removedEntity, int32_t lastEntityIdx,
                                     size_t removedCustom, int32_t lastCustomIdx,
                                     size_t disabledProtected)
{
    const size_t totalRemoved = removedEntity + removedCustom;
    if (totalRemoved == 1 && disabledProtected == 0)
    {
        return (removedEntity == 1) ? ("light " + std::to_string(lastEntityIdx) + ": removed")
                                    : ("custom " + std::to_string(lastCustomIdx) + ": removed");
    }
    if (totalRemoved > 0 && disabledProtected > 0)
    {
        return "removed " + std::to_string(totalRemoved) + " lights, disabled " +
               std::to_string(disabledProtected) + " model lights";
    }
    if (totalRemoved > 0)
    {
        return "removed " + std::to_string(totalRemoved) + " lights";
    }
    if (disabledProtected == 1)
    {
        return "light " + std::to_string(lastEntityIdx) + ": disabled";
    }
    return "disabled " + std::to_string(disabledProtected) + " model lights";
}
} // namespace

void EditorApp::RemoveSelectedLights()
{
    const std::vector<int32_t> entityIndices =
        CollectUniqueIndicesDesc(m_selectedLights, m_selectedLight, m_scene.lights.size());
    const std::vector<int32_t> customIndices = CollectUniqueIndicesDesc(
        m_selectedCustomLights, m_selectedCustomLight, m_customLights.size());

    if (entityIndices.empty() && customIndices.empty())
    {
        return;
    }

    const std::vector<std::string> lightModels = ActiveLightModels();
    size_t removedEntity = 0;
    size_t disabledEmitters = 0;
    size_t disabledMapModels = 0;
    int32_t lastEntityIdx = -1;
    for (int32_t idx : entityIndices)
    {
        lastEntityIdx = idx;
        EditorLight &light = m_scene.lights[size_t(idx)];
        if (light.emitterUniqueID != 0)
        {
            EditorEmitterLightOverride ov = EffectiveEmitterOverride(idx);
            ov.enabled = false;
            ov.groupEdit = false;
            ApplyEntityEmitterEdit(idx, ov, false);
            disabledEmitters++;
            continue;
        }
        if (IsProtectedModelLight(m_scene, light, lightModels))
        {
            light.enabled = false;
            disabledMapModels++;
            continue;
        }
        m_scene.lights.erase(m_scene.lights.begin() + std::ptrdiff_t(idx));
        removedEntity++;
    }

    if (disabledEmitters > 0)
    {
        ReapplyGeneratedLights();
    }

    size_t removedCustom = 0;
    int32_t lastCustomIdx = -1;
    for (int32_t idx : customIndices)
    {
        lastCustomIdx = idx;
        m_customLights.erase(m_customLights.begin() + std::ptrdiff_t(idx));
        removedCustom++;
    }

    ClearLightSelection();
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    m_customPlacing = false;
    m_customCloning = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;

    const std::string msg =
        FormatLightRemoveMessage(removedEntity, lastEntityIdx, removedCustom, lastCustomIdx,
                                 disabledEmitters + disabledMapModels);
    PrintMessage(msg.c_str(), this);
}

void EditorApp::RemoveAllMapLights()
{
    const size_t beforeCount = m_scene.lights.size();
    m_scene.lights.erase(
        std::remove_if(m_scene.lights.begin(), m_scene.lights.end(),
                       [](const EditorLight &light) { return light.emitterUniqueID == 0; }),
        m_scene.lights.end());
    const size_t removedMapLights = beforeCount - m_scene.lights.size();
    if (removedMapLights == 0)
    {
        PrintMessage("remove all: no map entity lights to remove", this);
        return;
    }

    FinishGizmoDrag(false);
    FinishLightGrab(false);
    ClearLightSelection();
    ReapplyGeneratedLights();
    m_customPlacing = false;
    m_customCloning = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;

    const std::string msg = "removed " + std::to_string(removedMapLights) + " map light" +
                            (removedMapLights == 1 ? "" : "s");
    PrintMessage(msg.c_str(), this);
    Notify(msg);
}

void EditorApp::RemoveSelectedCustomLight()
{
    if (m_selectedCustomLights.size() > 1)
    {
        std::vector<int32_t> sorted = m_selectedCustomLights;
        std::sort(sorted.begin(), sorted.end(), std::greater<int32_t>());
        sorted.erase(std::unique(sorted.begin(), sorted.end()), sorted.end());
        size_t removed = 0;
        for (int32_t idx : sorted)
        {
            if (idx >= 0 && size_t(idx) < m_customLights.size())
            {
                m_customLights.erase(m_customLights.begin() + std::ptrdiff_t(idx));
                removed++;
            }
        }
        m_selectedCustomLights.clear();
        m_selectedCustomLight = -1;
        FinishGizmoDrag(false);
        FinishLightGrab(false);
        m_customPlacing = false;
        m_customCloning = -1;
        m_hoverCustomLight = -1;
        if (m_selectedLights.empty())
        {
            ClearLightSelection();
        }
        else
        {
            SyncPrimaryLightSelection();
        }
        PrintMessage(("removed " + std::to_string(removed) + " custom lights").c_str(), this);
        return;
    }

    if (m_selectedCustomLight < 0 || size_t(m_selectedCustomLight) >= m_customLights.size())
    {
        PrintMessage("remove: a map light belongs to the level, pick a custom one", this);
        return;
    }

    const size_t index = size_t(m_selectedCustomLight);
    const std::string label = "custom " + std::to_string(index);

    m_customLights.erase(m_customLights.begin() + std::ptrdiff_t(index));
    m_selectedCustomLights.clear();
    m_selectedCustomLight = -1;
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    m_customPlacing = false;
    m_customCloning = -1;
    m_hoverCustomLight = -1;
    if (m_selectedLights.empty())
    {
        // The lights past the removed one shift down, so an index that named one of them would now
        // silently name its neighbour: drop the selection rather than point at a different light.
        ClearLightSelection();
    }
    else
    {
        SyncPrimaryLightSelection();
    }

    PrintMessage((label + ": removed").c_str(), this);
}

void EditorApp::SelectLight(int32_t index, bool custom)
{
    const std::vector<EditorLight> &lights = custom ? m_customLights : m_scene.lights;

    if (index < 0 || size_t(index) >= lights.size())
    {
        return;
    }

    m_selectedLight = custom ? -1 : index;
    m_selectedCustomLight = custom ? index : -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    if (custom)
    {
        m_selectedCustomLights.push_back(index);
    }
    else
    {
        m_selectedLights.push_back(index);
    }

    const EditorLight &light = lights[size_t(index)];

    m_hasPickPoint = true;
    m_pickCluster = light.cluster;

    for (int axis = 0; axis < 3; axis++)
    {
        m_pickPoint[axis] = light.position[axis];
    }
}

size_t EditorApp::TotalSelectedLights() const
{
    return m_selectedLights.size() + m_selectedCustomLights.size();
}

bool EditorApp::HasMultiLightSelection() const
{
    return TotalSelectedLights() > 1u;
}

bool EditorApp::IsLightSelected(int32_t index, bool custom) const
{
    if (custom)
    {
        return m_selectedCustomLight == index ||
               std::find(m_selectedCustomLights.begin(), m_selectedCustomLights.end(), index) !=
                   m_selectedCustomLights.end();
    }
    return m_selectedLight == index ||
           std::find(m_selectedLights.begin(), m_selectedLights.end(), index) !=
               m_selectedLights.end();
}

void EditorApp::SyncPrimaryLightSelection()
{
    m_selectedLights.erase(
        std::remove_if(m_selectedLights.begin(), m_selectedLights.end(),
                       [this](int32_t idx) {
                           return idx < 0 || size_t(idx) >= m_scene.lights.size();
                       }),
        m_selectedLights.end());
    m_selectedCustomLights.erase(
        std::remove_if(m_selectedCustomLights.begin(), m_selectedCustomLights.end(),
                       [this](int32_t idx) {
                           return idx < 0 || size_t(idx) >= m_customLights.size();
                       }),
        m_selectedCustomLights.end());

    m_selectedLight = m_selectedLights.empty() ? -1 : m_selectedLights.front();
    m_selectedCustomLight =
        m_selectedCustomLights.empty() ? -1 : m_selectedCustomLights.front();
}

LightProjectionCamera EditorApp::MarqueeCamera() const
{
    const EditorCameraBasis basis = CameraBasis();
    LightProjectionCamera cam;
    std::copy_n(basis.origin, 3, cam.origin);
    std::copy_n(basis.forward, 3, cam.forward);
    std::copy_n(basis.right, 3, cam.right);
    std::copy_n(basis.up, 3, cam.up);
    cam.tanHalfFovX = basis.tanHalfFovX;
    cam.tanHalfFovY = basis.tanHalfFovY;
    cam.viewportWidth = basis.viewportWidth;
    cam.viewportHeight = basis.viewportHeight;
    cam.visibleMinX = 0.0f;
    cam.visibleMinY = std::max(0.0f, m_menuBarBottom);
    cam.visibleMaxX = (m_panelVisible && m_panelLeft > 0.0f) ? m_panelLeft : basis.viewportWidth;
    cam.visibleMaxY = basis.viewportHeight;
    return cam;
}

void EditorApp::CancelMarqueeSelection()
{
    const bool releaseCapture = m_marqueePending && !m_looking;
    m_marqueePending = false;
    m_marqueeDragging = false;
    m_marqueeAdditive = false;
    if (releaseCapture)
    {
        m_window.SetMouseCapture(false);
    }
}

void EditorApp::CommitSurfaceMarqueeSelection()
{
    const LightProjectionCamera cam = MarqueeCamera();
    EditorSurfaceMarqueeQuery query;
    query.startX = m_marqueeStart[0];
    query.startY = m_marqueeStart[1];
    query.endX = m_marqueeEnd[0];
    query.endY = m_marqueeEnd[1];
    query.additive = m_marqueeAdditive;
    query.singleFaceMode = (m_surfacePickGranularity == EditorSurfaceTargetGranularity::Face);
    query.includeDisabled = m_surfaceShowDisabled;
    query.existingIslands = &m_selectedSurfaceIslands;
    query.existingFaces = &m_selectedSurfaceFaces;

    const auto faceEnabled = [this](size_t s, size_t f) {
        return m_runtime.IsFaceRenderEnabled(s, f);
    };
    const EditorSurfaceMarqueeResult res =
        SelectVisibleSurfacesInMarquee(cam, m_scene, &m_materials, faceEnabled, query);

    m_selectedSurfaceIslands = res.islandIndices;
    m_selectedSurfaceFaces = res.faceRefs;
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();

    if (!m_selectedSurfaceIslands.empty())
    {
        const EditorSurfaceIsland &first =
            m_scene.surfaceIslands[size_t(m_selectedSurfaceIslands.front())];
        m_selectedSurface = int32_t(first.surfaceIndex);
        m_selectedFace = first.faceIndices.empty() ? 0 : int32_t(first.faceIndices.front());
        const int32_t matIdx =
            m_materials.IndexOf(m_scene.surfaces[first.surfaceIndex].textureName);
        if (matIdx >= 0)
        {
            m_selectedMaterial = matIdx;
            m_matSourceMode = 0;
        }
        std::copy_n(first.center, 3, m_pickPoint);
        m_hasPickPoint = true;
    }
    else if (!m_selectedSurfaceFaces.empty())
    {
        m_selectedSurface = m_selectedSurfaceFaces.front().first;
        m_selectedFace = m_selectedSurfaceFaces.front().second;
        const EditorSurface &surf = m_scene.surfaces[size_t(m_selectedSurface)];
        const int32_t matIdx = m_materials.IndexOf(surf.textureName);
        if (matIdx >= 0)
        {
            m_selectedMaterial = matIdx;
            m_matSourceMode = 0;
        }
        if (m_selectedFace >= 0 && size_t(m_selectedFace) < surf.faces.size())
        {
            const EditorSurfaceFace &face = surf.faces[size_t(m_selectedFace)];
            if (!face.positions.empty())
            {
                std::copy_n(face.positions[0].data, 3, m_pickPoint);
            }
            m_pickCluster = face.cluster;
        }
        m_hasPickPoint = true;
    }
    else
    {
        ClearSelection();
        PrintMessage("marquee: no visible surfaces in selection box", this);
        return;
    }

    const size_t count = m_surfacePickGranularity == EditorSurfaceTargetGranularity::Face
                             ? m_selectedSurfaceFaces.size()
                             : m_selectedSurfaceIslands.size();
    PrintMessage(("marquee: selected " + std::to_string(count) + " surface " +
                  (m_surfacePickGranularity == EditorSurfaceTargetGranularity::Face ? "face"
                                                                                    : "island") +
                  (count == 1u ? "" : "s"))
                     .c_str(),
                 this);
}

void EditorApp::ToggleHideSelectedSurfaceIslands()
{
    bool anyEnabled = false;
    for (int32_t idx : m_selectedSurfaceIslands)
    {
        if (idx >= 0 && size_t(idx) < m_scene.surfaceIslands.size() &&
            m_runtime.IsIslandRenderEnabled(size_t(idx)))
        {
            anyEnabled = true;
            break;
        }
    }
    const bool nextEnabled = !anyEnabled;
    for (int32_t idx : m_selectedSurfaceIslands)
    {
        if (idx >= 0 && size_t(idx) < m_scene.surfaceIslands.size())
        {
            EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
                m_runtime.surfaceState, m_scene.surfaceIslands[size_t(idx)].islandKey,
                EditorSurfaceTargetGranularity::Island);
            ov.hasEnabled = true;
            ov.enabled = nextEnabled;
        }
    }
    PruneIdentitySurfaceOverrides(m_runtime.surfaceState);
    MarkSurfacesEdited();
    Notify(nextEnabled ? "Enabled selected surface(s)" : "Disabled selected surface(s)");
}

namespace
{

bool IsValidAppSurfaceFaceRef(const EditorScene &scene, const std::pair<int32_t, int32_t> &sf)
{
    return sf.first >= 0 && size_t(sf.first) < scene.surfaces.size() && sf.second >= 0 &&
           size_t(sf.second) < scene.surfaces[size_t(sf.first)].faces.size();
}

} // namespace

void EditorApp::ToggleHideSelectedSurfaceFaces()
{
    std::vector<std::pair<int32_t, int32_t>> faces = m_selectedSurfaceFaces;
    if (faces.empty() && m_selectedSurface >= 0 && m_selectedFace >= 0)
    {
        faces.emplace_back(m_selectedSurface, m_selectedFace);
    }
    if (faces.empty())
    {
        return;
    }

    bool anyEnabled = false;
    for (const auto &sf : faces)
    {
        if (IsValidAppSurfaceFaceRef(m_scene, sf) &&
            m_runtime.IsFaceRenderEnabled(size_t(sf.first), size_t(sf.second)))
        {
            anyEnabled = true;
            break;
        }
    }
    const bool nextEnabled = !anyEnabled;
    for (const auto &sf : faces)
    {
        if (!IsValidAppSurfaceFaceRef(m_scene, sf))
        {
            continue;
        }
        const std::string fkey =
            BuildEditorSurfaceFaceKey(m_scene, size_t(sf.first), size_t(sf.second));
        EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
            m_runtime.surfaceState, fkey, EditorSurfaceTargetGranularity::Face);
        ov.hasEnabled = true;
        ov.enabled = nextEnabled;
    }
    PruneIdentitySurfaceOverrides(m_runtime.surfaceState);
    MarkSurfacesEdited();
    Notify(nextEnabled ? "Enabled selected face(s)" : "Disabled selected face(s)");
}

void EditorApp::ToggleHideSelectedSurfaces()
{
    if (m_surfacePickGranularity == EditorSurfaceTargetGranularity::Island &&
        !m_selectedSurfaceIslands.empty())
    {
        ToggleHideSelectedSurfaceIslands();
        return;
    }
    ToggleHideSelectedSurfaceFaces();
}

void EditorApp::DisableSelectedSurfaces()
{
    if (m_surfacePickGranularity == EditorSurfaceTargetGranularity::Island &&
        !m_selectedSurfaceIslands.empty())
    {
        for (int32_t idx : m_selectedSurfaceIslands)
        {
            if (idx >= 0 && size_t(idx) < m_scene.surfaceIslands.size())
            {
                EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
                    m_runtime.surfaceState, m_scene.surfaceIslands[size_t(idx)].islandKey,
                    EditorSurfaceTargetGranularity::Island);
                ov.hasEnabled = true;
                ov.enabled = false;
            }
        }
        PruneIdentitySurfaceOverrides(m_runtime.surfaceState);
        MarkSurfacesEdited();
        Notify("Disabled selected surface(s)");
        return;
    }

    std::vector<std::pair<int32_t, int32_t>> faces = m_selectedSurfaceFaces;
    if (faces.empty() && m_selectedSurface >= 0 && m_selectedFace >= 0)
    {
        faces.emplace_back(m_selectedSurface, m_selectedFace);
    }
    if (faces.empty())
    {
        return;
    }

    for (const auto &sf : faces)
    {
        if (sf.first >= 0 && size_t(sf.first) < m_scene.surfaces.size() && sf.second >= 0 &&
            size_t(sf.second) < m_scene.surfaces[size_t(sf.first)].faces.size())
        {
            const std::string fkey =
                BuildEditorSurfaceFaceKey(m_scene, size_t(sf.first), size_t(sf.second));
            EditorSurfaceOverride &ov = GetOrCreateEditorSurfaceOverride(
                m_runtime.surfaceState, fkey, EditorSurfaceTargetGranularity::Face);
            ov.hasEnabled = true;
            ov.enabled = false;
        }
    }
    PruneIdentitySurfaceOverrides(m_runtime.surfaceState);
    MarkSurfacesEdited();
    Notify("Disabled selected face(s)");
}

void EditorApp::FocusSelectedSurface()
{
    float target[3] = {};
    float normal[3] = { -0.7f, -0.7f, 0.45f };
    float dist = 96.0f;
    bool haveTarget = false;

    if (!m_selectedSurfaceIslands.empty() && m_selectedSurfaceIslands.front() >= 0 &&
        size_t(m_selectedSurfaceIslands.front()) < m_scene.surfaceIslands.size())
    {
        const EditorSurfaceIsland &isl =
            m_scene.surfaceIslands[size_t(m_selectedSurfaceIslands.front())];
        std::copy_n(isl.center, 3, target);
        if (isl.averageNormal[0] * isl.averageNormal[0] + isl.averageNormal[1] * isl.averageNormal[1] +
                isl.averageNormal[2] * isl.averageNormal[2] >
            0.01f)
        {
            std::copy_n(isl.averageNormal, 3, normal);
        }
        const float dx = isl.boundsMax[0] - isl.boundsMin[0];
        const float dy = isl.boundsMax[1] - isl.boundsMin[1];
        const float dz = isl.boundsMax[2] - isl.boundsMin[2];
        dist = std::max(72.0f, std::sqrt(dx * dx + dy * dy + dz * dz) * 1.35f);
        haveTarget = true;
    }
    else if (m_selectedSurface >= 0 && size_t(m_selectedSurface) < m_scene.surfaces.size() &&
             m_selectedFace >= 0 &&
             size_t(m_selectedFace) < m_scene.surfaces[size_t(m_selectedSurface)].faces.size())
    {
        const EditorSurfaceFace &face =
            m_scene.surfaces[size_t(m_selectedSurface)].faces[size_t(m_selectedFace)];
        if (!face.positions.empty())
        {
            for (const QrFloat3D &p : face.positions)
            {
                target[0] += p.data[0];
                target[1] += p.data[1];
                target[2] += p.data[2];
            }
            const float inv = 1.0f / float(face.positions.size());
            target[0] *= inv;
            target[1] *= inv;
            target[2] *= inv;
            std::copy_n(face.normal, 3, normal);
            haveTarget = true;
        }
    }
    if (!haveTarget)
    {
        return;
    }

    m_cameraPosition[0] = target[0] + normal[0] * dist;
    m_cameraPosition[1] = target[1] + normal[1] * dist;
    m_cameraPosition[2] = target[2] + normal[2] * dist + 12.0f;
    const float dx = target[0] - m_cameraPosition[0];
    const float dy = target[1] - m_cameraPosition[1];
    const float dz = target[2] - m_cameraPosition[2];
    const float horiz = std::hypot(dx, dy);
    m_cameraYaw = std::atan2(dy, dx) * (180.0f / 3.14159265358979323846f);
    m_cameraPitch = std::atan2(dz, std::max(1.0e-4f, horiz)) * (180.0f / 3.14159265358979323846f);
}

void EditorApp::CommitMarqueeSelection()
{
    if (m_editorMode == EditorMode::Overlays)
    {
        CommitOverlayMarqueeSelection();
        return;
    }
    if (m_editorMode == EditorMode::Material)
    {
        CommitSurfaceMarqueeSelection();
        return;
    }
    const LightProjectionCamera cam = MarqueeCamera();
    const MarqueeSelectionQuery query{
        m_marqueeStart[0], m_marqueeStart[1], m_marqueeEnd[0], m_marqueeEnd[1],
        m_marqueeAdditive, &m_selectedLights,  &m_selectedCustomLights,
    };
    const MarqueeLightSelectionResult res =
        SelectVisibleLightsInMarquee(cam, m_scene.lights, m_customLights, query);

    m_selectedLights = res.mapIndices;
    m_selectedCustomLights = res.customIndices;
    SyncPrimaryLightSelection();

    const size_t total = TotalSelectedLights();
    if (total == 0)
    {
        ClearLightSelection();
        PrintMessage("marquee: no visible lights in selection box", this);
        return;
    }

    if (m_selectedLights.empty() && !m_selectedCustomLights.empty())
    {
        m_lightTab = static_cast<int32_t>(EditorLightTab::Custom);
    }
    else if (!m_selectedLights.empty() && m_selectedCustomLights.empty())
    {
        m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
    }
    else if (!IsEditorLightSelectionTab(m_lightTab))
    {
        m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
    }

    if (const EditorLight *first = SelectedLight())
    {
        m_hasPickPoint = true;
        m_pickCluster = first->cluster;
        std::copy_n(first->position, 3, m_pickPoint);
    }

    PrintMessage(("marquee: selected " + std::to_string(total) + " dlight" +
                  (total == 1 ? "" : "s"))
                     .c_str(),
                 this);
}

void EditorApp::ResetMultiSelectedLightsToBaseline()
{
    const std::vector<int32_t> selectedLights = m_selectedLights;
    const std::vector<int32_t> selectedCustomLights = m_selectedCustomLights;
    bool anyEmitterReset = false;
    for (int32_t idx : selectedLights)
    {
        if (idx < 0 || size_t(idx) >= m_scene.lights.size())
        {
            continue;
        }
        const EditorLight &light = m_scene.lights[size_t(idx)];
        if (light.emitterUniqueID == 0)
        {
            if (const EditorLight *base =
                    BaselineMapLightAt(idx, m_scene.lights, m_baselineMapLights))
            {
                m_scene.lights[size_t(idx)] = *base;
            }
        }
        else if (ResetSingleEmitterOverride(light.className, light.emitterUniqueID,
                                            m_emitterLightOverrides, m_baselineEmitterOverrides))
        {
            anyEmitterReset = true;
        }
    }
    if (anyEmitterReset)
    {
        ReapplyGeneratedLights();
    }
    if (m_customLights.size() == m_baselineCustomLights.size())
    {
        for (int32_t idx : selectedCustomLights)
        {
            if (idx >= 0 && size_t(idx) < m_customLights.size())
            {
                m_customLights[size_t(idx)] = m_baselineCustomLights[size_t(idx)];
            }
        }
    }
    ClearDirtyFlagIfClean();
}

namespace
{
struct GizmoHoverQuery
{
    EditorApp::EditorMode mode = EditorApp::EditorMode::Material;
    int32_t selectedCustomLight = -1;
    bool dragging = false;
    bool dragDir = false;
    int32_t dragAxis = -1;
    bool grabDragging = false;
    bool uiWantsMouse = false;
    ImVec2 cursor = {};
};

void ResolvePanelGizmoHover(const EditorCameraBasis &cam, const std::vector<EditorLight> &customLights,
                            const GizmoHoverQuery &q, EditorApp::GizmoPart &outPart,
                            int32_t &outAxis)
{
    if (q.mode != EditorApp::EditorMode::Light || q.selectedCustomLight < 0 ||
        size_t(q.selectedCustomLight) >= customLights.size())
    {
        return;
    }

    if (q.dragging)
    {
        outPart = q.dragDir ? EditorApp::GizmoPart::SpotArc : EditorApp::GizmoPart::Axis;
        outAxis = q.dragAxis;
        return;
    }

    if (q.grabDragging)
    {
        outPart = EditorApp::GizmoPart::Center;
        outAxis = -1;
        return;
    }

    if (!q.uiWantsMouse)
    {
        const EditorLight &light = customLights[size_t(q.selectedCustomLight)];
        const EditorGizmoHit hit = HitTestEditorGizmo(
            cam, BuildCustomLightGizmoBasis(light), CustomLightGizmoArcMask(light), q.cursor.x,
            q.cursor.y);
        outPart = ToAppGizmoPart(hit.part);
        outAxis = hit.axis;
    }
}
bool ShouldSkipSceneHoverPick(bool choosingMode, bool hasModal, bool modelPreviewActive)
{
    return choosingMode || hasModal || modelPreviewActive;
}

const char *ActiveViewportDragHint(bool grabDragging, bool gizmoDragging, bool modelOrbitMode,
                                   bool physicsMode)
{
    if (grabDragging)
    {
        return "Release LMB to drop the light, Esc to return it";
    }
    if (gizmoDragging)
    {
        return "Release LMB to keep the move, Esc to return it";
    }
    if (modelOrbitMode && physicsMode)
    {
        return "LMB drag - orbit / gizmo   RMB/MMB drag - move   Shift+LMB - click cut   Wheel - zoom";
    }
    return modelOrbitMode
               ? "LMB drag - rotate model   RMB/MMB drag - move model   Wheel - zoom"
               : nullptr;
}
} // namespace

bool EditorApp::DispatchModeSpecificHover()
{
    if (m_editorMode == EditorMode::Effects)
    {
        if (IsEditorEffectsVolumeTab(m_effectsTab))
        {
            UpdateEffectsHover();
        }
        else if (m_showPanel && IsEditorEffectsParticleTab(m_effectsTab))
        {
            UpdateParticleGizmoHover(m_ui.MouseX(), m_ui.MouseY(), m_ui.WantsMouse());
        }
        return true;
    }
    if (m_editorMode == EditorMode::Light && IsEditorLightLocalGiTab(m_lightTab))
    {
        UpdateLocalVolumesHover();
        return true;
    }
    if (m_editorMode == EditorMode::Decorations)
    {
        UpdateDecorationGizmoHover();
        return true;
    }
    if (m_editorMode == EditorMode::Overlays)
    {
        UpdateOverlaysHover();
        return true;
    }
    if (m_placingSun)
    {
        float sunRay[3] = {};
        if (CursorDirection(sunRay))
        {
            ApplySunDirectionFromRay(sunRay, m_sun);
        }
        return true;
    }
    return false;
}

void EditorApp::UpdateHoverPick()
{
    m_hoverSurface = -1;
    m_hoverFace = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;
    m_hoverGizmoPart = GizmoPart::None;
    m_hoverGizmoAxis = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    m_particleGizmo.hoverHandle = ParticleGizmoHandle::None;
    m_particleGizmo.hoverAxis = -1;
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_hoverOverlay = -1;
    m_hoverAuthoredDecal = -1;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;

    UpdatePhysicsGizmoHover(m_ui.MouseX(), m_ui.MouseY(), m_ui.WantsMouse());

    if (ShouldSkipSceneHoverPick(m_choosingMode, HasModalOpen(), IsPreviewStageActive()) ||
        DispatchModeSpecificHover())
    {
        return;
    }

    if (m_showPanel)
    {
        const GizmoHoverQuery q{
            m_editorMode,  m_selectedCustomLight, m_gizmoDragging, m_gizmoDragDir,
            m_gizmoAxis,   m_grabDragging,        m_ui.WantsMouse(),
            ImVec2(m_ui.MouseX(), m_ui.MouseY()),
        };
        ResolvePanelGizmoHover(CameraBasis(), m_customLights, q, m_hoverGizmoPart, m_hoverGizmoAxis);
        return;
    }

    if (m_scene.surfaces.empty() && m_scene.lights.empty() && m_customLights.empty())
    {
        return;
    }

    float direction[3] = {};

    if (!CursorDirection(direction))
    {
        return;
    }

    if (m_editorMode == EditorMode::Material)
    {
        const auto selectable = [this](size_t s, size_t f) {
            return m_surfaceShowDisabled || m_runtime.IsFaceRenderEnabled(s, f);
        };
        const EditorFacePick facePick =
            PickSceneFace(m_scene, m_cameraPosition, direction, &m_materials, selectable);
        if (facePick.surface >= 0)
        {
            m_hoverSurface = facePick.surface;
            m_hoverFace = facePick.face;
        }
        return;
    }

    float lightDistance = 0.0f;
    bool lightCustom = false;
    const int32_t light = PickLight(m_cameraPosition, direction, lightDistance, lightCustom);
    if (light >= 0)
    {
        m_hoverLight = lightCustom ? -1 : light;
        m_hoverCustomLight = lightCustom ? light : -1;
    }
}

bool EditorApp::TryHandleModeSpecificPick(const EditorFacePick &facePick, const float direction[3])
{
    if (m_editorMode == EditorMode::Effects)
    {
        if (IsEditorEffectsVolumeTab(m_effectsTab) || m_effectPlacing)
        {
            HandleEffectsModePick(direction, facePick.distance, facePick.surface >= 0, facePick);
        }
        else if (IsEditorEffectsParticleTab(m_effectsTab))
        {
            HandleParticleModePick(facePick);
        }
        return true;
    }

    if (m_editorMode == EditorMode::Decorations)
    {
        HandleDecorationsModePick(facePick, direction);
        return true;
    }

    if (m_editorMode == EditorMode::Overlays)
    {
        HandleOverlaysModePick(facePick, direction);
        return true;
    }

    if (m_editorMode == EditorMode::Light)
    {
        HandleLightModePick(direction, facePick.distance, facePick.surface >= 0);
        return true;
    }

    return false;
}

void EditorApp::ApplyMaterialPickIslandSelection(int32_t islandIdx,
                                                 const EditorFacePick &facePick)
{
    auto it =
        std::find(m_selectedSurfaceIslands.begin(), m_selectedSurfaceIslands.end(), islandIdx);
    if (it == m_selectedSurfaceIslands.end())
    {
        m_selectedSurfaceIslands.push_back(islandIdx);
    }
    else if (m_pendingAdditivePick)
    {
        m_selectedSurfaceIslands.erase(it);
    }
    if (m_selectedSurfaceIslands.empty())
    {
        m_selectedSurface = -1;
        m_selectedFace = -1;
        return;
    }
    m_selectedSurface = facePick.surface;
    m_selectedFace = facePick.face;
}

void EditorApp::ApplyMaterialPickFaceSelection(const EditorFacePick &facePick)
{
    const std::pair<int32_t, int32_t> target(facePick.surface, facePick.face);
    auto it = std::find(m_selectedSurfaceFaces.begin(), m_selectedSurfaceFaces.end(), target);
    if (it == m_selectedSurfaceFaces.end())
    {
        m_selectedSurfaceFaces.push_back(target);
    }
    else if (m_pendingAdditivePick)
    {
        m_selectedSurfaceFaces.erase(it);
    }
    if (m_selectedSurfaceFaces.empty())
    {
        m_selectedSurface = -1;
        m_selectedFace = -1;
        return;
    }
    m_selectedSurface = m_selectedSurfaceFaces.back().first;
    m_selectedFace = m_selectedSurfaceFaces.back().second;
}

void EditorApp::ApplyMaterialModePickTarget(const EditorFacePick &facePick)
{
    const size_t sIdx = size_t(facePick.surface);
    const size_t fIdx = size_t(facePick.face);
    int32_t islandIdx = -1;
    if (sIdx < m_scene.surfaceFaceToIsland.size() && fIdx < m_scene.surfaceFaceToIsland[sIdx].size())
    {
        islandIdx = m_scene.surfaceFaceToIsland[sIdx][fIdx];
    }

    if (m_surfacePickGranularity == EditorSurfaceTargetGranularity::Island && islandIdx >= 0)
    {
        ApplyMaterialPickIslandSelection(islandIdx, facePick);
    }
    else
    {
        ApplyMaterialPickFaceSelection(facePick);
    }

    if (m_selectedSurface < 0)
    {
        m_hasPickPoint = false;
        return;
    }
    const EditorSurface &picked = m_scene.surfaces[size_t(m_selectedSurface)];
    const int32_t pickedMaterial = m_materials.IndexOf(picked.textureName);
    if (pickedMaterial >= 0)
    {
        m_selectedMaterial = pickedMaterial;
        m_matSourceMode = 0;
    }
    m_hasPickPoint = true;
    m_pickCluster = facePick.cluster;
    std::copy_n(facePick.point, 3, m_pickPoint);
}

void EditorApp::LogMaterialModePickResult()
{
    if (m_selectedSurface < 0 && SelectedLight() == nullptr)
    {
        ClearSelection();
        PrintMessage("pick: nothing under the cursor", this);
        return;
    }
    if (m_selectedSurface < 0)
    {
        PrintMessage(("pick: " + SelectedLightLabel()).c_str(), this);
        return;
    }
    const EditorSurface &picked = m_scene.surfaces[size_t(m_selectedSurface)];
    PrintMessage(("pick: surface " + std::to_string(m_selectedSurface) + " face " +
                  std::to_string(m_selectedFace) + " texture " + picked.textureName +
                  " cluster " + std::to_string(m_pickCluster))
                     .c_str(),
                 this);
}

void EditorApp::ResolveMaterialModePick(const EditorFacePick &facePick)
{
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    m_pickCluster = 0;

    if (!m_pendingAdditivePick)
    {
        m_selectedSurfaceIslands.clear();
        m_selectedSurfaceFaces.clear();
    }

    if (facePick.surface >= 0 && facePick.face >= 0)
    {
        ApplyMaterialModePickTarget(facePick);
    }
    else if (!m_pendingAdditivePick)
    {
        m_selectedSurface = -1;
        m_selectedFace = -1;
        if (EditorLight *picked = SelectedLight())
        {
            m_hasPickPoint = true;
            m_pickCluster = picked->cluster;
            std::copy_n(picked->position, 3, m_pickPoint);
        }
        else
        {
            m_hasPickPoint = false;
        }
    }

    LogMaterialModePickResult();
}

bool EditorApp::HasPickableSceneContent() const
{
    return !m_scene.surfaces.empty() || !m_scene.lights.empty() || !m_customLights.empty() ||
           !m_levelEffects.empty() || !m_runtime.particleEmitters.empty() ||
           !m_runtime.decorations.empty() || !m_scene.overlaySurfaces.empty() ||
           !m_runtime.overlayState.authoredDecals.empty();
}

bool EditorApp::TryPickDecorationMaterial(const EditorFacePick &facePick, const float direction[3])
{
    if (m_editorMode != EditorMode::Material || m_runtime.decorations.empty())
    {
        return false;
    }

    float decDist = 0.0f;
    const int32_t decIdx = PickEditorDecorationBounds(
        m_runtime.decorations, m_scene.aliasInstances, m_cameraPosition, direction, decDist);
    const float faceDist = (facePick.surface >= 0) ? facePick.distance : 1.0e30f;
    if (decIdx < 0 || decDist >= faceDist)
    {
        return false;
    }

    const EditorAliasInstance *inst = FindAliasInstanceForDecoration(decIdx);
    if (inst == nullptr || inst->textureName.empty())
    {
        return false;
    }

    const int32_t matIdx = m_materials.IndexOf(inst->textureName);
    if (matIdx < 0)
    {
        return false;
    }

    m_selectedSurface = -1;
    m_selectedFace = -1;
    m_selectedSurfaceIslands.clear();
    m_selectedSurfaceFaces.clear();
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    m_selectedMaterial = matIdx;
    m_hasPickPoint = true;
    for (int axis = 0; axis < 3; axis++)
    {
        m_pickPoint[axis] = m_cameraPosition[axis] + direction[axis] * decDist;
    }
    m_pickCluster = ResolveEditorLightCluster(m_scene, m_pickPoint);
    PrintMessage(("pick: decoration material " + inst->textureName).c_str(), this);
    return true;
}

void EditorApp::ClearSceneSelectionForEntityPick()
{
    m_selectedSurface = -1;
    m_selectedFace = -1;
    m_selectedSurfaceIslands.clear();
    m_selectedSurfaceFaces.clear();
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
}

bool EditorApp::TrySelectBoundLightFromEntityPick(const std::string &lightEntityName)
{
    if (m_editorMode != EditorMode::Light || lightEntityName.empty())
    {
        return false;
    }
    const int32_t lightIdx = FindBoundLightIndexForEntityName(lightEntityName);
    if (lightIdx < 0)
    {
        return false;
    }
    SelectLight(lightIdx, false);
    m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
    PrintMessage(("pick: bound light " + lightEntityName).c_str(), this);
    return true;
}

bool EditorApp::TryPickLevelEntity(const EditorFacePick &facePick, const float direction[3])
{
    if (!m_showDynamicLevelEntities || m_scene.levelEntities.empty() ||
        (m_editorMode != EditorMode::Material && m_editorMode != EditorMode::Light))
    {
        return false;
    }
    const EditorLevelEntityPickHit hit = m_runtime.PickPreviewLevelEntity(
        m_cameraPosition, direction, m_assets, m_levelEntityCategoryMask, float(m_frameTimeSeconds),
        m_previewAnimate, m_palette.size() >= 768 ? m_palette.data() : nullptr);
    const float faceDist = (facePick.surface >= 0) ? facePick.distance : 1.0e30f;
    if (!hit.hit || hit.distance >= faceDist)
    {
        return false;
    }

    m_selectedLevelEntity = hit.entityIndex;
    m_selectedLevelEntityPart = hit.partIndex;
    m_hasPickPoint = true;
    for (int axis = 0; axis < 3; ++axis)
    {
        m_pickPoint[axis] = m_cameraPosition[axis] + direction[axis] * hit.distance;
    }
    m_pickCluster = ResolveEditorLightCluster(m_scene, m_pickPoint);

    if (TrySelectBoundLightFromEntityPick(hit.linkedLightEntityName))
    {
        return true;
    }

    ClearSceneSelectionForEntityPick();
    if (!hit.materialName.empty())
    {
        const int32_t matIdx = m_materials.IndexOf(hit.materialName);
        if (matIdx >= 0)
        {
            m_selectedMaterial = matIdx;
        }
    }
    const std::string suffix = hit.materialName.empty() ? "" : (" (" + hit.materialName + ")");
    PrintMessage(("pick: level entity " + m_scene.levelEntities[size_t(hit.entityIndex)].name +
                  suffix)
                     .c_str(),
                 this);
    return true;
}

void EditorApp::Pick()
{
    if (m_choosingMode || !HasPickableSceneContent())
    {
        return;
    }

    float direction[3] = {};
    if (!CursorDirection(direction))
    {
        return;
    }

    const auto selectable = [this](size_t s, size_t f) {
        return (m_editorMode == EditorMode::Material && m_surfaceShowDisabled) ||
               m_runtime.IsFaceRenderEnabled(s, f);
    };
    const EditorFacePick facePick =
        PickSceneFace(m_scene, m_cameraPosition, direction, &m_materials, selectable);
    if (TryHandleModeSpecificPick(facePick, direction) ||
        TryPickLevelEntity(facePick, direction) ||
        TryPickDecorationMaterial(facePick, direction))
    {
        return;
    }

    ResolveMaterialModePick(facePick);
}

namespace
{
bool FindAliasInstanceBounds(const EditorScene &scene, const EditorSurface &surface,
                             uint32_t aliasInstanceId, float outMin[3], float outMax[3])
{
    for (const EditorAliasInstance &inst : scene.aliasInstances)
    {
        if (inst.aliasInstanceId == aliasInstanceId && inst.hasBounds)
        {
            std::copy_n(inst.boundsMin, 3, outMin);
            std::copy_n(inst.boundsMax, 3, outMax);
            return true;
        }
    }

    bool hasPoint = false;
    for (const EditorSurfaceFace &f : surface.faces)
    {
        if (f.aliasInstanceId != aliasInstanceId)
        {
            continue;
        }
        for (const QrFloat3D &p : f.positions)
        {
            for (int axis = 0; axis < 3; axis++)
            {
                outMin[axis] = hasPoint ? std::min(outMin[axis], p.data[axis]) : p.data[axis];
                outMax[axis] = hasPoint ? std::max(outMax[axis], p.data[axis]) : p.data[axis];
            }
            hasPoint = true;
        }
    }
    return hasPoint;
}

void DrawSceneFaceOutline(ImDrawList *drawList, const EditorCameraBasis &cam,
                          const EditorScene &scene, int32_t surfaceIndex, int32_t faceIndex,
                          uint32_t color, float thickness)
{
    if (surfaceIndex < 0 || size_t(surfaceIndex) >= scene.surfaces.size())
    {
        return;
    }

    const EditorSurface &surface = scene.surfaces[size_t(surfaceIndex)];
    if (faceIndex < 0 || size_t(faceIndex) >= surface.faces.size())
    {
        return;
    }

    const EditorSurfaceFace &face = surface.faces[size_t(faceIndex)];
    if (face.aliasInstanceId != 0)
    {
        float boundsMin[3] = {};
        float boundsMax[3] = {};
        if (FindAliasInstanceBounds(scene, surface, face.aliasInstanceId, boundsMin, boundsMax))
        {
            EmitClippedAabbOutline(drawList, cam, boundsMin, boundsMax, color, thickness);
            return;
        }
    }

    EmitClippedPolygonOutline(drawList, cam, face, color, thickness);
}

bool ShouldDrawDtalLight(const EditorEmissiveLight &light, int32_t dtalDebug)
{
    if (dtalDebug == 1)
    {
        return !light.isAliasModel;
    }
    if (dtalDebug == 2)
    {
        return light.isAliasModel;
    }
    return dtalDebug == 3;
}

void DrawSingleDtalDebugPoly(ImDrawList *drawList, const EditorCameraBasis &cam,
                             const EditorEmissiveLight &light)
{
    const QrTexturedAreaLightUploadInfo &info = light.info;
    if (info.numVerts < 3 || info.numVerts > MAX_TEXTURED_AREA_LIGHT_VERTS)
    {
        return;
    }

    EditorSurfaceFace poly;
    std::copy_n(info.normal.data, 3, poly.normal);
    poly.positions.reserve(size_t(info.numVerts));
    for (int k = 0; k < info.numVerts; k++)
    {
        const float u = info.uvVerts[k].data[0];
        const float v = info.uvVerts[k].data[1];
        poly.positions.push_back(QrFloat3D{ {
            info.C.data[0] + info.A.data[0] * u + info.B.data[0] * v,
            info.C.data[1] + info.A.data[1] * u + info.B.data[1] * v,
            info.C.data[2] + info.A.data[2] * u + info.B.data[2] * v,
        } });
    }

    const uint32_t color =
        light.isAliasModel ? IM_COL32(96, 220, 255, 240) : IM_COL32(48, 164, 255, 240);
    EmitClippedPolygonOutline(drawList, cam, poly, color, 2.0f);

    const float tip[3] = {
        light.center[0] + 8.0f * info.normal.data[0],
        light.center[1] + 8.0f * info.normal.data[1],
        light.center[2] + 8.0f * info.normal.data[2],
    };
    float seg[4] = {};
    if (ProjectClippedEdge(cam, light.center, tip, seg))
    {
        drawList->AddLine(ImVec2(seg[0], seg[1]), ImVec2(seg[2], seg[3]),
                          IM_COL32(135, 215, 255, 240), 1.8f);
    }
}

void DrawDtalDebugOverlay(ImDrawList *drawList, const EditorCameraBasis &cam,
                          const std::vector<EditorEmissiveLight> &lights, int32_t dtalDebug)
{
    if (drawList == nullptr || dtalDebug <= 0)
    {
        return;
    }

    for (const EditorEmissiveLight &light : lights)
    {
        if (ShouldDrawDtalLight(light, dtalDebug))
        {
            DrawSingleDtalDebugPoly(drawList, cam, light);
        }
    }
}

bool IsSurfaceOutlineVisible(const EditorScene &scene, const EditorMaterialTable &materials,
                             int32_t surfaceIndex)
{
    return surfaceIndex >= 0 && size_t(surfaceIndex) < scene.surfaces.size() &&
           materials.For(scene.surfaces[size_t(surfaceIndex)]).enabled;
}

struct MaterialPickOutlineState
{
    bool hasPickPoint = false;
    bool showPanel = false;
    int32_t selectedSurface = -1;
    int32_t selectedFace = -1;
    int32_t hoverSurface = -1;
    int32_t hoverFace = -1;
    EditorSurfaceTargetGranularity granularity = EditorSurfaceTargetGranularity::Island;
    bool showDisabledSurfaces = false;
    const std::vector<int32_t> *selectedIslands = nullptr;
    const std::vector<std::pair<int32_t, int32_t>> *selectedFaces = nullptr;
};

void DrawSurfaceIslandOutline(ImDrawList *drawList, const EditorCameraBasis &cam,
                              const EditorScene &scene, const EditorSurfaceIsland &island,
                              uint32_t color, float thickness, int32_t &faceBudget)
{
    if (island.faceIndices.size() <= 32u && faceBudget > 0)
    {
        for (uint32_t f : island.faceIndices)
        {
            if (faceBudget <= 0)
            {
                break;
            }
            DrawSceneFaceOutline(drawList, cam, scene, int32_t(island.surfaceIndex), int32_t(f),
                                 color, thickness);
            faceBudget--;
        }
        return;
    }
    if (island.hasBounds)
    {
        EmitClippedAabbOutline(drawList, cam, island.boundsMin, island.boundsMax, color, thickness);
    }
}

void DrawDisabledSurfacesOverlay(ImDrawList *drawList, const EditorCameraBasis &cam,
                                 const EditorScene &scene, const EditorMaterialTable &materials,
                                 const EditorSceneRuntime &runtime)
{
    const float thickness = 1.6f * EditorGuiScale();
    const uint32_t color = IM_COL32(255, 85, 45, 175);
    int32_t budget = 512;
    for (size_t s = 0; s < scene.surfaces.size() && budget > 0; s++)
    {
        if (!runtime.SurfaceHasAnyDisabledFace(s) || !materials.For(scene.surfaces[s]).enabled)
        {
            continue;
        }
        const size_t faceCount = scene.surfaces[s].faces.size();
        for (size_t f = 0; f < faceCount && budget > 0; f++)
        {
            if (!runtime.IsFaceRenderEnabled(s, f))
            {
                DrawSceneFaceOutline(drawList, cam, scene, int32_t(s), int32_t(f), color,
                                     thickness);
                budget--;
            }
        }
    }
}

bool DrawSelectedMaterialPickOutlines(ImDrawList *drawList, const EditorCameraBasis &cam,
                                     const EditorScene &scene, const MaterialPickOutlineState &state,
                                     float scale)
{
    int32_t budget = 256;
    const uint32_t selColor = IM_COL32(255, 170, 40, 255);
    bool drewMulti = false;
    if (state.selectedIslands != nullptr)
    {
        for (int32_t idx : *state.selectedIslands)
        {
            if (idx >= 0 && size_t(idx) < scene.surfaceIslands.size())
            {
                DrawSurfaceIslandOutline(drawList, cam, scene, scene.surfaceIslands[size_t(idx)],
                                         selColor, 2.5f * scale, budget);
                drewMulti = true;
            }
        }
    }
    if (state.selectedFaces != nullptr)
    {
        for (const auto &sf : *state.selectedFaces)
        {
            if (budget <= 0)
            {
                break;
            }
            if (sf.first >= 0 && size_t(sf.first) < scene.surfaces.size())
            {
                DrawSceneFaceOutline(drawList, cam, scene, sf.first, sf.second, selColor,
                                     2.5f * scale);
                budget--;
                drewMulti = true;
            }
        }
    }
    return drewMulti;
}

void DrawHoverMaterialPickOutline(ImDrawList *drawList, const EditorCameraBasis &cam,
                                  const EditorScene &scene, const EditorMaterialTable &materials,
                                  const MaterialPickOutlineState &state, float scale)
{
    if (state.showPanel || !IsSurfaceOutlineVisible(scene, materials, state.hoverSurface))
    {
        return;
    }
    const uint32_t hovColor = IM_COL32(255, 214, 64, 255);
    int32_t hovBudget = 48;
    int32_t hovIsland = -1;
    if (state.granularity == EditorSurfaceTargetGranularity::Island && state.hoverSurface >= 0 &&
        state.hoverFace >= 0 && size_t(state.hoverSurface) < scene.surfaceFaceToIsland.size() &&
        size_t(state.hoverFace) < scene.surfaceFaceToIsland[size_t(state.hoverSurface)].size())
    {
        hovIsland = scene.surfaceFaceToIsland[size_t(state.hoverSurface)][size_t(state.hoverFace)];
    }
    if (hovIsland >= 0 && size_t(hovIsland) < scene.surfaceIslands.size())
    {
        DrawSurfaceIslandOutline(drawList, cam, scene, scene.surfaceIslands[size_t(hovIsland)],
                                 hovColor, 2.0f * scale, hovBudget);
    }
    else
    {
        DrawSceneFaceOutline(drawList, cam, scene, state.hoverSurface, state.hoverFace, hovColor,
                             2.0f * scale);
    }
}

void DrawMaterialPickOutlines(ImDrawList *drawList, const EditorCameraBasis &cam,
                              const EditorScene &scene, const EditorMaterialTable &materials,
                              const EditorSceneRuntime &runtime,
                              const MaterialPickOutlineState &state)
{
    const float scale = EditorGuiScale();
    if (state.showDisabledSurfaces)
    {
        DrawDisabledSurfacesOverlay(drawList, cam, scene, materials, runtime);
    }

    const bool drewMulti = DrawSelectedMaterialPickOutlines(drawList, cam, scene, state, scale);
    if (!drewMulti && state.hasPickPoint &&
        IsSurfaceOutlineVisible(scene, materials, state.selectedSurface))
    {
        DrawSceneFaceOutline(drawList, cam, scene, state.selectedSurface, state.selectedFace,
                             IM_COL32(255, 170, 40, 255), 2.5f * scale);
    }
    DrawHoverMaterialPickOutline(drawList, cam, scene, materials, state, scale);
}

uint32_t MediumWireColor(EditorParticleMediumType kind, uint8_t alpha)
{
    switch (kind)
    {
    case EditorParticleMediumType::Water:
        return IM_COL32(64, 200, 255, alpha);
    case EditorParticleMediumType::Slime:
        return IM_COL32(110, 235, 85, alpha);
    case EditorParticleMediumType::Lava:
        return IM_COL32(255, 110, 45, alpha);
    case EditorParticleMediumType::Custom:
    case EditorParticleMediumType::None:
    default:
        return IM_COL32(195, 130, 255, alpha);
    }
}

bool SameMaterialNameIgnoreCase(std::string_view a, std::string_view b)
{
    if (a.size() != b.size())
    {
        return false;
    }
    for (size_t i = 0; i < a.size(); i++)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
        {
            return false;
        }
    }
    return true;
}

void DrawMaterialMediumVolumeOutlines(ImDrawList *drawList, const EditorCameraBasis &cam,
                                      const std::vector<EditorResolvedMediumVolume> &volumes,
                                      const EditorMaterialTable &materials,
                                      int32_t selectedMaterial)
{
    if (drawList == nullptr || selectedMaterial < 0 || size_t(selectedMaterial) >= materials.Count())
    {
        return;
    }
    const std::string &selectedName = materials.NameAt(size_t(selectedMaterial));
    const float thickness = 2.0f * EditorGuiScale();
    for (const EditorResolvedMediumVolume &vol : volumes)
    {
        if (SameMaterialNameIgnoreCase(vol.materialName, selectedName))
        {
            EmitClippedAabbOutline(drawList, cam, vol.boundsMinUnits, vol.boundsMaxUnits,
                                   MediumWireColor(vol.kind, 220u), thickness);
        }
    }
}

void DrawViewportCrosshair(ImDrawList *draw, float width, float height)
{
    const ImVec2 centre(width * 0.5f, height * 0.5f);
    const float gap = 4.0f;
    const float length = 7.0f;
    const float thickness = 1.6f;
    const ImU32 shadow = IM_COL32(0, 0, 0, 130);
    const ImU32 colour = IM_COL32(255, 255, 255, 225);
    const ImVec2 from[4] = {
        ImVec2(centre.x - gap - length, centre.y),
        ImVec2(centre.x + gap, centre.y),
        ImVec2(centre.x, centre.y - gap - length),
        ImVec2(centre.x, centre.y + gap),
    };
    const ImVec2 to[4] = {
        ImVec2(centre.x - gap, centre.y),
        ImVec2(centre.x + gap + length, centre.y),
        ImVec2(centre.x, centre.y - gap),
        ImVec2(centre.x, centre.y + gap + length),
    };
    for (int tick = 0; tick < 4; tick++)
    {
        draw->AddLine(from[tick], to[tick], shadow, thickness + 2.0f);
        draw->AddLine(from[tick], to[tick], colour, thickness);
    }
}

void DrawViewportKeyHints(ImDrawList *draw, float height, bool notifyActive)
{
    static const char *const kHints[] = {
        "QR EDITOR",
        "LMB - pick face or light   (opens panel)",
        "WASD - fly   Space/Ctrl - up/down   Shift - x3 (Shift+Wheel - speed)",
        "Tab - panel / cursor   Home - reset camera   Ctrl+O - open level",
        "Esc - cancel / return to fly",
    };

    const int hintCount = int(std::size(kHints));
    const float padding = 14.0f;
    const float lineHeight = ImGui::GetTextLineHeight() + 3.0f;
    float y = height - padding - lineHeight * float(hintCount);
    if (notifyActive)
    {
        y -= lineHeight * float(hintCount);
    }
    for (int line = 0; line < hintCount; line++)
    {
        const ImU32 colour =
            line == 0 ? IM_COL32(140, 205, 255, 235) : IM_COL32(228, 234, 244, 220);
        draw->AddText(ImVec2(padding + 1.0f, y + 1.0f), IM_COL32(0, 0, 0, 160), kHints[line]);
        draw->AddText(ImVec2(padding, y), colour, kHints[line]);
        y += lineHeight;
    }
}
} // namespace

void EditorApp::DrawCustomLightGizmoAndLog(ImDrawList *drawList, const EditorCameraBasis &cam)
{
    const EditorLight &selected = m_customLights[size_t(m_selectedCustomLight)];
    float pos[3] = {};
    EffectiveLightPosition(selected, pos);

    float originX = 0.0f;
    float originY = 0.0f;
    if (!ProjectPoint(pos, originX, originY))
    {
        return;
    }

    const EditorGizmoBasis gizmoBasis = BuildCustomLightGizmoBasis(selected);
    DrawEditorGizmo(drawList, cam, gizmoBasis, CustomLightGizmoArcMask(selected),
                    ToSharedGizmoPart(m_hoverGizmoPart), m_hoverGizmoAxis);

    std::string axes;
    for (int32_t axis = 0; axis < 3; axis++)
    {
        float adir[3] = {};
        ComputeGizmoAxis(selected, axis, adir);
        const float tip[3] = {
            pos[0] + kEditorGizmoLengthUnits * adir[0],
            pos[1] + kEditorGizmoLengthUnits * adir[1],
            pos[2] + kEditorGizmoLengthUnits * adir[2],
        };
        float tipX = 0.0f;
        float tipY = 0.0f;
        if (ProjectPoint(tip, tipX, tipY))
        {
            axes += " " + std::to_string(axis) + " " + std::to_string(int32_t(originX)) + "," +
                    std::to_string(int32_t(originY)) + " " + std::to_string(int32_t(tipX)) + "," +
                    std::to_string(int32_t(tipY));
        }
    }

    const uint64_t layout = std::hash<std::string>{}(axes);
    if (!m_gizmoDragging && !m_grabDragging && m_loggedGizmoLayout != layout)
    {
        m_loggedGizmoLayout = layout;
        PrintMessage(("gizmo axes:" + axes).c_str(), this);
    }
}

void EditorApp::DrawSelectionOverlay()
{
    if (m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    ImDrawList *drawList = ImGui::GetBackgroundDrawList();
    if (drawList == nullptr)
    {
        return;
    }

    const EditorCameraBasis cam = CameraBasis();
    const bool showWorldExtras = !m_choosingMode && !IsPreviewStageActive();
    if (showWorldExtras && m_editorMode == EditorMode::Material)
    {
        const MaterialPickOutlineState state{
            m_hasPickPoint,
            m_showPanel,
            m_selectedSurface,
            m_selectedFace,
            m_hoverSurface,
            m_hoverFace,
            m_surfacePickGranularity,
            m_surfaceShowDisabled,
            &m_selectedSurfaceIslands,
            &m_selectedSurfaceFaces,
        };
        DrawMaterialPickOutlines(drawList, cam, m_scene, m_materials, m_runtime, state);
        DrawMaterialMediumVolumeOutlines(drawList, cam, m_runtime.resolvedMediumVolumes,
                                         m_materials, m_selectedMaterial);
    }

    if (showWorldExtras && m_settings.dtalDebug > 0)
    {
        DrawDtalDebugOverlay(drawList, cam, m_emissiveLights, m_settings.dtalDebug);
    }

    DrawLightEditorViewportExtras();
    DrawParticleEditorViewportExtras(drawList, cam, showWorldExtras);
    DrawEffectsEditorViewportExtras();
    DrawEntityFxViewportExtras(drawList, cam);
    DrawGlobalPhysicsCollisionOverlay(drawList, cam);
    DrawPhysicsEditorViewportExtras(drawList, cam);
    DrawLocalVolumesViewportExtras();
    DrawDecorationsEditorViewportExtras(drawList, cam);
    DrawOverlaysEditorViewportExtras(drawList, cam);

    if (m_choosingMode || m_editorMode != EditorMode::Light || HasMultiLightSelection() ||
        m_selectedCustomLight < 0 || size_t(m_selectedCustomLight) >= m_customLights.size())
    {
        return;
    }
    DrawCustomLightGizmoAndLog(drawList, cam);
}

void EditorApp::DrawViewportMarquee(ImDrawList *draw, float width, float height) const
{
    const float rightEdge = (m_panelVisible && m_panelLeft > 0.0f) ? m_panelLeft : width;
    const float topEdge = std::max(0.0f, m_menuBarBottom);
    const MarqueeRect rect =
        NormalizeMarqueeRect(m_marqueeStart[0], m_marqueeStart[1], m_marqueeEnd[0], m_marqueeEnd[1]);

    draw->PushClipRect(ImVec2(0.0f, topEdge), ImVec2(rightEdge, height), true);
    draw->AddRectFilled(ImVec2(rect.minX, rect.minY), ImVec2(rect.maxX, rect.maxY),
                        IM_COL32(78, 152, 232, 48));
    draw->AddRect(ImVec2(rect.minX, rect.minY), ImVec2(rect.maxX, rect.maxY),
                  IM_COL32(102, 182, 255, 225), 0.0f, 0,
                  std::max(1.2f, 1.5f * EditorGuiScale()));
    draw->PopClipRect();
}

const char *EditorApp::ResolveActiveViewportDragHint() const
{
    return ActiveViewportDragHint(
        m_grabDragging || m_decorGrabDragging || m_overlayGrabDragging,
        m_gizmoDragging || m_effectGizmoDragging || m_particleGizmo.dragging ||
            m_physics.gizmo.IsDragging() || m_decorGizmoDragging || m_overlayGizmoDragging,
        IsModelOrbitMode(), m_editorMode == EditorMode::Physics);
}

void EditorApp::DrawViewportOverlay()
{
    if (m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    ImDrawList *draw = ImGui::GetForegroundDrawList();
    if (draw == nullptr)
    {
        return;
    }

    const float width = float(m_clientWidth);
    const float height = float(m_clientHeight);
    if (m_looking)
    {
        DrawViewportCrosshair(draw, width, height);
    }
    if (m_textureBrowserMaterial.empty())
    {
        DrawViewportKeyHints(draw, height, m_notifyActive);
    }

    const char *dragLine = ResolveActiveViewportDragHint();
    if (dragLine != nullptr)
    {
        const float padding = 14.0f * EditorGuiScale();
        const ImVec2 size = ImGui::CalcTextSize(dragLine);
        const float rightEdge = m_panelVisible ? m_panelLeft - padding : width - padding;
        const ImVec2 position(std::max(padding, rightEdge - size.x), height - padding - size.y);
        draw->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f), IM_COL32(0, 0, 0, 160),
                      dragLine);
        draw->AddText(position, IM_COL32(255, 230, 150, 235), dragLine);
    }

    if (m_marqueeDragging &&
        (m_editorMode == EditorMode::Light || m_editorMode == EditorMode::Overlays) &&
        m_showPanel && !HasModalOpen())
    {
        DrawViewportMarquee(draw, width, height);
    }
}

bool EditorApp::ProjectPoint(const float point[3], float &outX, float &outY) const
{
    if (m_clientWidth == 0 || m_clientHeight == 0)
    {
        return false;
    }

    float side[3] = {};
    float up[3] = {};
    float forward[3] = {};
    ViewBasis(side, up, forward);

    const float aspect = float(m_clientWidth) / float(m_clientHeight);
    const float tanHalfFov = std::tan(0.5f * FovYRadians());
    const float relative[3] = {
        point[0] - m_cameraPosition[0],
        point[1] - m_cameraPosition[1],
        point[2] - m_cameraPosition[2],
    };

    const float depth = relative[0] * forward[0] + relative[1] * forward[1] + relative[2] * forward[2];

    if (depth <= 1e-3f)
    {
        return false;
    }

    const float horizontal = relative[0] * side[0] + relative[1] * side[1] + relative[2] * side[2];
    const float vertical = relative[0] * up[0] + relative[1] * up[1] + relative[2] * up[2];

    const float ndcX = horizontal / (depth * tanHalfFov * aspect);
    const float ndcY = vertical / (depth * tanHalfFov);

    outX = (ndcX * 0.5f + 0.5f) * float(m_clientWidth);
    outY = (1.0f - (ndcY * 0.5f + 0.5f)) * float(m_clientHeight);
    return true;
}

bool EditorApp::BeginGizmoDrag(float cursorX, float cursorY)
{
    if (m_selectedCustomLight < 0 || m_selectedCustomLight >= int32_t(m_customLights.size()))
    {
        return false;
    }

    const EditorLight &light = m_customLights[size_t(m_selectedCustomLight)];
    const EditorGizmoHit hit = HitTestEditorGizmo(
        CameraBasis(), BuildCustomLightGizmoBasis(light), CustomLightGizmoArcMask(light), cursorX,
        cursorY);
    const GizmoPart hitPart = ToAppGizmoPart(hit.part);

    if (hitPart == GizmoPart::Center || hitPart == GizmoPart::None)
    {
        return false;
    }

    m_gizmoDragging = true;
    m_gizmoDragDir = (hitPart == GizmoPart::SpotArc);
    m_gizmoAxis = hit.axis;
    m_gizmoStart[0] = cursorX;
    m_gizmoStart[1] = cursorY;
    ComputeGizmoAxis(light, hit.axis, m_gizmoAxisVector);

    if (m_gizmoDragDir)
    {
        std::copy_n(light.direction, 3, m_gizmoDirStart);
        const float lenSq = m_gizmoDirStart[0] * m_gizmoDirStart[0] +
                            m_gizmoDirStart[1] * m_gizmoDirStart[1] +
                            m_gizmoDirStart[2] * m_gizmoDirStart[2];
        if (lenSq <= 1e-8f)
        {
            m_gizmoDirStart[0] = 1.0f;
            m_gizmoDirStart[1] = 0.0f;
            m_gizmoDirStart[2] = 0.0f;
        }
        PrintMessage(("gizmo: rotate custom " + std::to_string(m_selectedCustomLight) + " axis " +
                      std::to_string(m_gizmoAxis))
                         .c_str(),
                     this);
        return true;
    }

    m_gizmoDirection[0] = hit.dir[0];
    m_gizmoDirection[1] = hit.dir[1];
    m_gizmoPixelsPerUnit = hit.pixelsPerUnit;
    std::copy_n(light.position, 3, m_gizmoOrigin);

    PrintMessage(("gizmo: grab custom " + std::to_string(m_selectedCustomLight) + " axis " +
                  std::to_string(m_gizmoAxis) + " from " +
                  std::to_string(int32_t(m_gizmoOrigin[0])) + " " +
                  std::to_string(int32_t(m_gizmoOrigin[1])) + " " +
                  std::to_string(int32_t(m_gizmoOrigin[2])))
                     .c_str(),
                 this);
    return true;
}

void EditorApp::UpdateGizmoDrag(float cursorX, float cursorY)
{
    if (!m_gizmoDragging || m_selectedCustomLight < 0 ||
        m_selectedCustomLight >= int32_t(m_customLights.size()))
    {
        return;
    }

    EditorLight &light = m_customLights[size_t(m_selectedCustomLight)];

    if (m_gizmoDragDir)
    {
        float side[3] = {};
        float up[3] = {};
        float forward[3] = {};
        ViewBasis(side, up, forward);

        float deltaDeg = ((m_gizmoAxis == 1) ? (cursorY - m_gizmoStart[1])
                                             : (cursorX - m_gizmoStart[0])) *
                         0.5f;
        const float dot = forward[0] * m_gizmoAxisVector[0] +
                          forward[1] * m_gizmoAxisVector[1] +
                          forward[2] * m_gizmoAxisVector[2];
        if (dot < 0.0f)
        {
            deltaDeg = -deltaDeg;
        }
        RotateAroundAxis(m_gizmoAxisVector, m_gizmoDirStart, deltaDeg, light.direction);
        return;
    }

    if (m_gizmoPixelsPerUnit <= 0.0f)
    {
        return;
    }

    // How far the cursor travelled along the axis' frozen screen direction, in world units.
    const float travelled = (cursorX - m_gizmoStart[0]) * m_gizmoDirection[0] +
                            (cursorY - m_gizmoStart[1]) * m_gizmoDirection[1];

    // Whole units, like the game's QRE_CustomGizmoMove: the light stays on the integer grid the
    // map's own entities sit on while the cursor moves by fractions of one arrow length.
    const float delta = std::round(travelled / m_gizmoPixelsPerUnit);

    for (int axis = 0; axis < 3; axis++)
    {
        light.position[axis] = m_gizmoOrigin[axis] + delta * m_gizmoAxisVector[axis];
    }
    light.cluster = ResolveEditorLightCluster(m_scene, light.position);
}

void EditorApp::FinishGizmoDrag(bool kept)
{
    FinishParticleGizmoDrag(kept);
    if (!m_gizmoDragging)
    {
        return;
    }

    const bool wasDir = m_gizmoDragDir;
    m_gizmoDragging = false;
    m_gizmoDragDir = false;

    if (m_selectedCustomLight < 0 || m_selectedCustomLight >= int32_t(m_customLights.size()))
    {
        return;
    }

    EditorLight &light = m_customLights[size_t(m_selectedCustomLight)];
    const std::string label = "custom " + std::to_string(m_selectedCustomLight);

    if (wasDir)
    {
        if (!kept)
        {
            std::copy_n(m_gizmoDirStart, 3, light.direction);
            PrintMessage((label + ": rotation cancelled").c_str(), this);
        }
        else
        {
            PrintMessage((label + ": rotated spot dir").c_str(), this);
        }
        return;
    }

    if (!kept)
    {
        // Escape or a lost button puts the light back where the press found it, the way
        // QRE_CustomGizmoCancel restores the origin.
        for (int axis = 0; axis < 3; axis++)
        {
            light.position[axis] = m_gizmoOrigin[axis];
        }

        light.cluster = ResolveEditorLightCluster(m_scene, light.position);
        PrintMessage((label + ": gizmo cancelled").c_str(), this);
        return;
    }

    PrintMessage((label + ": gizmo moved to " + std::to_string(int32_t(light.position[0])) + " " +
                  std::to_string(int32_t(light.position[1])) + " " +
                  std::to_string(int32_t(light.position[2])) + " axis " +
                  std::to_string(m_gizmoAxis) + " cluster " + std::to_string(light.cluster))
                     .c_str(),
                 this);
}

bool EditorApp::CursorDirection(float outDirection[3]) const
{
    if (m_clientWidth == 0 || m_clientHeight == 0)
    {
        return false;
    }

    float side[3] = {};
    float up[3] = {};
    float forward[3] = {};
    ViewBasis(side, up, forward);

    // A click while the mouse is captured comes from the crosshair, so it uses the centre of the
    // viewport; otherwise it comes from the cursor.
    float cursorX = float(m_clientWidth) * 0.5f;
    float cursorY = float(m_clientHeight) * 0.5f;

    if (!m_looking)
    {
        cursorX = m_ui.MouseX();
        cursorY = m_ui.MouseY();
    }

    const float aspect = float(m_clientWidth) / float(m_clientHeight);
    const float tanHalfFov = std::tan(0.5f * FovYRadians());
    const float ndcX = (cursorX / float(m_clientWidth)) * 2.0f - 1.0f;
    const float ndcY = 1.0f - (cursorY / float(m_clientHeight)) * 2.0f;

    outDirection[0] = forward[0] + side[0] * (ndcX * tanHalfFov * aspect) + up[0] * (ndcY * tanHalfFov);
    outDirection[1] = forward[1] + side[1] * (ndcX * tanHalfFov * aspect) + up[1] * (ndcY * tanHalfFov);
    outDirection[2] = forward[2] + side[2] * (ndcX * tanHalfFov * aspect) + up[2] * (ndcY * tanHalfFov);

    const float length = std::sqrt(outDirection[0] * outDirection[0] +
                                   outDirection[1] * outDirection[1] +
                                   outDirection[2] * outDirection[2]);

    if (length <= 1e-6f)
    {
        return false;
    }

    for (int axis = 0; axis < 3; axis++)
    {
        outDirection[axis] /= length;
    }

    return true;
}

bool EditorApp::IsCursorNearProjectedLight(const EditorLight &light) const
{
    float origin[3] = {};
    EffectiveLightPosition(light, origin);
    float sx = 0.0f;
    float sy = 0.0f;
    return ProjectPoint(origin, sx, sy) &&
           std::hypot(m_ui.MouseX() - sx, m_ui.MouseY() - sy) <= kEditorGizmoCenterGrabPixels;
}

bool EditorApp::ResolveGrabTargetLight(int32_t &outIndex, bool &outCustom) const
{
    if (!m_looking && m_selectedCustomLight >= 0 &&
        size_t(m_selectedCustomLight) < m_customLights.size() &&
        IsCursorNearProjectedLight(m_customLights[size_t(m_selectedCustomLight)]))
    {
        outIndex = m_selectedCustomLight;
        outCustom = true;
        return true;
    }

    float direction[3] = {};
    if (!CursorDirection(direction))
    {
        return false;
    }

    float distance = 0.0f;
    outIndex = PickLight(m_cameraPosition, direction, distance, outCustom);
    if (outIndex < 0 || (!m_looking && outCustom && outIndex == m_selectedCustomLight))
    {
        return false;
    }

    if (m_looking)
    {
        return true;
    }
    const std::vector<EditorLight> &lights = outCustom ? m_customLights : m_scene.lights;
    return size_t(outIndex) < lights.size() && IsCursorNearProjectedLight(lights[size_t(outIndex)]);
}

bool EditorApp::BeginLightGrab()
{
    if (m_editorMode != EditorMode::Light)
    {
        return false;
    }

    if (!m_looking && (HasMultiLightSelection() || m_keys[size_t(EditorKey::Ctrl)] ||
                       m_keys[size_t(EditorKey::Shift)]))
    {
        return false;
    }

    int32_t index = -1;
    bool custom = false;
    if (!ResolveGrabTargetLight(index, custom))
    {
        return false;
    }

    SelectLight(index, custom);
    const EditorLight *light = SelectedLight();
    if (light == nullptr)
    {
        return false;
    }

    m_grabDragging = true;
    m_grabMoved = false;
    m_grabCustom = custom;
    m_grabIndex = index;
    m_grabStart[0] = m_ui.MouseX();
    m_grabStart[1] = m_ui.MouseY();
    for (int axis = 0; axis < 3; axis++)
    {
        m_grabOrigin[axis] = light->position[axis];
        m_grabLoggedPosition[axis] = light->position[axis];
    }

    PrintMessage(("grab: " + SelectedLightLabel() + " at " + std::to_string(int32_t(light->position[0])) +
                  " " + std::to_string(int32_t(light->position[1])) + " " +
                  std::to_string(int32_t(light->position[2])))
                     .c_str(),
                 this);
    return true;
}

namespace
{
void PlaceLightAlongGrabRay(const EditorScene &scene, const EditorMaterialTable &materials,
                            const float camOrigin[3], const float direction[3], EditorLight &light)
{
    const EditorFacePick facePick = PickSceneFace(scene, camOrigin, direction, &materials);
    const float distance = (facePick.surface >= 0) ? (facePick.distance - kGrabSurfaceOffsetUnits)
                                                   : kGrabAirDistanceUnits;

    for (int axis = 0; axis < 3; axis++)
    {
        const float target = camOrigin[axis] + direction[axis] * distance;
        light.position[axis] = target - (light.hasOffset ? light.offset[axis] : 0.0f);
    }

    light.cluster = ResolveEditorLightCluster(scene, light.position);
}
} // namespace

void EditorApp::UpdateLightGrab()
{
    if (!m_grabDragging)
    {
        return;
    }

    if (!m_grabCustom && (m_grabIndex < 0 || m_grabIndex >= int32_t(m_scene.lights.size())))
    {
        return;
    }

    if (m_grabCustom && (m_grabIndex < 0 || m_grabIndex >= int32_t(m_customLights.size())))
    {
        return;
    }

    // A press that has not travelled yet is still a click, so it selects the light without moving
    // it: the game separates the two because a grab happens on a different button than a pick,
    // and a standalone editor has only the one the author presses.
    if (!m_looking)
    {
        const float travel = std::abs(m_ui.MouseX() - m_grabStart[0]) +
                             std::abs(m_ui.MouseY() - m_grabStart[1]);

        if (travel < kEditorGizmoClickPixels)
        {
            return;
        }
    }

    float direction[3] = {};

    if (!CursorDirection(direction))
    {
        return;
    }

    m_grabMoved = true;

    EditorLight *light = SelectedLight();

    if (light == nullptr)
    {
        return;
    }

    PlaceLightAlongGrabRay(m_scene, m_materials, m_cameraPosition, direction, *light);

    // The drag lands on a new position every frame it moves; the log carries the ones that
    // changed, so a scripted drag can read where the light ended up.
    float moved = 0.0f;

    for (int axis = 0; axis < 3; axis++)
    {
        moved = std::max(moved, std::abs(light->position[axis] - m_grabLoggedPosition[axis]));
    }

    if (moved >= 1.0f)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            m_grabLoggedPosition[axis] = light->position[axis];
        }

        PrintMessage((SelectedLightLabel() + ": drag to " + std::to_string(int32_t(light->position[0])) +
                      " " + std::to_string(int32_t(light->position[1])) + " " +
                      std::to_string(int32_t(light->position[2])) + " cluster " +
                      std::to_string(light->cluster))
                         .c_str(),
                     this);
    }
}

void EditorApp::FinishLightGrab(bool kept)
{
    if (!m_grabDragging)
    {
        return;
    }

    m_grabDragging = false;

    EditorLight *light = SelectedLight();

    if (light == nullptr)
    {
        return;
    }

    const std::string label = SelectedLightLabel();

    if (!kept && m_grabMoved)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            light->position[axis] = m_grabOrigin[axis];
        }

        light->cluster = ResolveEditorLightCluster(m_scene, light->position);
        PrintMessage((label + ": drag cancelled").c_str(), this);
        return;
    }

    if (!m_grabMoved)
    {
        return;
    }

    PrintMessage((label + ": dropped at " + std::to_string(int32_t(light->position[0])) + " " +
                  std::to_string(int32_t(light->position[1])) + " " +
                  std::to_string(int32_t(light->position[2])) + " cluster " +
                  std::to_string(light->cluster))
                     .c_str(),
                 this);
}

void EditorApp::DrawLightList()
{
    const bool hasSelection = SelectedLight() != nullptr;
    ImGui::Text("Map lights     %d", int32_t(m_scene.lights.size()));
    ImGui::Text("Custom lights  %d", int32_t(m_customLights.size()));

    {
        if (!m_hasPickPoint)
        {
            ImGui::TextUnformatted("Nothing picked: a light would land in front of the camera");
        }

        // Button rects are logged below so a scripted session can press them by name.
        std::string rects;

        auto appendRect = [&rects](const char *name) {
            const ImVec2 min = ImGui::GetItemRectMin();
            const ImVec2 max = ImGui::GetItemRectMax();

            rects += " ";
            rects += name;
            rects += " " + std::to_string(int32_t(min.x)) + "," + std::to_string(int32_t(min.y)) + " " +
                     std::to_string(int32_t(max.x)) + "," + std::to_string(int32_t(max.y));
        };

        if (ImGui::Button("Add light"))
        {
            AddCustomLight(nullptr, LightSpawn::Camera);
        }

        appendRect("add");

        ImGui::SameLine();
        ImGui::BeginDisabled(!hasSelection);

        if (ImGui::Button("Duplicate"))
        {
            DuplicateSelectedLight();
        }

        appendRect("duplicate");

        ImGui::SameLine();

        if (ImGui::Button("Clone"))
        {
            CloneSelectedLight();
        }

        appendRect("clone");

        ImGui::EndDisabled();
        ImGui::SameLine();
        ImGui::BeginDisabled(m_selectedCustomLight < 0);

        if (ImGui::Button("Remove"))
        {
            RemoveSelectedCustomLight();
        }

        appendRect("remove");

        ImGui::EndDisabled();

        auto appendRowRect = [&appendRect](int32_t index) {
            const std::string name = "row" + std::to_string(index);
            appendRect(name.c_str());
        };

        ImGui::Separator();

        auto drawRow = [this, &appendRowRect](int32_t index, bool custom) {
            const std::vector<EditorLight> &lights = custom ? m_customLights : m_scene.lights;
            const EditorLight &light = lights[size_t(index)];

            ImGui::TableNextRow();
            ImGui::TableNextColumn();

            const std::string rowLabel = (custom ? "custom " : "light ") + std::to_string(index);
            const bool selected = custom ? m_selectedCustomLight == index : m_selectedLight == index;

            if (ImGui::Selectable(rowLabel.c_str(), selected, ImGuiSelectableFlags_SpanAllColumns))
            {
                SelectLight(index, custom);
                PrintMessage((SelectedLightLabel() + ": selected from the list").c_str(), this);
            }

            if (custom && index < 8)
            {
                appendRowRect(index);
            }

            ImGui::TableNextColumn();
            ImGui::Text("%.0f %.0f %.0f", light.position[0], light.position[1], light.position[2]);
            ImGui::TableNextColumn();
            ImGui::Text("%.1f", light.radius);
            ImGui::TableNextColumn();
            ImGui::TextUnformatted(EditorStyleName(light.style));
            ImGui::TableNextColumn();
            ImGui::Text("%u", light.cluster);
        };

        auto drawTable = [&drawRow](const char *id, const char *childId, float height,
                                    const std::vector<EditorLight> &lights, bool custom) {
            if (!ImGui::BeginChild(childId, ImVec2(0.0f, height), ImGuiChildFlags_Borders))
            {
                ImGui::EndChild();
                return;
            }

            const ImGuiTableFlags tableFlags =
                ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_SizingFixedFit;

            if (ImGui::BeginTable(id, 5, tableFlags))
            {
                ImGui::TableSetupColumn("Light");
                ImGui::TableSetupColumn("Position");
                ImGui::TableSetupColumn("Radius");
                ImGui::TableSetupColumn("Style");
                ImGui::TableSetupColumn("Cluster");
                ImGui::TableHeadersRow();

                // A map carries hundreds of lights; only the visible rows are submitted.
                ImGuiListClipper clipper;
                clipper.Begin(int32_t(lights.size()));

                while (clipper.Step())
                {
                    for (int32_t index = clipper.DisplayStart; index < clipper.DisplayEnd; index++)
                    {
                        drawRow(index, custom);
                    }
                }

                ImGui::EndTable();
            }

            ImGui::EndChild();
        };

        ImGui::TextUnformatted("Map");
        drawTable("MapLights", "MapLightsChild", 190.0f, m_scene.lights, false);

        ImGui::TextUnformatted("Custom");
        drawTable("CustomLights", "CustomLightsChild", 150.0f, m_customLights, true);

        const uint64_t layout = std::hash<std::string>{}(rects) | 1u;

        if (m_loggedLightListLayout != layout)
        {
            m_loggedLightListLayout = layout;
            PrintMessage(("light list rect:" + rects).c_str(), this);
        }
    }
}

namespace
{
    // Opens a tab and records its rect straight away: ImGui has just submitted the tab's own item,
    // so this is the only place the rect is still readable. `clickedTab` names the tab that took a
    // left click this frame, whichever one is open afterwards.
    bool BeginLoggedTab(const char *label, ImGuiTabItemFlags flags, std::string &rects,
                        std::string &clickedTab)
    {
        const bool open = ImGui::BeginTabItem(label, nullptr, flags);

        if (ImGui::IsItemClicked(ImGuiMouseButton_Left))
        {
            clickedTab = label;
        }

        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();

        rects += " ";
        rects += label;
        rects += " " + std::to_string(int32_t(min.x)) + "," + std::to_string(int32_t(min.y)) + " " +
                 std::to_string(int32_t(max.x)) + "," + std::to_string(int32_t(max.y));

        return open;
    }

    void ConfigureRightDockedPanel(uint32_t clientWidth, uint32_t clientHeight)
    {
        const float maxWidth = std::max(240.0f, float(clientWidth) * 0.50f);
        const float panelWidth = std::min(std::max(388.0f, float(clientWidth) * 0.275f), maxWidth);

        ImGui::SetNextWindowPos(ImVec2(float(clientWidth) - panelWidth, 0.0f), ImGuiCond_Always);
        ImGui::SetNextWindowSize(ImVec2(panelWidth, float(clientHeight)), ImGuiCond_Always);
    }

    ImGuiTabItemFlags TabFlagsForLabel(const char *name, std::string &requestedTab,
                                       const std::string &initialTab, bool &initialTabApplied)
    {
        if (!requestedTab.empty() && requestedTab == name)
        {
            requestedTab.clear();
            return ImGuiTabItemFlags_SetSelected;
        }

        if (!initialTabApplied && initialTab == name)
        {
            initialTabApplied = true;
            return ImGuiTabItemFlags_SetSelected;
        }

        return ImGuiTabItemFlags_None;
    }

    float SanitizeLightPower(float value)
    {
        return std::isfinite(value) ? std::max(value, 0.0f) : 0.0f;
    }
}

void EditorApp::DrawPanel(float deltaSeconds)
{
    m_panelVisible = false;

    if (!m_showPanel)
    {
        return;
    }

    ConfigureRightDockedPanel(m_clientWidth, m_clientHeight);

    // Tabs keep every group reachable: the panel is a fixed height now that there are
    // more sections than fit on a 720p screen at once.
    if (ImGui::Begin("QuakeRay Editor " QR_SDK_VERSION "###QuakeRay Editor", &m_showPanel,
                     ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoResize |
                         ImGuiWindowFlags_NoCollapse))
    {
        // The overlay anchors its hint block and drag line to the panel's left edge, so the rect is
        // taken after Begin has laid the window out.
        const ImVec2 panelPosition = ImGui::GetWindowPos();

        m_panelLeft = panelPosition.x;
        m_panelVisible = true;

        const float fps = deltaSeconds > 0.0f ? 1.0f / deltaSeconds : 0.0f;
        ImGui::Text("Frame  %.2f ms  (%.0f FPS)", m_frameTimeMs, fps);
        ImGui::Text("Drawable  %ux%u", m_clientWidth, m_clientHeight);
        // Above the tabs, so the save controls never depend on how tall the open tab is.
        DrawSessionBar();

        // Tab rects are logged so a scripted session can click a neighbouring tab instead of
        // guessing where ImGui laid the bar out.
        std::string tabRects;
        // The game's QR_GUI_Tabs reports a click on the tab that is already open as a reset
        // request; the label open last frame is what tells the two apart.
        const std::string previousTab = m_activePanelTab;
        std::string clickedTab;

        if (ImGui::BeginTabBar("EditorTabs"))
        {
            // --tab <name> opens that tab on the first frame only, so later clicks behave as usual.
            auto tabFlags = [this](const char *name) -> ImGuiTabItemFlags {
                return TabFlagsForLabel(name, m_requestedTab, m_initialTab, m_initialTabApplied);
            };

            if (BeginLoggedTab("Scene", tabFlags("Scene"), tabRects, clickedTab))
            {
                m_activePanelTab = "Scene";
                // The selection, light and sun blocks are taller than a 720p window once the
                // panel is fixed at 660, so the tab scrolls and the key hints stay visible.
                const float footerHeight =
                    ImGui::GetTextLineHeightWithSpacing() * 2.0f + ImGui::GetStyle().ItemSpacing.y;
                ImGui::BeginChild("SceneParams", ImVec2(0.0f, -footerHeight), false);

                ImGui::Separator();
                ImGui::TextUnformatted("Scene");
                ImGui::Text("Vertices  %zu", m_scene.vertices.size());
                ImGui::Text("Triangles %zu", m_scene.indices.size() / 3);
                ImGui::Text("Surfaces  %zu  Textures %zu", m_scene.surfaces.size(),
                            m_scene.textures.size());
                ImGui::Text("Lights    %zu", m_scene.lights.size());

                if (m_scene.hasBounds)
                {
                    ImGui::Text("Bounds    %.1f %.1f %.1f .. %.1f %.1f %.1f",
                                m_scene.boundsMin[0], m_scene.boundsMin[1], m_scene.boundsMin[2],
                                m_scene.boundsMax[0], m_scene.boundsMax[1], m_scene.boundsMax[2]);
                }

                ImGui::Separator();
                ImGui::TextUnformatted("Camera");
                ImGui::Text("%.1f  %.1f  %.1f", m_cameraPosition[0], m_cameraPosition[1],
                            m_cameraPosition[2]);
                ImGui::Text("yaw %.1f deg  pitch %.1f deg", m_cameraYaw * 57.29577951f,
                            m_cameraPitch * 57.29577951f);
                ImGui::SliderFloat("Fly speed", &m_cameraSpeed, 16.0f, 8192.0f, "%.0f u/s");

                if (ImGui::Button("Reset camera"))
                {
                    ResetCameraToScene();
                }

                ImGui::Separator();
                ImGui::TextUnformatted("Selection");

                if (m_selectedSurface >= 0 && m_selectedSurface < int32_t(m_scene.surfaces.size()))
                {
                    const EditorSurface &surface = m_scene.surfaces[size_t(m_selectedSurface)];

                    ImGui::Text("Surface   %d  face %d", m_selectedSurface, m_selectedFace);
                    ImGui::Text("Texture   %s", surface.textureName.c_str());
                    ImGui::Text("Kind      %s", SurfaceKindName(surface.kind));
                    ImGui::Text("Cluster   %u", m_pickCluster);
                }
                else if (EditorLight *selected = SelectedLight())
                {
                    EditorLight &light = *selected;
                    const std::string selectionLabel = SelectedLightLabel();

                    ImGui::Text("%s  %s", selectionLabel.c_str(),
                                light.className.empty() ? "light" : light.className.c_str());
                    ImGui::Text("Position  %.1f %.1f %.1f", light.position[0], light.position[1],
                                light.position[2]);
                    ImGui::Text("Radiance  %.0f %.0f %.0f", light.color[0], light.color[1], light.color[2]);
                    ImGui::Text("Cluster   %s (%u)",
                                light.cluster == QR_CLUSTER_NONE ? "none" : "resolved",
                                light.cluster);

                    // Authoring mirrors the map entity keys the game honours: `light` (which becomes
                    // the radiance through kEditorLightIntensityScale) and rt_elight_radius.
                    //
                    // Every widget's item rect is collected here so a scripted session can click a
                    // field without reading pixels; see `panel rect` below.
                    std::string rects;

                    auto appendRect = [&rects](const char *name) {
                        const ImVec2 min = ImGui::GetItemRectMin();
                        const ImVec2 max = ImGui::GetItemRectMax();

                        rects += " ";
                        rects += name;
                        rects += " " + std::to_string(int32_t(min.x)) + "," + std::to_string(int32_t(min.y)) +
                                 " " + std::to_string(int32_t(max.x)) + "," +
                                 std::to_string(int32_t(max.y));
                    };

                    // Style is the map's `style` key. The preview keeps full brightness because a
                    // standalone editor has no lightstyle feed to modulate it, so this is authored
                    // metadata: it names the style the light will animate with once saved.
                    // A map light also offers NONE, which is what the game's Entity tab shows.
                    // The popup's item rects are logged while it is open, so a scripted session can
                    // pick a style without reading pixels.
                    std::string styleItems;

                    if (ImGui::BeginCombo("Light style##light", EditorStyleName(light.style)))
                    {
                        for (int32_t style = m_selectedLight >= 0 ? -1 : 0; style < kEditorStyleCount;
                             style++)
                        {
                            const bool current = style == light.style;

                            if (ImGui::Selectable(EditorStyleName(style), current))
                            {
                                light.style = style;
                                PrintMessage((selectionLabel + ": style " + std::to_string(style) + " " +
                                              EditorStyleName(style))
                                                 .c_str(),
                                             this);
                            }

                            const ImVec2 itemMin = ImGui::GetItemRectMin();
                            const ImVec2 itemMax = ImGui::GetItemRectMax();

                            styleItems += " " + std::to_string(style) + " " +
                                          std::to_string(int32_t(itemMin.x)) + "," +
                                          std::to_string(int32_t(itemMin.y)) + " " +
                                          std::to_string(int32_t(itemMax.x)) + "," +
                                          std::to_string(int32_t(itemMax.y));

                            if (current)
                            {
                                ImGui::SetItemDefaultFocus();
                            }
                        }

                        ImGui::EndCombo();
                    }

                    if (!styleItems.empty())
                    {
                        const uint64_t styleLayout = std::hash<std::string>{}(styleItems);

                        if (m_loggedStyleLayout != styleLayout)
                        {
                            m_loggedStyleLayout = styleLayout;
                            PrintMessage(("style items:" + styleItems).c_str(), this);
                        }
                    }

                    appendRect("style");

                    float power = EditorLightPower(light);
                    bool intensityDrawn = ImGui::SliderFloat(
                        "Light Power##light", &power, kEditorLightPowerMin, kEditorLightPowerMax,
                        "%.2f", ImGuiSliderFlags_Logarithmic);

                    appendRect("lightkey");

                    if (intensityDrawn)
                    {
                        power = SanitizeLightPower(power);
                        SetEditorLightPower(light, power);
                        PrintMessage((selectionLabel + ": light power " +
                                      std::to_string(double(power)))
                                         .c_str(),
                                     this);
                    }

                    const bool radiusDrawn = ImGui::SliderFloat("Radius##light", &light.radius, 0.0f, 256.0f,
                                                                "%.1f units");

                    appendRect("radius");

                    if (radiusDrawn)
                    {
                        PrintMessage((selectionLabel + ": radius " +
                                      std::to_string(int32_t(light.radius)))
                                         .c_str(),
                                     this);
                    }

                    const bool colourDrawn = ImGui::ColorEdit3("Colour##light", light.tint);

                    appendRect("colour");

                    if (colourDrawn)
                    {
                        SetEditorLightTint(light, light.tint);
                        PrintMessage((selectionLabel + ": colour " +
                                      std::to_string(light.tint[0]) + " " + std::to_string(light.tint[1]) +
                                      " " + std::to_string(light.tint[2]))
                                         .c_str(),
                                     this);
                    }

                    const bool positionDrawn =
                        ImGui::DragFloat3("Position##light", light.position, 1.0f, -16384.0f, 16384.0f,
                                          "%.1f units");

                    appendRect("position");

                    if (positionDrawn)
                    {
                        light.cluster = ResolveEditorLightCluster(m_scene, light.position);
                        PrintMessage((selectionLabel + ": position " +
                                      std::to_string(int32_t(light.position[0])) + " " +
                                      std::to_string(int32_t(light.position[1])) + " " +
                                      std::to_string(int32_t(light.position[2])) + " cluster " +
                                      std::to_string(light.cluster))
                                         .c_str(),
                                     this);
                    }

                    // Aim and drop: the light lands just off the picked face on the camera side,
                    // so it sits in the room instead of inside the wall.
                    ImGui::BeginDisabled(!m_hasPickPoint);

                    if (ImGui::Button("Place at pick##light") && m_hasPickPoint)
                    {
                        float ray[3] = { m_pickPoint[0] - m_cameraPosition[0],
                                         m_pickPoint[1] - m_cameraPosition[1],
                                         m_pickPoint[2] - m_cameraPosition[2] };
                        const float rayLength =
                            std::sqrt(ray[0] * ray[0] + ray[1] * ray[1] + ray[2] * ray[2]);

                        if (rayLength > 1e-4f)
                        {
                            // Stand off the surface along the pick ray so the light does not sit
                            // inside the face it lights, but by the same short step whatever its
                            // radius: a radius-sized step walks a large light out of the map,
                            // where it resolves to no cluster and shades nothing at all.
                            constexpr float kPlaceOffsetUnits = 8.0f;

                            // The cone is aimed down the pick ray, at what was picked: a spot
                            // that faced the camera would light the space behind it and leave
                            // the surface the author clicked on dark.
                            for (int axis = 0; axis < 3; axis++)
                            {
                                ray[axis] /= rayLength;
                                light.position[axis] = m_pickPoint[axis] - ray[axis] * kPlaceOffsetUnits;
                                light.direction[axis] = ray[axis];
                            }

                            light.cluster = ResolveEditorLightCluster(m_scene, light.position);

                            // A light that fell outside every leaf still belongs to what was
                            // picked: the surface's own cluster is where its list has to be.
                            if (light.cluster == QR_CLUSTER_NONE)
                            {
                                light.cluster = m_pickCluster;
                            }

                            PrintMessage((selectionLabel + ": placed at " +
                                          std::to_string(int32_t(light.position[0])) + " " +
                                          std::to_string(int32_t(light.position[1])) + " " +
                                          std::to_string(int32_t(light.position[2])) + " cluster " +
                                          std::to_string(light.cluster))
                                             .c_str(),
                                         this);
                        }
                    }

                    ImGui::EndDisabled();
                    appendRect("place");

                    // The `spot` key and its cone, uploaded through qrUploadSpotLight so the
                    // light stops being a point source.
                    const bool spotDrawn = ImGui::Checkbox("Spot##light", &light.spot);

                    appendRect("spot");

                    if (spotDrawn)
                    {
                        PrintMessage((selectionLabel + ": spot " +
                                      (light.spot ? "on" : "off"))
                                         .c_str(),
                                     this);
                    }

                    if (light.spot)
                    {
                        // Three separate fields so each axis can be pointed at on its own - a
                        // DragFloat3 packs them into one item rect and hides the axis under the
                        // pointer, which makes both authoring and scripted checks guesswork.
                        ImGui::TextUnformatted("Spot dir");

                        const float fieldWidth =
                            (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) /
                            3.0f;

                        bool directionDrawn = false;

                        for (int axis = 0; axis < 3; axis++)
                        {
                            const char *ids[3] = {"##dirx", "##diry", "##dirz"};

                            if (axis > 0)
                            {
                                ImGui::SameLine();
                            }

                            ImGui::SetNextItemWidth(fieldWidth);
                            directionDrawn |=
                                ImGui::DragFloat(ids[axis], &light.direction[axis], 0.05f, -1.0f, 1.0f,
                                                 "%.2f");
                            appendRect(axis == 0 ? "dirx" : (axis == 1 ? "diry" : "dirz"));
                        }

                        if (directionDrawn)
                        {
                            PrintMessage((selectionLabel + ": direction " +
                                          std::to_string(light.direction[0]) + " " +
                                          std::to_string(light.direction[1]) + " " +
                                          std::to_string(light.direction[2]))
                                             .c_str(),
                                         this);
                        }

                        bool coneDrawn = ImGui::SliderFloat("Inner deg##light", &light.angleInner, 0.0f,
                                                            90.0f, "%.1f deg");

                        appendRect("inner");

                        coneDrawn |= ImGui::SliderFloat("Outer deg##light", &light.angleOuter, 0.0f, 90.0f,
                                                        "%.1f deg");

                        appendRect("outer");

                        if (coneDrawn)
                        {
                            ClampEditorLightCone(light);
                            PrintMessage((selectionLabel + ": cone " +
                                          std::to_string(int32_t(light.angleInner)) + ".." +
                                          std::to_string(int32_t(light.angleOuter)) + " deg")
                                             .c_str(),
                                         this);
                        }
                    }

                    {
                        const uint64_t layout = std::hash<std::string>{}(rects);
                        const uint64_t key = layout | 1u;

                        if (m_loggedLightLayout != key)
                        {
                            m_loggedLightLayout = key;
                            PrintMessage(("panel rect:" + rects + " scroll " +
                                          std::to_string(int32_t(ImGui::GetScrollY())))
                                             .c_str(),
                                         this);
                        }
                    }
                }
                else
                {
                    ImGui::TextUnformatted("Nothing picked - LMB in the viewport");
                }

                if (m_hasPickPoint)
                {
                    ImGui::Text("At        %.1f %.1f %.1f", m_pickPoint[0], m_pickPoint[1], m_pickPoint[2]);
                }

                if (ImGui::Button("Clear selection"))
                {
                    ClearLightSelection();
                }

                ImGui::Separator();
                // The sun is level-wide and now carries the sky block's scope, so it lives in one
                // place: the Render tab's Sun group, next to the value it writes to `sky:`.
                ImGui::TextUnformatted("Sun: Render tab, Sky scope");

                ImGui::EndChild();
                ImGui::EndTabItem();
            }

            if (BeginLoggedTab("Entities", tabFlags("Entities"), tabRects, clickedTab))
            {
                m_activePanelTab = "Entities";
                DrawLightList();
                ImGui::EndTabItem();
            }

            if (BeginLoggedTab("Render", tabFlags("Render"), tabRects, clickedTab))
            {
                m_activePanelTab = "Render";
                DrawGlobalSettings();
                ImGui::EndTabItem();
            }

            if (BeginLoggedTab("Materials", tabFlags("Materials"), tabRects, clickedTab))
            {
                m_activePanelTab = "Materials";
                DrawMaterials();
                ImGui::EndTabItem();
            }

            ImGui::EndTabBar();
        }

        // A click on the tab that was already open is the reset gesture, the way the game's tab
        // bar reports it. The question comes first: this is the one control that removes files.
        if (!clickedTab.empty() && clickedTab == previousTab && m_resetPrompt == 0 &&
            m_sessionPrompt == 0)
        {
            m_resetPrompt = 1;
            m_loggedResetLayout = 0;
            PrintMessage(("session: reset requested from the " + clickedTab + " tab").c_str(), this);
        }

        const uint64_t tabLayout = std::hash<std::string>{}(tabRects) | 1u;

        if (m_loggedTabLayout != tabLayout)
        {
            m_loggedTabLayout = tabLayout;
            PrintMessage(("panel tabs:" + tabRects).c_str(), this);
        }
    }

    ImGui::End();
}

void EditorApp::LogRect(const char *name)
{
    const ImVec2 minimum = ImGui::GetItemRectMin();
    const ImVec2 maximum = ImGui::GetItemRectMax();
    const std::string text = std::string("panel rect: ") + name + " " +
                             std::to_string(int32_t(minimum.x)) + "," + std::to_string(int32_t(minimum.y)) +
                             " " + std::to_string(int32_t(maximum.x)) + "," + std::to_string(int32_t(maximum.y));
    const uint64_t layout = std::hash<std::string>{}(text) | 1u;
    uint64_t &logged = m_loggedRects[name];

    if (logged != layout)
    {
        logged = layout;
        PrintMessage(text.c_str(), this);
    }
}

namespace
{
void DrawLegacyTonemapAndHdrSection(EditorRenderSettings &settings, ImGuiTreeNodeFlags openGroup)
{
    if (!ImGui::CollapsingHeader("Tonemap", openGroup))
    {
        return;
    }

    const char *const *tonemapModes = qrGetTonemapEngineLabels();
    static constexpr const char *kHdrModes[] = {
        "Off (SDR)", "HDR10 PQ", "scRGB FP16", "Auto"
    };
    ImGui::Combo("Tonemap type", &settings.tonemapType, tonemapModes, QR_TONEMAP_MENU_COUNT);
    ImGui::Checkbox("Auto exposure", &settings.autoExposure);
    ImGui::SliderFloat("Exposure bias", &settings.exposureBias, -4.0f, 4.0f, "%.2f");
    ImGui::SliderFloat("White point", &settings.tonemapWhite, 1.0f, 40.0f, "%.2f");
    ImGui::SliderFloat("Chroma", &settings.tonemapChroma, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Desaturation", &settings.tonemapDesat, 0.0f, 1.0f, "%.2f");
    ImGui::SliderFloat("Max log", &settings.tonemapMaxLog, -4.0f, 4.0f, "%.2f");
    ImGui::SliderFloat("Min log", &settings.tonemapMinLog, -12.0f, 0.0f, "%.2f");
    ImGui::Combo("HDR mode", &settings.hdrDisplayMode, kHdrModes, IM_ARRAYSIZE(kHdrModes));
    ImGui::SliderFloat("HDR peak (nits)", &settings.hdrPeakNits, 200.0f, 4000.0f, "%.0f");
    ImGui::SliderFloat("HDR paper white", &settings.hdrPaperWhiteNits, 80.0f, 500.0f, "%.0f");
}

void DrawLegacyCirrusControls(EditorRenderSettings &settings)
{
    ImGui::Separator();
    ImGui::Checkbox("Cirrus clouds", &settings.cirrusEnabled);
    if (!settings.cirrusEnabled)
    {
        return;
    }
    ImGui::SliderFloat("Cirrus coverage", &settings.cirrusCoverage, 0.0f, 0.99f, "%.2f");
    ImGui::SliderFloat("Cirrus density", &settings.cirrusDensity, 0.0f, 4.0f, "%.2f");
    ImGui::SliderFloat("Cirrus height", &settings.cirrusHeight, 100.0f, 600000.0f, "%.0f units");
    ImGui::SliderFloat("Cirrus speed", &settings.cirrusSpeed, 0.0f, 8.0f, "%.2f");
}

void DrawLegacyCosmicAndPlanetsSection(EditorRenderSettings &settings, ImGuiTreeNodeFlags openGroup)
{
    if (!ImGui::CollapsingHeader("Cosmic & Planets", openGroup))
    {
        return;
    }

    static constexpr const char *kCosmicPresets[] = {
        "Custom", "Milky Way Night", "Twin-Planet Nebula",
        "Ringed Gas Giant", "Eldritch Alien Void", "Deep Space Galaxies"
    };
    ImGui::Combo("Cosmic preset", &settings.cosmicPreset, kCosmicPresets, IM_ARRAYSIZE(kCosmicPresets));
    if (settings.cosmicPreset == 0)
    {
        static constexpr const char *kCosmicStyles[] = {
            "None", "Milky Way", "Nebula Rift", "Alien Void", "Deep Galaxies"
        };
        ImGui::Combo("Cosmic style", &settings.cosmicStyle, kCosmicStyles, IM_ARRAYSIZE(kCosmicStyles));
        ImGui::SliderFloat("Cosmic intensity", &settings.cosmicIntensity, 0.0f, 4.0f, "%.2f");
        ImGui::SliderFloat("Cosmic seed", &settings.cosmicSeed, 0.0f, 100.0f, "%.2f");
        ImGui::SliderFloat("Cosmic scale", &settings.cosmicScale, 0.15f, 4.0f, "%.2f");
        ImGui::SliderFloat("Space factor", &settings.spaceFactor, 0.0f, 1.0f, "%.2f");
        ImGui::ColorEdit3("Cosmic color 1", settings.cosmicColor1);
        ImGui::ColorEdit3("Cosmic color 2", settings.cosmicColor2);
    }
    else if (ImGui::Button("Copy preset to Custom"))
    {
        ApplyEditorCosmicPresetToCustom(settings.cosmicPreset, settings);
    }

    ImGui::Separator();
    ImGui::Checkbox("Custom planet", &settings.planetEnabled);
    if (!settings.planetEnabled)
    {
        return;
    }
    static constexpr const char *kPlanetTypes[] = { "Rocky", "Gas Giant", "Volcanic" };
    ImGui::Combo("Planet type", &settings.planetType, kPlanetTypes, IM_ARRAYSIZE(kPlanetTypes));
    ImGui::SliderFloat("Planet size", &settings.planetSize, 0.2f, 3.0f, "%.2f");
    ImGui::SliderFloat("Planet pitch", &settings.planetPitch, -89.0f, 89.0f, "%.1f");
    ImGui::SliderFloat("Planet yaw", &settings.planetYaw, 0.0f, 360.0f, "%.1f");
    ImGui::Checkbox("Planet rings", &settings.planetRings);
    if (settings.planetRings)
    {
        ImGui::SliderFloat("Ring tilt", &settings.planetRingTilt, 0.0f, 85.0f, "%.1f");
    }
}

void DrawWaterAndAcidSection(EditorRenderSettings &settings,
                             ImGuiTreeNodeFlags openGroup,
                             const std::function<void(const char *)> &logRect)
{
    if (!ImGui::CollapsingHeader("Water / Acid", openGroup))
    {
        return;
    }

    // The look every `water` and `acid` surface shares: which surface is one is a
    // property of its material, the way the game splits the two.
    ImGui::SliderFloat("Wave speed", &settings.waterSpeed, 0.0f, 2.0f, "%.2f");
    logRect("water rt_water_speed");
    ImGui::SliderFloat("Wave strength", &settings.waterNormalStrength, 0.0f, 4.0f, "%.2f");
    logRect("water rt_water_normal_strength");
    ImGui::SliderFloat("Wave sharpness", &settings.waterNormalSharpness, 0.0f, 16.0f, "%.2f");
    logRect("water rt_water_normal_sharpness");
    ImGui::SliderFloat("Wave scale", &settings.waterScale, 0.0f, 4.0f, "%.2f");
    logRect("water rt_water_scale");
    ImGui::ColorEdit3("Water colour", settings.waterColor);
    logRect("water rt_water_color");
    ImGui::ColorEdit3("Acid colour", settings.acidColor);
    logRect("water rt_acid_color");
    ImGui::Separator();
    ImGui::Checkbox("Water caustics##enabled", &settings.causticsEnabled);
    logRect("water rt_caustics");
    ImGui::SliderFloat("Caustics intensity", &settings.causticsIntensity, 0.0f, 4.0f, "%.2f");
    logRect("water rt_caustics_intensity");
    ImGui::SliderFloat("Reflected caustics", &settings.causticsReflectedIntensity, 0.0f, 3.0f, "%.2f");
    logRect("water rt_caustics_reflected");
    ImGui::SliderFloat("Caustics scale", &settings.causticsScale, 0.25f, 4.0f, "%.2f");
    logRect("water rt_caustics_scale");
    ImGui::SliderFloat("Caustics dispersion", &settings.causticsDispersion, 0.0f, 2.0f, "%.2f");
    logRect("water rt_caustics_dispersion");
    ImGui::SliderFloat("Caustics max distance", &settings.causticsMaxDistance, 1.0f, 32.0f, "%.1f m");
    logRect("water rt_caustics_max_distance");
}

bool DrawLevelFogSection(EditorRenderSettings &settings,
                         ImGuiTreeNodeFlags openGroup,
                         const std::function<void(const char *)> &logRect)
{
    bool requestRegen = false;
    if (!ImGui::CollapsingHeader("Level fog", openGroup))
    {
        return false;
    }

    const bool wasFogEnabled = settings.fogEnabled;
    ImGui::Checkbox("Fog##level", &settings.fogEnabled);
    if (!wasFogEnabled && settings.fogEnabled && settings.fogDensity <= 0.0f)
    {
        settings.fogDensity = 0.08f;
    }
    if (settings.fogEnabled)
    {
        ImGui::ColorEdit3("Fog colour", settings.fogColor);
        ImGui::SliderFloat("Density", &settings.fogDensity, 0.0f, 1.0f, "%.4f");
        ImGui::SliderFloat("Sky blend", &settings.fogSkyBlend, 0.0f, 1.0f, "%.2f");
    }

    // The game's button sits at the bottom of the same fog group, because regenerate is a
    // level-wide action of the tab the fog belongs to rather than a material edit.
    ImGui::Separator();

    if (ImGui::Button("Generate lights from map"))
    {
        requestRegen = true;
    }
    logRect("generate lights from map");

    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Parse the map's light sources into dlights and save them to "
                          "qray.lights.yaml.");
    }
    return requestRegen;
}
} // namespace

void EditorApp::DrawGlobalSettings()
{
    EditorRenderSettings &settings = m_settings;

    ImGui::Separator();

    // Every group is open by default and the whole block scrolls, so the panel
    // stays inside the viewport however many settings the game editor grows.
    const float available = ImGui::GetIO().DisplaySize.y * 0.45f;
    const float scrollHeight = available < 520.0f ? available : 520.0f;

    if (!ImGui::BeginChild("GlobalScroll", ImVec2(360.0f, scrollHeight)))
    {
        ImGui::EndChild();
        return;
    }

    const ImGuiTreeNodeFlags openGroup = ImGuiTreeNodeFlags_DefaultOpen;

    if (ImGui::CollapsingHeader("Global", openGroup))
    {
        // rt_brightness: the one sky value the block does not carry, so it follows the config
        // whatever scope the panel edits.
        ImGui::SliderFloat("Brightness", &settings.brightness, 0.0f, 3.0f, "%.2f");
    }

    if (ImGui::CollapsingHeader("Sky", openGroup))
    {
        // The scope of the whole block, not just this group: the game's checkbox reads
        // !LevelHasBlock() at load and false means the level's `sky:` block is written.
        bool global = m_skyGlobal;

        if (ImGui::Checkbox("Global settings", &global))
        {
            SetSkyScope(global);
        }

        LogRect("sky scope");

        const char *skyTypes[] = { "Colour", "Cubemap", "Rasterized", "Procedural" };
        ImGui::Combo("Sky type", &settings.skyType, skyTypes, IM_ARRAYSIZE(skyTypes));
        LogRect("sky rt_physical_sky");

        ImGui::SliderFloat("Sky scale", &settings.skyScale, 0.0f, 8.0f, "%.2f");
        LogRect("sky rt_sky");
        ImGui::SliderFloat("Sky brightness", &settings.skyBrightness, 0.0f, 10.0f, "%.2f");
        LogRect("sky rt_sky_brightness");
        ImGui::ColorEdit3("Sky colour", settings.skyColor);
        LogRect("sky rt_sky_color");
        ImGui::SliderFloat("Sky light mult", &settings.skyLightMultiplier, 0.0f, 8.0f, "%.2f");
        LogRect("sky rt_sky_light_mult");
        ImGui::SliderInt("Sky ambient lod", &settings.skyAmbientLod, 0, 10);
        LogRect("sky rt_sky_ambient_lod");
        ImGui::Checkbox("Sky nee", &settings.skyNee);
        LogRect("sky rt_sky_nee");
    }

    if (ImGui::CollapsingHeader("Clouds", openGroup))
    {
        ImGui::Checkbox("Clouds##enabled", &settings.clouds);
        ImGui::ColorEdit3("Cloud colour", settings.cloudsColor);
        ImGui::SliderFloat("Cloud alpha", &settings.cloudsAlpha, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Coverage", &settings.cloudsCoverage, 0.0f, 1.0f, "%.3f");
        ImGui::SliderFloat("Density", &settings.cloudsDensity, 0.0f, 10.0f, "%.2f");
        ImGui::SliderFloat("Speed", &settings.cloudsSpeed, 0.0f, 4.0f, "%.2f");
        ImGui::SliderInt("Quality", &settings.cloudsQuality, 0, QR_SKY_CLOUDS_MAX_QUALITY);
        ImGui::SliderFloat("Height", &settings.cloudsHeight, 1.0f, 300000.0f, "%.0f units");
        ImGui::SliderFloat("Thickness", &settings.cloudsThickness, 1.0f, 300000.0f, "%.0f units");
        ImGui::SliderFloat("Scale", &settings.cloudsScale, 0.25f, 4.0f, "%.2f");
        ImGui::SliderFloat("Type", &settings.cloudsType, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Detail", &settings.cloudsDetail, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Softness", &settings.cloudsSoftness, 0.0f, 1.0f, "%.2f");
        ImGui::SliderFloat("Silver lining", &settings.cloudsSilverLining, 0.0f, 2.0f, "%.2f");
        DrawLegacyCirrusControls(settings);
    }

    DrawLegacyCosmicAndPlanetsSection(settings, openGroup);

    if (ImGui::CollapsingHeader("Sun", openGroup))
    {
        // rt_physical_sun, off by default like the shipped config: the disc below is drawn whether
        // or not anything casts light.
        ImGui::Checkbox("Light##sun", &m_sun.enabled);

        // The checkbox and this slider are rt_physical_sun and rt_sky_sun; the game's cvar is a
        // multiplier the light fixup scales by 16, which is the unit this slider shows.
        float strength = m_sun.radiance / kEditorSkySunRadiance;

        if (ImGui::SliderFloat("Light strength", &strength, 0.0f, 10.0f, "%.2f"))
        {
            m_sun.radiance = strength * kEditorSkySunRadiance;
        }

        LogRect("sun rt_sky_sun");

        // Pitch and yaw are the game's own cvar values: 140 and 120 put the sun where the shipped
        // config has it, and they round-trip through the block without an angle conversion.
        ImGui::SliderFloat("Pitch", &m_sun.pitch, -180.0f, 180.0f, "%.1f");
        LogRect("sun rt_sky_sun_pitch");
        ImGui::SliderFloat("Yaw", &m_sun.yaw, 0.0f, 360.0f, "%.1f");
        LogRect("sun rt_sky_sun_yaw");

        ImGui::Separator();
        ImGui::SliderFloat("Disc scale", &settings.sunDiscScale, 0.0f, 20.0f, "%.2f");
        ImGui::ColorEdit3("Disc colour", settings.sunColor);
        ImGui::SliderFloat("Disc size", &settings.sunDiscSize, 0.0f, 10.0f, "%.2f");
        ImGui::Text("Angular size %.2f deg", double(m_sun.angularDiameter));
    }

    if (ImGui::CollapsingHeader("God rays", openGroup))
    {
        ImGui::Checkbox("God rays##enabled", &settings.godRays);
        ImGui::SliderFloat("Shaft strength", &settings.godRaysIntensity, 0.0f, 4.0f, "%.2f");
        ImGui::SliderInt("Shaft quality", &settings.godRaysQuality, 0, 3);
        // rt_sky_godrays_sky_threshold: how bright a sky pixel must be before it emits a shaft.
        ImGui::SliderFloat("Sky threshold", &settings.godRaysSkyThreshold, 0.0f, 1.0f, "%.2f");
        LogRect("godrays rt_sky_godrays_sky_threshold");
    }

    DrawLegacyTonemapAndHdrSection(settings, openGroup);

    DrawWaterAndAcidSection(settings, openGroup, [this](const char *name) { LogRect(name); });

    if (DrawLevelFogSection(settings, openGroup, [this](const char *name) { LogRect(name); }))
    {
        m_regenPrompt = 1;
    }

    ImGui::EndChild();
}

static bool EditorMaterialHasAuthoredLightSettings(const EditorMaterialParams &material)
{
    return material.luma &&
           (material.hasLightColor || material.lightBrightness != 1.0f ||
            material.lightStyles || material.lightFocus > 0.0f || material.lightProjector);
}

static bool DrawParallaxModeCombo(EditorMaterialParams &material)
{
    static constexpr const char *kParallaxModeItems[] = { "emboss", "bevel" };
    int parallaxModeIdx = (material.parallaxMode == EditorParallaxMode::Bevel) ? 1 : 0;
    if (!ImGui::Combo("Parallax mode##surf", &parallaxModeIdx, kParallaxModeItems, 2))
    {
        return false;
    }
    material.parallaxMode =
        (parallaxModeIdx == 1) ? EditorParallaxMode::Bevel : EditorParallaxMode::Emboss;
    return true;
}

void EditorApp::DrawMaterials()
{
    ImGui::Separator();
    ImGui::TextUnformatted("Materials");

    if (m_materials.Empty())
    {
        ImGui::TextUnformatted("No surfaces loaded");
        return;
    }

    // One entry per texture name, sorted. The list scrolls on its own so the
    // parameter sections below stay reachable on a short screen.
    const float availableListHeight = ImGui::GetIO().DisplaySize.y * 0.22f;
    const float listHeight = availableListHeight < 160.0f ? availableListHeight : 160.0f;

    if (ImGui::BeginChild("MaterialList", ImVec2(360.0f, listHeight), true))
    {
        for (size_t i = 0; i < m_materials.Count(); i++)
        {
            const std::string &name = m_materials.NameAt(i);
            // The marker is the game list's "the file carries this entry": the tick is what a
            // save would rewrite here, so it tells an edit apart from a name the file lacks.
            const std::string label = FormatMaterialListLabel(name);
            const bool selected = int32_t(i) == m_selectedMaterial;

            if (ImGui::Selectable(label.c_str(), selected))
            {
                m_selectedMaterial = int32_t(i);
            }
        }
    }

    ImGui::EndChild();

    if (m_selectedMaterial < 0 || size_t(m_selectedMaterial) >= m_materials.Count())
    {
        m_selectedMaterial = -1;
        // A browser opened on the row that has just been deselected still has to be closable.
        DrawTextureBrowser();
        return;
    }

    // The sections scroll on their own so the panel stays inside the viewport on a
    // short screen, however many parameters a material grows.
    if (!ImGui::BeginChild("MaterialParams", ImVec2(0.0f, 0.0f)))
    {
        ImGui::EndChild();
        return;
    }

        EditorMaterialParams &material = m_materials.At(size_t(m_selectedMaterial));
        bool changed = false;

        if (ImGui::CollapsingHeader("Textures", ImGuiTreeNodeFlags_DefaultOpen))
        {
            // The game lists texture_base first, before the scale and offset pair: it is the
            // image the other three transform.
            const int32_t baseIndex = TextureIndexByName(material.baseTexture);
            const bool baseResolved = baseIndex >= 0 &&
                                      size_t(baseIndex) < m_textureMaterials.size() &&
                                      m_textureMaterials[size_t(baseIndex)] != QR_NO_MATERIAL;

            if (baseResolved)
            {
                const EditorTexture &texture = m_scene.textures[size_t(baseIndex)];
                const float side = ImGui::GetFrameHeight();

                ImGui::Image(
                    ImTextureRef(ImTextureID(uintptr_t(m_textureMaterials[size_t(baseIndex)]))),
                    ImVec2(side, side));
                LogRect("material base preview");
                ImGui::SameLine();
                ImGui::Text("%s  %ux%u", texture.name.c_str(), texture.width, texture.height);
            }
            else if (material.baseTexture.empty())
            {
                ImGui::TextUnformatted("Base  NONE - the map's own image");
            }
            else
            {
                // The name is kept as written even though nothing here can show it: the file
                // still has to carry what the author put there, and the embedder may resolve it.
                ImGui::Text("Base  %s - not in this scene", material.baseTexture.c_str());
            }

            if (ImGui::Button("Browse...##base"))
            {
                m_textureBrowserRequested = true;
            }

            LogRect("material base browse");

            ImGui::SameLine();

            if (ImGui::Button("NONE##base"))
            {
                material.baseTexture.clear();
                changed = true;
            }

            LogRect("material base none");

            changed |= ImGui::SliderFloat("Scale U##tex", &material.textureScaleU, 0.05f, 16.0f, "%.2f");
            changed |= ImGui::SliderFloat("Scale V##tex", &material.textureScaleV, 0.05f, 16.0f, "%.2f");
            changed |= ImGui::SliderFloat("Offset U##tex", &material.textureOffsetU, -8.0f, 8.0f, "%.2f");
            changed |= ImGui::SliderFloat("Offset V##tex", &material.textureOffsetV, -8.0f, 8.0f, "%.2f");

            if (ImGui::Button("Reset texture transform"))
            {
                material.textureScaleU = 1.0f;
                material.textureScaleV = 1.0f;
                material.textureOffsetU = 0.0f;
                material.textureOffsetV = 0.0f;
                changed = true;
            }

            // The extra images a packed material set carries. NONE keeps whatever the source
            // image already puts in that channel.
            const auto textureCombo = [this, &changed](const char *label, std::string &name) {
                bool edited = false;

                if (ImGui::BeginCombo(label, name.empty() ? "NONE" : name.c_str()))
                {
                    if (ImGui::Selectable("NONE", name.empty()))
                    {
                        name.clear();
                        edited = true;
                    }

                    for (size_t i = 0; i < m_scene.textures.size(); ++i)
                    {
                        const std::string &candidate = m_scene.textures[i].name;
                        const bool selected = !name.empty() && candidate == name;

                        if (ImGui::Selectable(candidate.c_str(), selected))
                        {
                            name = candidate;
                            edited = true;
                        }

                        if (selected)
                        {
                            ImGui::SetItemDefaultFocus();
                        }
                    }

                    // A name the scene does not carry still has to stay visible here, otherwise
                    // opening the material would look like it had cleared what the file holds.
                    if (!name.empty() && TextureIndexByName(name) < 0)
                    {
                        ImGui::Separator();
                        ImGui::TextDisabled("%s - not in this scene", name.c_str());
                    }

                    ImGui::EndCombo();
                }

                LogRect(label);
                changed |= edited;
            };

            textureCombo("Gloss##tex", material.glossTexture);
            textureCombo("Normal##tex", material.normalTexture);
            textureCombo("Height##tex", material.heightTexture);
            textureCombo("Emissive##tex", material.emissiveTexture);
            textureCombo("Overlay##tex", material.overlayTexture);
            textureCombo("Subsurface##tex", material.textureSss);

            if (ImGui::Button("Reset extra textures"))
            {
                material.glossTexture.clear();
                material.normalTexture.clear();
                material.heightTexture.clear();
                material.emissiveTexture.clear();
                material.overlayTexture.clear();
                material.textureSss.clear();
                changed = true;
            }
        }

        if (ImGui::CollapsingHeader("Surface", ImGuiTreeNodeFlags_DefaultOpen))
        {
            // roughness_override at 0 means "no override" in the game editor, so the
            // checkbox owns whether a value is sent at all.
            bool roughnessOverride = material.roughnessOverride >= 0.0f;

            if (ImGui::Checkbox("Roughness override", &roughnessOverride))
            {
                material.roughnessOverride = roughnessOverride ? kEditorDefaultRoughness : -1.0f;
                changed = true;
            }

            if (roughnessOverride)
            {
                changed |= ImGui::SliderFloat("Roughness##surf", &material.roughnessOverride, 0.0f, 1.0f,
                                              "%.3f");
            }

            changed |= ImGui::SliderFloat("Metalness##surf", &material.metalnessFactor, 0.0f, 1.0f,
                                          "%.3f");
            changed |= ImGui::SliderFloat("Base factor##surf", &material.baseFactor, 0.0f, 4.0f, "%.2f");

            int32_t type = int32_t(material.type);
            const char *materialTypes[] = { "None", "Glass", "Water" };

            if (ImGui::Combo("Material##surf", &type, materialTypes, IM_ARRAYSIZE(materialTypes)))
            {
                material.type = EditorMaterialType(type);
                changed = true;
            }

            changed |= ImGui::Checkbox("Mirror##surf", &material.mirror);

            // The game also scales the normal map's tilt, and its roughness can come from the
            // normal map's alpha channel instead of the scalar.
            changed |= ImGui::SliderFloat("Bump scale##surf", &material.bumpScale, 0.0f, 4.0f, "%.2f");
            LogRect("material bump scale");
            changed |= ImGui::SliderFloat("Parallax scale##surf", &material.parallaxScale, 0.0f,
                                          0.15f, "%.3f");
            changed |= DrawParallaxModeCombo(material);
            changed |= ImGui::Checkbox("Metalness from normal alpha##surf",
                                       &material.metalnessFromNormalAlpha);

            // The game locks the pane's own fields off a material that is not glass, which is
            // also why they only reach the layer colors when material_glass is set.
            const bool glassPane = material.type == EditorMaterialType::Glass;

            ImGui::BeginDisabled(!glassPane);
            changed |= ImGui::SliderFloat("Glass IOR##surf", &material.glassIor, 0.0f, 5.0f, "%.2f");
            changed |= ImGui::SliderFloat("Glass thickness##surf", &material.glassThickness, 0.0f,
                                          64.0f, "%.1f");
            changed |= ImGui::SliderFloat("Transparency##surf", &material.transparency, 0.0f, 1.0f,
                                          "%.3f");
            LogRect("material transparency");
            changed |= ImGui::ColorEdit3("Glass colour##surf", material.glassColor);
            ImGui::EndDisabled();
        }

        if (ImGui::CollapsingHeader("Model", ImGuiTreeNodeFlags_DefaultOpen))
        {
            changed |= ImGui::Checkbox("Exact normals##model", &material.exactNormals);

            // Draws alias/sprite models using this material in the rasterized path instead of
            // ray-tracing so attached lights do not cast self-shadows from them.
            changed |= ImGui::Checkbox("Force rasterize##model", &material.forceRasterize);

            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Draw alias/sprite models using this material in the rasterized "
                                  "path instead of ray-tracing (prevents self-shadowing from "
                                  "attached lights).");
            }
        }

        if (ImGui::CollapsingHeader("Light", ImGuiTreeNodeFlags_DefaultOpen))
        {
            changed |= ImGui::SliderFloat("Emissive factor##luma", &material.emissiveFactor, 0.0f, 1.0f,
                                          "%.3f");
            // The checkbox uploads EMISSION_RAY_ONLY, which the game's is_light key also reaches,
            // so the label and the file key agree on what the flag means.
            changed |= ImGui::Checkbox("Is light##luma", &material.luma);

            // The rest of the light group is what the surface casts in the game, which builds it
            // from the geometry of the surface itself. Shown, not edited: a slider here would
            // write the file but change nothing on screen, and "Regenerate from map" is what
            // fills the values in.
            if (EditorMaterialHasAuthoredLightSettings(material))
            {
                char cast[160];

                if (material.hasLightColor)
                {
                    std::snprintf(cast, sizeof(cast), "casts a light: %d %d %d, power %.3g%s",
                                  int(std::lround(material.lightColor[0] * 255.0f)),
                                  int(std::lround(material.lightColor[1] * 255.0f)),
                                  int(std::lround(material.lightColor[2] * 255.0f)),
                                  material.lightBrightness,
                                  material.lightStyles ? ", animated styles" : "");
                }
                else
                {
                    std::snprintf(cast, sizeof(cast), "no cast light: the material has no "
                                                      "light_color");
                }

                ImGui::TextDisabled("%s", cast);
            }

            // luma_blend picks how the emissive layer is composited: the game stores -1 for "use
            // the global setting" and 0..5 for a style this material forces.
            {
                const char *blendNames[] = { "Cvar", "Off", "Normal", "Screen", "Overlay",
                                             "Hard light", "Color dodge" };
                int32_t blend = material.lumaBlend + 1;
                blend = std::clamp(blend, 0, int32_t(IM_ARRAYSIZE(blendNames)) - 1);

                if (ImGui::Combo("Luma blend##luma", &blend, blendNames, IM_ARRAYSIZE(blendNames)))
                {
                    material.lumaBlend = blend - 1;
                    changed = true;
                }

                LogRect("material luma blend");
            }
        }

        if (ImGui::CollapsingHeader("Luma blocks", ImGuiTreeNodeFlags_DefaultOpen))
        {
            // The material-level fallbacks: a block that omits a key inherits these, and a block
            // the author appends starts from them.
            changed |= ImGui::SliderFloat("Luma threshold##lumadef", &material.lumaThreshold, 0.0f, 1.0f,
                                          "%.3f");
            LogRect("material luma threshold");
            changed |= ImGui::SliderFloat("Luma feather##lumadef", &material.lumaFeather, 0.0f,
                                          float(kEditorMaskFeatherMax), "%.1f");
            LogRect("material luma feather");

            int32_t removeIndex = -1;

            // The image a block is authored against: the material's base texture, or - when the file
            // leaves base as NONE - the texture the row itself overrides, which is what the map
            // shows there and therefore what the author is matching.
            int32_t lumaTexture = TextureIndexByName(material.baseTexture);

            if (lumaTexture < 0)
            {
                lumaTexture = TextureIndexByName(m_materials.NameAt(size_t(m_selectedMaterial)));
            }

            const bool lumaTextureResolved = lumaTexture >= 0 &&
                                             size_t(lumaTexture) < m_textureMaterials.size() &&
                                             size_t(lumaTexture) < m_scene.textures.size() &&
                                             m_textureMaterials[size_t(lumaTexture)] != QR_NO_MATERIAL;

            for (size_t blockIndex = 0; blockIndex < material.emissiveBlocks.size(); ++blockIndex)
            {
                EditorEmissiveBlock &block = material.emissiveBlocks[blockIndex];
                const bool polygon = !block.polyUv.empty();
                char label[64];

                if (polygon)
                {
                    std::snprintf(label, sizeof(label), "Mask  %d points",
                                  int(block.polyUv.size() / 2));
                }
                else
                {
                    std::snprintf(label, sizeof(label), "Colour  %02X%02X%02X",
                                  int(std::lround(block.color[0] * 255.0f)),
                                  int(std::lround(block.color[1] * 255.0f)),
                                  int(std::lround(block.color[2] * 255.0f)));
                }

                ImGui::PushID(int(blockIndex));

                if (ImGui::TreeNodeEx(label, ImGuiTreeNodeFlags_DefaultOpen))
                {
                    if (polygon)
                    {
                        // The block selects by uv, so the mask is painted over the image the
                        // surface shows, with the game's own polygon handles.
                        if (lumaTextureResolved)
                        {
                            const EditorTexture &texture = m_scene.textures[size_t(lumaTexture)];

                            // RT_MAT_EMIS_POLY_MAX: the game reads no more points than this.
                            changed |= EditorPolygonEdit(
                                "##lumamask", uint64_t(m_textureMaterials[size_t(lumaTexture)]),
                                texture.width, texture.height, block.polyUv, 16);
                        }
                        else
                        {
                            ImGui::TextDisabled("The material has no image to paint a mask on.");
                        }

                        LogRect("material luma mask");

                        ImGui::TextDisabled(
                            "Drag a point, a side or the outline. Ctrl+click adds a point, "
                            "right-click removes one, Ctrl+wheel zooms.");

                        if (ImGui::Button("Reset mask"))
                        {
                            block.polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
                            changed = true;
                        }

                        ImGui::SameLine();
                    }
                    else
                    {
                        changed |= ImGui::ColorEdit3("Luma colour##lumacol", block.color);

                        // The game's eyedropper: the block shows the image it matches and a click
                        // takes that pixel, which is how a colour is found without guessing.
                        if (lumaTextureResolved)
                        {
                            const EditorTexture &texture = m_scene.textures[size_t(lumaTexture)];
                            float u = 0.0f;
                            float v = 0.0f;

                            if (EditorImagePick(
                                    "##lumapick",
                                    uint64_t(m_textureMaterials[size_t(lumaTexture)]), texture.width,
                                    texture.height, u, v))
                            {
                                const size_t pixels =
                                    size_t(texture.width) * size_t(texture.height) * 4;

                                if (texture.rgba.size() >= pixels)
                                {
                                    const int32_t px = std::clamp(
                                        int32_t(u * float(texture.width)), 0,
                                        int32_t(texture.width) - 1);
                                    const int32_t py = std::clamp(
                                        int32_t(v * float(texture.height)), 0,
                                        int32_t(texture.height) - 1);
                                    const uint8_t *pixel =
                                        texture.rgba.data() +
                                        (size_t(py) * size_t(texture.width) + size_t(px)) * 4;

                                    block.color[0] = float(pixel[0]) / 255.0f;
                                    block.color[1] = float(pixel[1]) / 255.0f;
                                    block.color[2] = float(pixel[2]) / 255.0f;
                                    changed = true;
                                }
                            }

                            LogRect("material luma pick");
                            ImGui::TextDisabled("Click a colour in the image to take it.");
                        }

                        changed |= ImGui::SliderFloat("Luma threshold##lumablk", &block.threshold,
                                                      0.0f, 1.0f, "%.3f");
                    }

                    {
                        int32_t feather = std::clamp(int32_t(std::lround(block.feather)), 0,
                                                     kEditorMaskFeatherMax);

                        if (ImGui::SliderInt("Luma feather##lumablk", &feather, 0,
                                             kEditorMaskFeatherMax, "%d"))
                        {
                            // The game rounds the stored value, so the slider owns an integer.
                            block.feather = float(feather);
                            changed = true;
                        }
                    }

                    changed |= ImGui::SliderFloat("Emissive factor##lumablk", &block.factor, 0.0f, 5.0f,
                                                  "%.3f");

                    {
                        const char *blendNames[] = { "Cvar", "Off", "Normal", "Screen", "Overlay",
                                                     "Hard light", "Color dodge" };
                        int32_t blend = block.blend + 1;
                        blend = std::clamp(blend, 0, int32_t(IM_ARRAYSIZE(blendNames)) - 1);

                        if (ImGui::Combo("Luma blend##lumablk", &blend, blendNames,
                                         IM_ARRAYSIZE(blendNames)))
                        {
                            block.blend = blend - 1;
                            changed = true;
                        }
                    }

                    {
                        // The game keeps one block clipboard; pasting only into a block of the
                        // same kind, since a polygon cannot become a colour.
                        const bool canPaste = m_lumaClipboardValid &&
                                              m_lumaClipboard.polyUv.empty() == block.polyUv.empty();

                        if (ImGui::Button("Copy##lumablk"))
                        {
                            m_lumaClipboard = block;
                            m_lumaClipboardValid = true;
                        }

                        ImGui::SameLine();
                        ImGui::BeginDisabled(!canPaste);

                        if (ImGui::Button("Paste##lumablk"))
                        {
                            block = m_lumaClipboard;
                            changed = true;
                        }

                        ImGui::EndDisabled();
                        ImGui::SameLine();
                    }

                    if (ImGui::Button("Remove block"))
                    {
                        removeIndex = int32_t(blockIndex);
                    }

                    ImGui::TreePop();
                }

                ImGui::PopID();
            }

            if (removeIndex >= 0)
            {
                material.emissiveBlocks.erase(material.emissiveBlocks.begin() + removeIndex);

                changed = true;
            }

            const bool canAdd = material.emissiveBlocks.size() < kEditorEmissiveBlockMax;

            ImGui::BeginDisabled(!canAdd);

            const auto appendBlock = [&material, &changed](bool polygon) {
                EditorEmissiveBlock block;
                block.threshold = material.lumaThreshold > 0.0f ? material.lumaThreshold : 0.02f;
                block.feather = material.lumaFeather;
                block.factor = material.emissiveFactor;
                block.blend = material.lumaBlend;

                if (polygon)
                {
                    block.polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
                }

                material.emissiveBlocks.push_back(block);
                changed = true;
            };

            if (ImGui::Button("Add colour block"))
            {
                appendBlock(false);
            }

            if (ImGui::IsItemHovered(ImGuiHoveredFlags_AllowWhenDisabled) && !canAdd)
            {
                ImGui::SetTooltip("Ten blocks is the most the game reads");
            }

            LogRect("material luma add colour");

            ImGui::SameLine();

            if (ImGui::Button("Add mask block"))
            {
                appendBlock(true);
            }

            LogRect("material luma add mask");
            ImGui::EndDisabled();
        }

    if (changed)
    {
        m_materialsChanged = true;
        TouchMaterial(m_materials.NameAt(size_t(m_selectedMaterial)));
    }

    ImGui::EndChild();

    // Drawn from the tab that owns the Base row, so the browser sits over the panel it was
    // opened from and closes back into it.
    DrawTextureBrowser();
}

namespace
{
std::string &MaterialSlotRef(EditorMaterialParams &params, EditorApp::EditorTextureSlot slot)
{
    switch (slot)
    {
    case EditorApp::EditorTextureSlot::Normals:
        return params.normalTexture;
    case EditorApp::EditorTextureSlot::Height:
        return params.heightTexture;
    case EditorApp::EditorTextureSlot::Emissive:
        return params.emissiveTexture;
    case EditorApp::EditorTextureSlot::Overlay:
        return params.overlayTexture;
    case EditorApp::EditorTextureSlot::Gloss:
        return params.glossTexture;
    case EditorApp::EditorTextureSlot::Subsurface:
        return params.textureSss;
    default:
        return params.baseTexture;
    }
}

std::string ActiveModDisplayName(const std::string &gamePath)
{
    if (gamePath.empty())
    {
        return "-";
    }

    const std::filesystem::path normalized = std::filesystem::path(gamePath).lexically_normal();
    std::string label = normalized.filename().string();

    if (label.empty())
    {
        label = normalized.parent_path().filename().string();
    }

    return label.empty() ? std::string("-") : label;
}

std::string BrowserTreeOf(const std::string &name)
{
    const size_t slash = name.find_last_of('/');
    return slash == std::string::npos ? std::string("textures") : name.substr(0, slash);
}

int32_t EnsureBrowserFolder(std::vector<EditorApp::TextureBrowserFolder> &folders,
                            std::unordered_map<std::string, int32_t> &indexByPath,
                            const std::string &path)
{
    const auto found = indexByPath.find(path);

    if (found != indexByPath.end())
    {
        return found->second;
    }

    const size_t slash = path.find_last_of('/');
    const int32_t parent = slash == std::string::npos
                               ? -1
                               : EnsureBrowserFolder(folders, indexByPath, path.substr(0, slash));

    EditorApp::TextureBrowserFolder folder;
    folder.path = path;
    folder.label = slash == std::string::npos ? path : path.substr(slash + 1);
    folder.parent = parent;

    const int32_t idx = int32_t(folders.size());
    folders.push_back(std::move(folder));
    indexByPath.emplace(path, idx);

    if (parent >= 0)
    {
        folders[size_t(parent)].children.push_back(idx);
    }

    return idx;
}

bool IsBrowserFolderAncestor(const std::string &parent, const std::string &child)
{
    return child.size() > parent.size() && child.compare(0, parent.size(), parent) == 0 &&
           child[parent.size()] == '/';
}

void SortBrowserFolders(std::vector<EditorApp::TextureBrowserFolder> &folders)
{
    for (EditorApp::TextureBrowserFolder &folder : folders)
    {
        std::sort(folder.children.begin(), folder.children.end(),
                  [&folders](int32_t a, int32_t b) {
                      return LowercaseName(folders[size_t(a)].label) <
                             LowercaseName(folders[size_t(b)].label);
                  });
    }
}

void DrawBrowserFolderNode(const std::vector<EditorApp::TextureBrowserFolder> &folders,
                           int32_t index, int32_t &activeFolder, char (&search)[64])
{
    const EditorApp::TextureBrowserFolder &folder = folders[size_t(index)];
    ImGuiTreeNodeFlags flags = ImGuiTreeNodeFlags_OpenOnArrow | ImGuiTreeNodeFlags_SpanAvailWidth;

    if (folder.parent < 0 ||
        (activeFolder >= 0 &&
         IsBrowserFolderAncestor(folder.path, folders[size_t(activeFolder)].path)))
    {
        flags |= ImGuiTreeNodeFlags_DefaultOpen;
    }

    if (activeFolder == index)
    {
        flags |= ImGuiTreeNodeFlags_Selected;
    }

    if (folder.children.empty())
    {
        flags |= ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen;
    }

    const bool open = ImGui::TreeNodeEx(folder.path.c_str(), flags, "%s", folder.label.c_str());

    if (ImGui::IsItemClicked())
    {
        activeFolder = index;
        search[0] = '\0';
    }

    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", folder.path.c_str());
    }

    if ((flags & ImGuiTreeNodeFlags_NoTreePushOnOpen) == 0 && open)
    {
        for (int32_t child : folder.children)
        {
            DrawBrowserFolderNode(folders, child, activeFolder, search);
        }

        ImGui::TreePop();
    }
}

void DrawBrowserFolderPane(const std::vector<EditorApp::TextureBrowserFolder> &folders,
                           float width, float height, int32_t &activeFolder, char (&search)[64])
{
    ImGui::BeginChild("##texture_folders", ImVec2(width, height), true);
    ImGui::TextDisabled("Folders");
    ImGui::Separator();

    if (ImGui::Selectable("All textures", activeFolder < 0))
    {
        activeFolder = -1;
        search[0] = '\0';
    }

    std::vector<int32_t> roots;

    for (size_t i = 0; i < folders.size(); i++)
    {
        if (folders[i].parent < 0)
        {
            roots.push_back(int32_t(i));
        }
    }

    std::sort(roots.begin(), roots.end(), [&folders](int32_t a, int32_t b) {
        return LowercaseName(folders[size_t(a)].label) < LowercaseName(folders[size_t(b)].label);
    });

    for (int32_t root : roots)
    {
        DrawBrowserFolderNode(folders, root, activeFolder, search);
    }

    ImGui::EndChild();
}

std::string EllipsizeTileLabel(const std::string &name, float maxWidth)
{
    std::string label = name;

    if (ImGui::CalcTextSize(label.c_str()).x <= maxWidth)
    {
        return label;
    }

    while (!label.empty() && ImGui::CalcTextSize((label + "...").c_str()).x > maxWidth)
    {
        label.pop_back();
    }

    return label + "...";
}

int32_t FindCatalogSelectionIndex(const std::vector<EditorApp::TextureBrowserItem> &catalog,
                                  const std::string &target)
{
    const std::string key = NormalizeAssetKey(target);

    if (key.empty() || key == "none")
    {
        return -1;
    }

    for (size_t i = 0; i < catalog.size(); i++)
    {
        if (NormalizeAssetKey(catalog[i].name) == key)
        {
            return int32_t(i);
        }
    }

    const std::string base = key.rfind("textures/", 0) == 0 ? key.substr(9) : key;

    for (size_t i = 0; i < catalog.size(); i++)
    {
        const std::string itemKey = NormalizeAssetKey(catalog[i].name);

        if (itemKey == base || itemKey == "textures/" + base)
        {
            return int32_t(i);
        }
    }

    return -1;
}

bool MatchesBrowserFilters(const std::vector<EditorApp::TextureBrowserFolder> &folders,
                           const EditorApp::TextureBrowserItem &item, int32_t activeFolder,
                           const std::string &filter)
{
    if (activeFolder >= 0 && size_t(activeFolder) < folders.size())
    {
        if (item.folderIndex < 0 || size_t(item.folderIndex) >= folders.size())
        {
            return false;
        }

        const std::string &selected = folders[size_t(activeFolder)].path;
        const std::string &candidate = folders[size_t(item.folderIndex)].path;

        if (candidate != selected && !IsBrowserFolderAncestor(selected, candidate))
        {
            return false;
        }
    }

    return filter.empty() || LowercaseName(item.name).find(filter) != std::string::npos;
}

struct BrowserTileInput
{
    int32_t itemIndex = -1;
    const std::string *name = nullptr;
    QrMaterial material = QR_NO_MATERIAL;
    bool failed = false;
    bool selected = false;
    bool logFirstRect = false;
};

void DrawTextureBrowserTile(const BrowserTileInput &tileInput, float imageSize,
                            int32_t &outSelection, int32_t &outAction,
                            const std::function<void(const char *)> &logRect)
{
    ImGui::PushID(tileInput.itemIndex);
    ImGui::BeginGroup();

    const ImVec2 tile = ImGui::GetCursorScreenPos();
    const ImVec2 tileMax(tile.x + imageSize, tile.y + imageSize);

    ImGui::InvisibleButton("##tile", ImVec2(imageSize, imageSize));

    if (ImGui::IsItemClicked())
    {
        outSelection = tileInput.itemIndex;

        if (ImGui::IsMouseDoubleClicked(ImGuiMouseButton_Left))
        {
            outAction = 1;
        }
    }

    if (ImGui::IsItemHovered() && tileInput.name != nullptr)
    {
        ImGui::SetTooltip("%s", tileInput.name->c_str());
    }

    if (tileInput.logFirstRect)
    {
        logRect("texbrowse first tile");
    }

    ImDrawList *drawList = ImGui::GetWindowDrawList();

    if (tileInput.material != QR_NO_MATERIAL)
    {
        drawList->AddImage(ImTextureRef(ImTextureID(uintptr_t(tileInput.material))), tile, tileMax);
    }
    else
    {
        drawList->AddRectFilled(tile, tileMax, IM_COL32(28, 30, 36, 255));
        drawList->AddText(ImVec2(tile.x + 8.0f, tile.y + 8.0f), IM_COL32(130, 134, 145, 255),
                          tileInput.failed ? "no preview" : "loading...");
    }

    if (tileInput.selected)
    {
        drawList->AddRect(tile, tileMax, IM_COL32(255, 180, 60, 255), 0.0f, 0, 2.5f);
    }
    else if (ImGui::IsItemHovered())
    {
        drawList->AddRect(tile, tileMax, IM_COL32(210, 215, 230, 255), 0.0f, 0, 1.0f);
    }

    const std::string label =
        EllipsizeTileLabel(tileInput.name ? *tileInput.name : std::string(), imageSize);
    ImGui::TextUnformatted(label.c_str());
    ImGui::EndGroup();
    ImGui::PopID();
}

} // namespace

void EditorApp::RebuildTextureBrowserCatalog()
{
    m_textureBrowserCatalog.clear();
    m_textureBrowserFolders.clear();
    m_textureBrowserCatalogBuilt = true;

    std::unordered_set<std::string> seen;

    for (size_t i = 0; i < m_scene.textures.size(); i++)
    {
        const EditorTexture &tex = m_scene.textures[i];

        if (tex.isExternal || tex.name.empty() || i >= m_textureMaterials.size() ||
            m_textureMaterials[i] == QR_NO_MATERIAL)
        {
            continue;
        }

        const std::string key = NormalizeAssetKey(tex.name);

        if (!seen.insert(key).second)
        {
            continue;
        }

        m_textureBrowserCatalog.push_back(
            TextureBrowserItem{ tex.name, "level", BrowserTreeOf(tex.name), -1 });
    }

    std::vector<EditorAssetCatalogEntry> assetEntries;
    m_assets.ListTextureAssets(assetEntries);

    for (const EditorAssetCatalogEntry &entry : assetEntries)
    {
        const std::string key = NormalizeAssetKey(entry.path);

        if (!seen.insert(key).second)
        {
            continue;
        }

        m_textureBrowserCatalog.push_back(
            TextureBrowserItem{ entry.path, entry.source, entry.tree, -1 });
    }

    std::unordered_map<std::string, int32_t> folderIndex;

    for (TextureBrowserItem &item : m_textureBrowserCatalog)
    {
        const std::string source = item.source.empty() ? std::string("game") : item.source;
        const std::string folderPath = item.tree.empty() ? source : source + "/" + item.tree;
        item.folderIndex = EnsureBrowserFolder(m_textureBrowserFolders, folderIndex, folderPath);
    }

    SortBrowserFolders(m_textureBrowserFolders);
}

void EditorApp::SelectTextureBrowserCatalogTarget(const std::string &target)
{
    if (!m_textureBrowserCatalogBuilt)
    {
        RebuildTextureBrowserCatalog();
    }
    m_textureBrowserSelection = FindCatalogSelectionIndex(m_textureBrowserCatalog, target);
    m_textureBrowserFolder =
        (m_textureBrowserSelection >= 0 &&
         size_t(m_textureBrowserSelection) < m_textureBrowserCatalog.size())
            ? m_textureBrowserCatalog[size_t(m_textureBrowserSelection)].folderIndex
            : -1;
    m_textureBrowserSearch[0] = '\0';
    m_textureBrowserFocus = true;
}

void EditorApp::OpenAuthoredDecalTextureBrowser()
{
    m_textureBrowserRequested = false;
    std::string target;
    if (m_textureBrowserTarget == TextureBrowserTarget::AuthoredDecalSelected)
    {
        const auto &decals = m_runtime.overlayState.authoredDecals;
        if (m_selectedAuthoredDecal < 0 || size_t(m_selectedAuthoredDecal) >= decals.size())
        {
            m_textureBrowserMaterial.clear();
            m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
            m_entityFx.textureBrowserSlotIndex = -1;
            return;
        }
        target = decals[size_t(m_selectedAuthoredDecal)].texture;
    }
    else
    {
        target = m_overlayPlaceTexture;
    }

    SelectTextureBrowserCatalogTarget(target);
    PrintMessage("texture browser: authored decal texture", this);
}

void EditorApp::OpenEntityFxTextureBrowser()
{
    m_textureBrowserRequested = false;
    std::string target;
    const int32_t slotIdx = m_entityFx.textureBrowserSlotIndex;
    if (m_textureBrowserTarget == TextureBrowserTarget::EntityFxGpuSlot)
    {
        if (m_entityFx.selectedBinding < 0 ||
            size_t(m_entityFx.selectedBinding) >= m_entityFx.bindings.size())
        {
            m_textureBrowserMaterial.clear();
            m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
            m_entityFx.textureBrowserSlotIndex = -1;
            return;
        }
        const auto &slots = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots;
        if (slotIdx < 0 || size_t(slotIdx) >= slots.size())
        {
            m_textureBrowserMaterial.clear();
            m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
            m_entityFx.textureBrowserSlotIndex = -1;
            return;
        }
        target = slots[size_t(slotIdx)].gpu.texture;
    }
    else
    {
        const auto &slots = m_entityFx.workingRecipe.slots;
        if (slotIdx < 0 || size_t(slotIdx) >= slots.size())
        {
            m_textureBrowserMaterial.clear();
            m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
            m_entityFx.textureBrowserSlotIndex = -1;
            return;
        }
        target = slots[size_t(slotIdx)].gpu.texture;
    }

    SelectTextureBrowserCatalogTarget(target);
    PrintMessage("texture browser: GPU particle texture", this);
}

void EditorApp::OpenTextureBrowserIfRequested()
{
    if (!m_textureBrowserRequested)
    {
        return;
    }
    if (m_textureBrowserTarget == TextureBrowserTarget::EntityFxGpuSlot ||
        m_textureBrowserTarget == TextureBrowserTarget::EntityFxRecipeGpuSlot)
    {
        OpenEntityFxTextureBrowser();
        return;
    }
    if (m_textureBrowserTarget != TextureBrowserTarget::MaterialSlot)
    {
        OpenAuthoredDecalTextureBrowser();
        return;
    }

    const int32_t targetIdx = !m_textureBrowserMaterial.empty()
                                  ? m_materials.IndexOf(m_textureBrowserMaterial)
                                  : m_selectedMaterial;

    if (targetIdx < 0)
    {
        m_textureBrowserRequested = false;
        return;
    }

    m_textureBrowserRequested = false;
    m_textureBrowserMaterial = m_materials.NameAt(size_t(targetIdx));

    EditorMaterialParams &curParams = m_materials.At(size_t(targetIdx));
    std::string target = MaterialSlotRef(curParams, m_textureBrowserSlot);
    if (target.empty() && m_textureBrowserSlot == EditorTextureSlot::Base)
    {
        target = m_textureBrowserMaterial;
    }

    SelectTextureBrowserCatalogTarget(target);
    PrintMessage(("texture browser: slot of '" + m_textureBrowserMaterial + "'").c_str(), this);
}

int32_t EditorApp::DrawTextureBrowserGrid(const std::vector<int32_t> &visible, float height)
{
    int32_t action = 0;

    if (!ImGui::BeginChild("##texture_list", ImVec2(0.0f, height), true))
    {
        ImGui::EndChild();
        return 0;
    }

    if (visible.empty())
    {
        ImGui::TextDisabled("no textures match");
        ImGui::EndChild();
        return 0;
    }

    const float scale = EditorGuiScale();
    const float imageSize = 128.0f * scale;
    const float tileGap = 10.0f * scale;
    const float rowStep =
        imageSize + ImGui::GetTextLineHeight() + 10.0f * scale + ImGui::GetStyle().ItemSpacing.y;
    const ImVec2 start = ImGui::GetCursorPos();
    const int32_t columns =
        std::max(1, int((ImGui::GetContentRegionAvail().x + tileGap) / (imageSize + tileGap)));
    const int32_t rowCount = (int32_t(visible.size()) + columns - 1) / columns;
    const int32_t firstRow = std::max(0, int32_t(ImGui::GetScrollY() / rowStep) - 1);
    const int32_t lastRow =
        std::min(rowCount, firstRow + int32_t(ImGui::GetWindowHeight() / rowStep) + 4);
    int32_t loadsThisFrame = 0;

    for (int32_t row = firstRow; row < lastRow; row++)
    {
        ImGui::SetCursorPos(ImVec2(start.x, start.y + float(row) * rowStep));

        for (int32_t col = 0; col < columns; col++)
        {
            const int32_t visibleIdx = row * columns + col;

            if (visibleIdx >= int32_t(visible.size()))
            {
                break;
            }

            if (col > 0)
            {
                ImGui::SameLine(0.0f, tileGap);
            }

            const int32_t itemIdx = visible[size_t(visibleIdx)];
            const TextureBrowserItem &item = m_textureBrowserCatalog[size_t(itemIdx)];
            int32_t texIdx = TextureIndexByName(item.name);

            if (texIdx < 0 && loadsThisFrame < 8 &&
                m_missingExternalTextures.count(NormalizeAssetKey(item.name)) == 0)
            {
                texIdx = ResolveOrLoadTexture(item.name);
                loadsThisFrame++;
            }

            const QrMaterial previewMat =
                (texIdx >= 0 && size_t(texIdx) < m_textureMaterials.size())
                    ? m_textureMaterials[size_t(texIdx)]
                    : QR_NO_MATERIAL;
            const bool failed =
                previewMat == QR_NO_MATERIAL &&
                m_missingExternalTextures.count(NormalizeAssetKey(item.name)) != 0;

            DrawTextureBrowserTile(
                BrowserTileInput{
                    itemIdx,
                    &item.name,
                    previewMat,
                    failed,
                    itemIdx == m_textureBrowserSelection,
                    visibleIdx == 0,
                },
                imageSize, m_textureBrowserSelection, action,
                [this](const char *name) { LogRect(name); });
        }
    }

    ImGui::SetCursorPos(ImVec2(start.x, start.y + float(rowCount) * rowStep));
    ImGui::Dummy(ImVec2(1.0f, 1.0f));
    ImGui::EndChild();
    return action;
}

void EditorApp::DrawTextureBrowser()
{
    OpenTextureBrowserIfRequested();

    if (m_textureBrowserMaterial.empty())
    {
        return;
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    const float margin = 12.0f * scale;
    const float topOffset = ImGui::GetFrameHeight() + margin;
    EditorGuiBackdrop(viewport->Size.x, viewport->Size.y, 0.58f);

    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + margin, viewport->Pos.y + topOffset),
                            ImGuiCond_Appearing);
    ImGui::SetNextWindowSize(
        ImVec2(viewport->Size.x * 0.72f, std::max(320.0f * scale, viewport->Size.y - topOffset - margin)),
        ImGuiCond_Appearing);

    if (m_textureBrowserFocus)
    {
        ImGui::SetNextWindowFocus();
    }

    bool open = true;
    int32_t action = 0;

    if (ImGui::Begin("Texture Browser", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::AlignTextToFramePadding();
        ImGui::TextColored(ImVec4(1.0f, 0.55f, 0.25f, 1.0f), "TEXTURE BROWSER");
        ImGui::SameLine();
        const std::string activeMod = ActiveModDisplayName(m_gamePath);
        ImGui::AlignTextToFramePadding();
        ImGui::TextDisabled("active mod: %s", activeMod.c_str());

        const float closeWidth = EditorGuiFitButtonWidth("Close", 72.0f);
        ImGui::SameLine(ImGui::GetWindowContentRegionMax().x - closeWidth);

        if (ImGui::Button("Close", ImVec2(closeWidth, 0.0f)))
        {
            action = 2;
        }

        ImGui::Separator();

        if (m_textureBrowserFocus)
        {
            ImGui::SetKeyboardFocusHere();
            m_textureBrowserFocus = false;
        }

        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##texture_filter", "filter textures by name...",
                                 m_textureBrowserSearch, IM_ARRAYSIZE(m_textureBrowserSearch));
        LogRect("texbrowse filter");

        const std::string filter = LowercaseName(m_textureBrowserSearch);
        std::vector<int32_t> visible;
        visible.reserve(m_textureBrowserCatalog.size());

        for (size_t i = 0; i < m_textureBrowserCatalog.size(); i++)
        {
            if (MatchesBrowserFilters(m_textureBrowserFolders, m_textureBrowserCatalog[i],
                                      m_textureBrowserFolder, filter))
            {
                visible.push_back(int32_t(i));
            }
        }

        if (m_textureBrowserFolder >= 0 &&
            size_t(m_textureBrowserFolder) < m_textureBrowserFolders.size())
        {
            ImGui::TextDisabled("%d of %d textures - %s", int(visible.size()),
                                int(m_textureBrowserCatalog.size()),
                                m_textureBrowserFolders[size_t(m_textureBrowserFolder)].path.c_str());
        }
        else
        {
            ImGui::TextDisabled("%d of %d textures", int(visible.size()),
                                int(m_textureBrowserCatalog.size()));
        }

        const float footerHeight =
            ImGui::GetFrameHeightWithSpacing() + ImGui::GetTextLineHeightWithSpacing() + 14.0f * scale;
        const float contentHeight = std::max(100.0f * scale, ImGui::GetContentRegionAvail().y - footerHeight);
        const float folderWidth = std::max(220.0f * scale, ImGui::GetContentRegionAvail().x * 0.30f);

        DrawBrowserFolderPane(m_textureBrowserFolders, folderWidth, contentHeight,
                              m_textureBrowserFolder, m_textureBrowserSearch);
        ImGui::SameLine();

        const int32_t gridAction = DrawTextureBrowserGrid(visible, contentHeight);

        if (gridAction != 0)
        {
            action = gridAction;
        }

        ImGui::Separator();

        const bool anySelected = m_textureBrowserSelection >= 0 &&
                                 size_t(m_textureBrowserSelection) < m_textureBrowserCatalog.size();

        if (anySelected)
        {
            ImGui::TextUnformatted(
                m_textureBrowserCatalog[size_t(m_textureBrowserSelection)].name.c_str());
        }
        else
        {
            ImGui::TextDisabled("no texture selected");
        }

        if (!anySelected)
        {
            ImGui::BeginDisabled();
        }

        if (ImGui::Button("Select", ImVec2(EditorGuiFitButtonWidth("Select", 96.0f), 0.0f)))
        {
            action = 1;
        }

        if (!anySelected)
        {
            ImGui::EndDisabled();
        }

        LogRect("texbrowse select");
        ImGui::SameLine();

        if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 96.0f), 0.0f)))
        {
            action = 2;
        }

        LogRect("texbrowse cancel");
    }

    ImGui::End();

    if (action == 0 && (!open || ImGui::IsKeyPressed(ImGuiKey_Escape, false)))
    {
        action = 2;
    }

    if (action == 0)
    {
        return;
    }

    if (action == 1)
    {
        ApplyTextureBrowserSelection();
    }

    m_textureBrowserMaterial.clear();
    m_textureBrowserSelection = -1;
    m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
    m_entityFx.textureBrowserSlotIndex = -1;
}

void EditorApp::AutoEnableMaterialSlot(EditorMaterialParams &params, EditorTextureSlot slot)
{
    if (slot == EditorTextureSlot::Emissive)
    {
        params.emissiveEnabled = true;
    }
    else if (slot == EditorTextureSlot::Gloss)
    {
        params.glossEnabled = true;
    }
    else if (slot == EditorTextureSlot::Subsurface)
    {
        params.sssEnabled = true;
        if (params.sssStrength <= 0.0f)
        {
            params.sssStrength = 1.0f;
        }
    }
    else if (slot == EditorTextureSlot::Height && params.parallaxScale <= 0.0f)
    {
        params.parallaxScale = 0.04f;
    }
}

void EditorApp::ApplyEntityFxTextureBrowserSelection(const std::string &chosen)
{
    ResolveOrLoadTexture(chosen);
    const int32_t slotIdx = m_entityFx.textureBrowserSlotIndex;
    if (m_textureBrowserTarget == TextureBrowserTarget::EntityFxGpuSlot &&
        m_entityFx.selectedBinding >= 0 &&
        size_t(m_entityFx.selectedBinding) < m_entityFx.bindings.size())
    {
        auto &slots = m_entityFx.bindings[size_t(m_entityFx.selectedBinding)].slots;
        if (slotIdx >= 0 && size_t(slotIdx) < slots.size())
        {
            slots[size_t(slotIdx)].gpu.texture = chosen;
            MarkEntityFxEdited(true);
            PrintMessage(("texture browser: entity FX GPU particle -> " + chosen).c_str(), this);
        }
        return;
    }
    if (m_textureBrowserTarget == TextureBrowserTarget::EntityFxRecipeGpuSlot &&
        slotIdx >= 0 && size_t(slotIdx) < m_entityFx.workingRecipe.slots.size())
    {
        m_entityFx.workingRecipe.slots[size_t(slotIdx)].gpu.texture = chosen;
        m_entityFx.recipeModified = true;
        PrintMessage(("texture browser: recipe GPU particle -> " + chosen).c_str(), this);
    }
}

void EditorApp::ApplyTextureBrowserSelection()
{
    if (m_textureBrowserSelection < 0 ||
        size_t(m_textureBrowserSelection) >= m_textureBrowserCatalog.size())
    {
        return;
    }
    const std::string &chosen = m_textureBrowserCatalog[size_t(m_textureBrowserSelection)].name;
    if (m_textureBrowserTarget == TextureBrowserTarget::EntityFxGpuSlot ||
        m_textureBrowserTarget == TextureBrowserTarget::EntityFxRecipeGpuSlot)
    {
        ApplyEntityFxTextureBrowserSelection(chosen);
        return;
    }
    if (m_textureBrowserTarget == TextureBrowserTarget::AuthoredDecalNew)
    {
        ResolveOrLoadTexture(chosen);
        m_overlayPlaceTexture = chosen;
        PrintMessage(("texture browser: placement decal -> " + chosen).c_str(), this);
        return;
    }
    if (m_textureBrowserTarget == TextureBrowserTarget::AuthoredDecalSelected)
    {
        ResolveOrLoadTexture(chosen);
        auto &decals = m_runtime.overlayState.authoredDecals;
        const std::vector<int32_t> fallback =
            (m_selectedAuthoredDecal >= 0) ? std::vector<int32_t>{ m_selectedAuthoredDecal }
                                           : std::vector<int32_t>{};
        const std::vector<int32_t> &indices =
            m_selectedAuthoredDecals.empty() ? fallback : m_selectedAuthoredDecals;
        bool edited = false;
        bool anyPromoted = false;
        for (int32_t idx : indices)
        {
            if (idx >= 0 && size_t(idx) < decals.size())
            {
                decals[size_t(idx)].texture = chosen;
                anyPromoted |= decals[size_t(idx)].promoteToTraced;
                edited = true;
            }
        }
        if (edited)
        {
            m_runtime.RebuildAuthoredDecalCache();
            MarkOverlaysEdited(anyPromoted);
            PrintMessage(("texture browser: authored decal -> " + chosen).c_str(), this);
        }
        return;
    }
    const int32_t materialIndex = m_materials.IndexOf(m_textureBrowserMaterial);
    if (materialIndex < 0)
    {
        return;
    }
    EditorMaterialParams &params = m_materials.At(size_t(materialIndex));
    MaterialSlotRef(params, m_textureBrowserSlot) = chosen;
    if (!chosen.empty())
    {
        AutoEnableMaterialSlot(params, m_textureBrowserSlot);
    }
    ResolveOrLoadTexture(chosen);
    m_materialsChanged = true;
    TouchMaterial(m_textureBrowserMaterial);
    PrintMessage(("texture browser: slot '" + m_textureBrowserMaterial + "' -> " + chosen).c_str(),
                 this);
}

namespace
{

void AppendAdapterBaseMaterialsCandidates(const std::filesystem::path &modPath,
                                          std::vector<std::filesystem::path> &candidates)
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (adapter == nullptr)
    {
        return;
    }
    for (const std::string &baseDir : adapter->extraBaseGameDirs)
    {
        candidates.push_back(modPath.parent_path() / baseDir / "qray.materials.yaml");
        candidates.push_back(modPath.parent_path().parent_path() / baseDir /
                             "qray.materials.yaml");
    }
}

std::string ResolveBaseMaterialsYamlPath(const std::string &activeMaterialsPath,
                                         const std::string &gamePath,
                                         const std::string &initialGamePath)
{
    const std::filesystem::path activeCanon =
        activeMaterialsPath.empty() ? std::filesystem::path{}
                                    : CanonicalOrLexicalPath(std::filesystem::path(activeMaterialsPath));

    std::vector<std::filesystem::path> candidates;

    if (!gamePath.empty())
    {
        const std::filesystem::path modPath = std::filesystem::path(gamePath).lexically_normal();
        candidates.push_back(modPath.parent_path() / "id1" / "qray.materials.yaml");
        candidates.push_back(modPath.parent_path().parent_path() / "id1" / "qray.materials.yaml");
        AppendAdapterBaseMaterialsCandidates(modPath, candidates);
    }

    if (!initialGamePath.empty())
    {
        candidates.push_back(std::filesystem::path(initialGamePath).lexically_normal() /
                             "qray.materials.yaml");
    }

    std::error_code ec;

    for (const std::filesystem::path &candidate : candidates)
    {
        if (!std::filesystem::is_regular_file(candidate, ec))
        {
            continue;
        }

        if (CanonicalOrLexicalPath(candidate) != activeCanon)
        {
            return candidate.string();
        }
    }

    return {};
}

} // namespace

void EditorApp::LoadMaterialsSession()
{
    std::string error;

    m_touchedMaterials.clear();
    m_sessionDirty = false;
    m_baseMaterialsDocument = EditorMaterialsDocument{};
    m_baseMaterialsPath =
        ResolveBaseMaterialsYamlPath(m_sessionPaths.materials, m_gamePath, m_initialGamePath);

    if (!m_baseMaterialsPath.empty())
    {
        std::string baseError;

        if (!m_baseMaterialsDocument.Load(m_baseMaterialsPath, baseError))
        {
            PrintMessage(("base materials: " + baseError).c_str(), this);
            m_baseMaterialsPath.clear();
            m_baseMaterialsDocument = EditorMaterialsDocument{};
        }
    }

    if (!m_materialsDocument.Load(m_sessionPaths.materials, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return;
    }

    size_t loaded = 0;
    size_t inherited = 0;
    m_runtime.ApplyMaterialsDocuments(m_materialsDocument,
                                      m_baseMaterialsPath.empty() ? nullptr : &m_baseMaterialsDocument,
                                      &loaded, &inherited, &m_assets);

    const std::string message = "session: " + m_sessionPaths.materials +
                                (m_materialsDocument.Exists() ? " read, " : " absent, new file on apply, ") +
                                std::to_string(loaded) + " entries" +
                                (inherited > 0 ? (" (+" + std::to_string(inherited) + " inherited from " +
                                                  m_baseMaterialsPath + ")")
                                               : std::string{});
    PrintMessage(message.c_str(), this);
}

namespace
{

struct SkyFloatBinding
{
    const char *name;
    float EditorRenderSettings::*field;
};

struct SkyBoolBinding
{
    const char *name;
    bool EditorRenderSettings::*field;
};

struct SkyIntBinding
{
    const char *name;
    int32_t EditorRenderSettings::*field;
};

struct SkyColorBinding
{
    const char *name;
    float (EditorRenderSettings::*field)[3];
};

constexpr SkyFloatBinding kSkyFloatBindings[] = {
    { "rt_sky", &EditorRenderSettings::skyScale },
    { "rt_sky_brightness", &EditorRenderSettings::skyBrightness },
    { "rt_sky_light_mult", &EditorRenderSettings::skyLightMultiplier },
    { "rt_sky_clouds_alpha", &EditorRenderSettings::cloudsAlpha },
    { "rt_sky_clouds_coverage", &EditorRenderSettings::cloudsCoverage },
    { "rt_sky_clouds_density", &EditorRenderSettings::cloudsDensity },
    { "rt_sky_clouds_speed", &EditorRenderSettings::cloudsSpeed },
    { "rt_sky_clouds_height", &EditorRenderSettings::cloudsHeight },
    { "rt_sky_clouds_thickness", &EditorRenderSettings::cloudsThickness },
    { "rt_sky_clouds_scale", &EditorRenderSettings::cloudsScale },
    { "rt_sky_clouds_detail", &EditorRenderSettings::cloudsDetail },
    { "rt_sky_clouds_type", &EditorRenderSettings::cloudsType },
    { "rt_sky_clouds_silver_lining", &EditorRenderSettings::cloudsSilverLining },
    { "rt_sky_clouds_softness", &EditorRenderSettings::cloudsSoftness },
    { "rt_sky_sun_size", &EditorRenderSettings::sunDiscSize },
    { "rt_sky_godrays_intensity", &EditorRenderSettings::godRaysIntensity },
    { "rt_sky_godrays_sky_threshold", &EditorRenderSettings::godRaysSkyThreshold },
    { "rt_sky_time", &EditorRenderSettings::timeOfDay },
    { "rt_sky_time_speed", &EditorRenderSettings::timeOfDaySpeed },
    { "rt_sky_latitude", &EditorRenderSettings::skyLatitude },
    { "rt_sky_azimuth", &EditorRenderSettings::skyAzimuth },
    { "rt_sky_atmosphere_density", &EditorRenderSettings::atmosphereDensity },
    { "rt_sky_mie", &EditorRenderSettings::atmosphereMie },
    { "rt_sky_ozone", &EditorRenderSettings::atmosphereOzone },
    { "rt_sky_stars_density", &EditorRenderSettings::starDensity },
    { "rt_sky_stars", &EditorRenderSettings::starIntensity },
    { "rt_sky_moon", &EditorRenderSettings::moonIntensity },
    { "rt_sky_moon_size", &EditorRenderSettings::moonSize },
    { "rt_sky_moon_phase", &EditorRenderSettings::moonPhase },
    { "rt_sky_cirrus_coverage", &EditorRenderSettings::cirrusCoverage },
    { "rt_sky_cirrus_density", &EditorRenderSettings::cirrusDensity },
    { "rt_sky_cirrus_height", &EditorRenderSettings::cirrusHeight },
    { "rt_sky_cirrus_speed", &EditorRenderSettings::cirrusSpeed },
    { "rt_sky_cosmic_intensity", &EditorRenderSettings::cosmicIntensity },
    { "rt_sky_cosmic_seed", &EditorRenderSettings::cosmicSeed },
    { "rt_sky_cosmic_scale", &EditorRenderSettings::cosmicScale },
    { "rt_sky_space_factor", &EditorRenderSettings::spaceFactor },
    { "rt_sky_planet_size", &EditorRenderSettings::planetSize },
    { "rt_sky_planet_pitch", &EditorRenderSettings::planetPitch },
    { "rt_sky_planet_yaw", &EditorRenderSettings::planetYaw },
    { "rt_sky_planet_ring_tilt", &EditorRenderSettings::planetRingTilt },
};

constexpr SkyBoolBinding kSkyBoolBindings[] = {
    { "rt_sky_nee", &EditorRenderSettings::skyNee },
    { "rt_sky_clouds", &EditorRenderSettings::clouds },
    { "rt_sky_godrays", &EditorRenderSettings::godRays },
    { "rt_sky_time_enable", &EditorRenderSettings::timeOfDayEnable },
    { "rt_sky_stars_enable", &EditorRenderSettings::starsEnabled },
    { "rt_sky_cirrus", &EditorRenderSettings::cirrusEnabled },
    { "rt_sky_planet", &EditorRenderSettings::planetEnabled },
    { "rt_sky_planet_rings", &EditorRenderSettings::planetRings },
};

constexpr SkyIntBinding kSkyIntBindings[] = {
    { "rt_sky_ambient_lod", &EditorRenderSettings::skyAmbientLod },
    { "rt_sky_clouds_quality", &EditorRenderSettings::cloudsQuality },
    { "rt_sky_cosmic_preset", &EditorRenderSettings::cosmicPreset },
    { "rt_sky_cosmic_style", &EditorRenderSettings::cosmicStyle },
    { "rt_sky_planet_type", &EditorRenderSettings::planetType },
};

constexpr SkyColorBinding kSkyColorBindings[] = {
    { "rt_sky_color", &EditorRenderSettings::skyColor },
    { "rt_sky_clouds_color", &EditorRenderSettings::cloudsColor },
    { "rt_sky_sun_color", &EditorRenderSettings::sunColor },
    { "rt_sky_moon_color", &EditorRenderSettings::moonColor },
    { "rt_sky_cosmic_color1", &EditorRenderSettings::cosmicColor1 },
    { "rt_sky_cosmic_color2", &EditorRenderSettings::cosmicColor2 },
};

void FormatSkyBoundText(const EditorRenderSettings &settings, const std::string &name,
                        std::string &text)
{
    for (const SkyColorBinding &binding : kSkyColorBindings)
    {
        if (name == binding.name)
        {
            text = FormatSkyText(settings.*(binding.field));
            return;
        }
    }

    for (const SkyBoolBinding &binding : kSkyBoolBindings)
    {
        if (name == binding.name)
        {
            text = FormatSkyText(settings.*(binding.field));
            return;
        }
    }

    for (const SkyIntBinding &binding : kSkyIntBindings)
    {
        if (name == binding.name)
        {
            text = FormatSkyText(settings.*(binding.field));
            return;
        }
    }

    for (const SkyFloatBinding &binding : kSkyFloatBindings)
    {
        if (name == binding.name)
        {
            text = FormatSkyText(settings.*(binding.field));
            return;
        }
    }
}

// One `sky:` key as the block states it, taken from the values the panel edits. A name the block
// does not carry leaves `text` alone, so the two lists cannot drift into writing a value to a key
// that means something else.
void SkyTextOf(const EditorRenderSettings &settings, const EditorSunState &sun,
               const std::string &name, std::string &text)
{
    if (name == "rt_physical_sky")
    {
        // The block carries the one sky type it can express: r_fastsky's colour sky has no key.
        text = FormatSkyText(settings.skyType == QR_SKY_TYPE_PROCEDURAL);
    }
    else if (name == "rt_physical_sun")
    {
        text = FormatSkyText(sun.enabled);
    }
    else if (name == "rt_sky_sun")
    {
        // The panel holds the radiance the light is uploaded with, the block the cvar multiplier.
        text = FormatSkyText(sun.radiance / kEditorSkySunRadiance);
    }
    else if (name == "rt_sky_sun_pitch")
    {
        text = FormatSkyText(sun.pitch);
    }
    else if (name == "rt_sky_sun_yaw")
    {
        text = FormatSkyText(sun.yaw);
    }
    else
    {
        FormatSkyBoundText(settings, name, text);
    }
}

// The live state as the block would read it, every key set. This is what a capture compares a
// key against, so an edit is recognised by the text the file would hold rather than by the float.
EditorLevelSky RenderedSky(const EditorRenderSettings &settings, const EditorSunState &sun)
{
    EditorLevelSky sky;

    for (int32_t i = 0; i < kEditorSkyKeyCount; i++)
    {
        SkyTextOf(settings, sun, kEditorSkyKeyNames[i], sky.values[i]);
        sky.set[i] = !sky.values[i].empty();
    }

    return sky;
}

} // namespace

EditorLevelFog EditorApp::LevelFog() const
{
    EditorLevelFog fog;

    for (int axis = 0; axis < 3; axis++)
    {
        fog.color[axis] = m_settings.fogColor[axis];
    }

    fog.density = std::max(0.0f, m_settings.fogDensity);
    fog.enabled = m_settings.fogEnabled && fog.density > 0.0f;
    return fog;
}

EditorLevelLight EditorApp::LevelLight(const EditorLight &light, bool isCustom) const
{
    EditorLevelLight level;

    for (int axis = 0; axis < 3; axis++)
    {
        level.origin[axis] = light.position[axis];
        level.offset[axis] = light.offset[axis];
        level.color[axis] = light.tint[axis];
        level.direction[axis] = light.direction[axis];
    }

    if (isCustom)
    {
        level.className = "custom";
    }
    else
    {
        level.className = (!light.className.empty() && LowercaseName(light.className) != "custom")
                              ? light.className
                              : std::string("light");
        level.entityName = light.entityName;
        level.dynamicEntity = light.dynamicEntity;
    }

    level.hasOffset = light.hasOffset;
    level.radius = light.radius / kEditorUnitsPerMeter;
    level.intensity = EditorLightPower(light);
    level.spot = light.spot;
    level.angleInner = light.angleInner;
    level.angleOuter = light.angleOuter;
    level.lightShafts = light.lightShafts;
    level.lightShaftsPower = light.lightShaftsPower;
    level.lightShaftsDistance = light.lightShaftsDistance;
    level.lightShaftsFalloff = light.lightShaftsFalloff;
    level.heatHaze = light.heatHaze;
    level.heatHazeStrength = light.heatHazeStrength;
    level.heatHazeRadius = light.heatHazeRadius;
    level.heatHazeHeight = light.heatHazeHeight;
    level.style = light.style;
    level.forceRasterize = light.forceRasterize;
    level.enabled = light.enabled;
    return level;
}

std::vector<EditorLevelLight> EditorApp::LevelLights() const
{
    std::vector<EditorLevelLight> lights;
    lights.reserve(m_scene.lights.size() + m_customLights.size());

    for (const EditorLight &light : m_scene.lights)
    {
        if (light.emitterUniqueID == 0)
        {
            lights.push_back(LevelLight(light, false));
        }
    }

    for (const EditorLight &light : m_customLights)
    {
        lights.push_back(LevelLight(light, true));
    }

    return lights;
}

bool EditorApp::ShouldWriteEmptyLightsBlock() const
{
    return m_levelDocument.ReadLevel(m_sessionPaths.level).hasLights ||
           !m_scene.bspLights.empty();
}

EditorLevelSky EditorApp::LevelSky() const
{
    EditorLevelSky sky;

    // The global scope is the config, so the file carries no block at all; the game's checkbox
    // reads the same way.
    if (m_skyGlobal)
    {
        return sky;
    }

    const EditorLevelSky live = RenderedSky(m_settings, m_sun);

    for (int32_t i = 0; i < kEditorSkyKeyCount; i++)
    {
        // A key nobody touched writes back the text the file already holds, which is what keeps a
        // load and save of the same level byte for byte - the panel's float would not survive the
        // trip through the console's own formatting.
        const bool edited = live.values[i] != m_skyRendered.values[i];
        const std::string &text = edited ? live.values[i] : m_skyLevel.values[i];

        // An edited key that says what the global scope says is not an override, so it goes back
        // to following the config - the comparison RT_SkySettings_CaptureScope makes.
        if (text.empty() || (edited && text == m_skyGlobals.values[i]))
        {
            continue;
        }

        sky.values[i] = text;
        sky.set[i] = true;
    }

    return sky;
}

void EditorApp::CaptureSky()
{
    if (m_skyGlobal)
    {
        // The global values are the baseline a level key is dropped against, so the panel's own
        // numbers become what a level has to differ from to be written.
        m_skyGlobals = RenderedSky(m_settings, m_sun);
    }
    else
    {
        m_skyLevel = LevelSky();
    }

    m_skyRendered = RenderedSky(m_settings, m_sun);
}

void EditorApp::SetSkyScope(bool global)
{
    if (global == m_skyGlobal)
    {
        return;
    }

    // The scope being left keeps whatever the panel holds before the other one is laid over it.
    CaptureSky();
    m_skyGlobal = global;

    if (global)
    {
        // Every key, because the global scope owns the whole block: the level's overrides do not
        // stand in for a config value the panel is editing.
        ApplyEditorSkyScope(m_skyGlobals, false, m_settings, m_sun);
    }
    else
    {
        // The panel already shows the global values, so only the level's own keys change.
        ApplyEditorSkyScope(m_skyLevel, true, m_settings, m_sun);
    }

    m_skyRendered = RenderedSky(m_settings, m_sun);

    const std::string message =
        std::string("sky: ") +
        (global ? std::string("global settings") : "level " + m_sessionPaths.level);
    PrintMessage(message.c_str(), this);
    Notify(message);
}

std::string EditorApp::LevelFingerprint() const
{
    return RenderEditorLevelSection(m_sessionPaths.level, LevelSky(), LevelFog(), LevelLights(),
                                    ShouldWriteEmptyLightsBlock(), m_levelEffects,
                                    ShouldWriteEmptyEffectsBlock()) +
           RenderEmitterLightsBlock(m_emitterLightOverrides) +
           RenderEditorLevelParticlesYaml(m_runtime.particleEmitters, m_runtime.vectorFields) +
           RenderEditorLevelEffectBindingsYaml(m_runtime.levelEffectBindings) +
           RenderEditorLocalLightVolumesYaml(m_localLightVolumes, ShouldWriteLocalVolumesBlock()) +
           RenderEditorLevelOverlaysYaml(m_runtime.overlayState) +
           RenderEditorLevelSurfacesYaml(m_runtime.surfaceState);
}

void EditorApp::LoadLightsSession()
{
    std::string error;

    if (!m_levelDocument.Load(m_sessionPaths.lights, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return;
    }

    // The values a level key is dropped against are the game's config, which the light editor
    // reads as its global set. The config is read by LoadGameConfigGlobals before the first level
    // section, so the panel's state already is that global set; a run that found no config falls
    // back to the defaults the panel holds, which are the engine's own cvar values.
    if (m_skyGlobals.Empty())
    {
        m_skyGlobals = RenderedSky(m_settings, m_sun);
    }

    const EditorLevelApplyResult applied =
        m_runtime.ApplyLevelDocument(m_levelDocument, m_sessionPaths.level);
    AdoptSkyScope(applied.read);

    if (applied.hasLights)
    {
        if (applied.replacedStandardLights)
        {
            m_selectedLight = -1;
            m_selectedLights.clear();
        }
        m_selectedCustomLight = -1;
        m_selectedCustomLights.clear();
    }

    m_selectedEffect = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_effectPlacing = false;
    FinishEffectGizmoDrag(false);
    m_selectedLocalVolume = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    FinishLocalVolumeGizmoDrag(false);
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    ClearOverlayModeTransientState();
    m_baselineOverlayState = m_runtime.overlayState;
    ClearSurfaceSelection();
    m_surfacesChanged = false;
    m_baselineSurfaceState = m_runtime.surfaceState;

    m_levelTouched = false;
    m_levelFingerprint = LevelFingerprint();

    // Emitters created for map FX markers exist only in the session until the level is saved,
    // so the level is marked changed and the Save button tells the user to write them.
    if (applied.generatedMarkerEffects > 0)
    {
        m_levelTouched = true;
        const std::string fxMsg = "effects: created " + std::to_string(applied.generatedMarkerEffects) +
                                  " FX emitter(s) for map sprite entities - save to use them in game";
        PrintMessage(fxMsg.c_str(), this);
        Notify(fxMsg);
    }

    const std::string message = "session: " + m_sessionPaths.lights +
                                (m_levelDocument.Exists() ? " read, " : " absent, new file on apply, ") +
                                std::to_string(m_scene.lights.size()) + " entity and " +
                                std::to_string(m_customLights.size()) + " custom lights, " +
                                std::to_string(m_levelEffects.size()) + " effects for " +
                                m_sessionPaths.level + ", sky scope " +
                                (m_skyGlobal ? "global" : "level");
    PrintMessage(message.c_str(), this);
}

bool EditorApp::ShouldWriteEmptyModelsBlock() const
{
    return m_runtime.hasSavedDecorations && m_runtime.decorations.empty();
}

std::string EditorApp::ModelsFingerprint() const
{
    return RenderEditorLevelModelsSection(m_sessionPaths.level, m_runtime.decorations,
                                          ShouldWriteEmptyModelsBlock());
}

void EditorApp::SyncNewDecorationMaterialsToBaseline()
{
    for (size_t i = 0; i < m_materials.Count(); i++)
    {
        const std::string &name = m_materials.NameAt(i);
        m_undoHistory.RegisterInitialMaterialIfAbsent(name, m_materials.At(i));
        if (m_baselineMaterials.IndexOf(name) < 0)
        {
            const int32_t baseIdx = m_baselineMaterials.Ensure(name);
            m_baselineMaterials.At(size_t(baseIdx)) = m_materials.At(i);
        }
    }
}

void EditorApp::MarkDecorationsEdited(bool rebuildNow)
{
    m_modelsTouched = true;
    m_sessionDirty = true;
    m_decorationsChanged = true;
    if (rebuildNow)
    {
        const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
        m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                                 &m_baseMaterialsDocument);
        SyncNewDecorationMaterialsToBaseline();
    }
}

void EditorApp::LoadModelsSession()
{
    std::string error;

    if (!m_modelsDocument.Load(m_sessionPaths.models, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return;
    }

    const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
    const EditorDecorationBuildContext decBuildCtx{
        m_instance,
        pal,
        &m_materialsDocument,
        &m_baseMaterialsDocument,
        [this](const char *msg) { PrintMessage(msg, this); },
    };
    m_runtime.ApplyDecorationsDocument(m_modelsDocument, m_sessionPaths.level, m_assets,
                                       decBuildCtx);
    m_selectedDecoration = -1;
    m_hoverDecoration = -1;
    m_decorPlacing = false;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_decorationsChanged = false;
    m_baselineDecorations = m_runtime.decorations;
    m_modelsTouched = false;
    m_modelsFingerprint = ModelsFingerprint();

    const std::string msg = "session: " + m_sessionPaths.models +
                            (m_modelsDocument.Exists() ? " read, " : " absent, new file on apply, ") +
                            std::to_string(m_runtime.decorations.size()) + " models for " +
                            m_sessionPaths.level;
    PrintMessage(msg.c_str(), this);
}

namespace
{

void TrimLeadingSpaceAndSetPrefix(std::string &name, std::string *outSetPrefix = nullptr)
{
    auto trimFront = [](std::string &s) {
        size_t first = 0;
        while (first < s.size() && (s[first] == ' ' || s[first] == '\t' || s[first] == '\r'))
        {
            first++;
        }
        if (first > 0)
        {
            s.erase(0, first);
        }
    };
    trimFront(name);
    for (const char *prefix : { "seta ", "seta\t", "set ", "set\t" })
    {
        const size_t len = std::strlen(prefix);
        if (name.compare(0, len, prefix) == 0)
        {
            if (outSetPrefix != nullptr)
            {
                *outSetPrefix = name.substr(0, len - 1) + " ";
            }
            name.erase(0, len);
            trimFront(name);
            break;
        }
    }
}

bool ParseConfigCvarLine(const std::string &line, std::string &name, std::string &value,
                         std::string *outSetPrefix = nullptr)
{
    if (outSetPrefix != nullptr)
    {
        outSetPrefix->clear();
    }
    const size_t open = line.find('"');

    if (open == std::string::npos || open == 0)
    {
        return false;
    }

    const size_t close = line.find('"', open + 1);

    if (close == std::string::npos)
    {
        return false;
    }

    name = line.substr(0, open);
    value = line.substr(open + 1, close - open - 1);

    while (!name.empty() && (name.back() == ' ' || name.back() == '\t' || name.back() == '\r'))
    {
        name.pop_back();
    }
    TrimLeadingSpaceAndSetPrefix(name, outSetPrefix);

    return !name.empty() && name[0] != '/' && name[0] != '#';
}

std::string FormatConfigFloat(float value)
{
    char buf[64];
    std::snprintf(buf, sizeof(buf), "%.6g", double(value));
    return buf;
}

using ConfigEntryList = std::vector<std::pair<std::string, std::string>>;

void CollectDtalConfigEntries(const EditorRenderSettings &s, ConfigEntryList &out)
{
    out.emplace_back("rt_pause_world", s.pauseWorld ? "1" : "0");
    out.emplace_back("rt_dtal_debug", std::to_string(s.dtalDebug));
    out.emplace_back("rt_dtal_proxy", s.dtalProxy ? "1" : "0");
    out.emplace_back("rt_dtal_clearance", FormatConfigFloat(s.dtalClearance));
    out.emplace_back("rt_dtal_minarea", FormatConfigFloat(s.dtalMinArea));
    out.emplace_back("rt_dtal_proxy_minarea", FormatConfigFloat(s.dtalProxyMinArea));
    out.emplace_back("rt_dtal_proxy_model_minarea", FormatConfigFloat(s.dtalProxyModelMinArea));
    out.emplace_back("rt_dtal_spacing", FormatConfigFloat(s.dtalSpacing));
    out.emplace_back("rt_dtal_model_minarea", FormatConfigFloat(s.dtalModelMinArea));
    out.emplace_back("rt_dtal_maxpolys", std::to_string(s.dtalMaxPolys));
    out.emplace_back("rt_dtal_groups", std::to_string(s.dtalGroups));
    out.emplace_back("rt_dtal_maxgroups", std::to_string(s.dtalMaxGroups));
    out.emplace_back("rt_level_light_maxpolys", std::to_string(s.levelLightMaxPolys));
    out.emplace_back("rt_dtal_model_maxpolys", std::to_string(s.dtalModelMaxPolys));
    out.emplace_back("rt_dtal_model_budget", std::to_string(s.dtalModelBudget));
}

void CollectRenderAndGlobalConfigEntries(const EditorRenderSettings &s, ConfigEntryList &out)
{
    struct FPair
    {
        const char *name;
        float value;
    };
    const FPair floats[] = {
        { "rt_gi_level", s.giLevel },
        { "rt_sky_sun_bounce_range", s.sunBounceRange },
        { "rt_sky_sun_bounce_scale", s.sunBounceScale },
        { "rt_restir", s.restir },
        { "rt_restir_candidates", s.restirCandidates },
        { "rt_antifirefly", s.antifirefly },
        { "rt_sensit_indir", s.sensitivityIndirect },
        { "rt_light_shafts_intensity", s.lightShaftsIntensity },
        { "rt_renderscale", s.renderScale },
        { "rt_denoiser", s.denoiser },
        { "rt_nee_samples", s.neeSamples },
        { "sensitivity", s.mouseSensitivity },
        { "rt_normalmap_stren", s.normalMapStrength },
        { "rt_filmgrain", s.filmGrainIntensity },
        { "rt_truelight", s.truelight },
        { "rt_brightness", s.brightness },
        { "rt_globallight_mult", s.globalLightMult },
        { "rt_emis_mapboost", s.emissionMapBoost },
        { "rt_emis_light_intensity", s.emissionLightIntensity },
        { "rt_tonemap_white", s.tonemapWhite },
        { "rt_tonemap_chroma", s.tonemapChroma },
        { "rt_tonemap_desat", s.tonemapDesat },
        { "rt_tonemap_max_log", s.tonemapMaxLog },
        { "rt_tonemap_min_log", s.tonemapMinLog },
        { "rt_exposure_bias", s.exposureBias },
        { "rt_hdr_peak_nits", s.hdrPeakNits },
        { "rt_hdr_paper_white", s.hdrPaperWhiteNits },
        { "rt_volume_scatter", s.volumeScatter },
        { "rt_volume_ambient", s.volumeAmbient },
        { "rt_volume_far", s.volumeFar },
    };
    for (const FPair &item : floats)
    {
        out.emplace_back(item.name, FormatConfigFloat(item.value));
    }
    out.emplace_back("rt_light_shafts", s.lightShafts ? "1" : "0");
    out.emplace_back("rt_emissive_nee", s.emissiveNee ? "1" : "0");
    out.emplace_back("rt_restir_adaptive", s.restirAdaptive ? "1" : "0");
    out.emplace_back("rt_light_shafts_resolution", std::to_string(s.lightShaftsResolution));
    out.emplace_back("rt_upscale_fsr31", std::to_string(s.upscaleFsr31));
    out.emplace_back("rt_upscale_fsr4", std::to_string(s.upscaleFsr4));
    out.emplace_back("rt_framegen", std::to_string(s.frameGenMode));
    out.emplace_back("rt_framegen_async", s.frameGenAsync ? "1" : "0");
    out.emplace_back("rt_sharpen", std::to_string(s.sharpenMode));
    out.emplace_back("rt_shadowrays", std::to_string(s.shadowRays));
    out.emplace_back("rt_model_lights", s.modelLights ? "1" : "0");
    out.emplace_back("rt_level_lights", s.levelLights ? "1" : "0");
    out.emplace_back("rt_tonemap", std::to_string(s.tonemapType));
    out.emplace_back("rt_auto_exposure", s.autoExposure ? "1" : "0");
    out.emplace_back("rt_hdr_mode", std::to_string(s.hdrDisplayMode));
    out.emplace_back("rt_volume_type", std::to_string(s.volumeType));
}

void CollectPostEffectConfigEntries(const EditorRenderSettings &s, ConfigEntryList &out)
{
    struct FPair
    {
        const char *name;
        float value;
    };
    const FPair floats[] = {
        { "rt_bloom_emis_mult", s.bloomEmissionMultiplier },
        { "rt_bloom_intensity", s.bloomIntensity },
        { "rt_bloom_threshold", s.bloomThreshold },
        { "rt_bloom_knee", s.bloomKnee },
        { "rt_bloom_scatter", s.bloomScatter },
        { "rt_bloom_radius", s.bloomRadius },
        { "rt_vignette", s.vignetteIntensity },
        { "rt_vignette_start", s.vignetteStart },
        { "rt_vignette_end", s.vignetteEnd },
        { "rt_vignette_roundness", s.vignetteRoundness },
        { "rt_filmgrain_size", s.filmGrainSize },
        { "rt_sharpen_strength", s.sharpenStrength },
        { "rt_local_exposure", s.localExposure },
        { "rt_chromatic_aberration", s.chromaticAberration },
        { "rt_distortion_heathaze", s.heatHazeScale },
        { "rt_distortion_shockwave", s.shockwaveScale },
        { "rt_distortion_vortex", s.vortexScale },
        { "rt_distortion_chromatic", s.distortionChromatic },
        { "rt_distortion_max_offset", s.distortionMaxOffset },
        { "rt_motionblur_intensity", s.motionBlurIntensity },
        { "rt_motionblur_camera_scale", s.motionBlurCameraScale },
        { "rt_motionblur_max_radius", s.motionBlurMaxRadius },
        { "rt_grade_temperature", s.gradeTemperature },
        { "rt_grade_tint", s.gradeTint },
        { "rt_grade_contrast", s.gradeContrast },
        { "rt_grade_contrast_pivot", s.gradeContrastPivot },
        { "rt_grade_saturation", s.gradeSaturation },
        { "rt_grade_vibrance", s.gradeVibrance },
    };
    for (const FPair &item : floats)
    {
        out.emplace_back(item.name, FormatConfigFloat(item.value));
    }
    const auto formatVec3 = [](const float v[3]) {
        return FormatConfigFloat(v[0]) + " " + FormatConfigFloat(v[1]) + " " +
               FormatConfigFloat(v[2]);
    };
    out.emplace_back("rt_bloom_quality", std::to_string(s.bloomQuality));
    out.emplace_back("rt_distortion", s.distortionEnabled ? "1" : "0");
    out.emplace_back("rt_motionblur", s.motionBlurEnabled ? "1" : "0");
    out.emplace_back("rt_motionblur_samples", std::to_string(s.motionBlurSamples));
    out.emplace_back("rt_motionblur_weapon", s.motionBlurWeapon ? "1" : "0");
    out.emplace_back("rt_color_grading", s.colorGradingEnabled ? "1" : "0");
    out.emplace_back("rt_grade_lift", formatVec3(s.gradeLift));
    out.emplace_back("rt_grade_gamma", formatVec3(s.gradeGamma));
    out.emplace_back("rt_grade_gain", formatVec3(s.gradeGain));
}

void CollectLiquidConfigEntries(const EditorRenderSettings &s, ConfigEntryList &out)
{
    const auto formatByteColor = [](const float c[3]) {
        const auto toByte = [](float v) {
            return std::clamp(static_cast<int32_t>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)),
                              0, 255);
        };
        return std::to_string(toByte(c[0])) + " " + std::to_string(toByte(c[1])) + " " +
               std::to_string(toByte(c[2]));
    };

    out.emplace_back("rt_water_color", formatByteColor(s.waterColor));
    out.emplace_back("rt_water_acidcolor", formatByteColor(s.acidColor));

    const std::pair<const char *, float> floats[] = {
        { "rt_water_speed", s.waterSpeed },
        { "rt_water_normstren", s.waterNormalStrength },
        { "rt_water_normsharp", s.waterNormalSharpness },
        { "rt_water_scale", s.waterScale },
        { "rt_underwater_murk", s.underwaterMurkIntensity },
        { "rt_underwater_murk_density", s.underwaterMurkDensity },
        { "rt_underwater_murk_softness", s.underwaterMurkSoftness },
        { "rt_underwater_blur", s.underwaterBlurStrength },
        { "rt_underwater_particles", s.underwaterParticleIntensity },
        { "rt_underwater_particles_density", s.underwaterParticleDensity },
        { "rt_caustics_intensity", s.causticsIntensity },
        { "rt_caustics_reflected", s.causticsReflectedIntensity },
        { "rt_caustics_scale", s.causticsScale },
        { "rt_caustics_dispersion", s.causticsDispersion },
        { "rt_caustics_max_distance", s.causticsMaxDistance },
        { "rt_waterdrops_intensity", s.waterDropsIntensity },
        { "rt_waterdrops_duration", s.waterDropsDuration },
        { "rt_waterdrops_density", s.waterDropsDensity },
    };
    for (const auto &item : floats)
    {
        out.emplace_back(item.first, FormatConfigFloat(item.second));
    }
    out.emplace_back("rt_underwater", s.underwaterEnabled ? "1" : "0");
    out.emplace_back("rt_caustics", s.causticsEnabled ? "1" : "0");
    out.emplace_back("rt_waterdrops", s.waterDropsEnabled ? "1" : "0");
}

ConfigEntryList CollectSystemConfigEntries(const EditorRenderSettings &s,
                                           const EditorSunState &sun, bool includeSky)
{
    ConfigEntryList out;
    CollectDtalConfigEntries(s, out);
    CollectRenderAndGlobalConfigEntries(s, out);
    CollectPostEffectConfigEntries(s, out);
    CollectLiquidConfigEntries(s, out);
    if (includeSky)
    {
        const EditorLevelSky sky = RenderedSky(s, sun);
        for (int32_t i = 0; i < kEditorSkyKeyCount; i++)
        {
            if (!sky.values[i].empty())
            {
                out.emplace_back(kEditorSkyKeyNames[i], sky.values[i]);
            }
        }
    }
    return out;
}

std::string MergeConfigCvarText(const std::string &existing, const ConfigEntryList &entries)
{
    std::unordered_map<std::string, size_t> indexByName;
    for (size_t i = 0; i < entries.size(); ++i)
    {
        indexByName[entries[i].first] = i;
    }
    std::vector<bool> written(entries.size(), false);
    std::string result;
    result.reserve(existing.size() + entries.size() * 32u);

    size_t offset = 0;
    std::string name;
    std::string value;
    std::string setPrefix;
    while (offset < existing.size())
    {
        const size_t end = existing.find('\n', offset);
        const bool hasNl = end != std::string::npos;
        const size_t lineEnd = hasNl ? end : existing.size();
        std::string line = existing.substr(offset, lineEnd - offset);
        if (!line.empty() && line.back() == '\r')
        {
            line.pop_back();
        }
        offset = hasNl ? (end + 1u) : existing.size();

        if (ParseConfigCvarLine(line, name, value, &setPrefix))
        {
            const auto it = indexByName.find(name);
            if (it != indexByName.end())
            {
                result += setPrefix + name + " \"" + entries[it->second].second + "\"\n";
                written[it->second] = true;
                continue;
            }
        }
        result += line;
        result += '\n';
    }

    for (size_t i = 0; i < entries.size(); ++i)
    {
        if (!written[i])
        {
            result += entries[i].first + " \"" + entries[i].second + "\"\n";
        }
    }
    return result;
}

} // namespace

void EditorApp::LoadGameConfigGlobals()
{
    if (m_gameConfigApplied)
    {
        return;
    }

    std::vector<uint8_t> file;
    bool loadedAny = m_assets.ReadFile("config.cfg", file);
    if (!loadedAny)
    {
        if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter(); adapter != nullptr)
        {
            for (const std::string &cfg : adapter->extraModConfigFiles)
            {
                if (m_assets.ReadFile(cfg, file))
                {
                    loadedAny = true;
                    break;
                }
            }
        }
    }

    int applied = 0;
    if (loadedAny)
    {
        const std::string text(file.begin(), file.end());
        applied += m_runtime.ApplyConfigText(text);
    }

    const std::string diskCfgPath = ResolveSystemConfigPath();
    if (!diskCfgPath.empty())
    {
        std::ifstream diskFile(diskCfgPath, std::ios::binary);
        if (diskFile)
        {
            const std::string diskText((std::istreambuf_iterator<char>(diskFile)),
                                       std::istreambuf_iterator<char>());
            if (!diskText.empty())
            {
                loadedAny = true;
                applied += m_runtime.ApplyConfigText(diskText);
            }
        }
    }

    if (!loadedAny)
    {
        PrintMessage("config: no config.cfg found, the panel starts from the engine's own cvar "
                     "values rather than from the game's global set",
                     this);
        return;
    }

    m_gameConfigApplied = true;

    if (m_settings.skyBrightness <= 0.001f)
    {
        m_settings.skyBrightness = 1.0f;
    }

    char message[128];
    std::snprintf(message, sizeof(message), "config: %d global values applied", applied);
    PrintMessage(message, this);
}

void EditorApp::AdoptSkyScope(const EditorLevelDocument::ReadResult &read)
{
    // A level that carries a `sky:` block opens in level scope, the way the game's editor leaves
    // its checkbox off for it; one without a block has nothing to override and opens global.
    m_skyGlobal = !read.hasSky;
    m_skyLevel = read.hasSky ? read.sky : EditorLevelSky{};

    // The level's keys go over the panel as it stands, which is the global baseline a key the
    // block does not carry falls back to.
    ApplyEditorSkyScope(m_skyLevel, true, m_settings, m_sun);
    m_skyRendered = RenderedSky(m_settings, m_sun);
}

bool EditorApp::IsMaterialInActiveMod(const std::string &name) const
{
    return m_materialsDocument.HasMaterial(name) ||
           std::find(m_touchedMaterials.begin(), m_touchedMaterials.end(), name) !=
               m_touchedMaterials.end();
}

bool EditorApp::IsMaterialFromBaseMod(const std::string &name) const
{
    return !IsMaterialInActiveMod(name) && m_baseMaterialsDocument.HasMaterial(name);
}

namespace
{

std::string ModelCatalogPrefixForLookup(const std::string &lowerPath)
{
    if (const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
        adapter != nullptr && adapter->resolveModelMaterialPrefix != nullptr)
    {
        std::string prefix;
        if (adapter->resolveModelMaterialPrefix(lowerPath, prefix))
        {
            return prefix;
        }
    }
    return {};
}

bool HasTouchedMaterialWithPrefix(const std::vector<std::string> &touched,
                                  const std::string &prefixLower)
{
    for (const std::string &name : touched)
    {
        const std::string lower = LowercaseName(name);
        if (lower.compare(0, prefixLower.size(), prefixLower) == 0)
        {
            return true;
        }
    }
    return false;
}

} // namespace

bool EditorApp::IsPreviewPresetInActiveMod(int32_t skinIndex) const
{
    if (!m_previewModel.hasMultiSections || skinIndex < 0 ||
        size_t(skinIndex) >= m_previewModel.skinPresets.size())
    {
        return false;
    }
    for (const auto &kv : m_previewModel.skinPresets[size_t(skinIndex)].surfaceMaterials)
    {
        if (!kv.second.empty() && IsMaterialInActiveMod(kv.second))
        {
            return true;
        }
    }
    return false;
}

bool EditorApp::IsPreviewPresetFromBaseMod(int32_t skinIndex) const
{
    if (IsPreviewPresetInActiveMod(skinIndex) || !m_previewModel.hasMultiSections || skinIndex < 0 ||
        size_t(skinIndex) >= m_previewModel.skinPresets.size())
    {
        return false;
    }
    for (const auto &kv : m_previewModel.skinPresets[size_t(skinIndex)].surfaceMaterials)
    {
        if (!kv.second.empty() && IsMaterialFromBaseMod(kv.second))
        {
            return true;
        }
    }
    return false;
}

bool EditorApp::IsModelCatalogEntryInActiveMod(const EditorAssetCatalogEntry &entry) const
{
    const std::string lower = LowercaseName(entry.path);
    const std::string prefix = ModelCatalogPrefixForLookup(lower);
    if (prefix.empty())
    {
        return IsMaterialInActiveMod(lower + ":frame0");
    }

    if (m_previewModelLoaded && LowercaseName(m_previewModelPath) == lower)
    {
        for (size_t i = 0; i < m_previewModel.skinPresets.size(); i++)
        {
            if (IsPreviewPresetInActiveMod(int32_t(i)))
            {
                return true;
            }
        }
        for (const EditorTexture &tex : m_previewModel.surfaceTextures)
        {
            if (IsMaterialInActiveMod(tex.name))
            {
                return true;
            }
        }
    }

    return m_materialsDocument.HasMaterialWithPrefix(prefix) ||
           HasTouchedMaterialWithPrefix(m_touchedMaterials, prefix);
}

bool EditorApp::IsModelCatalogEntryFromBaseMod(const EditorAssetCatalogEntry &entry) const
{
    if (IsModelCatalogEntryInActiveMod(entry))
    {
        return false;
    }

    const std::string lower = LowercaseName(entry.path);
    const std::string prefix = ModelCatalogPrefixForLookup(lower);
    if (prefix.empty())
    {
        return IsMaterialFromBaseMod(lower + ":frame0");
    }

    if (m_previewModelLoaded && LowercaseName(m_previewModelPath) == lower)
    {
        for (size_t i = 0; i < m_previewModel.skinPresets.size(); i++)
        {
            if (IsPreviewPresetFromBaseMod(int32_t(i)))
            {
                return true;
            }
        }
        for (const EditorTexture &tex : m_previewModel.surfaceTextures)
        {
            if (IsMaterialFromBaseMod(tex.name))
            {
                return true;
            }
        }
    }

    return m_baseMaterialsDocument.HasMaterialWithPrefix(prefix);
}

std::string EditorApp::FormatMaterialListLabel(const std::string &name) const
{
    std::string label = name;
    if (IsMaterialInActiveMod(name))
    {
        label += "  *";
    }
    else if (IsMaterialFromBaseMod(name))
    {
        label += "  [base]";
    }

    const int32_t idx = m_materials.IndexOf(name);
    if (idx >= 0 && !m_materials.At(size_t(idx)).enabled)
    {
        label += "  [off]";
    }
    return label;
}

void EditorApp::TouchMaterial(const std::string &name)
{
    if (std::find(m_touchedMaterials.begin(), m_touchedMaterials.end(), name) == m_touchedMaterials.end())
    {
        m_touchedMaterials.push_back(name);
        PrintMessage(("session: touched " + name).c_str(), this);
    }

    m_sessionDirty = true;
}

bool EditorApp::SaveMaterialsSession()
{
    std::vector<EditorMaterialEntry> entries;
    entries.reserve(m_touchedMaterials.size());

    for (const std::string &name : m_touchedMaterials)
    {
        const int32_t index = m_materials.IndexOf(name);
        if (index >= 0)
        {
            const EditorMaterialParams sceneDefaults =
                m_runtime.DefaultMaterialParamsFor(name, &m_assets);
            const EditorMaterialParams &params = m_materials.At(size_t(index));
            EditorMaterialEntry entry;
            entry.name = name;
            entry.params = params;
            entry.clearDefaultEmissive =
                !sceneDefaults.emissiveTexture.empty() && params.emissiveTexture.empty();
            entry.clearDefaultEmissiveEnabled =
                sceneDefaults.emissiveEnabled && !params.emissiveEnabled;
            entry.clearDefaultNormals =
                !sceneDefaults.normalTexture.empty() && params.normalTexture.empty();
            entry.clearDefaultHeight =
                !sceneDefaults.heightTexture.empty() && params.heightTexture.empty();
            entry.clearDefaultGloss =
                !sceneDefaults.glossTexture.empty() && params.glossTexture.empty();
            entry.clearDefaultGlossEnabled =
                sceneDefaults.glossEnabled && !params.glossEnabled;
            entry.clearDefaultMirror = sceneDefaults.mirror && !params.mirror;
            entries.push_back(std::move(entry));
        }
    }

    const std::string merged = m_materialsDocument.WriteMerged(entries);
    const bool hadFile = m_materialsDocument.Exists();
    std::string error;

    // The previous generation is kept beside the target, as the game keeps one on every save,
    // so a merge that dropped a line can be undone by copying the backup back.
    if (hadFile && !CopyEditorFile(m_sessionPaths.materials, m_sessionPaths.materialsBackup, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    if (!WriteEditorFile(m_sessionPaths.materials, merged, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    m_touchedMaterials.clear();

    std::string reloadError;
    if (!m_materialsDocument.Load(m_sessionPaths.materials, reloadError))
    {
        PrintMessage(("session: " + reloadError).c_str(), this);
    }

    PrintMessage(("session: saved " + m_sessionPaths.materials).c_str(), this);
    Notify("saved " + m_sessionPaths.materials);
    return true;
}

bool EditorApp::SaveLevelLightsSession()
{
    std::string merged = m_levelDocument.WriteMerged(
        m_sessionPaths.level, LevelSky(), LevelFog(), LevelLights(), ShouldWriteEmptyLightsBlock(),
        m_levelEffects, ShouldWriteEmptyEffectsBlock());
    MaybeAppendEmitterLightsYaml(merged, m_emitterLightOverrides, m_baselineEmitterOverrides);
    MergeEditorLevelParticlesYaml(merged, m_sessionPaths.level,
                                  m_runtime.particleEmitters, m_runtime.vectorFields);
    MergeEditorLevelEffectBindingsYaml(merged, m_sessionPaths.level,
                                       m_runtime.levelEffectBindings);
    MergeEditorLocalLightVolumesYaml(merged, m_sessionPaths.level,
                                     m_localLightVolumes, ShouldWriteLocalVolumesBlock());
    MergeEditorLevelOverlaysYaml(merged, m_sessionPaths.level, m_runtime.overlayState);
    MergeEditorLevelSurfacesYaml(merged, m_sessionPaths.level, m_runtime.surfaceState);

    std::string error;
    if (m_levelDocument.Exists() &&
        !CopyEditorFile(m_sessionPaths.lights, m_sessionPaths.lightsBackup, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    if (!WriteEditorFile(m_sessionPaths.lights, merged, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    // The document the next merge starts from has to be the file that was just written, so the
    // other levels' sections and the keys the editor cannot express stay byte for byte.
    std::string reloadError;
    if (!m_levelDocument.Load(m_sessionPaths.lights, reloadError))
    {
        PrintMessage(("session: " + reloadError).c_str(), this);
    }

    // The scope the write leaves behind is the one the file now shows, which is the state the
    // game's editor finds when it reopens: RT_SkySettings_CommitSession drops the level's own
    // set on a global save, so switching back to the level has nothing left to resurrect.
    const EditorLevelDocument::ReadResult savedLevel =
        m_levelDocument.ReadLevel(m_sessionPaths.level);
    AdoptSkyScope(savedLevel);
    m_runtime.hasSavedEffects = savedLevel.hasEffects;
    std::vector<EditorLocalLightVolume> savedLocalVols;
    bool hasSavedLocalBlock = false;
    ReadEditorLocalLightVolumesYaml(m_levelDocument.Text(), m_sessionPaths.level,
                                    savedLocalVols, hasSavedLocalBlock);
    m_runtime.hasSavedLocalVolumes = hasSavedLocalBlock;
    EditorOverlayLevelState savedOverlays;
    bool hasSavedOverlays = false;
    ReadEditorLevelOverlaysYaml(m_levelDocument.Text(), m_sessionPaths.level, savedOverlays,
                                hasSavedOverlays);
    m_runtime.hasSavedOverlays = hasSavedOverlays;
    m_baselineOverlayState = m_runtime.overlayState;
    EditorSurfaceLevelState savedSurfaces;
    bool hasSavedSurfaces = false;
    ReadEditorLevelSurfacesYaml(m_levelDocument.Text(), m_sessionPaths.level, savedSurfaces,
                                hasSavedSurfaces);
    m_runtime.hasSavedSurfaces = hasSavedSurfaces;
    m_baselineSurfaceState = m_runtime.surfaceState;

    m_levelTouched = false;
    // The session now matches the file: the text it was written from is the baseline the next
    // edit is told apart from.
    CaptureSky();
    m_baselineParticleEmitters = m_runtime.particleEmitters;
    m_baselineVectorFields = m_runtime.vectorFields;
    m_levelFingerprint = LevelFingerprint();
    RefreshMapCatalogSavedFlags();

    PrintMessage(
        ("session: level " + m_sessionPaths.level + " written to " + m_sessionPaths.lights).c_str(),
        this);
    Notify("saved " + m_sessionPaths.lights);
    return true;
}

bool EditorApp::SaveModelsSession()
{
    const std::string merged = m_modelsDocument.WriteMerged(
        m_sessionPaths.level, m_runtime.decorations, ShouldWriteEmptyModelsBlock());

    std::string error;
    if (m_modelsDocument.Exists() &&
        !CopyEditorFile(m_sessionPaths.models, m_sessionPaths.modelsBackup, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    if (!WriteEditorFile(m_sessionPaths.models, merged, error))
    {
        PrintMessage(("session: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    std::string reloadError;
    if (!m_modelsDocument.Load(m_sessionPaths.models, reloadError))
    {
        PrintMessage(("session: " + reloadError).c_str(), this);
    }

    const EditorDecorationsDocument::ReadResult savedModels =
        m_modelsDocument.ReadLevel(m_sessionPaths.level);
    m_runtime.hasSavedDecorations = savedModels.hasModels;
    m_modelsTouched = false;
    m_baselineDecorations = m_runtime.decorations;
    m_modelsFingerprint = ModelsFingerprint();
    RefreshMapCatalogSavedFlags();

    PrintMessage(
        ("session: models " + m_sessionPaths.level + " written to " + m_sessionPaths.models)
            .c_str(),
        this);
    Notify("saved " + m_sessionPaths.models);
    return true;
}

bool EditorApp::HasUnsavedSystemSettings() const
{
    return m_settings != m_baselineSettings || (m_skyGlobal && m_sun != m_baselineSun);
}

std::string EditorApp::ResolveSystemConfigPath() const
{
    if (!m_gamePath.empty())
    {
        return (std::filesystem::path(m_gamePath) / "config.cfg").string();
    }
    if (!m_sessionPaths.materials.empty())
    {
        const std::filesystem::path parent =
            std::filesystem::path(m_sessionPaths.materials).parent_path();
        if (!parent.empty())
        {
            return (parent / "config.cfg").string();
        }
    }
    return "config.cfg";
}

bool EditorApp::SaveSystemConfigSession()
{
    const std::string cfgPath = ResolveSystemConfigPath();
    std::string existing;
    bool hadFile = false;
    {
        std::ifstream inFile(cfgPath, std::ios::binary);
        if (inFile)
        {
            hadFile = true;
            existing.assign((std::istreambuf_iterator<char>(inFile)),
                            std::istreambuf_iterator<char>());
        }
    }

    const ConfigEntryList entries =
        CollectSystemConfigEntries(m_settings, m_sun, m_skyGlobal);
    const std::string merged = MergeConfigCvarText(existing, entries);
    std::string error;
    if (hadFile && !CopyEditorFile(cfgPath, cfgPath + ".bak", error))
    {
        PrintMessage(("config: " + error).c_str(), this);
        Notify(error);
        return false;
    }
    if (!WriteEditorFile(cfgPath, merged, error))
    {
        PrintMessage(("config: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    PrintMessage(("config: saved " + cfgPath).c_str(), this);
    Notify("saved " + cfgPath);
    return true;
}

bool EditorApp::SaveModifiedSessionFiles(bool writeMaterials, bool levelChanged,
                                         bool modelsChanged, bool systemChanged,
                                         bool dismemberChanged, bool effectsChanged)
{
    if (writeMaterials && !SaveMaterialsSession())
    {
        return false;
    }
    if (levelChanged && !SaveLevelLightsSession())
    {
        return false;
    }
    if (modelsChanged && !SaveModelsSession())
    {
        return false;
    }
    if (systemChanged && !SaveSystemConfigSession())
    {
        return false;
    }
    if (dismemberChanged && !SaveDismemberSession())
    {
        return false;
    }
    if (effectsChanged && !SaveEffectsSession())
    {
        return false;
    }
    return true;
}

bool EditorApp::ApplySession()
{
    // Rendering the section rather than trusting the latch also settles an edit that was taken
    // back: nothing differs from the file, so nothing is written for it.
    const bool levelChanged = LevelFingerprint() != m_levelFingerprint;
    const bool modelsChanged = ModelsFingerprint() != m_modelsFingerprint;
    const bool systemChanged = HasUnsavedSystemSettings();
    const bool dismemberChanged = HasUnsavedDismemberChanges();
    const bool effectsChanged =
        HasUnsavedEffectsChanges() || m_effectsTouched ||
        RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings) !=
            m_effectsFingerprint;
    const bool anyChanged =
        !m_touchedMaterials.empty() || levelChanged || modelsChanged || systemChanged ||
        dismemberChanged || effectsChanged;

    if (!anyChanged)
    {
        PrintMessage("session: apply with nothing touched", this);
        Notify("nothing to save: no material, level, models, dismember, or entity effect was edited");
        return false;
    }

    // The game's apply writes the whole merged session, so a target that does not exist yet is
    // created by the first save when materials or level changes are written.
    const bool writeMaterials =
        !m_touchedMaterials.empty() ||
        (!m_materialsDocument.Exists() && (levelChanged || systemChanged));

    if (!SaveModifiedSessionFiles(writeMaterials, levelChanged, modelsChanged, systemChanged,
                                  dismemberChanged, effectsChanged))
    {
        return false;
    }
    if (effectsChanged && !SaveEffectsSession())
    {
        return false;
    }

    m_sessionDirty = false;
    return true;
}

void EditorApp::DiscardSession()
{
    m_customLights.clear();
    m_levelEffects.clear();
    m_runtime.hasSavedEffects = false;
    m_localLightVolumes.clear();
    m_runtime.hasSavedLocalVolumes = false;
    m_selectedCustomLight = -1;
    m_selectedCustomLights.clear();
    m_selectedLight = -1;
    m_selectedLights.clear();
    m_selectedParticleEmitter = -1;
    m_selectedVectorField = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;
    m_selectedEffect = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_effectPlacing = false;
    FinishEffectGizmoDrag(false);
    FinishParticleGizmoDrag(false);
    m_selectedLocalVolume = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    FinishLocalVolumeGizmoDrag(false);
    m_selectedDecoration = -1;
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_hoverOverlay = -1;
    m_hoverAuthoredDecal = -1;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;
    m_decorPlacing = false;
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    m_runtime.ClearOverlayRuntimeState();
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    ClearOverlayModeTransientState();
    m_runtime.ClearSurfaceRuntimeState();
    ClearSurfaceSelection();
    m_surfacesChanged = false;
    m_baselineSurfaceState = EditorSurfaceLevelState{};
    if (m_sceneLoaded)
    {
        EnsureBspLightsExtracted();
        m_scene.lights = m_scene.bspLights;
    }
    m_settings = m_baselineSettings;
    m_sun = m_baselineSun;
    if (!m_skyGlobals.Empty())
    {
        ApplyEditorSkyScope(m_skyGlobals, false, m_settings, m_sun);
    }
    LoadMaterialsSession();
    LoadDismemberSession();
    LoadModelsSession();
    LoadEffectsSession();
    m_entityFx.selectedSlot = -1;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    LoadLightsSession();
    LoadEffectsSession();
    if (m_sceneLoaded)
    {
        RestoreSceneLightsAfterSessionReload();
    }
    ApplyBaselineCapture();
    m_materialsChanged = true;
    m_sessionDirty = false;
    PrintMessage("session: changes discarded", this);
    Notify("changes discarded");
}

namespace
{

// Removes one file the session wrote. A file that is already gone is the state a reset asks for,
// so only a removal that fails while the file is still there is an error.
bool RemoveSessionFile(const std::string &path, std::string &failed)
{
    if (path.empty() || std::remove(path.c_str()) == 0)
    {
        return true;
    }

    std::ifstream probe(path, std::ios::binary);

    if (!probe.good())
    {
        return true;
    }

    failed = path;
    return false;
}

}

void EditorApp::ResetSession()
{
    // QRE_ResetAll with the standalone's file set: a session writes the materials file and the
    // lights file and keeps one backup of each, and there is no editor file in flight. A removal
    // that fails aborts the whole reset before anything is reloaded, which is the order the game
    // uses so a half-removed session never looks reset.
    std::string failed;

    for (const std::string &path : { m_sessionPaths.materials, m_sessionPaths.lights,
                                     m_sessionPaths.dismember, m_sessionPaths.models,
                                     m_sessionPaths.effects, m_sessionPaths.materialsBackup,
                                     m_sessionPaths.lightsBackup, m_sessionPaths.dismemberBackup,
                                     m_sessionPaths.modelsBackup, m_sessionPaths.effectsBackup })
    {
        if (!RemoveSessionFile(path, failed))
        {
            const std::string message = "session: cannot remove " + failed + "; reset failed";

            PrintMessage(message.c_str(), this);
            Notify("cannot remove " + failed);
            return;
        }
    }

    // The panel goes back to the values a first run would have given it. The materials load
    // themselves from the absent target, and the level-owned state is cleared here because an
    // absent level section deliberately leaves the panel's own values alone: without this the fog,
    // the sun and every `sky:` key would keep what the removed file had put there. A default
    // constructed state is exactly the defaults, since nothing but a session load or the panel
    // itself ever writes these.
    m_settings = EditorRenderSettings{};
    m_sun = EditorSunState{};
    m_runtime.ApplySceneRenderDefaults();
    m_skyGlobals = EditorLevelSky{};
    m_runtime.celestialClockSeconds = 0.0;
    m_emitterLightOverrides.clear();
    m_customLights.clear();
    m_levelEffects.clear();
    m_runtime.hasSavedEffects = false;
    m_localLightVolumes.clear();
    m_runtime.hasSavedLocalVolumes = false;
    m_runtime.decorations.clear();
    m_runtime.hasSavedDecorations = false;
    m_selectedCustomLight = -1;
    m_selectedLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    m_selectedParticleEmitter = -1;
    m_selectedVectorField = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;
    m_selectedEffect = -1;
    m_hoverEffect = -1;
    m_hoverEffectGizmoAxis = -1;
    m_effectPlacing = false;
    FinishEffectGizmoDrag(false);
    FinishParticleGizmoDrag(false);
    m_selectedLocalVolume = -1;
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    FinishLocalVolumeGizmoDrag(false);
    m_selectedDecoration = -1;
    m_hoverDecoration = -1;
    m_hoverDecorGizmoPart = EditorGizmoPart::None;
    m_hoverDecorGizmoAxis = -1;
    m_hoverOverlay = -1;
    m_hoverAuthoredDecal = -1;
    m_hoverOverlayGizmoPart = EditorGizmoPart::None;
    m_hoverOverlayGizmoAxis = -1;
    m_decorPlacing = false;
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    m_runtime.ClearOverlayRuntimeState();
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    ClearOverlayModeTransientState();
    m_runtime.ClearSurfaceRuntimeState();
    ClearSurfaceSelection();
    m_surfacesChanged = false;
    m_baselineSurfaceState = EditorSurfaceLevelState{};
    if (m_sceneLoaded)
    {
        EnsureBspLightsExtracted();
        m_scene.lights = m_scene.bspLights;
    }
    else
    {
        m_scene.lights.clear();
    }

    LoadMaterialsSession();
    LoadDismemberSession();
    LoadModelsSession();
    LoadEffectsSession();
    m_entityFx.selectedSlot = -1;
    m_entityFx.previewDocDirty = true;
    m_entityFx.mapDocDirty = true;
    m_entityFx.catalogDirty = true;
    LoadLightsSession();
    LoadEffectsSession();
    if (m_sceneLoaded)
    {
        RestoreSceneLightsAfterSessionReload();
    }
    ApplyBaselineCapture();
    m_materialsChanged = true;
    m_sessionDirty = false;
    m_undoResetPending = true;

    const std::string message = "session: reset, removed " + m_sessionPaths.materials + ", " +
                                m_sessionPaths.lights + ", " + m_sessionPaths.dismember + ", " +
                                m_sessionPaths.models + " and " + m_sessionPaths.effects;

    PrintMessage(message.c_str(), this);
    Notify("session reset, defaults restored");
}

namespace
{
const char *PendingActionDescription(EditorApp::PendingSessionAction action)
{
    switch (action)
    {
    case EditorApp::PendingSessionAction::CloseScene:
        return "closing the level";
    case EditorApp::PendingSessionAction::ReloadScene:
        return "reloading the level";
    case EditorApp::PendingSessionAction::OpenScene:
        return "opening another level";
    case EditorApp::PendingSessionAction::OpenMod:
        return "switching the mod";
    case EditorApp::PendingSessionAction::UnloadMod:
        return "unloading the mod";
    case EditorApp::PendingSessionAction::PlayLevel:
        return "launching the level in game";
    default:
        return "exiting";
    }
}
} // namespace

void EditorApp::RequestSessionAction(PendingSessionAction action, const std::string &path,
                                     bool flag)
{
    if (action == PendingSessionAction::None)
    {
        return;
    }

    m_pendingAction = action;
    m_pendingActionPath = path;
    m_pendingActionFlag = flag;

    if (m_sceneLoaded && m_touchedMaterials.empty() && LevelFingerprint() == m_levelFingerprint &&
        ModelsFingerprint() == m_modelsFingerprint && !HasUnsavedSystemSettings() &&
        !HasUnsavedDismemberChanges())
    {
        m_levelTouched = false;
        m_modelsTouched = false;
        m_sessionDirty = false;
    }

    if (!HasUnsavedEditorChanges())
    {
        ExecutePendingSessionAction();
        return;
    }

    SetCursorMode(true);
    m_sessionPrompt = 1;
    m_loggedPromptLayout = false;
    PrintMessage("session: action requested with unsaved changes", this);
}

void EditorApp::ExecutePendingSessionAction()
{
    const PendingSessionAction action = m_pendingAction;
    const std::string path = m_pendingActionPath;
    const bool flag = m_pendingActionFlag;
    m_pendingAction = PendingSessionAction::None;
    m_pendingActionPath.clear();
    m_pendingActionFlag = false;

    if (action == PendingSessionAction::Exit)
    {
        m_running = false;
        return;
    }

    m_deferredAction = action;
    m_deferredActionPath = path;
    m_deferredActionFlag = flag;
}

void EditorApp::ProcessDeferredSessionAction()
{
    if (m_deferredAction == PendingSessionAction::None)
    {
        return;
    }

    const PendingSessionAction action = m_deferredAction;
    const std::string path = m_deferredActionPath;
    const bool flag = m_deferredActionFlag;
    m_deferredAction = PendingSessionAction::None;
    m_deferredActionPath.clear();
    m_deferredActionFlag = false;

    switch (action)
    {
    case PendingSessionAction::CloseScene:
        CloseSceneNow();
        break;
    case PendingSessionAction::ReloadScene:
        ReloadSceneNow();
        break;
    case PendingSessionAction::OpenScene:
        OpenSceneNow(path);
        break;
    case PendingSessionAction::OpenMod:
        OpenModNow(path, flag);
        break;
    case PendingSessionAction::UnloadMod:
        UnloadModNow();
        break;
    case PendingSessionAction::PlayLevel:
        PlayLevelNow();
        break;
    default:
        break;
    }

    m_lastFrameTime = std::chrono::steady_clock::now();
    m_fpsCounter.Reset();
}

namespace
{

std::string ToAbsoluteNormalizedPath(const std::string &path)
{
    if (path.empty())
    {
        return {};
    }
    std::error_code ec;
    std::filesystem::path p(path);
    if (p.is_relative())
    {
        p = std::filesystem::absolute(p, ec);
    }
    return p.lexically_normal().string();
}

bool IsPlayableExecutableFile(const std::filesystem::path &path)
{
    std::error_code ec;
    if (!std::filesystem::is_regular_file(path, ec))
    {
        return false;
    }
#if !defined(_WIN32)
    return access(path.c_str(), X_OK) == 0;
#else
    return true;
#endif
}

std::string FindDefaultVkQuakeExecutable(const EditorPlayLevelRequest &request)
{
    if (!request.gameExecutable.empty())
    {
        return IsPlayableExecutableFile(request.gameExecutable) ? request.gameExecutable
                                                              : std::string();
    }
    if (const char *envExe = std::getenv("QRAY_GAME_EXE");
        envExe != nullptr && envExe[0] != '\0' && IsPlayableExecutableFile(envExe))
    {
        return envExe;
    }

    std::vector<std::filesystem::path> dirs;
    if (!request.executableDir.empty())
    {
        const std::filesystem::path exeDir(request.executableDir);
        dirs = { exeDir, exeDir.parent_path(), exeDir.parent_path().parent_path() };
    }
#if defined(_WIN32)
    static constexpr const char *kNames[] = { "vkquake.exe", "quakespasm-rt.exe" };
#else
    static constexpr const char *kNames[] = { "vkquake", "quakespasm-rt" };
#endif
    for (const std::filesystem::path &dir : dirs)
    {
        if (dir.empty())
        {
            continue;
        }
        for (const char *name : kNames)
        {
            const std::filesystem::path cand = dir / name;
            if (IsPlayableExecutableFile(cand))
            {
                return cand.string();
            }
        }
    }
    return {};
}

bool BuildDefaultPlayLevelCommand(const EditorPlayLevelRequest &request,
                                  EditorLaunchCommand &outCommand, std::string &outError)
{
    const std::string exe = FindDefaultVkQuakeExecutable(request);
    if (exe.empty())
    {
        outError = "game executable not found (pass --game-exe or set QRAY_GAME_EXE)";
        return false;
    }

    outCommand.executable = exe;
    outCommand.workingDirectory = std::filesystem::path(exe).parent_path().string();
    if (!request.gameDir.empty())
    {
        std::filesystem::path gdir(request.gameDir);
        if (gdir.filename().empty())
        {
            gdir = gdir.parent_path();
        }
        const std::string leaf = gdir.filename().string();
        const std::string parent = gdir.parent_path().string();
        if (!parent.empty())
        {
            outCommand.arguments.emplace_back("-basedir");
            outCommand.arguments.push_back(parent);
        }
        if (!leaf.empty() && LowercaseName(leaf) != "id1")
        {
            outCommand.arguments.emplace_back("-game");
            outCommand.arguments.push_back(leaf);
        }
    }
    outCommand.arguments.emplace_back("+map");
    outCommand.arguments.push_back(request.levelName);
    return true;
}

std::string FormatLaunchLogLine(const EditorLaunchCommand &cmd)
{
    std::string line = "play level: launching " + cmd.executable;
    for (const std::string &arg : cmd.arguments)
    {
        line += ' ';
        line += arg;
    }
    return line;
}

std::string DefaultEditorWindowTitle()
{
    return "QuakeRay Editor " QR_SDK_VERSION;
}

std::string PausedEditorWindowTitle(const std::string &level)
{
    std::string title = DefaultEditorWindowTitle() + " - Paused";
    if (!level.empty())
    {
        title += " (Playing " + level + ")";
    }
    return title;
}

std::string PausedOverlayMessage(const std::string &level)
{
    std::string msg = "Game is running";
    if (!level.empty())
    {
        msg += " (" + level + ")";
    }
    msg += " - QuakeRay Editor paused\n"
           "GPU and VRAM released (0% GPU / 0 MB VRAM)\n"
           "Close the game to resume automatically (Ctrl+Shift+R to force resume)";
    return msg;
}

} // namespace

bool EditorApp::CanPlayCurrentLevel() const
{
    return m_sceneLoaded && !m_sessionPaths.level.empty();
}

void EditorApp::RequestPlayLevel()
{
    if (!CanPlayCurrentLevel() || m_playProcess.IsActive() || m_rendererSuspended)
    {
        return;
    }
    m_deferredAction = PendingSessionAction::PlayLevel;
    m_deferredActionPath.clear();
    m_deferredActionFlag = false;
}

void EditorApp::SuspendRendererForPlay()
{
    if (m_rendererSuspended)
    {
        return;
    }

    CancelActiveViewportDrags();
    ShutdownAiTextureGeneratorDialog();
    CancelActiveEditorAiWorker();
    FlushDeferredDestroyMaterials();
    m_screenshotRequested = false;

    m_previewMaterialBakes.Destroy(m_instance);
    m_runtime.ReleaseGpuResources(m_instance);
    m_ui.ReleaseGpuResources();

    if (m_material != QR_NO_MATERIAL && m_instance != nullptr)
    {
        qrDestroyMaterial(m_instance, m_material);
        m_material = QR_NO_MATERIAL;
    }

    if (m_instance != nullptr)
    {
        qrDestroyInstance(m_instance);
        m_instance = nullptr;
    }

    m_rendererSuspended = true;
    m_window.SetTitle(PausedEditorWindowTitle(m_sessionPaths.level).c_str());
    m_window.SetPausedOverlay(PausedOverlayMessage(m_sessionPaths.level).c_str());
    PrintMessage("play level: renderer suspended (GPU & VRAM released)", this);
}

bool EditorApp::ResumeRendererFromPlay()
{
    if (!m_rendererSuspended)
    {
        return true;
    }

    m_window.SetPausedOverlay(nullptr);
    m_window.SetTitle(DefaultEditorWindowTitle().c_str());

    if (!CreateRenderer() || !CreateMaterial())
    {
        m_running = false;
        return false;
    }

    std::string uiError;
    if (!m_ui.RecreateGpuResources(m_instance, uiError))
    {
        PrintMessage(("play level: ui restore failed: " + uiError).c_str(), this);
        EditorShowError(&m_window, "QuakeRay Editor", uiError.c_str());
        m_running = false;
        return false;
    }

    if (m_sceneLoaded)
    {
        auto logFn = [this](const char *msg) { PrintMessage(msg, this); };
        if (!m_runtime.RecreatePoolAndSkyMaterials(m_instance, m_assets, logFn) ||
            !UploadStaticGeometry() || !UploadWorldClusters())
        {
            const std::string err = "failed to restore scene GPU resources after game exit";
            PrintMessage(("play level: " + err).c_str(), this);
            EditorShowError(&m_window, "QuakeRay Editor", err.c_str());
            m_running = false;
            return false;
        }
    }

    m_rendererSuspended = false;
    std::fill(std::begin(m_keys), std::end(m_keys), false);
    m_hasFocus = m_window.HasFocus();
    EditorEvent focusEvent = {};
    focusEvent.type = EditorEventType::Focus;
    focusEvent.down = m_hasFocus;
    m_ui.HandleEvent(focusEvent);
    m_lastFrameTime = std::chrono::steady_clock::now();
    PrintMessage("play level: renderer restored", this);
    return true;
}

bool EditorApp::TryResumeRendererAfterPlay()
{
    if (!m_rendererSuspended)
    {
        return true;
    }

    uint32_t width = 0;
    uint32_t height = 0;
    m_window.GetClientSize(width, height);
    if (width == 0 || height == 0)
    {
        return false;
    }

    return ResumeRendererFromPlay();
}

bool EditorApp::PreparePlayLevelLaunch(EditorProcessLaunch &outLaunch, std::string &outLogLine,
                                       std::string &outError) const
{
    EditorPlayLevelRequest req;
    req.executableDir = EditorExecutableDirectory();
    req.gameExecutable = ToAbsoluteNormalizedPath(m_gameExecutableOverride);
    req.gameDir = ToAbsoluteNormalizedPath(m_gamePath);
    req.scenePath = ToAbsoluteNormalizedPath(m_scenePath);
    req.levelName = m_sessionPaths.level;
    req.shaderFolder = ToAbsoluteNormalizedPath(m_shaderFolder);
    req.blueNoisePath = ToAbsoluteNormalizedPath(m_blueNoisePath);
    req.waterNormalPath = ToAbsoluteNormalizedPath(m_waterNormalPath);
    req.materialsPath = ToAbsoluteNormalizedPath(m_sessionPaths.materials);
    req.lightsPath = ToAbsoluteNormalizedPath(m_sessionPaths.lights);
    req.modelsPath = ToAbsoluteNormalizedPath(m_sessionPaths.models);
    req.effectsPath = ToAbsoluteNormalizedPath(m_sessionPaths.effects);
    req.configPath = ToAbsoluteNormalizedPath(ResolveSystemConfigPath());
    req.multiplayer = m_multiplayerMode;

    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    EditorLaunchCommand cmd;
    const bool hasCustomBuilder = (adapter != nullptr && adapter->buildPlayLevelCommand != nullptr);
    const bool built = hasCustomBuilder ? adapter->buildPlayLevelCommand(req, cmd, outError)
                                        : BuildDefaultPlayLevelCommand(req, cmd, outError);
    if (!built)
    {
        return false;
    }
    if (!IsPlayableExecutableFile(cmd.executable))
    {
        outError = "game executable not found or not executable: " + cmd.executable;
        return false;
    }

    outLogLine = FormatLaunchLogLine(cmd);
    outLaunch = {};
    outLaunch.executable = std::move(cmd.executable);
    outLaunch.workingDirectory = std::move(cmd.workingDirectory);
    outLaunch.arguments = std::move(cmd.arguments);
    outLaunch.envOverrides = std::move(cmd.envOverrides);
    return true;
}

bool EditorApp::PlayLevelNow()
{
    if (!CanPlayCurrentLevel() || m_playProcess.IsActive() || m_rendererSuspended)
    {
        return false;
    }

    if (m_touchedMaterials.empty() && LevelFingerprint() == m_levelFingerprint &&
        ModelsFingerprint() == m_modelsFingerprint && !HasUnsavedSystemSettings() &&
        !HasUnsavedDismemberChanges() && !HasUnsavedEffectsChanges())
    {
        m_levelTouched = false;
        m_modelsTouched = false;
        m_sessionDirty = false;
    }

    if (HasUnsavedEditorChanges() && !SaveSessionToDisk())
    {
        return false;
    }

    EditorProcessLaunch procLaunch;
    std::string logLine;
    std::string error;
    if (!PreparePlayLevelLaunch(procLaunch, logLine, error))
    {
        PrintMessage(("play level: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    m_window.SetMouseCapture(false);
    SetCursorMode(true);
    SuspendRendererForPlay();

    if (!EditorSpawnProcess(procLaunch, m_playProcess, error))
    {
        TryResumeRendererAfterPlay();
        PrintMessage(("play level: " + error).c_str(), this);
        Notify(error);
        return false;
    }

    PrintMessage(logLine.c_str(), this);
    Notify("launching " + m_sessionPaths.level + " in game");
    return true;
}

bool EditorApp::PollPlayProcess()
{
    if (!m_playProcess.IsActive())
    {
        return false;
    }

    int exitCode = 0;
    if (EditorIsProcessRunning(m_playProcess, &exitCode))
    {
        return true;
    }

    PrintMessage(("play level: game exited (code " + std::to_string(exitCode) + ")").c_str(),
                 this);
    Notify(exitCode == 0 ? "returned from game"
                         : ("game exited with code " + std::to_string(exitCode)));
    std::fill(std::begin(m_keys), std::end(m_keys), false);
    m_hasFocus = m_window.HasFocus();
    EditorEvent focusEvent = {};
    focusEvent.type = EditorEventType::Focus;
    focusEvent.down = m_hasFocus;
    m_ui.HandleEvent(focusEvent);
    return false;
}

void EditorApp::RequestExit()
{
    RequestSessionAction(PendingSessionAction::Exit);
}

void EditorApp::LatchSessionFingerprints()
{
    // The latch runs the comparison only until the level is first edited: after that the flag is
    // the answer, and a save or a discard is what clears it.
    if (!m_levelTouched && LevelFingerprint() != m_levelFingerprint)
    {
        m_levelTouched = true;
        m_sessionDirty = true;
        PrintMessage(("session: level " + m_sessionPaths.level + " touched").c_str(), this);
    }
    if (!m_modelsTouched && ModelsFingerprint() != m_modelsFingerprint)
    {
        m_modelsTouched = true;
        m_sessionDirty = true;
        PrintMessage(("session: models " + m_sessionPaths.level + " touched").c_str(), this);
    }
}

std::string EditorApp::FormatSessionBarState() const
{
    std::string state = m_sessionDirty ? "unsaved" : "clean";
    if (!m_touchedMaterials.empty())
    {
        state += ", " + std::to_string(m_touchedMaterials.size()) + " touched";
    }
    if (m_levelTouched)
    {
        state += ", level " + m_sessionPaths.level;
    }
    if (m_modelsTouched)
    {
        state += ", models " + m_sessionPaths.level;
    }
    return state;
}

void EditorApp::DrawSessionBar()
{
    LatchSessionFingerprints();

    const std::string state = FormatSessionBarState();

    // Only the file name fits the bar; the full path is in the log line the session prints and in
    // the save toast.
    const size_t slash = m_sessionPaths.materials.find_last_of("\\/");
    const char *target = slash == std::string::npos ? m_sessionPaths.materials.c_str()
                                                    : m_sessionPaths.materials.c_str() + slash + 1;

    ImGui::Text("Session %s  Target %s", state.c_str(), target);

    const float width = (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x * 2.0f) / 3.0f;

    // Button rects are logged like the tab rects, so a scripted session can click Apply without
    // guessing where the bar landed.
    std::string buttonRects;

    auto noteRect = [&buttonRects](const char *name) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        buttonRects += " " + std::string(name) + " " + std::to_string(int(min.x)) + "," +
                       std::to_string(int(min.y)) + " " + std::to_string(int(max.x)) + "," +
                       std::to_string(int(max.y));
    };

    ImGui::BeginDisabled(!m_sessionDirty);

    if (ImGui::Button("Apply", ImVec2(width, 0.0f)))
    {
        SaveSessionToDisk();
    }

    noteRect("Apply");

    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Write the touched materials into the session file\n"
                          "and this level's fog and lights into its level file.\n"
                          "Every other line of both files is kept as it was.");
    }

    ImGui::SameLine();

    if (ImGui::Button("Cancel", ImVec2(width, 0.0f)))
    {
        CancelSessionChanges();
    }

    noteRect("Cancel");

    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Reload the materials, the fog and the lights from the session files.");
    }

    ImGui::EndDisabled();

    ImGui::SameLine();

    if (ImGui::Button("Exit", ImVec2(width, 0.0f)))
    {
        RequestExit();
    }

    noteRect("Exit");

    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Close the editor, asking about unsaved changes first.");
    }

    const uint64_t buttonLayout = std::hash<std::string>{}(buttonRects) | 1u;

    if (m_loggedSessionLayout != buttonLayout)
    {
        m_loggedSessionLayout = buttonLayout;
        PrintMessage(("panel session:" + buttonRects).c_str(), this);
    }
}

namespace
{
int32_t DrawSessionPromptButtons(std::string &buttonRects)
{
    const auto noteRect = [&buttonRects](const char *label) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        buttonRects += std::string(" ") + label + " " + std::to_string(int(min.x)) + "," +
                       std::to_string(int(min.y)) + " " + std::to_string(int(max.x)) + "," +
                       std::to_string(int(max.y));
    };

    int32_t answer = 0;
    const float scale = EditorGuiScale();
    const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);
    const float buttonWidth =
        (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

    if (ImGui::Button("Yes", ImVec2(buttonWidth, btnH)))
    {
        answer = 1;
    }

    noteRect("Yes");
    ImGui::SameLine();

    if (ImGui::Button("No", ImVec2(buttonWidth, btnH)))
    {
        answer = 2;
    }

    noteRect("No");
    return answer;
}
} // namespace

void EditorApp::DrawSessionPromptDirtyFiles()
{
    if (!m_touchedMaterials.empty())
    {
        ImGui::TextWrapped("%s", m_sessionPaths.materials.c_str());
    }
    if (m_levelTouched || LevelFingerprint() != m_levelFingerprint)
    {
        ImGui::TextWrapped("%s", m_sessionPaths.lights.c_str());
    }
    if (m_modelsTouched || ModelsFingerprint() != m_modelsFingerprint)
    {
        ImGui::TextWrapped("%s", m_sessionPaths.models.c_str());
    }
    if (m_effectsTouched ||
        RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings) != m_effectsFingerprint)
    {
        ImGui::TextWrapped("%s", m_sessionPaths.effects.c_str());
    }
    if (HasUnsavedSystemSettings())
    {
        ImGui::TextWrapped("%s", ResolveSystemConfigPath().c_str());
    }
    if (HasUnsavedDismemberChanges())
    {
        ImGui::TextWrapped("%s", m_sessionPaths.dismember.c_str());
    }
    if (HasUnsavedEffectsChanges())
    {
        ImGui::TextWrapped("%s", m_sessionPaths.effects.c_str());
    }
}

void EditorApp::DrawSessionPrompt()
{
    if (m_sessionPrompt == 0)
    {
        return;
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    EditorGuiBackdrop(viewport->Size.x, viewport->Size.y, 0.58f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // A fixed width with a fitted height: the wrapped text and the path decide how tall the dialog
    // is, and a height that is too small clips the buttons out of the window, where they cannot be
    // clicked at all.
    ImGui::SetNextWindowSize(
        ImVec2(std::min(viewport->Size.x - 32.0f * scale, 440.0f * scale), 0.0f),
        ImGuiCond_Always);

    bool open = true;
    int32_t answer = 0;
    std::string buttonRects;

    if (ImGui::Begin("Save your changes?", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoResize))
    {
        ImGui::TextWrapped("Save unsaved session changes before %s?",
                           PendingActionDescription(m_pendingAction));
        DrawSessionPromptDirtyFiles();
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        answer = DrawSessionPromptButtons(buttonRects);
    }

    ImGui::End();

    if (!m_loggedPromptLayout)
    {
        m_loggedPromptLayout = true;
        PrintMessage(("panel prompt:" + buttonRects).c_str(), this);
    }

    if (answer == 0 && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !open))
    {
        answer = 3;
    }

    if (answer == 0)
    {
        return;
    }

    m_sessionPrompt = 0;

    if (answer == 1)
    {
        if (ApplySession())
        {
            ApplyBaselineCapture();
            ExecutePendingSessionAction();
        }
    }
    else if (answer == 2)
    {
        DiscardSession();
        ApplyBaselineCapture();
        ExecutePendingSessionAction();
    }
    else
    {
        m_pendingAction = PendingSessionAction::None;
        m_pendingActionPath.clear();
        m_pendingActionFlag = false;
        PrintMessage("session: prompt dismissed", this);
    }
}

void EditorApp::DrawResetPrompt()
{
    if (m_resetPrompt == 0)
    {
        return;
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    EditorGuiBackdrop(viewport->Size.x, viewport->Size.y, 0.58f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    // Fixed width, fitted height: this one names the files so a session cannot remove a file the
    // author did not expect, and the wrapped paths make the content taller than any height guessed
    // here would be.
    ImGui::SetNextWindowSize(
        ImVec2(std::min(viewport->Size.x - 32.0f * scale, 560.0f * scale), 0.0f),
        ImGuiCond_Always);

    bool open = true;
    int32_t answer = 0;
    std::string layout;

    const auto noteRect = [&layout](const char *label) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        layout += std::string(" ") + label + " " + std::to_string(int(min.x)) + "," +
                  std::to_string(int(min.y)) + " " + std::to_string(int(max.x)) + "," +
                  std::to_string(int(max.y));
    };

    if (ImGui::Begin("Reset the session?", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoResize))
    {
        ImGui::TextWrapped("This removes the saved work of this session and sets the materials, "
                           "the lights and the fog back to their defaults. The game loads the same "
                           "files, so its edits go with them.");
        ImGui::Spacing();
        ImGui::TextWrapped("%s", m_sessionPaths.materials.c_str());
        ImGui::TextWrapped("%s", m_sessionPaths.lights.c_str());
        ImGui::TextWrapped("%s", m_sessionPaths.dismember.c_str());
        ImGui::TextWrapped("%s", m_sessionPaths.models.c_str());
        ImGui::TextWrapped("%s", m_sessionPaths.effects.c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);
        const float buttonWidth =
            (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x) * 0.5f;

        if (ImGui::Button("Yes", ImVec2(buttonWidth, btnH)))
        {
            answer = 1;
        }

        noteRect("Yes");

        ImGui::SameLine();

        if (ImGui::Button("No", ImVec2(buttonWidth, btnH)))
        {
            answer = 2;
        }

        noteRect("No");

        // The window rect is part of the line so a script can tell a button that sits inside the
        // dialog from one the dialog is too small to show.
        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        layout = " window " + std::to_string(int(pos.x)) + "," + std::to_string(int(pos.y)) + " " +
                 std::to_string(int(pos.x + size.x)) + "," + std::to_string(int(pos.y + size.y)) +
                 layout;
    }

    ImGui::End();

    const uint64_t layoutKey = std::hash<std::string>{}(layout) | 1u;

    if (layoutKey != m_loggedResetLayout)
    {
        m_loggedResetLayout = layoutKey;
        PrintMessage(("panel reset prompt:" + layout).c_str(), this);
    }

    // Escape and "No" both return to editing without touching a file, the way the game's Escape
    // clears its reset flag.
    if (answer == 0 && ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        answer = 2;
    }

    if (answer == 0 && !open)
    {
        answer = 2;
    }

    if (answer == 1)
    {
        m_resetPrompt = 0;
        ResetSession();
    }
    else if (answer == 2)
    {
        m_resetPrompt = 0;
        PrintMessage("session: reset dismissed", this);
    }
}

std::vector<std::string> EditorApp::ActiveLightModels() const
{
    if (!m_lightModelsInitialized)
    {
        return DefaultEditorLightModels();
    }
    return ParseEditorLightModelList(m_lightModelsText);
}

void EditorApp::ResetLightModelsToDefault()
{
    m_lightModelsText = FormatEditorLightModelList(DefaultEditorLightModels());
    m_lightModelsInitialized = true;
}

bool EditorApp::EnsureBspLightsExtracted()
{
    if (!m_sceneLoaded)
    {
        return false;
    }
    if (m_scene.bspLightsExtracted && m_scene.bspLightsMultiplayer == m_multiplayerMode)
    {
        return true;
    }

    EditorSceneLoadOptions options;
    options.assets = &m_assets;
    options.multiplayer = m_multiplayerMode;
    options.includeInlineSubmodels = true;
    options.parseBspLights = true;

    std::vector<EditorLight> extracted;
    std::string error;
    if (!ExtractEditorSceneBspLights(m_scenePath, m_scene, extracted, error, options))
    {
        PrintMessage(("session: failed to generate map lights: " + error).c_str(), this);
        Notify("failed to generate map lights: " + error);
        return false;
    }
    m_scene.bspLights = std::move(extracted);
    m_scene.bspLightsExtracted = true;
    m_scene.bspLightsMultiplayer = m_multiplayerMode;
    return true;
}

const EditorAliasInstance *EditorApp::FindSelectedAliasInstance() const
{
    if (m_selectedSurface < 0 || size_t(m_selectedSurface) >= m_scene.surfaces.size())
    {
        return nullptr;
    }
    const EditorSurface &surf = m_scene.surfaces[size_t(m_selectedSurface)];
    if (m_selectedFace < 0 || size_t(m_selectedFace) >= surf.faces.size())
    {
        return nullptr;
    }
    const uint32_t aliasId = surf.faces[size_t(m_selectedFace)].aliasInstanceId;
    if (aliasId == 0u)
    {
        return nullptr;
    }
    for (const EditorAliasInstance &inst : m_scene.aliasInstances)
    {
        if (inst.aliasInstanceId == aliasId)
        {
            return &inst;
        }
    }
    return nullptr;
}

void EditorApp::EnableEmitterLightsByUniqueIds(const std::vector<uint64_t> &uids)
{
    if (uids.empty())
    {
        return;
    }
    bool anyChanged = false;
    for (uint64_t uid : uids)
    {
        for (size_t i = 0; i < m_scene.lights.size(); i++)
        {
            if (m_scene.lights[i].emitterUniqueID == uid)
            {
                EditorEmitterLightOverride ov = EffectiveEmitterOverride(int32_t(i));
                ov.enabled = true;
                ov.groupEdit = false;
                ApplyEntityEmitterEdit(int32_t(i), ov, false);
                anyChanged = true;
                break;
            }
        }
    }
    if (anyChanged)
    {
        ReapplyGeneratedLights();
    }
}

void EditorApp::GenerateOrRestoreLightForAliasInstance(uint32_t aliasInstanceId,
                                                      bool switchToLightMode)
{
    if (!m_sceneLoaded || aliasInstanceId == 0u)
    {
        return;
    }
    const EditorAliasInstance *inst = nullptr;
    for (const EditorAliasInstance &cand : m_scene.aliasInstances)
    {
        if (cand.aliasInstanceId == aliasInstanceId)
        {
            inst = &cand;
            break;
        }
    }
    if (inst == nullptr)
    {
        return;
    }

    const int32_t existingBefore = FindEditorLightForAliasInstance(m_scene, *inst);
    EnsureBspLightsExtracted();
    const ModelLightRestoreResult res =
        RestoreLightsForAliasInstances(m_scene, m_scene.bspLights, { inst });
    EnableEmitterLightsByUniqueIds(res.emitterUniqueIDsToEnable);

    if (res.added > 0u || res.reenabledMap > 0u)
    {
        m_levelTouched = true;
    }

    const int32_t lightIdx = FindEditorLightForAliasInstance(m_scene, *inst);
    if (lightIdx >= 0)
    {
        SelectLight(lightIdx, false);
        if (switchToLightMode)
        {
            m_editorMode = EditorMode::Light;
            m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
        }
    }

    if (res.added > 0u)
    {
        PrintMessage("light: generated model light", this);
        Notify("generated model light");
    }
    else if (res.reenabledMap > 0u || !res.emitterUniqueIDsToEnable.empty())
    {
        PrintMessage("light: enabled model light", this);
        Notify("enabled model light");
    }
    else if (existingBefore >= 0)
    {
        PrintMessage("light: selected attached light", this);
    }
}

namespace
{

void DrawRegenLightModelsRow(std::string &text, bool &initialized, float scale,
                             const std::function<void()> &resetDefaults)
{
    ImGui::TextUnformatted("Light models:");
    const float resetW = EditorGuiFitButtonWidth("Reset");
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float inputW = std::max(160.0f * scale, ImGui::GetContentRegionAvail().x - resetW - spacing);
    char modelBuf[512] = {};
    std::snprintf(modelBuf, sizeof(modelBuf), "%s", text.c_str());
    ImGui::SetNextItemWidth(inputW);
    if (ImGui::InputTextWithHint("##light_models", "flame.mdl flame2.mdl ...", modelBuf,
                                 sizeof(modelBuf)))
    {
        text = modelBuf;
        initialized = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Reset##light_models_reset", ImVec2(resetW, 0.0f)))
    {
        resetDefaults();
    }
}

void DrawRegenActionRow(int32_t &answer, float scale,
                        const std::function<void(const char *)> &noteRect)
{
    const float btnH = std::max(30.0f * scale, ImGui::GetFrameHeight() + 4.0f * scale);
    const float buttonWidth =
        (ImGui::GetContentRegionAvail().x - 2.0f * ImGui::GetStyle().ItemSpacing.x) / 3.0f;

    if (ImGui::Button("Model lights", ImVec2(buttonWidth, btnH)))
    {
        answer = 1;
    }
    noteRect("Model lights");
    ImGui::SameLine();
    if (ImGui::Button("All map lights", ImVec2(buttonWidth, btnH)))
    {
        answer = 2;
    }
    noteRect("All map lights");
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(buttonWidth, btnH)))
    {
        answer = 3;
    }
    noteRect("Cancel");
}

} // namespace

void EditorApp::DrawRegenPrompt()
{
    if (m_regenPrompt == 0)
    {
        return;
    }
    if (!m_lightModelsInitialized)
    {
        ResetLightModelsToDefault();
    }

    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    EditorGuiBackdrop(viewport->Size.x, viewport->Size.y, 0.58f);
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(
        ImVec2(std::min(viewport->Size.x - 32.0f * scale, 600.0f * scale), 0.0f),
        ImGuiCond_Always);

    bool open = true;
    int32_t answer = 0;
    std::string layout;
    const auto noteRect = [&layout](const char *label) {
        const ImVec2 min = ImGui::GetItemRectMin();
        const ImVec2 max = ImGui::GetItemRectMax();
        layout += std::string(" ") + label + " " + std::to_string(int(min.x)) + "," +
                  std::to_string(int(min.y)) + " " + std::to_string(int(max.x)) + "," +
                  std::to_string(int(max.y));
    };

    if (ImGui::Begin("Generate lights from map?", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings |
                         ImGuiWindowFlags_NoResize))
    {
        ImGui::TextWrapped(
            "Restore or generate dlights for matching light models (including placed models in "
            "qray.models.yaml) without adding other room lights, or regenerate all predefined "
            "lights from the map.");
        ImGui::Spacing();
        DrawRegenLightModelsRow(m_lightModelsText, m_lightModelsInitialized, scale,
                                [this]() { ResetLightModelsToDefault(); });
        ImGui::Spacing();
        ImGui::TextWrapped("%s", m_sessionPaths.lights.c_str());
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();
        DrawRegenActionRow(answer, scale, noteRect);

        const ImVec2 pos = ImGui::GetWindowPos();
        const ImVec2 size = ImGui::GetWindowSize();
        layout = " window " + std::to_string(int(pos.x)) + "," + std::to_string(int(pos.y)) + " " +
                 std::to_string(int(pos.x + size.x)) + "," + std::to_string(int(pos.y + size.y)) +
                 layout;
    }

    ImGui::End();

    const uint64_t layoutKey = std::hash<std::string>{}(layout) | 1u;
    if (layoutKey != m_loggedRegenLayout)
    {
        m_loggedRegenLayout = layoutKey;
        PrintMessage(("panel regen prompt:" + layout).c_str(), this);
    }

    if (answer == 0 && (ImGui::IsKeyPressed(ImGuiKey_Escape, false) || !open))
    {
        answer = 3;
    }

    if (answer == 1)
    {
        m_regenPrompt = 0;
        RegenerateConfiguredModelLights();
    }
    else if (answer == 2)
    {
        m_regenPrompt = 0;
        RegenerateLightModels();
    }
    else if (answer == 3)
    {
        m_regenPrompt = 0;
        PrintMessage("session: regenerate dismissed", this);
    }
}

void EditorApp::RegenerateConfiguredModelLights()
{
    if (!m_sceneLoaded)
    {
        return;
    }

    const std::vector<std::string> lightModels = ActiveLightModels();
    std::vector<const EditorAliasInstance *> targets;
    for (const EditorAliasInstance &inst : m_scene.aliasInstances)
    {
        if (EditorAliasMatchesLightModelList(inst, lightModels))
        {
            targets.push_back(&inst);
        }
    }

    if (targets.empty())
    {
        PrintMessage("session: no matching light models found", this);
        Notify("no matching light models found");
        return;
    }

    if (!EnsureBspLightsExtracted())
    {
        return;
    }

    const ModelLightRestoreResult res =
        RestoreLightsForAliasInstances(m_scene, m_scene.bspLights, targets);
    EnableEmitterLightsByUniqueIds(res.emitterUniqueIDsToEnable);

    ClearLightSelection();
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    m_customPlacing = false;
    m_customCloning = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;

    const bool hasPersistedLights =
        m_levelDocument.Exists() && m_levelDocument.ReadLevel(m_sessionPaths.level).hasLights;
    if (LevelFingerprint() != m_levelFingerprint ||
        m_emitterLightOverrides != m_baselineEmitterOverrides ||
        (!LevelLights().empty() && !hasPersistedLights))
    {
        if (!SaveLevelLightsSession())
        {
            return;
        }
        if (m_touchedMaterials.empty())
        {
            m_sessionDirty = false;
        }
    }

    m_baselineCustomLights = m_customLights;
    m_baselineMapLights = m_scene.lights;
    m_baselineEmitterOverrides = m_emitterLightOverrides;
    ClearDirtyFlagIfClean();

    const size_t restored = res.added + res.reenabledMap + res.emitterUniqueIDsToEnable.size();
    const std::string countText = std::to_string(restored);
    const std::string msg = restored > 0u ? ("restored " + countText + " model lights")
                                          : std::string("all model lights already active");
    PrintMessage(("session: " + msg).c_str(), this);
    Notify(msg);
}

void EditorApp::RegenerateLightModels()
{
    if (!m_sceneLoaded || !EnsureBspLightsExtracted())
    {
        return;
    }

    m_scene.lights = m_scene.bspLights;
    m_emitterLightOverrides.clear();
    ReapplyGeneratedLights();

    const std::vector<std::string> lightModels = ActiveLightModels();
    std::vector<const EditorAliasInstance *> decorTargets;
    for (const EditorAliasInstance &inst : m_scene.aliasInstances)
    {
        if (inst.isDecoration && EditorAliasMatchesLightModelList(inst, lightModels))
        {
            decorTargets.push_back(&inst);
        }
    }
    if (!decorTargets.empty())
    {
        const ModelLightRestoreResult res =
            RestoreLightsForAliasInstances(m_scene, {}, decorTargets);
        EnableEmitterLightsByUniqueIds(res.emitterUniqueIDsToEnable);
    }

    ClearLightSelection();
    FinishGizmoDrag(false);
    FinishLightGrab(false);
    m_customPlacing = false;
    m_customCloning = -1;
    m_hoverLight = -1;
    m_hoverCustomLight = -1;

    const bool hasPersistedLights =
        m_levelDocument.Exists() && m_levelDocument.ReadLevel(m_sessionPaths.level).hasLights;
    if (LevelFingerprint() != m_levelFingerprint ||
        (!LevelLights().empty() && !hasPersistedLights))
    {
        if (!SaveLevelLightsSession())
        {
            return;
        }
        if (m_touchedMaterials.empty())
        {
            m_sessionDirty = false;
        }
    }

    m_baselineCustomLights = m_customLights;
    m_baselineMapLights = m_scene.lights;
    m_baselineEmitterOverrides = m_emitterLightOverrides;
    ClearDirtyFlagIfClean();

    if (m_scene.lights.empty())
    {
        PrintMessage("session: no map lights found", this);
        Notify("no map lights found");
        return;
    }

    const std::string countText = std::to_string(m_scene.lights.size());
    PrintMessage(("session: generated " + countText + " map lights").c_str(), this);
    Notify("generated " + countText + " map lights");
}

void EditorApp::DrawNotification()
{
    if (!m_notifyActive)
    {
        return;
    }

    const float elapsed =
        std::chrono::duration<float>(std::chrono::steady_clock::now() - m_notifyTime).count();

    if (elapsed >= kNotifySeconds)
    {
        m_notifyActive = false;
        return;
    }

    const float fade = kNotifySeconds - elapsed;
    const float alpha = fade < kNotifyFadeSeconds ? fade / kNotifyFadeSeconds : 1.0f;

    // The game draws its toast over everything at 14,14; the editor's panel owns that corner, so
    // the line sits in the viewport's bottom-left instead, still over the whole window.
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    const float scale = EditorGuiScale();
    const ImVec2 position(viewport->Pos.x + 14.0f * scale,
                          viewport->Pos.y + viewport->Size.y - 58.0f * scale);
    ImDrawList *draw = ImGui::GetForegroundDrawList();

    draw->AddText(ImVec2(position.x + 1.0f, position.y + 1.0f),
                  IM_COL32(0, 0, 0, int32_t(170.0f * alpha)), m_notifyText.c_str());
    draw->AddText(position, IM_COL32(255, 226, 138, int32_t(235.0f * alpha)), m_notifyText.c_str());
}

void EditorApp::Notify(const std::string &text)
{
    m_notifyText = text;
    m_notifyTime = std::chrono::steady_clock::now();
    m_notifyActive = true;
}

namespace
{

void AppendBe32(std::vector<uint8_t> &out, uint32_t value)
{
    out.push_back(uint8_t((value >> 24u) & 0xFFu));
    out.push_back(uint8_t((value >> 16u) & 0xFFu));
    out.push_back(uint8_t((value >> 8u) & 0xFFu));
    out.push_back(uint8_t(value & 0xFFu));
}

uint32_t UpdateCrc32(uint32_t crc, const uint8_t *data, size_t size)
{
    uint32_t state = crc ^ 0xFFFFFFFFu;
    for (size_t i = 0; i < size; i++)
    {
        state ^= data[i];
        for (int bit = 0; bit < 8; bit++)
        {
            state = (state & 1u) != 0u ? ((state >> 1u) ^ 0xEDB88320u) : (state >> 1u);
        }
    }
    return state ^ 0xFFFFFFFFu;
}

uint32_t ComputeAdler32(const uint8_t *data, size_t size)
{
    constexpr uint32_t kModAdler = 65521u;
    uint32_t s1 = 1u;
    uint32_t s2 = 0u;
    for (size_t i = 0; i < size; i++)
    {
        s1 = (s1 + data[i]) % kModAdler;
        s2 = (s2 + s1) % kModAdler;
    }
    return (s2 << 16u) | s1;
}

void WritePngChunk(std::vector<uint8_t> &out, const char type[4], const uint8_t *data, size_t size)
{
    AppendBe32(out, uint32_t(size));
    const size_t typeOffset = out.size();
    out.insert(out.end(), type, type + 4);
    if (size > 0 && data != nullptr)
    {
        out.insert(out.end(), data, data + size);
    }
    const uint32_t crc = UpdateCrc32(0u, out.data() + typeOffset, 4u + size);
    AppendBe32(out, crc);
}

std::vector<uint8_t> BuildStoredZlibStream(const uint8_t *raw, size_t rawSize)
{
    std::vector<uint8_t> z;
    z.reserve(rawSize + 64u);
    z.push_back(0x78u);
    z.push_back(0x01u);

    size_t offset = 0;
    while (offset < rawSize || rawSize == 0)
    {
        const size_t blockLen = std::min<size_t>(65535u, rawSize - offset);
        const bool isFinal = (offset + blockLen) >= rawSize;
        const uint16_t len16 = uint16_t(blockLen);
        const uint16_t nlen16 = uint16_t(~len16);
        z.push_back(isFinal ? 0x01u : 0x00u);
        z.push_back(uint8_t(len16 & 0xFFu));
        z.push_back(uint8_t(len16 >> 8u));
        z.push_back(uint8_t(nlen16 & 0xFFu));
        z.push_back(uint8_t(nlen16 >> 8u));
        if (blockLen > 0)
        {
            z.insert(z.end(), raw + offset, raw + offset + blockLen);
        }
        offset += blockLen;
        if (isFinal)
        {
            break;
        }
    }

    AppendBe32(z, ComputeAdler32(raw, rawSize));
    return z;
}

bool WriteRgbaPng(const std::filesystem::path &path, uint32_t width, uint32_t height,
                  uint32_t rowPitch, const uint8_t *rgba)
{
    if (width == 0 || height == 0 || rgba == nullptr || rowPitch < width * 4u)
    {
        return false;
    }

    std::error_code ec;
    if (path.has_parent_path())
    {
        std::filesystem::create_directories(path.parent_path(), ec);
    }

    std::vector<uint8_t> raw(size_t(height) * (1u + size_t(width) * 4u), 0u);
    const size_t stride = 1u + size_t(width) * 4u;
    for (uint32_t y = 0; y < height; y++)
    {
        uint8_t *dst = raw.data() + size_t(y) * stride;
        dst[0] = 0u;
        std::copy_n(rgba + size_t(y) * rowPitch, size_t(width) * 4u, dst + 1u);
    }

    std::vector<uint8_t> png = { 137u, 80u, 78u, 71u, 13u, 10u, 26u, 10u };
    std::vector<uint8_t> ihdr;
    AppendBe32(ihdr, width);
    AppendBe32(ihdr, height);
    ihdr.push_back(8u);
    ihdr.push_back(6u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    ihdr.push_back(0u);
    WritePngChunk(png, "IHDR", ihdr.data(), ihdr.size());

    const std::vector<uint8_t> idat = BuildStoredZlibStream(raw.data(), raw.size());
    WritePngChunk(png, "IDAT", idat.data(), idat.size());
    WritePngChunk(png, "IEND", nullptr, 0u);

    std::ofstream out(path, std::ios::binary | std::ios::trunc);
    if (!out)
    {
        return false;
    }
    out.write(reinterpret_cast<const char *>(png.data()), std::streamsize(png.size()));
    return out.good();
}

struct EditorLaunchConfig
{
    std::string scenePath = "editor_scene.obj";
    std::string shaderFolder = "shaders";
    std::string blueNoisePath = "textures/BlueNoise_LDR_RGBA_128.png";
    std::string gamePath;
    std::string gameExecutable;
    std::string initialTab;
    std::string materialsOverride;
    std::string lightsOverride;
    std::string physicsModel;
    int32_t physicsCut = -1;
    std::string modelsOverride;
    std::string effectsOverride;
    std::string screenshotPath;
    std::string cameraOverride;
    uint32_t maxFrames = 0;
    bool hasScene = false;
    bool hasShaders = false;
    bool hasBlueNoise = false;
    bool noPanel = false;
    bool noUi = false;
    bool physicsGrey = false;
    bool noTextures = false;
    bool physicsCollisionBoxes = false;
};

struct StringFlagBinding
{
    const char *flag;
    std::string *target;
    bool *seenFlag;
};

bool ParseCameraOverride(const std::string &spec, float outPos[3], float &outYawRad,
                         float &outPitchRad)
{
    if (spec.empty())
    {
        return false;
    }

    float values[5] = {};
    const char *cursor = spec.c_str();
    for (int idx = 0; idx < 5; idx++)
    {
        char *end = nullptr;
        values[idx] = std::strtof(cursor, &end);
        const char expectedSep = (idx < 4) ? ',' : '\0';
        if (end == cursor || *end != expectedSep)
        {
            return false;
        }
        cursor = (idx < 4) ? (end + 1) : end;
    }

    outPos[0] = values[0];
    outPos[1] = values[1];
    outPos[2] = values[2];
    outYawRad = values[3] * 0.01745329252f;
    outPitchRad = values[4] * 0.01745329252f;
    return true;
}

struct BoolFlagBinding
{
    const char *flag;
    bool *target;
};

bool TryApplyBoolFlag(const std::string &argument, const BoolFlagBinding *bindings, size_t count)
{
    for (size_t b = 0; b < count; b++)
    {
        if (argument == bindings[b].flag)
        {
            *bindings[b].target = true;
            return true;
        }
    }
    return false;
}

void ParseEditorCliArgs(const std::vector<std::string> &args, EditorLaunchConfig &config)
{
    const BoolFlagBinding boolBindings[] = {
        { "--no-panel", &config.noPanel },
        { "--no-ui", &config.noUi },
        { "--physics-grey", &config.physicsGrey },
        { "--no-textures", &config.noTextures },
        { "--physics-collision-boxes", &config.physicsCollisionBoxes },
    };
    const StringFlagBinding bindings[] = {
        { "--scene", &config.scenePath, &config.hasScene },
        { "--shaders", &config.shaderFolder, &config.hasShaders },
        { "--blue-noise", &config.blueNoisePath, &config.hasBlueNoise },
        { "--gamedir", &config.gamePath, nullptr },
        { "--game-exe", &config.gameExecutable, nullptr },
        { "--tab", &config.initialTab, nullptr },
        { "--materials", &config.materialsOverride, nullptr },
        { "--lights", &config.lightsOverride, nullptr },
        { "--physics-model", &config.physicsModel, nullptr },
        { "--models", &config.modelsOverride, nullptr },
        { "--effects", &config.effectsOverride, nullptr },
        { "--screenshot", &config.screenshotPath, nullptr },
        { "--camera", &config.cameraOverride, nullptr },
    };

    for (size_t i = 1; i < args.size(); i++)
    {
        const std::string &argument = args[i];

        if (TryApplyBoolFlag(argument, boolBindings, std::size(boolBindings)))
        {
            continue;
        }

        if (i + 1 >= args.size())
        {
            break;
        }

        if (argument == "--max-frames")
        {
            char *end = nullptr;
            const unsigned long parsed = std::strtoul(args[++i].c_str(), &end, 10);

            if (end != nullptr && *end == '\0')
            {
                config.maxFrames = uint32_t(parsed);
            }

            continue;
        }
        if (argument == "--physics-cut")
        {
            char *end = nullptr;
            const long parsed = std::strtol(args[++i].c_str(), &end, 10);

            if (end != nullptr && *end == '\0')
            {
                config.physicsCut = int32_t(parsed);
            }

            continue;
        }

        for (const StringFlagBinding &binding : bindings)
        {
            if (argument == binding.flag)
            {
                *binding.target = args[++i];

                if (binding.seenFlag != nullptr)
                {
                    *binding.seenFlag = true;
                }

                break;
            }
        }
    }
}

QrResult RequestRgbaFrameReadback(QrInstance instance, uint32_t &outWidth, uint32_t &outHeight,
                                  uint32_t &outRowPitch, std::vector<uint8_t> &pixels,
                                  uint64_t &outRequestId)
{
    uint64_t bufferSize = 0;
    const QrResult reqsResult = qrGetFrameReadbackRequirements(
        instance, QR_FRAME_READBACK_FORMAT_RGBA8_UNORM, QR_TRUE, &outWidth, &outHeight,
        &outRowPitch, &bufferSize);
    if (reqsResult != QR_SUCCESS)
    {
        return reqsResult;
    }
    if (bufferSize == 0u)
    {
        return QR_FEATURE_UNAVAILABLE;
    }
    if (pixels.size() < size_t(bufferSize))
    {
        pixels.resize(size_t(bufferSize), 0u);
    }

    QrFrameReadbackInfo info = {};
    info.width = outWidth;
    info.height = outHeight;
    info.rowPitch = outRowPitch;
    info.bufferSize = bufferSize;
    info.format = QR_FRAME_READBACK_FORMAT_RGBA8_UNORM;
    info.includeUi = QR_TRUE;
    info.pDst = pixels.data();
    info.frameId = QR_FRAME_ID_LATEST;
    return qrRequestFrameReadback(instance, &info, &outRequestId);
}

} // namespace

void EditorApp::ClearInteractiveScreenshotState()
{
    m_screenshotRequested = false;
    m_screenshotWritten = false;
    m_screenshotInteractive = false;
    m_screenshotHideUi = false;
    m_screenshotPath.clear();
}

bool EditorApp::ShouldSuppressUiForScreenshot() const
{
    if (!m_screenshotHideUi || m_screenshotPath.empty() || m_screenshotRequested ||
        !m_sceneLoaded || m_instance == nullptr)
    {
        return false;
    }
    if (!m_screenshotInteractive)
    {
        const uint32_t targetFrame = (m_maxFrames > 0u) ? m_maxFrames : 1u;
        return m_renderedFrames + 1u >= targetFrame;
    }
    return true;
}

void EditorApp::RequestInteractiveScreenshot()
{
    if (m_instance == nullptr || !m_sceneLoaded)
    {
        return;
    }
    if (m_screenshotRequested && !m_screenshotWritten)
    {
        Notify("screenshot already in progress");
        return;
    }

    const std::time_t nowSec = std::chrono::system_clock::to_time_t(std::chrono::system_clock::now());
    std::tm localTm = {};
#ifdef _WIN32
    localtime_s(&localTm, &nowSec);
#else
    localtime_r(&nowSec, &localTm);
#endif
    char stamp[32] = {};
    std::snprintf(stamp, sizeof(stamp), "%04d%02d%02d_%02d%02d%02d",
                  localTm.tm_year + 1900, localTm.tm_mon + 1, localTm.tm_mday,
                  localTm.tm_hour, localTm.tm_min, localTm.tm_sec);

    const std::string path = BuildEditorScreenshotOutputPath(
        m_sessionPaths.materials, m_gamePath, m_sessionPaths.level, stamp);
    const std::filesystem::path parent = std::filesystem::path(path).parent_path();
    if (!parent.empty())
    {
        std::error_code ec;
        std::filesystem::create_directories(parent, ec);
    }

    m_screenshotPath = path;
    m_screenshotInteractive = true;
    m_screenshotHideUi = true;
    m_screenshotRequested = false;
    m_screenshotWritten = false;
}

void EditorApp::TryRequestScreenshot()
{
    if (m_screenshotPath.empty() || m_screenshotRequested || m_instance == nullptr)
    {
        return;
    }

    if (!m_screenshotInteractive)
    {
        const uint32_t targetFrame = (m_maxFrames > 0u) ? m_maxFrames : 1u;
        if (m_renderedFrames + 1u < targetFrame)
        {
            return;
        }
    }

    const QrResult reqResult = RequestRgbaFrameReadback(
        m_instance, m_screenshotWidth, m_screenshotHeight, m_screenshotRowPitch,
        m_screenshotPixels, m_screenshotRequestId);
    if (reqResult == QR_SUCCESS)
    {
        m_screenshotRequested = true;
        return;
    }

    if (m_screenshotInteractive && reqResult != QR_READBACK_BUSY &&
        reqResult != QR_FRAME_NOT_READY)
    {
        Notify("screenshot failed");
        ClearInteractiveScreenshotState();
    }
}

void EditorApp::TryCompleteScreenshot()
{
    if (!m_screenshotRequested || m_screenshotWritten || m_instance == nullptr)
    {
        return;
    }

    QrBool32 done = QR_FALSE;
    const QrResult status = qrGetFrameReadbackStatus(m_instance, m_screenshotRequestId, &done);
    if (status == QR_SUCCESS && done != QR_TRUE)
    {
        return;
    }
    if (status != QR_SUCCESS)
    {
        PrintMessage("screenshot: frame readback failed", this);
        if (m_screenshotInteractive)
        {
            Notify("screenshot failed");
            ClearInteractiveScreenshotState();
        }
        else
        {
            m_screenshotWritten = true;
        }
        return;
    }

    if (WriteRgbaPng(m_screenshotPath, m_screenshotWidth, m_screenshotHeight,
                     m_screenshotRowPitch, m_screenshotPixels.data()))
    {
        PrintMessage(("screenshot: saved " + m_screenshotPath).c_str(), this);
        if (m_screenshotInteractive)
        {
            Notify("saved " + m_screenshotPath);
        }
    }
    else
    {
        PrintMessage(("screenshot: failed writing " + m_screenshotPath).c_str(), this);
        if (m_screenshotInteractive)
        {
            Notify("failed writing " + m_screenshotPath);
        }
    }

    if (m_screenshotInteractive)
    {
        ClearInteractiveScreenshotState();
    }
    else
    {
        m_screenshotWritten = true;
    }
}

void EditorApp::AdvanceRenderedFrameCount()
{
    m_renderedFrames++;
    TryCompleteScreenshot();

    if (m_maxFrames == 0u || m_renderedFrames < m_maxFrames)
    {
        return;
    }

    const bool waitingScreenshot =
        !m_screenshotPath.empty() && !m_screenshotWritten && m_renderedFrames < m_maxFrames + 6u;
    if (!waitingScreenshot)
    {
        m_running = false;
    }
}

bool EditorApp::StepMainLoopIteration()
{
    m_window.PollEvents([this](const EditorEvent &event) { HandleEvent(event); });

    if (!m_running || m_window.QuitRequested())
    {
        return false;
    }

    if (PollPlayProcess())
    {
        m_window.WaitEventsOrProcess(m_playProcess, 500u);
        m_lastFrameTime = std::chrono::steady_clock::now();
        m_fpsCounter.Reset();
        return true;
    }

    if (m_rendererSuspended)
    {
        if (!TryResumeRendererAfterPlay())
        {
            m_window.WaitEventsOrProcess(m_playProcess, 200u);
            m_lastFrameTime = std::chrono::steady_clock::now();
            return true;
        }
        if (!m_running)
        {
            return false;
        }
    }

    Frame();
    return true;
}

int EditorApp::Run(const std::vector<std::string> &args, int showCommand)
{
    m_startTime = std::chrono::steady_clock::now();

    EditorLaunchConfig config;
    ParseEditorCliArgs(args, config);

    m_scenePath = config.hasScene ? config.scenePath : ResolveDefaultAssetPath(config.scenePath);
    m_shaderFolder =
        config.hasShaders ? config.shaderFolder : ResolveDefaultAssetPath(config.shaderFolder);
    m_blueNoisePath =
        config.hasBlueNoise ? config.blueNoisePath : ResolveDefaultAssetPath(config.blueNoisePath);
    m_waterNormalPath = ResolveDefaultAssetPath("textures/WaterNormal_n.png");
    m_defaultGameDir = FindEditorDefaultGameDirectory();
    m_gamePath = config.gamePath;
    m_initialGamePath = config.gamePath;
    m_gameExecutableOverride = config.gameExecutable;
    m_initialTab = config.initialTab;
    m_materialsOverride = config.materialsOverride;
    m_lightsOverride = config.lightsOverride;
    m_modelsOverride = config.modelsOverride;
    m_effectsOverride = config.effectsOverride;
    m_screenshotPath = config.screenshotPath;
    m_maxFrames = config.maxFrames;
    m_noPanel = config.noPanel;
    m_screenshotHideUi = config.noUi;
    m_physics.greyLighting = config.physicsGrey;
    m_physics.showCollisionBoxes = config.physicsCollisionBoxes;
    m_physicsModelOverride = config.physicsModel;
    m_physicsCutOverride = config.physicsCut;

    NormalizeFolder(m_shaderFolder);
    m_sessionPaths = BuildEffectiveSessionPaths(m_materialsOverride, m_lightsOverride,
                                                 m_modelsOverride, m_effectsOverride, m_gamePath,
                                                 m_scenePath);

    if (!CreateWindowInstance(showCommand))
    {
        return 1;
    }

    if (!CreateRenderer())
    {
        m_window.Destroy();
        return 1;
    }

    CreateMaterial();

    if (!LoadScene())
    {
        Shutdown();
        m_window.Destroy();
        return 1;
    }

    CreateUi();
    m_window.GetClientSize(m_clientWidth, m_clientHeight);
    InitEditorSessionMode();
    ParseCameraOverride(config.cameraOverride, m_cameraPosition, m_cameraYaw, m_cameraPitch);
    if (config.noTextures)
    {
        m_settings.noTextures = 1.0f;
    }
    if (!m_lightModelsInitialized)
    {
        ResetLightModelsToDefault();
    }
    if (m_noPanel)
    {
        SetCursorMode(false);
    }

    m_lastFrameTime = std::chrono::steady_clock::now();

    while (m_running && !m_window.QuitRequested())
    {
        if (!StepMainLoopIteration())
        {
            break;
        }
    }

    Shutdown();
    m_window.Destroy();
    return m_window.ExitCode();
}

bool EditorApp::ShouldTickLiveSyncFrame() const
{
    return m_entityFx.liveSyncPlayLevel && m_hasFocus;
}

void EditorApp::TickLiveSyncPlayFrame()
{
    m_frameTimeSeconds =
        std::chrono::duration<double>(std::chrono::steady_clock::now() - m_startTime).count();
    ProcessPendingEntityFxAutoSave();
    std::this_thread::sleep_for(std::chrono::milliseconds(16));
}

void EditorApp::Shutdown()
{
    m_window.SetPausedOverlay(nullptr);
    ShutdownAiTextureGeneratorDialog();
    FlushDeferredDestroyMaterials();
    EditorDetachProcess(m_playProcess);
    m_window.SetMouseCapture(false);
    m_ui.SetCursorVisible(true);
    m_ui.Shutdown();

    m_runtime.DestroyGpuResources(m_instance);
    m_previewMaterialBakes.Destroy(m_instance);

    if (m_material != QR_NO_MATERIAL && m_instance != nullptr)
    {
        qrDestroyMaterial(m_instance, m_material);
        m_material = QR_NO_MATERIAL;
    }

    if (m_instance != nullptr)
    {
        qrDestroyInstance(m_instance);
        m_instance = nullptr;
    }

#ifdef QR_EDITOR_HAS_JOLT_PHYSICS
    if (m_physics.joltInitialized)
    {
        QR_PhysicsCore_Shutdown();
        m_physics.joltInitialized = false;
    }
#endif
    qrProfilerShutdown();
}
