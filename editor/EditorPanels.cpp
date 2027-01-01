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
#include "EditorGui.h"

#include <qray/effects_policy.h>
#include "EditorLightSelection.h"
#include "EditorSession.h"
#include "EditorSpatial.h"
#include "EditorUi.h"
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
#include <vector>

namespace
{

constexpr uint64_t kTorchUniqueId = uint64_t(UINT16_MAX) + 0x20000;
constexpr float kPi = 3.14159265358979323846f;
constexpr float kDegToRad = kPi / 180.0f;

bool AlmostEq(float a, float b)
{
    return std::fabs(a - b) <= 1e-4f;
}

bool ColorEq(const float a[3], const float b[3])
{
    return AlmostEq(a[0], b[0]) && AlmostEq(a[1], b[1]) && AlmostEq(a[2], b[2]);
}

bool Vec3Eq(const float a[3], const float b[3])
{
    return AlmostEq(a[0], b[0]) && AlmostEq(a[1], b[1]) && AlmostEq(a[2], b[2]);
}

bool EqualsIgnoreCase(const std::string &a, const char *b)
{
    if (b == nullptr)
    {
        return false;
    }
    const size_t len = std::strlen(b);
    if (a.size() != len)
    {
        return false;
    }
    for (size_t i = 0; i < len; ++i)
    {
        if (std::tolower(static_cast<unsigned char>(a[i])) !=
            std::tolower(static_cast<unsigned char>(b[i])))
        {
            return false;
        }
    }
    return true;
}

std::string *SlotTexturePtr(EditorMaterialParams &params, EditorApp::EditorTextureSlot slot)
{
    switch (slot)
    {
    case EditorApp::EditorTextureSlot::Base:
        return &params.baseTexture;
    case EditorApp::EditorTextureSlot::Normals:
        return &params.normalTexture;
    case EditorApp::EditorTextureSlot::Height:
        return &params.heightTexture;
    case EditorApp::EditorTextureSlot::Emissive:
        return &params.emissiveTexture;
    case EditorApp::EditorTextureSlot::Overlay:
        return &params.overlayTexture;
    case EditorApp::EditorTextureSlot::Gloss:
        return &params.glossTexture;
    case EditorApp::EditorTextureSlot::Subsurface:
        return &params.textureSss;
    }
    return &params.baseTexture;
}

const std::string &SlotTextureConst(const EditorMaterialParams &params,
                                    EditorApp::EditorTextureSlot slot)
{
    return *SlotTexturePtr(const_cast<EditorMaterialParams &>(params), slot);
}

bool NormalizeVec3(float v[3])
{
    const float len = std::sqrt(v[0] * v[0] + v[1] * v[1] + v[2] * v[2]);
    if (len <= 1e-5f)
    {
        return false;
    }
    v[0] /= len;
    v[1] /= len;
    v[2] /= len;
    return true;
}

void BuildOrthoBasis(const float dir[3], float right[3], float up[3])
{
    const float ref[3] = {
        std::fabs(dir[2]) < 0.9f ? 0.0f : 1.0f,
        0.0f,
        std::fabs(dir[2]) < 0.9f ? 1.0f : 0.0f,
    };
    right[0] = dir[1] * ref[2] - dir[2] * ref[1];
    right[1] = dir[2] * ref[0] - dir[0] * ref[2];
    right[2] = dir[0] * ref[1] - dir[1] * ref[0];
    NormalizeVec3(right);
    up[0] = right[1] * dir[2] - right[2] * dir[1];
    up[1] = right[2] * dir[0] - right[0] * dir[2];
    up[2] = right[0] * dir[1] - right[1] * dir[0];
    NormalizeVec3(up);
}

void ClampSpotAngles(EditorLight &light)
{
    light.angleInner = std::clamp(light.angleInner, 0.0f, 90.0f);
    light.angleOuter = std::clamp(light.angleOuter, 0.0f, 90.0f);
    if (light.angleInner > light.angleOuter)
    {
        light.angleOuter = light.angleInner;
    }
}

template <typename T>
bool ResetIfClicked(T &dst, const T &base, bool *resetClicked)
{
    if (resetClicked != nullptr && *resetClicked)
    {
        dst = base;
        *resetClicked = false;
        return true;
    }
    return false;
}

bool ResetVec3IfClicked(float dst[3], const float base[3], bool *resetClicked)
{
    if (resetClicked != nullptr && *resetClicked)
    {
        dst[0] = base[0];
        dst[1] = base[1];
        dst[2] = base[2];
        *resetClicked = false;
        return true;
    }
    return false;
}

struct SpotConeGeom
{
    const float *origin = nullptr;
    const float *direction = nullptr;
    float baseRadius = 0.0f;
    float angleDeg = 0.0f;
};

constexpr int kSpotConeSegments = 24;

struct SpotConeRing
{
    std::array<ImVec2, kSpotConeSegments> pts = {};
    std::array<bool, kSpotConeSegments> ok = {};
};

void ProjectSpotConeRing(const std::function<bool(const float[3], float &, float &)> &project,
                         const float center[3], const float right[3], const float up[3],
                         float ringRadius, SpotConeRing &outRing)
{
    for (int i = 0; i < kSpotConeSegments; ++i)
    {
        const float theta = 2.0f * kPi * float(i) / float(kSpotConeSegments);
        const float cs = std::cos(theta) * ringRadius;
        const float sn = std::sin(theta) * ringRadius;
        const float worldPos[3] = {
            center[0] + right[0] * cs + up[0] * sn,
            center[1] + right[1] * cs + up[1] * sn,
            center[2] + right[2] * cs + up[2] * sn,
        };
        float sx = 0.0f;
        float sy = 0.0f;
        outRing.ok[size_t(i)] = project(worldPos, sx, sy);
        outRing.pts[size_t(i)] = ImVec2(sx, sy);
    }
}

void DrawSpotConeRingLines(ImDrawList *drawList, const SpotConeRing &ring, ImU32 color)
{
    for (int i = 0; i < kSpotConeSegments; ++i)
    {
        const int next = (i + 1) % kSpotConeSegments;
        if (ring.ok[size_t(i)] && ring.ok[size_t(next)])
        {
            drawList->AddLine(ring.pts[size_t(i)], ring.pts[size_t(next)], color, 2.0f);
        }
    }
}

// Draws the perspective wireframe frustum of a spotlight from its disc radius to the far cone ring.
void DrawSpotCone(ImDrawList *drawList, const std::function<bool(const float[3], float &, float &)> &project,
                  const SpotConeGeom &geom, ImU32 color)
{
    if (geom.origin == nullptr || geom.direction == nullptr)
    {
        return;
    }

    float dir[3] = { geom.direction[0], geom.direction[1], geom.direction[2] };
    if (!NormalizeVec3(dir))
    {
        return;
    }

    constexpr float kConeLen = 96.0f;
    constexpr int kRays = 6;

    const float baseRadius = std::max(0.0f, geom.baseRadius);
    const float angle = std::clamp(geom.angleDeg * kDegToRad, 0.0f, 89.5f * kDegToRad);
    const float farRadius = baseRadius + kConeLen * std::tan(angle);

    float right[3] = {};
    float up[3] = {};
    BuildOrthoBasis(dir, right, up);

    const float farCenter[3] = {
        geom.origin[0] + dir[0] * kConeLen,
        geom.origin[1] + dir[1] * kConeLen,
        geom.origin[2] + dir[2] * kConeLen,
    };
    SpotConeRing farRing;
    ProjectSpotConeRing(project, farCenter, right, up, farRadius, farRing);
    DrawSpotConeRingLines(drawList, farRing, color);

    if (baseRadius > 0.5f)
    {
        SpotConeRing nearRing;
        ProjectSpotConeRing(project, geom.origin, right, up, baseRadius, nearRing);
        DrawSpotConeRingLines(drawList, nearRing, color);
        for (int r = 0; r < kRays; ++r)
        {
            const int idx = r * kSpotConeSegments / kRays;
            if (nearRing.ok[size_t(idx)] && farRing.ok[size_t(idx)])
            {
                drawList->AddLine(nearRing.pts[size_t(idx)], farRing.pts[size_t(idx)], color, 2.0f);
            }
        }
        return;
    }

    float ox = 0.0f;
    float oy = 0.0f;
    if (project(geom.origin, ox, oy))
    {
        for (int r = 0; r < kRays; ++r)
        {
            const int idx = r * kSpotConeSegments / kRays;
            if (farRing.ok[size_t(idx)])
            {
                drawList->AddLine(ImVec2(ox, oy), farRing.pts[size_t(idx)], color, 2.0f);
            }
        }
    }
}

bool DrawMaterialEnabledRow(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool enabledReset = false;
    bool edited = EditorGuiCheckbox("material.enabled", &params.enabled,
                                    { params.enabled != base.enabled, true, nullptr, nullptr,
                                      &enabledReset });
    edited |= ResetIfClicked(params.enabled, base.enabled, &enabledReset);
    return edited;
}

bool IsMaterialTextureSlotMuted(EditorApp::EditorTextureSlot slot, const EditorMaterialParams &params)
{
    return (slot == EditorApp::EditorTextureSlot::Emissive && !params.emissiveEnabled) ||
           (slot == EditorApp::EditorTextureSlot::Gloss && !params.glossEnabled) ||
           (slot == EditorApp::EditorTextureSlot::Subsurface && !params.sssEnabled);
}

bool DrawMaterialUvAndParallaxSliders(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    struct FloatRow
    {
        const char *fieldId;
        float *val;
        float baseVal;
        float lo;
        float hi;
        const char *fmt;
    };
    const FloatRow floats[] = {
        { "material.texture_scale_u", &params.textureScaleU, base.textureScaleU, 0.05f, 8.0f, "%.2f" },
        { "material.texture_scale_v", &params.textureScaleV, base.textureScaleV, 0.05f, 8.0f, "%.2f" },
        { "material.texture_offset_u", &params.textureOffsetU, base.textureOffsetU, -8.0f, 8.0f, "%.2f" },
        { "material.texture_offset_v", &params.textureOffsetV, base.textureOffsetV, -8.0f, 8.0f, "%.2f" },
        { "material.bump_scale", &params.bumpScale, base.bumpScale, 0.0f, 4.0f, "%.2f" },
        { "material.parallax_scale", &params.parallaxScale, base.parallaxScale, 0.0f, 0.15f, "%.3f" },
    };
    bool edited = false;
    for (const FloatRow &f : floats)
    {
        bool reset = false;
        EditorGuiRowOpts opts{ !AlmostEq(*f.val, f.baseVal), true, nullptr, f.fmt, &reset };
        edited |= EditorGuiSliderFloat(f.fieldId, f.val, f.lo, f.hi, opts);
        edited |= ResetIfClicked(*f.val, f.baseVal, &reset);
    }
    static constexpr const char *kParallaxModes[] = { "emboss", "bevel" };
    int32_t parallaxModeIdx = (params.parallaxMode == EditorParallaxMode::Bevel) ? 1 : 0;
    bool parallaxModeReset = false;
    if (EditorGuiCombo(
            "material.parallax_mode", &parallaxModeIdx, kParallaxModes, 2,
            { params.parallaxMode != base.parallaxMode, true, nullptr, nullptr, &parallaxModeReset }))
    {
        params.parallaxMode =
            (parallaxModeIdx == 1) ? EditorParallaxMode::Bevel : EditorParallaxMode::Emboss;
        edited = true;
    }
    edited |= ResetIfClicked(params.parallaxMode, base.parallaxMode, &parallaxModeReset);
    return edited;
}

bool DrawMaterialTexturesSection(
    const std::function<void(EditorApp::EditorTextureSlot)> &onBrowse,
    const std::function<void(EditorApp::EditorTextureSlot)> &onGenerateAi,
    EditorMaterialParams &params, const EditorMaterialParams &base,
    const EditorMaterialParams *baseModParams, bool inheritedFromBaseMod)
{
    EditorGuiSectionHeader("Textures", "Texture map overrides and UV transforms.");
    struct SlotRow
    {
        const char *fieldId;
        EditorApp::EditorTextureSlot slot;
        bool supportsAi;
    };
    static constexpr SlotRow kSlots[] = {
        { "material.texture_base", EditorApp::EditorTextureSlot::Base, true },
        { "material.texture_normals", EditorApp::EditorTextureSlot::Normals, true },
        { "material.texture_height", EditorApp::EditorTextureSlot::Height, true },
        { "material.texture_emissive", EditorApp::EditorTextureSlot::Emissive, true },
        { "material.texture_overlay", EditorApp::EditorTextureSlot::Overlay, false },
        { "material.texture_gloss", EditorApp::EditorTextureSlot::Gloss, true },
        { "material.texture_sss", EditorApp::EditorTextureSlot::Subsurface, false },
    };

    bool edited = false;
    for (const SlotRow &row : kSlots)
    {
        std::string &dst = *SlotTexturePtr(params, row.slot);
        const std::string &ref = SlotTextureConst(base, row.slot);
        const std::string baseModSlot =
            baseModParams != nullptr ? SlotTextureConst(*baseModParams, row.slot) : std::string{};
        const std::string baseHint =
            !baseModSlot.empty() ? (baseModSlot + " (base mod)") : std::string{};
        bool reset = false;
        bool browse = false;
        bool generateAi = false;
        EditorGuiRowOpts opts{ dst != ref, true, nullptr,
                               baseHint.empty() ? nullptr : baseHint.c_str(), &reset };
        opts.dimValue = IsMaterialTextureSlotMuted(row.slot, params) ||
                        (inheritedFromBaseMod && !baseModSlot.empty() && dst == baseModSlot);
        if (EditorGuiTexturePath(row.fieldId, dst, &browse, opts,
                                 row.supportsAi ? &generateAi : nullptr))
        {
            edited = true;
            if (!dst.empty())
            {
                EditorApp::AutoEnableMaterialSlot(params, row.slot);
            }
        }
        edited |= ResetIfClicked(dst, ref, &reset);
        if (browse)
        {
            onBrowse(row.slot);
        }
        if (generateAi && onGenerateAi)
        {
            onGenerateAi(row.slot);
        }
    }

    edited |= DrawMaterialUvAndParallaxSliders(params, base);
    return edited;
}

bool IsMaterialDerivedWater(const EditorScene &scene, const EditorMaterialTable &materials,
                            const std::string &matName)
{
    for (const EditorSurface &surf : scene.surfaces)
    {
        if (surf.kind == EditorSurfaceKind::Water &&
            (EqualsIgnoreCase(surf.textureName, matName.c_str()) ||
             EqualsIgnoreCase(materials.EffectiveNameFor(surf), matName.c_str())))
        {
            return true;
        }
    }
    return false;
}

bool DrawMaterialWaterOpticsControls(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool edited = false;

    static constexpr const char *kWaterModes[] = { "auto", "volume", "waterfall" };
    int32_t modeIdx = std::clamp(int32_t(params.waterMode), 0, 2);
    bool modeReset = false;
    if (EditorGuiCombo("material.water_mode", &modeIdx, kWaterModes, 3,
                       { params.waterMode != base.waterMode, true, nullptr, nullptr, &modeReset }))
    {
        params.waterMode = static_cast<EditorWaterMode>(modeIdx);
        edited = true;
    }
    edited |= ResetIfClicked(params.waterMode, base.waterMode, &modeReset);

    bool wcReset = false;
    const bool wcChanged =
        params.hasWaterColor != base.hasWaterColor || !ColorEq(params.waterColor, base.waterColor);
    if (EditorGuiColorHex("material.water_color", params.waterColor,
                          { wcChanged, true, nullptr, nullptr, &wcReset }))
    {
        params.hasWaterColor = true;
        edited = true;
    }
    if (wcReset)
    {
        params.hasWaterColor = base.hasWaterColor;
        std::copy_n(base.waterColor, 3, params.waterColor);
        edited = true;
    }

    bool wtrReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_transparency", &params.waterTransparency, 0.0f, 1.0f,
        { !AlmostEq(params.waterTransparency, base.waterTransparency), true, nullptr, "%.2f",
          &wtrReset });
    edited |= ResetIfClicked(params.waterTransparency, base.waterTransparency, &wtrReset);

    bool wiorReset = false;
    const char *wiorFmt = params.waterIor <= 0.0f ? "default (1.33)" : "%.2f";
    edited |= EditorGuiSliderFloat(
        "material.water_ior", &params.waterIor, 0.0f, 2.5f,
        { !AlmostEq(params.waterIor, base.waterIor), true, nullptr, wiorFmt, &wiorReset });
    edited |= ResetIfClicked(params.waterIor, base.waterIor, &wiorReset);

    bool wthReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_thickness", &params.waterThickness, 0.0f, 4.0f,
        { !AlmostEq(params.waterThickness, base.waterThickness), true, nullptr, "%.2f m",
          &wthReset });
    edited |= ResetIfClicked(params.waterThickness, base.waterThickness, &wthReset);

    bool wrefReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_reflection", &params.waterReflection, 0.0f, 2.0f,
        { !AlmostEq(params.waterReflection, base.waterReflection), true, nullptr, "%.2f",
          &wrefReset });
    edited |= ResetIfClicked(params.waterReflection, base.waterReflection, &wrefReset);

    return edited;
}

bool DrawMaterialWaterScrollRows(EditorMaterialParams &params, const EditorMaterialParams &base,
                                 const EditorTexture *tex)
{
    bool edited = false;
    float autoU = 0.0f;
    float autoV = 0.0f;
    ResolveEditorWaterShaderScroll(tex, autoU, autoV);
    float scrollU = params.hasWaterScroll ? params.waterScrollU : autoU;
    float scrollV = params.hasWaterScroll ? params.waterScrollV : autoV;

    char scrollUFmt[32] = "%.2f";
    char scrollVFmt[32] = "%.2f";
    if (!params.hasWaterScroll)
    {
        std::snprintf(scrollUFmt, sizeof(scrollUFmt), "auto (%.2f)", double(scrollU));
        std::snprintf(scrollVFmt, sizeof(scrollVFmt), "auto (%.2f)", double(scrollV));
    }

    const bool scrollUDiff =
        params.hasWaterScroll != base.hasWaterScroll ||
        (params.hasWaterScroll && !AlmostEq(params.waterScrollU, base.waterScrollU));
    const bool scrollVDiff =
        params.hasWaterScroll != base.hasWaterScroll ||
        (params.hasWaterScroll && !AlmostEq(params.waterScrollV, base.waterScrollV));

    bool suReset = false;
    if (EditorGuiSliderFloat("material.water_scroll_u", &scrollU, -8.0f, 8.0f,
                             { scrollUDiff, true, nullptr, scrollUFmt, &suReset }))
    {
        if (!params.hasWaterScroll)
        {
            params.waterScrollV = autoV;
        }
        params.hasWaterScroll = true;
        params.waterScrollU = scrollU;
        edited = true;
    }

    bool svReset = false;
    if (EditorGuiSliderFloat("material.water_scroll_v", &scrollV, -8.0f, 8.0f,
                             { scrollVDiff, true, nullptr, scrollVFmt, &svReset }))
    {
        if (!params.hasWaterScroll)
        {
            params.waterScrollU = autoU;
        }
        params.hasWaterScroll = true;
        params.waterScrollV = scrollV;
        edited = true;
    }

    if (suReset || svReset)
    {
        params.hasWaterScroll = base.hasWaterScroll;
        params.waterScrollU = base.waterScrollU;
        params.waterScrollV = base.waterScrollV;
        edited = true;
    }
    return edited;
}

bool DrawMaterialWaterFlowControls(EditorMaterialParams &params, const EditorMaterialParams &base,
                                   const EditorTexture *tex)
{
    bool edited = false;

    bool wsReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_wave_speed", &params.waterWaveSpeed, 0.0f, 4.0f,
        { !AlmostEq(params.waterWaveSpeed, base.waterWaveSpeed), true, nullptr, "%.2f", &wsReset });
    edited |= ResetIfClicked(params.waterWaveSpeed, base.waterWaveSpeed, &wsReset);

    bool wstReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_wave_strength", &params.waterWaveStrength, 0.0f, 4.0f,
        { !AlmostEq(params.waterWaveStrength, base.waterWaveStrength), true, nullptr, "%.2f",
          &wstReset });
    edited |= ResetIfClicked(params.waterWaveStrength, base.waterWaveStrength, &wstReset);

    bool wscReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_wave_scale", &params.waterWaveScale, 0.1f, 4.0f,
        { !AlmostEq(params.waterWaveScale, base.waterWaveScale), true, nullptr, "%.2f",
          &wscReset });
    edited |= ResetIfClicked(params.waterWaveScale, base.waterWaveScale, &wscReset);

    bool wfsReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_flow_stretch", &params.waterFlowStretch, 1.0f, 8.0f,
        { !AlmostEq(params.waterFlowStretch, base.waterFlowStretch), true, nullptr, "%.2f",
          &wfsReset });
    edited |= ResetIfClicked(params.waterFlowStretch, base.waterFlowStretch, &wfsReset);

    const float autoBlend = (tex != nullptr && tex->isNonTracedOverlay) ? 0.55f : 0.0f;
    float texBlendVal = params.waterTextureBlend >= 0.0f ? params.waterTextureBlend : autoBlend;
    char blendFmt[32] = "%.2f";
    if (params.waterTextureBlend < 0.0f)
    {
        std::snprintf(blendFmt, sizeof(blendFmt), "auto (%.2f)", double(texBlendVal));
    }
    bool tbReset = false;
    if (EditorGuiSliderFloat(
            "material.water_texture_blend", &texBlendVal, 0.0f, 1.0f,
            { !AlmostEq(params.waterTextureBlend, base.waterTextureBlend), true, nullptr, blendFmt,
              &tbReset }))
    {
        params.waterTextureBlend = texBlendVal;
        edited = true;
    }
    edited |= ResetIfClicked(params.waterTextureBlend, base.waterTextureBlend, &tbReset);

    edited |= DrawMaterialWaterScrollRows(params, base, tex);

    bool koReset = false;
    edited |= EditorGuiCheckbox(
        "material.water_keep_overlays", &params.waterKeepOverlays,
        { params.waterKeepOverlays != base.waterKeepOverlays, true, nullptr, nullptr, &koReset });
    edited |= ResetIfClicked(params.waterKeepOverlays, base.waterKeepOverlays, &koReset);

    return edited;
}

bool DrawMaterialWaterFoamControls(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool edited = false;

    bool fiReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_foam_intensity", &params.waterFoamIntensity, 0.0f, 2.0f,
        { !AlmostEq(params.waterFoamIntensity, base.waterFoamIntensity), true, nullptr, "%.2f",
          &fiReset });
    edited |= ResetIfClicked(params.waterFoamIntensity, base.waterFoamIntensity, &fiReset);

    bool fwReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_foam_width", &params.waterFoamWidth, 0.05f, 2.0f,
        { !AlmostEq(params.waterFoamWidth, base.waterFoamWidth), true, nullptr, "%.2f m",
          &fwReset });
    edited |= ResetIfClicked(params.waterFoamWidth, base.waterFoamWidth, &fwReset);

    bool fscReset = false;
    edited |= EditorGuiSliderFloat(
        "material.water_foam_scale", &params.waterFoamScale, 0.25f, 4.0f,
        { !AlmostEq(params.waterFoamScale, base.waterFoamScale), true, nullptr, "%.2f",
          &fscReset });
    edited |= ResetIfClicked(params.waterFoamScale, base.waterFoamScale, &fscReset);

    bool fcReset = false;
    edited |= EditorGuiColorHex(
        "material.water_foam_color", params.waterFoamColor,
        { !ColorEq(params.waterFoamColor, base.waterFoamColor), true, nullptr, nullptr, &fcReset });
    edited |= ResetVec3IfClicked(params.waterFoamColor, base.waterFoamColor, &fcReset);

    return edited;
}

bool DrawMaterialWaterSection(EditorMaterialParams &params, const EditorMaterialParams &base,
                              const EditorTexture *tex)
{
    EditorGuiSectionHeader("Water", "Per-material flow, optics, texture blend, and edge foam.");
    bool edited = false;
    edited |= DrawMaterialWaterOpticsControls(params, base);
    edited |= DrawMaterialWaterFlowControls(params, base, tex);
    edited |= DrawMaterialWaterFoamControls(params, base);
    return edited;
}

bool DrawMaterialAlphaMatteControls(EditorMaterialParams &params, const EditorMaterialParams &base,
                                    bool &outNeedOverlayInvalidate)
{
    bool edited = false;
    static constexpr const char *kMatteModes[] = {
        "none",
        "black (unmatte)",
        "white (unmatte)",
    };
    int32_t modeIdx = int32_t(params.alphaMatteMode);
    bool modeReset = false;
    if (EditorGuiCombo("material.alpha_matte", &modeIdx, kMatteModes, 3,
                       { params.alphaMatteMode != base.alphaMatteMode, true, nullptr, nullptr,
                         &modeReset }))
    {
        params.alphaMatteMode = EditorAlphaMatteMode(std::clamp(modeIdx, 0, 2));
        edited = true;
        outNeedOverlayInvalidate = true;
    }
    if (ResetIfClicked(params.alphaMatteMode, base.alphaMatteMode, &modeReset))
    {
        edited = true;
        outNeedOverlayInvalidate = true;
    }
    if (params.alphaMatteMode == EditorAlphaMatteMode::None)
    {
        return edited;
    }

    bool threshReset = false;
    edited |= EditorGuiSliderFloat(
        "material.alpha_matte_threshold", &params.alphaMatteThreshold, 0.0f, 0.50f,
        { !AlmostEq(params.alphaMatteThreshold, base.alphaMatteThreshold), true, nullptr, "%.2f",
          &threshReset });
    outNeedOverlayInvalidate |= ImGui::IsItemDeactivatedAfterEdit();
    if (ResetIfClicked(params.alphaMatteThreshold, base.alphaMatteThreshold, &threshReset))
    {
        edited = true;
        outNeedOverlayInvalidate = true;
    }

    bool softReset = false;
    edited |= EditorGuiSliderFloat(
        "material.alpha_matte_softness", &params.alphaMatteSoftness, 0.0f, 1.00f,
        { !AlmostEq(params.alphaMatteSoftness, base.alphaMatteSoftness), true, nullptr, "%.2f",
          &softReset });
    outNeedOverlayInvalidate |= ImGui::IsItemDeactivatedAfterEdit();
    if (ResetIfClicked(params.alphaMatteSoftness, base.alphaMatteSoftness, &softReset))
    {
        edited = true;
        outNeedOverlayInvalidate = true;
    }
    return edited;
}

bool DrawMaterialSurfaceSection(EditorMaterialParams &params, const EditorMaterialParams &base,
                                bool isDerivedWater, const EditorTexture *tex,
                                bool &outNeedOverlayInvalidate)
{
    EditorGuiSectionHeader("Surface", "Base tint, reflections and transmissive material type.");
    bool edited = false;

    bool baseReset = false;
    edited |= EditorGuiSliderFloat(
        "material.base_factor", &params.baseFactor, 0.0f, 4.0f,
        { !AlmostEq(params.baseFactor, base.baseFactor), true, nullptr, "%.2f", &baseReset });
    edited |= ResetIfClicked(params.baseFactor, base.baseFactor, &baseReset);

    bool mirrorReset = false;
    edited |= EditorGuiCheckbox("material.mirror", &params.mirror,
                                { params.mirror != base.mirror, true, nullptr, nullptr,
                                  &mirrorReset });
    edited |= ResetIfClicked(params.mirror, base.mirror, &mirrorReset);

    static constexpr const char *kTypes[] = { "none", "glass", "water" };
    int32_t typeIdx = int32_t(params.type);
    bool typeReset = false;
    if (EditorGuiCombo("material.type", &typeIdx, kTypes, 3,
                       { params.type != base.type, true, nullptr, nullptr, &typeReset }))
    {
        params.type = static_cast<EditorMaterialType>(typeIdx);
        edited = true;
    }
    edited |= ResetIfClicked(params.type, base.type, &typeReset);

    if (params.type == EditorMaterialType::Glass)
    {
        bool trReset = false;
        edited |= EditorGuiSliderFloat(
            "material.transparency", &params.transparency, 0.0f, 1.0f,
            { !AlmostEq(params.transparency, base.transparency), true, nullptr, "%.2f", &trReset });
        edited |= ResetIfClicked(params.transparency, base.transparency, &trReset);

        bool iorReset = false;
        const char *iorFmt = params.glassIor <= 0.0f ? "default (1.52)" : "%.2f";
        edited |= EditorGuiSliderFloat(
            "material.glass_ior", &params.glassIor, 0.0f, 2.5f,
            { !AlmostEq(params.glassIor, base.glassIor), true, nullptr, iorFmt, &iorReset });
        edited |= ResetIfClicked(params.glassIor, base.glassIor, &iorReset);

        bool thReset = false;
        edited |= EditorGuiSliderFloat(
            "material.glass_thickness", &params.glassThickness, 0.0f, 32.0f,
            { !AlmostEq(params.glassThickness, base.glassThickness), true, nullptr, "%.2f",
              &thReset });
        edited |= ResetIfClicked(params.glassThickness, base.glassThickness, &thReset);

        bool gcReset = false;
        edited |= EditorGuiColorHex(
            "material.glass_color", params.glassColor,
            { !ColorEq(params.glassColor, base.glassColor), true, nullptr, nullptr, &gcReset });
        edited |= ResetVec3IfClicked(params.glassColor, base.glassColor, &gcReset);
    }
    else if (params.type == EditorMaterialType::Water ||
             (params.type == EditorMaterialType::None && isDerivedWater))
    {
        edited |= DrawMaterialWaterSection(params, base, tex);
    }
    edited |= DrawMaterialAlphaMatteControls(params, base, outNeedOverlayInvalidate);

    EditorGuiSectionHeader("Model");
    bool exReset = false;
    edited |= EditorGuiCheckbox("material.exact_normals", &params.exactNormals,
                                { params.exactNormals != base.exactNormals, true, nullptr, nullptr,
                                  &exReset });
    edited |= ResetIfClicked(params.exactNormals, base.exactNormals, &exReset);

    bool frReset = false;
    edited |= EditorGuiCheckbox("material.force_rasterize", &params.forceRasterize,
                                { params.forceRasterize != base.forceRasterize, true, nullptr,
                                  nullptr, &frReset });
    edited |= ResetIfClicked(params.forceRasterize, base.forceRasterize, &frReset);
    return edited;
}

size_t CountMaterialMediumVolumes(const std::vector<EditorResolvedMediumVolume> &volumes,
                                  const std::string &matName)
{
    size_t count = 0u;
    for (const EditorResolvedMediumVolume &vol : volumes)
    {
        if (EqualsIgnoreCase(vol.materialName, matName.c_str()))
        {
            count++;
        }
    }
    return count;
}

const char *MediumFloatFmt(float value, bool hasNegOff, const char *zeroLabel)
{
    if (AlmostEq(value, 0.0f))
    {
        return zeroLabel;
    }
    if (hasNegOff && value < 0.0f)
    {
        return "off";
    }
    return "%.2f";
}

bool DrawMaterialParticleMediumSliders(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    struct MediumRow
    {
        const char *fieldId;
        float *val;
        float baseVal;
        float lo;
        float hi;
        bool hasNegOff;
        const char *zeroLabel;
    };
    const MediumRow rows[] = {
        { "material.medium_density", &params.particleMediumDensity, base.particleMediumDensity, 0.0f,
          4.0f, false, "default" },
        { "material.medium_viscosity", &params.particleMediumViscosity,
          base.particleMediumViscosity, -0.1f, 12.0f, true, "default" },
        { "material.medium_gravity", &params.particleMediumGravityScale,
          base.particleMediumGravityScale, 0.0f, 3.0f, false, "default (1.0)" },
        { "material.medium_turbulence", &params.particleMediumTurbulenceStrength,
          base.particleMediumTurbulenceStrength, -0.1f, 6.0f, true, "default" },
        { "material.medium_turb_freq", &params.particleMediumTurbulenceFrequency,
          base.particleMediumTurbulenceFrequency, 0.0f, 6.0f, false, "default" },
        { "material.medium_quench", &params.particleMediumQuench, base.particleMediumQuench, -0.1f,
          20.0f, true, "default" },
        { "material.medium_hazard", &params.particleMediumHazard, base.particleMediumHazard, -0.1f,
          10.0f, true, "default" },
        { "material.medium_depth", &params.particleMediumDepth, base.particleMediumDepth, 0.0f,
          16.0f, false, "auto" },
    };

    bool edited = false;
    for (const MediumRow &r : rows)
    {
        bool reset = false;
        const char *fmt = MediumFloatFmt(*r.val, r.hasNegOff, r.zeroLabel);
        EditorGuiRowOpts opts{ !AlmostEq(*r.val, r.baseVal), true, nullptr, fmt, &reset };
        edited |= EditorGuiSliderFloat(r.fieldId, r.val, r.lo, r.hi, opts);
        if (reset)
        {
            *r.val = r.baseVal;
            edited = true;
        }
    }

    bool flowReset = false;
    edited |= EditorGuiVec3Input("material.medium_flow", params.particleMediumFlow, 0.1f,
                                 { !Vec3Eq(params.particleMediumFlow, base.particleMediumFlow),
                                   true, nullptr, "%.2f", &flowReset });
    for (float &c : params.particleMediumFlow)
    {
        c = std::clamp(c, -10.0f, 10.0f);
    }
    edited |= ResetVec3IfClicked(params.particleMediumFlow, base.particleMediumFlow, &flowReset);

    static constexpr const char *kEntryLabels[] = { "auto", "solid", "pass-through" };
    int32_t entryIdx = std::clamp(params.particleMediumPassThrough + 1, 0, 2);
    bool entryReset = false;
    if (EditorGuiCombo("material.surface_entry", &entryIdx, kEntryLabels, 3,
                       { params.particleMediumPassThrough != base.particleMediumPassThrough, true,
                         nullptr, nullptr, &entryReset }))
    {
        params.particleMediumPassThrough = entryIdx - 1;
        edited = true;
    }
    edited |= ResetIfClicked(params.particleMediumPassThrough, base.particleMediumPassThrough, &entryReset);
    return edited;
}

bool DrawMaterialParticleMediumSection(EditorMaterialParams &params,
                                     const EditorMaterialParams &base, size_t activeVolumeCount)
{
    EditorGuiSectionHeader(
        "Particle Medium",
        "Assign fluid physics (water, slime, lava) directly to existing level pools using this material.");
    static constexpr const char *kMediaTypes[] = { "none", "water", "slime", "lava", "custom" };
    int32_t medIdx = int32_t(params.particleMedium);
    bool medReset = false;
    bool edited = false;
    if (EditorGuiCombo("material.particle_medium", &medIdx, kMediaTypes, 5,
                       { params.particleMedium != base.particleMedium, true, nullptr, nullptr,
                         &medReset }))
    {
        params.particleMedium = static_cast<EditorParticleMediumType>(medIdx);
        edited = true;
    }
    edited |= ResetIfClicked(params.particleMedium, base.particleMedium, &medReset);

    if (params.particleMedium == EditorParticleMediumType::None)
    {
        return edited;
    }

    ImGui::TextDisabled("Active level volumes: %zu", activeVolumeCount);
    edited |= DrawMaterialParticleMediumSliders(params, base);
    return edited;
}

bool DrawMaterialLightShaftSliders(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool edited = false;

    bool lspReset = false;
    edited |= EditorGuiSliderFloat(
        "material.light_shafts_power", &params.lightShaftsPower, 0.0f, 16.0f,
        { !AlmostEq(params.lightShaftsPower, base.lightShaftsPower), true, nullptr, "%.2f",
          &lspReset });
    edited |= ResetIfClicked(params.lightShaftsPower, base.lightShaftsPower, &lspReset);

    bool lsdReset = false;
    edited |= EditorGuiSliderFloat(
        "material.light_shafts_distance", &params.lightShaftsDistance, 0.0f, 25.0f,
        { !AlmostEq(params.lightShaftsDistance, base.lightShaftsDistance), true, nullptr, "%.2f",
          &lsdReset });
    edited |= ResetIfClicked(params.lightShaftsDistance, base.lightShaftsDistance, &lsdReset);

    bool lsfReset = false;
    edited |= EditorGuiSliderFloat(
        "material.light_shafts_falloff", &params.lightShaftsFalloff, 0.0f, 4.0f,
        { !AlmostEq(params.lightShaftsFalloff, base.lightShaftsFalloff), true, nullptr, "%.2f",
          &lsfReset });
    edited |= ResetIfClicked(params.lightShaftsFalloff, base.lightShaftsFalloff, &lsfReset);

    return edited;
}

bool DrawMaterialLightMinAreaRow(EditorMaterialParams &params, const EditorMaterialParams &base,
                                 float globalMinArea)
{
    const float minFloor = std::max(0.0f, globalMinArea);
    float minAreaUi = std::max(params.lightMinArea, minFloor);
    bool lmaReset = false;
    bool edited = false;
    if (EditorGuiSliderFloat(
            "material.light_min_area", &minAreaUi, minFloor, 1024.0f,
            { !AlmostEq(params.lightMinArea, base.lightMinArea), true, nullptr, "%.1f",
              &lmaReset }))
    {
        params.lightMinArea = std::max(minAreaUi, minFloor);
        edited = true;
    }
    if (ResetIfClicked(params.lightMinArea, base.lightMinArea, &lmaReset))
    {
        edited = true;
    }
    return edited;
}

bool DrawMaterialLightFocusAndConeRows(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool edited = false;

    bool lfReset = false;
    float focusUi = params.lightFocus < 0.0f ? (params.lightProjector ? 45.0f : 0.0f) : params.lightFocus;
    const char *focusFmt = params.lightFocus < 0.0f ? "auto (%.0f)" : "%.1f";
    if (EditorGuiSliderFloat("material.light_focus", &focusUi, 0.0f, 180.0f,
                             { !AlmostEq(params.lightFocus, base.lightFocus), true, nullptr,
                               focusFmt, &lfReset }))
    {
        params.lightFocus = focusUi;
        edited = true;
    }
    edited |= ResetIfClicked(params.lightFocus, base.lightFocus, &lfReset);

    bool lfsReset = false;
    float softUi =
        params.lightFocusSoft < 0.0f ? (params.lightProjector ? 45.0f : 0.1f * focusUi) : params.lightFocusSoft;
    const char *softFmt = params.lightFocusSoft < 0.0f ? "auto (%.1f)" : "%.1f";
    if (EditorGuiSliderFloat("material.light_focus_soft", &softUi, 0.0f, 180.0f,
                             { !AlmostEq(params.lightFocusSoft, base.lightFocusSoft), true, nullptr,
                               softFmt, &lfsReset }))
    {
        params.lightFocusSoft = softUi;
        edited = true;
    }
    edited |= ResetIfClicked(params.lightFocusSoft, base.lightFocusSoft, &lfsReset);

    bool stReset = false;
    edited |= EditorGuiCheckbox(
        "material.light_styles", &params.lightStyles,
        { params.lightStyles != base.lightStyles, true, nullptr, nullptr, &stReset });
    edited |= ResetIfClicked(params.lightStyles, base.lightStyles, &stReset);

    bool gpReset = false;
    edited |= EditorGuiCheckbox(
        "material.light_projector", &params.lightProjector,
        { params.lightProjector != base.lightProjector, true, nullptr, nullptr, &gpReset });
    edited |= ResetIfClicked(params.lightProjector, base.lightProjector, &gpReset);

    return edited;
}

bool DrawMaterialHeatHazeControls(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    bool edited = false;

    bool hhReset = false;
    edited |= EditorGuiCheckbox("material.heat_haze", &params.heatHaze,
                                { params.heatHaze != base.heatHaze, true, nullptr, nullptr,
                                  &hhReset });
    edited |= ResetIfClicked(params.heatHaze, base.heatHaze, &hhReset);
    if (!params.heatHaze)
    {
        return edited;
    }

    bool hhsReset = false;
    edited |= EditorGuiSliderFloat(
        "material.heat_haze_strength", &params.heatHazeStrength, 0.0f, 8.0f,
        { !AlmostEq(params.heatHazeStrength, base.heatHazeStrength), true, nullptr, "%.2f",
          &hhsReset });
    edited |= ResetIfClicked(params.heatHazeStrength, base.heatHazeStrength, &hhsReset);

    bool hhrReset = false;
    const char *radFmt = params.heatHazeRadius <= 0.0f ? "auto" : "%.2f m";
    edited |= EditorGuiSliderFloat(
        "material.heat_haze_radius", &params.heatHazeRadius, 0.0f, 10.0f,
        { !AlmostEq(params.heatHazeRadius, base.heatHazeRadius), true, nullptr, radFmt,
          &hhrReset });
    edited |= ResetIfClicked(params.heatHazeRadius, base.heatHazeRadius, &hhrReset);

    bool hhhReset = false;
    edited |= EditorGuiSliderFloat(
        "material.heat_haze_height", &params.heatHazeHeight, 0.1f, 10.0f,
        { !AlmostEq(params.heatHazeHeight, base.heatHazeHeight), true, nullptr, "%.2f m",
          &hhhReset });
    edited |= ResetIfClicked(params.heatHazeHeight, base.heatHazeHeight, &hhhReset);
    return edited;
}

bool DrawMaterialLightColorControls(const std::string &matName, EditorMaterialParams &params,
                                    const EditorMaterialParams &base)
{
    bool edited = false;
    bool ovReset = false;
    const bool ovChanged =
        params.hasLightColor != base.hasLightColor ||
        (params.hasLightColor && !ColorEq(params.lightColor, base.lightColor));
    edited |= EditorGuiCheckbox("material.light_color_override", &params.hasLightColor,
                                { ovChanged, true, nullptr, nullptr, &ovReset });
    if (ovReset)
    {
        params.hasLightColor = base.hasLightColor;
        std::copy_n(base.lightColor, 3, params.lightColor);
        edited = true;
    }

    if (params.hasLightColor)
    {
        bool lcReset = false;
        const bool lcChanged = !ColorEq(params.lightColor, base.lightColor);
        ImGui::PushID(matName.c_str());
        const bool lcEdited = EditorGuiLightColor(
            "material.light_color", params.lightColor, nullptr,
            { lcChanged, true, nullptr, nullptr, &lcReset });
        ImGui::PopID();
        if (lcEdited)
        {
            edited = true;
        }
        if (lcReset)
        {
            std::copy_n(base.lightColor, 3, params.lightColor);
            edited = true;
        }
    }
    return edited;
}

bool DrawMaterialLightSection(const std::string &matName, EditorMaterialParams &params,
                              const EditorMaterialParams &base, float globalMinArea,
                              bool autoEmissiveActive)
{
    EditorGuiSectionHeader("Light", "Area light emission parameters when surface casts light.");
    bool edited = false;

    bool isLightReset = false;
    edited |= EditorGuiCheckbox("material.is_light", &params.luma,
                                { params.luma != base.luma, true, nullptr, nullptr, &isLightReset });
    edited |= ResetIfClicked(params.luma, base.luma, &isLightReset);

    if (params.luma)
    {
        edited |= DrawMaterialLightColorControls(matName, params, base);

        bool lbReset = false;
        edited |= EditorGuiLightPowerSlider(
            "material.light_brightness", &params.lightBrightness,
            { !AlmostEq(params.lightBrightness, base.lightBrightness), true, nullptr, nullptr,
              &lbReset });
        edited |= ResetIfClicked(params.lightBrightness, base.lightBrightness, &lbReset);

        edited |= DrawMaterialLightMinAreaRow(params, base, globalMinArea);
        edited |= DrawMaterialLightFocusAndConeRows(params, base);

        bool lsReset = false;
        edited |= EditorGuiCheckbox(
            "material.light_shafts", &params.lightShafts,
            { params.lightShafts != base.lightShafts, true, nullptr, nullptr, &lsReset });
        edited |= ResetIfClicked(params.lightShafts, base.lightShafts, &lsReset);

        if (params.lightShafts)
        {
            edited |= DrawMaterialLightShaftSliders(params, base);
        }
    }
    else if (autoEmissiveActive)
    {
        ImGui::TextDisabled("Emissive NEE is on: emissive texture still casts automatic fill light.");
    }

    return edited;
}

bool DrawMaterialHeatHazeSection(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    EditorGuiSectionHeader(
        "Heat Haze",
        "Refractive rising heat distortion above hot surfaces (works without Cast Area Light).");
    return DrawMaterialHeatHazeControls(params, base);
}

static constexpr const char *kLumaBlendLabels[] = {
    "cvar", "off", "normal", "screen", "overlay", "hard light", "color dodge",
};

enum class MaskBlockKind
{
    Color,
    Polygon,
    Brush,
};

template <typename Block>
MaskBlockKind MaskBlockKindOf(const Block &block)
{
    if (IsBrushBlock(block))
    {
        return MaskBlockKind::Brush;
    }
    return IsPolygonBlock(block) ? MaskBlockKind::Polygon : MaskBlockKind::Color;
}

template <typename Block>
std::string FormatMaskBlockLabel(size_t index, const Block &block)
{
    char buf[48] = {};
    const MaskBlockKind kind = MaskBlockKindOf(block);

    if (kind == MaskBlockKind::Brush)
    {
        std::snprintf(buf, sizeof(buf), "Brush %zu", index + 1);
    }
    else if (kind == MaskBlockKind::Polygon)
    {
        std::snprintf(buf, sizeof(buf), "Mask %zu (%zu pts)", index + 1, block.polyUv.size() / 2);
    }
    else
    {
        std::snprintf(buf, sizeof(buf), "Color %zu (%02X%02X%02X)", index + 1,
                      int(std::lround(std::clamp(block.color[0], 0.0f, 1.0f) * 255.0f)),
                      int(std::lround(std::clamp(block.color[1], 0.0f, 1.0f) * 255.0f)),
                      int(std::lround(std::clamp(block.color[2], 0.0f, 1.0f) * 255.0f)));
    }

    return buf;
}

template <typename Block>
bool DrawMaskBlockHeader(const char *actionId, size_t index, Block &block, Block &clipboard,
                         bool &clipboardValid, bool &outRemove)
{
    const std::string header = FormatMaskBlockLabel(index, block);
    const bool canPaste =
        clipboardValid && MaskBlockKindOf(clipboard) == MaskBlockKindOf(block);
    const float startX = ImGui::GetCursorPosX();
    const float availW = EditorGuiRowAvailWidth();
    const float actionsW = EditorGuiBlockActionsWidth(true);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float maxTextW = std::max(80.0f * EditorGuiScale(), availW - actionsW - spacing);
    const std::string shown = EditorGuiEllipsize(header.c_str(), maxTextW);

    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(shown.c_str());
    if (shown != header && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", header.c_str());
    }
    ImGui::SameLine(startX + availW - actionsW);

    const uint32_t actions = EditorGuiBlockActions(actionId, true, canPaste, true);
    bool pasted = false;

    if ((actions & kEditorGuiActionCopy) != 0)
    {
        clipboard = block;
        clipboardValid = true;
    }

    if ((actions & kEditorGuiActionPaste) != 0 && canPaste)
    {
        block = clipboard;
        pasted = true;
    }

    outRemove = (actions & kEditorGuiActionRemove) != 0;
    return pasted;
}

struct OverlayMaskCacheEntry
{
    bool valid = false;
    std::string texName;
    uint32_t texWidth = 0;
    uint32_t texHeight = 0;
    const uint8_t *rgbaPtr = nullptr;
    bool isGloss = false;
    float color[3] = {};
    float threshold = 0.0f;
    float feather = 0.0f;
    std::vector<float> polyUv;
    uint32_t brushWidth = 0;
    uint32_t brushHeight = 0;
    std::vector<uint8_t> brushMask;
    std::vector<float> mask;
};

bool OverlayTextureMatches(const OverlayMaskCacheEntry &cache, const EditorTexture *previewTex,
                         const uint8_t *rgba, bool isGloss)
{
    return cache.valid && cache.texWidth == previewTex->width &&
           cache.texHeight == previewTex->height && cache.rgbaPtr == rgba &&
           cache.texName == previewTex->name && cache.isGloss == isGloss;
}

template <typename Block>
bool OverlayBlockColorMatches(const OverlayMaskCacheEntry &cache, const Block &block)
{
    return cache.color[0] == block.color[0] && cache.color[1] == block.color[1] &&
           cache.color[2] == block.color[2] && cache.threshold == block.threshold &&
           cache.feather == block.feather;
}

template <typename Block>
bool OverlayCacheMatches(const OverlayMaskCacheEntry &cache, const Block &block,
                         const EditorTexture *previewTex, const uint8_t *rgba, bool isGloss)
{
    return OverlayTextureMatches(cache, previewTex, rgba, isGloss) &&
           OverlayBlockColorMatches(cache, block) && cache.polyUv == block.polyUv &&
           cache.brushWidth == block.brushWidth && cache.brushHeight == block.brushHeight &&
           cache.brushMask == block.brushMask;
}

template <typename Block>
const std::vector<float> *ComputeOverlayMaskCached(const Block &block,
                                                   const EditorTexture *previewTex, bool isGloss)
{
    if (previewTex == nullptr || previewTex->width == 0 || previewTex->height == 0)
    {
        return nullptr;
    }

    static OverlayMaskCacheEntry s_caches[2];
    OverlayMaskCacheEntry &cache = s_caches[isGloss ? 1 : 0];
    const size_t minRgbaBytes = size_t(previewTex->width) * size_t(previewTex->height) * 4;
    const uint8_t *rgba = previewTex->rgba.size() >= minRgbaBytes ? previewTex->rgba.data() : nullptr;

    if (!OverlayCacheMatches(cache, block, previewTex, rgba, isGloss))
    {
        cache.valid = true;
        cache.texName = previewTex->name;
        cache.texWidth = previewTex->width;
        cache.texHeight = previewTex->height;
        cache.rgbaPtr = rgba;
        cache.isGloss = isGloss;
        std::copy_n(block.color, 3, cache.color);
        cache.threshold = block.threshold;
        cache.feather = block.feather;
        cache.polyUv = block.polyUv;
        cache.brushWidth = block.brushWidth;
        cache.brushHeight = block.brushHeight;
        cache.brushMask = block.brushMask;

        const EditorMaskEvalSpec spec{ block.color,      block.threshold,  block.feather,
                                       1.0f,             &block.polyUv,    &block.brushMask,
                                       block.brushWidth, block.brushHeight, isGloss };
        ComputeEditorMask(spec, rgba, previewTex->width, previewTex->height, cache.mask, nullptr);
    }

    return cache.mask.empty() ? nullptr : &cache.mask;
}

template <typename Block>
void ResampleBrushMaskIfNeeded(Block &block, const EditorTexture *previewTex)
{
    if (previewTex == nullptr || previewTex->width == 0 || previewTex->height == 0)
    {
        return;
    }
    const size_t dstPixels = size_t(previewTex->width) * size_t(previewTex->height);
    if (block.brushWidth == previewTex->width && block.brushHeight == previewTex->height &&
        block.brushMask.size() == dstPixels)
    {
        return;
    }

    if (IsBrushBlock(block))
    {
        std::vector<float> resampled;
        const EditorMaskEvalSpec spec{ nullptr, 0.0f, 0.0f, 1.0f, nullptr, &block.brushMask,
                                       block.brushWidth, block.brushHeight, false };
        ComputeEditorMask(spec, nullptr, previewTex->width, previewTex->height, resampled, nullptr);
        block.brushMask.resize(dstPixels);
        for (size_t i = 0; i < dstPixels; i++)
        {
            block.brushMask[i] =
                uint8_t(std::clamp(std::lround(resampled[i] * 255.0f), 0l, 255l));
        }
    }
    else
    {
        block.brushMask.assign(dstPixels, 0);
    }
    block.brushWidth = previewTex->width;
    block.brushHeight = previewTex->height;
}

bool FillBrushMaskBytes(std::vector<uint8_t> &mask, uint8_t value)
{
    const bool anyDiff =
        std::any_of(mask.begin(), mask.end(), [value](uint8_t v) { return v != value; });
    if (!anyDiff)
    {
        return false;
    }
    std::fill(mask.begin(), mask.end(), value);
    return true;
}

template <typename Block>
bool DrawBrushMaskPreview(const char *brushId, Block &block, uint64_t previewHandle,
                          const EditorTexture *previewTex, const std::vector<float> *overlayMask)
{
    static EditorBrushToolSettings s_tool;
    bool edited = false;

    EditorGuiSliderFloat("material.brush_size", &s_tool.radiusTexels, 1.0f, 64.0f,
                         { false, true, nullptr, "%.1f px" });
    EditorGuiSliderFloat("material.brush_hardness", &s_tool.hardness, 0.0f, 1.0f,
                         { false, true, nullptr, "%.2f" });
    EditorGuiSliderFloat("material.brush_opacity", &s_tool.opacity, 0.0f, 1.0f,
                         { false, true, nullptr, "%.2f" });
    EditorGuiCheckbox("material.brush_erase", &s_tool.erase, { s_tool.erase, true });

    if (previewHandle != 0 && previewTex != nullptr && previewTex->width > 0 &&
        previewTex->height > 0)
    {
        ResampleBrushMaskIfNeeded(block, previewTex);
        edited |= EditorBrushEdit(brushId, previewHandle, previewTex->width, previewTex->height,
                                  block.brushMask, s_tool, overlayMask);
    }
    else
    {
        ImGui::TextDisabled("Texture preview unavailable.");
    }

    ImGui::Spacing();
    static constexpr const char *kBrushBtns[] = { "Clear brush", "Fill brush" };
    const int32_t brushAction = EditorGuiButtonRow(kBrushBtns, nullptr, 2);
    if (brushAction == 0)
    {
        edited |= FillBrushMaskBytes(block.brushMask, uint8_t(0));
    }
    else if (brushAction == 1)
    {
        edited |= FillBrushMaskBytes(block.brushMask, uint8_t(255));
    }

    return edited;
}

bool PickTextureColorPixel(const char *pickId, uint64_t previewHandle,
                           const EditorTexture *previewTex, float outColor[3],
                           const std::vector<float> *overlayMask)
{
    if (previewHandle == 0 || previewTex == nullptr || previewTex->width == 0 ||
        previewTex->height == 0)
    {
        ImGui::TextDisabled("Texture preview unavailable.");
        return false;
    }

    float u = 0.5f;
    float v = 0.5f;
    if (!EditorImagePick(pickId, previewHandle, previewTex->width, previewTex->height, u, v,
                         overlayMask))
    {
        return false;
    }

    const size_t pixels = size_t(previewTex->width) * size_t(previewTex->height) * 4;
    if (previewTex->rgba.size() < pixels)
    {
        return false;
    }

    const int32_t px =
        std::clamp(int32_t(u * float(previewTex->width)), 0, int32_t(previewTex->width) - 1);
    const int32_t py =
        std::clamp(int32_t(v * float(previewTex->height)), 0, int32_t(previewTex->height) - 1);
    const uint8_t *pixel =
        previewTex->rgba.data() + (size_t(py) * size_t(previewTex->width) + size_t(px)) * 4;

    outColor[0] = float(pixel[0]) / 255.0f;
    outColor[1] = float(pixel[1]) / 255.0f;
    outColor[2] = float(pixel[2]) / 255.0f;
    return true;
}

bool DrawUvPolygonMaskPreview(const char *maskId, std::vector<float> &polyUv,
                              uint64_t previewHandle, const EditorTexture *previewTex,
                              const std::vector<float> *overlayMask)
{
    bool edited = false;

    if (previewHandle != 0 && previewTex != nullptr && previewTex->width > 0 &&
        previewTex->height > 0)
    {
        edited |= EditorPolygonEdit(maskId, previewHandle, previewTex->width, previewTex->height,
                                    polyUv, 16, overlayMask);
    }
    else
    {
        ImGui::TextDisabled("Texture preview unavailable.");
    }

    ImGui::Spacing();
    if (ImGui::Button("Reset mask", ImVec2(EditorGuiFitButtonWidth("Reset mask"), 0.0f)))
    {
        polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
        edited = true;
    }

    return edited;
}

struct BlockColorUiLabels
{
    const char *colorId;
    const char *pickId;
    const char *thresholdId;
};

template <typename Block>
bool DrawColorBlockPickerAndThreshold(const BlockColorUiLabels &ui, Block &block,
                                      const Block *baseBlock, uint64_t previewHandle,
                                      const EditorTexture *previewTex,
                                      const std::vector<float> *overlayMask)
{
    bool edited = false;
    const bool clrChanged = baseBlock != nullptr && !ColorEq(block.color, baseBlock->color);
    bool clrReset = false;

    edited |= EditorGuiColorRow(
        ui.colorId, block.color,
        { clrChanged, true, nullptr, nullptr, baseBlock ? &clrReset : nullptr });

    if (baseBlock != nullptr)
    {
        edited |= ResetVec3IfClicked(block.color, baseBlock->color, &clrReset);
    }

    edited |= PickTextureColorPixel(ui.pickId, previewHandle, previewTex, block.color, overlayMask);

    const bool thrChanged = baseBlock != nullptr && !AlmostEq(block.threshold, baseBlock->threshold);
    bool thrReset = false;
    edited |= EditorGuiSliderFloat(
        ui.thresholdId, &block.threshold, 0.0f, 1.0f,
        { thrChanged, true, nullptr, "%.3f", baseBlock ? &thrReset : nullptr });

    if (baseBlock != nullptr)
    {
        edited |= ResetIfClicked(block.threshold, baseBlock->threshold, &thrReset);
    }

    return edited;
}

template <typename Block>
bool DrawMaskBlockFeatherSlider(const char *fieldId, Block &block, const Block *baseBlock)
{
    bool edited = false;
    const bool ftChanged = baseBlock != nullptr && !AlmostEq(block.feather, baseBlock->feather);
    bool ftReset = false;
    int32_t feather = std::clamp(int32_t(std::lround(block.feather)), 0, kEditorMaskFeatherMax);

    if (EditorGuiSliderInt(fieldId, &feather, 0, kEditorMaskFeatherMax,
                           { ftChanged, true, nullptr, "%d", baseBlock ? &ftReset : nullptr }))
    {
        block.feather = float(feather);
        edited = true;
    }

    if (baseBlock != nullptr)
    {
        edited |= ResetIfClicked(block.feather, baseBlock->feather, &ftReset);
    }

    return edited;
}

bool DrawBlockUnitFloatSlider(const char *fieldId, float &value, const float *baseVal)
{
    const bool changed = baseVal != nullptr && !AlmostEq(value, *baseVal);
    bool reset = false;
    bool edited = EditorGuiSliderFloat(
        fieldId, &value, 0.0f, 1.0f,
        { changed, true, nullptr, "%.2f", baseVal != nullptr ? &reset : nullptr });
    if (baseVal != nullptr)
    {
        edited |= ResetIfClicked(value, *baseVal, &reset);
    }
    return edited;
}

bool DrawLumaColorPreview(EditorEmissiveBlock &block, const EditorEmissiveBlock *baseBlock,
                          uint64_t previewHandle, const EditorTexture *previewTex,
                          const std::vector<float> *overlayMask)
{
    static constexpr BlockColorUiLabels kUi{
        "material.luma_color",
        "##color_pick",
        "material.luma_threshold",
    };
    return DrawColorBlockPickerAndThreshold(kUi, block, baseBlock, previewHandle, previewTex,
                                            overlayMask);
}

bool DrawGlossColorPreview(EditorGlossBlock &block, const EditorGlossBlock *baseBlock,
                           uint64_t previewHandle, const EditorTexture *previewTex,
                           const std::vector<float> *overlayMask)
{
    static constexpr BlockColorUiLabels kUi{
        "material.gloss_color",
        "##gloss_color_pick",
        "material.gloss_threshold",
    };
    return DrawColorBlockPickerAndThreshold(kUi, block, baseBlock, previewHandle, previewTex,
                                            overlayMask);
}

bool DrawSssColorPreview(EditorSssBlock &block, const EditorSssBlock *baseBlock,
                         uint64_t previewHandle, const EditorTexture *previewTex,
                         const std::vector<float> *overlayMask)
{
    static constexpr BlockColorUiLabels kUi{
        "material.sss_block_color",
        "##sss_color_pick",
        "material.sss_block_threshold",
    };
    return DrawColorBlockPickerAndThreshold(kUi, block, baseBlock, previewHandle, previewTex,
                                            overlayMask);
}

bool DrawGlossBlockShadingControls(EditorGlossBlock &block, const EditorGlossBlock *baseBlock)
{
    bool edited = DrawMaskBlockFeatherSlider("material.gloss_feather", block, baseBlock);
    edited |= DrawBlockUnitFloatSlider("material.gloss_roughness", block.roughness,
                                       baseBlock != nullptr ? &baseBlock->roughness : nullptr);
    edited |= DrawBlockUnitFloatSlider("material.gloss_metalness", block.metalness,
                                       baseBlock != nullptr ? &baseBlock->metalness : nullptr);
    return edited;
}

template <typename Block>
bool DrawFactorBlockControls(const char *featherId, const char *factorId, Block &block,
                             const Block *baseBlock)
{
    bool edited = DrawMaskBlockFeatherSlider(featherId, block, baseBlock);
    edited |= DrawBlockUnitFloatSlider(factorId, block.factor,
                                       baseBlock != nullptr ? &baseBlock->factor : nullptr);
    return edited;
}

bool DrawSssBlockControls(EditorSssBlock &block, const EditorSssBlock *baseBlock)
{
    return DrawFactorBlockControls("material.sss_block_feather", "material.sss_block_factor", block,
                                   baseBlock);
}

bool DrawLumaBlockToneControls(EditorEmissiveBlock &block, const EditorEmissiveBlock *baseBlock)
{
    bool edited = DrawMaskBlockFeatherSlider("material.luma_feather", block, baseBlock);

    const bool fcChanged = baseBlock != nullptr && !AlmostEq(block.factor, baseBlock->factor);
    bool fcReset = false;
    edited |= EditorGuiSliderFloat(
        "material.emissive_factor", &block.factor, 0.0f, 5.0f,
        { fcChanged, true, nullptr, "%.2f", baseBlock ? &fcReset : nullptr });

    if (baseBlock != nullptr)
    {
        edited |= ResetIfClicked(block.factor, baseBlock->factor, &fcReset);
    }

    int32_t blendIdx = block.blend < 0 ? 0 : std::min<int32_t>(block.blend + 1, 6);
    bool blReset = false;
    const bool blDiff = baseBlock != nullptr && block.blend != baseBlock->blend;

    if (EditorGuiCombo("material.luma_blend", &blendIdx, kLumaBlendLabels, 7,
                       { blDiff, true, nullptr, nullptr, baseBlock ? &blReset : nullptr }))
    {
        block.blend = blendIdx - 1;
        edited = true;
    }

    if (baseBlock != nullptr)
    {
        edited |= ResetIfClicked(block.blend, baseBlock->blend, &blReset);
    }

    return edited;
}

bool DrawLightOriginAndOffset(EditorLight &light, const EditorLight *baseLight)
{
    bool edited = false;

    const bool posDiff = baseLight != nullptr && !Vec3Eq(light.position, baseLight->position);
    bool posReset = false;
    edited |= EditorGuiVec3Input("light.origin", light.position, 2.0f,
                                 { posDiff, true, nullptr, nullptr, baseLight ? &posReset : nullptr });
    if (baseLight != nullptr)
    {
        edited |= ResetVec3IfClicked(light.position, baseLight->position, &posReset);
    }

    const bool hoDiff = baseLight != nullptr && light.hasOffset != baseLight->hasOffset;
    bool hoReset = false;
    edited |= EditorGuiCheckbox("light.has_offset", &light.hasOffset,
                                { hoDiff, true, nullptr, nullptr, baseLight ? &hoReset : nullptr });
    if (baseLight != nullptr)
    {
        edited |= ResetIfClicked(light.hasOffset, baseLight->hasOffset, &hoReset);
    }

    if (light.hasOffset)
    {
        const bool offDiff = baseLight != nullptr && !Vec3Eq(light.offset, baseLight->offset);
        bool offReset = false;
        edited |= EditorGuiVec3Input("light.offset", light.offset, 1.0f,
                                     { offDiff, true, nullptr, nullptr, baseLight ? &offReset : nullptr });
        if (baseLight != nullptr)
        {
            edited |= ResetVec3IfClicked(light.offset, baseLight->offset, &offReset);
        }
    }
    return edited;
}

bool DrawLightRadiusControl(EditorLight &light, const EditorLight *baseLight)
{
    bool edited = false;
    float radiusM = light.radius / kEditorUnitsPerMeter;
    const bool radDiff = baseLight != nullptr && !AlmostEq(light.radius, baseLight->radius);
    bool radReset = false;
    if (EditorGuiSliderFloat("light.radius", &radiusM, 0.05f, 10.0f,
                             { radDiff, true, nullptr, "%.2f", baseLight ? &radReset : nullptr }))
    {
        light.radius = radiusM * kEditorUnitsPerMeter;
        edited = true;
    }
    if (baseLight != nullptr && ResetIfClicked(light.radius, baseLight->radius, &radReset))
    {
        edited = true;
    }
    return edited;
}

bool DrawLightRadiometry(EditorLight &light, const EditorLight *baseLight)
{
    bool edited = DrawLightRadiusControl(light, baseLight);
    float powerUi = EditorLightPower(light);
    const bool intDiff = baseLight != nullptr && !AlmostEq(light.intensity, baseLight->intensity);
    bool intReset = false;
    if (EditorGuiLightPowerSlider("light.power", &powerUi,
                                  { intDiff, true, nullptr, nullptr,
                                    baseLight ? &intReset : nullptr }))
    {
        SetEditorLightPower(light, powerUi);
        edited = true;
    }
    if (baseLight != nullptr && intReset)
    {
        SetEditorLightIntensity(light, baseLight->intensity);
        edited = true;
    }
    return edited;
}

bool DrawLightEnabledField(EditorLight &light, const EditorLight *baseLight)
{
    const bool baseEnabled = baseLight != nullptr ? baseLight->enabled : true;
    const bool enDiff = baseLight != nullptr && light.enabled != baseEnabled;
    bool enReset = false;
    bool edited = EditorGuiCheckbox("light.enabled", &light.enabled,
                                    { enDiff, true, nullptr, nullptr, baseLight ? &enReset : nullptr });
    if (baseLight != nullptr)
    {
        edited |= ResetIfClicked(light.enabled, baseEnabled, &enReset);
    }
    return edited;
}

bool DrawLightCommonFields(EditorLight &light, const EditorLight *baseLight)
{
    bool edited = DrawLightEnabledField(light, baseLight);
    edited |= DrawLightOriginAndOffset(light, baseLight);
    edited |= DrawLightRadiometry(light, baseLight);

    float tint[3] = { light.tint[0], light.tint[1], light.tint[2] };
    const bool clrDiff = baseLight != nullptr && !ColorEq(light.tint, baseLight->tint);
    bool clrReset = false;
    if (EditorGuiLightColor("light.color", tint, nullptr,
                            { clrDiff, true, nullptr, nullptr, baseLight ? &clrReset : nullptr }))
    {
        SetEditorLightTint(light, tint);
        light.hasColor = true;
        edited = true;
    }
    if (baseLight != nullptr && clrReset)
    {
        SetEditorLightTint(light, baseLight->tint);
        light.hasColor = baseLight->hasColor;
        edited = true;
    }

    int32_t style = std::clamp(light.style, 0, kEditorStyleCount - 1);
    const bool styDiff = baseLight != nullptr && light.style != baseLight->style;
    bool styReset = false;
    if (EditorGuiCombo("light.style", &style, kEditorStyleNames, kEditorStyleCount,
                       { styDiff, true, nullptr, nullptr, baseLight ? &styReset : nullptr }))
    {
        light.style = style;
        edited = true;
    }
    if (baseLight != nullptr)
    {
        edited |= ResetIfClicked(light.style, baseLight->style, &styReset);
    }
    return edited;
}

struct LightSectionEditMask
{
    uint32_t edited = 0;
    uint32_t reset = 0;
};

struct LightShaftsUiState
{
    bool enabled = false;
    float power = 1.0f;
    float distance = 0.0f;
    float falloff = 1.0f;

    bool showChildren = false;
    bool hasBase = false;
    bool baseEnabled = false;
    float basePower = 1.0f;
    float baseDistance = 0.0f;
    float baseFalloff = 1.0f;

    bool mixedEnabled = false;
    bool mixedPower = false;
    bool mixedDistance = false;
    bool mixedFalloff = false;
};

struct HeatHazeUiState
{
    bool enabled = false;
    float strength = 1.0f;
    float radius = 0.75f;
    float height = 1.5f;

    bool showChildren = false;
    bool hasBase = false;
    bool baseEnabled = false;
    float baseStrength = 1.0f;
    float baseRadius = 0.75f;
    float baseHeight = 1.5f;

    bool mixedEnabled = false;
    bool mixedStrength = false;
    bool mixedRadius = false;
    bool mixedHeight = false;
};

void DrawSectionCheckbox(const char *fieldId, bool &val, bool baseVal, bool hasBase, bool mixed,
                         uint32_t bit, LightSectionEditMask &mask)
{
    bool reset = false;
    EditorGuiRowOpts opts;
    opts.changed = hasBase && (val != baseVal);
    opts.resetClicked = hasBase ? &reset : nullptr;
    opts.mixed = mixed;
    if (EditorGuiCheckbox(fieldId, &val, opts))
    {
        mask.edited |= bit;
    }
    if (hasBase && ResetIfClicked(val, baseVal, &reset))
    {
        mask.reset |= bit;
    }
}

struct LightSectionFloatDesc
{
    const char *fieldId = nullptr;
    float *val = nullptr;
    float baseVal = 0.0f;
    bool hasBase = false;
    bool mixed = false;
    float minVal = 0.0f;
    float maxVal = 1.0f;
    const char *fmt = "%.2f";
    uint32_t bit = 0;
};

void DrawSectionFloatSlider(const LightSectionFloatDesc &d, LightSectionEditMask &mask)
{
    bool reset = false;
    EditorGuiRowOpts opts;
    opts.changed = d.hasBase && !AlmostEq(*d.val, d.baseVal);
    opts.format = d.fmt;
    opts.resetClicked = d.hasBase ? &reset : nullptr;
    opts.mixed = d.mixed;
    if (EditorGuiSliderFloat(d.fieldId, d.val, d.minVal, d.maxVal, opts))
    {
        mask.edited |= d.bit;
    }
    if (d.hasBase && ResetIfClicked(*d.val, d.baseVal, &reset))
    {
        mask.reset |= d.bit;
    }
}

LightSectionEditMask DrawLightShaftsSection(LightShaftsUiState &s)
{
    LightSectionEditMask mask;
    DrawSectionCheckbox("light.shafts", s.enabled, s.baseEnabled, s.hasBase, s.mixedEnabled, 1u,
                        mask);
    if (!s.showChildren)
    {
        return mask;
    }
    DrawSectionFloatSlider({ "light.shafts_power", &s.power, s.basePower, s.hasBase, s.mixedPower,
                             0.0f, 16.0f, "%.2f", 2u },
                           mask);
    DrawSectionFloatSlider({ "light.shafts_distance", &s.distance, s.baseDistance, s.hasBase,
                             s.mixedDistance, 0.0f, 25.0f, "%.2f", 4u },
                           mask);
    DrawSectionFloatSlider({ "light.shafts_falloff", &s.falloff, s.baseFalloff, s.hasBase,
                             s.mixedFalloff, 0.0f, 4.0f, "%.2f", 8u },
                           mask);
    return mask;
}

LightSectionEditMask DrawHeatHazeSection(HeatHazeUiState &s)
{
    LightSectionEditMask mask;
    DrawSectionCheckbox("light.heat_haze", s.enabled, s.baseEnabled, s.hasBase, s.mixedEnabled, 1u,
                        mask);
    if (!s.showChildren)
    {
        return mask;
    }
    DrawSectionFloatSlider({ "light.heat_haze_strength", &s.strength, s.baseStrength, s.hasBase,
                             s.mixedStrength, 0.0f, 8.0f, "%.2f", 2u },
                           mask);
    DrawSectionFloatSlider({ "light.heat_haze_radius", &s.radius, s.baseRadius, s.hasBase,
                             s.mixedRadius, 0.05f, 10.0f, "%.2f m", 4u },
                           mask);
    DrawSectionFloatSlider({ "light.heat_haze_height", &s.height, s.baseHeight, s.hasBase,
                             s.mixedHeight, 0.1f, 10.0f, "%.2f m", 8u },
                           mask);
    return mask;
}

template <typename AggT>
LightShaftsUiState MakeMultiShaftsUiState(const AggT &agg)
{
    LightShaftsUiState s;
    s.enabled = agg.lightShafts;
    s.power = agg.lightShaftsPower;
    s.distance = agg.lightShaftsDistance;
    s.falloff = agg.lightShaftsFalloff;
    s.showChildren = agg.anyLightShafts;
    s.mixedEnabled = agg.mixedLightShafts;
    s.mixedPower = agg.mixedLightShaftsPower;
    s.mixedDistance = agg.mixedLightShaftsDistance;
    s.mixedFalloff = agg.mixedLightShaftsFalloff;
    return s;
}

template <typename AggT>
HeatHazeUiState MakeMultiHeatHazeUiState(const AggT &agg)
{
    HeatHazeUiState s;
    s.enabled = agg.heatHaze;
    s.strength = agg.heatHazeStrength;
    s.radius = agg.heatHazeRadius;
    s.height = agg.heatHazeHeight;
    s.showChildren = agg.anyHeatHaze;
    s.mixedEnabled = agg.mixedHeatHaze;
    s.mixedStrength = agg.mixedHeatHazeStrength;
    s.mixedRadius = agg.mixedHeatHazeRadius;
    s.mixedHeight = agg.mixedHeatHazeHeight;
    return s;
}

void DrawSpotConeAngles(EditorLight &light, const EditorLight *baseLight)
{
    const bool inDiff = baseLight != nullptr && !AlmostEq(light.angleInner, baseLight->angleInner);
    bool inReset = false;
    if (EditorGuiSliderFloat("light.angle_inner", &light.angleInner, 0.0f, 90.0f,
                             { inDiff, true, nullptr, "%.1f", baseLight ? &inReset : nullptr }))
    {
        ClampSpotAngles(light);
    }
    if (baseLight != nullptr)
    {
        ResetIfClicked(light.angleInner, baseLight->angleInner, &inReset);
    }

    const bool outDiff = baseLight != nullptr && !AlmostEq(light.angleOuter, baseLight->angleOuter);
    bool outReset = false;
    if (EditorGuiSliderFloat("light.angle_outer", &light.angleOuter, 0.0f, 90.0f,
                             { outDiff, true, nullptr, "%.1f", baseLight ? &outReset : nullptr }))
    {
        ClampSpotAngles(light);
    }
    if (baseLight != nullptr)
    {
        ResetIfClicked(light.angleOuter, baseLight->angleOuter, &outReset);
    }
}

void DrawSpotLightFields(EditorLight &light, const EditorLight *baseLight, const float camYaw,
                         const float camPitch)
{
    const bool spDiff = baseLight != nullptr && light.spot != baseLight->spot;
    bool spReset = false;
    EditorGuiCheckbox("light.spot", &light.spot,
                      { spDiff, true, nullptr, nullptr, baseLight ? &spReset : nullptr });
    if (baseLight != nullptr)
    {
        ResetIfClicked(light.spot, baseLight->spot, &spReset);
    }

    if (!light.spot)
    {
        return;
    }

    const bool dirDiff = baseLight != nullptr && !Vec3Eq(light.direction, baseLight->direction);
    bool dirReset = false;
    if (EditorGuiVec3Input("light.direction", light.direction, 0.05f,
                           { dirDiff, true, nullptr, nullptr, baseLight ? &dirReset : nullptr }))
    {
        NormalizeVec3(light.direction);
    }
    if (baseLight != nullptr)
    {
        ResetVec3IfClicked(light.direction, baseLight->direction, &dirReset);
    }

    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::round(kEditorGuiLabelWidth * EditorGuiScale()));
    if (ImGui::Button("Aim along camera view",
                      ImVec2(EditorGuiFitButtonWidth("Aim along camera view"), 0.0f)))
    {
        const float cp = std::cos(camPitch);
        light.direction[0] = cp * std::cos(camYaw);
        light.direction[1] = cp * std::sin(camYaw);
        light.direction[2] = std::sin(camPitch);
    }
    ImGui::Spacing();

    DrawSpotConeAngles(light, baseLight);
}

void DrawSystemDtalSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("System / DTAL", "Direct Triangular Area Light & geometry emission limits.");

    bool pwReset = false;
    EditorGuiCheckbox("rt_pause_world", &s.pauseWorld,
                      { s.pauseWorld != b.pauseWorld, true, nullptr, nullptr, &pwReset });
    ResetIfClicked(s.pauseWorld, b.pauseWorld, &pwReset);

    static constexpr const char *kDebugModes[] = { "off", "world", "models", "all" };
    bool dbgReset = false;
    EditorGuiCombo("rt_dtal_debug", &s.dtalDebug, kDebugModes, 4,
                   { s.dtalDebug != b.dtalDebug, true, nullptr, nullptr, &dbgReset });
    ResetIfClicked(s.dtalDebug, b.dtalDebug, &dbgReset);

    bool prReset = false;
    EditorGuiCheckbox("rt_dtal_proxy", &s.dtalProxy,
                      { s.dtalProxy != b.dtalProxy, true, nullptr, nullptr, &prReset });
    ResetIfClicked(s.dtalProxy, b.dtalProxy, &prReset);

    struct FloatCvar
    {
        const char *fieldId;
        float *val;
        float baseVal;
        float lo;
        float hi;
    };
    const FloatCvar floatCvars[] = {
        { "rt_dtal_clearance", &s.dtalClearance, b.dtalClearance, 0.0f, 16.0f },
        { "rt_dtal_minarea", &s.dtalMinArea, b.dtalMinArea, 0.0f, 1024.0f },
        { "rt_dtal_proxy_minarea", &s.dtalProxyMinArea, b.dtalProxyMinArea, 0.0f, 1024.0f },
        { "rt_dtal_proxy_model_minarea", &s.dtalProxyModelMinArea, b.dtalProxyModelMinArea, 0.0f, 1024.0f },
        { "rt_dtal_spacing", &s.dtalSpacing, b.dtalSpacing, 1.0f, 1024.0f },
        { "rt_dtal_model_minarea", &s.dtalModelMinArea, b.dtalModelMinArea, 0.0f, 1024.0f },
    };
    for (const FloatCvar &c : floatCvars)
    {
        bool r = false;
        EditorGuiSliderFloat(c.fieldId, c.val, c.lo, c.hi,
                             { !AlmostEq(*c.val, c.baseVal), true, nullptr, "%.1f", &r });
        ResetIfClicked(*c.val, c.baseVal, &r);
    }

    struct IntCvar
    {
        const char *fieldId;
        int32_t *val;
        int32_t baseVal;
        int32_t lo;
        int32_t hi;
    };
    const IntCvar intCvars[] = {
        { "rt_dtal_maxpolys", &s.dtalMaxPolys, b.dtalMaxPolys, 0, 64 },
        { "rt_dtal_groups", &s.dtalGroups, b.dtalGroups, 0, 2 },
        { "rt_dtal_maxgroups", &s.dtalMaxGroups, b.dtalMaxGroups, 1, 4096 },
        { "rt_level_light_maxpolys", &s.levelLightMaxPolys, b.levelLightMaxPolys, 0, 256 },
        { "rt_dtal_model_maxpolys", &s.dtalModelMaxPolys, b.dtalModelMaxPolys, 0, 64 },
        { "rt_dtal_model_budget", &s.dtalModelBudget, b.dtalModelBudget, 0, 2048 },
    };
    for (const IntCvar &c : intCvars)
    {
        bool r = false;
        EditorGuiSliderInt(c.fieldId, c.val, c.lo, c.hi,
                           { *c.val != c.baseVal, true, nullptr, "%d", &r });
        ResetIfClicked(*c.val, c.baseVal, &r);
    }
}

int32_t GiLevelComboIndex(float level)
{
    if (level <= 0.25f)
    {
        return 0;
    }
    if (level < 0.75f)
    {
        return 1;
    }
    return level < 1.5f ? 2 : 3;
}

void DrawSystemGiNoiseControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    bool af = s.antifirefly > 0.0f;
    bool afReset = false;
    if (EditorGuiCheckbox("rt_antifirefly", &af,
                          { (s.antifirefly > 0.0f) != (b.antifirefly > 0.0f), true, nullptr,
                            nullptr, &afReset }))
    {
        s.antifirefly = af ? 1.0f : 0.0f;
    }
    ResetIfClicked(s.antifirefly, b.antifirefly, &afReset);

    bool enReset = false;
    EditorGuiCheckbox("rt_emissive_nee", &s.emissiveNee,
                      { s.emissiveNee != b.emissiveNee, true, nullptr, nullptr, &enReset });
    ResetIfClicked(s.emissiveNee, b.emissiveNee, &enReset);

    bool siReset = false;
    EditorGuiSliderFloat("rt_sensit_indir", &s.sensitivityIndirect, 0.005f, 0.25f,
                         { !AlmostEq(s.sensitivityIndirect, b.sensitivityIndirect), true, nullptr,
                           "%.3f", &siReset });
    ResetIfClicked(s.sensitivityIndirect, b.sensitivityIndirect, &siReset);
}

void DrawSystemIndirectGiSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Indirect Light & GI",
                           "Global illumination bounces, sun bounce reach and ReSTIR GI.");

    static constexpr const char *kGiLabels[] = {
        "off",
        "low (half-res 1 bounce)",
        "medium (1 bounce)",
        "high (2 bounces)",
    };
    static constexpr float kGiValues[] = { 0.0f, 0.5f, 1.0f, 2.0f };
    int32_t giIdx = GiLevelComboIndex(s.giLevel);
    bool giReset = false;
    if (EditorGuiCombo("rt_gi_level", &giIdx, kGiLabels, 4,
                       { !AlmostEq(s.giLevel, b.giLevel), true, nullptr, nullptr, &giReset }))
    {
        s.giLevel = kGiValues[std::clamp(giIdx, 0, 3)];
    }
    ResetIfClicked(s.giLevel, b.giLevel, &giReset);

    bool sunRangeReset = false;
    EditorGuiSliderFloat(
        "rt_sky_sun_bounce_range", &s.sunBounceRange, 0.0f, 4000.0f,
        { !AlmostEq(s.sunBounceRange, b.sunBounceRange), true, nullptr, "%.0f", &sunRangeReset });
    ResetIfClicked(s.sunBounceRange, b.sunBounceRange, &sunRangeReset);

    bool sunScaleReset = false;
    EditorGuiSliderFloat(
        "rt_sky_sun_bounce_scale", &s.sunBounceScale, 0.0f, 8.0f,
        { !AlmostEq(s.sunBounceScale, b.sunBounceScale), true, nullptr, "%.2f", &sunScaleReset });
    ResetIfClicked(s.sunBounceScale, b.sunBounceScale, &sunScaleReset);

    bool restir = s.restir > 0.0f;
    bool restirReset = false;
    if (EditorGuiCheckbox("rt_restir", &restir,
                          { (s.restir > 0.0f) != (b.restir > 0.0f), true, nullptr, nullptr,
                            &restirReset }))
    {
        s.restir = restir ? 1.0f : 0.0f;
    }
    ResetIfClicked(s.restir, b.restir, &restirReset);

    bool adaptReset = false;
    EditorGuiCheckbox("rt_restir_adaptive", &s.restirAdaptive,
                      { s.restirAdaptive != b.restirAdaptive, s.restir > 0.0f, nullptr, nullptr,
                        &adaptReset });
    ResetIfClicked(s.restirAdaptive, b.restirAdaptive, &adaptReset);

    int32_t cand = std::clamp(int32_t(std::lround(s.restirCandidates)), 1, 64);
    bool candReset = false;
    if (EditorGuiSliderInt("rt_restir_candidates", &cand, 1, 64,
                           { !AlmostEq(s.restirCandidates, b.restirCandidates), s.restir > 0.0f,
                             nullptr, "%d", &candReset }))
    {
        s.restirCandidates = float(cand);
    }
    ResetIfClicked(s.restirCandidates, b.restirCandidates, &candReset);

    DrawSystemGiNoiseControls(s, b);
}

void DrawSystemSurfaceAndPostControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    bool nmReset = false;
    EditorGuiSliderFloat("rt_normalmap_stren", &s.normalMapStrength, 0.0f, 4.0f,
                         { !AlmostEq(s.normalMapStrength, b.normalMapStrength), true, nullptr,
                           "%.2f", &nmReset });
    ResetIfClicked(s.normalMapStrength, b.normalMapStrength, &nmReset);
}

void DrawFsr4UpscaleControl(QrInstance instance, EditorRenderSettings &s, const EditorRenderSettings &b)
{
    const bool fsr4Avail = instance != nullptr &&
                           qrIsRenderUpscaleTechniqueAvailable(instance, QR_RENDER_UPSCALE_TECHNIQUE_AMD_FSR4) == QR_TRUE;
    if (!fsr4Avail)
    {
        static constexpr const char *kUnavailable[] = { "Not available" };
        int32_t unavailableIdx = 0;
        EditorGuiCombo("rt_upscale_fsr4", &unavailableIdx, kUnavailable, 1,
                       { false, false, "AMD FSR 4 is not available", nullptr, nullptr });
        return;
    }

    static constexpr const char *kFsrItems[] = { "off", "native", "quality", "balanced", "performance", "ultra perf" };
    int32_t fsr4Mode = std::clamp(s.upscaleFsr4, 0, 5);
    bool fsr4Reset = false;
    if (EditorGuiCombo("rt_upscale_fsr4", &fsr4Mode, kFsrItems, 6,
                       { fsr4Mode != std::clamp(b.upscaleFsr4, 0, 5), true, nullptr, nullptr, &fsr4Reset }))
    {
        s.upscaleFsr4 = fsr4Mode;
        if (s.upscaleFsr4 > 0)
        {
            s.upscaleFsr31 = 0;
        }
    }
    ResetIfClicked(s.upscaleFsr4, b.upscaleFsr4, &fsr4Reset);
}

void DrawFrameGenModeControls(QrInstance instance, EditorRenderSettings &s, const EditorRenderSettings &b)
{
    const bool fg4Avail = instance != nullptr &&
                          qrIsFrameGenerationAvailable(instance, QR_FRAME_GENERATION_MODE_FSR4) == QR_TRUE;
    const bool fg3Avail = instance != nullptr &&
                          qrIsFrameGenerationAvailable(instance, QR_FRAME_GENERATION_MODE_FSR3) == QR_TRUE;
    if (!fg4Avail && !fg3Avail)
    {
#ifndef _WIN32
        static constexpr const char *kUnavailable[] = { "Not available on Linux" };
        static constexpr const char *kUnavailableTip = "AMD FSR 4 Frame Generation is not supported on Linux";
#else
        static constexpr const char *kUnavailable[] = { "Not available" };
        static constexpr const char *kUnavailableTip = "AMD Frame Generation is not available";
#endif
        int32_t unavailableIdx = 0;
        bool unavailableAsync = false;
        EditorGuiCombo("rt_framegen", &unavailableIdx, kUnavailable, 1,
                       { false, false, kUnavailableTip, nullptr, nullptr });
        EditorGuiCheckbox("rt_framegen_async", &unavailableAsync,
                          { false, false, kUnavailableTip, nullptr, nullptr });
        return;
    }

#ifndef _WIN32
    const char *fsr4Label = fg4Avail ? "AMD FSR 4" : "AMD FSR 4 (Not supported on Linux)";
#else
    const char *fsr4Label = fg4Avail ? "AMD FSR 4" : "AMD FSR 4 (Not available)";
#endif
    const char *kFgItems[3] = {
        "off",
        fsr4Label,
        fg3Avail ? "AMD FSR 3" : "AMD FSR 3 (Not available)",
    };
    int32_t fgMode = std::clamp(s.frameGenMode, 0, 2);
    bool fgReset = false;
    if (EditorGuiCombo("rt_framegen", &fgMode, kFgItems, 3,
                       { fgMode != std::clamp(b.frameGenMode, 0, 2), true, nullptr, nullptr, &fgReset }))
    {
        const bool chosenAvail = (fgMode == 0) || (fgMode == 1 ? fg4Avail : fg3Avail);
        if (chosenAvail)
        {
            s.frameGenMode = fgMode;
        }
    }
    ResetIfClicked(s.frameGenMode, b.frameGenMode, &fgReset);

    bool fgAsyncReset = false;
    EditorGuiCheckbox("rt_framegen_async", &s.frameGenAsync,
                      { s.frameGenAsync != b.frameGenAsync, true, nullptr, nullptr, &fgAsyncReset });
    ResetIfClicked(s.frameGenAsync, b.frameGenAsync, &fgAsyncReset);
}

void DrawFrameGenerationControls(QrInstance instance, EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawFsr4UpscaleControl(instance, s, b);
    DrawFrameGenModeControls(instance, s, b);
}

void DrawVolumetricShaftsControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    bool lsReset = false;
    EditorGuiCheckbox("rt_light_shafts", &s.lightShafts,
                      { s.lightShafts != b.lightShafts, true, nullptr, nullptr, &lsReset });
    ResetIfClicked(s.lightShafts, b.lightShafts, &lsReset);

    bool lsiReset = false;
    EditorGuiSliderFloat("rt_light_shafts_intensity", &s.lightShaftsIntensity, 0.0f, 8.0f,
                         { !AlmostEq(s.lightShaftsIntensity, b.lightShaftsIntensity), true, nullptr, "%.2f", &lsiReset });
    ResetIfClicked(s.lightShaftsIntensity, b.lightShaftsIntensity, &lsiReset);

    static constexpr const char *kResItems[] = { "quarter", "half", "full" };
    bool lsrReset = false;
    EditorGuiCombo("rt_light_shafts_resolution", &s.lightShaftsResolution, kResItems, 3,
                   { s.lightShaftsResolution != b.lightShaftsResolution, true, nullptr, nullptr, &lsrReset });
    ResetIfClicked(s.lightShaftsResolution, b.lightShaftsResolution, &lsrReset);
}

void DrawSystemRenderSection(QrInstance instance, EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawSystemIndirectGiSection(s, b);

    EditorGuiSectionHeader("Light Shafts & Rendering");
    DrawVolumetricShaftsControls(s, b);

    static constexpr const char *kFsrItems[] = { "off", "native", "quality", "balanced", "performance", "ultra perf" };
    bool fsrReset = false;
    if (EditorGuiCombo("rt_upscale_fsr31", &s.upscaleFsr31, kFsrItems, 6,
                       { s.upscaleFsr31 != b.upscaleFsr31, true, nullptr, nullptr, &fsrReset }) &&
        s.upscaleFsr31 > 0)
    {
        s.upscaleFsr4 = 0;
    }
    ResetIfClicked(s.upscaleFsr31, b.upscaleFsr31, &fsrReset);

    DrawFrameGenerationControls(instance, s, b);

    static constexpr const char *kSharpenItems[] = { "off", "naive", "AMD CAS" };
    bool shReset = false;
    EditorGuiCombo("rt_sharpen", &s.sharpenMode, kSharpenItems, 3,
                   { s.sharpenMode != b.sharpenMode, true, nullptr, nullptr, &shReset });
    ResetIfClicked(s.sharpenMode, b.sharpenMode, &shReset);

    bool rsReset = false;
    EditorGuiSliderFloat("rt_renderscale", &s.renderScale, 25.0f, 100.0f,
                         { !AlmostEq(s.renderScale, b.renderScale), true, nullptr, "%.0f%%", &rsReset });
    ResetIfClicked(s.renderScale, b.renderScale, &rsReset);

    bool den = s.denoiser > 0.0f;
    bool denReset = false;
    if (EditorGuiCheckbox("rt_denoiser", &den,
                          { (s.denoiser > 0.0f) != (b.denoiser > 0.0f), true, nullptr, nullptr, &denReset }))
    {
        s.denoiser = den ? 1.0f : 0.0f;
    }
    ResetIfClicked(s.denoiser, b.denoiser, &denReset);

    int32_t sr = int32_t(s.shadowRays);
    bool srReset = false;
    if (EditorGuiSliderInt("rt_shadowrays", &sr, 0, 8,
                           { s.shadowRays != b.shadowRays, true, nullptr, "%d", &srReset }))
    {
        s.shadowRays = uint32_t(sr);
    }
    ResetIfClicked(s.shadowRays, b.shadowRays, &srReset);

    bool neeReset = false;
    EditorGuiSliderFloat("rt_nee_samples", &s.neeSamples, 1.0f, 2.0f,
                         { !AlmostEq(s.neeSamples, b.neeSamples), true, nullptr, "%.0f", &neeReset });
    ResetIfClicked(s.neeSamples, b.neeSamples, &neeReset);

    bool sensReset = false;
    EditorGuiSliderFloat("sensitivity", &s.mouseSensitivity, 0.5f, 15.0f,
                         { !AlmostEq(s.mouseSensitivity, b.mouseSensitivity), true, nullptr, "%.2f", &sensReset });
    ResetIfClicked(s.mouseSensitivity, b.mouseSensitivity, &sensReset);

    DrawSystemSurfaceAndPostControls(s, b);
}

struct FloatSettingRow
{
    const char *fieldId;
    float *value;
    float baseValue;
    float lo;
    float hi;
    const char *fmt;
};

void DrawFloatSettingRows(const FloatSettingRow *rows, size_t count)
{
    for (size_t i = 0; i < count; ++i)
    {
        const FloatSettingRow &row = rows[i];
        bool reset = false;
        EditorGuiSliderFloat(row.fieldId, row.value, row.lo, row.hi,
                             { !AlmostEq(*row.value, row.baseValue), true, nullptr, row.fmt,
                               &reset });
        ResetIfClicked(*row.value, row.baseValue, &reset);
    }
}

void DrawBoolSettingRow(const char *fieldId, bool *value, bool baseValue)
{
    bool reset = false;
    EditorGuiCheckbox(fieldId, value, { *value != baseValue, true, nullptr, nullptr, &reset });
    ResetIfClicked(*value, baseValue, &reset);
}

void DrawColorSettingRow(const char *fieldId, float value[3], const float baseValue[3])
{
    bool reset = false;
    EditorGuiColorHex(fieldId, value,
                      { !ColorEq(value, baseValue), true, nullptr, nullptr, &reset });
    ResetVec3IfClicked(value, baseValue, &reset);
}

void DrawIntSettingRow(const char *fieldId, int32_t *value, int32_t baseValue, int32_t lo,
                       int32_t hi)
{
    bool reset = false;
    EditorGuiSliderInt(fieldId, value, lo, hi,
                       { *value != baseValue, true, nullptr, "%d", &reset });
    ResetIfClicked(*value, baseValue, &reset);
}

void DrawComboSettingRow(const char *fieldId, int32_t *value, int32_t baseValue,
                         const char *const *items, int32_t count)
{
    int32_t clamped = std::clamp(*value, 0, count - 1);
    bool reset = false;
    if (EditorGuiCombo(fieldId, &clamped, items, count,
                       { clamped != std::clamp(baseValue, 0, count - 1), true, nullptr, nullptr,
                         &reset }))
    {
        *value = clamped;
    }
    ResetIfClicked(*value, baseValue, &reset);
}

void DrawGlobalIdTech8Section(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawBoolSettingRow("rt_restir_gi", &s.restirGi, b.restirGi);
    DrawBoolSettingRow("rt_light_volume", &s.lightVolume, b.lightVolume);
    DrawIntSettingRow("rt_light_volume_rays", &s.lightVolumeRays, b.lightVolumeRays, 16, 64);
    DrawBoolSettingRow("rt_radiance_cache", &s.radianceCache, b.radianceCache);
    DrawBoolSettingRow("rt_radiance_cache_split", &s.radianceCacheSplit, b.radianceCacheSplit);
    DrawBoolSettingRow("rt_transparency_froxel", &s.transparencyFroxel, b.transparencyFroxel);

    static constexpr const char *kFroxelQualityItems[] = { "low (64x36x32)", "medium (96x54x48)", "high (128x72x64)" };
    DrawComboSettingRow("rt_transparency_froxel_quality", &s.transparencyFroxelQuality,
                        b.transparencyFroxelQuality, kFroxelQualityItems, 3);

    DrawBoolSettingRow("rt_final_gather", &s.finalGather, b.finalGather);
    static constexpr const char *kFgQualityItems[] = { "half (1/2)", "quarter (1/4)" };
    DrawComboSettingRow("rt_final_gather_quality", &s.finalGatherQuality,
                        b.finalGatherQuality, kFgQualityItems, 2);
    DrawBoolSettingRow("rt_ssdo", &s.ssdo, b.ssdo);
    DrawBoolSettingRow("rt_async_compute", &s.asyncCompute, b.asyncCompute);

    const FloatSettingRow idTech8Rows[] = {
        { "rt_light_volume_weight", &s.lightVolumeWeight, b.lightVolumeWeight, 0.0f, 1.0f, "%.2f" },
        { "rt_radiance_cache_cell_size", &s.radianceCacheCellSize, b.radianceCacheCellSize, 1.0f, 80.0f, "%.1f" },
        { "rt_radiance_cache_lod_distance", &s.radianceCacheLodDistance, b.radianceCacheLodDistance, 40.0f, 4096.0f, "%.0f" },
        { "rt_radiance_cache_age", &s.radianceCacheAge, b.radianceCacheAge, 1.0f, 300.0f, "%.0f" },
        { "rt_transparency_froxel_blend", &s.transparencyFroxelBlend, b.transparencyFroxelBlend, 0.0f, 1.0f, "%.2f" },
        { "rt_ssdo_strength", &s.ssdoStrength, b.ssdoStrength, 0.0f, 2.0f, "%.2f" },
        { "rt_ssdo_radius", &s.ssdoRadius, b.ssdoRadius, 2.0f, 160.0f, "%.1f" },
    };
    DrawFloatSettingRows(idTech8Rows, std::size(idTech8Rows));
}

void DrawClampedVec3SettingRow(const char *fieldId, float vec[3], const float baseVec[3],
                               float lo, float hi)
{
    bool reset = false;
    if (EditorGuiVec3Input(fieldId, vec, 0.01f,
                           { !Vec3Eq(vec, baseVec), true, nullptr, nullptr, &reset }))
    {
        for (int axis = 0; axis < 3; axis++)
        {
            vec[axis] = std::clamp(vec[axis], lo, hi);
        }
    }
    ResetVec3IfClicked(vec, baseVec, &reset);
}

void DrawPostBloomControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    ImGui::TextDisabled("Bloom");
    DrawBoolSettingRow("rt_bloom", &s.bloomEnabled, b.bloomEnabled);
    if (!s.bloomEnabled)
    {
        return;
    }
    const FloatSettingRow rows[] = {
        { "rt_bloom_intensity", &s.bloomIntensity, b.bloomIntensity, 0.0f, 1.5f, "%.3f" },
        { "rt_bloom_threshold", &s.bloomThreshold, b.bloomThreshold, 0.0f, 20.0f, "%.2f" },
        { "rt_bloom_knee", &s.bloomKnee, b.bloomKnee, 0.0f, 1.0f, "%.2f" },
        { "rt_bloom_scatter", &s.bloomScatter, b.bloomScatter, 0.0f, 1.0f, "%.2f" },
        { "rt_bloom_radius", &s.bloomRadius, b.bloomRadius, 0.005f, 0.15f, "%.3f" },
        { "rt_bloom_emis_mult", &s.bloomEmissionMultiplier, b.bloomEmissionMultiplier, 0.0f, 200.0f,
          "%.1f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
    static constexpr const char *kBloomQuality[] = { "low", "medium", "high" };
    DrawComboSettingRow("rt_bloom_quality", &s.bloomQuality, b.bloomQuality, kBloomQuality, 3);
}

void DrawPostMotionBlurControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    ImGui::Separator();
    DrawBoolSettingRow("rt_motionblur", &s.motionBlurEnabled, b.motionBlurEnabled);
    if (!s.motionBlurEnabled)
    {
        return;
    }
    const FloatSettingRow rows[] = {
        { "rt_motionblur_intensity", &s.motionBlurIntensity, b.motionBlurIntensity, 0.0f, 2.0f, "%.2f" },
        { "rt_motionblur_camera_scale", &s.motionBlurCameraScale, b.motionBlurCameraScale, 0.0f, 1.0f, "%.2f" },
        { "rt_motionblur_max_radius", &s.motionBlurMaxRadius, b.motionBlurMaxRadius, 1.0f, 64.0f, "%.1f px" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
    DrawIntSettingRow("rt_motionblur_samples", &s.motionBlurSamples, b.motionBlurSamples, 4, 16);
    DrawBoolSettingRow("rt_motionblur_weapon", &s.motionBlurWeapon, b.motionBlurWeapon);
}

void DrawPostWaterDropsControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    ImGui::Separator();
    DrawBoolSettingRow("rt_waterdrops", &s.waterDropsEnabled, b.waterDropsEnabled);
    if (!s.waterDropsEnabled)
    {
        return;
    }
    const FloatSettingRow rows[] = {
        { "rt_waterdrops_intensity", &s.waterDropsIntensity, b.waterDropsIntensity, 0.0f, 2.0f, "%.2f" },
        { "rt_waterdrops_duration", &s.waterDropsDuration, b.waterDropsDuration, 1.0f, 12.0f, "%.1f s" },
        { "rt_waterdrops_density", &s.waterDropsDensity, b.waterDropsDensity, 0.25f, 2.0f, "%.2f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
}

void DrawPostColorGradingControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    ImGui::Separator();
    DrawBoolSettingRow("rt_color_grading", &s.colorGradingEnabled, b.colorGradingEnabled);
    if (!s.colorGradingEnabled)
    {
        return;
    }
    const FloatSettingRow rows[] = {
        { "rt_grade_temperature", &s.gradeTemperature, b.gradeTemperature, -1.0f, 1.0f, "%.2f" },
        { "rt_grade_tint", &s.gradeTint, b.gradeTint, -1.0f, 1.0f, "%.2f" },
        { "rt_grade_contrast", &s.gradeContrast, b.gradeContrast, 0.0f, 3.0f, "%.2f" },
        { "rt_grade_contrast_pivot", &s.gradeContrastPivot, b.gradeContrastPivot, 0.01f, 1.0f, "%.2f" },
        { "rt_grade_saturation", &s.gradeSaturation, b.gradeSaturation, 0.0f, 3.0f, "%.2f" },
        { "rt_grade_vibrance", &s.gradeVibrance, b.gradeVibrance, -1.0f, 2.0f, "%.2f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
    DrawClampedVec3SettingRow("rt_grade_lift", s.gradeLift, b.gradeLift, -1.0f, 1.0f);
    DrawClampedVec3SettingRow("rt_grade_gamma", s.gradeGamma, b.gradeGamma, 0.1f, 4.0f);
    DrawClampedVec3SettingRow("rt_grade_gain", s.gradeGain, b.gradeGain, 0.0f, 4.0f);
}

void DrawPostFinishingControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    ImGui::Separator();
    ImGui::TextDisabled("Finishing & Optics");
    const FloatSettingRow rows[] = {
        { "rt_chromatic_aberration", &s.chromaticAberration, b.chromaticAberration, 0.0f, 4.0f, "%.2f" },
        { "rt_local_exposure", &s.localExposure, b.localExposure, 0.0f, 1.0f, "%.2f" },
        { "rt_vignette", &s.vignetteIntensity, b.vignetteIntensity, 0.0f, 1.0f, "%.2f" },
        { "rt_vignette_start", &s.vignetteStart, b.vignetteStart, 0.0f, 0.99f, "%.2f" },
        { "rt_vignette_end", &s.vignetteEnd, b.vignetteEnd, 0.01f, 2.0f, "%.2f" },
        { "rt_vignette_roundness", &s.vignetteRoundness, b.vignetteRoundness, 0.0f, 1.0f, "%.2f" },
        { "rt_filmgrain", &s.filmGrainIntensity, b.filmGrainIntensity, 0.0f, 1.0f, "%.2f" },
        { "rt_filmgrain_size", &s.filmGrainSize, b.filmGrainSize, 0.25f, 8.0f, "%.2f" },
        { "rt_sharpen_strength", &s.sharpenStrength, b.sharpenStrength, 0.0f, 1.0f, "%.2f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
}

void DrawGlobalLightingSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Lighting");
    static constexpr const char *kTrueItems[] = { "0 entity lights", "1 materials", "2 combined" };
    int32_t tl = std::clamp(int32_t(std::lround(s.truelight)), 0, 2);
    bool tlReset = false;
    if (EditorGuiCombo("rt_truelight", &tl, kTrueItems, 3,
                       { !AlmostEq(s.truelight, b.truelight), true, nullptr, nullptr, &tlReset }))
    {
        s.truelight = float(tl);
    }
    ResetIfClicked(s.truelight, b.truelight, &tlReset);

    DrawBoolSettingRow("rt_model_lights", &s.modelLights, b.modelLights);
    DrawBoolSettingRow("rt_level_lights", &s.levelLights, b.levelLights);
    DrawBoolSettingRow("rt_light_grid", &s.lightGrid, b.lightGrid);

    bool restirOn = s.restir > 0.0f;
    bool restirReset = false;
    if (EditorGuiCheckbox("rt_restir", &restirOn,
                          { (s.restir > 0.0f) != (b.restir > 0.0f), true, nullptr, nullptr,
                            &restirReset }))
    {
        s.restir = restirOn ? 1.0f : 0.0f;
    }
    ResetIfClicked(s.restir, b.restir, &restirReset);

    bool adaptReset = false;
    EditorGuiCheckbox("rt_restir_adaptive", &s.restirAdaptive,
                      { s.restirAdaptive != b.restirAdaptive, s.restir > 0.0f, nullptr, nullptr,
                        &adaptReset });
    ResetIfClicked(s.restirAdaptive, b.restirAdaptive, &adaptReset);

    const FloatSettingRow rows[] = {
        { "rt_brightness", &s.brightness, b.brightness, 0.1f, 4.0f, "%.2f" },
        { "rt_globallight_mult", &s.globalLightMult, b.globalLightMult, 0.0f, 32.0f, "%.2f" },
        { "rt_emis_mapboost", &s.emissionMapBoost, b.emissionMapBoost, 0.0f, 100.0f, "%.1f" },
        { "rt_emis_light_intensity", &s.emissionLightIntensity, b.emissionLightIntensity, 0.0f, 8.0f, "%.2f" },
        { "rt_restir_candidates", &s.restirCandidates, b.restirCandidates, 1.0f, 64.0f, "%.0f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
    DrawGlobalIdTech8Section(s, b);
}

void DrawGlobalSkySection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Sky");
    static constexpr const char *kSkyItems[] = { "classic", "skybox", "procedural" };
    int32_t skyMode = 0;
    if (s.skyType == QR_SKY_TYPE_CUBEMAP)
    {
        skyMode = 1;
    }
    else if (s.skyType == QR_SKY_TYPE_PROCEDURAL)
    {
        skyMode = 2;
    }

    const bool skyDiff = s.skyType != b.skyType;
    bool stReset = false;
    if (EditorGuiCombo("rt_physical_sky", &skyMode, kSkyItems, 3,
                       { skyDiff, true, nullptr, nullptr, &stReset }))
    {
        if (skyMode == 2)
        {
            s.skyType = QR_SKY_TYPE_PROCEDURAL;
            if (s.skyBrightness <= 0.001f)
            {
                s.skyBrightness = 1.0f;
            }
        }
        else if (skyMode == 1)
        {
            s.skyType = QR_SKY_TYPE_CUBEMAP;
        }
        else
        {
            s.skyType = QR_SKY_TYPE_RASTERIZED_GEOMETRY;
        }
    }
    if (ResetIfClicked(s.skyType, b.skyType, &stReset) && s.skyType == QR_SKY_TYPE_PROCEDURAL &&
        s.skyBrightness <= 0.001f)
    {
        s.skyBrightness = 1.0f;
    }

    const FloatSettingRow rows[] = {
        { "rt_sky", &s.skyScale, b.skyScale, 0.0f, 8.0f, "%.2f" },
        { "rt_sky_brightness", &s.skyBrightness, b.skyBrightness, 0.0f, 10.0f, "%.2f" },
        { "rt_sky_light_mult", &s.skyLightMultiplier, b.skyLightMultiplier, 0.0f, 8.0f, "%.2f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));
    DrawColorSettingRow("rt_sky_color", s.skyColor, b.skyColor);
    if (s.skyType == QR_SKY_TYPE_PROCEDURAL)
    {
        const FloatSettingRow atmoRows[] = {
            { "rt_sky_atmosphere_density", &s.atmosphereDensity, b.atmosphereDensity, 0.0f, 4.0f, "%.2f" },
            { "rt_sky_mie", &s.atmosphereMie, b.atmosphereMie, 0.0f, 4.0f, "%.2f" },
            { "rt_sky_ozone", &s.atmosphereOzone, b.atmosphereOzone, 0.0f, 4.0f, "%.2f" },
        };
        DrawFloatSettingRows(atmoRows, std::size(atmoRows));
    }
    DrawIntSettingRow("rt_sky_ambient_lod", &s.skyAmbientLod, b.skyAmbientLod, 0, 10);
    DrawBoolSettingRow("rt_sky_nee", &s.skyNee, b.skyNee);
}

void DrawGlobalTimeAndNightSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    if (s.skyType != QR_SKY_TYPE_PROCEDURAL)
    {
        return;
    }

    EditorGuiSectionHeader("Time of Day");
    DrawBoolSettingRow("rt_sky_time_enable", &s.timeOfDayEnable, b.timeOfDayEnable);

    const FloatSettingRow todRows[] = {
        { "rt_sky_time", &s.timeOfDay, b.timeOfDay, 0.0f, 24.0f, "%.2f" },
        { "rt_sky_time_speed", &s.timeOfDaySpeed, b.timeOfDaySpeed, 0.0f, 60.0f, "%.2f" },
        { "rt_sky_latitude", &s.skyLatitude, b.skyLatitude, -80.0f, 80.0f, "%.1f" },
        { "rt_sky_azimuth", &s.skyAzimuth, b.skyAzimuth, -180.0f, 180.0f, "%.1f" },
    };
    DrawFloatSettingRows(todRows, std::size(todRows));

    struct PresetTime { const char *label; float hour; };
    static constexpr PresetTime kPresets[] = {
        { "Dawn", 6.15f }, { "Noon", 12.0f }, { "Sunset", 17.85f }, { "Twilight", 18.25f }, { "Night", 0.0f },
    };
    static constexpr const char *kPresetLabels[] = {
        "Dawn", "Noon", "Sunset", "Twilight", "Night",
    };
    ImGui::Spacing();
    const int32_t presetClicked = EditorGuiButtonRow(kPresetLabels, nullptr, 5);
    if (presetClicked >= 0 && size_t(presetClicked) < std::size(kPresets))
    {
        s.timeOfDayEnable = true;
        s.timeOfDay = kPresets[size_t(presetClicked)].hour;
    }
    ImGui::Spacing();

    EditorGuiSectionHeader("Moon & Stars");
    DrawBoolSettingRow("rt_sky_stars_enable", &s.starsEnabled, b.starsEnabled);
    const FloatSettingRow starRows[] = {
        { "rt_sky_stars_density", &s.starDensity, b.starDensity, 0.0f, 4.0f, "%.2f" },
        { "rt_sky_stars", &s.starIntensity, b.starIntensity, 0.0f, 5.0f, "%.2f" },
        { "rt_sky_moon", &s.moonIntensity, b.moonIntensity, 0.0f, 4.0f, "%.2f" },
    };
    DrawFloatSettingRows(starRows, std::size(starRows));
    DrawColorSettingRow("rt_sky_moon_color", s.moonColor, b.moonColor);
    const FloatSettingRow moonRows[] = {
        { "rt_sky_moon_size", &s.moonSize, b.moonSize, 0.0f, 10.0f, "%.2f" },
        { "rt_sky_moon_phase", &s.moonPhase, b.moonPhase, -1.0f, 1.0f, "%.2f" },
    };
    DrawFloatSettingRows(moonRows, std::size(moonRows));
}

void DrawGlobalCosmicPresetSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    static constexpr const char *kCosmicPresets[] = {
        "Custom",
        "Milky Way Night",
        "Twin-Planet Nebula",
        "Ringed Gas Giant",
        "Eldritch Alien Void",
        "Deep Space Galaxies",
    };
    DrawComboSettingRow("rt_sky_cosmic_preset", &s.cosmicPreset, b.cosmicPreset,
                        kCosmicPresets, 6);

    if (s.cosmicPreset > 0)
    {
        ImGui::TextDisabled("Preset controls backdrop, space blend & preset planets.");
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::round(kEditorGuiLabelWidth * EditorGuiScale()));
        if (ImGui::Button("Copy preset to Custom",
                          ImVec2(EditorGuiFitButtonWidth("Copy preset to Custom"), 0.0f)))
        {
            ApplyEditorCosmicPresetToCustom(s.cosmicPreset, s);
        }
        return;
    }

    static constexpr const char *kCosmicStyles[] = {
        "None", "Milky Way", "Nebula Rift", "Alien Void", "Deep Galaxies"
    };
    DrawComboSettingRow("rt_sky_cosmic_style", &s.cosmicStyle, b.cosmicStyle, kCosmicStyles, 5);
    const FloatSettingRow cosmicRows[] = {
        { "rt_sky_cosmic_intensity", &s.cosmicIntensity, b.cosmicIntensity, 0.0f, 4.0f, "%.2f" },
        { "rt_sky_cosmic_seed", &s.cosmicSeed, b.cosmicSeed, 0.0f, 100.0f, "%.2f" },
        { "rt_sky_cosmic_scale", &s.cosmicScale, b.cosmicScale, 0.15f, 4.0f, "%.2f" },
        { "rt_sky_space_factor", &s.spaceFactor, b.spaceFactor, 0.0f, 1.0f, "%.2f" },
    };
    DrawFloatSettingRows(cosmicRows, std::size(cosmicRows));
    DrawColorSettingRow("rt_sky_cosmic_color1", s.cosmicColor1, b.cosmicColor1);
    DrawColorSettingRow("rt_sky_cosmic_color2", s.cosmicColor2, b.cosmicColor2);
}

void DrawGlobalPlanetSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawBoolSettingRow("rt_sky_planet", &s.planetEnabled, b.planetEnabled);
    if (!s.planetEnabled)
    {
        return;
    }

    static constexpr const char *kPlanetTypes[] = { "Rocky", "Gas Giant", "Volcanic" };
    DrawComboSettingRow("rt_sky_planet_type", &s.planetType, b.planetType, kPlanetTypes, 3);
    const FloatSettingRow planetRows[] = {
        { "rt_sky_planet_size", &s.planetSize, b.planetSize, 0.2f, 3.0f, "%.2f" },
        { "rt_sky_planet_pitch", &s.planetPitch, b.planetPitch, -89.0f, 89.0f, "%.1f" },
        { "rt_sky_planet_yaw", &s.planetYaw, b.planetYaw, 0.0f, 360.0f, "%.1f" },
    };
    DrawFloatSettingRows(planetRows, std::size(planetRows));
    DrawBoolSettingRow("rt_sky_planet_rings", &s.planetRings, b.planetRings);
    if (s.planetRings)
    {
        const FloatSettingRow ringRows[] = {
            { "rt_sky_planet_ring_tilt", &s.planetRingTilt, b.planetRingTilt, 0.0f, 85.0f, "%.1f" },
        };
        DrawFloatSettingRows(ringRows, std::size(ringRows));
    }
}

void DrawGlobalCosmicAndPlanetsSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    if (s.skyType != QR_SKY_TYPE_PROCEDURAL)
    {
        return;
    }

    EditorGuiSectionHeader("Cosmic Sky & Planets");
    DrawGlobalCosmicPresetSection(s, b);
    DrawGlobalPlanetSection(s, b);
}

void DrawGlobalSunSection(EditorRenderSettings &s, const EditorRenderSettings &b,
                          EditorSunState &sun, const EditorSunState &bsun, bool &outPlaceSun)
{
    EditorGuiSectionHeader("Sun");
    DrawBoolSettingRow("rt_physical_sun", &sun.enabled, bsun.enabled);

    float sunGain = sun.radiance / kEditorSkySunRadiance;
    bool sgReset = false;
    if (EditorGuiSliderFloat("rt_sky_sun", &sunGain, 0.0f, 20.0f,
                             { !AlmostEq(sun.radiance, bsun.radiance), true, nullptr, "%.2f", &sgReset }))
    {
        sun.radiance = sunGain * kEditorSkySunRadiance;
    }
    ResetIfClicked(sun.radiance, bsun.radiance, &sgReset);

    const FloatSettingRow sunRows[] = {
        { "rt_sky_sun_disc", &s.sunDiscScale, b.sunDiscScale, 0.0f, 20.0f, "%.2f" },
    };
    DrawFloatSettingRows(sunRows, std::size(sunRows));
    DrawColorSettingRow("rt_sky_sun_color", s.sunColor, b.sunColor);

    const FloatSettingRow angleRows[] = {
        { "rt_sky_sun_size", &s.sunDiscSize, b.sunDiscSize, 0.0f, 10.0f, "%.2f" },
        { "rt_sky_sun_pitch", &sun.pitch, bsun.pitch, -180.0f, 180.0f, "%.1f" },
        { "rt_sky_sun_yaw", &sun.yaw, bsun.yaw, 0.0f, 360.0f, "%.1f" },
    };
    DrawFloatSettingRows(angleRows, std::size(angleRows));

    ImGui::Spacing();
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::round(kEditorGuiLabelWidth * EditorGuiScale()));
    if (ImGui::Button("Set sun position",
                      ImVec2(EditorGuiFitButtonWidth("Set sun position"), 0.0f)))
    {
        outPlaceSun = true;
    }
    ImGui::Spacing();
}

void DrawGlobalCloudsControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawBoolSettingRow("rt_sky_clouds", &s.clouds, b.clouds);
    DrawColorSettingRow("rt_sky_clouds_color", s.cloudsColor, b.cloudsColor);

    const FloatSettingRow rowsA[] = {
        { "rt_sky_clouds_alpha", &s.cloudsAlpha, b.cloudsAlpha, 0.0f, 1.0f, "%.2f" },
        { "rt_sky_clouds_coverage", &s.cloudsCoverage, b.cloudsCoverage, 0.0f, 1.0f, "%.2f" },
        { "rt_sky_clouds_density", &s.cloudsDensity, b.cloudsDensity, 0.0f, 10.0f, "%.2f" },
        { "rt_sky_clouds_speed", &s.cloudsSpeed, b.cloudsSpeed, 0.0f, 4.0f, "%.2f" },
    };
    DrawFloatSettingRows(rowsA, std::size(rowsA));

    static constexpr const char *kCloudQuality[] = { "low", "medium", "high", "ultra" };
    DrawComboSettingRow("rt_sky_clouds_quality", &s.cloudsQuality, b.cloudsQuality, kCloudQuality,
                        4);

    const FloatSettingRow rowsB[] = {
        { "rt_sky_clouds_height", &s.cloudsHeight, b.cloudsHeight, 1.0f, 300000.0f, "%.0f" },
        { "rt_sky_clouds_thickness", &s.cloudsThickness, b.cloudsThickness, 1.0f, 300000.0f, "%.0f" },
        { "rt_sky_clouds_scale", &s.cloudsScale, b.cloudsScale, 0.25f, 4.0f, "%.2f" },
        { "rt_sky_clouds_type", &s.cloudsType, b.cloudsType, 0.0f, 1.0f, "%.2f" },
        { "rt_sky_clouds_detail", &s.cloudsDetail, b.cloudsDetail, 0.0f, 1.0f, "%.2f" },
        { "rt_sky_clouds_softness", &s.cloudsSoftness, b.cloudsSoftness, 0.0f, 1.0f, "%.2f" },
        { "rt_sky_clouds_silver_lining", &s.cloudsSilverLining, b.cloudsSilverLining, 0.0f, 2.0f, "%.2f" },
    };
    DrawFloatSettingRows(rowsB, std::size(rowsB));

    struct CloudWeatherPreset
    {
        float coverage;
        float scale;
        float type;
        float detail;
        float softness;
        float density;
        float silverLining;
    };
    static constexpr CloudWeatherPreset kCloudPresets[] = {
        { 0.00f, 1.00f, 0.55f, 0.45f, 0.45f, 0.80f, 1.00f },
        { 0.30f, 1.45f, 0.65f, 0.45f, 0.40f, 1.10f, 1.25f },
        { 0.48f, 1.15f, 0.55f, 0.45f, 0.45f, 0.95f, 1.00f },
        { 0.78f, 1.35f, 0.80f, 0.55f, 0.42f, 1.35f, 1.15f },
        { 0.96f, 1.20f, 0.25f, 0.35f, 0.55f, 1.20f, 0.60f },
    };
    static constexpr const char *kCloudPresetLabels[] = {
        "Clear", "Isolated", "Scattered", "Heavy", "Overcast",
    };
    ImGui::Spacing();
    const int32_t presetClicked = EditorGuiButtonRow(kCloudPresetLabels, nullptr, 5);
    if (presetClicked >= 0 && size_t(presetClicked) < std::size(kCloudPresets))
    {
        const CloudWeatherPreset &p = kCloudPresets[size_t(presetClicked)];
        s.clouds = true;
        s.cloudsCoverage = p.coverage;
        s.cloudsScale = p.scale;
        s.cloudsType = p.type;
        s.cloudsDetail = p.detail;
        s.cloudsSoftness = p.softness;
        s.cloudsDensity = p.density;
        s.cloudsSilverLining = p.silverLining;
    }
    ImGui::Spacing();
}

void DrawGlobalCirrusControls(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    DrawBoolSettingRow("rt_sky_cirrus", &s.cirrusEnabled, b.cirrusEnabled);
    if (!s.cirrusEnabled)
    {
        return;
    }

    const FloatSettingRow cirrusRows[] = {
        { "rt_sky_cirrus_coverage", &s.cirrusCoverage, b.cirrusCoverage, 0.0f, 0.99f, "%.2f" },
        { "rt_sky_cirrus_density", &s.cirrusDensity, b.cirrusDensity, 0.0f, 4.0f, "%.2f" },
        { "rt_sky_cirrus_height", &s.cirrusHeight, b.cirrusHeight, 100.0f, 600000.0f, "%.0f" },
        { "rt_sky_cirrus_speed", &s.cirrusSpeed, b.cirrusSpeed, 0.0f, 8.0f, "%.2f" },
    };
    DrawFloatSettingRows(cirrusRows, std::size(cirrusRows));
}

void DrawGlobalTonemapSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Tonemap & Exposure");
    const char *const *tonemapModes = qrGetTonemapEngineLabels();
    DrawComboSettingRow("rt_tonemap", &s.tonemapType, b.tonemapType, tonemapModes, QR_TONEMAP_MENU_COUNT);
    DrawBoolSettingRow("rt_auto_exposure", &s.autoExposure, b.autoExposure);
    const FloatSettingRow rows[] = {
        { "rt_exposure_bias", &s.exposureBias, b.exposureBias, -4.0f, 4.0f, "%.2f" },
        { "rt_tonemap_white", &s.tonemapWhite, b.tonemapWhite, 1.0f, 40.0f, "%.1f" },
        { "rt_tonemap_chroma", &s.tonemapChroma, b.tonemapChroma, 0.0f, 1.0f, "%.2f" },
        { "rt_tonemap_desat", &s.tonemapDesat, b.tonemapDesat, 0.0f, 1.0f, "%.2f" },
        { "rt_tonemap_max_log", &s.tonemapMaxLog, b.tonemapMaxLog, -4.0f, 4.0f, "%.2f" },
        { "rt_tonemap_min_log", &s.tonemapMinLog, b.tonemapMinLog, -12.0f, 0.0f, "%.2f" },
    };
    DrawFloatSettingRows(rows, std::size(rows));

    EditorGuiSectionHeader("HDR Display");
    static constexpr const char *kHdrModes[] = {
        "Off (SDR)", "HDR10 PQ", "scRGB FP16", "Auto"
    };
    DrawComboSettingRow("rt_hdr_mode", &s.hdrDisplayMode, b.hdrDisplayMode, kHdrModes, 4);
    const FloatSettingRow hdrRows[] = {
        { "rt_hdr_peak_nits", &s.hdrPeakNits, b.hdrPeakNits, 200.0f, 4000.0f, "%.0f" },
        { "rt_hdr_paper_white", &s.hdrPaperWhiteNits, b.hdrPaperWhiteNits, 80.0f, 500.0f, "%.0f" },
    };
    DrawFloatSettingRows(hdrRows, std::size(hdrRows));
    const char *activeLabel = (s.hdrDisplayActiveMode == QR_HDR_DISPLAY_MODE_HDR10_PQ)
        ? "HDR10 PQ"
        : ((s.hdrDisplayActiveMode == QR_HDR_DISPLAY_MODE_SCRGB) ? "scRGB FP16" : "SDR");
    ImGui::TextDisabled("Status: %s (surface HDR %s)",
                        activeLabel,
                        s.hdrDisplaySupported ? "supported" : "unsupported");
}

void DrawVolumetricCloudsSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Volumetric Clouds");
    if (s.skyType == QR_SKY_TYPE_PROCEDURAL)
    {
        DrawGlobalCloudsControls(s, b);
        DrawGlobalCirrusControls(s, b);
        return;
    }
    ImGui::TextDisabled("Volumetric clouds & cirrus require Procedural sky (Sky & Sun tab).");
    ImGui::Spacing();
}

void DrawGodRaysAndShaftsSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("God Rays & Volumetric Shafts");
    DrawBoolSettingRow("rt_sky_godrays", &s.godRays, b.godRays);
    const FloatSettingRow rayRows[] = {
        { "rt_sky_godrays_intensity", &s.godRaysIntensity, b.godRaysIntensity, 0.0f, 4.0f, "%.2f" },
        { "rt_sky_godrays_sky_threshold", &s.godRaysSkyThreshold, b.godRaysSkyThreshold, 0.0f, 1.0f, "%.2f" },
    };
    DrawFloatSettingRows(rayRows, std::size(rayRows));

    static constexpr const char *kGodrayQuality[] = { "low", "medium", "high", "ultra", "extreme" };
    DrawComboSettingRow("rt_sky_godrays_quality", &s.godRaysQuality, b.godRaysQuality,
                        kGodrayQuality, 5);

    ImGui::Separator();
    DrawVolumetricShaftsControls(s, b);
}

void DrawLevelFogSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader("Level Fog");
    const bool wasFogEnabled = s.fogEnabled;
    DrawBoolSettingRow("fog", &s.fogEnabled, b.fogEnabled);
    if (!wasFogEnabled && s.fogEnabled && s.fogDensity <= 0.0f)
    {
        s.fogDensity = 0.08f;
    }
    if (s.fogEnabled)
    {
        DrawColorSettingRow("fog_color", s.fogColor, b.fogColor);
        const FloatSettingRow fogRows[] = {
            { "fog_density", &s.fogDensity, b.fogDensity, 0.0f, 1.0f, "%.3f" },
        };
        DrawFloatSettingRows(fogRows, std::size(fogRows));
    }
}

void DrawGenerateLightsFromMapButton(int32_t &regenPrompt, uint64_t &loggedRegenLayout)
{
    if (ImGui::Button("Generate lights from map",
                      ImVec2(EditorGuiFitButtonWidth("Generate lights from map"), 0.0f)))
    {
        regenPrompt = 1;
        loggedRegenLayout = 0;
    }
    if (ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("Restore dlights for configured light models or parse all predefined "
                          "map lights into qray.lights.yaml.");
    }
}

size_t CountMapEntityLights(const std::vector<EditorLight> &lights)
{
    return size_t(std::count_if(lights.begin(), lights.end(),
                                [](const EditorLight &light) { return light.emitterUniqueID == 0; }));
}

bool DrawRemoveAllMapLightsButton(bool enabled)
{
    return EditorGuiDangerTrashButton("Remove all map lights", "remove_all_map_lights",
                                      "Remove all map dlight sources from this level.", enabled);
}

} // namespace

void EditorApp::ApplyBaselineCapture()
{
    m_baselineMaterials = m_materials;
    m_baselineSettings = m_settings;
    m_baselineSun = m_sun;
    m_baselineCustomLights = m_customLights;
    m_baselineMapLights = m_scene.lights;
    m_baselineEffects = m_levelEffects;
    m_baselineLocalVolumes = m_localLightVolumes;
    m_baselineEmitterOverrides = m_emitterLightOverrides;
    m_baselineParticleEmitters = m_runtime.particleEmitters;
    m_baselineVectorFields = m_runtime.vectorFields;
    m_effectsFingerprint = RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings);
    m_effectsTouched = false;
    m_physics.baselinePresets = m_physics.activePresets;
    m_baselineDecorations = m_runtime.decorations;
    m_baselineOverlayState = m_runtime.overlayState;
    m_baselineSurfaceState = m_runtime.surfaceState;
}

bool EditorApp::HasUnsavedEditorChanges() const
{
    return m_sceneLoaded &&
           (m_sessionDirty || !m_touchedMaterials.empty() || m_levelTouched ||
            m_modelsTouched || HasUnsavedEffectsChanges() || HasUnsavedSystemSettings() ||
            HasUnsavedDismemberChanges() ||
            (!m_levelFingerprint.empty() && LevelFingerprint() != m_levelFingerprint) ||
            (!m_modelsFingerprint.empty() && ModelsFingerprint() != m_modelsFingerprint) ||
            m_effectsTouched ||
            RenderEditorGlobalEffectsYaml(m_effectPresets, m_globalEffectBindings) != m_effectsFingerprint);
}

void EditorApp::InitEditorSessionMode()
{
    ApplyBaselineCapture();
    m_hideEmptySceneChooser = false;
    if (m_initialTab.empty() && m_maxFrames <= 0)
    {
        m_choosingMode = true;
        SetCursorMode(true);
        return;
    }

    m_choosingMode = false;
    const EditorInitialTabResolution resolved = ResolveEditorInitialTab(m_initialTab);
    m_editorMode = resolved.mode;
    m_materialTab = 0;
    if (resolved.matched)
    {
        if (resolved.mode == EditorMode::Light)
        {
            m_lightTab = resolved.tabIndex;
        }
        else if (resolved.mode == EditorMode::Effects)
        {
            m_effectsTab = resolved.tabIndex;
            if (IsEditorEffectsEntityTab(m_effectsTab))
            {
                EnsureEntityFxPreviewModel(m_previewModelPath);
            }
        }
        else if (resolved.mode == EditorMode::Physics)
        {
            EnsurePhysicsPreviewReady();
        }
        else if (resolved.mode == EditorMode::Material)
        {
            m_materialTab = resolved.tabIndex;
        }
        else if (resolved.mode == EditorMode::Overlays)
        {
            m_overlaysTab = resolved.tabIndex;
        }
    }
    SetCursorMode(true);
}

void EditorApp::StartEditorMode(EditorMode mode)
{
    m_editorMode = mode;
    m_choosingMode = false;
    m_customPlacing = false;
    m_customCloning = -1;
    m_placingSun = false;
    m_effectPlacing = false;
    m_physics.clickToCutMode = false;
    m_decorPlacing = false;
    m_overlayPlacing = false;
    FinishEffectGizmoDrag(false);
    FinishParticleGizmoDrag(false);
    FinishPhysicsGizmoDrag(false);
    FinishLocalVolumeGizmoDrag(false);
    FinishEntityFxGizmoDrag(false);
    if (mode == EditorMode::Physics)
    {
        EnsurePhysicsPreviewReady();
    }
    else if (mode == EditorMode::Effects && IsEditorEffectsEntityTab(m_effectsTab))
    {
        EnsureEntityFxPreviewModel(m_previewModelPath);
    }
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    if (m_sceneLoaded && m_decorationsChanged)
    {
        m_decorationsChanged = false;
        const uint8_t *pal = m_palette.size() >= 768 ? m_palette.data() : nullptr;
        m_runtime.RebuildDecorationSceneGeometry(m_instance, m_assets, pal, &m_materialsDocument,
                                                 &m_baseMaterialsDocument);
        SyncNewDecorationMaterialsToBaseline();
        m_materialsChanged = true;
    }
    if (m_sceneLoaded && m_overlaysChanged)
    {
        m_overlaysChanged = false;
        if (m_overlaysNeedStaticReupload)
        {
            m_overlaysNeedStaticReupload = false;
            m_materialsChanged = true;
        }
    }
    if (m_sceneLoaded && m_materialsChanged)
    {
        m_materialsChanged = false;
        if (m_instance != nullptr)
        {
            UploadStaticGeometry();
        }
        else
        {
            BuildEmissiveLights();
        }
    }
    SetCursorMode(true);
}

void EditorApp::BackToChooser()
{
    m_hideEmptySceneChooser = false;
    m_customPlacing = false;
    m_customCloning = -1;
    m_placingSun = false;
    m_effectPlacing = false;
    m_decorPlacing = false;
    m_overlayPlacing = false;
    FinishEffectGizmoDrag(false);
    FinishParticleGizmoDrag(false);
    FinishLocalVolumeGizmoDrag(false);
    FinishDecorationGizmoDrag(false);
    FinishDecorationGrab(false);
    FinishOverlayGizmoDrag(false);
    FinishOverlayGrab(false);
    m_choosingMode = true;
    SetCursorMode(true);
}

bool EditorApp::HasActiveViewportPlacement() const
{
    return m_placingSun || m_customPlacing || m_customCloning >= 0 || m_effectPlacing ||
           m_physics.clickToCutMode || m_decorPlacing || m_overlayPlacing;
}

EditorEscapeState EditorApp::BuildEscapeState() const
{
    EditorEscapeState state;
    state.hasOpenPopup = m_ui.HasOpenPopup();
    state.hasModalPrompt = m_sessionPrompt != 0 || m_resetPrompt != 0 || m_regenPrompt != 0;
    state.openLevelDialog = m_openLevelDialog;
    state.openModDialog = m_openModDialog;
    state.aiTextureDialog = IsAiTextureDialogOpen();
    state.decorBrowseDialog = m_decorBrowseOpen;
    state.textureBrowser = !m_textureBrowserMaterial.empty();
    state.sceneLoaded = m_sceneLoaded;
    state.choosingMode = m_choosingMode;
    state.emptySceneChooserVisible = !m_sceneLoaded && !m_hideEmptySceneChooser &&
                                     !state.openLevelDialog && !state.openModDialog &&
                                     !state.hasModalPrompt;
    state.activePlacement = HasActiveViewportPlacement();
    state.activeMarquee = m_marqueePending || m_marqueeDragging;
    state.activeDrag = HasActiveViewportDrag();
    state.wantsTextInput = m_ui.WantsTextInput();
    state.showPanel = m_showPanel;
    return state;
}

bool EditorApp::DismissModalOrDialogEscape(EditorEscapeAction action)
{
    switch (action)
    {
    case EditorEscapeAction::CloseTopPopup:
        return m_ui.RequestCloseTopPopup();
    case EditorEscapeAction::DismissModalPrompt:
        m_sessionPrompt = 0;
        m_pendingAction = PendingSessionAction::None;
        m_pendingActionPath.clear();
        m_pendingActionFlag = false;
        m_resetPrompt = 0;
        m_regenPrompt = 0;
        return true;
    case EditorEscapeAction::CloseOpenLevelDialog:
        m_openLevelDialog = false;
        return true;
    case EditorEscapeAction::CloseOpenModDialog:
        m_openModDialog = false;
        return true;
    case EditorEscapeAction::CloseAiTextureDialog:
        return CancelAiTextureGeneratorDialog();
    case EditorEscapeAction::CloseDecorBrowseDialog:
        m_decorBrowseOpen = false;
        return true;
    case EditorEscapeAction::CloseTextureBrowser:
        m_textureBrowserMaterial.clear();
        m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
        return true;
    case EditorEscapeAction::DismissModeChooser:
        m_choosingMode = false;
        SetCursorMode(false);
        return true;
    case EditorEscapeAction::DismissEmptySceneChooser:
        m_hideEmptySceneChooser = true;
        return true;
    default:
        return false;
    }
}

bool EditorApp::DismissViewportOrPanelEscape(EditorEscapeAction action)
{
    switch (action)
    {
    case EditorEscapeAction::CancelPlacement:
        CancelActiveViewportDrags();
        SetCursorMode(true);
        return true;
    case EditorEscapeAction::CancelMarquee:
        CancelMarqueeSelection();
        return true;
    case EditorEscapeAction::CancelActiveDrag:
        CancelActiveViewportDrags();
        return true;
    case EditorEscapeAction::CancelActiveTextInput:
    {
        EditorEvent escEvent;
        escEvent.type = EditorEventType::Key;
        escEvent.key = EditorKey::Escape;
        escEvent.down = true;
        escEvent.modifiers.shift = m_keys[size_t(EditorKey::Shift)];
        escEvent.modifiers.ctrl = m_keys[size_t(EditorKey::Ctrl)];
        escEvent.modifiers.alt = m_keys[size_t(EditorKey::Alt)];
        m_ui.HandleEvent(escEvent);
        m_escapeForwardedToUi = true;
        return true;
    }
    case EditorEscapeAction::HideInspectorPanel:
        SetCursorMode(false);
        return true;
    default:
        return false;
    }
}

bool EditorApp::DismissActiveEditorWindow(EditorEscapeAction action)
{
    return DismissModalOrDialogEscape(action) || DismissViewportOrPanelEscape(action);
}

bool EditorApp::CancelActivePlacementOrDialog()
{
    const EditorEscapeAction action = ResolveEditorEscapeAction(BuildEscapeState());
    return action != EditorEscapeAction::None &&
           action != EditorEscapeAction::CancelActiveDrag &&
           action != EditorEscapeAction::CancelActiveTextInput &&
           action != EditorEscapeAction::HideInspectorPanel &&
           DismissActiveEditorWindow(action);
}

bool EditorApp::HandleEditorModeKeyDown(int key)
{
    (void)key;
    DismissActiveEditorWindow(ResolveEditorEscapeAction(BuildEscapeState()));
    return true;
}

void EditorApp::PlaceLightOrSunFromPick(const float direction[3], float surfaceDistance,
                                        bool hitSurface)
{
    if (m_placingSun)
    {
        ApplySunDirectionFromRay(direction, m_sun);
        m_placingSun = false;
        SetCursorMode(true);
        PrintMessage("sun: direction updated from viewport pick", this);
        return;
    }

    const float dist = hitSurface ? std::max(16.0f, surfaceDistance) : 128.0f;
    m_hasPickPoint = true;
    m_pickCluster = 0;
    for (int axis = 0; axis < 3; axis++)
    {
        m_pickPoint[axis] = m_cameraPosition[axis] + direction[axis] * dist;
    }
    const bool hasCloneSrc =
        m_customCloning >= 0 && size_t(m_customCloning) < m_scene.lights.size();
    const EditorLight *source = hasCloneSrc ? &m_scene.lights[size_t(m_customCloning)] : nullptr;
    AddCustomLight(source, LightSpawn::Clone);
    m_customPlacing = false;
    m_customCloning = -1;
    m_lightTab = static_cast<int32_t>(EditorLightTab::Custom);
    SetCursorMode(true);
}

void EditorApp::ToggleAdditiveLightSelection(int32_t light, bool lightCustom)
{
    auto appendUnique = [](std::vector<int32_t> &list, int32_t value) {
        if (value >= 0 && std::find(list.begin(), list.end(), value) == list.end())
        {
            list.push_back(value);
        }
    };
    appendUnique(m_selectedLights, m_selectedLight);
    appendUnique(m_selectedCustomLights, m_selectedCustomLight);

    if (light < 0)
    {
        return;
    }

    std::vector<int32_t> &targetList = lightCustom ? m_selectedCustomLights : m_selectedLights;
    const auto existing = std::find(targetList.begin(), targetList.end(), light);
    if (existing != targetList.end())
    {
        targetList.erase(existing);
    }
    else
    {
        targetList.push_back(light);
    }
    SyncPrimaryLightSelection();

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
}

void EditorApp::SetSingleLightSelection(int32_t light, bool lightCustom)
{
    m_selectedLight = -1;
    m_selectedCustomLight = -1;
    m_selectedLights.clear();
    m_selectedCustomLights.clear();
    if (light < 0)
    {
        return;
    }

    m_selectedLight = lightCustom ? -1 : light;
    m_selectedCustomLight = lightCustom ? light : -1;
    if (lightCustom)
    {
        m_selectedCustomLights.push_back(light);
    }
    else
    {
        m_selectedLights.push_back(light);
    }
    m_lightTab = static_cast<int32_t>(lightCustom ? EditorLightTab::Custom : EditorLightTab::Entity);
}

void EditorApp::HandleLightModePick(const float direction[3], float surfaceDistance, bool hitSurface)
{
    if (m_placingSun || m_customPlacing || m_customCloning >= 0)
    {
        PlaceLightOrSunFromPick(direction, surfaceDistance, hitSurface);
        return;
    }

    float lightDistance = 0.0f;
    bool lightCustom = false;
    const int32_t light = PickLight(m_cameraPosition, direction, lightDistance, lightCustom);
    const bool additive = m_pendingAdditivePick || m_keys[size_t(EditorKey::Ctrl)] ||
                          m_keys[size_t(EditorKey::Shift)];
    m_hasPickPoint = hitSurface;
    if (additive)
    {
        ToggleAdditiveLightSelection(light, lightCustom);
    }
    else
    {
        SetSingleLightSelection(light, lightCustom);
    }
    if (hitSurface)
    {
        for (int axis = 0; axis < 3; axis++)
        {
            m_pickPoint[axis] = m_cameraPosition[axis] + direction[axis] * surfaceDistance;
        }
    }
}

void EditorApp::OpenTextureBrowserForSlot(const std::string &materialName, EditorTextureSlot slot)
{
    m_textureBrowserTarget = TextureBrowserTarget::MaterialSlot;
    m_textureBrowserSlot = slot;
    m_textureBrowserMaterial = materialName;
    m_textureBrowserRequested = true;
}

void EditorApp::MarkMaterialEdited(int32_t materialIndex)
{
    if (materialIndex < 0 || size_t(materialIndex) >= m_materials.Count())
    {
        m_materialsChanged = true;
        m_runtime.mediumVolumesDirty = true;
        return;
    }

    const std::string &name = m_materials.NameAt(size_t(materialIndex));
    TouchMaterial(name);

    for (const EditorSurface &surf : m_scene.surfaces)
    {
        if (EqualsIgnoreCase(surf.textureName, name.c_str()) ||
            EqualsIgnoreCase(m_materials.EffectiveNameFor(surf), name.c_str()))
        {
            m_materialsChanged = true;
            m_runtime.mediumVolumesDirty = true;
            return;
        }
    }
    for (const EditorOverlaySurface &ov : m_scene.overlaySurfaces)
    {
        if (EqualsIgnoreCase(ov.shaderName, name.c_str()))
        {
            m_materialsChanged = true;
            return;
        }
    }
}

void EditorApp::InvalidateMaterialOverlayCache(const std::string &matName,
                                               const EditorMaterialParams &params,
                                               const EditorTexture *matTex)
{
    if (m_instance == nullptr)
    {
        return;
    }
    m_runtime.overlayCache.InvalidateImage(m_instance, matName);
    if (!params.baseTexture.empty())
    {
        m_runtime.overlayCache.InvalidateImage(m_instance, params.baseTexture);
    }
    if (!params.emissiveTexture.empty())
    {
        m_runtime.overlayCache.InvalidateImage(m_instance, params.emissiveTexture);
    }
    if (matTex != nullptr)
    {
        for (const EditorOverlayStage &st : matTex->shaderStages)
        {
            if (!st.map.empty())
            {
                m_runtime.overlayCache.InvalidateImage(m_instance, st.map);
            }
        }
    }
}

void EditorApp::MarkMaterialsEdited()
{
    MarkMaterialEdited(m_selectedMaterial);
}

bool EditorApp::SaveSessionToDisk()
{
    const bool ok = ApplySession();
    if (ok)
    {
        ApplyBaselineCapture();
    }
    return ok;
}

void EditorApp::CancelSessionChanges()
{
    DiscardSession();
    ApplyBaselineCapture();
}

void EditorApp::RequestEditorExit()
{
    RequestSessionAction(PendingSessionAction::Exit);
}

void EditorApp::UploadTorchLight(QrResult &lastResult)
{
    EditorLight torch;
    std::copy_n(m_cameraPosition, 3, torch.position);
    torch.radius = 8.0f;
    const float warm[3] = { 1.0f, 0.92f, 0.78f };
    SetEditorLightTint(torch, warm);
    SetEditorLightIntensity(torch, 350.0f);
    UploadLight(torch, kTorchUniqueId, lastResult);
}

namespace
{
void EffectiveLightOrigin(const EditorLight &light, float outPos[3])
{
    outPos[0] = light.position[0] + (light.hasOffset ? light.offset[0] : 0.0f);
    outPos[1] = light.position[1] + (light.hasOffset ? light.offset[1] : 0.0f);
    outPos[2] = light.position[2] + (light.hasOffset ? light.offset[2] : 0.0f);
}

float ComputePixelsPerUnit(const EditorCameraBasis &cam, const float pos[3], float &outDist)
{
    const float dx = pos[0] - cam.origin[0];
    const float dy = pos[1] - cam.origin[1];
    const float dz = pos[2] - cam.origin[2];
    const float depth = dx * cam.forward[0] + dy * cam.forward[1] + dz * cam.forward[2];
    outDist = std::sqrt(dx * dx + dy * dy + dz * dz);
    if (depth <= 0.0f || cam.tanHalfFovY <= 0.0f)
    {
        return 0.0f;
    }
    return (0.5f * cam.viewportHeight) / (depth * cam.tanHalfFovY);
}

void DrawCustomLightGlyph(ImDrawList *draw, float cx, float cy, float dist, float scale,
                          bool centerHovered)
{
    constexpr int kGlyphSegs = 10;
    constexpr size_t kGlyphPointCount = size_t(kGlyphSegs) + 1;
    const float radius = std::clamp(dist * 0.005f, 1.0f, 24.0f) * scale;
    std::array<ImVec2, kGlyphPointCount> pts = {};
    for (size_t g = 0; g < kGlyphPointCount; ++g)
    {
        const float angle = (45.0f + 270.0f * float(g) / float(kGlyphSegs)) * kDegToRad;
        pts[g] = ImVec2(cx + std::cos(angle) * radius, cy - std::sin(angle) * radius);
    }
    const ImU32 glyphColor =
        centerHovered ? IM_COL32(255, 214, 64, 255) : IM_COL32(200, 235, 255, 255);
    draw->AddPolyline(pts.data(), int(kGlyphPointCount), glyphColor, ImDrawFlags_None,
                      centerHovered ? 2.5f : 2.0f);
}

struct ViewportLightDrawState
{
    const EditorCameraBasis &cam;
    int32_t selectedIdx = -1;
    const std::vector<int32_t> *selectedIndices = nullptr;
    const std::vector<int32_t> *marqueeHoverIndices = nullptr;
    int32_t hoverIdx = -1;
    bool custom = false;
    const std::function<bool(const float[3], float &, float &)> &project;
    bool centerHovered = false;
};

bool IndexInSortedOrList(const std::vector<int32_t> *list, int32_t idx)
{
    return list != nullptr && std::find(list->begin(), list->end(), idx) != list->end();
}

void DrawViewportLightList(ImDrawList *draw, const std::vector<EditorLight> &lights,
                           const ViewportLightDrawState &state)
{
    for (size_t i = 0; i < lights.size(); ++i)
    {
        float pos[3] = {};
        EffectiveLightOrigin(lights[i], pos);

        float sx = 0.0f;
        float sy = 0.0f;
        if (!state.project(pos, sx, sy))
        {
            continue;
        }

        float dist = 0.0f;
        const float scale = ComputePixelsPerUnit(state.cam, pos, dist);
        const bool isSel =
            state.selectedIdx == int32_t(i) || IndexInSortedOrList(state.selectedIndices, int32_t(i));
        const bool isHov = state.hoverIdx == int32_t(i) ||
                           IndexInSortedOrList(state.marqueeHoverIndices, int32_t(i));
        const ImU32 idleColor =
            lights[i].enabled ? IM_COL32(0, 255, 255, 200) : IM_COL32(128, 128, 128, 140);
        const ImU32 color =
            isHov ? IM_COL32(255, 214, 64, 255) : (isSel ? IM_COL32(255, 255, 255, 255) : idleColor);

        draw->AddCircle(ImVec2(sx, sy), std::max(1.0f, lights[i].radius * scale), color, 0,
                        (isSel || isHov) ? 2.5f : 2.0f);

        if (state.custom)
        {
            DrawCustomLightGlyph(draw, sx, sy, dist, scale, isSel && state.centerHovered);
        }

        const float dirLenSq = lights[i].direction[0] * lights[i].direction[0] +
                               lights[i].direction[1] * lights[i].direction[1] +
                               lights[i].direction[2] * lights[i].direction[2];
        if (lights[i].spot && dirLenSq > 0.0f)
        {
            DrawSpotCone(draw, state.project,
                         { pos, lights[i].direction, lights[i].radius, lights[i].angleOuter },
                         color);
            DrawSpotCone(draw, state.project,
                         { pos, lights[i].direction, lights[i].radius, lights[i].angleInner },
                         IM_COL32(200, 235, 255, 255));
        }
    }
}
void DrawLightPlacementPrompt(ImDrawList *draw, bool placingSun, uint32_t clientWidth)
{
    const char *msg = placingSun ? "Click in viewport to set sun direction (Esc cancels)"
                                 : "Click surface in viewport to place light (Esc cancels)";
    const ImVec2 sz = ImGui::CalcTextSize(msg);
    const ImVec2 pos(float(clientWidth) * 0.5f - sz.x * 0.5f,
                     ImGui::GetFrameHeight() + 16.0f * EditorGuiScale());
    draw->AddText(ImVec2(pos.x + 1.0f, pos.y + 1.0f), IM_COL32(0, 0, 0, 200), msg);
    draw->AddText(pos, IM_COL32(255, 224, 112, 255), msg);
}
} // namespace

void EditorApp::DrawLightEditorViewportExtras()
{
    if (m_choosingMode || m_editorMode != EditorMode::Light || m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    if (draw == nullptr)
    {
        return;
    }

    const EditorCameraBasis cam = CameraBasis();
    const auto project = [this](const float p[3], float &x, float &y) {
        return ProjectPoint(p, x, y);
    };

    MarqueeLightSelectionResult marqueePreview;
    const std::vector<int32_t> *hoverMap = nullptr;
    const std::vector<int32_t> *hoverCustom = nullptr;
    if (m_marqueeDragging && m_showPanel && !HasModalOpen())
    {
        const MarqueeSelectionQuery query = {
            m_marqueeStart[0], m_marqueeStart[1], m_marqueeEnd[0], m_marqueeEnd[1], false,
            nullptr,           nullptr,
        };
        marqueePreview =
            SelectVisibleLightsInMarquee(MarqueeCamera(), m_scene.lights, m_customLights, query);
        hoverMap = &marqueePreview.mapIndices;
        hoverCustom = &marqueePreview.customIndices;
    }

    DrawViewportLightList(draw, m_scene.lights,
                          { cam, m_selectedLight, &m_selectedLights, hoverMap, m_hoverLight,
                            false, project, false });
    const bool centerActive =
        !HasMultiLightSelection() &&
        (m_hoverGizmoPart == GizmoPart::Center || m_grabDragging);
    DrawViewportLightList(draw, m_customLights,
                          { cam, m_selectedCustomLight, &m_selectedCustomLights, hoverCustom,
                            m_hoverCustomLight, true, project, centerActive });

    if (m_placingSun || m_customPlacing || m_customCloning >= 0)
    {
        DrawLightPlacementPrompt(draw, m_placingSun, m_clientWidth);
    }
}

namespace
{

struct BrowserDirEntry
{
    std::string name;
    std::string fullPath;
    bool isDir = false;
};

bool ContainsTextIgnoreCase(const std::string &haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }

    const size_t nLen = std::strlen(needle);
    if (nLen > haystack.size())
    {
        return false;
    }

    for (size_t i = 0; i + nLen <= haystack.size(); i++)
    {
        size_t j = 0;
        while (j < nLen &&
               std::tolower(static_cast<unsigned char>(haystack[i + j])) ==
                   std::tolower(static_cast<unsigned char>(needle[j])))
        {
            j++;
        }
        if (j == nLen)
        {
            return true;
        }
    }

    return false;
}

bool IsBrowserMapFile(const std::filesystem::path &path)
{
    std::string ext = path.extension().string();
    for (char &ch : ext)
    {
        ch = char(std::tolower(static_cast<unsigned char>(ch)));
    }
    return ext == ".bsp" || ext == ".obj";
}

std::vector<BrowserDirEntry> ListBrowserDirectory(const std::string &dir, bool includeMaps)
{
    std::vector<BrowserDirEntry> result;
    std::error_code ec;

    if (dir.empty() || !std::filesystem::is_directory(dir, ec))
    {
        return result;
    }

    for (const std::filesystem::directory_entry &entry :
         std::filesystem::directory_iterator(dir, ec))
    {
        const bool isDir = entry.is_directory(ec);
        const bool isFile = includeMaps && entry.is_regular_file(ec) && IsBrowserMapFile(entry.path());
        if (!isDir && !isFile)
        {
            continue;
        }

        result.push_back(BrowserDirEntry{
            entry.path().filename().string(),
            entry.path().lexically_normal().string(),
            isDir,
        });
    }

    std::sort(result.begin(), result.end(), [](const BrowserDirEntry &a, const BrowserDirEntry &b) {
        if (a.isDir != b.isDir)
        {
            return a.isDir;
        }
        return a.name < b.name;
    });

    return result;
}

void SetBrowserDir(std::string &dir, char *buf, size_t bufSize, const std::string &target)
{
    std::error_code ec;
    const std::filesystem::path absPath = std::filesystem::absolute(target, ec).lexically_normal();
    dir = ec ? target : absPath.string();
    std::snprintf(buf, bufSize, "%s", dir.c_str());
}

void DrawDirectoryPathBar(std::string &dir, char *buf, size_t bufSize, const char *idSuffix)
{
    const float btnW = std::max(EditorGuiFitButtonWidth("Go", 54.0f),
                                EditorGuiFitButtonWidth("Up", 54.0f));
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float inputW = std::max(120.0f, ImGui::GetContentRegionAvail().x - (btnW + spacing) * 2.0f);

    ImGui::SetNextItemWidth(inputW);
    const std::string inputId = std::string("##dir_") + idSuffix;
    const bool submitted =
        ImGui::InputText(inputId.c_str(), buf, bufSize, ImGuiInputTextFlags_EnterReturnsTrue);

    ImGui::SameLine();
    if (ImGui::Button((std::string("Go##go_") + idSuffix).c_str(), ImVec2(btnW, 0.0f)) || submitted)
    {
        std::error_code ec;
        if (std::filesystem::is_directory(buf, ec))
        {
            SetBrowserDir(dir, buf, bufSize, buf);
        }
    }

    ImGui::SameLine();
    if (ImGui::Button((std::string("Up##up_") + idSuffix).c_str(), ImVec2(btnW, 0.0f)))
    {
        const std::filesystem::path parent = std::filesystem::path(dir).parent_path();
        if (!parent.empty())
        {
            SetBrowserDir(dir, buf, bufSize, parent.string());
        }
    }
}

} // namespace

void EditorApp::DrawLevelsInModSubmenu()
{
    if (!ImGui::BeginMenu("Levels in Mod", !m_mapCatalog.empty()))
    {
        return;
    }

    int32_t shown = 0;
    for (const MapCatalogItem &item : m_mapCatalog)
    {
        if (item.isBrushSubmodel && !m_showBrushSubmodels)
        {
            continue;
        }
        const bool active = m_sceneLoaded && item.levelKey == m_sessionPaths.level;
        const std::string label =
            item.hasSavedSettings ? (item.levelKey + "  [saved]") : item.levelKey;
        if (ImGui::MenuItem(label.c_str(), nullptr, active))
        {
            RequestSessionAction(PendingSessionAction::OpenScene, item.path);
        }
        shown++;
    }

    if (shown == 0)
    {
        ImGui::MenuItem("No playable maps found", nullptr, false, false);
    }
    ImGui::EndMenu();
}

void EditorApp::DrawSwitchModSubmenu()
{
    if (!ImGui::BeginMenu("Switch Mod", !m_discoveredMods.empty()))
    {
        return;
    }

    const std::vector<std::string> labels = FormatEditorSwitchModLabels(m_discoveredMods);
    for (size_t i = 0; i < m_discoveredMods.size(); ++i)
    {
        const std::string &modDir = m_discoveredMods[i];
        const std::string &label = labels[i];
        const bool active = !m_gamePath.empty() && modDir == m_gamePath;
        ImGui::PushID(modDir.c_str());
        if (ImGui::MenuItem(label.c_str(), nullptr, active))
        {
            RequestSessionAction(PendingSessionAction::OpenMod, modDir, m_modUseOwnYaml);
        }
        if (ImGui::IsItemHovered())
        {
            ImGui::SetTooltip("%s", modDir.c_str());
        }
        ImGui::PopID();
    }
    ImGui::EndMenu();
}

void EditorApp::DrawFilePlayMenuItem()
{
    const bool running = m_playProcess.IsActive() || m_rendererSuspended;
    const bool canPlay = CanPlayCurrentLevel() && !running;
    const char *label = running ? "Play Level (Running...)" : "Play Level";
    if (ImGui::MenuItem(label, "Ctrl+P", false, canPlay))
    {
        RequestPlayLevel();
    }
}

void EditorApp::DrawFileMenu()
{
    if (!ImGui::BeginMenu("File"))
    {
        return;
    }

    if (ImGui::MenuItem("Open Level...", "Ctrl+O"))
    {
        OpenLevelBrowserDialog();
    }
    if (ImGui::MenuItem("Open Mod / Game Directory...", "Ctrl+M"))
    {
        OpenModBrowserDialog();
    }
    DrawLevelsInModSubmenu();
    DrawSwitchModSubmenu();
    ImGui::Separator();

    DrawFilePlayMenuItem();
    ImGui::Separator();

    if (ImGui::MenuItem("Reload Level", "Ctrl+R", false, m_sceneLoaded))
    {
        RequestSessionAction(PendingSessionAction::ReloadScene);
    }
    if (ImGui::MenuItem("Close Level", "Ctrl+W", false, m_sceneLoaded))
    {
        RequestSessionAction(PendingSessionAction::CloseScene);
    }
    if (ImGui::MenuItem("Close / Unload Mod", nullptr, false, !m_gamePath.empty()))
    {
        RequestSessionAction(PendingSessionAction::UnloadMod);
    }
    ImGui::Separator();

    if (ImGui::MenuItem("Multiplayer Mode (Deathmatch)", nullptr, m_multiplayerMode))
    {
        m_multiplayerMode = !m_multiplayerMode;
        if (m_sceneLoaded)
        {
            RequestSessionAction(PendingSessionAction::ReloadScene);
        }
    }
    ImGui::Separator();

    const bool canSave = m_sceneLoaded && HasUnsavedEditorChanges();
    if (ImGui::MenuItem("Save Session", "Ctrl+S", false, canSave))
    {
        SaveSessionToDisk();
    }
    if (ImGui::MenuItem("Revert Unsaved Changes", nullptr, false, canSave))
    {
        CancelSessionChanges();
    }
    if (ImGui::MenuItem("Reset Session Files...", nullptr, false, m_sceneLoaded))
    {
        m_resetPrompt = 1;
        m_loggedResetLayout = 0;
    }
    ImGui::Separator();

    if (ImGui::MenuItem("Exit"))
    {
        RequestEditorExit();
    }

    ImGui::EndMenu();
}

void EditorApp::DrawEditMenu()
{
    if (!ImGui::BeginMenu("Edit"))
    {
        return;
    }

    const bool canUndo = m_sceneLoaded && m_undoHistory.CanUndo();
    const bool canRedo = m_sceneLoaded && m_undoHistory.CanRedo();
    const std::string &undoWhat = m_undoHistory.NextUndoLabel();
    const std::string &redoWhat = m_undoHistory.NextRedoLabel();

    const std::string undoLabel =
        canUndo ? ("Undo " + (undoWhat.empty() ? std::string("Step") : undoWhat) + " (" +
                   std::to_string(m_undoHistory.UndoCount()) + ")")
                : std::string("Undo");
    if (ImGui::MenuItem(undoLabel.c_str(), "Ctrl+Z", false, canUndo))
    {
        RequestUndo();
    }

    const std::string redoLabel =
        canRedo ? ("Redo " + (redoWhat.empty() ? std::string("Step") : redoWhat) + " (" +
                   std::to_string(m_undoHistory.RedoCount()) + ")")
                : std::string("Redo");
    if (ImGui::MenuItem(redoLabel.c_str(), "Ctrl+Shift+Z", false, canRedo))
    {
        RequestRedo();
    }

    ImGui::EndMenu();
}

void EditorApp::DrawModeMenu()
{
    if (!ImGui::BeginMenu("Mode"))
    {
        return;
    }

    struct ModeMenuEntry
    {
        const char *label;
        EditorMode mode;
    };
    static constexpr ModeMenuEntry kEntries[] = {
        { "Material Editor", EditorMode::Material },
        { "Light Editor", EditorMode::Light },
        { "Effects & VFX", EditorMode::Effects },
        { "Physics Editor", EditorMode::Physics },
        { "Models Editor", EditorMode::Decorations },
        { "Decals & Overlays", EditorMode::Overlays },
    };
    for (const ModeMenuEntry &entry : kEntries)
    {
        const bool selected = m_sceneLoaded && !m_choosingMode && m_editorMode == entry.mode;
        if (ImGui::MenuItem(entry.label, nullptr, selected, m_sceneLoaded))
        {
            StartEditorMode(entry.mode);
        }
    }

    if (ImGui::MenuItem("Mode Chooser...", nullptr, m_sceneLoaded && m_choosingMode, m_sceneLoaded))
    {
        BackToChooser();
    }

    ImGui::Separator();

    if (ImGui::MenuItem("Generate Lights from Map...", nullptr, false, m_sceneLoaded))
    {
        m_regenPrompt = 1;
        m_loggedRegenLayout = 0;
    }

    ImGui::EndMenu();
}

void EditorApp::DrawViewMenu()
{
    if (!ImGui::BeginMenu("View"))
    {
        return;
    }

    if (ImGui::MenuItem("Inspector Panel (Cursor Mode)", "Tab", m_sceneLoaded && m_showPanel,
                        m_sceneLoaded))
    {
        SetCursorMode(!m_showPanel);
    }

    if (ImGui::MenuItem("Torch Mode (Headlight)", nullptr, m_sceneLoaded && m_torchMode,
                        m_sceneLoaded))
    {
        m_torchMode = !m_torchMode;
    }

    if (ImGui::MenuItem("Collision Boxes (Physics)", nullptr,
                        m_sceneLoaded && m_physics.showCollisionBoxes, m_sceneLoaded))
    {
        m_physics.showCollisionBoxes = !m_physics.showCollisionBoxes;
    }

    if (ImGui::MenuItem("Performance Overlay", "Ctrl+Shift+P", m_showPerfOverlay))
    {
        m_showPerfOverlay = !m_showPerfOverlay;
    }

    if (ImGui::MenuItem("Reset Camera to Spawn", "Home", false, m_sceneLoaded))
    {
        ResetCameraToScene();
    }

    ImGui::EndMenu();
}

void EditorApp::DrawMenuBarStatus()
{
    const std::string modName =
        m_gamePath.empty() ? std::string("none")
                           : std::filesystem::path(m_gamePath).filename().string();
    const std::string levelName =
        !m_sceneLoaded ? std::string("none")
                       : (m_sessionPaths.level.empty() ? std::string("scene") : m_sessionPaths.level);
    const bool dirty = HasUnsavedEditorChanges();
    const std::string status = "Mod: " + modName + "  |  Level: " + levelName +
                               (m_sceneLoaded ? (m_multiplayerMode ? " [MP]" : " [SP]") : "") +
                               (dirty ? "  [Unsaved]" : "");
    EditorGuiDrawMenuBarStatus(status.c_str(), dirty, m_fpsCounter);
}

void EditorApp::DrawMainMenuBar()
{
    m_menuBarBottom = 0.0f;
    if (!ImGui::BeginMainMenuBar())
    {
        return;
    }

    m_menuBarBottom = ImGui::GetWindowPos().y + ImGui::GetWindowSize().y;
    DrawFileMenu();
    DrawEditMenu();
    DrawModeMenu();
    DrawViewMenu();
    DrawMenuBarStatus();
    ImGui::EndMainMenuBar();
}

void EditorApp::DrawOpenLevelModTab(std::string &chosenPath)
{
    const ImGuiTabItemFlags flags = m_openLevelTab == 0 ? ImGuiTabItemFlags_SetSelected : 0;
    if (!ImGui::BeginTabItem("Mod Levels", nullptr, flags))
    {
        return;
    }

    const float scale = EditorGuiScale();
    const ImGuiStyle &style = ImGui::GetStyle();
    m_openLevelTab = 0;
    const float checkW = ImGui::GetFrameHeight() + style.ItemInnerSpacing.x +
                         ImGui::CalcTextSize("Show brush models (b_*.bsp)").x;
    const float searchW =
        std::max(140.0f * scale, ImGui::GetContentRegionAvail().x - checkW - style.ItemSpacing.x);
    ImGui::SetNextItemWidth(searchW);
    ImGui::InputTextWithHint("##level_search", "Filter maps...", m_openLevelSearch,
                             sizeof(m_openLevelSearch));
    ImGui::SameLine();
    ImGui::Checkbox("Show brush models (b_*.bsp)", &m_showBrushSubmodels);

    const float footerH = ImGui::GetFrameHeightWithSpacing() * 2.0f + style.ItemSpacing.y * 2.0f +
                          4.0f * scale;
    const float listH = ImGui::GetContentRegionAvail().y - footerH;
    if (ImGui::BeginChild("##mod_levels", ImVec2(0.0f, std::max(120.0f, listH)), true))
    {
        if (m_mapCatalog.empty())
        {
            ImGui::TextDisabled("No maps mounted. Load a mod or switch to Filesystem.");
        }
        for (size_t i = 0; i < m_mapCatalog.size(); i++)
        {
            const MapCatalogItem &item = m_mapCatalog[i];
            if ((item.isBrushSubmodel && !m_showBrushSubmodels) ||
                (!ContainsTextIgnoreCase(item.levelKey, m_openLevelSearch) &&
                 !ContainsTextIgnoreCase(item.path, m_openLevelSearch)))
            {
                continue;
            }

            const bool selected = m_selectedCatalogMap == int32_t(i);
            std::string row = item.levelKey + "   (" + item.path + ")   [" + item.source + "]";
            if (item.hasSavedSettings)
            {
                row += " [configured]";
            }
            if (ImGui::Selectable(row.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick))
            {
                m_selectedCatalogMap = int32_t(i);
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    chosenPath = item.path;
                }
            }
        }
    }
    ImGui::EndChild();
    ImGui::EndTabItem();
}

namespace
{
void DrawFsLevelQuickButtons(std::string &dir, char *buf, size_t bufSize,
                             const std::string &gamePath)
{
    std::error_code ec;
    const bool hasScenes = std::filesystem::is_directory("build/linux-editor/scenes", ec);
    if (hasScenes && ImGui::Button("Scenes", ImVec2(EditorGuiFitButtonWidth("Scenes"), 0.0f)))
    {
        SetBrowserDir(dir, buf, bufSize, "build/linux-editor/scenes");
    }
    if (hasScenes && !gamePath.empty())
    {
        ImGui::SameLine();
    }
    if (!gamePath.empty() &&
        ImGui::Button("Game Dir", ImVec2(EditorGuiFitButtonWidth("Game Dir"), 0.0f)))
    {
        SetBrowserDir(dir, buf, bufSize, gamePath);
    }
}

void DrawFsLevelEntryRow(const BrowserDirEntry &entry, std::string &dir, char *buf, size_t bufSize,
                         std::string &selectedFile, std::string &chosenPath)
{
    const std::string label = FormatEditorBrowserEntryLabel(entry.name, entry.isDir);
    const bool selected = !entry.isDir && selectedFile == entry.fullPath;
    const bool clicked = ImGui::Selectable(label.c_str(), selected,
                                           ImGuiSelectableFlags_AllowDoubleClick);
    const bool dblClick = clicked && ImGui::IsMouseDoubleClicked(0);

    if (entry.isDir && dblClick)
    {
        SetBrowserDir(dir, buf, bufSize, entry.fullPath);
        selectedFile.clear();
    }
    else if (!entry.isDir && clicked)
    {
        selectedFile = entry.fullPath;
        if (dblClick)
        {
            chosenPath = entry.fullPath;
        }
    }
}
} // namespace

void EditorApp::DrawOpenLevelFsTab(std::string &chosenPath)
{
    const ImGuiTabItemFlags flags = m_openLevelTab == 1 ? ImGuiTabItemFlags_SetSelected : 0;
    if (!ImGui::BeginTabItem("Filesystem", nullptr, flags))
    {
        return;
    }

    m_openLevelTab = 1;
    DrawDirectoryPathBar(m_fileBrowserDir, m_fileBrowserPathInput,
                         sizeof(m_fileBrowserPathInput), "lvl");
    DrawFsLevelQuickButtons(m_fileBrowserDir, m_fileBrowserPathInput,
                            sizeof(m_fileBrowserPathInput), m_gamePath);

    const float scale = EditorGuiScale();
    const float footerH = ImGui::GetFrameHeightWithSpacing() * 2.0f +
                          ImGui::GetStyle().ItemSpacing.y * 2.0f + 4.0f * scale;
    const float listH = ImGui::GetContentRegionAvail().y - footerH;
    if (ImGui::BeginChild("##fs_levels", ImVec2(0.0f, std::max(120.0f, listH)), true))
    {
        for (const BrowserDirEntry &entry : ListBrowserDirectory(m_fileBrowserDir, true))
        {
            DrawFsLevelEntryRow(entry, m_fileBrowserDir, m_fileBrowserPathInput,
                                sizeof(m_fileBrowserPathInput), m_selectedBrowserFile, chosenPath);
        }
    }
    ImGui::EndChild();
    ImGui::EndTabItem();
}

void EditorApp::DrawOpenLevelDialog()
{
    if (!m_openLevelDialog)
    {
        return;
    }

    const float scale = EditorGuiScale();
    const ImGuiViewport *viewport = ImGui::GetMainViewport();
    ImGui::SetNextWindowPos(ImVec2(viewport->Pos.x + viewport->Size.x * 0.5f,
                                   viewport->Pos.y + viewport->Size.y * 0.5f),
                            ImGuiCond_Appearing, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(680.0f * scale, 480.0f * scale), ImGuiCond_Appearing);

    bool open = true;
    std::string chosenPath;

    if (ImGui::Begin("Open Level", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        if (ImGui::BeginTabBar("##OpenLevelTabs"))
        {
            DrawOpenLevelModTab(chosenPath);
            DrawOpenLevelFsTab(chosenPath);
            ImGui::EndTabBar();
        }

        const bool hasSelection =
            m_openLevelTab == 0
                ? (m_selectedCatalogMap >= 0 && size_t(m_selectedCatalogMap) < m_mapCatalog.size())
                : !m_selectedBrowserFile.empty();
        ImGui::Spacing();
        ImGui::Checkbox("Multiplayer mode (Deathmatch)", &m_multiplayerMode);
        const float btnH = std::max(28.0f * scale, ImGui::GetFrameHeight());
        ImGui::BeginDisabled(!hasSelection);
        if (ImGui::Button("Open", ImVec2(EditorGuiFitButtonWidth("Open", 110.0f), btnH)))
        {
            chosenPath = m_openLevelTab == 0
                             ? m_mapCatalog[size_t(m_selectedCatalogMap)].path
                             : m_selectedBrowserFile;
        }
        ImGui::EndDisabled();
        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 110.0f), btnH)))
        {
            open = false;
        }
    }

    ImGui::End();

    if (!open || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        m_openLevelDialog = false;
        return;
    }

    if (!chosenPath.empty())
    {
        m_openLevelDialog = false;
        RequestSessionAction(PendingSessionAction::OpenScene, chosenPath);
    }
}

void EditorApp::DrawDetectedModsList(std::string &modToLoad)
{
    if (m_discoveredMods.empty())
    {
        return;
    }

    const float scale = EditorGuiScale();
    ImGui::TextUnformatted("Detected Mods:");
    if (ImGui::BeginChild("##detected_mods", ImVec2(0.0f, 88.0f * scale), true))
    {
        for (const std::string &modDir : m_discoveredMods)
        {
            const bool selected = (m_selectedModSubdir == modDir) ||
                                  (m_selectedModSubdir.empty() && modDir == m_modBrowserDir);
            const std::string label =
                std::filesystem::path(modDir).filename().string() + "  (" + modDir + ")";
            ImGui::PushID(modDir.c_str());
            if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick))
            {
                m_selectedModSubdir = modDir;
                SetBrowserDir(m_modBrowserDir, m_modBrowserPathInput,
                              sizeof(m_modBrowserPathInput), modDir);
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    modToLoad = modDir;
                }
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
    ImGui::Spacing();
}

void EditorApp::DrawModDirectoryList()
{
    const float scale = EditorGuiScale();
    const float footerH = ImGui::GetFrameHeightWithSpacing() * 2.0f +
                          ImGui::GetStyle().ItemSpacing.y * 2.0f + 4.0f * scale;
    const float listH = ImGui::GetContentRegionAvail().y - footerH;
    if (ImGui::BeginChild("##mod_dirs", ImVec2(0.0f, std::max(100.0f, listH)), true))
    {
        for (const BrowserDirEntry &entry : ListBrowserDirectory(m_modBrowserDir, false))
        {
            const bool selected = (m_selectedModSubdir == entry.fullPath);
            const std::string label = FormatEditorBrowserEntryLabel(entry.name, true);
            if (ImGui::Selectable(label.c_str(), selected, ImGuiSelectableFlags_AllowDoubleClick))
            {
                m_selectedModSubdir = entry.fullPath;
                if (ImGui::IsMouseDoubleClicked(0))
                {
                    SetBrowserDir(m_modBrowserDir, m_modBrowserPathInput,
                                  sizeof(m_modBrowserPathInput), entry.fullPath);
                }
            }
        }
    }
    ImGui::EndChild();
}

void EditorApp::DrawOpenModDialog()
{
    if (!m_openModDialog)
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
    std::string modToLoad;
    bool unloadRequested = false;

    if (ImGui::Begin("Open Mod / Game Directory", &open,
                     ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings))
    {
        ImGui::TextWrapped("Active Mod: %s", m_gamePath.empty() ? "(none)" : m_gamePath.c_str());
        ImGui::TextDisabled("Materials YAML: %s",
                            m_sessionPaths.materials.empty() ? "-" : m_sessionPaths.materials.c_str());
        ImGui::TextDisabled("Lights YAML:    %s",
                            m_sessionPaths.lights.empty() ? "-" : m_sessionPaths.lights.c_str());
        ImGui::Separator();

        DrawDetectedModsList(modToLoad);
        DrawDirectoryPathBar(m_modBrowserDir, m_modBrowserPathInput, sizeof(m_modBrowserPathInput),
                             "mod");
        DrawModDirectoryList();

        ImGui::Spacing();
        ImGui::Checkbox("Use mod folder for qray.materials.yaml and qray.lights.yaml",
                        &m_modUseOwnYaml);

        const std::string targetMod =
            !m_selectedModSubdir.empty() ? m_selectedModSubdir : m_modBrowserDir;
        std::error_code ec;
        const bool validDir = !targetMod.empty() && std::filesystem::is_directory(targetMod, ec);
        const float btnH = std::max(28.0f * scale, ImGui::GetFrameHeight());
        ImGui::BeginDisabled(!validDir);
        if (ImGui::Button("Load Mod", ImVec2(EditorGuiFitButtonWidth("Load Mod", 116.0f), btnH)))
        {
            modToLoad = targetMod;
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        ImGui::BeginDisabled(m_gamePath.empty());
        if (ImGui::Button("Unload Mod",
                          ImVec2(EditorGuiFitButtonWidth("Unload Mod", 116.0f), btnH)))
        {
            unloadRequested = true;
        }
        ImGui::EndDisabled();

        ImGui::SameLine();
        if (ImGui::Button("Cancel", ImVec2(EditorGuiFitButtonWidth("Cancel", 100.0f), btnH)))
        {
            open = false;
        }
    }

    ImGui::End();

    if (!open || ImGui::IsKeyPressed(ImGuiKey_Escape, false))
    {
        m_openModDialog = false;
        return;
    }

    if (unloadRequested)
    {
        m_openModDialog = false;
        RequestSessionAction(PendingSessionAction::UnloadMod);
        return;
    }

    if (!modToLoad.empty())
    {
        m_openModDialog = false;
        RequestSessionAction(PendingSessionAction::OpenMod, modToLoad, m_modUseOwnYaml);
    }
}

void EditorApp::DrawEmptySceneOverlay()
{
    if (m_hideEmptySceneChooser || m_openLevelDialog || m_openModDialog || m_sessionPrompt != 0)
    {
        return;
    }

    static constexpr const char *kButtons[] = {
        "Open Level...",
        "Open Mod / Game Directory...",
        "Exit",
    };
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    const char *modDirDesc =
        (adapter != nullptr && !adapter->modDirectoryDescription.empty())
            ? adapter->modDirectoryDescription.c_str()
            : "Mount a Quake game or mod folder (id1, hipnotic, rogue, custom mods).";
    const char *const descs[] = {
        "Browse maps inside the active mod or open a .bsp / .obj file from disk.",
        modDirDesc,
        "Close QuakeRay Editor.",
    };
    const std::string sub = m_gamePath.empty()
                                ? "No level or mod is currently loaded."
                                : ("Mod loaded (" +
                                   std::filesystem::path(m_gamePath).filename().string() +
                                   "), no level open.");
    const int32_t choice = EditorGuiDialogVertical("##EmptySceneChooser", "QuakeRay Editor",
                                                   sub.c_str(), kButtons, descs, 3);
    if (choice == 0)
    {
        OpenLevelBrowserDialog();
    }
    else if (choice == 1)
    {
        OpenModBrowserDialog();
    }
    else if (choice == 2)
    {
        RequestEditorExit();
    }
}

void EditorApp::DrawEditorOverlay(float deltaSeconds)
{
    (void)deltaSeconds;
    EditorGuiApplyStyle(float(m_clientWidth), float(m_clientHeight));
    DrawMainMenuBar();
    DrawOpenLevelDialog();
    DrawOpenModDialog();

    if (!m_sceneLoaded)
    {
        m_panelVisible = false;
        DrawEmptySceneOverlay();
        return;
    }

    if (m_choosingMode)
    {
        m_panelVisible = false;
        DrawModeChooser();
        return;
    }

    if (m_showPanel)
    {
        if (m_editorMode == EditorMode::Material)
        {
            DrawMaterialEditorPanel();
        }
        else if (m_editorMode == EditorMode::Light)
        {
            DrawLightEditorPanel();
        }
        else if (m_editorMode == EditorMode::Physics)
        {
            DrawPhysicsEditorPanel();
        }
        else if (m_editorMode == EditorMode::Decorations)
        {
            DrawDecorationsEditorPanel();
        }
        else if (m_editorMode == EditorMode::Overlays)
        {
            DrawOverlaysEditorPanel();
        }
        else
        {
            DrawEffectsEditorPanel();
        }
    }
    else
    {
        m_panelVisible = false;
    }

    DrawTextureBrowser();
    DrawAiTextureGeneratorDialog();
    DrawDecorationBrowseDialog();
}

void EditorApp::DrawModeChooser()
{
    EditorGuiBackdrop(float(m_clientWidth), float(m_clientHeight), 0.52f);
    static constexpr const char *kButtons[] = {
        "Material Editor",  "Light Editor", "Effects & VFX", "Physics Editor",
        "Models Editor",    "Decals & Overlays", "Exit",
    };
    static constexpr const char *kDescs[] = {
        "Edit texture overrides, PBR parameters, is_light emission and DTAL system cvars.",
        "Inspect entity lights, place custom spotlights/lights and adjust sky & sun.",
        "Author 3D heat haze volumes, sprite/GPU particle emitters, vector fields, burst presets, and post-processing.",
        "Author bounded dismemberment cut planes and preview ragdoll piece separation.",
        "Place custom 3D models & props, animate natively, and link lights (qray.models.yaml).",
        "Filter and hide/delete individual decals, signage, fake shadows/flares, adjust blending, or place new decals.",
        "Quit QuakeRay Editor (prompts if there are unsaved session changes).",
    };
    const int32_t choice = EditorGuiDialogVertical(
        "##ModeChooser", "QuakeRay Editor", "Choose the editor to run on this level (Esc hides window).",
        kButtons, kDescs, 7);
    if (choice == 0)
    {
        StartEditorMode(EditorMode::Material);
    }
    else if (choice == 1)
    {
        StartEditorMode(EditorMode::Light);
    }
    else if (choice == 2)
    {
        StartEditorMode(EditorMode::Effects);
    }
    else if (choice == 3)
    {
        StartEditorMode(EditorMode::Physics);
    }
    else if (choice == 4)
    {
        StartEditorMode(EditorMode::Decorations);
    }
    else if (choice == 5)
    {
        StartEditorMode(EditorMode::Overlays);
    }
    else if (choice == 6)
    {
        RequestEditorExit();
    }
}

void EditorApp::DrawPanelActionBar(bool isLightEditor)
{
    (void)isLightEditor;
    if (!m_levelTouched && LevelFingerprint() != m_levelFingerprint)
    {
        m_levelTouched = true;
        m_sessionDirty = true;
    }
    if (!m_modelsTouched && ModelsFingerprint() != m_modelsFingerprint)
    {
        m_modelsTouched = true;
        m_sessionDirty = true;
    }

    const float torchRowStartX = ImGui::GetCursorPosX();
    const float torchRowAvailW = EditorGuiRowAvailWidth();
    EditorGuiCheckbox("editor.torch_mode", &m_torchMode, { m_torchMode, true });
    const float camBtnSize = EditorGuiIconButtonSize();
    ImGui::SameLine(torchRowStartX + torchRowAvailW - camBtnSize);
    if (EditorGuiCameraButton(
            "##editor_screenshot",
            "Save clean 3D render screenshot without UI to screenshots/ folder (PNG)",
            m_instance != nullptr && m_sceneLoaded))
    {
        RequestInteractiveScreenshot();
    }

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float btnW = (ImGui::GetContentRegionAvail().x - spacing * 3.0f) * 0.25f;
    const bool dirty = HasUnsavedEditorChanges();

    ImGui::BeginDisabled(!dirty);
    if (ImGui::Button("Save", ImVec2(btnW, 0.0f)))
    {
        SaveSessionToDisk();
    }
    ImGui::SameLine();
    if (ImGui::Button("Cancel", ImVec2(btnW, 0.0f)))
    {
        CancelSessionChanges();
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    if (ImGui::Button("Modes", ImVec2(btnW, 0.0f)))
    {
        BackToChooser();
    }
    ImGui::SameLine();
    if (ImGui::Button("Exit", ImVec2(btnW, 0.0f)))
    {
        RequestEditorExit();
    }
    const float pad = 2.0f * EditorGuiScale();
    ImGui::Dummy(ImVec2(0.0f, pad));
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, pad));
}

namespace
{

const EditorSurface *FindAnimatedSurfaceForMaterial(const EditorScene &scene,
                                                    const std::string &matName)
{
    for (const EditorSurface &surface : scene.surfaces)
    {
        if (surface.animationFrames.size() <= 1)
        {
            continue;
        }

        for (int32_t texIdx : surface.animationFrames)
        {
            if (texIdx >= 0 && size_t(texIdx) < scene.textures.size() &&
                EqualsIgnoreCase(scene.textures[size_t(texIdx)].name, matName.c_str()))
            {
                return &surface;
            }
        }
    }

    return nullptr;
}

template <typename Block>
void InitBrushBlockStorage(Block &blk, const EditorTexture *previewTex)
{
    const uint32_t w = (previewTex != nullptr && previewTex->width > 0) ? previewTex->width : 64;
    const uint32_t h = (previewTex != nullptr && previewTex->height > 0) ? previewTex->height : 64;
    blk.brushWidth = w;
    blk.brushHeight = h;
    blk.brushMask.assign(size_t(w) * size_t(h), 0);
}

void AppendLumaBlock(EditorMaterialParams &params, MaskBlockKind kind, int32_t &selectedBlock,
                     const EditorTexture *previewTex = nullptr)
{
    EditorEmissiveBlock blk;
    blk.color[0] = 1.0f;
    blk.color[1] = 0.0f;
    blk.color[2] = 0.0f;
    blk.threshold = params.lumaThreshold > 0.0f ? params.lumaThreshold : 0.02f;
    blk.feather = params.lumaFeather;
    blk.factor = params.emissiveFactor;
    blk.blend = params.lumaBlend;

    if (kind == MaskBlockKind::Polygon)
    {
        blk.polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
    }
    else if (kind == MaskBlockKind::Brush)
    {
        InitBrushBlockStorage(blk, previewTex);
    }

    params.emissiveBlocks.push_back(std::move(blk));
    params.emissiveEnabled = true;
    params.hasColorEmissive = true;
    selectedBlock = int32_t(params.emissiveBlocks.size()) - 1;
}

std::vector<int32_t> CollectAnimFrameMaterials(const EditorScene &scene,
                                               const EditorMaterialTable &materials,
                                               const EditorSurface &surface,
                                               int32_t selectedMaterial, int32_t &outFramePos)
{
    std::vector<int32_t> frameMats;
    frameMats.reserve(surface.animationFrames.size());
    outFramePos = 0;

    for (int32_t texIdx : surface.animationFrames)
    {
        if (texIdx < 0 || size_t(texIdx) >= scene.textures.size())
        {
            continue;
        }
        const int32_t mIdx = materials.IndexOf(scene.textures[size_t(texIdx)].name);
        if (mIdx >= 0)
        {
            if (mIdx == selectedMaterial)
            {
                outFramePos = int32_t(frameMats.size());
            }
            frameMats.push_back(mIdx);
        }
    }
    return frameMats;
}

bool DrawMaterialAnimFrameRow(const EditorScene &scene, EditorMaterialTable &materials,
                              int32_t &selectedMaterial)
{
    const std::string &matName = materials.NameAt(size_t(selectedMaterial));
    const EditorSurface *surface = FindAnimatedSurfaceForMaterial(scene, matName);
    if (surface == nullptr)
    {
        return false;
    }

    int32_t framePos = 0;
    const std::vector<int32_t> frameMats =
        CollectAnimFrameMaterials(scene, materials, *surface, selectedMaterial, framePos);
    if (frameMats.size() <= 1)
    {
        return false;
    }

    ImGui::TextDisabled("the frames of this texture: the one below is shown and edited");
    bool switched = false;

    if (EditorGuiSliderInt("material.anim_frame", &framePos, 0, int32_t(frameMats.size()) - 1,
                           { false, true }))
    {
        selectedMaterial = frameMats[size_t(framePos)];
        materials.BindSurfaceAlias(surface->textureName, selectedMaterial);
        switched = true;
    }

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Frames:");

    const ImGuiStyle &style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    const float rowLimitX = ImGui::GetCursorPosX() + EditorGuiRowAvailWidth();
    for (size_t i = 0; i < frameMats.size(); i++)
    {
        const std::string &fname = materials.NameAt(size_t(frameMats[i]));
        const std::string tag = fname.size() >= 2 ? fname.substr(0, 2) : fname;
        const float btnW = ImGui::CalcTextSize(tag.c_str()).x + style.FramePadding.x * 2.0f;
        const bool sameLine = (i == 0) || (ImGui::GetItemRectMax().x - ImGui::GetWindowPos().x + spacing + btnW <= rowLimitX);
        if (sameLine)
        {
            ImGui::SameLine();
        }
        const bool active = frameMats[i] == selectedMaterial;

        if (active)
        {
            ImGui::PushStyleColor(ImGuiCol_Button, ImVec4(0.24f, 0.45f, 0.70f, 1.0f));
        }

        if (ImGui::Button(tag.c_str(), ImVec2(btnW, 0.0f)))
        {
            selectedMaterial = frameMats[i];
            materials.BindSurfaceAlias(surface->textureName, selectedMaterial);
            switched = true;
        }

        if (active)
        {
            ImGui::PopStyleColor();
        }
    }
    ImGui::Spacing();

    return switched;
}

void DrawMaterialTextureInfoHeader(const EditorScene &scene, const EditorMaterialParams &params,
                                 const std::string &matName, int32_t selectedSurface,
                                 const std::function<int32_t(const std::string &)> &resolveTex)
{
    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.66f, 0.72f, 1.0f));
    ImGui::PushTextWrapPos(0.0f);

    if (selectedSurface >= 0 && size_t(selectedSurface) < scene.surfaces.size())
    {
        ImGui::Text("face: %s", scene.surfaces[size_t(selectedSurface)].textureName.c_str());
    }

    int32_t texIdx = resolveTex(params.baseTexture);

    if (texIdx < 0)
    {
        texIdx = resolveTex(matName);
    }

    if (texIdx >= 0 && size_t(texIdx) < scene.textures.size())
    {
        const EditorTexture &tex = scene.textures[size_t(texIdx)];
        ImGui::Text("material texture: %s -- %u x %u px", matName.c_str(), tex.width, tex.height);
    }
    else
    {
        ImGui::Text("material texture: %s", matName.c_str());
    }

    const auto slotStr = [](const std::string &s) { return s.empty() ? "-" : s.c_str(); };
    ImGui::Text("maps: base %s | normals %s | height %s | emissive %s | overlay %s | gloss %s | sss %s",
                slotStr(params.baseTexture), slotStr(params.normalTexture),
                slotStr(params.heightTexture), slotStr(params.emissiveTexture),
                slotStr(params.overlayTexture), slotStr(params.glossTexture),
                slotStr(params.textureSss));
    ImGui::Text("uv: scale %.2f x %.2f  offset %.2f, %.2f", double(params.textureScaleU),
                double(params.textureScaleV), double(params.textureOffsetU),
                double(params.textureOffsetV));

    ImGui::PopTextWrapPos();
    ImGui::PopStyleColor();
    ImGui::Spacing();
}

bool DrawMaterialLumaToggleSection(EditorMaterialParams &params, const EditorMaterialParams &base,
                                   int32_t &selectedBlock)
{
    EditorGuiSectionHeader("Emissive", "Emissive texture, blend controls, and mask blocks.");
    const bool hasTexEmis = !params.emissiveTexture.empty();
    bool emisReset = false;
    bool edited = EditorGuiCheckbox(
        "material.emissive", &params.emissiveEnabled,
        { params.emissiveEnabled != base.emissiveEnabled ||
              params.hasColorEmissive != base.hasColorEmissive,
          true, nullptr, nullptr, &emisReset });

    if (emisReset)
    {
        params.emissiveEnabled = base.emissiveEnabled;
        params.hasColorEmissive = base.hasColorEmissive;
        params.emissiveBlocks = base.emissiveBlocks;
        selectedBlock = 0;
        edited = true;
    }

    if (!params.emissiveEnabled)
    {
        return edited;
    }

    const bool proceduralMaskActive =
        !hasTexEmis && params.hasColorEmissive && !params.emissiveBlocks.empty();
    if (!proceduralMaskActive)
    {
        bool efReset = false;
        edited |= EditorGuiSliderFloat(
            "material.emissive_factor", &params.emissiveFactor, 0.0f, 5.0f,
            { !AlmostEq(params.emissiveFactor, base.emissiveFactor), true, nullptr, "%.2f", &efReset });
        edited |= ResetIfClicked(params.emissiveFactor, base.emissiveFactor, &efReset);

        int32_t blIdx = params.lumaBlend < 0 ? 0 : std::min<int32_t>(params.lumaBlend + 1, 6);
        bool blReset = false;

        if (EditorGuiCombo("material.luma_blend", &blIdx, kLumaBlendLabels, 7,
                           { params.lumaBlend != base.lumaBlend, true, nullptr, nullptr, &blReset }))
        {
            params.lumaBlend = blIdx - 1;
            edited = true;
        }

        edited |= ResetIfClicked(params.lumaBlend, base.lumaBlend, &blReset);

        if (!hasTexEmis)
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.66f, 0.72f, 1.0f));
            ImGui::TextWrapped(
                "Full texture emissive. Add a color, mask, or brush below to restrict glow.");
            ImGui::PopStyleColor();
        }
    }

    return edited;
}

struct BlockPreviewTarget
{
    uint64_t handle = 0;
    const EditorTexture *tex = nullptr;
};

struct LumaClipboardState
{
    EditorEmissiveBlock &block;
    bool &valid;
};

struct GlossClipboardState
{
    EditorGlossBlock &block;
    bool &valid;
};

struct SssClipboardState
{
    EditorSssBlock &block;
    bool &valid;
};

BlockPreviewTarget MakeBlockPreviewTarget(const EditorScene &scene,
                                          const std::vector<QrMaterial> &materials,
                                          int32_t texIndex)
{
    const EditorTexture *previewTex =
        (texIndex >= 0 && size_t(texIndex) < scene.textures.size())
            ? &scene.textures[size_t(texIndex)]
            : nullptr;
    const uint64_t previewHandle =
        (previewTex != nullptr && size_t(texIndex) < materials.size() &&
         materials[size_t(texIndex)] != QR_NO_MATERIAL)
            ? uint64_t(materials[size_t(texIndex)])
            : 0;
    return BlockPreviewTarget{ previewHandle, previewTex };
}

bool TryReadOpaqueTexelRgb(const EditorTexture &tex, uint32_t x, uint32_t y,
                           bool requireNonBlack, float outColor[3])
{
    const size_t offset = (size_t(y) * tex.width + x) * 4;
    if (tex.rgba[offset + 3] == 0)
    {
        return false;
    }

    const uint8_t r = tex.rgba[offset + 0];
    const uint8_t g = tex.rgba[offset + 1];
    const uint8_t b = tex.rgba[offset + 2];
    if (requireNonBlack && r == 0 && g == 0 && b == 0)
    {
        return false;
    }

    outColor[0] = r / 255.0f;
    outColor[1] = g / 255.0f;
    outColor[2] = b / 255.0f;
    return true;
}

void SeedGlossBlockColor(const EditorTexture *previewTex, float outColor[3])
{
    outColor[0] = 0.7f;
    outColor[1] = 0.7f;
    outColor[2] = 0.7f;

    if (previewTex == nullptr || previewTex->width == 0 || previewTex->height == 0 ||
        previewTex->rgba.size() != size_t(previewTex->width) * size_t(previewTex->height) * 4)
    {
        return;
    }

    const uint32_t cx = previewTex->width / 2;
    const uint32_t cy = previewTex->height / 2;
    if (TryReadOpaqueTexelRgb(*previewTex, cx, cy, true, outColor))
    {
        return;
    }

    for (uint32_t y = 0; y < previewTex->height; y++)
    {
        for (uint32_t x = 0; x < previewTex->width; x++)
        {
            if (TryReadOpaqueTexelRgb(*previewTex, x, y, true, outColor))
            {
                return;
            }
        }
    }

    TryReadOpaqueTexelRgb(*previewTex, cx, cy, false, outColor);
}

void AppendGlossBlock(EditorMaterialParams &params, MaskBlockKind kind, int32_t &selectedBlock,
                      const EditorTexture *previewTex = nullptr)
{
    EditorGlossBlock blk;
    SeedGlossBlockColor(previewTex, blk.color);
    blk.threshold = params.glossThreshold > 0.02f ? params.glossThreshold : 0.25f;
    blk.feather = params.glossFeather;
    blk.roughness = params.roughnessOverride >= 0.0f
                        ? std::clamp(params.roughnessOverride, 0.0f, 1.0f)
                        : 0.08f;
    blk.metalness = params.metalnessFactor > 0.0f
                        ? std::clamp(params.metalnessFactor, 0.0f, 1.0f)
                        : 0.70f;

    if (kind == MaskBlockKind::Polygon)
    {
        blk.polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
    }
    else if (kind == MaskBlockKind::Brush)
    {
        InitBrushBlockStorage(blk, previewTex);
    }

    params.glossBlocks.push_back(std::move(blk));
    params.glossEnabled = true;
    params.hasColorGloss = true;
    selectedBlock = int32_t(params.glossBlocks.size()) - 1;
}

template <typename Block>
Block MakeFactorMaskBlock(MaskBlockKind kind, float defaultThreshold, float defaultFeather,
                          const EditorTexture *previewTex)
{
    Block blk;
    SeedGlossBlockColor(previewTex, blk.color);
    blk.threshold = defaultThreshold > 0.0f ? defaultThreshold : 0.02f;
    blk.feather = defaultFeather;
    blk.factor = 1.0f;

    if (kind == MaskBlockKind::Polygon)
    {
        blk.polyUv = { 0.25f, 0.25f, 0.75f, 0.25f, 0.75f, 0.75f, 0.25f, 0.75f };
    }
    else if (kind == MaskBlockKind::Brush)
    {
        InitBrushBlockStorage(blk, previewTex);
    }

    return blk;
}

void AppendSssBlock(EditorMaterialParams &params, MaskBlockKind kind, int32_t &selectedBlock,
                    const EditorTexture *previewTex = nullptr)
{
    EditorSssBlock blk =
        MakeFactorMaskBlock<EditorSssBlock>(kind, params.sssThreshold, params.sssFeather, previewTex);
    params.sssBlocks.push_back(std::move(blk));
    params.sssEnabled = true;
    selectedBlock = int32_t(params.sssBlocks.size()) - 1;
    if (params.sssStrength <= 0.0f)
    {
        params.sssStrength = 1.0f;
    }
}

bool DrawMaterialGlossSection(EditorMaterialParams &params, const EditorMaterialParams &base,
                              int32_t &selectedBlock, const EditorTexture *previewTex)
{
    (void)previewTex;
    EditorGuiSectionHeader("Gloss", "Roughness, metalness and procedural gloss mask blocks.");
    bool glossReset = false;
    bool edited = EditorGuiCheckbox(
        "material.gloss", &params.glossEnabled,
        { params.glossEnabled != base.glossEnabled || params.hasColorGloss != base.hasColorGloss,
          true, nullptr, nullptr, &glossReset });

    if (glossReset)
    {
        params.glossEnabled = base.glossEnabled;
        params.hasColorGloss = base.hasColorGloss;
        params.glossBlocks = base.glossBlocks;
        selectedBlock = 0;
        edited = true;
    }

    if (!params.glossEnabled)
    {
        return edited;
    }

    const bool hasTexGloss = !params.glossTexture.empty();
    const bool proceduralGlossActive = !hasTexGloss && params.hasColorGloss && !params.glossBlocks.empty();

    if (!proceduralGlossActive)
    {
        bool roughReset = false;
        float roughUi = params.roughnessOverride < 0.0f ? -0.02f : params.roughnessOverride;
        const char *roughFmt = roughUi < 0.0f ? "default" : "%.2f";
        EditorGuiRowOpts roughOpts{ !AlmostEq(params.roughnessOverride, base.roughnessOverride),
                                    true, nullptr, roughFmt, &roughReset };
        if (EditorGuiSliderFloat("material.roughness_override", &roughUi, -0.02f, 1.0f, roughOpts))
        {
            params.roughnessOverride = roughUi < 0.0f ? -1.0f : roughUi;
            edited = true;
        }
        edited |= ResetIfClicked(params.roughnessOverride, base.roughnessOverride, &roughReset);

        bool metalReset = false;
        edited |= EditorGuiSliderFloat(
            "material.metalness_factor", &params.metalnessFactor, 0.0f, 1.0f,
            { !AlmostEq(params.metalnessFactor, base.metalnessFactor), true, nullptr, "%.2f",
              &metalReset });
        edited |= ResetIfClicked(params.metalnessFactor, base.metalnessFactor, &metalReset);
    }

    bool mnReset = false;
    edited |= EditorGuiCheckbox(
        "material.metalness_from_normal_alpha", &params.metalnessFromNormalAlpha,
        { params.metalnessFromNormalAlpha != base.metalnessFromNormalAlpha, true, nullptr, nullptr,
          &mnReset });
    edited |= ResetIfClicked(params.metalnessFromNormalAlpha, base.metalnessFromNormalAlpha,
                             &mnReset);

    return edited;
}

bool IsSssLockedByMaterial(const EditorMaterialParams &params)
{
    return params.type == EditorMaterialType::Glass ||
           params.type == EditorMaterialType::Water || params.mirror;
}

bool DrawUnitScalarRow(const char *fieldId, float &value, float baseValue, bool enabled,
                       const char *fmt, float maxVal = 1.0f)
{
    bool reset = false;
    bool edited = EditorGuiSliderFloat(
        fieldId, &value, 0.0f, maxVal,
        { !AlmostEq(value, baseValue), enabled, nullptr, fmt, &reset });
    edited |= ResetIfClicked(value, baseValue, &reset);
    return edited;
}

bool DrawMaterialSssSection(EditorMaterialParams &params, const EditorMaterialParams &base)
{
    EditorGuiSectionHeader(
        "Subsurface", "Subsurface scattering tint, radius, strength, and procedural mask blocks.");
    const bool locked = IsSssLockedByMaterial(params);
    if (locked)
    {
        ImGui::TextDisabled("Disabled on glass, water, and mirror materials.");
    }

    const bool prevSss = params.sssEnabled;
    bool sssReset = false;
    bool edited = EditorGuiCheckbox(
        "material.sss", &params.sssEnabled,
        { params.sssEnabled != base.sssEnabled, !locked, nullptr, nullptr, &sssReset });
    if (sssReset)
    {
        params.sssEnabled = base.sssEnabled;
        params.sssStrength = base.sssStrength;
        params.sssBlocks = base.sssBlocks;
        edited = true;
    }
    if (!prevSss && params.sssEnabled && !locked && params.sssStrength <= 0.0f)
    {
        params.sssStrength = 1.0f;
        edited = true;
    }
    if (!params.sssEnabled || locked)
    {
        return edited;
    }

    edited |= DrawUnitScalarRow("material.sss_strength", params.sssStrength, base.sssStrength, true, "%.2f");
    edited |= DrawUnitScalarRow("material.sss_radius", params.sssRadius, base.sssRadius, true, "%.3f");

    bool colorReset = false;
    edited |= EditorGuiColorHex("material.sss_color", params.sssColor,
                                { !ColorEq(params.sssColor, base.sssColor), true, nullptr, nullptr,
                                  &colorReset });
    edited |= ResetVec3IfClicked(params.sssColor, base.sssColor, &colorReset);

    edited |= DrawUnitScalarRow("material.sss_threshold", params.sssThreshold, base.sssThreshold, true,
                                "%.3f");
    edited |= DrawUnitScalarRow("material.sss_feather", params.sssFeather, base.sssFeather, true, "%.1f",
                                float(kEditorMaskFeatherMax));
    return edited;
}

const char *MaskBlockHintText(MaskBlockKind kind)
{
    if (kind == MaskBlockKind::Brush)
    {
        return "the brush canvas below: LMB paints, RMB erases; Ctrl+wheel zooms";
    }
    if (kind == MaskBlockKind::Polygon)
    {
        return "the mask below: drag a point, an edge to slide it; "
               "Ctrl+click adds a point; right-click removes; Ctrl+wheel zooms";
    }
    return "the preview below: click a pixel to set the color; Ctrl+wheel zooms";
}

template <typename Block>
bool DrawMaskBlockSelector(const char *fieldId, std::vector<Block> &blocks,
                           int32_t &selectedBlock, MaskBlockKind &outKind)
{
    if (blocks.empty())
    {
        return false;
    }

    selectedBlock = std::clamp(selectedBlock, 0, int32_t(blocks.size()) - 1);
    outKind = MaskBlockKindOf(blocks[size_t(selectedBlock)]);

    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.62f, 0.66f, 0.72f, 1.0f));
    ImGui::TextWrapped("%s", MaskBlockHintText(outKind));
    ImGui::PopStyleColor();

    EditorGuiComboModel blkModel{
        int32_t(blocks.size()),
        [&blocks](int32_t idx) {
            static std::string buf;
            buf = FormatMaskBlockLabel(size_t(idx), blocks[size_t(idx)]);
            return buf.c_str();
        },
    };
    EditorGuiComboFiltered(fieldId, &selectedBlock, blkModel);
    return true;
}

bool DrawAddColorOrMaskButtons(bool canAdd, MaskBlockKind &outKind)
{
    const int32_t clicked = EditorGuiMaskAddButtons("##mask_add", canAdd);
    if (clicked == 0)
    {
        outKind = MaskBlockKind::Color;
        return true;
    }
    if (clicked == 1)
    {
        outKind = MaskBlockKind::Polygon;
        return true;
    }
    if (clicked == 2)
    {
        outKind = MaskBlockKind::Brush;
        return true;
    }
    return false;
}

template <typename DrawColorFn, typename DrawControlsFn>
struct MaskBlockPanelUi
{
    const char *selectorId;
    const char *actionId;
    const char *maskPickId;
    const char *brushId;
    bool isGlossOverlay;
    bool *hasColorFlag;
    DrawColorFn drawColor;
    DrawControlsFn drawControls;
};

template <typename Block, typename ClipboardState, typename DrawColorFn, typename DrawControlsFn>
bool DrawActiveMaskBlock(const MaskBlockPanelUi<DrawColorFn, DrawControlsFn> &ui,
                         std::vector<Block> &blocks, const std::vector<Block> &baseBlocks,
                         ClipboardState clipboard, const BlockPreviewTarget &preview,
                         int32_t &selectedBlock)
{
    MaskBlockKind kind = MaskBlockKind::Color;
    if (!DrawMaskBlockSelector(ui.selectorId, blocks, selectedBlock, kind))
    {
        return false;
    }

    const size_t blkIndex = size_t(selectedBlock);
    Block &block = blocks[blkIndex];
    const Block *baseBlock = blkIndex < baseBlocks.size() ? &baseBlocks[blkIndex] : nullptr;

    ImGui::PushID(selectedBlock);
    bool removeThis = false;
    bool edited = DrawMaskBlockHeader(ui.actionId, blkIndex, block, clipboard.block,
                                      clipboard.valid, removeThis);

    if (removeThis)
    {
        blocks.erase(blocks.begin() + ptrdiff_t(blkIndex));
        selectedBlock = std::min(selectedBlock, int32_t(blocks.size()) - 1);
        if (blocks.empty() && ui.hasColorFlag != nullptr)
        {
            *ui.hasColorFlag = false;
        }
        edited = true;
    }
    else
    {
        const std::vector<float> *overlay =
            ComputeOverlayMaskCached(block, preview.tex, ui.isGlossOverlay);
        if (kind == MaskBlockKind::Brush)
        {
            edited |= DrawBrushMaskPreview(ui.brushId, block, preview.handle, preview.tex, overlay);
        }
        else if (kind == MaskBlockKind::Polygon)
        {
            edited |= DrawUvPolygonMaskPreview(ui.maskPickId, block.polyUv, preview.handle,
                                               preview.tex, overlay);
        }
        else
        {
            edited |= ui.drawColor(block, baseBlock, preview.handle, preview.tex, overlay);
        }
        edited |= ui.drawControls(block, baseBlock);
    }

    ImGui::PopID();
    return edited;
}

bool DrawActiveLumaBlock(EditorMaterialParams &params, const EditorMaterialParams &base,
                         LumaClipboardState clipboard, const BlockPreviewTarget &preview,
                         int32_t &selectedBlock)
{
    const MaskBlockPanelUi ui{
        "material.luma_blocks",
        "##blkact",
        "##mask_pick",
        "##luma_brush",
        false,
        &params.hasColorEmissive,
        DrawLumaColorPreview,
        DrawLumaBlockToneControls,
    };
    return DrawActiveMaskBlock(ui, params.emissiveBlocks, base.emissiveBlocks, clipboard, preview,
                               selectedBlock);
}

bool DrawActiveGlossBlock(EditorMaterialParams &params, const EditorMaterialParams &base,
                          GlossClipboardState clipboard, const BlockPreviewTarget &preview,
                          int32_t &selectedBlock)
{
    const MaskBlockPanelUi ui{
        "material.gloss_blocks",
        "##glossact",
        "##gloss_mask_pick",
        "##gloss_brush",
        true,
        &params.hasColorGloss,
        DrawGlossColorPreview,
        DrawGlossBlockShadingControls,
    };
    return DrawActiveMaskBlock(ui, params.glossBlocks, base.glossBlocks, clipboard, preview,
                               selectedBlock);
}

bool DrawActiveSssBlock(EditorMaterialParams &params, const EditorMaterialParams &base,
                        SssClipboardState clipboard, const BlockPreviewTarget &preview,
                        int32_t &selectedBlock)
{
    const MaskBlockPanelUi ui{
        "material.sss_blocks",
        "##sssact",
        "##sss_mask_pick",
        "##sss_brush",
        false,
        static_cast<bool *>(nullptr),
        DrawSssColorPreview,
        DrawSssBlockControls,
    };
    return DrawActiveMaskBlock(ui, params.sssBlocks, base.sssBlocks, clipboard, preview,
                               selectedBlock);
}

int32_t FindDefaultPreviewModelIndex(const std::vector<EditorAssetCatalogEntry> &catalog,
                                     bool preferExternalAdapter)
{
    const EditorFormatAdapter *adapter = GetEditorFormatAdapter();
    if (preferExternalAdapter && adapter != nullptr &&
        adapter->findDefaultPreviewModelIndex != nullptr)
    {
        const int32_t idx = adapter->findDefaultPreviewModelIndex(catalog);
        if (idx >= 0)
        {
            return idx;
        }
    }

    for (size_t i = 0; i < catalog.size(); i++)
    {
        if (EqualsIgnoreCase(catalog[i].path, "progs/soldier.mdl"))
        {
            return int32_t(i);
        }
    }

    if (!preferExternalAdapter && adapter != nullptr &&
        adapter->findDefaultPreviewModelIndex != nullptr)
    {
        const int32_t idx = adapter->findDefaultPreviewModelIndex(catalog);
        if (idx >= 0)
        {
            return idx;
        }
    }

    return catalog.empty() ? -1 : 0;
}

std::string LowercaseCopy(const std::string &text)
{
    std::string out = text;
    for (char &c : out)
    {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

struct MaskBlockContext
{
    EditorMaterialParams base;
    BlockPreviewTarget preview;
};

template <typename ResolveTexFn>
MaskBlockContext BuildMaskBlockContext(const EditorMaterialTable &baseline, const EditorScene &scene,
                                       const std::vector<QrMaterial> &textureMaterials,
                                       const std::string &name, const EditorMaterialParams &params,
                                       ResolveTexFn resolveTex)
{
    const int32_t baseIdx = baseline.IndexOf(name);
    EditorMaterialParams base =
        baseIdx >= 0 ? baseline.At(size_t(baseIdx)) : EditorMaterialParams{};
    int32_t texIdx = resolveTex(params.baseTexture);
    if (texIdx < 0)
    {
        texIdx = resolveTex(name);
    }
    return MaskBlockContext{ std::move(base),
                             MakeBlockPreviewTarget(scene, textureMaterials, texIdx) };
}

template <typename DrawFn, typename AppendFn>
bool RunMaskBlockPanel(const char *pushId, bool canAdd, DrawFn drawActive, AppendFn appendBlock)
{
    if (pushId != nullptr)
    {
        ImGui::PushID(pushId);
    }
    bool edited = drawActive();
    MaskBlockKind addKind = MaskBlockKind::Color;
    ImGui::Spacing();
    if (DrawAddColorOrMaskButtons(canAdd, addKind))
    {
        appendBlock(addKind);
        edited = true;
    }
    if (pushId != nullptr)
    {
        ImGui::PopID();
    }
    return edited;
}

} // namespace

void EditorApp::DrawMaterialEditorLumaBlocks(const std::string &name, EditorMaterialParams &params,
                                             int32_t materialIndex)
{
    const MaskBlockContext ctx = BuildMaskBlockContext(
        m_baselineMaterials, m_scene, m_textureMaterials, name, params,
        [this](const std::string &n) { return ResolveMaterialTextureWithCatalogFallback(n); });
    const bool edited = RunMaskBlockPanel(
        nullptr, params.emissiveBlocks.size() < kEditorEmissiveBlockMax,
        [&] {
            return DrawActiveLumaBlock(
                params, ctx.base, LumaClipboardState{ m_lumaClipboard, m_lumaClipboardValid },
                ctx.preview, m_selectedLumaBlock);
        },
        [&](MaskBlockKind addKind) {
            AppendLumaBlock(params, addKind, m_selectedLumaBlock, ctx.preview.tex);
        });

    if (edited)
    {
        MarkMaterialEdited(materialIndex);
    }
}

void EditorApp::DrawMaterialEditorGlossBlocks(const std::string &name, EditorMaterialParams &params,
                                              int32_t materialIndex)
{
    const MaskBlockContext ctx = BuildMaskBlockContext(
        m_baselineMaterials, m_scene, m_textureMaterials, name, params,
        [this](const std::string &n) { return ResolveMaterialTextureWithCatalogFallback(n); });
    const bool edited = RunMaskBlockPanel(
        "gloss_blocks", params.glossBlocks.size() < kEditorGlossBlockMax,
        [&] {
            return DrawActiveGlossBlock(
                params, ctx.base, GlossClipboardState{ m_glossClipboard, m_glossClipboardValid },
                ctx.preview, m_selectedGlossBlock);
        },
        [&](MaskBlockKind addKind) {
            AppendGlossBlock(params, addKind, m_selectedGlossBlock, ctx.preview.tex);
        });

    if (edited)
    {
        MarkMaterialEdited(materialIndex);
    }
}

void EditorApp::DrawMaterialEditorSssBlocks(const std::string &name, EditorMaterialParams &params,
                                            int32_t materialIndex)
{
    const MaskBlockContext ctx = BuildMaskBlockContext(
        m_baselineMaterials, m_scene, m_textureMaterials, name, params,
        [this](const std::string &n) { return ResolveMaterialTextureWithCatalogFallback(n); });
    const bool edited = RunMaskBlockPanel(
        "sss_blocks", params.sssBlocks.size() < kEditorSssBlockMax,
        [&] {
            return DrawActiveSssBlock(
                params, ctx.base, SssClipboardState{ m_sssClipboard, m_sssClipboardValid },
                ctx.preview, m_selectedSssBlock);
        },
        [&](MaskBlockKind addKind) {
            AppendSssBlock(params, addKind, m_selectedSssBlock, ctx.preview.tex);
        });

    if (edited)
    {
        MarkMaterialEdited(materialIndex);
    }
}

static bool DrawMaterialClipboardActions(const std::string &matName, EditorMaterialParams &params,
                                         const EditorMaterialParams &base,
                                         EditorMaterialParams &clipboard, bool &hasClipboard)
{
    const bool canRemove = (params != base);
    const float startX = ImGui::GetCursorPosX();
    const float availW = EditorGuiRowAvailWidth();
    const float actionsW = EditorGuiBlockActionsWidth(canRemove);
    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const std::string fullText = "Material: " + matName;
    const float maxTextW = std::max(80.0f * EditorGuiScale(), availW - actionsW - spacing);
    const std::string shown = EditorGuiEllipsize(fullText.c_str(), maxTextW);

    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("%s", shown.c_str());
    if (shown != fullText && ImGui::IsItemHovered())
    {
        ImGui::SetTooltip("%s", fullText.c_str());
    }
    ImGui::SameLine(startX + availW - actionsW);
    const uint32_t actions = EditorGuiBlockActions("##matcp", true, hasClipboard, canRemove);

    if ((actions & kEditorGuiActionCopy) != 0)
    {
        clipboard = params;
        hasClipboard = true;
    }

    if ((actions & kEditorGuiActionPaste) != 0 && hasClipboard)
    {
        params = clipboard;
        return true;
    }

    if ((actions & kEditorGuiActionRemove) != 0)
    {
        params = base;
        return true;
    }

    return false;
}

static const EditorTexture *GetSceneTexturePtr(const EditorScene &scene, int32_t texIdx)
{
    if (texIdx < 0 || size_t(texIdx) >= scene.textures.size())
    {
        return nullptr;
    }
    return &scene.textures[size_t(texIdx)];
}

static bool UsesProceduralLuma(const EditorMaterialParams &params)
{
    return params.emissiveEnabled && params.emissiveTexture.empty();
}

static bool UsesProceduralGloss(const EditorMaterialParams &params)
{
    return params.glossEnabled && params.glossTexture.empty();
}

namespace
{

const char *ShaderStageBlendLabel(const EditorOverlayStage &stage)
{
    if (stage.isLightmap)
    {
        return "lightmap";
    }
    if (stage.isEnvironment)
    {
        return "env";
    }
    if (stage.additive)
    {
        return "add";
    }
    if (stage.filter)
    {
        return "filter";
    }
    if (stage.alphaBlend)
    {
        return "blend";
    }
    return "opaque";
}

const char *TcModTypeName(EditorTcModType type)
{
    switch (type)
    {
    case EditorTcModType::Scale:
        return "scale";
    case EditorTcModType::Scroll:
        return "scroll";
    case EditorTcModType::Rotate:
        return "rotate";
    case EditorTcModType::Stretch:
        return "stretch";
    case EditorTcModType::Turb:
        return "turb";
    }
    return "mod";
}

std::string StageDisplayName(const EditorOverlayStage &stage)
{
    if (stage.isLightmap)
    {
        return "$lightmap";
    }
    if (stage.isWhite)
    {
        return "$whiteimage";
    }
    if (stage.animationMaps.size() > 1u)
    {
        return "animMap (" + std::to_string(stage.animationMaps.size()) + "f)";
    }
    return StripEditorImageExtension(stage.map);
}

std::string FormatShaderStageSummary(size_t index, const EditorOverlayStage &stage, bool isBaseStage,
                                     const std::string &baseTextureOverride)
{
    std::string text = "[" + std::to_string(index) + "] ";
    if (isBaseStage)
    {
        text += "BASE ";
    }
    text += ShaderStageBlendLabel(stage);
    text += "  ";
    text += StageDisplayName(stage);
    if (isBaseStage && !baseTextureOverride.empty() && !stage.isLightmap && !stage.isWhite &&
        !stage.isEnvironment)
    {
        text += " -> ";
        text += StripEditorImageExtension(baseTextureOverride);
    }
    if (stage.rgbWave != EditorWaveType::None)
    {
        text += "  [wave]";
    }
    if (!stage.tcMods.empty())
    {
        text += "  [tcMod x" + std::to_string(stage.tcMods.size()) + "]";
    }
    return text;
}

void DrawShaderHeaderBadges(const EditorTexture &tex)
{
    std::string flags;
    flags += tex.isNonTracedOverlay ? "overlay-only" : "traced";
    if (tex.twoSided)
    {
        flags += " | two-sided";
    }
    if (tex.autoSprite)
    {
        flags += " | autoSprite";
    }
    else if (tex.autoSprite2)
    {
        flags += " | autoSprite2";
    }
    if (tex.deformWave != EditorWaveType::None)
    {
        flags += " | deformWave";
    }
    if (tex.isEmissiveShader)
    {
        flags += " | surfacelight " + std::to_string(int(tex.surfaceLightValue));
    }
    ImGui::TextDisabled("%s", flags.c_str());
}

std::string StagePreviewTextureRef(const EditorTexture &tex, int32_t selectedStage,
                                   int32_t &selectedAnimFrame,
                                   const std::string &baseTextureOverride)
{
    if (selectedStage < 0 || size_t(selectedStage) >= tex.shaderStages.size())
    {
        return !baseTextureOverride.empty() ? baseTextureOverride : tex.name;
    }
    const EditorOverlayStage &st = tex.shaderStages[size_t(selectedStage)];
    if (size_t(selectedStage) == tex.baseStageIndex && !baseTextureOverride.empty() &&
        !st.isLightmap && !st.isWhite && !st.isEnvironment)
    {
        return baseTextureOverride;
    }
    if (!st.animationMaps.empty())
    {
        selectedAnimFrame =
            std::clamp(selectedAnimFrame, 0, int32_t(st.animationMaps.size()) - 1);
        return st.animationMaps[size_t(selectedAnimFrame)];
    }
    return st.map;
}

bool BindSelectedStageToEmissive(const EditorTexture &tex, int32_t selectedStage,
                                 int32_t &selectedAnimFrame, EditorMaterialParams &params,
                                 bool allowBaseStage)
{
    if (selectedStage < 0 || size_t(selectedStage) >= tex.shaderStages.size())
    {
        return false;
    }
    const size_t idx = size_t(selectedStage);
    const EditorOverlayStage &st = tex.shaderStages[idx];
    if (st.isLightmap || st.isWhite || (!allowBaseStage && idx == tex.baseStageIndex))
    {
        return false;
    }
    const std::string ref = StripEditorImageExtension(
        StagePreviewTextureRef(tex, selectedStage, selectedAnimFrame, std::string()));
    if (ref.empty() || params.emissiveTexture == ref)
    {
        return false;
    }
    params.emissiveTexture = ref;
    params.emissiveEnabled = true;
    return true;
}

bool DrawShaderStageRows(const EditorTexture &tex, EditorMaterialParams &params,
                         int32_t &selectedStage, int32_t &selectedAnimFrame)
{
    bool edited = false;
    if (ImGui::Selectable("Composite (all stages)", selectedStage < 0))
    {
        selectedStage = -1;
        selectedAnimFrame = 0;
    }

    for (size_t i = 0; i < tex.shaderStages.size(); i++)
    {
        const EditorOverlayStage &stage = tex.shaderStages[i];
        ImGui::PushID(int(i));
        if (!stage.isLightmap && i < 32u)
        {
            bool enabled = ((params.disabledStagesMask >> i) & 1u) == 0u;
            if (ImGui::Checkbox("##st_en", &enabled))
            {
                if (enabled)
                {
                    params.disabledStagesMask &= ~(1u << i);
                }
                else
                {
                    params.disabledStagesMask |= (1u << i);
                }
                edited = true;
            }
            if (ImGui::IsItemHovered())
            {
                ImGui::SetTooltip("Enable or disable this shader stage in 3D.");
            }
            ImGui::SameLine();
        }
        const std::string label =
            FormatShaderStageSummary(i, stage, i == tex.baseStageIndex, params.baseTexture);
        if (ImGui::Selectable(label.c_str(), selectedStage == int32_t(i)))
        {
            selectedStage = int32_t(i);
            selectedAnimFrame = 0;
            if (params.luma)
            {
                edited |= BindSelectedStageToEmissive(tex, selectedStage, selectedAnimFrame,
                                                      params, false);
            }
        }
        ImGui::PopID();
    }
    return edited;
}

void DrawStageDetailsText(const EditorOverlayStage &st, int32_t &selectedAnimFrame)
{
    if (st.animationMaps.size() > 1u)
    {
        EditorGuiSliderInt("material.stage_frame", &selectedAnimFrame, 0,
                           int32_t(st.animationMaps.size()) - 1, { false, true });
    }

    std::string mods;
    for (size_t i = 0; i < st.tcMods.size(); i++)
    {
        if (i > 0u)
        {
            mods += ", ";
        }
        mods += TcModTypeName(st.tcMods[i].type);
    }

    ImGui::TextDisabled("blend: %s%s%s", ShaderStageBlendLabel(st),
                        mods.empty() ? "" : " | tcMod: ", mods.c_str());
}

bool DrawStageQuickWireButtons(const std::string &stageTexRef, EditorMaterialParams &params)
{
    const std::string cleanRef = StripEditorImageExtension(stageTexRef);
    if (cleanRef.empty())
    {
        return false;
    }

    bool edited = false;
    static constexpr const char *kStageBtns[] = { "-> base", "-> emissive", "-> overlay" };
    const int32_t clicked = EditorGuiButtonRow(kStageBtns, nullptr, 3);
    if (clicked == 0)
    {
        params.baseTexture = cleanRef;
        edited = true;
    }
    else if (clicked == 1)
    {
        params.emissiveTexture = cleanRef;
        params.emissiveEnabled = true;
        edited = true;
    }
    else if (clicked == 2)
    {
        params.overlayTexture = cleanRef;
        edited = true;
    }
    ImGui::Spacing();
    return edited;
}

void DrawSelectedShaderPreviewImage(uint64_t handle, const EditorTexture *previewTex)
{
    if (handle == 0 || previewTex == nullptr || previewTex->width == 0 ||
        previewTex->height == 0)
    {
        ImGui::TextDisabled("Stage preview unavailable.");
        return;
    }

    const float aspect = float(previewTex->width) / float(previewTex->height);
    const float kMaxSide = 160.0f * EditorGuiScale();
    const float w = aspect >= 1.0f ? kMaxSide : kMaxSide * aspect;
    const float h = aspect >= 1.0f ? (kMaxSide / aspect) : kMaxSide;
    ImGui::Image(ImTextureRef(ImTextureID(uintptr_t(handle))), ImVec2(w, h));
    ImGui::SameLine();
    ImGui::BeginGroup();
    ImGui::PushTextWrapPos(0.0f);
    ImGui::TextDisabled("%u x %u px\n%s", previewTex->width, previewTex->height,
                        previewTex->name.c_str());
    ImGui::PopTextWrapPos();
    ImGui::EndGroup();
}

bool MaybeBindSelectedStageOnLightEnable(bool wasLight, const EditorTexture *tex,
                                         int32_t selectedStage, int32_t &selectedAnimFrame,
                                         EditorMaterialParams &params)
{
    if (wasLight || !params.luma || selectedStage < 0 || tex == nullptr)
    {
        return false;
    }
    return BindSelectedStageToEmissive(*tex, selectedStage, selectedAnimFrame, params, true);
}

} // namespace

bool EditorApp::DrawMaterialEditorShaderStages(const std::string &matName,
                                               EditorMaterialParams &params)
{
    const int32_t texIdx = TextureIndexByName(matName);
    const EditorTexture *tex = GetSceneTexturePtr(m_scene, texIdx);
    if (tex == nullptr || tex->shaderStages.empty())
    {
        return false;
    }

    EditorGuiSectionHeader("Shader Stages",
                           "Inspect engine shader stages, preview frames and toggle layers.");
    DrawShaderHeaderBadges(*tex);
    bool edited =
        DrawShaderStageRows(*tex, params, m_selectedShaderStage, m_selectedStageAnimFrame);

    const std::string previewRef = StagePreviewTextureRef(*tex, m_selectedShaderStage,
                                                          m_selectedStageAnimFrame,
                                                          params.baseTexture);
    if (m_selectedShaderStage >= 0 && size_t(m_selectedShaderStage) < tex->shaderStages.size())
    {
        const EditorOverlayStage &st = tex->shaderStages[size_t(m_selectedShaderStage)];
        DrawStageDetailsText(st, m_selectedStageAnimFrame);
        if (!st.isLightmap && !st.isWhite)
        {
            edited |= DrawStageQuickWireButtons(previewRef, params);
        }
    }

    int32_t previewIdx = ResolveOrLoadTexture(StripEditorImageExtension(previewRef));
    if (previewIdx < 0)
    {
        previewIdx = ResolveOrLoadTexture(previewRef);
    }
    const BlockPreviewTarget preview =
        MakeBlockPreviewTarget(m_scene, m_textureMaterials, previewIdx);
    DrawSelectedShaderPreviewImage(preview.handle, preview.tex);
    return edited;
}

bool EditorApp::DrawMaterialOverlayCategoryShortcut(const std::string &matName,
                                                      const EditorTexture *matTex)
{
    if (matTex == nullptr || !matTex->isNonTracedOverlay)
    {
        return false;
    }
    ImGui::AlignTextToFramePadding();
    ImGui::TextDisabled("Overlay Category: %s",
                        EditorOverlayCategoryLabel(matTex->overlayCategory));
    ImGui::SameLine();
    if (!ImGui::SmallButton("Manage in Decals & Overlays"))
    {
        return false;
    }
    const size_t copyLen = std::min(matName.size(), sizeof(m_overlaySearch) - 1u);
    std::memcpy(m_overlaySearch, matName.data(), copyLen);
    m_overlaySearch[copyLen] = '\0';
    m_overlayCategoryFilter = -1;
    m_selectedOverlay = -1;
    m_selectedOverlays.clear();
    const size_t baseCount = m_runtime.BaseOverlaySurfaceCount();
    for (size_t i = 0; i < baseCount; i++)
    {
        if (m_scene.overlaySurfaces[i].shaderName == matName)
        {
            m_selectedOverlay = int32_t(i);
            m_selectedOverlays.push_back(int32_t(i));
            break;
        }
    }
    m_overlaysTab = 0;
    StartEditorMode(EditorMode::Overlays);
    return true;
}

void EditorApp::ResetMaterialInspectionIfChanged(int32_t materialIndex)
{
    if (materialIndex == m_lastInspectedMaterial)
    {
        return;
    }
    m_lastInspectedMaterial = materialIndex;
    m_selectedLumaBlock = 0;
    m_selectedGlossBlock = 0;
    m_selectedShaderStage = -1;
    m_selectedStageAnimFrame = 0;
    m_selectedSssBlock = 0;
}

void EditorApp::DrawMaterialEditorBody(int32_t materialIndex, bool showFaceHeader)
{
    if (materialIndex < 0 || size_t(materialIndex) >= m_materials.Count())
    {
        return;
    }

    ResetMaterialInspectionIfChanged(materialIndex);

    const std::string &matName = m_materials.NameAt(size_t(materialIndex));
    EditorMaterialParams &params = m_materials.At(size_t(materialIndex));
    const int32_t baseIdx = m_baselineMaterials.IndexOf(matName);
    EditorMaterialParams base;
    if (baseIdx >= 0)
    {
        base = m_baselineMaterials.At(size_t(baseIdx));
    }
    EditorMaterialParams baseModParams;
    const bool hasBaseModEntry = m_baseMaterialsDocument.ReadMaterial(matName, baseModParams);
    const bool inheritedFromBaseMod = IsMaterialFromBaseMod(matName);

    DrawMaterialTextureInfoHeader(
        m_scene, params, matName, showFaceHeader ? m_selectedSurface : -1,
        [this](const std::string &n) { return ResolveMaterialTextureWithCatalogFallback(n); });

    if (inheritedFromBaseMod)
    {
        ImGui::TextDisabled(
            "Inherited from base mod (id1) -- edit any field to override in this mod.");
    }

    bool edited = false;
    edited |= DrawMaterialClipboardActions(matName, params, base, m_materialClipboard,
                                           m_hasMaterialClipboard);
    edited |= DrawMaterialEnabledRow(params, base);
    edited |= DrawMaterialTexturesSection(
        [this, &matName](EditorTextureSlot slot) { OpenTextureBrowserForSlot(matName, slot); },
        [this, materialIndex](EditorTextureSlot slot) {
            OpenAiTextureGeneratorDialog(materialIndex, slot);
        },
        params, base, hasBaseModEntry ? &baseModParams : nullptr, inheritedFromBaseMod);
    edited |= DrawMaterialEditorShaderStages(matName, params);
    const EditorTexture *matTex = GetSceneTexturePtr(m_scene, TextureIndexByName(matName));
    if (DrawMaterialOverlayCategoryShortcut(matName, matTex))
    {
        return;
    }
    const bool isDerivedWater = IsMaterialDerivedWater(m_scene, m_materials, matName);
    bool needOverlayInvalidate = false;
    edited |= DrawMaterialSurfaceSection(params, base, isDerivedWater, matTex,
                                         needOverlayInvalidate);
    if (needOverlayInvalidate)
    {
        InvalidateMaterialOverlayCache(matName, params, matTex);
    }
    edited |= DrawMaterialParticleMediumSection(
        params, base, CountMaterialMediumVolumes(m_runtime.resolvedMediumVolumes, matName));
    const bool wasLight = params.luma;
    const bool autoEmissiveActive = m_settings.truelight > 0.0f && m_settings.emissiveNee &&
                                    EditorTextureHasAutoEmissiveSource(matTex, params);
    edited |= DrawMaterialLightSection(matName, params, base, m_settings.dtalMinArea,
                                       autoEmissiveActive);
    edited |= MaybeBindSelectedStageOnLightEnable(wasLight, matTex, m_selectedShaderStage,
                                                  m_selectedStageAnimFrame, params);
    edited |= DrawMaterialHeatHazeSection(params, base);
    if (showFaceHeader)
    {
        DrawSelectedModelLightAction(&matName);
    }
    edited |= DrawMaterialLumaToggleSection(params, base, m_selectedLumaBlock);

    if (edited)
    {
        MarkMaterialEdited(materialIndex);
    }

    if (UsesProceduralLuma(params))
    {
        DrawMaterialEditorLumaBlocks(matName, params, materialIndex);
    }

    DrawMaterialPbrSectionsTail(matName, params, base, materialIndex);
}

void EditorApp::DrawMaterialPbrSectionsTail(const std::string &matName,
                                            EditorMaterialParams &params,
                                            const EditorMaterialParams &base,
                                            int32_t materialIndex)
{
    const int32_t glossTexIdx = ResolveMaterialDiffuseTexture(matName, params);
    const EditorTexture *glossPreviewTex = GetSceneTexturePtr(m_scene, glossTexIdx);

    if (DrawMaterialGlossSection(params, base, m_selectedGlossBlock, glossPreviewTex))
    {
        MarkMaterialEdited(materialIndex);
    }

    if (UsesProceduralGloss(params))
    {
        DrawMaterialEditorGlossBlocks(matName, params, materialIndex);
    }

    if (DrawMaterialSssSection(params, base))
    {
        MarkMaterialEdited(materialIndex);
    }

    if (params.sssEnabled && !IsSssLockedByMaterial(params))
    {
        DrawMaterialEditorSssBlocks(matName, params, materialIndex);
    }
}

namespace
{

std::string PanelLowerAscii(std::string_view text)
{
    std::string out(text);
    for (char &c : out)
    {
        c = char(std::tolower(static_cast<unsigned char>(c)));
    }
    return out;
}

bool PanelContainsIgnoreCase(std::string_view haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }
    return PanelLowerAscii(haystack).find(PanelLowerAscii(needle)) != std::string::npos;
}

const char *const *ColorHueFilterItems()
{
    static constexpr const char *kItems[6] = {
        "Color: Any",
        "Neutral / White",
        "Warm (Red/Orange)",
        "Yellow / Green",
        "Cool (Cyan/Blue)",
        "Purple / Pink",
    };
    return kItems;
}

bool MaterialHasAnyDisabledSurface(const EditorScene &scene, const EditorSceneRuntime &runtime,
                                   const std::string &matName)
{
    for (size_t s = 0; s < scene.surfaces.size(); s++)
    {
        if (runtime.SurfaceHasAnyDisabledFace(s) && scene.surfaces[s].textureName == matName)
        {
            return true;
        }
    }
    return false;
}

bool MaterialIsEmissiveCandidate(const EditorScene &scene, const EditorMaterialParams &params,
                                 const EditorTexture *tex)
{
    (void)scene;
    return params.luma || params.emissiveFactor > 1.0e-4f || !params.emissiveTexture.empty() ||
           EditorTextureHasAutoEmissiveSource(tex, params);
}

EditorColorHueBucket MaterialFilterHue(const EditorMaterialParams &params)
{
    if (params.hasLightColor)
    {
        return ClassifyEditorColorHue(params.lightColor);
    }
    if (!params.emissiveBlocks.empty())
    {
        return ClassifyEditorColorHue(params.emissiveBlocks.front().color);
    }
    if (params.type == EditorMaterialType::Glass)
    {
        return ClassifyEditorColorHue(params.glassColor);
    }
    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    return ClassifyEditorColorHue(kWhite);
}

struct SelectedSurfaceRef
{
    std::string key;
    EditorSurfaceTargetGranularity granularity = EditorSurfaceTargetGranularity::Island;
    int32_t islandIndex = -1;
    int32_t surfaceIndex = -1;
    int32_t faceIndex = -1;
};

std::vector<SelectedSurfaceRef> CollectSelectedSurfaceRefs(
    const EditorScene &scene, EditorSurfaceTargetGranularity granularity,
    const std::vector<int32_t> &islands,
    const std::vector<std::pair<int32_t, int32_t>> &faces, int32_t fallbackSurface,
    int32_t fallbackFace)
{
    std::vector<SelectedSurfaceRef> refs;
    if (granularity == EditorSurfaceTargetGranularity::Island && !islands.empty())
    {
        for (int32_t idx : islands)
        {
            if (idx >= 0 && size_t(idx) < scene.surfaceIslands.size())
            {
                const EditorSurfaceIsland &isl = scene.surfaceIslands[size_t(idx)];
                SelectedSurfaceRef r;
                r.key = isl.islandKey;
                r.granularity = EditorSurfaceTargetGranularity::Island;
                r.islandIndex = idx;
                r.surfaceIndex = int32_t(isl.surfaceIndex);
                r.faceIndex = isl.faceIndices.empty() ? -1 : int32_t(isl.faceIndices.front());
                refs.push_back(std::move(r));
            }
        }
        return refs;
    }

    auto appendFace = [&](int32_t s, int32_t f) {
        if (s >= 0 && size_t(s) < scene.surfaces.size() && f >= 0 &&
            size_t(f) < scene.surfaces[size_t(s)].faces.size())
        {
            SelectedSurfaceRef r;
            r.key = BuildEditorSurfaceFaceKey(scene, size_t(s), size_t(f));
            r.granularity = EditorSurfaceTargetGranularity::Face;
            r.surfaceIndex = s;
            r.faceIndex = f;
            if (size_t(s) < scene.surfaceFaceToIsland.size() &&
                size_t(f) < scene.surfaceFaceToIsland[size_t(s)].size())
            {
                r.islandIndex = scene.surfaceFaceToIsland[size_t(s)][size_t(f)];
            }
            refs.push_back(std::move(r));
        }
    };
    for (const auto &sf : faces)
    {
        appendFace(sf.first, sf.second);
    }
    if (refs.empty())
    {
        appendFace(fallbackSurface, fallbackFace);
    }
    return refs;
}

void EraseSurfaceOverrideByKey(EditorSurfaceLevelState &state, const std::string &key,
                               EditorSurfaceTargetGranularity gran)
{
    state.overrides.erase(
        std::remove_if(state.overrides.begin(), state.overrides.end(),
                       [&](const EditorSurfaceOverride &ov) {
                           return ov.key == key && ov.granularity == gran;
                       }),
        state.overrides.end());
}

std::string SharedGroupNameForSurfaceRefs(const EditorSurfaceLevelState &state,
                                          const std::vector<SelectedSurfaceRef> &refs)
{
    if (refs.empty())
    {
        return {};
    }
    auto findGrp = [&](const SelectedSurfaceRef &r) -> std::string {
        for (const EditorSurfaceOverride &ov : state.overrides)
        {
            if (ov.key == r.key && ov.granularity == r.granularity)
            {
                return ov.group;
            }
        }
        return {};
    };
    std::string first = findGrp(refs.front());
    for (size_t i = 1; i < refs.size(); i++)
    {
        if (findGrp(refs[i]) != first)
        {
            return {};
        }
    }
    return first;
}

struct SurfaceCardAggregate
{
    bool anyRenderEnabled = false;
    bool anyDtalEnabled = false;
    bool anyModified = false;
    EditorSurfaceGenerateMode generateMode = EditorSurfaceGenerateMode::Dtal;
    float dlightRadius = kEditorDefaultSurfaceDlightRadiusUnits;
};

float SurfaceRefDlightRadius(const EditorSceneRuntime &runtime, const SelectedSurfaceRef &r)
{
    if (r.granularity == EditorSurfaceTargetGranularity::Island && r.islandIndex >= 0 &&
        size_t(r.islandIndex) < runtime.scene.surfaceIslands.size())
    {
        const EditorSurfaceIsland &island = runtime.scene.surfaceIslands[size_t(r.islandIndex)];
        for (const uint32_t faceIdx : island.faceIndices)
        {
            if (runtime.IsFaceDlightEnabled(island.surfaceIndex, faceIdx))
            {
                return runtime.FaceDlightMergeRadius(island.surfaceIndex, faceIdx);
            }
        }
        if (!island.faceIndices.empty())
        {
            return runtime.FaceDlightMergeRadius(island.surfaceIndex, island.faceIndices.front());
        }
        return kEditorDefaultSurfaceDlightRadiusUnits;
    }
    return runtime.FaceDlightMergeRadius(size_t(r.surfaceIndex), size_t(r.faceIndex));
}

bool HasModifiedSurfaceOverride(const EditorSurfaceLevelState &state, const SelectedSurfaceRef &r)
{
    for (const EditorSurfaceOverride &ov : state.overrides)
    {
        if (ov.key == r.key && ov.granularity == r.granularity && !ov.IsIdentity())
        {
            return true;
        }
    }
    return false;
}

SurfaceCardAggregate AggregateSelectedSurfaceState(const EditorSceneRuntime &runtime,
                                                   const std::vector<SelectedSurfaceRef> &refs)
{
    SurfaceCardAggregate agg;
    bool anyDlight = false;
    bool anyDtal = false;
    bool hasDlightRadius = false;
    bool hasFallbackRadius = false;
    for (const SelectedSurfaceRef &r : refs)
    {
        const bool isIsland =
            r.granularity == EditorSurfaceTargetGranularity::Island && r.islandIndex >= 0;
        const bool rend =
            isIsland ? runtime.IsIslandRenderEnabled(size_t(r.islandIndex))
                     : runtime.IsFaceRenderEnabled(size_t(r.surfaceIndex), size_t(r.faceIndex));
        const bool dtal =
            isIsland ? runtime.IsIslandDtalEnabled(size_t(r.islandIndex))
                     : runtime.IsFaceDtalEnabled(size_t(r.surfaceIndex), size_t(r.faceIndex));
        const EditorSurfaceGenerateMode mode =
            isIsland ? runtime.IslandGenerateMode(size_t(r.islandIndex))
                     : runtime.FaceGenerateMode(size_t(r.surfaceIndex), size_t(r.faceIndex));
        const float radius = SurfaceRefDlightRadius(runtime, r);
        agg.anyRenderEnabled |= rend;
        agg.anyDtalEnabled |= dtal;
        if (mode == EditorSurfaceGenerateMode::Dlight)
        {
            anyDlight = true;
            if (!hasDlightRadius)
            {
                agg.dlightRadius = radius;
                hasDlightRadius = true;
            }
        }
        else if (mode == EditorSurfaceGenerateMode::Dtal)
        {
            anyDtal = true;
        }
        if (!hasFallbackRadius && !hasDlightRadius)
        {
            agg.dlightRadius = radius;
            hasFallbackRadius = true;
        }
        agg.anyModified |= HasModifiedSurfaceOverride(runtime.surfaceState, r);
    }
    agg.generateMode = anyDlight ? EditorSurfaceGenerateMode::Dlight
                                 : (anyDtal ? EditorSurfaceGenerateMode::Dtal
                                            : EditorSurfaceGenerateMode::None);
    return agg;
}

void MoveSurfaceRefsToGroup(EditorSurfaceLevelState &state, const std::string &groupName,
                            const std::vector<SelectedSurfaceRef> &refs, bool clearExplicitFlags)
{
    for (const SelectedSurfaceRef &r : refs)
    {
        EditorSurfaceOverride &ov =
            GetOrCreateEditorSurfaceOverride(state, r.key, r.granularity);
        ov.group = groupName;
        if (clearExplicitFlags && !groupName.empty())
        {
            ov.hasEnabled = false;
            ov.hasAllowDtal = false;
            ov.generateDlight = false;
            ov.hasDlightRadius = false;
        }
    }
    PruneIdentitySurfaceOverrides(state);
}

EditorSurfaceGroup MakeEditorSurfaceGroup(const std::string &name, bool enabled, bool allowDtal)
{
    EditorSurfaceGroup grp;
    grp.name = name;
    grp.enabled = enabled;
    grp.allowDtal = allowDtal;
    return grp;
}

std::string TrimSurfaceGroupInput(const char *raw)
{
    std::string name = raw != nullptr ? raw : "";
    while (!name.empty() && name.front() == ' ')
    {
        name.erase(name.begin());
    }
    while (!name.empty() && name.back() == ' ')
    {
        name.pop_back();
    }
    return name;
}

int32_t CreateOrFindSurfaceGroup(EditorSurfaceLevelState &state, const std::string &name)
{
    const int32_t existing = FindEditorSurfaceGroupIndex(state, name);
    if (existing >= 0)
    {
        return existing;
    }
    const bool isHiddenName = (PanelLowerAscii(name) == "hidden");
    state.groups.push_back(MakeEditorSurfaceGroup(name, !isHiddenName, !isHiddenName));
    return int32_t(state.groups.size()) - 1;
}

const EditorMaterialParams *ResolveGroupInheritedMaterial(const EditorScene &scene,
                                                          const EditorMaterialTable &materials,
                                                          const EditorSurfaceLevelState &state,
                                                          const std::string &groupName,
                                                          int32_t fallbackMaterialIdx)
{
    const std::string lowGrp = PanelLowerAscii(groupName);
    for (const EditorSurfaceOverride &ov : state.overrides)
    {
        if (PanelLowerAscii(ov.group) != lowGrp)
        {
            continue;
        }
        if (ov.granularity == EditorSurfaceTargetGranularity::Island)
        {
            for (const EditorSurfaceIsland &isl : scene.surfaceIslands)
            {
                if (isl.islandKey == ov.key && isl.surfaceIndex < scene.surfaces.size())
                {
                    return &materials.For(scene.surfaces[isl.surfaceIndex]);
                }
            }
        }
    }
    if (fallbackMaterialIdx >= 0 && size_t(fallbackMaterialIdx) < materials.Count())
    {
        return &materials.At(size_t(fallbackMaterialIdx));
    }
    return nullptr;
}

struct GroupFloatSliderRange
{
    float minVal = 0.0f;
    float maxVal = 1.0f;
    const char *fmt = "%.2f";
};

bool DrawTriStateOverrideCombo(const char *fieldId, bool &hasFlag, bool &valueFlag,
                               bool inheritedValue)
{
    int32_t sel = !hasFlag ? 0 : (valueFlag ? 1 : 2);
    const char *items[3] = {
        inheritedValue ? "Inherit (On)" : "Inherit (Off)",
        "Force On",
        "Force Off",
    };
    bool resetClicked = false;
    EditorGuiRowOpts opts;
    opts.changed = hasFlag;
    opts.resetClicked = &resetClicked;
    if (EditorGuiCombo(fieldId, &sel, items, 3, opts))
    {
        hasFlag = (sel != 0);
        valueFlag = (sel == 0) ? inheritedValue : (sel == 1);
        return true;
    }
    if (resetClicked)
    {
        hasFlag = false;
        valueFlag = inheritedValue;
        return true;
    }
    return false;
}

bool DrawGroupFloatSlider(const char *fieldId, bool &hasFlag, float &val, float inheritedVal,
                          const GroupFloatSliderRange &range)
{
    bool resetClicked = false;
    float ui = hasFlag ? val : inheritedVal;
    EditorGuiRowOpts opts;
    opts.changed = hasFlag;
    opts.format = range.fmt;
    opts.resetClicked = &resetClicked;
    if (EditorGuiSliderFloat(fieldId, &ui, range.minVal, range.maxVal, opts))
    {
        hasFlag = true;
        val = ui;
        return true;
    }
    if (resetClicked)
    {
        hasFlag = false;
        val = inheritedVal;
        return true;
    }
    return false;
}

bool DrawGroupColorHexRow(const char *fieldId, bool &hasFlag, float vec[3],
                          const float displayDefault[3])
{
    float ui[3] = {
        hasFlag ? vec[0] : displayDefault[0],
        hasFlag ? vec[1] : displayDefault[1],
        hasFlag ? vec[2] : displayDefault[2],
    };
    bool resetClicked = false;
    EditorGuiRowOpts opts;
    opts.changed = hasFlag;
    opts.resetClicked = &resetClicked;
    if (EditorGuiColorHex(fieldId, ui, opts))
    {
        hasFlag = true;
        std::copy_n(ui, 3, vec);
        return true;
    }
    if (resetClicked)
    {
        hasFlag = false;
        std::fill_n(vec, 3, 1.0f);
        return true;
    }
    return false;
}

bool DrawSurfaceGroupEmissiveOverrides(EditorSurfaceGroup &grp,
                                       const EditorMaterialParams &inherited,
                                       const EditorMaterialParams &resolved)
{
    bool edited = DrawTriStateOverrideCombo("surface.group_emissive", grp.hasEmissiveEnabled,
                                            grp.emissiveEnabled, inherited.emissiveEnabled);
    if (!resolved.emissiveEnabled)
    {
        return edited;
    }

    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    const float *displayCol = resolved.hasEmissiveTint
                                  ? resolved.emissiveTint
                                  : (inherited.hasLightColor ? inherited.lightColor : kWhite);
    edited |= DrawGroupColorHexRow("surface.group_emissive_color", grp.hasEmissiveColor,
                                   grp.emissiveColor, displayCol);
    edited |= DrawGroupFloatSlider("surface.group_emissive_factor", grp.hasEmissiveFactor,
                                   grp.emissiveFactor, inherited.emissiveFactor,
                                   { 0.0f, 20.0f, "%.2f" });
    return edited;
}

bool DrawSurfaceGroupLightAdvanced(EditorSurfaceGroup &grp,
                                   const EditorMaterialParams &inherited,
                                   const EditorMaterialParams &resolved)
{
    if (!ImGui::TreeNode("Advanced Light (Cone / Shafts)##grpAdvLight"))
    {
        return false;
    }
    bool edited = DrawGroupFloatSlider("surface.group_light_min_area", grp.hasLightMinArea,
                                       grp.lightMinArea, inherited.lightMinArea,
                                       { 0.0f, 2048.0f, "%.0f" });

    const float rawFocus = grp.hasLightFocus ? grp.lightFocus : inherited.lightFocus;
    bool focusReset = false;
    float focusUi = rawFocus < 0.0f ? (resolved.lightProjector ? 45.0f : 0.0f) : rawFocus;
    EditorGuiRowOpts focusOpts;
    focusOpts.changed = grp.hasLightFocus;
    focusOpts.format = rawFocus < 0.0f ? "auto (%.0f)" : "%.1f";
    focusOpts.resetClicked = &focusReset;
    if (EditorGuiSliderFloat("surface.group_light_focus", &focusUi, 0.0f, 90.0f, focusOpts))
    {
        grp.hasLightFocus = true;
        grp.lightFocus = focusUi;
        edited = true;
    }
    if (focusReset)
    {
        grp.hasLightFocus = false;
        grp.lightFocus = -1.0f;
        edited = true;
    }

    const float rawSoft = grp.hasLightFocusSoft ? grp.lightFocusSoft : inherited.lightFocusSoft;
    bool softReset = false;
    float softUi = rawSoft < 0.0f ? (resolved.lightProjector ? 45.0f : 0.1f * focusUi) : rawSoft;
    EditorGuiRowOpts softOpts;
    softOpts.changed = grp.hasLightFocusSoft;
    softOpts.format = rawSoft < 0.0f ? "auto (%.1f)" : "%.1f";
    softOpts.resetClicked = &softReset;
    if (EditorGuiSliderFloat("surface.group_light_focus_soft", &softUi, 0.0f, 90.0f, softOpts))
    {
        grp.hasLightFocusSoft = true;
        grp.lightFocusSoft = softUi;
        edited = true;
    }
    if (softReset)
    {
        grp.hasLightFocusSoft = false;
        grp.lightFocusSoft = -1.0f;
        edited = true;
    }

    edited |= DrawTriStateOverrideCombo("surface.group_light_projector", grp.hasLightProjector,
                                        grp.lightProjector, inherited.lightProjector);
    edited |= DrawTriStateOverrideCombo("surface.group_light_shafts", grp.hasLightShafts,
                                        grp.lightShafts, inherited.lightShafts);
    if (resolved.lightShafts)
    {
        edited |= DrawGroupFloatSlider("surface.group_light_shafts_power", grp.hasLightShaftsPower,
                                       grp.lightShaftsPower, inherited.lightShaftsPower,
                                       { 0.0f, 8.0f, "%.2f" });
        edited |= DrawGroupFloatSlider("surface.group_light_shafts_distance",
                                       grp.hasLightShaftsDistance, grp.lightShaftsDistance,
                                       inherited.lightShaftsDistance, { 0.0f, 64.0f, "%.1f m" });
        edited |= DrawGroupFloatSlider("surface.group_light_shafts_falloff",
                                       grp.hasLightShaftsFalloff, grp.lightShaftsFalloff,
                                       inherited.lightShaftsFalloff, { 0.1f, 6.0f, "%.2f" });
    }
    ImGui::TreePop();
    return edited;
}

bool DrawSurfaceGroupLightOverrides(EditorSurfaceGroup &grp,
                                    const EditorMaterialParams &inherited,
                                    const EditorMaterialParams &resolved,
                                    EditorLightColorMode &lightColorMode)
{
    const bool effectiveInheritedLuma =
        inherited.luma && (!grp.hasEmissiveEnabled || grp.emissiveEnabled);
    bool edited = DrawTriStateOverrideCombo("surface.group_is_light", grp.hasLuma, grp.luma,
                                            effectiveInheritedLuma);
    if (!resolved.luma)
    {
        return edited;
    }

    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    const float *displayCol = resolved.hasLightColor ? resolved.lightColor : kWhite;
    float uiCol[3] = { displayCol[0], displayCol[1], displayCol[2] };
    bool lcReset = false;
    EditorGuiRowOpts lcOpts;
    lcOpts.changed = grp.hasLightColor;
    lcOpts.resetClicked = &lcReset;
    if (EditorGuiLightColor("surface.group_light_color", uiCol, &lightColorMode, lcOpts))
    {
        grp.hasLightColor = true;
        std::copy_n(uiCol, 3, grp.lightColor);
        edited = true;
    }
    if (lcReset)
    {
        grp.hasLightColor = false;
        std::fill_n(grp.lightColor, 3, 1.0f);
        edited = true;
    }

    edited |= DrawGroupFloatSlider("surface.group_light_brightness", grp.hasLightBrightness,
                                   grp.lightBrightness, inherited.lightBrightness,
                                   { 0.0f, 32.0f, "%.2f" });
    edited |= DrawSurfaceGroupLightAdvanced(grp, inherited, resolved);
    return edited;
}

bool DrawSurfaceGroupPbrOverrides(EditorSurfaceGroup &grp, const EditorMaterialParams &inherited,
                                  const EditorMaterialParams &resolved)
{
    if (!ImGui::TreeNode("Surface / PBR Overrides##grpPbr"))
    {
        return false;
    }
    static constexpr float kWhite[3] = { 1.0f, 1.0f, 1.0f };
    bool edited = DrawGroupColorHexRow("surface.group_base_tint", grp.hasBaseTint, grp.baseTint,
                                       kWhite);
    edited |= DrawGroupFloatSlider("surface.group_base_factor", grp.hasBaseFactor, grp.baseFactor,
                                   inherited.baseFactor, { 0.0f, 4.0f, "%.2f" });
    edited |= DrawTriStateOverrideCombo("surface.group_gloss", grp.hasGlossEnabled, grp.glossEnabled,
                                        inherited.glossEnabled);
    if (resolved.glossEnabled)
    {
        const float rawRough =
            grp.hasRoughnessOverride ? grp.roughnessOverride : inherited.roughnessOverride;
        bool roughReset = false;
        float roughUi = rawRough < 0.0f ? -0.02f : rawRough;
        EditorGuiRowOpts roughOpts;
        roughOpts.changed = grp.hasRoughnessOverride;
        roughOpts.format = roughUi < 0.0f ? "default" : "%.2f";
        roughOpts.resetClicked = &roughReset;
        if (EditorGuiSliderFloat("surface.group_roughness", &roughUi, -0.02f, 1.0f, roughOpts))
        {
            grp.hasRoughnessOverride = true;
            grp.roughnessOverride = roughUi < 0.0f ? -1.0f : roughUi;
            edited = true;
        }
        if (roughReset)
        {
            grp.hasRoughnessOverride = false;
            grp.roughnessOverride = -1.0f;
            edited = true;
        }
        edited |= DrawGroupFloatSlider("surface.group_metalness", grp.hasMetalnessFactor,
                                       grp.metalnessFactor, inherited.metalnessFactor,
                                       { 0.0f, 1.0f, "%.2f" });
    }
    ImGui::TreePop();
    return edited;
}

bool DrawSurfaceGroupOverridesEditor(EditorSurfaceGroup &grp,
                                     const EditorMaterialParams *inheritedBase,
                                     EditorLightColorMode &lightColorMode)
{
    const EditorMaterialParams defaultBase;
    const EditorMaterialParams &inherited =
        inheritedBase != nullptr ? *inheritedBase : defaultBase;
    const EditorMaterialParams resolved = ApplyEditorSurfaceGroupMaterialOverrides(inherited, grp);

    ImGui::PushID(grp.name.c_str());
    ImGui::TextDisabled(
        "Inherits global material; overridden settings take priority only for this group.");

    bool edited = false;
    edited |= EditorGuiCheckbox("surface.group_enabled", &grp.enabled);
    static constexpr const char *kGenerateAsItems[3] = { "DTAL", "DLIGHT", "None" };
    int32_t grpModeIdx = int32_t(grp.GenerateMode());
    if (EditorGuiCombo("surface.group_generate_as", &grpModeIdx, kGenerateAsItems, 3))
    {
        grp.SetGenerateMode(EditorSurfaceGenerateMode(std::clamp(grpModeIdx, 0, 2)));
        edited = true;
    }
    if (grp.GenerateMode() == EditorSurfaceGenerateMode::Dlight)
    {
        float grpRadius = std::max(0.0f, grp.dlightRadius);
        if (EditorGuiSliderFloat("surface.group_dlight_radius", &grpRadius, 0.0f, 1024.0f,
                                 { false, true, nullptr, "%.0f u" }))
        {
            grp.dlightRadius = std::max(0.0f, grpRadius);
            edited = true;
        }
    }
    edited |= DrawSurfaceGroupEmissiveOverrides(grp, inherited, resolved);
    edited |= DrawSurfaceGroupLightOverrides(grp, inherited, resolved, lightColorMode);
    edited |= DrawSurfaceGroupPbrOverrides(grp, inherited, resolved);

    ImGui::BeginDisabled(!grp.HasMaterialOverrides());
    if (ImGui::Button("Reset Group Overrides to Inherit"))
    {
        grp.ClearMaterialOverrides();
        edited = true;
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return edited;
}

bool DrawSurfaceCardGroupComboRow(EditorSurfaceLevelState &state,
                                  const std::vector<SelectedSurfaceRef> &refs,
                                  const std::string &curGroup, int32_t &selectedGroupIdx)
{
    std::vector<std::string> grpLabels = { "<None>" };
    int32_t grpSel = 0;
    for (size_t g = 0; g < state.groups.size(); g++)
    {
        grpLabels.push_back(state.groups[g].name);
        if (!curGroup.empty() && PanelLowerAscii(curGroup) == PanelLowerAscii(state.groups[g].name))
        {
            grpSel = int32_t(g) + 1;
        }
    }
    EditorGuiComboModel grpModel{
        int32_t(grpLabels.size()),
        [&grpLabels](int32_t i) { return grpLabels[size_t(i)].c_str(); },
    };
    if (!EditorGuiComboFiltered("surface.group", &grpSel, grpModel))
    {
        return false;
    }
    const std::string chosen =
        (grpSel > 0 && size_t(grpSel - 1) < state.groups.size())
            ? state.groups[size_t(grpSel - 1)].name
            : std::string();
    MoveSurfaceRefsToGroup(state, chosen, refs, true);
    if (grpSel > 0)
    {
        selectedGroupIdx = grpSel - 1;
    }
    return true;
}

bool HandleSurfaceCardQuickActionButton(EditorSurfaceLevelState &state,
                                        const std::vector<SelectedSurfaceRef> &refs,
                                        const SurfaceCardAggregate &agg, int32_t act,
                                        int32_t &selectedGroupIdx, bool &outFocusRequested)
{
    if (act == 0)
    {
        int32_t hidIdx = FindEditorSurfaceGroupIndex(state, "hidden");
        if (hidIdx < 0)
        {
            state.groups.push_back(MakeEditorSurfaceGroup("hidden", false, false));
            hidIdx = int32_t(state.groups.size()) - 1;
        }
        MoveSurfaceRefsToGroup(state, state.groups[size_t(hidIdx)].name, refs, true);
        selectedGroupIdx = hidIdx;
        return true;
    }
    if (act == 1 && agg.anyModified)
    {
        for (const SelectedSurfaceRef &r : refs)
        {
            EraseSurfaceOverrideByKey(state, r.key, r.granularity);
        }
        return true;
    }
    if (act == 2)
    {
        outFocusRequested = true;
    }
    return false;
}

bool DrawSurfaceCardGroupAndButtons(EditorSurfaceLevelState &state,
                                    const std::vector<SelectedSurfaceRef> &refs,
                                    const SurfaceCardAggregate &agg, char *newGroupBuf,
                                    size_t newGroupBufSize, int32_t &selectedGroupIdx,
                                    bool &outFocusRequested)
{
    const std::string curGroup = SharedGroupNameForSurfaceRefs(state, refs);
    bool edited = DrawSurfaceCardGroupComboRow(state, refs, curGroup, selectedGroupIdx);

    ImGui::SetNextItemWidth(std::max(100.0f * EditorGuiScale(),
                                     ImGui::GetContentRegionAvail().x - 115.0f * EditorGuiScale()));
    ImGui::InputTextWithHint("##QuickNewSurfGroup", "New group (e.g. green_lights)", newGroupBuf,
                             newGroupBufSize);
    ImGui::SameLine();
    const std::string trimmedNew = TrimSurfaceGroupInput(newGroupBuf);
    ImGui::BeginDisabled(trimmedNew.empty());
    if (ImGui::Button("Create & Add##SurfQuick"))
    {
        selectedGroupIdx = CreateOrFindSurfaceGroup(state, trimmedNew);
        MoveSurfaceRefsToGroup(state, state.groups[size_t(selectedGroupIdx)].name, refs, true);
        newGroupBuf[0] = '\0';
        edited = true;
    }
    ImGui::EndDisabled();

    const bool hasHiddenGroup = FindEditorSurfaceGroupIndex(state, "hidden") >= 0;
    const bool actEn[3] = { !hasHiddenGroup || PanelLowerAscii(curGroup) != "hidden", agg.anyModified,
                          true };
    const char *actLabels[3] = { "Move to 'hidden'", "Restore", "Focus (F)" };
    const int32_t act = EditorGuiButtonRow(actLabels, actEn, 3);
    edited |= HandleSurfaceCardQuickActionButton(state, refs, agg, act, selectedGroupIdx,
                                                 outFocusRequested);
    return edited;
}

void DrawSelectedSurfaceSelectionHeader(const EditorScene &scene,
                                        const std::vector<SelectedSurfaceRef> &refs,
                                        EditorSurfaceTargetGranularity granularity)
{
    if (refs.size() != 1u)
    {
        ImGui::TextDisabled("%zu surface %s selected", refs.size(),
                            granularity == EditorSurfaceTargetGranularity::Face
                                ? "faces"
                                : "islands");
        return;
    }
    const SelectedSurfaceRef &r = refs.front();
    const std::string texName =
        (r.surfaceIndex >= 0 && size_t(r.surfaceIndex) < scene.surfaces.size())
            ? scene.surfaces[size_t(r.surfaceIndex)].textureName
            : std::string();
    if (r.granularity == EditorSurfaceTargetGranularity::Island && r.islandIndex >= 0 &&
        size_t(r.islandIndex) < scene.surfaceIslands.size())
    {
        ImGui::TextDisabled("Island #%d | %s (%u tris)", r.islandIndex, texName.c_str(),
                            scene.surfaceIslands[size_t(r.islandIndex)].triangleCount);
        return;
    }
    ImGui::TextDisabled("Surface #%d Face #%d | %s", r.surfaceIndex, r.faceIndex, texName.c_str());
}

bool TryLookupSurfaceFaceIslandKey(const EditorScene &scene, const SelectedSurfaceRef &r,
                                   std::string &outKey)
{
    if (r.granularity != EditorSurfaceTargetGranularity::Face || r.surfaceIndex < 0 ||
        size_t(r.surfaceIndex) >= scene.surfaceFaceToIsland.size() || r.faceIndex < 0 ||
        size_t(r.faceIndex) >= scene.surfaceFaceToIsland[size_t(r.surfaceIndex)].size())
    {
        return false;
    }
    const int32_t islIdx =
        scene.surfaceFaceToIsland[size_t(r.surfaceIndex)][size_t(r.faceIndex)];
    if (islIdx < 0 || size_t(islIdx) >= scene.surfaceIslands.size())
    {
        return false;
    }
    outKey = scene.surfaceIslands[size_t(islIdx)].islandKey;
    return true;
}

std::string FindIslandOverrideGroupName(const EditorSurfaceLevelState &state,
                                        const std::string &islKey)
{
    for (const EditorSurfaceOverride &cand : state.overrides)
    {
        if (cand.granularity == EditorSurfaceTargetGranularity::Island &&
            cand.key == islKey && !cand.group.empty())
        {
            return cand.group;
        }
    }
    return {};
}

EditorSurfaceGenerateMode EffectiveGroupModeForSurfaceRef(const EditorScene &scene,
                                                           const EditorSurfaceLevelState &state,
                                                           const SelectedSurfaceRef &r,
                                                           const EditorSurfaceOverride &ov)
{
    std::string grpName = ov.group;
    std::string islKey;
    if (grpName.empty() && TryLookupSurfaceFaceIslandKey(scene, r, islKey))
    {
        grpName = FindIslandOverrideGroupName(state, islKey);
    }
    const int32_t grpIdx =
        grpName.empty() ? -1 : FindEditorSurfaceGroupIndex(state, grpName);
    if (grpIdx >= 0 && size_t(grpIdx) < state.groups.size())
    {
        return state.groups[size_t(grpIdx)].GenerateMode();
    }
    return EditorSurfaceGenerateMode::Dtal;
}

void ApplyGenerateModeToSurfaceOverride(const EditorScene &scene,
                                        const EditorSurfaceLevelState &state,
                                        const SelectedSurfaceRef &r,
                                        EditorSurfaceGenerateMode mode,
                                        EditorSurfaceOverride &ov)
{
    if (mode == EditorSurfaceGenerateMode::Dtal)
    {
        ov.generateDlight = false;
        ov.hasDlightRadius = false;
        const bool groupNeedsOverride =
            EffectiveGroupModeForSurfaceRef(scene, state, r, ov) != EditorSurfaceGenerateMode::Dtal;
        ov.hasAllowDtal = groupNeedsOverride;
        ov.allowDtal = true;
    }
    else if (mode == EditorSurfaceGenerateMode::Dlight)
    {
        ov.generateDlight = true;
        ov.hasAllowDtal = false;
        ov.allowDtal = true;
    }
    else
    {
        ov.generateDlight = false;
        ov.hasDlightRadius = false;
        ov.hasAllowDtal = true;
        ov.allowDtal = false;
    }
}

bool DrawSelectedSurfaceToggleCheckboxes(const EditorScene &scene,
                                         EditorSurfaceLevelState &state,
                                         const std::vector<SelectedSurfaceRef> &refs,
                                         const SurfaceCardAggregate &agg)
{
    bool edited = false;
    bool surfEnabled = agg.anyRenderEnabled;
    if (EditorGuiCheckbox("surface.instance_enabled", &surfEnabled))
    {
        for (const SelectedSurfaceRef &r : refs)
        {
            EditorSurfaceOverride &ov =
                GetOrCreateEditorSurfaceOverride(state, r.key, r.granularity);
            ov.hasEnabled = true;
            ov.enabled = surfEnabled;
        }
        edited = true;
    }

    static constexpr const char *kGenerateAsItems[3] = { "DTAL", "DLIGHT", "None" };
    int32_t genModeIdx = int32_t(agg.generateMode);
    if (EditorGuiCombo("surface.generate_as", &genModeIdx, kGenerateAsItems, 3))
    {
        const EditorSurfaceGenerateMode chosen =
            EditorSurfaceGenerateMode(std::clamp(genModeIdx, 0, 2));
        for (const SelectedSurfaceRef &r : refs)
        {
            EditorSurfaceOverride &ov =
                GetOrCreateEditorSurfaceOverride(state, r.key, r.granularity);
            ApplyGenerateModeToSurfaceOverride(scene, state, r, chosen, ov);
        }
        edited = true;
    }

    if (EditorSurfaceGenerateMode(std::clamp(genModeIdx, 0, 2)) ==
        EditorSurfaceGenerateMode::Dlight)
    {
        float dlightRadius = std::max(0.0f, agg.dlightRadius);
        if (EditorGuiSliderFloat("surface.dlight_radius", &dlightRadius, 0.0f, 1024.0f,
                                 { false, true, nullptr, "%.0f u" }))
        {
            const float clamped = std::max(0.0f, dlightRadius);
            for (const SelectedSurfaceRef &r : refs)
            {
                EditorSurfaceOverride &ov =
                    GetOrCreateEditorSurfaceOverride(state, r.key, r.granularity);
                ov.generateDlight = true;
                ov.hasDlightRadius = true;
                ov.dlightRadius = clamped;
            }
            edited = true;
        }
    }
    return edited;
}

bool DrawSelectedSurfaceCardSharedGroup(const EditorScene &scene,
                                        const EditorMaterialTable &materials,
                                        EditorSurfaceLevelState &state,
                                        const std::vector<SelectedSurfaceRef> &refs,
                                        EditorLightColorMode &colorMode)
{
    const std::string sharedGrpName = SharedGroupNameForSurfaceRefs(state, refs);
    const int32_t sharedGrpIdx = FindEditorSurfaceGroupIndex(state, sharedGrpName);
    if (sharedGrpIdx < 0 || size_t(sharedGrpIdx) >= state.groups.size())
    {
        return false;
    }
    EditorSurfaceGroup &grp = state.groups[size_t(sharedGrpIdx)];
    const EditorMaterialParams *inheritedBase =
        (!refs.empty() && refs.front().surfaceIndex >= 0 &&
         size_t(refs.front().surfaceIndex) < scene.surfaces.size())
            ? &materials.For(scene.surfaces[size_t(refs.front().surfaceIndex)])
            : nullptr;
    const std::string hdr = "Group Overrides: " + grp.name + "##CardGrpOvr";
    if (!ImGui::CollapsingHeader(hdr.c_str(), ImGuiTreeNodeFlags_DefaultOpen))
    {
        return false;
    }
    return DrawSurfaceGroupOverridesEditor(grp, inheritedBase, colorMode);
}

} // namespace

void EditorApp::DrawMaterialSelectedSurfaceCard()
{
    EditorGuiSectionHeader("Selected Level Surface(s)",
                           "Controls ONLY selected surfaces/islands (does not disable global material).");

    static constexpr const char *kGranItems[2] = { "Connected Island", "Single Polygon" };
    int32_t granIdx = int32_t(m_surfacePickGranularity);
    if (EditorGuiCombo("surface.pick_granularity", &granIdx, kGranItems, 2))
    {
        m_surfacePickGranularity = EditorSurfaceTargetGranularity(std::clamp(granIdx, 0, 1));
    }
    EditorGuiCheckbox("surface.show_disabled", &m_surfaceShowDisabled);

    const std::vector<SelectedSurfaceRef> refs =
        CollectSelectedSurfaceRefs(m_scene, m_surfacePickGranularity, m_selectedSurfaceIslands,
                                   m_selectedSurfaceFaces, m_selectedSurface, m_selectedFace);
    if (refs.empty())
    {
        ImGui::TextDisabled(
            "Click or drag a box in the viewport (H: toggle, Del: disable, Ctrl: multi-select).");
        return;
    }

    DrawSelectedSurfaceSelectionHeader(m_scene, refs, m_surfacePickGranularity);
    const SurfaceCardAggregate agg = AggregateSelectedSurfaceState(m_runtime, refs);
    bool edited = DrawSelectedSurfaceToggleCheckboxes(m_scene, m_runtime.surfaceState, refs, agg);

    bool focusReq = false;
    edited |= DrawSurfaceCardGroupAndButtons(m_runtime.surfaceState, refs, agg,
                                             m_newSurfaceGroupName, sizeof(m_newSurfaceGroupName),
                                             m_selectedSurfaceGroup, focusReq);
    edited |= DrawSelectedSurfaceCardSharedGroup(m_scene, m_materials, m_runtime.surfaceState, refs,
                                                 m_surfaceGroupLightColorMode);
    if (edited)
    {
        PruneIdentitySurfaceOverrides(m_runtime.surfaceState);
        MarkSurfacesEdited();
    }
    if (focusReq)
    {
        FocusSelectedSurface();
    }
    ImGui::Separator();
}

bool EditorApp::DrawMaterialFilterControlsBar()
{
    const float scale = EditorGuiScale();
    static constexpr const char *kMatStatus[4] = {
        "Status: All",
        "Enabled",
        "Disabled",
        "Has Disabled Surf",
    };
    const float halfW = std::max(90.0f * scale, ImGui::GetContentRegionAvail().x * 0.48f);
    ImGui::SetNextItemWidth(halfW);
    ImGui::Combo("##MatStatusFilter", &m_matStatusFilter, kMatStatus, 4);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##MatColorFilter", &m_matColorFilter, ColorHueFilterItems(), 6);
    ImGui::Checkbox("Emissive / DTAL", &m_matEmissiveOnly);
    ImGui::SameLine();
    ImGui::Checkbox("Modified Only", &m_matModifiedOnly);
    const bool anyMatFilter =
        m_matStatusFilter != 0 || m_matColorFilter != 0 || m_matEmissiveOnly || m_matModifiedOnly;
    if (anyMatFilter)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##MatFilters"))
        {
            m_matStatusFilter = 0;
            m_matColorFilter = 0;
            m_matEmissiveOnly = false;
            m_matModifiedOnly = false;
        }
    }
    return anyMatFilter;
}

bool EditorApp::MatchesMaterialStatusFilter(const std::string &matName,
                                            const EditorMaterialParams &mp) const
{
    if (m_matStatusFilter == 1 && !mp.enabled)
    {
        return false;
    }
    if (m_matStatusFilter == 2 && mp.enabled)
    {
        return false;
    }
    if (m_matStatusFilter == 3 && !MaterialHasAnyDisabledSurface(m_scene, m_runtime, matName))
    {
        return false;
    }
    const EditorTexture *tex = GetSceneTexturePtr(m_scene, TextureIndexByName(matName));
    if (m_matEmissiveOnly && !MaterialIsEmissiveCandidate(m_scene, mp, tex))
    {
        return false;
    }
    if (m_matModifiedOnly && std::find(m_touchedMaterials.begin(), m_touchedMaterials.end(),
                                     matName) == m_touchedMaterials.end())
    {
        return false;
    }
    return m_matColorFilter <= 0 ||
           MaterialFilterHue(mp) == EditorColorHueBucket(m_matColorFilter);
}

namespace
{

void DrawCheckerPreviewThumb(const EditorTexture *tex, QrMaterial handle, float maxSide,
                             ImU32 tintCol)
{
    ImDrawList *dl = ImGui::GetWindowDrawList();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    ImGui::Dummy(ImVec2(maxSide, maxSide));
    const ImVec2 p1(pos.x + maxSide, pos.y + maxSide);
    dl->AddRectFilled(pos, p1, IM_COL32(34, 38, 46, 255), 3.0f);
    const float cell = std::max(6.0f, std::round(maxSide / 12.0f));
    for (float y = 0.0f; y < maxSide; y += cell)
    {
        for (float x = 0.0f; x < maxSide; x += cell)
        {
            const int ix = int(std::floor(x / cell));
            const int iy = int(std::floor(y / cell));
            if (((ix + iy) & 1) != 0)
            {
                const ImVec2 c0(pos.x + x, pos.y + y);
                const ImVec2 c1(std::min(pos.x + x + cell, p1.x),
                                std::min(pos.y + y + cell, p1.y));
                dl->AddRectFilled(c0, c1, IM_COL32(50, 56, 66, 255));
            }
        }
    }
    if (handle != QR_NO_MATERIAL && tex != nullptr && tex->width > 0u && tex->height > 0u)
    {
        const float aspect = float(tex->width) / float(tex->height);
        const float drawW = aspect >= 1.0f ? maxSide : maxSide * aspect;
        const float drawH = aspect >= 1.0f ? (maxSide / aspect) : maxSide;
        const ImVec2 q0(pos.x + 0.5f * (maxSide - drawW), pos.y + 0.5f * (maxSide - drawH));
        dl->AddImage(ImTextureRef(ImTextureID(uintptr_t(handle))), q0,
                     ImVec2(q0.x + drawW, q0.y + drawH), ImVec2(0.0f, 0.0f), ImVec2(1.0f, 1.0f),
                     tintCol);
    }
    else
    {
        const char *na = "No preview";
        const ImVec2 ts = ImGui::CalcTextSize(na);
        dl->AddText(ImVec2(pos.x + 0.5f * (maxSide - ts.x), pos.y + 0.5f * (maxSide - ts.y)),
                    IM_COL32(150, 158, 170, 255), na);
    }
    dl->AddRect(pos, p1, IM_COL32(82, 92, 108, 255), 3.0f);
}

ImU32 MaterialPreviewTintColor(const EditorMaterialParams &params)
{
    const float bf = std::max(0.0f, params.baseFactor);
    const float r = std::clamp(bf * (params.hasBaseTint ? params.baseTint[0] : 1.0f), 0.0f, 1.0f);
    const float g = std::clamp(bf * (params.hasBaseTint ? params.baseTint[1] : 1.0f), 0.0f, 1.0f);
    const float b = std::clamp(bf * (params.hasBaseTint ? params.baseTint[2] : 1.0f), 0.0f, 1.0f);
    return ImGui::ColorConvertFloat4ToU32(ImVec4(r, g, b, 1.0f));
}

bool DrawMaterialSourceModeSwitcher(int32_t &mode, size_t levelCount, size_t extraCount)
{
    const float scale = EditorGuiScale();
    char lvlLabel[64] = {};
    char extLabel[64] = {};
    std::snprintf(lvlLabel, sizeof(lvlLabel), "Level (%zu)##MatSrcLevel", levelCount);
    std::snprintf(extLabel, sizeof(extLabel), "Extra / FX (%zu)##MatSrcExtra", extraCount);
    const float btnW = std::max(96.0f * scale,
                                0.5f * (ImGui::GetContentRegionAvail().x - ImGui::GetStyle().ItemSpacing.x));
    const ImVec4 activeCol = ImGui::GetStyleColorVec4(ImGuiCol_ButtonActive);
    const bool levelActive = (mode == 0);
    if (levelActive)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, activeCol);
    }
    if (ImGui::Button(lvlLabel, ImVec2(btnW, 0.0f)))
    {
        mode = 0;
    }
    if (levelActive)
    {
        ImGui::PopStyleColor();
    }
    ImGui::SameLine();
    const bool extraActive = (mode == 1);
    if (extraActive)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, activeCol);
    }
    if (ImGui::Button(extLabel, ImVec2(btnW, 0.0f)))
    {
        mode = 1;
    }
    if (extraActive)
    {
        ImGui::PopStyleColor();
    }
    ImGui::Spacing();
    return mode == 1;
}

} // namespace

std::vector<int32_t> EditorApp::CollectFilteredMaterialIndices(int32_t &outComboSel) const
{
    outComboSel = -1;
    std::vector<int32_t> filteredMats;
    filteredMats.reserve(m_materials.Count());
    const bool restrictToLevel = !m_levelMaterialNames.empty();
    for (size_t i = 0; i < m_materials.Count(); i++)
    {
        const std::string &name = m_materials.NameAt(i);
        if (restrictToLevel && m_levelMaterialNames.count(PanelLowerAscii(name)) == 0u)
        {
            continue;
        }
        if (!MatchesMaterialStatusFilter(name, m_materials.At(i)))
        {
            continue;
        }
        if (int32_t(i) == m_selectedMaterial)
        {
            outComboSel = int32_t(filteredMats.size());
        }
        filteredMats.push_back(int32_t(i));
    }
    return filteredMats;
}

void EditorApp::DrawMaterialLiveTexturePreviewCard(int32_t materialIndex,
                                                   const EditorExtraMaterialEntry *extraEntry)
{
    if (materialIndex < 0 || size_t(materialIndex) >= m_materials.Count())
    {
        return;
    }
    const std::string &matName = m_materials.NameAt(size_t(materialIndex));
    const EditorMaterialParams &params = m_materials.At(size_t(materialIndex));
    int32_t diffuseIdx = ResolveMaterialDiffuseTexture(matName, params);
    if (diffuseIdx < 0 && extraEntry != nullptr && !extraEntry->previewTexture.empty())
    {
        diffuseIdx = ResolveOrLoadTexture(extraEntry->previewTexture);
    }
    const EditorTexture *diffuseTex = GetSceneTexturePtr(m_scene, diffuseIdx);
    const QrMaterial diffuseHandle =
        (diffuseIdx >= 0 && size_t(diffuseIdx) < m_textureMaterials.size())
            ? m_textureMaterials[size_t(diffuseIdx)]
            : QR_NO_MATERIAL;

    const float scale = EditorGuiScale();
    DrawCheckerPreviewThumb(diffuseTex, diffuseHandle, 144.0f * scale,
                            MaterialPreviewTintColor(params));
    ImGui::SameLine();
    ImGui::BeginGroup();
    if (extraEntry != nullptr && !extraEntry->category.empty())
    {
        ImGui::Text("Category: %s", extraEntry->category.c_str());
    }
    if (diffuseTex != nullptr)
    {
        ImGui::Text("%u x %u px", diffuseTex->width, diffuseTex->height);
        ImGui::PushTextWrapPos(0.0f);
        ImGui::TextDisabled("%s", diffuseTex->name.c_str());
        ImGui::PopTextWrapPos();
    }
    else
    {
        ImGui::TextDisabled("Texture unresolved");
    }
    ImGui::BeginDisabled(diffuseIdx < 0);
    if (ImGui::Button("AI Upscale / Generate"))
    {
        OpenAiTextureGeneratorDialog(materialIndex, EditorTextureSlot::Base);
    }
    ImGui::EndDisabled();
    if (!params.emissiveTexture.empty())
    {
        const int32_t emisIdx = ResolveOrLoadTexture(params.emissiveTexture);
        const EditorTexture *emisTex = GetSceneTexturePtr(m_scene, emisIdx);
        const QrMaterial emisHandle =
            (emisIdx >= 0 && size_t(emisIdx) < m_textureMaterials.size())
                ? m_textureMaterials[size_t(emisIdx)]
                : QR_NO_MATERIAL;
        if (emisHandle != QR_NO_MATERIAL)
        {
            ImGui::TextDisabled("Emissive:");
            DrawCheckerPreviewThumb(emisTex, emisHandle, 64.0f * scale,
                                    IM_COL32(255, 255, 255, 255));
        }
    }
    ImGui::EndGroup();
    ImGui::Separator();
}

std::vector<int32_t> EditorApp::CollectFilteredExtraMaterials(int32_t &outComboSel) const
{
    outComboSel = -1;
    std::vector<int32_t> filtered;
    filtered.reserve(m_extraMaterialCatalog.size());
    const std::string activeCat = m_extraMaterialCategories[size_t(m_matExtraCategoryFilter)];
    const std::string activeCatLower = PanelLowerAscii(activeCat);
    for (size_t i = 0; i < m_extraMaterialCatalog.size(); ++i)
    {
        const EditorExtraMaterialEntry &e = m_extraMaterialCatalog[i];
        if (m_matExtraCategoryFilter > 0 && PanelLowerAscii(e.category) != activeCatLower)
        {
            continue;
        }
        if (m_matModifiedOnly)
        {
            const bool touched = std::find(m_touchedMaterials.begin(), m_touchedMaterials.end(),
                                           e.materialName) != m_touchedMaterials.end();
            if (!touched && !IsMaterialInActiveMod(e.materialName))
            {
                continue;
            }
        }
        if (int32_t(i) == m_selectedExtraMaterial)
        {
            outComboSel = int32_t(filtered.size());
        }
        filtered.push_back(int32_t(i));
    }
    return filtered;
}

std::string EditorApp::FormatExtraMaterialListLabel(const EditorExtraMaterialEntry &entry) const
{
    std::string label = entry.displayName + "  [" + entry.category + "]";
    if (IsMaterialInActiveMod(entry.materialName))
    {
        label += "  *";
    }
    else if (IsMaterialFromBaseMod(entry.materialName))
    {
        label += "  [base]";
    }
    const int32_t mIdx = m_materials.IndexOf(entry.materialName);
    if (mIdx >= 0 && !m_materials.At(size_t(mIdx)).enabled)
    {
        label += "  [off]";
    }
    return label;
}

void EditorApp::DrawExtraMaterialsTabSection()
{
    if (m_extraMaterialCatalog.empty())
    {
        ImGui::TextDisabled("No extra materials registered by active adapter.");
        return;
    }
    if (m_extraMaterialCategories.empty())
    {
        m_extraMaterialCategories.emplace_back("All");
    }
    m_matExtraCategoryFilter = std::clamp(m_matExtraCategoryFilter, 0,
                                          int32_t(m_extraMaterialCategories.size()) - 1);
    std::vector<const char *> catLabels;
    catLabels.reserve(m_extraMaterialCategories.size());
    for (const std::string &cat : m_extraMaterialCategories)
    {
        catLabels.push_back(cat.c_str());
    }
    const float scale = EditorGuiScale();
    ImGui::SetNextItemWidth(std::max(120.0f * scale, ImGui::GetContentRegionAvail().x * 0.5f));
    ImGui::Combo("##ExtraMatCatFilter", &m_matExtraCategoryFilter, catLabels.data(),
                 int32_t(catLabels.size()));
    ImGui::SameLine();
    ImGui::Checkbox("Modified Only##ExtraMatMod", &m_matModifiedOnly);
    const bool anyFilter = m_matExtraCategoryFilter != 0 || m_matModifiedOnly;
    if (anyFilter)
    {
        ImGui::SameLine();
        if (ImGui::SmallButton("Clear##ExtraMatFilters"))
        {
            m_matExtraCategoryFilter = 0;
            m_matModifiedOnly = false;
        }
    }

    int32_t comboSel = -1;
    const std::vector<int32_t> filtered = CollectFilteredExtraMaterials(comboSel);
    if (anyFilter)
    {
        ImGui::TextDisabled("Showing %zu of %zu extra materials", filtered.size(),
                            m_extraMaterialCatalog.size());
    }
    if (comboSel < 0 && !filtered.empty())
    {
        comboSel = 0;
        m_selectedExtraMaterial = filtered[0];
    }

    EditorGuiComboModel model{
        int32_t(filtered.size()),
        [this, &filtered](int32_t idx) {
            static std::string s_label;
            const EditorExtraMaterialEntry &e =
                m_extraMaterialCatalog[size_t(filtered[size_t(idx)])];
            s_label = FormatExtraMaterialListLabel(e);
            return s_label.c_str();
        },
        [this, &filtered](int32_t idx) {
            return m_extraMaterialCatalog[size_t(filtered[size_t(idx)])].materialName.c_str();
        },
    };
    if (EditorGuiComboFiltered("material.extra_selector", &comboSel, model, { false, true }) &&
        comboSel >= 0 && size_t(comboSel) < filtered.size())
    {
        m_selectedExtraMaterial = filtered[size_t(comboSel)];
    }
    if (m_selectedExtraMaterial < 0 ||
        size_t(m_selectedExtraMaterial) >= m_extraMaterialCatalog.size())
    {
        return;
    }
    const EditorExtraMaterialEntry &entry =
        m_extraMaterialCatalog[size_t(m_selectedExtraMaterial)];
    const int32_t matIdx = EnsureExtraMaterial(entry);
    DrawMaterialLiveTexturePreviewCard(matIdx, &entry);
    DrawMaterialEditorBody(matIdx, false);
}

void EditorApp::DrawMaterialEditorMaterialsTab()
{
    const size_t levelCount =
        !m_levelMaterialNames.empty() ? m_levelMaterialNames.size() : m_materials.Count();
    const size_t extraCount = m_extraMaterialCatalog.size();
    if (levelCount == 0 && extraCount == 0)
    {
        ImGui::TextDisabled("No scene materials loaded.");
        return;
    }
    if (levelCount == 0 && extraCount > 0)
    {
        m_matSourceMode = 1;
    }
    if (extraCount > 0 && DrawMaterialSourceModeSwitcher(m_matSourceMode, levelCount, extraCount))
    {
        DrawExtraMaterialsTabSection();
        return;
    }
    if (m_materials.Count() == 0)
    {
        ImGui::TextDisabled("No level materials loaded.");
        return;
    }

    if (m_selectedMaterial < 0 || size_t(m_selectedMaterial) >= m_materials.Count())
    {
        m_selectedMaterial = 0;
    }

    const bool anyMatFilter = DrawMaterialFilterControlsBar();
    int32_t comboSel = -1;
    const std::vector<int32_t> filteredMats = CollectFilteredMaterialIndices(comboSel);

    if (anyMatFilter)
    {
        ImGui::TextDisabled("Showing %zu of %zu materials", filteredMats.size(), levelCount);
    }

    EditorGuiComboModel matModel{
        int32_t(filteredMats.size()),
        [this, &filteredMats](int32_t idx) {
            static std::string s_label;
            const int32_t matIdx = filteredMats[size_t(idx)];
            s_label = FormatMaterialListLabel(m_materials.NameAt(size_t(matIdx)));
            return s_label.c_str();
        },
        [this, &filteredMats](int32_t idx) {
            return m_materials.NameAt(size_t(filteredMats[size_t(idx)])).c_str();
        },
    };
    if (EditorGuiComboFiltered("material.selector", &comboSel, matModel, { false, true }) &&
        comboSel >= 0 && size_t(comboSel) < filteredMats.size())
    {
        m_selectedMaterial = filteredMats[size_t(comboSel)];
    }

    if (DrawMaterialAnimFrameRow(m_scene, m_materials, m_selectedMaterial))
    {
        m_selectedLumaBlock = 0;
        m_selectedGlossBlock = 0;
        m_selectedSssBlock = 0;
        m_lastInspectedMaterial = m_selectedMaterial;
        m_materialsChanged = true;
    }

    DrawMaterialSelectedSurfaceCard();
    DrawMaterialEditorBody(m_selectedMaterial, true);
}

namespace
{

std::string FormatModelEntryComboLabel(const std::string &path, bool inActiveMod, bool inBaseMod)
{
    std::string label = path;
    if (inActiveMod)
    {
        label += "  *";
    }
    else if (inBaseMod)
    {
        label += "  [base]";
    }
    return label;
}

std::string FormatModelSkinComboLabel(const std::string &formattedSkinMaterialName)
{
    const size_t colon = formattedSkinMaterialName.rfind(":frame");
    return colon != std::string::npos ? formattedSkinMaterialName.substr(colon + 1)
                                      : formattedSkinMaterialName;
}

void DrawPreviewModelPoseControl(const EditorPreviewModel &model, int32_t &frameIndex,
                                 bool &animate, int32_t &subFrame, float &animTime)
{
    if (model.frames.empty())
    {
        return;
    }

    if (model.frames.size() > 1)
    {
        int32_t chosenFrame = std::clamp(frameIndex, 0, int32_t(model.frames.size()) - 1);
        EditorGuiComboModel poseModel{
            int32_t(model.frames.size()),
            [&model](int32_t idx) {
                static std::string s_poseLabel;
                const std::string &name = model.frames[size_t(idx)].name;
                s_poseLabel = name.empty() ? ("Frame " + std::to_string(idx)) : name;
                return s_poseLabel.c_str();
            },
        };
        if (EditorGuiComboFiltered("model_preview.pose", &chosenFrame, poseModel, { false, true }) &&
            chosenFrame != frameIndex)
        {
            frameIndex = chosenFrame;
            subFrame = 0;
            animTime = 0.0f;
        }
    }

    const size_t fIdx =
        std::clamp<size_t>(size_t(std::max(0, frameIndex)), 0, model.frames.size() - 1);
    const auto &groupPoses = model.frames[fIdx].groupPoses;
    if (groupPoses.size() > 1)
    {
        EditorGuiCheckbox("model_preview.animate", &animate, { false, true });
        int32_t clampedSub = std::clamp(subFrame, 0, int32_t(groupPoses.size()) - 1);
        if (EditorGuiSliderInt("model_preview.subframe", &clampedSub, 0,
                               int32_t(groupPoses.size()) - 1, { false, true }))
        {
            subFrame = clampedSub;
            animate = false;
        }
    }
}

int32_t FindLevelEntityIndexForLight(const std::vector<EditorLevelEntity> &entities,
                                     const std::string &lightEntityName, int32_t &outPartIdx)
{
    outPartIdx = 0;
    if (lightEntityName.empty())
    {
        return -1;
    }
    const std::string want = LowercaseCopy(lightEntityName);
    for (size_t i = 0u; i < entities.size(); ++i)
    {
        const EditorLevelEntity &ent = entities[i];
        for (size_t p = 0u; p < ent.parts.size(); ++p)
        {
            if (!ent.parts[p].linkedLightEntityName.empty() &&
                LowercaseCopy(ent.parts[p].linkedLightEntityName) == want)
            {
                outPartIdx = int32_t(p);
                return int32_t(i);
            }
        }
        if (!ent.linkedLightEntityName.empty() &&
            LowercaseCopy(ent.linkedLightEntityName) == want)
        {
            outPartIdx = 0;
            return int32_t(i);
        }
        if (!ent.name.empty() && LowercaseCopy(ent.name) == want)
        {
            outPartIdx = 0;
            return int32_t(i);
        }
    }
    return -1;
}

} // namespace

void EditorApp::DrawLevelEntityPreviewLayerControls()
{
    if (m_scene.levelEntities.empty())
    {
        return;
    }
    EditorGuiCheckbox("model_preview.show_dynamic_layer", &m_showDynamicLevelEntities,
                      { false, true });
    if (!m_showDynamicLevelEntities)
    {
        return;
    }
    if (ImGui::CollapsingHeader("3D Entity Categories"))
    {
        for (uint32_t c = 0u; c < uint32_t(EditorEntityCategory::Count); ++c)
        {
            const uint32_t bit = 1u << c;
            bool enabled = (m_levelEntityCategoryMask & bit) != 0u;
            const char *label = EditorEntityCategoryLabel(EditorEntityCategory(c));
            if (ImGui::Checkbox(label, &enabled))
            {
                if (enabled)
                {
                    m_levelEntityCategoryMask |= bit;
                }
                else
                {
                    m_levelEntityCategoryMask &= ~bit;
                }
            }
        }
    }
}

namespace
{

std::vector<int32_t> CollectFilteredLevelEntityIndices(
    const std::vector<EditorLevelEntity> &entities, int32_t categoryFilter)
{
    std::vector<int32_t> filtered;
    filtered.reserve(entities.size());
    for (size_t i = 0u; i < entities.size(); ++i)
    {
        if (categoryFilter >= 0 && int32_t(entities[i].category) != categoryFilter)
        {
            continue;
        }
        filtered.push_back(int32_t(i));
    }
    return filtered;
}

std::string FormatLevelEntityComboLabel(const EditorLevelEntity &ent)
{
    std::string label = ent.name.empty() ? ent.className : (ent.name + " [" + ent.className + "]");
    if (ent.isDynamic)
    {
        label += " *dyn";
    }
    if (ent.parts.size() > 1u)
    {
        label += " (" + std::to_string(ent.parts.size()) + " parts)";
    }
    return label;
}

std::string FormatLevelEntityPartLabel(const EditorLevelEntityPart &part)
{
    std::string label = part.name.empty() ? part.modelPath : (part.name + " (" + part.modelPath + ")");
    if (!part.bindJoint.empty())
    {
        label += " @" + part.bindJoint;
    }
    return label;
}

const char *LevelEntityMobilityLabel(const EditorLevelEntity &ent)
{
    if (ent.isDynamic)
    {
        return "Dynamic";
    }
    return ent.bakedIntoWorld ? "Baked Static" : "Static";
}

} // namespace

void EditorApp::DrawModelsTabLevelEntityPartSelector(const EditorLevelEntity &ent)
{
    if (ent.parts.size() <= 1u)
    {
        return;
    }
    int32_t chosenPart =
        std::clamp(m_selectedLevelEntityPart, 0, int32_t(ent.parts.size()) - 1);
    EditorGuiComboModel partModel{
        int32_t(ent.parts.size()),
        [&ent](int32_t idx) {
            static std::string s_partLabel;
            s_partLabel = FormatLevelEntityPartLabel(ent.parts[size_t(idx)]);
            return s_partLabel.c_str();
        },
    };
    if (EditorGuiComboFiltered("Part / Attachment", &chosenPart, partModel, { false, true }) &&
        chosenPart != m_selectedLevelEntityPart)
    {
        SelectLevelEntityPart(m_selectedLevelEntity, chosenPart);
    }
    EditorGuiCheckbox("model_preview.full_assembly", &m_previewFullAssembly, { false, true });
}

void EditorApp::DrawModelsTabLevelEntityBoundLightButton(const EditorLevelEntity &ent)
{
    const EditorLevelEntityPart *selPart =
        (m_selectedLevelEntityPart >= 0 && size_t(m_selectedLevelEntityPart) < ent.parts.size())
            ? &ent.parts[size_t(m_selectedLevelEntityPart)]
            : nullptr;
    const std::string boundLightName =
        (selPart != nullptr && !selPart->linkedLightEntityName.empty())
            ? selPart->linkedLightEntityName
            : ent.linkedLightEntityName;
    if (boundLightName.empty())
    {
        return;
    }
    ImGui::SameLine();
    if (!ImGui::Button("Edit Bound Light",
                       ImVec2(EditorGuiFitButtonWidth("Edit Bound Light"), 0.0f)))
    {
        return;
    }
    const int32_t lightIdx = FindBoundLightIndexForEntityName(boundLightName);
    if (lightIdx >= 0)
    {
        SelectLight(lightIdx, false);
        m_editorMode = EditorMode::Light;
        m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
    }
    else
    {
        Notify("Bound light '" + boundLightName + "' not found in map lights.");
    }
}

void EditorApp::DrawModelsTabLevelEntityInspector()
{
    if (m_scene.levelEntities.empty())
    {
        return;
    }

    EditorGuiSectionHeader(
        "Level Entities",
        "Inspect entities placed on this map, including swinging lamps and attachments.");
    DrawLevelEntityPreviewLayerControls();
    EditorGuiCheckbox("model_preview.level_entities_only", &m_modelsTabLevelEntitiesOnly,
                      { false, true });

    static constexpr const char *kCatFilterItems[6] = {
        "All Categories",
        "Light Fixtures",
        "Environment & Movers",
        "Moveable Props",
        "Items & Weapons",
        "Characters & Monsters",
    };
    int32_t catChoice = m_modelsEntityCategoryFilter + 1;
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::Combo("##LevelEntityCategoryFilter", &catChoice, kCatFilterItems, 6))
    {
        m_modelsEntityCategoryFilter = catChoice - 1;
    }

    const std::vector<int32_t> filtered =
        CollectFilteredLevelEntityIndices(m_scene.levelEntities, m_modelsEntityCategoryFilter);
    const auto matchIt = std::find(filtered.begin(), filtered.end(), m_selectedLevelEntity);
    int32_t comboSel =
        matchIt != filtered.end() ? int32_t(std::distance(filtered.begin(), matchIt)) : -1;
    EditorGuiComboModel entModel{
        int32_t(filtered.size()),
        [this, &filtered](int32_t pos) {
            static std::string s_entLabel;
            s_entLabel =
                FormatLevelEntityComboLabel(m_scene.levelEntities[size_t(filtered[size_t(pos)])]);
            return s_entLabel.c_str();
        },
        [this, &filtered](int32_t pos) {
            static std::string s_entFilter;
            const EditorLevelEntity &ent = m_scene.levelEntities[size_t(filtered[size_t(pos)])];
            s_entFilter = ent.name + " " + ent.className + " " + ent.linkedLightEntityName;
            return s_entFilter.c_str();
        },
    };
    if (EditorGuiComboFiltered("Level Entity", &comboSel, entModel, { false, true }) &&
        comboSel >= 0 && size_t(comboSel) < filtered.size())
    {
        SelectLevelEntityPart(filtered[size_t(comboSel)], 0);
    }

    if (m_selectedLevelEntity < 0 ||
        size_t(m_selectedLevelEntity) >= m_scene.levelEntities.size())
    {
        ImGui::Spacing();
        return;
    }

    const EditorLevelEntity &ent = m_scene.levelEntities[size_t(m_selectedLevelEntity)];
    ImGui::TextDisabled("%s | %s | %s", EditorEntityCategoryLabel(ent.category),
                        LevelEntityMobilityLabel(ent), ent.className.c_str());
    DrawModelsTabLevelEntityPartSelector(ent);
    if (ImGui::Button("Focus in 3D scene",
                      ImVec2(EditorGuiFitButtonWidth("Focus in 3D scene"), 0.0f)))
    {
        FocusCameraOnLevelEntity(m_selectedLevelEntity);
    }
    DrawModelsTabLevelEntityBoundLightButton(ent);
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
}

void EditorApp::DrawModelTabSkinSelector()
{
    const int32_t skinCount = ActivePreviewSkinCount();
    if (skinCount <= 1)
    {
        return;
    }

    int32_t chosenSkin = m_previewModelSkin;
    EditorGuiComboModel skinModel{
        skinCount,
        [this](int32_t idx) {
            static std::string s_skinLabel;
            const char *raw = ActivePreviewSkinName(idx);
            if (m_previewModel.hasMultiSections)
            {
                s_skinLabel = FormatModelEntryComboLabel(raw, IsPreviewPresetInActiveMod(idx),
                                                         IsPreviewPresetFromBaseMod(idx));
            }
            else
            {
                s_skinLabel = FormatModelSkinComboLabel(FormatMaterialListLabel(raw));
            }
            return s_skinLabel.c_str();
        },
    };
    if (EditorGuiComboFiltered("model_preview.skin", &chosenSkin, skinModel, { false, true }) &&
        chosenSkin != m_previewModelSkin)
    {
        SelectPreviewModelSkin(chosenSkin);
    }
}

void EditorApp::DrawModelTabSurfaceSelector()
{
    if (!m_previewModel.hasMultiSections || m_previewModel.frames.empty())
    {
        return;
    }

    const size_t fIdx = std::clamp<size_t>(size_t(std::max(0, m_previewModelFrame)), 0,
                                           m_previewModel.frames.size() - 1);
    const auto &sections = m_previewModel.frames[fIdx].sections;
    if (sections.size() <= 1)
    {
        return;
    }

    int32_t chosenSec = std::clamp(m_previewModelSection, 0, int32_t(sections.size()) - 1);
    EditorGuiComboModel secModel{
        int32_t(sections.size()),
        [this, &sections](int32_t idx) {
            static std::string s_secLabel;
            const EditorPreviewModelSection &sec = sections[size_t(idx)];
            const std::string matName = ActivePreviewSectionMaterialName(sec);
            s_secLabel = sec.surfaceName + " (" + FormatMaterialListLabel(matName) + ")";
            return s_secLabel.c_str();
        },
        [this, &sections](int32_t idx) {
            static std::string s_secFilter;
            const EditorPreviewModelSection &sec = sections[size_t(idx)];
            const std::string matName = ActivePreviewSectionMaterialName(sec);
            s_secFilter = sec.surfaceName + " " + matName;
            return s_secFilter.c_str();
        },
    };
    if (EditorGuiListFiltered("model_preview.surface", &chosenSec, secModel, 10, { false, true }) &&
        chosenSec != m_previewModelSection)
    {
        SelectPreviewModelSection(chosenSec);
    }
    ImGui::Spacing();
}

void EditorApp::DrawModelsTabCatalogSelector()
{
    if (!m_previewModelLoaded)
    {
        const int32_t initialIdx =
            (m_selectedModelCatalog >= 0 &&
             size_t(m_selectedModelCatalog) < m_modelCatalog.size())
                ? m_selectedModelCatalog
                : FindDefaultPreviewModelIndex(m_modelCatalog, m_scene.usesExternalLightingModel);
        if (initialIdx >= 0)
        {
            SelectPreviewModel(initialIdx);
        }
    }

    int32_t chosenModel = m_selectedModelCatalog;
    EditorGuiComboModel mdlModel{
        int32_t(m_modelCatalog.size()),
        [this](int32_t idx) {
            static std::string s_label;
            const EditorAssetCatalogEntry &entry = m_modelCatalog[size_t(idx)];
            s_label =
                FormatModelEntryComboLabel(entry.path, IsModelCatalogEntryInActiveMod(entry),
                                           IsModelCatalogEntryFromBaseMod(entry));
            return s_label.c_str();
        },
        [this](int32_t idx) { return m_modelCatalog[size_t(idx)].path.c_str(); },
    };
    if (EditorGuiComboFiltered("model_preview.model", &chosenModel, mdlModel, { false, true }) &&
        chosenModel != m_selectedModelCatalog)
    {
        SelectPreviewModel(chosenModel);
    }
}

void EditorApp::DrawMaterialEditorModelsTab()
{
    DrawModelsTabLevelEntityInspector();

    if (!m_modelsTabLevelEntitiesOnly)
    {
        if (m_modelCatalog.empty())
        {
            ImGui::TextDisabled("No preview models found in mounted game assets.");
            return;
        }
        DrawModelsTabCatalogSelector();
    }

    if (!m_previewModelLoaded)
    {
        return;
    }

    DrawModelTabSkinSelector();
    DrawModelTabSurfaceSelector();

    DrawPreviewModelPoseControl(m_previewModel, m_previewModelFrame, m_previewAnimate,
                                m_previewSubFrame, m_previewAnimTime);

    bool zoomReset = false;
    EditorGuiSliderFloat("model_preview.zoom", &m_previewZoom, 0.10f, 12.0f,
                         { m_previewZoom != 1.0f, true, nullptr, "%.2fx", &zoomReset });
    if (zoomReset)
    {
        m_previewZoom = 1.0f;
    }
    bool panXReset = false;
    EditorGuiSliderFloat("model_preview.pan_x", &m_previewPan[0], -40.0f, 40.0f,
                         { m_previewPan[0] != 0.0f, true, nullptr, "%.1f", &panXReset });
    if (panXReset)
    {
        m_previewPan[0] = 0.0f;
    }
    bool panYReset = false;
    EditorGuiSliderFloat("model_preview.pan_y", &m_previewPan[1], -40.0f, 40.0f,
                         { m_previewPan[1] != 0.0f, true, nullptr, "%.1f", &panYReset });
    if (panYReset)
    {
        m_previewPan[1] = 0.0f;
    }

    EditorGuiCheckbox("model_preview.light", &m_previewLight, { false, true });
    EditorGuiCheckbox("model_preview.auto_rotate", &m_previewAutoRotate, { false, true });
    EditorGuiCheckbox("model_preview.isolate", &m_previewIsolateModel, { false, true });
    ImGui::Spacing();
    if (ImGui::Button("Reset view", ImVec2(EditorGuiFitButtonWidth("Reset view"), 0.0f)))
    {
        ResetPreviewView();
    }

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (m_previewMaterialIndex >= 0 && size_t(m_previewMaterialIndex) < m_materials.Count())
    {
        DrawMaterialEditorBody(m_previewMaterialIndex, false);
    }
}

void EditorApp::DrawSelectedModelLightAction(const std::string *expectedMaterialName)
{
    const EditorAliasInstance *inst = FindSelectedAliasInstance();
    if (inst == nullptr)
    {
        return;
    }
    if (expectedMaterialName != nullptr &&
        !EqualsIgnoreCase(inst->textureName, expectedMaterialName->c_str()) &&
        !EqualsIgnoreCase(inst->modelName, expectedMaterialName->c_str()))
    {
        return;
    }

    const int32_t lightIdx = FindEditorLightForAliasInstance(m_scene, *inst);
    const bool inModelList = EditorAliasMatchesLightModelList(*inst, ActiveLightModels());
    if (lightIdx < 0 && !inModelList)
    {
        return;
    }

    const char *label = "Generate Light";
    if (lightIdx >= 0)
    {
        label = m_scene.lights[size_t(lightIdx)].enabled ? "Select Attached Light" : "Enable Light";
    }
    if (ImGui::Button(label, ImVec2(EditorGuiFitButtonWidth(label), 0.0f)))
    {
        if (lightIdx >= 0 && m_scene.lights[size_t(lightIdx)].enabled)
        {
            SelectLight(lightIdx, false);
            m_editorMode = EditorMode::Light;
            m_lightTab = static_cast<int32_t>(EditorLightTab::Entity);
        }
        else
        {
            GenerateOrRestoreLightForAliasInstance(inst->aliasInstanceId);
        }
    }
    ImGui::Spacing();
}

namespace
{

struct SurfaceGroupSelectionOut
{
    std::vector<int32_t> &islands;
    std::vector<std::pair<int32_t, int32_t>> &faces;
    int32_t &surface;
    int32_t &face;
    bool &hasPick;
};

void SelectSurfaceGroupMembersInApp(const EditorScene &scene, const EditorSurfaceLevelState &state,
                                    const std::string &grpName, const SurfaceGroupSelectionOut &out)
{
    out.islands.clear();
    out.faces.clear();
    for (size_t idx = 0; idx < scene.surfaceIslands.size(); idx++)
    {
        for (const EditorSurfaceOverride &ov : state.overrides)
        {
            if (ov.granularity == EditorSurfaceTargetGranularity::Island &&
                ov.key == scene.surfaceIslands[idx].islandKey &&
                PanelLowerAscii(ov.group) == PanelLowerAscii(grpName))
            {
                out.islands.push_back(int32_t(idx));
                break;
            }
        }
    }
    if (!out.islands.empty())
    {
        const EditorSurfaceIsland &first = scene.surfaceIslands[size_t(out.islands.front())];
        out.surface = int32_t(first.surfaceIndex);
        out.face = first.faceIndices.empty() ? 0 : int32_t(first.faceIndices.front());
        out.hasPick = true;
    }
}

void RemoveSurfaceRefsFromGroupInState(EditorSurfaceLevelState &state,
                                       const std::string &grpName,
                                       const std::vector<SelectedSurfaceRef> &refs)
{
    const std::string grpLower = PanelLowerAscii(grpName);
    for (const SelectedSurfaceRef &r : refs)
    {
        for (EditorSurfaceOverride &ov : state.overrides)
        {
            if (ov.key == r.key && ov.granularity == r.granularity &&
                PanelLowerAscii(ov.group) == grpLower)
            {
                ov.group.clear();
            }
        }
    }
    PruneIdentitySurfaceOverrides(state);
}

void CollectSurfaceGroupCountsAndMap(const EditorSurfaceLevelState &state,
                                     std::unordered_map<std::string, size_t> &memberCounts,
                                     std::unordered_map<std::string, std::string> &islandGroupMap)
{
    for (const EditorSurfaceOverride &ov : state.overrides)
    {
        if (ov.group.empty())
        {
            continue;
        }
        memberCounts[PanelLowerAscii(ov.group)]++;
        if (ov.granularity == EditorSurfaceTargetGranularity::Island)
        {
            islandGroupMap[ov.key] = ov.group;
        }
    }
}

std::string FormatSurfaceIslandRowLabel(const EditorScene &scene,
                                        const EditorSceneRuntime &runtime,
                                        const std::unordered_map<std::string, std::string> &grpMap,
                                        int32_t idx)
{
    const EditorSurfaceIsland &isl = scene.surfaceIslands[size_t(idx)];
    const bool rend = runtime.IsIslandRenderEnabled(size_t(idx));
    const EditorSurfaceGenerateMode mode = runtime.IslandGenerateMode(size_t(idx));
    std::string label =
        !rend ? "[Off] "
              : (mode == EditorSurfaceGenerateMode::Dlight
                     ? "[DLIGHT] "
                     : (mode == EditorSurfaceGenerateMode::None ? "[NoDTAL] " : ""));
    const auto git = grpMap.find(isl.islandKey);
    if (git != grpMap.end())
    {
        label += "[" + git->second + "] ";
    }
    label += "#" + std::to_string(idx) + " " + scene.surfaces[isl.surfaceIndex].textureName +
             " (" + std::to_string(isl.triangleCount) + " tris)##isl_" + std::to_string(idx);
    return label;
}

void DeleteSurfaceGroupInState(EditorSurfaceLevelState &state, int32_t &selectedGroup)
{
    if (selectedGroup < 0 || size_t(selectedGroup) >= state.groups.size())
    {
        return;
    }
    const std::string grpName = state.groups[size_t(selectedGroup)].name;
    for (EditorSurfaceOverride &ov : state.overrides)
    {
        if (PanelLowerAscii(ov.group) == PanelLowerAscii(grpName))
        {
            ov.group.clear();
        }
    }
    state.groups.erase(state.groups.begin() + selectedGroup);
    selectedGroup = std::min(selectedGroup, int32_t(state.groups.size()) - 1);
    PruneIdentitySurfaceOverrides(state);
}

std::vector<int32_t> FilterSurfaceIslandsList(
    const EditorScene &scene, const EditorSceneRuntime &runtime,
    const std::unordered_map<std::string, std::string> &islandGroupMap, int32_t statusFilter,
    int32_t groupFilter, const std::vector<std::string> &grpFilterItems, const char *search)
{
    std::vector<int32_t> out;
    out.reserve(scene.surfaceIslands.size());
    for (size_t idx = 0; idx < scene.surfaceIslands.size(); idx++)
    {
        const EditorSurfaceIsland &isl = scene.surfaceIslands[idx];
        const bool rend = runtime.IsIslandRenderEnabled(idx);
        if ((statusFilter == 1 && !rend) || (statusFilter == 2 && rend))
        {
            continue;
        }
        const auto git = islandGroupMap.find(isl.islandKey);
        const std::string grpName = (git != islandGroupMap.end()) ? git->second : std::string();
        if (groupFilter == 1 && !grpName.empty())
        {
            continue;
        }
        if (groupFilter >= 2 &&
            PanelLowerAscii(grpName) != PanelLowerAscii(grpFilterItems[size_t(groupFilter)]))
        {
            continue;
        }
        const std::string &texName = scene.surfaces[isl.surfaceIndex].textureName;
        if (!PanelContainsIgnoreCase(texName, search) &&
            !PanelContainsIgnoreCase(isl.islandKey, search))
        {
            continue;
        }
        out.push_back(int32_t(idx));
    }
    return out;
}

} // namespace

void EditorApp::DrawSurfaceGroupCreateAndList(
    const std::unordered_map<std::string, size_t> &memberCounts)
{
    ImGui::SetNextItemWidth(std::max(120.0f * EditorGuiScale(),
                                     ImGui::GetContentRegionAvail().x - 95.0f * EditorGuiScale()));
    ImGui::InputTextWithHint("##NewSurfGroup", "Group name (e.g. hidden)", m_newSurfaceGroupName,
                             sizeof(m_newSurfaceGroupName));
    ImGui::SameLine();
    if (ImGui::Button("Add Group##Surf"))
    {
        std::string name = TrimSurfaceGroupInput(m_newSurfaceGroupName);
        if (name.empty())
        {
            name = "hidden";
        }
        if (FindEditorSurfaceGroupIndex(m_runtime.surfaceState, name) < 0)
        {
            m_selectedSurfaceGroup = CreateOrFindSurfaceGroup(m_runtime.surfaceState, name);
            m_newSurfaceGroupName[0] = '\0';
            MarkSurfacesEdited();
        }
    }

    if (m_selectedSurfaceGroup >= int32_t(m_runtime.surfaceState.groups.size()))
    {
        m_selectedSurfaceGroup = int32_t(m_runtime.surfaceState.groups.size()) - 1;
    }
    if (m_runtime.surfaceState.groups.empty())
    {
        ImGui::TextDisabled("No surface groups created for this level yet.");
        return;
    }

    const float grpH = std::min(140.0f * EditorGuiScale(),
                                std::max(44.0f * EditorGuiScale(),
                                         float(m_runtime.surfaceState.groups.size()) *
                                             26.0f * EditorGuiScale()));
    if (ImGui::BeginChild("##SurfaceGroupList", ImVec2(0.0f, grpH), ImGuiChildFlags_Borders))
    {
        for (size_t g = 0; g < m_runtime.surfaceState.groups.size(); g++)
        {
            EditorSurfaceGroup &grp = m_runtime.surfaceState.groups[g];
            const auto cntIt = memberCounts.find(PanelLowerAscii(grp.name));
            const size_t cnt = (cntIt != memberCounts.end()) ? cntIt->second : 0u;
            ImGui::PushID(int(g));
            bool rowChanged = ImGui::Checkbox("##en", &grp.enabled);
            ImGui::SameLine();
            bool genEnabled = (grp.GenerateMode() != EditorSurfaceGenerateMode::None);
            if (ImGui::Checkbox("##dtal", &genEnabled))
            {
                grp.SetGenerateMode(genEnabled ? EditorSurfaceGenerateMode::Dtal
                                               : EditorSurfaceGenerateMode::None);
                rowChanged = true;
            }
            if (rowChanged)
            {
                MarkSurfacesEdited();
            }
            ImGui::SameLine();
            std::string rowLbl = grp.name + " (" + std::to_string(cnt) + ")";
            if (grp.generateDlight)
            {
                rowLbl += " [DLIGHT]";
            }
            if (grp.HasMaterialOverrides())
            {
                rowLbl += " [Ovr]";
            }
            rowLbl += "##grpRow";
            if (ImGui::Selectable(rowLbl.c_str(), m_selectedSurfaceGroup == int32_t(g)))
            {
                m_selectedSurfaceGroup = int32_t(g);
            }
            ImGui::PopID();
        }
    }
    ImGui::EndChild();
}

void EditorApp::HandleSurfaceGroupMembershipActions()
{
    const std::vector<SelectedSurfaceRef> refs =
        CollectSelectedSurfaceRefs(m_scene, m_surfacePickGranularity, m_selectedSurfaceIslands,
                                   m_selectedSurfaceFaces, m_selectedSurface, m_selectedFace);
    const bool validGrp = m_selectedSurfaceGroup >= 0 &&
                          size_t(m_selectedSurfaceGroup) < m_runtime.surfaceState.groups.size();
    const bool grpBtnsEn[4] = {
        validGrp && !refs.empty(), validGrp && !refs.empty(), validGrp, validGrp,
    };
    const char *grpBtnLbls[4] = { "Add Selected", "Remove Sel", "Select Group", "Delete Group" };
    const int32_t gAct = EditorGuiButtonRow(grpBtnLbls, grpBtnsEn, 4);
    if (!validGrp || gAct < 0)
    {
        return;
    }
    const std::string grpName =
        m_runtime.surfaceState.groups[size_t(m_selectedSurfaceGroup)].name;
    switch (gAct)
    {
    case 0:
        MoveSurfaceRefsToGroup(m_runtime.surfaceState, grpName, refs, true);
        MarkSurfacesEdited();
        break;
    case 1:
        RemoveSurfaceRefsFromGroupInState(m_runtime.surfaceState, grpName, refs);
        MarkSurfacesEdited();
        break;
    case 2:
        SelectSurfaceGroupMembersInApp(
            m_scene, m_runtime.surfaceState, grpName,
            { m_selectedSurfaceIslands, m_selectedSurfaceFaces, m_selectedSurface, m_selectedFace,
              m_hasPickPoint });
        FocusSelectedSurface();
        break;
    case 3:
        DeleteSurfaceGroupInState(m_runtime.surfaceState, m_selectedSurfaceGroup);
        MarkSurfacesEdited();
        break;
    default:
        break;
    }
}

void EditorApp::DrawSelectedSurfaceGroupOverridesPanel()
{
    if (m_selectedSurfaceGroup < 0 ||
        size_t(m_selectedSurfaceGroup) >= m_runtime.surfaceState.groups.size())
    {
        return;
    }
    EditorSurfaceGroup &selGrp = m_runtime.surfaceState.groups[size_t(m_selectedSurfaceGroup)];
    const EditorMaterialParams *inheritedBase = ResolveGroupInheritedMaterial(
        m_scene, m_materials, m_runtime.surfaceState, selGrp.name, m_selectedMaterial);
    EditorGuiSectionHeader("Selected Group Overrides");
    if (DrawSurfaceGroupOverridesEditor(selGrp, inheritedBase, m_surfaceGroupLightColorMode))
    {
        MarkSurfacesEdited();
    }
}

void EditorApp::SelectSurfaceIslandRow(int32_t idx, bool additive)
{
    if (!additive)
    {
        m_selectedSurfaceIslands = { idx };
    }
    else
    {
        auto it = std::find(m_selectedSurfaceIslands.begin(), m_selectedSurfaceIslands.end(), idx);
        if (it != m_selectedSurfaceIslands.end())
        {
            m_selectedSurfaceIslands.erase(it);
        }
        else
        {
            m_selectedSurfaceIslands.push_back(idx);
        }
    }
    m_selectedSurfaceFaces.clear();
    if (m_selectedSurfaceIslands.empty())
    {
        return;
    }
    const EditorSurfaceIsland &selIsl =
        m_scene.surfaceIslands[size_t(m_selectedSurfaceIslands.back())];
    m_selectedSurface = int32_t(selIsl.surfaceIndex);
    m_selectedFace = selIsl.faceIndices.empty() ? 0 : int32_t(selIsl.faceIndices.front());
    const int32_t matIdx = m_materials.IndexOf(m_scene.surfaces[selIsl.surfaceIndex].textureName);
    if (matIdx >= 0)
    {
        m_selectedMaterial = matIdx;
    }
    std::copy_n(selIsl.center, 3, m_pickPoint);
    m_hasPickPoint = true;
}

void EditorApp::DrawLevelSurfaceIslandListSection(
    const std::unordered_map<std::string, std::string> &islandGroupMap)
{
    EditorGuiSectionHeader("Level Surfaces (Islands)");
    static constexpr const char *kSurfStatus[3] = { "Status: All", "Enabled", "Disabled" };
    const float halfW =
        std::max(90.0f * EditorGuiScale(), ImGui::GetContentRegionAvail().x * 0.48f);
    ImGui::SetNextItemWidth(halfW);
    ImGui::Combo("##SurfStatusFilter", &m_surfaceStatusFilter, kSurfStatus, 3);
    ImGui::SameLine();
    std::vector<std::string> grpFilterItems = { "Group: All", "<Ungrouped>" };
    for (const EditorSurfaceGroup &grp : m_runtime.surfaceState.groups)
    {
        grpFilterItems.push_back(grp.name);
    }
    if (m_surfaceGroupFilter >= int32_t(grpFilterItems.size()))
    {
        m_surfaceGroupFilter = 0;
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    if (ImGui::BeginCombo("##SurfGroupFilter", grpFilterItems[size_t(m_surfaceGroupFilter)].c_str()))
    {
        for (int32_t i = 0; i < int32_t(grpFilterItems.size()); i++)
        {
            if (ImGui::Selectable(grpFilterItems[size_t(i)].c_str(), m_surfaceGroupFilter == i))
            {
                m_surfaceGroupFilter = i;
            }
        }
        ImGui::EndCombo();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##SurfSearch", "Filter texture or island key...", m_surfaceSearch,
                             sizeof(m_surfaceSearch));

    const std::vector<int32_t> filteredIslands = FilterSurfaceIslandsList(
        m_scene, m_runtime, islandGroupMap, m_surfaceStatusFilter, m_surfaceGroupFilter,
        grpFilterItems, m_surfaceSearch);
    ImGui::TextDisabled("Showing %zu of %zu surface islands", filteredIslands.size(),
                        m_scene.surfaceIslands.size());
    if (ImGui::BeginChild("##SurfaceIslandList", ImVec2(0.0f, 150.0f * EditorGuiScale()),
                          ImGuiChildFlags_Borders))
    {
        const bool additive = ImGui::GetIO().KeyCtrl || ImGui::GetIO().KeyShift;
        for (int32_t idx : filteredIslands)
        {
            const std::string label =
                FormatSurfaceIslandRowLabel(m_scene, m_runtime, islandGroupMap, idx);
            const bool isSel =
                std::find(m_selectedSurfaceIslands.begin(), m_selectedSurfaceIslands.end(), idx) !=
                m_selectedSurfaceIslands.end();
            if (ImGui::Selectable(label.c_str(), isSel))
            {
                SelectSurfaceIslandRow(idx, additive);
            }
        }
    }
    ImGui::EndChild();
    ImGui::Spacing();
}

void EditorApp::DrawMaterialSurfacesAndGroupsTab()
{
    EditorGuiSectionHeader("Surface Groups",
                           "Group non-playable outer faces or emissives (e.g. 'hidden') and toggle render/DTAL together.");

    std::unordered_map<std::string, size_t> memberCounts;
    std::unordered_map<std::string, std::string> islandGroupMap;
    CollectSurfaceGroupCountsAndMap(m_runtime.surfaceState, memberCounts, islandGroupMap);

    DrawSurfaceGroupCreateAndList(memberCounts);
    HandleSurfaceGroupMembershipActions();
    DrawSelectedSurfaceGroupOverridesPanel();
    DrawLevelSurfaceIslandListSection(islandGroupMap);
    DrawMaterialEditorEntitiesTab();
}

void EditorApp::DrawMaterialEditorEntitiesTab()
{
    if (m_selectedMaterial >= 0 && size_t(m_selectedMaterial) < m_materials.Count())
    {
        const std::string &matName = m_materials.NameAt(size_t(m_selectedMaterial));
        const EditorMaterialParams &params = m_materials.At(size_t(m_selectedMaterial));
        DrawMaterialTextureInfoHeader(m_scene, params, matName, m_selectedSurface,
                                      [this](const std::string &n) { return TextureIndexByName(n); });
    }

    EditorGuiSectionHeader("Scene Summary");
    ImGui::Text("Vertices: %zu  Triangles: %zu", m_scene.vertices.size(), m_scene.indices.size() / 3);
    ImGui::Text("Surfaces: %zu  Materials: %zu  Lights: %zu", m_scene.surfaces.size(),
                m_materials.Count(), m_scene.lights.size());

    EditorGuiSectionHeader("Selected Surface");
    if (m_selectedSurface >= 0 && size_t(m_selectedSurface) < m_scene.surfaces.size())
    {
        const EditorSurface &surf = m_scene.surfaces[size_t(m_selectedSurface)];
        ImGui::Text("Surface #%d  Face #%d", m_selectedSurface, m_selectedFace);
        ImGui::Text("Texture: %s", surf.textureName.c_str());
        ImGui::Text("Faces: %zu  Triangles: %zu", surf.faces.size(), surf.indices.size() / 3);
        ImGui::Spacing();
        if (ImGui::Button("Edit material", ImVec2(EditorGuiFitButtonWidth("Edit material"), 0.0f)))
        {
            const int32_t matIdx = m_materials.IndexOf(surf.textureName);
            if (matIdx >= 0)
            {
                m_selectedMaterial = matIdx;
                m_materialTab = 0;
            }
        }
        DrawSelectedModelLightAction(nullptr);
    }
    else
    {
        ImGui::TextDisabled("Nothing selected. Press Tab for fly mode and LMB a face.");
    }

    EditorGuiSectionHeader("Emissive Tools");
    DrawGenerateLightsFromMapButton(m_regenPrompt, m_loggedRegenLayout);
    if (!m_scene.levelEntities.empty())
    {
        EditorGuiSectionHeader("Dynamic Level Entities");
        DrawLevelEntityPreviewLayerControls();
    }
    ImGui::Spacing();
}

void EditorApp::DrawPostProcessingSection()
{
    EditorGuiSectionHeader(
        "Post-Processing",
        "HDR bloom, screen distortion, motion blur, color grading and finishing.");
    DrawPostBloomControls(m_settings, m_baselineSettings);

    ImGui::Separator();
    DrawBoolSettingRow("rt_distortion", &m_settings.distortionEnabled, m_baselineSettings.distortionEnabled);
    if (m_settings.distortionEnabled)
    {
        const FloatSettingRow distRows[] = {
            { "rt_distortion_heathaze", &m_settings.heatHazeScale, m_baselineSettings.heatHazeScale, 0.0f, 4.0f, "%.2f" },
            { "rt_distortion_shockwave", &m_settings.shockwaveScale, m_baselineSettings.shockwaveScale, 0.0f, 4.0f, "%.2f" },
            { "rt_distortion_vortex", &m_settings.vortexScale, m_baselineSettings.vortexScale, 0.0f, 4.0f, "%.2f" },
            { "rt_distortion_chromatic", &m_settings.distortionChromatic, m_baselineSettings.distortionChromatic, 0.0f, 4.0f, "%.2f" },
            { "rt_distortion_max_offset", &m_settings.distortionMaxOffset, m_baselineSettings.distortionMaxOffset, 0.0f, 64.0f, "%.1f px" },
        };
        DrawFloatSettingRows(distRows, std::size(distRows));
    }
    if (ImGui::Button("Trigger Test Shockwave"))
    {
        TriggerTestShockwave();
    }
    EditorGuiCheckbox("editor.preview_heat_haze", &m_previewHeatHaze, { m_previewHeatHaze, true });

    DrawPostMotionBlurControls(m_settings, m_baselineSettings);
    DrawPostWaterDropsControls(m_settings, m_baselineSettings);
    if (m_settings.waterDropsEnabled && ImGui::Button("Test Water Droplets"))
    {
        TriggerTestWaterDrops();
    }
    DrawPostColorGradingControls(m_settings, m_baselineSettings);
    DrawPostFinishingControls(m_settings, m_baselineSettings);
}

void EditorApp::DrawSystemTab()
{
    DrawSystemAiProvidersSection();
    DrawSystemDtalSection(m_settings, m_baselineSettings);
    DrawSystemRenderSection(m_instance, m_settings, m_baselineSettings);
    DrawPostProcessingSection();
}

void EditorApp::ResetSystemTab()
{
    m_settings = m_baselineSettings;
    ClearDirtyFlagIfClean();
}

namespace
{

bool DrawLiquidsColorsAndSurfaceSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader(
        "Water & Acid / Slime",
        "Global absorption tint and wave motion shared by water and acid liquids (lava uses Lava & Heat).");

    float prevWater[3] = { s.waterColor[0], s.waterColor[1], s.waterColor[2] };
    float prevAcid[3] = { s.acidColor[0], s.acidColor[1], s.acidColor[2] };
    DrawColorSettingRow("rt_water_color", s.waterColor, b.waterColor);
    DrawColorSettingRow("rt_water_acidcolor", s.acidColor, b.acidColor);
    const bool colorsChanged = !ColorEq(prevWater, s.waterColor) || !ColorEq(prevAcid, s.acidColor);

    ImGui::TextDisabled("Per-surface water color overrides remain available under Materials.");
    const FloatSettingRow waveRows[] = {
        { "rt_water_speed", &s.waterSpeed, b.waterSpeed, 0.0f, 2.0f, "%.2f m/s" },
        { "rt_water_normstren", &s.waterNormalStrength, b.waterNormalStrength, 0.0f, 4.0f, "%.2f" },
        { "rt_water_normsharp", &s.waterNormalSharpness, b.waterNormalSharpness, 0.0f, 16.0f, "%.2f" },
        { "rt_water_scale", &s.waterScale, b.waterScale, 0.1f, 4.0f, "%.2f m" },
    };
    DrawFloatSettingRows(waveRows, std::size(waveRows));
    return colorsChanged;
}

void DrawLiquidsUnderwaterSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader(
        "Underwater & Liquid Murk",
        "Volumetric scattering, transition smoothness, depth blur, and suspended particles.");
    DrawBoolSettingRow("rt_underwater", &s.underwaterEnabled, b.underwaterEnabled);
    if (!s.underwaterEnabled)
    {
        return;
    }

    const FloatSettingRow murkRows[] = {
        { "rt_underwater_murk", &s.underwaterMurkIntensity, b.underwaterMurkIntensity, 0.0f, 2.0f, "%.2f" },
        { "rt_underwater_murk_density", &s.underwaterMurkDensity, b.underwaterMurkDensity, 0.0f, 3.0f, "%.2f" },
        { "rt_underwater_murk_softness", &s.underwaterMurkSoftness, b.underwaterMurkSoftness, 0.0f, 2.0f, "%.2f" },
        { "rt_underwater_blur", &s.underwaterBlurStrength, b.underwaterBlurStrength, 0.0f, 2.0f, "%.2f" },
        { "rt_underwater_particles", &s.underwaterParticleIntensity, b.underwaterParticleIntensity, 0.0f, 2.0f, "%.2f" },
        { "rt_underwater_particles_density", &s.underwaterParticleDensity, b.underwaterParticleDensity, 0.0f, 2.0f, "%.2f" },
    };
    DrawFloatSettingRows(murkRows, std::size(murkRows));
}

void DrawLiquidsCausticsSection(EditorRenderSettings &s, const EditorRenderSettings &b)
{
    EditorGuiSectionHeader(
        "Caustics",
        "Underwater refracted and above-water reflected caustic patterns from light sources.");
    DrawBoolSettingRow("rt_caustics", &s.causticsEnabled, b.causticsEnabled);
    if (!s.causticsEnabled)
    {
        return;
    }

    const FloatSettingRow causticRows[] = {
        { "rt_caustics_intensity", &s.causticsIntensity, b.causticsIntensity, 0.0f, 4.0f, "%.2f" },
        { "rt_caustics_reflected", &s.causticsReflectedIntensity, b.causticsReflectedIntensity, 0.0f, 3.0f, "%.2f" },
        { "rt_caustics_scale", &s.causticsScale, b.causticsScale, 0.25f, 4.0f, "%.2f" },
        { "rt_caustics_dispersion", &s.causticsDispersion, b.causticsDispersion, 0.0f, 2.0f, "%.2f" },
        { "rt_caustics_max_distance", &s.causticsMaxDistance, b.causticsMaxDistance, 1.0f, 32.0f, "%.1f m" },
    };
    DrawFloatSettingRows(causticRows, std::size(causticRows));
}

} // namespace

void EditorApp::ResetLiquidsTab()
{
    ResetEditorLiquidsSettings(m_settings, m_baselineSettings);
    m_runtime.particlesDirty = true;
    ClearDirtyFlagIfClean();
}

void EditorApp::DrawMaterialEditorLiquidsTab()
{
    if (DrawLiquidsColorsAndSurfaceSection(m_settings, m_baselineSettings))
    {
        m_runtime.particlesDirty = true;
    }
    DrawLiquidsUnderwaterSection(m_settings, m_baselineSettings);
    DrawLiquidsCausticsSection(m_settings, m_baselineSettings);
}

void EditorApp::DrawMaterialEditorSystemTab()
{
    DrawSystemTab();
}

void EditorApp::ResetActiveMaterialTab()
{
    if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Materials) &&
        m_selectedMaterial >= 0)
    {
        const std::string &name = m_materials.NameAt(size_t(m_selectedMaterial));
        const int32_t b = m_baselineMaterials.IndexOf(name);
        m_materials.At(size_t(m_selectedMaterial)) =
            b >= 0 ? m_baselineMaterials.At(size_t(b)) : EditorMaterialParams{};
        MarkMaterialEdited(m_selectedMaterial);
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Models) &&
             m_previewMaterialIndex >= 0)
    {
        const std::string &name = m_materials.NameAt(size_t(m_previewMaterialIndex));
        const int32_t b = m_baselineMaterials.IndexOf(name);
        m_materials.At(size_t(m_previewMaterialIndex)) =
            b >= 0 ? m_baselineMaterials.At(size_t(b)) : EditorMaterialParams{};
        MarkMaterialEdited(m_previewMaterialIndex);
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Entities))
    {
        m_runtime.ClearSurfaceRuntimeState();
        MarkSurfacesEdited();
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Liquids))
    {
        ResetLiquidsTab();
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::System))
    {
        ResetSystemTab();
    }
}

void EditorApp::DrawMaterialEditorPanel()
{
    if (!EditorGuiBeginPanel("MATERIAL EDITOR", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    DrawPanelActionBar(false);
    bool resetClicked = false;
    EditorGuiTabs(kEditorMaterialTabLabels, static_cast<int32_t>(EditorMaterialTab::Count),
                  &m_materialTab, true, &resetClicked,
                  "Reset current tab parameters to baseline");
    if (m_materialTab != static_cast<int32_t>(EditorMaterialTab::Models))
    {
        m_previewModelDragging = false;
        m_previewPanDragging = false;
    }
    if (resetClicked)
    {
        ResetActiveMaterialTab();
    }

    EditorGuiBeginScroll("##MaterialScroll");
    if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Materials))
    {
        DrawMaterialEditorMaterialsTab();
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Models))
    {
        DrawMaterialEditorModelsTab();
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Entities))
    {
        DrawMaterialSurfacesAndGroupsTab();
    }
    else if (m_materialTab == static_cast<int32_t>(EditorMaterialTab::Liquids))
    {
        DrawMaterialEditorLiquidsTab();
    }
    else
    {
        DrawMaterialEditorSystemTab();
    }
    EditorGuiEndScroll();
    EditorGuiEndPanel();
}

namespace
{
void DrawEntityLightSummary(const std::vector<EditorLight> &lights, int32_t selectedLight,
                            bool hasEntityLights, bool ownOverride)
{
    if (hasEntityLights && selectedLight >= 0 && size_t(selectedLight) < lights.size())
    {
        const EditorLight &selected = lights[size_t(selectedLight)];
        ImGui::TextDisabled("light: %s%s",
                            selected.className.empty() ? "(no emitter name)"
                                                       : selected.className.c_str(),
                            ownOverride ? "  (own)" : "");
        ImGui::TextDisabled("at %.0f %.0f %.0f   radius %.1f", double(selected.position[0]),
                            double(selected.position[1]), double(selected.position[2]),
                            double(selected.radius));
        const char *kindLabel = "a map light entity";
        if (selected.emitterUniqueID != 0)
        {
            kindLabel = selected.modelSizeMeters > 0.0f ? "casts a dlight (light_color)"
                                                       : "emissive proxy light";
        }
        ImGui::TextDisabled("%s", kindLabel);
    }
    else if (hasEntityLights)
    {
        ImGui::TextDisabled("aim at a light wireframe and press the fire button");
    }
    else
    {
        ImGui::TextWrapped("No map lights active. Click 'Generate lights from map' to restore "
                           "map light sources, or add lights in the Custom tab.");
    }
    ImGui::Spacing();
    const int32_t liveCount = hasEntityLights ? int32_t(lights.size()) : 0;
    ImGui::TextDisabled("%d generated light%s in the frame", liveCount, liveCount == 1 ? "" : "s");
    ImGui::Spacing();
}

std::string FormatLightHexTag(const float color[3])
{
    const uint32_t r = uint32_t(std::clamp(std::lround(color[0] * 255.0f), 0l, 255l));
    const uint32_t g = uint32_t(std::clamp(std::lround(color[1] * 255.0f), 0l, 255l));
    const uint32_t b = uint32_t(std::clamp(std::lround(color[2] * 255.0f), 0l, 255l));
    char buf[16] = {};
    std::snprintf(buf, sizeof(buf), "#%02X%02X%02X", r, g, b);
    return buf;
}

bool MatchesLightKindFilter(const EditorLight &l, int32_t kindFilter)
{
    if (kindFilter == 1)
    {
        return !l.spot && l.emitterUniqueID == 0;
    }
    if (kindFilter == 2)
    {
        return l.spot;
    }
    if (kindFilter == 3)
    {
        return l.emitterUniqueID != 0;
    }
    if (kindFilter == 4)
    {
        return l.forceRasterize;
    }
    return true;
}

std::vector<int32_t> CollectFilteredLightIndices(const std::vector<EditorLight> &lights,
                                                 int32_t statusFilter, int32_t colorFilter,
                                                 int32_t kindFilter, const char *searchBuf)
{
    std::vector<int32_t> out;
    out.reserve(lights.size());
    for (size_t i = 0; i < lights.size(); i++)
    {
        const EditorLight &l = lights[i];
        if (statusFilter == 1 && !l.enabled)
        {
            continue;
        }
        if (statusFilter == 2 && l.enabled)
        {
            continue;
        }
        if (colorFilter > 0 && ClassifyEditorColorHue(l.color) != EditorColorHueBucket(colorFilter))
        {
            continue;
        }
        if (!MatchesLightKindFilter(l, kindFilter))
        {
            continue;
        }
        if (searchBuf != nullptr && searchBuf[0] != '\0')
        {
            const std::string idxTag = "#" + std::to_string(i);
            const std::string hexTag = FormatLightHexTag(l.color);
            if (!PanelContainsIgnoreCase(l.className, searchBuf) &&
                !PanelContainsIgnoreCase(l.entityName, searchBuf) &&
                !PanelContainsIgnoreCase(idxTag, searchBuf) &&
                !PanelContainsIgnoreCase(hexTag, searchBuf))
            {
                continue;
            }
        }
        out.push_back(int32_t(i));
    }
    return out;
}

void DrawLightFilterBar(int32_t &statusFilter, int32_t &colorFilter, int32_t *kindFilter,
                        char *searchBuf, size_t searchSize)
{
    static constexpr const char *kLightStatus[3] = {
        "Status: All",
        "Enabled",
        "Disabled [off]",
    };
    const float halfW =
        std::max(85.0f * EditorGuiScale(), ImGui::GetContentRegionAvail().x * 0.48f);
    ImGui::SetNextItemWidth(halfW);
    ImGui::Combo("##LightStatusFilter", &statusFilter, kLightStatus, 3);
    ImGui::SameLine();
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::Combo("##LightColorFilter", &colorFilter, ColorHueFilterItems(), 6);
    if (kindFilter != nullptr)
    {
        static constexpr const char *kKindItems[5] = {
            "Kind: All",
            "Point",
            "Spot",
            "Model / DTAL",
            "Force-Raster",
        };
        ImGui::SetNextItemWidth(halfW);
        ImGui::Combo("##LightKindFilter", kindFilter, kKindItems, 5);
        ImGui::SameLine();
    }
    ImGui::SetNextItemWidth(-FLT_MIN);
    ImGui::InputTextWithHint("##LightSearch", "Filter #idx / name / #hex...", searchBuf,
                             searchSize);
}

bool DrawFilteredLightCombo(const char *comboId, const std::vector<EditorLight> &lights,
                            const std::vector<int32_t> &filtered, bool isCustom,
                            int32_t &selectedLight)
{
    int32_t comboSel = -1;
    for (size_t f = 0; f < filtered.size(); f++)
    {
        if (filtered[f] == selectedLight)
        {
            comboSel = int32_t(f);
            break;
        }
    }
    EditorGuiComboModel model{
        int32_t(filtered.size()),
        [&lights, &filtered, isCustom](int32_t pos) {
            static char buf[128] = {};
            const int32_t idx = filtered[size_t(pos)];
            const EditorLight &l = lights[size_t(idx)];
            const std::string hex = FormatLightHexTag(l.color);
            const char *name = isCustom ? "custom"
                                        : (!l.entityName.empty() ? l.entityName.c_str()
                                                                 : l.className.c_str());
            std::snprintf(buf, sizeof(buf), "#%d %s%s%s %s (%.0f %.0f %.0f)", idx, name,
                          l.dynamicEntity ? " [Dyn]" : "", l.enabled ? "" : " [off]", hex.c_str(),
                          double(l.position[0]), double(l.position[1]), double(l.position[2]));
            return buf;
        },
    };
    const bool picked =
        EditorGuiComboFiltered(comboId, &comboSel, model, { false, true });
    if (picked && comboSel >= 0 && size_t(comboSel) < filtered.size())
    {
        selectedLight = filtered[size_t(comboSel)];
    }
    ImGui::Spacing();
    return picked;
}

void DrawDirectLightShaftsControl(EditorLight &light, const EditorLight *baseLight)
{
    LightShaftsUiState s;
    s.enabled = light.lightShafts;
    s.power = light.lightShaftsPower;
    s.distance = light.lightShaftsDistance;
    s.falloff = light.lightShaftsFalloff;
    s.showChildren = light.lightShafts;
    if (baseLight != nullptr)
    {
        s.hasBase = true;
        s.baseEnabled = baseLight->lightShafts;
        s.basePower = baseLight->lightShaftsPower;
        s.baseDistance = baseLight->lightShaftsDistance;
        s.baseFalloff = baseLight->lightShaftsFalloff;
    }

    const LightSectionEditMask mask = DrawLightShaftsSection(s);
    if ((mask.edited | mask.reset) == 0u)
    {
        return;
    }

    light.lightShafts = s.enabled;
    light.lightShaftsPower = s.power;
    light.lightShaftsDistance = s.distance;
    light.lightShaftsFalloff = s.falloff;
}

void DrawDirectLightHeatHazeControl(EditorLight &light, const EditorLight *baseLight)
{
    HeatHazeUiState s;
    s.enabled = light.heatHaze;
    s.strength = light.heatHazeStrength;
    s.radius = light.heatHazeRadius;
    s.height = light.heatHazeHeight;
    s.showChildren = light.heatHaze;
    if (baseLight != nullptr)
    {
        s.hasBase = true;
        s.baseEnabled = baseLight->heatHaze;
        s.baseStrength = baseLight->heatHazeStrength;
        s.baseRadius = baseLight->heatHazeRadius;
        s.baseHeight = baseLight->heatHazeHeight;
    }

    const LightSectionEditMask mask = DrawHeatHazeSection(s);
    if ((mask.edited | mask.reset) == 0u)
    {
        return;
    }

    light.heatHaze = s.enabled;
    light.heatHazeStrength = s.strength;
    light.heatHazeRadius = s.radius;
    light.heatHazeHeight = s.height;
}

void DrawDirectLightForceRasterizeControl(EditorLight &light, const EditorLight *base)
{
    bool frReset = false;
    EditorGuiCheckbox("light.force_rasterize", &light.forceRasterize,
                      { base && light.forceRasterize != base->forceRasterize, true, nullptr,
                        nullptr, base ? &frReset : nullptr });
    if (base != nullptr)
    {
        ResetIfClicked(light.forceRasterize, base->forceRasterize, &frReset);
    }
}

void DrawDirectLightInspectorFields(EditorLight &light, const EditorLight *base, float camYaw,
                                    float camPitch, const EditorScene &scene)
{
    if (DrawLightCommonFields(light, base))
    {
        ResolveLightClusterFromEffectivePos(scene, light);
    }
    DrawSpotLightFields(light, base, camYaw, camPitch);
    DrawDirectLightShaftsControl(light, base);
    DrawDirectLightHeatHazeControl(light, base);
    DrawDirectLightForceRasterizeControl(light, base);
}

void DrawEmitterRadiusField(const EditorLight &light, EditorEmitterLightOverride &ov,
                            const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const bool modified = baseOv != nullptr && ov.hasRadius != baseOv->hasRadius;
    bool radReset = false;
    if (EditorGuiSliderFloat("emitter_light.light_radius", &ov.radius, 0.0f, 10.0f,
                             { modified, true, nullptr, "%.2f", baseOv != nullptr ? &radReset : nullptr }))
    {
        ov.hasRadius = true;
        changed = true;
    }
    if (baseOv != nullptr && radReset)
    {
        ov.hasRadius = baseOv->hasRadius;
        ov.radius = baseOv->hasRadius ? baseOv->radius : ov.radius;
        changed = true;
    }

    if (light.modelSizeMeters > 0.0f)
    {
        ImGui::TextDisabled("%.2f x the model's own size", double(ov.radius));
    }
    else
    {
        ImGui::TextDisabled("radius %.1f game units", double(light.radius));
    }
}

void DrawEmitterIntensityField(const EditorLight &light, EditorEmitterLightOverride &ov,
                               const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const float baseInt = (baseOv != nullptr && baseOv->hasIntensity) ? baseOv->intensity : 1.0f;
    const bool modified = baseOv != nullptr && !AlmostEq(ov.intensity, baseInt);
    bool intReset = false;
    if (EditorGuiLightPowerSlider("emitter_light.light_intensity", &ov.intensity,
                                  { modified, true, nullptr, nullptr,
                                    baseOv != nullptr ? &intReset : nullptr }))
    {
        ov.hasIntensity = true;
        changed = true;
    }
    if (baseOv != nullptr && intReset)
    {
        ov.hasIntensity = baseOv->hasIntensity;
        ov.intensity = baseInt;
        changed = true;
    }

    const float effectivePower = EditorLightPower(light);
    if (!AlmostEq(effectivePower, ov.intensity))
    {
        ImGui::TextDisabled("effective %.2f (%.2f x material)", double(effectivePower),
                            double(ov.intensity));
    }
}

void DrawEmitterOffsetField(EditorEmitterLightOverride &ov,
                            const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const bool baseHasOffset = baseOv != nullptr && baseOv->hasOffset;
    const bool hoModified = baseOv != nullptr && ov.hasOffset != baseHasOffset;
    bool hoReset = false;
    if (EditorGuiCheckbox("light.has_offset", &ov.hasOffset,
                          { hoModified, true, nullptr, nullptr,
                            baseOv != nullptr ? &hoReset : nullptr }))
    {
        changed = true;
    }
    if (baseOv != nullptr && ResetIfClicked(ov.hasOffset, baseHasOffset, &hoReset))
    {
        changed = true;
    }
    if (!ov.hasOffset)
    {
        return;
    }

    const bool offModified = baseOv != nullptr && !Vec3Eq(ov.offset, baseOv->offset);
    bool offReset = false;
    if (EditorGuiVec3Input("light.offset", ov.offset, 1.0f,
                           { offModified, true, nullptr, nullptr,
                             baseOv != nullptr ? &offReset : nullptr }))
    {
        ov.hasOffset = true;
        changed = true;
    }
    if (baseOv != nullptr && ResetVec3IfClicked(ov.offset, baseOv->offset, &offReset))
    {
        changed = true;
    }
}

void DrawEmitterColorField(EditorEmitterLightOverride &ov,
                           const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const bool modified =
        baseOv != nullptr && (ov.hasColor != baseOv->hasColor || !ColorEq(ov.color, baseOv->color));
    bool clrReset = false;
    if (EditorGuiLightColor("emitter_light.light_color", ov.color, nullptr,
                            { modified, true, nullptr, nullptr,
                              baseOv != nullptr ? &clrReset : nullptr }))
    {
        ov.hasColor = true;
        changed = true;
    }
    if (baseOv != nullptr && clrReset)
    {
        ov.hasColor = baseOv->hasColor;
        std::copy_n(baseOv->color, 3, ov.color);
        changed = true;
    }
}

void DrawEmitterStyleField(EditorEmitterLightOverride &ov,
                           const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const char *styleItems[kEditorStyleCount + 1] = {};
    styleItems[0] = "NONE";
    for (int32_t i = 0; i < kEditorStyleCount; i++)
    {
        styleItems[i + 1] = kEditorStyleNames[i];
    }
    int32_t styleIdx = ov.hasStyle ? std::clamp(ov.style, 0, kEditorStyleCount - 1) + 1 : 0;
    const int32_t baseStyleIdx = (baseOv != nullptr && baseOv->hasStyle)
                                     ? std::clamp(baseOv->style, 0, kEditorStyleCount - 1) + 1
                                     : 0;
    bool styReset = false;
    if (EditorGuiCombo("emitter_light.light_style", &styleIdx, styleItems, kEditorStyleCount + 1,
                       { baseOv != nullptr && styleIdx != baseStyleIdx, true, nullptr, nullptr,
                         baseOv != nullptr ? &styReset : nullptr }))
    {
        ov.hasStyle = (styleIdx > 0);
        ov.style = (styleIdx > 0) ? (styleIdx - 1) : 0;
        changed = true;
    }
    if (baseOv != nullptr && styReset)
    {
        ov.hasStyle = baseOv->hasStyle;
        ov.style = baseOv->style;
        changed = true;
    }
}

const EditorEmitterLightOverride *FindBaselineOverrideForKey(
    const std::vector<EditorEmitterLightOverride> &baseline, const std::string &key)
{
    for (const EditorEmitterLightOverride &candidate : baseline)
    {
        if (EqualsIgnoreCase(candidate.name, key.c_str()))
        {
            return &candidate;
        }
    }
    return nullptr;
}

void DrawEmitterForceRasterizeRow(EditorEmitterLightOverride &ov,
                                  const EditorEmitterLightOverride *baseOv, bool &changed)
{
    bool frReset = false;
    const bool diff = baseOv != nullptr && ov.forceRasterize != baseOv->forceRasterize;
    if (EditorGuiCheckbox("emitter_light.force_rasterize", &ov.forceRasterize,
                          { diff, true, nullptr, nullptr, baseOv != nullptr ? &frReset : nullptr }))
    {
        changed = true;
    }
    if (baseOv != nullptr && ResetIfClicked(ov.forceRasterize, baseOv->forceRasterize, &frReset))
    {
        changed = true;
    }
}

template <typename T>
void AssignEmitterField(const LightSectionEditMask &mask, uint32_t bit, T newValue, bool baseHas,
                        bool &dstHas, T &dstValue)
{
    const bool wasEdited = (mask.edited & bit) != 0u;
    const bool wasReset = (mask.reset & bit) != 0u;
    if (!wasEdited && !wasReset)
    {
        return;
    }
    dstValue = newValue;
    dstHas = wasEdited ? true : baseHas;
}

LightShaftsUiState MakeEmitterShaftsUiState(const EditorEmitterLightOverride &ov,
                                           const EditorEmitterLightOverride *baseOv,
                                           const EditorGeneratedLightBase *genBase)
{
    LightShaftsUiState s;
    s.enabled = ov.lightShafts;
    s.power = ov.lightShaftsPower;
    s.distance = ov.lightShaftsDistance;
    s.falloff = ov.lightShaftsFalloff;
    s.showChildren = ov.lightShafts;
    if (baseOv == nullptr)
    {
        return s;
    }
    s.hasBase = true;
    const bool defOn = genBase != nullptr && genBase->lightShafts;
    const float defPow = genBase != nullptr ? genBase->lightShaftsPower : 1.0f;
    const float defDist = genBase != nullptr ? genBase->lightShaftsDistance : 0.0f;
    const float defFall = genBase != nullptr ? genBase->lightShaftsFalloff : 1.0f;
    s.baseEnabled = baseOv->hasLightShafts ? baseOv->lightShafts : defOn;
    s.basePower = baseOv->hasLightShaftsPower ? baseOv->lightShaftsPower : defPow;
    s.baseDistance = baseOv->hasLightShaftsDistance ? baseOv->lightShaftsDistance : defDist;
    s.baseFalloff = baseOv->hasLightShaftsFalloff ? baseOv->lightShaftsFalloff : defFall;
    return s;
}

void ApplyShaftsMaskToOverride(const LightSectionEditMask &mask, const LightShaftsUiState &s,
                               const EditorEmitterLightOverride *baseOv,
                               EditorEmitterLightOverride &ov, bool &changed)
{
    if ((mask.edited | mask.reset) == 0u)
    {
        return;
    }
    const bool bHas = baseOv != nullptr && baseOv->hasLightShafts;
    const bool bHasPow = baseOv != nullptr && baseOv->hasLightShaftsPower;
    const bool bHasDist = baseOv != nullptr && baseOv->hasLightShaftsDistance;
    const bool bHasFall = baseOv != nullptr && baseOv->hasLightShaftsFalloff;
    AssignEmitterField(mask, 1u, s.enabled, bHas, ov.hasLightShafts, ov.lightShafts);
    AssignEmitterField(mask, 2u, s.power, bHasPow, ov.hasLightShaftsPower, ov.lightShaftsPower);
    AssignEmitterField(mask, 4u, s.distance, bHasDist, ov.hasLightShaftsDistance,
                       ov.lightShaftsDistance);
    AssignEmitterField(mask, 8u, s.falloff, bHasFall, ov.hasLightShaftsFalloff,
                       ov.lightShaftsFalloff);
    changed = true;
}

HeatHazeUiState MakeEmitterHeatHazeUiState(const EditorEmitterLightOverride &ov,
                                           const EditorEmitterLightOverride *baseOv)
{
    HeatHazeUiState s;
    s.enabled = ov.heatHaze;
    s.strength = ov.heatHazeStrength;
    s.radius = ov.heatHazeRadius;
    s.height = ov.heatHazeHeight;
    s.showChildren = ov.heatHaze;
    if (baseOv == nullptr)
    {
        return s;
    }
    s.hasBase = true;
    s.baseEnabled = baseOv->hasHeatHaze && baseOv->heatHaze;
    s.baseStrength = baseOv->hasHeatHazeStrength ? baseOv->heatHazeStrength : 1.0f;
    s.baseRadius = baseOv->hasHeatHazeRadius ? baseOv->heatHazeRadius : 0.75f;
    s.baseHeight = baseOv->hasHeatHazeHeight ? baseOv->heatHazeHeight : 1.5f;
    return s;
}

void ApplyHeatHazeMaskToOverride(const LightSectionEditMask &mask, const HeatHazeUiState &s,
                                 const EditorEmitterLightOverride *baseOv,
                                 EditorEmitterLightOverride &ov, bool &changed)
{
    if ((mask.edited | mask.reset) == 0u)
    {
        return;
    }
    if ((mask.edited & 1u) != 0u)
    {
        ov.heatHaze = s.enabled;
        ov.hasHeatHaze = s.enabled;
    }
    else if ((mask.reset & 1u) != 0u)
    {
        ov.heatHaze = s.enabled;
        ov.hasHeatHaze = baseOv != nullptr && baseOv->hasHeatHaze;
    }
    const bool bHasStr = baseOv != nullptr && baseOv->hasHeatHazeStrength;
    const bool bHasRad = baseOv != nullptr && baseOv->hasHeatHazeRadius;
    const bool bHasHgt = baseOv != nullptr && baseOv->hasHeatHazeHeight;
    AssignEmitterField(mask, 2u, s.strength, bHasStr, ov.hasHeatHazeStrength, ov.heatHazeStrength);
    AssignEmitterField(mask, 4u, s.radius, bHasRad, ov.hasHeatHazeRadius, ov.heatHazeRadius);
    AssignEmitterField(mask, 8u, s.height, bHasHgt, ov.hasHeatHazeHeight, ov.heatHazeHeight);
    changed = true;
}

void DrawEmitterSpotFields(EditorEmitterLightOverride &ov, const EditorEmitterLightOverride *baseOv,
                           float camYaw, float camPitch, bool &changed)
{
    bool spReset = false;
    if (EditorGuiCheckbox("emitter_light.spot", &ov.spot,
                          { baseOv && ov.spot != baseOv->spot, true, nullptr, nullptr,
                            baseOv ? &spReset : nullptr }))
    {
        ov.hasSpot = true;
        changed = true;
    }
    if (baseOv != nullptr && spReset)
    {
        ov.hasSpot = baseOv->hasSpot;
        ov.spot = baseOv->spot;
        changed = true;
    }

    if (!ov.spot)
    {
        return;
    }

    if (!ov.groupEdit)
    {
        if (EditorGuiVec3Input("emitter_light.dir", ov.dir, 0.05f, { false, true }))
        {
            NormalizeVec3(ov.dir);
            ov.hasDir = true;
            changed = true;
        }
        ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                             std::round(kEditorGuiLabelWidth * EditorGuiScale()));
        if (ImGui::Button("Aim along camera view",
                          ImVec2(EditorGuiFitButtonWidth("Aim along camera view"), 0.0f)))
        {
            const float cp = std::cos(camPitch);
            ov.dir[0] = cp * std::cos(camYaw);
            ov.dir[1] = cp * std::sin(camYaw);
            ov.dir[2] = std::sin(camPitch);
            ov.hasDir = true;
            changed = true;
        }
        ImGui::Spacing();
    }
    else
    {
        ImGui::TextDisabled("direction: geometry faces it; group sets angles only");
    }

    if (EditorGuiSliderFloat("emitter_light.angle_inner", &ov.angleInner, 0.0f, 90.0f,
                             { false, true, nullptr, "%.1f" }))
    {
        ov.angleOuter = std::max(ov.angleOuter, ov.angleInner);
        ov.hasAngles = true;
        changed = true;
    }
    if (EditorGuiSliderFloat("emitter_light.angle_outer", &ov.angleOuter, 0.0f, 90.0f,
                             { false, true, nullptr, "%.1f" }))
    {
        ov.angleInner = std::min(ov.angleInner, ov.angleOuter);
        ov.hasAngles = true;
        changed = true;
    }
}

void DrawEmitterEnabledField(EditorEmitterLightOverride &ov,
                             const EditorEmitterLightOverride *baseOv, bool &changed)
{
    const bool baseEnabled = baseOv != nullptr ? baseOv->enabled : true;
    const bool modified = baseOv != nullptr && ov.enabled != baseEnabled;
    bool enReset = false;
    if (EditorGuiCheckbox("emitter_light.enabled", &ov.enabled,
                          { modified, true, nullptr, nullptr,
                            baseOv != nullptr ? &enReset : nullptr }))
    {
        changed = true;
    }
    if (baseOv != nullptr && ResetIfClicked(ov.enabled, baseEnabled, &enReset))
    {
        changed = true;
    }
}
} // namespace

void EditorApp::DrawEmitterControlsForSelected()
{
    const EditorLight &light = m_scene.lights[size_t(m_selectedLight)];
    EditorEmitterLightOverride ov = EffectiveEmitterOverride(m_selectedLight);
    bool groupEdit = ov.groupEdit;
    if (EditorGuiCheckbox("emitter_light.group_edit", &groupEdit, { false, true }))
    {
        SetEntityLightGroupEdit(m_selectedLight, groupEdit);
        return;
    }

    const std::string baselineKey =
        groupEdit ? ov.name : (ov.name + "#" + std::to_string(light.emitterUniqueID));
    const EditorEmitterLightOverride *baseOv =
        FindBaselineOverrideForKey(m_baselineEmitterOverrides, baselineKey);
    const EditorGeneratedLightBase *genBase = nullptr;
    for (const EditorGeneratedLightBase &candidate : m_generatedLightBases)
    {
        if (candidate.uniqueID == light.emitterUniqueID && candidate.name == light.className)
        {
            genBase = &candidate;
            break;
        }
    }

    bool changed = false;
    DrawEmitterEnabledField(ov, baseOv, changed);
    DrawEmitterOffsetField(ov, baseOv, changed);
    DrawEmitterRadiusField(light, ov, baseOv, changed);
    DrawEmitterIntensityField(light, ov, baseOv, changed);
    DrawEmitterColorField(ov, baseOv, changed);
    DrawEmitterStyleField(ov, baseOv, changed);
    DrawEmitterSpotFields(ov, baseOv, m_cameraYaw, m_cameraPitch, changed);
    {
        LightShaftsUiState ls = MakeEmitterShaftsUiState(ov, baseOv, genBase);
        ApplyShaftsMaskToOverride(DrawLightShaftsSection(ls), ls, baseOv, ov, changed);
    }
    {
        HeatHazeUiState hh = MakeEmitterHeatHazeUiState(ov, baseOv);
        ApplyHeatHazeMaskToOverride(DrawHeatHazeSection(hh), hh, baseOv, ov, changed);
    }
    DrawEmitterForceRasterizeRow(ov, baseOv, changed);
    if (changed)
    {
        ApplyEntityEmitterEdit(m_selectedLight, ov);
    }
}

void EditorApp::ApplyMultiEmitterOverrideBatch(
    const std::vector<int32_t> &emitterIndices, std::vector<EditorEmitterLightOverride> &ovs,
    const std::function<void(EditorEmitterLightOverride &)> &mutator)
{
    bool anyApplied = false;
    for (size_t k = 0; k < emitterIndices.size(); ++k)
    {
        EditorEmitterLightOverride next = ovs[k];
        mutator(next);
        if (next == ovs[k])
        {
            continue;
        }
        ApplyEntityEmitterEdit(emitterIndices[k], next, false);
        anyApplied = true;
    }
    if (anyApplied)
    {
        ReapplyGeneratedLights();
    }
}

bool EditorApp::DrawMultiEmitterBasicFields(const std::vector<int32_t> &emitterIndices,
                                            std::vector<EditorEmitterLightOverride> &ovs,
                                            const MultiEmitterAggregate &agg)
{
    bool enabledVal = agg.enabled;
    if (EditorGuiCheckbox("emitter_light.enabled", &enabledVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedEnabled }))
    {
        ApplyMultiEmitterOverrideBatch(
            emitterIndices, ovs, [enabledVal](EditorEmitterLightOverride &ov) { ov.enabled = enabledVal; });
        return true;
    }

    bool hoVal = agg.hasOffset;
    if (EditorGuiCheckbox("light.has_offset", &hoVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedHasOffset }))
    {
        ApplyMultiEmitterOverrideBatch(
            emitterIndices, ovs, [hoVal](EditorEmitterLightOverride &ov) { ov.hasOffset = hoVal; });
        return true;
    }

    if (agg.anyHasOffset)
    {
        float offVal[3] = { agg.offset[0], agg.offset[1], agg.offset[2] };
        uint8_t editedOffsetAxes = 0;
        if (EditorGuiVec3Input("light.offset", offVal, 1.0f,
                               { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                 agg.mixedOffsetAxes != 0, agg.mixedOffsetAxes, &editedOffsetAxes }) &&
            editedOffsetAxes != 0)
        {
            ApplyMultiEmitterOverrideBatch(
                emitterIndices, ovs, [editedOffsetAxes, &offVal](EditorEmitterLightOverride &ov) {
                    ov.hasOffset = true;
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        if ((editedOffsetAxes & uint8_t(1u << axis)) != 0)
                        {
                            ov.offset[axis] = offVal[axis];
                        }
                    }
                });
            return true;
        }
    }

    float radiusVal = agg.radius;
    if (EditorGuiSliderFloat("emitter_light.light_radius", &radiusVal, 0.0f, 10.0f,
                             { false, true, nullptr, "%.2f", nullptr, {}, nullptr, false,
                               agg.mixedRadius }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [radiusVal](EditorEmitterLightOverride &ov) {
                                           ov.hasRadius = true;
                                           ov.radius = radiusVal;
                                       });
        return true;
    }

    float intVal = agg.intensity;
    if (EditorGuiLightPowerSlider("emitter_light.light_intensity", &intVal,
                                  { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                    agg.mixedIntensity }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [intVal](EditorEmitterLightOverride &ov) {
                                           ov.hasIntensity = true;
                                           ov.intensity = intVal;
                                       });
        return true;
    }

    float clrVal[3] = { agg.color[0], agg.color[1], agg.color[2] };
    if (EditorGuiLightColor("emitter_light.light_color", clrVal, nullptr,
                            { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                              agg.mixedColor }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [&clrVal](EditorEmitterLightOverride &ov) {
                                           ov.hasColor = true;
                                           std::copy_n(clrVal, 3, ov.color);
                                       });
        return true;
    }

    return false;
}

namespace
{

void FillEmitterStyleItems(const char *(&items)[kEditorStyleCount + 1])
{
    items[0] = "NONE";
    for (int32_t i = 0; i < kEditorStyleCount; i++)
    {
        items[i + 1] = kEditorStyleNames[i];
    }
}

void ComputeCameraAimDir(float yaw, float pitch, float outDir[3])
{
    const float cp = std::cos(pitch);
    outDir[0] = cp * std::cos(yaw);
    outDir[1] = cp * std::sin(yaw);
    outDir[2] = std::sin(pitch);
}

} // namespace

bool EditorApp::DrawMultiEmitterSpotAndRasterFields(const std::vector<int32_t> &emitterIndices,
                                                    std::vector<EditorEmitterLightOverride> &ovs,
                                                    const MultiEmitterAggregate &agg)
{
    if (agg.anySpot && agg.anyInstanceEdit)
    {
        float dirVal[3] = { agg.dir[0], agg.dir[1], agg.dir[2] };
        uint8_t editedDirAxes = 0;
        if (EditorGuiVec3Input("emitter_light.dir", dirVal, 0.05f,
                               { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                 agg.mixedDirAxes != 0, agg.mixedDirAxes, &editedDirAxes }) &&
            editedDirAxes != 0)
        {
            ApplyMultiEmitterOverrideBatch(
                emitterIndices, ovs, [editedDirAxes, &dirVal](EditorEmitterLightOverride &ov) {
                    ApplyEmitterDirectionAxes(ov, editedDirAxes, dirVal);
                });
            return true;
        }
        if (ImGui::Button("Aim along camera view"))
        {
            float camDir[3] = {};
            ComputeCameraAimDir(m_cameraYaw, m_cameraPitch, camDir);
            ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                           [&camDir](EditorEmitterLightOverride &ov) {
                                               ApplyEmitterAimDirection(ov, camDir);
                                           });
            return true;
        }
    }

    if (agg.anySpot)
    {
        float inVal = agg.angleInner;
        if (EditorGuiSliderFloat("emitter_light.angle_inner", &inVal, 0.0f, 90.0f,
                                 { false, true, nullptr, "%.1f", nullptr, {}, nullptr, false,
                                   agg.mixedAngleInner }))
        {
            ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                           [inVal](EditorEmitterLightOverride &ov) {
                                               ov.angleInner = std::clamp(inVal, 0.0f, 90.0f);
                                               ov.angleOuter = std::max(ov.angleOuter, ov.angleInner);
                                               ov.hasAngles = true;
                                           });
            return true;
        }

        float outVal = agg.angleOuter;
        if (EditorGuiSliderFloat("emitter_light.angle_outer", &outVal, 0.0f, 90.0f,
                                 { false, true, nullptr, "%.1f", nullptr, {}, nullptr, false,
                                   agg.mixedAngleOuter }))
        {
            ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                           [outVal](EditorEmitterLightOverride &ov) {
                                               ov.angleOuter = std::clamp(outVal, 0.0f, 90.0f);
                                               ov.angleInner = std::min(ov.angleInner, ov.angleOuter);
                                               ov.hasAngles = true;
                                           });
            return true;
        }
    }

    return DrawMultiEmitterEffectsAndRasterFields(emitterIndices, ovs, agg);
}

bool EditorApp::DrawMultiEmitterEffectsAndRasterFields(const std::vector<int32_t> &emitterIndices,
                                                       std::vector<EditorEmitterLightOverride> &ovs,
                                                       const MultiEmitterAggregate &agg)
{
    LightShaftsUiState lsState = MakeMultiShaftsUiState(agg);
    const LightSectionEditMask lsMask = DrawLightShaftsSection(lsState);
    if (lsMask.edited != 0u)
    {
        ApplyMultiEmitterOverrideBatch(
            emitterIndices, ovs, [&lsMask, &lsState](EditorEmitterLightOverride &ov) {
                bool dummy = false;
                ApplyShaftsMaskToOverride(lsMask, lsState, nullptr, ov, dummy);
            });
        return true;
    }

    HeatHazeUiState hhState = MakeMultiHeatHazeUiState(agg);
    const LightSectionEditMask hhMask = DrawHeatHazeSection(hhState);
    if (hhMask.edited != 0u)
    {
        ApplyMultiEmitterOverrideBatch(
            emitterIndices, ovs, [&hhMask, &hhState](EditorEmitterLightOverride &ov) {
                bool dummy = false;
                ApplyHeatHazeMaskToOverride(hhMask, hhState, nullptr, ov, dummy);
            });
        return true;
    }

    bool frVal = agg.forceRasterize;
    if (EditorGuiCheckbox("emitter_light.force_rasterize", &frVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedForceRasterize }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [frVal](EditorEmitterLightOverride &ov) {
                                           ov.forceRasterize = frVal;
                                       });
        return true;
    }
    return false;
}

void EditorApp::DrawMultiSelectedEmitterFields(const std::vector<int32_t> &emitterIndices)
{
    if (emitterIndices.empty())
    {
        return;
    }

    std::vector<EditorEmitterLightOverride> ovs;
    ovs.reserve(emitterIndices.size());
    for (int32_t idx : emitterIndices)
    {
        ovs.push_back(EffectiveEmitterOverride(idx));
    }

    const MultiEmitterAggregate agg = AggregateMultiEmitterOverrides(ovs);
    if (DrawMultiEmitterBasicFields(emitterIndices, ovs, agg))
    {
        return;
    }

    const char *styleItems[kEditorStyleCount + 1] = {};
    FillEmitterStyleItems(styleItems);
    int32_t styleIdx = agg.styleIndex;
    if (EditorGuiCombo("emitter_light.light_style", &styleIdx, styleItems, kEditorStyleCount + 1,
                       { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                         agg.mixedStyle }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [styleIdx](EditorEmitterLightOverride &ov) {
                                           ApplyEmitterStyleIndex(ov, styleIdx);
                                       });
        return;
    }

    bool spotVal = agg.spot;
    if (EditorGuiCheckbox("emitter_light.spot", &spotVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedSpot }))
    {
        ApplyMultiEmitterOverrideBatch(emitterIndices, ovs,
                                       [spotVal](EditorEmitterLightOverride &ov) {
                                           ov.hasSpot = true;
                                           ov.spot = spotVal;
                                       });
        return;
    }

    DrawMultiEmitterSpotAndRasterFields(emitterIndices, ovs, agg);
}

void EditorApp::CollectMultiLightEditTargets(MultiLightEditTargets &outTargets)
{
    for (int32_t idx : m_selectedLights)
    {
        if (idx < 0 || size_t(idx) >= m_scene.lights.size())
        {
            continue;
        }
        EditorLight &l = m_scene.lights[size_t(idx)];
        outTargets.constPtrs.push_back(&l);
        outTargets.isCustomFlags.push_back(false);
        if (l.emitterUniqueID != 0)
        {
            outTargets.emitterIndices.push_back(idx);
        }
        else
        {
            outTargets.directLightPtrs.push_back(&l);
        }
    }

    for (int32_t idx : m_selectedCustomLights)
    {
        if (idx < 0 || size_t(idx) >= m_customLights.size())
        {
            continue;
        }
        EditorLight &l = m_customLights[size_t(idx)];
        outTargets.constPtrs.push_back(&l);
        outTargets.isCustomFlags.push_back(true);
        outTargets.directLightPtrs.push_back(&l);
    }
}

void EditorApp::ApplyEmitterFieldBatch(
    const std::vector<int32_t> &emitterIndices,
    const std::function<void(EditorEmitterLightOverride &, const EditorGeneratedLightBase *)> &mutator)
{
    if (emitterIndices.empty())
    {
        return;
    }
    bool anyApplied = false;
    for (int32_t idx : emitterIndices)
    {
        const EditorEmitterLightOverride before = EffectiveEmitterOverride(idx);
        EditorEmitterLightOverride ov = before;
        const EditorLight &l = m_scene.lights[size_t(idx)];
        const EditorGeneratedLightBase *base = nullptr;
        for (const EditorGeneratedLightBase &candidate : m_generatedLightBases)
        {
            if (candidate.uniqueID == l.emitterUniqueID && candidate.name == l.className)
            {
                base = &candidate;
                break;
            }
        }
        mutator(ov, base);
        if (ov == before)
        {
            continue;
        }
        ApplyEntityEmitterEdit(idx, ov, false);
        anyApplied = true;
    }
    if (anyApplied)
    {
        ReapplyGeneratedLights();
    }
}

bool EditorApp::DrawMultiLightBasicFields(const MultiLightAggregate &agg,
                                          const MultiLightEditTargets &targets)
{
    bool enabledVal = agg.enabled;
    if (EditorGuiCheckbox("light.enabled", &enabledVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedEnabled }))
    {
        ApplyBatchLightEnabled(targets.directLightPtrs, enabledVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [enabledVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.enabled = enabledVal;
            });
        return true;
    }

    float originVal[3] = { agg.position[0], agg.position[1], agg.position[2] };
    uint8_t editedOriginAxes = 0;
    const bool originEditable = !targets.directLightPtrs.empty();
    if (EditorGuiVec3Input("light.origin", originVal, 2.0f,
                           { false, originEditable, nullptr, nullptr, nullptr, {}, nullptr, false,
                             agg.mixedPositionAxes != 0, agg.mixedPositionAxes, &editedOriginAxes }) &&
        editedOriginAxes != 0)
    {
        ApplyBatchLightOrigin(m_scene, targets.directLightPtrs, editedOriginAxes, originVal);
        return true;
    }

    bool hoVal = agg.hasOffset;
    if (EditorGuiCheckbox("light.has_offset", &hoVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedHasOffset }))
    {
        ApplyBatchLightHasOffset(m_scene, targets.directLightPtrs, hoVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [hoVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.hasOffset = hoVal;
            });
        return true;
    }

    if (agg.anyHasOffset)
    {
        float offVal[3] = { agg.offset[0], agg.offset[1], agg.offset[2] };
        uint8_t editedOffAxes = 0;
        if (EditorGuiVec3Input("light.offset", offVal, 1.0f,
                               { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                 agg.mixedOffsetAxes != 0, agg.mixedOffsetAxes, &editedOffAxes }) &&
            editedOffAxes != 0)
        {
            ApplyBatchLightOffset(m_scene, targets.directLightPtrs, editedOffAxes, offVal);
            ApplyEmitterFieldBatch(
                targets.emitterIndices,
                [editedOffAxes, &offVal](EditorEmitterLightOverride &ov,
                                         const EditorGeneratedLightBase *) {
                    ov.hasOffset = true;
                    for (int axis = 0; axis < 3; ++axis)
                    {
                        if ((editedOffAxes & uint8_t(1u << axis)) != 0)
                        {
                            ov.offset[axis] = offVal[axis];
                        }
                    }
                });
            return true;
        }
    }

    float radM = agg.radiusUnits / kEditorUnitsPerMeter;
    if (EditorGuiSliderFloat("light.radius", &radM, 0.05f, 10.0f,
                             { false, true, nullptr, "%.2f", nullptr, {}, nullptr, false,
                               agg.mixedRadius }))
    {
        ApplyBatchLightRadiusUnits(targets.directLightPtrs, radM * kEditorUnitsPerMeter);
        ApplyEmitterFieldBatch(targets.emitterIndices,
                               [radM](EditorEmitterLightOverride &ov,
                                      const EditorGeneratedLightBase *b) {
                                   const float scale =
                                       (b != nullptr && b->modelSizeMeters > 0.0f) ? b->modelSizeMeters
                                                                                   : 1.0f;
                                   ov.hasRadius = true;
                                   ov.radius = std::max(radM / scale,
                                                        0.5f / (scale * kEditorUnitsPerMeter));
                               });
        return true;
    }

    return false;
}

bool EditorApp::DrawMultiLightColorAndStyleFields(const MultiLightAggregate &agg,
                                                  const MultiLightEditTargets &targets)
{
    float powerUi = EditorLightIntensityToPower(agg.intensity);
    if (EditorGuiLightPowerSlider("light.power", &powerUi,
                                  { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                                    agg.mixedIntensity }))
    {
        const float newIntensity = EditorLightPowerToIntensity(powerUi);
        ApplyBatchLightIntensity(targets.directLightPtrs, newIntensity);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [powerUi](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *b) {
                if (b != nullptr && b->baseGain > 1e-6f)
                {
                    ov.hasIntensity = true;
                    ov.intensity = powerUi / b->baseGain;
                }
            });
        return true;
    }

    float clrVal[3] = { agg.tint[0], agg.tint[1], agg.tint[2] };
    if (EditorGuiLightColor("light.color", clrVal, nullptr,
                            { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                              agg.mixedColor }))
    {
        ApplyBatchLightTint(targets.directLightPtrs, clrVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [&clrVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.hasColor = true;
                std::copy_n(clrVal, 3, ov.color);
            });
        return true;
    }

    if (agg.emitterCount > 0)
    {
        const char *styleItems[kEditorStyleCount + 1] = {};
        FillEmitterStyleItems(styleItems);
        int32_t styleIdx = agg.styleIndex;
        if (EditorGuiCombo("light.style", &styleIdx, styleItems, kEditorStyleCount + 1,
                           { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                             agg.mixedStyle }))
        {
            ApplyBatchLightStyle(targets.directLightPtrs, (styleIdx > 0) ? (styleIdx - 1) : 0);
            ApplyEmitterFieldBatch(
                targets.emitterIndices,
                [styleIdx](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                    ApplyEmitterStyleIndex(ov, styleIdx);
                });
            return true;
        }
    }
    else
    {
        int32_t styleVal = std::max(0, agg.style);
        if (EditorGuiCombo("light.style", &styleVal, kEditorStyleNames, kEditorStyleCount,
                           { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                             agg.mixedStyle }))
        {
            ApplyBatchLightStyle(targets.directLightPtrs, styleVal);
            return true;
        }
    }

    return false;
}

namespace
{

void ApplyShaftsMaskToDirectLights(const LightSectionEditMask &mask, const LightShaftsUiState &s,
                                   const std::vector<EditorLight *> &lights)
{
    if ((mask.edited & 1u) != 0u)
    {
        ApplyBatchLightShafts(lights, s.enabled);
    }
    if ((mask.edited & 2u) != 0u)
    {
        ApplyBatchLightShaftsPower(lights, s.power);
    }
    if ((mask.edited & 4u) != 0u)
    {
        ApplyBatchLightShaftsDistance(lights, s.distance);
    }
    if ((mask.edited & 8u) != 0u)
    {
        ApplyBatchLightShaftsFalloff(lights, s.falloff);
    }
}

void ApplyHeatHazeMaskToDirectLights(const LightSectionEditMask &mask, const HeatHazeUiState &s,
                                     const std::vector<EditorLight *> &lights)
{
    if ((mask.edited & 1u) != 0u)
    {
        ApplyBatchLightHeatHaze(lights, s.enabled);
    }
    if ((mask.edited & 2u) != 0u)
    {
        ApplyBatchLightHeatHazeStrength(lights, s.strength);
    }
    if ((mask.edited & 4u) != 0u)
    {
        ApplyBatchLightHeatHazeRadius(lights, s.radius);
    }
    if ((mask.edited & 8u) != 0u)
    {
        ApplyBatchLightHeatHazeHeight(lights, s.height);
    }
}

} // namespace

bool EditorApp::DrawMultiLightSpotFields(const MultiLightAggregate &agg,
                                         const MultiLightEditTargets &targets)
{
    if (!agg.anySpot)
    {
        return false;
    }

    float dirVal[3] = { agg.direction[0], agg.direction[1], agg.direction[2] };
    uint8_t editedDirAxes = 0;
    if (EditorGuiVec3Input("light.direction", dirVal, 0.05f,
                           { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                             agg.mixedDirectionAxes != 0, agg.mixedDirectionAxes,
                             &editedDirAxes }) &&
        editedDirAxes != 0)
    {
        ApplyBatchLightDirection(targets.directLightPtrs, editedDirAxes, dirVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [editedDirAxes, &dirVal](EditorEmitterLightOverride &ov,
                                     const EditorGeneratedLightBase *) {
                ApplyEmitterDirectionAxes(ov, editedDirAxes, dirVal);
            });
        return true;
    }

    if (ImGui::Button("Aim along camera view"))
    {
        float camDir[3] = {};
        ComputeCameraAimDir(m_cameraYaw, m_cameraPitch, camDir);
        ApplyBatchLightDirection(targets.directLightPtrs, 0x7u, camDir);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [&camDir](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ApplyEmitterAimDirection(ov, camDir);
            });
        return true;
    }

    float inVal = agg.angleInner;
    if (EditorGuiSliderFloat("light.angle_inner", &inVal, 0.0f, 90.0f,
                             { false, true, nullptr, "%.1f", nullptr, {}, nullptr, false,
                               agg.mixedAngleInner }))
    {
        ApplyBatchLightAngleInner(targets.directLightPtrs, inVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [inVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.angleInner = std::clamp(inVal, 0.0f, 90.0f);
                ov.angleOuter = std::max(ov.angleOuter, ov.angleInner);
                ov.hasAngles = true;
            });
        return true;
    }

    float outVal = agg.angleOuter;
    if (EditorGuiSliderFloat("light.angle_outer", &outVal, 0.0f, 90.0f,
                             { false, true, nullptr, "%.1f", nullptr, {}, nullptr, false,
                               agg.mixedAngleOuter }))
    {
        ApplyBatchLightAngleOuter(targets.directLightPtrs, outVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [outVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.angleOuter = std::clamp(outVal, 0.0f, 90.0f);
                ov.angleInner = std::min(ov.angleInner, ov.angleOuter);
                ov.hasAngles = true;
            });
        return true;
    }

    return false;
}

bool EditorApp::DrawMultiLightEffectsFields(const MultiLightAggregate &agg,
                                            const MultiLightEditTargets &targets)
{
    LightShaftsUiState lsState = MakeMultiShaftsUiState(agg);
    const LightSectionEditMask lsMask = DrawLightShaftsSection(lsState);
    if (lsMask.edited != 0u)
    {
        ApplyShaftsMaskToDirectLights(lsMask, lsState, targets.directLightPtrs);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [&lsMask, &lsState](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                bool dummy = false;
                ApplyShaftsMaskToOverride(lsMask, lsState, nullptr, ov, dummy);
            });
        return true;
    }

    HeatHazeUiState hhState = MakeMultiHeatHazeUiState(agg);
    const LightSectionEditMask hhMask = DrawHeatHazeSection(hhState);
    if (hhMask.edited != 0u)
    {
        ApplyHeatHazeMaskToDirectLights(hhMask, hhState, targets.directLightPtrs);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [&hhMask, &hhState](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                bool dummy = false;
                ApplyHeatHazeMaskToOverride(hhMask, hhState, nullptr, ov, dummy);
            });
        return true;
    }

    bool frVal = agg.forceRasterize;
    if (EditorGuiCheckbox("light.force_rasterize", &frVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedForceRasterize }))
    {
        ApplyBatchLightForceRasterize(targets.directLightPtrs, frVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [frVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.forceRasterize = frVal;
            });
        return true;
    }

    return false;
}

void EditorApp::DrawMultiSelectedLightsInspector()
{
    SyncPrimaryLightSelection();

    MultiLightEditTargets targets;
    CollectMultiLightEditTargets(targets);

    const MultiLightAggregate agg =
        AggregateMultiLightState(targets.constPtrs, &targets.isCustomFlags);
    if (agg.count == 0)
    {
        ImGui::TextDisabled("nothing selected");
        return;
    }

    ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.55f, 0.80f, 1.0f, 1.0f));
    ImGui::Text("%zu dlights selected", agg.count);
    ImGui::PopStyleColor();
    ImGui::TextDisabled("entity: %zu   emitter: %zu   custom: %zu", agg.mapEntityCount,
                        agg.emitterCount, agg.customCount);
    ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    ImGui::TextWrapped("Differing parameters show gray '?'; editing replaces all selected.");
    ImGui::PopStyleColor();
    ImGui::Spacing();
    static constexpr const char *kMultiBtns[] = { "Clear selection", "Remove selected" };
    const int32_t multiAction = EditorGuiButtonRow(kMultiBtns, nullptr, 2);
    if (multiAction == 0)
    {
        ClearLightSelection();
        return;
    }
    if (multiAction == 1)
    {
        RemoveSelectedLights();
        return;
    }
    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();

    if (agg.allEmitters)
    {
        DrawMultiSelectedEmitterFields(targets.emitterIndices);
        return;
    }

    if (DrawMultiLightBasicFields(agg, targets) ||
        DrawMultiLightColorAndStyleFields(agg, targets))
    {
        return;
    }

    bool spotVal = agg.spot;
    if (EditorGuiCheckbox("light.spot", &spotVal,
                          { false, true, nullptr, nullptr, nullptr, {}, nullptr, false,
                            agg.mixedSpot }))
    {
        ApplyBatchLightSpot(targets.directLightPtrs, spotVal);
        ApplyEmitterFieldBatch(
            targets.emitterIndices,
            [spotVal](EditorEmitterLightOverride &ov, const EditorGeneratedLightBase *) {
                ov.hasSpot = true;
                ov.spot = spotVal;
            });
        return;
    }

    if (DrawMultiLightSpotFields(agg, targets) || DrawMultiLightEffectsFields(agg, targets))
    {
        return;
    }
}

void EditorApp::HandleEntityLightActionButton(EditorLight &light, int32_t action, bool isProtected)
{
    if (action == 0)
    {
        m_cameraPosition[0] = light.position[0] - 64.0f;
        m_cameraPosition[1] = light.position[1] - 64.0f;
        m_cameraPosition[2] = light.position[2] + 32.0f;
        return;
    }
    if (action == 1)
    {
        m_customCloning = m_selectedLight;
        m_customPlacing = false;
        m_placingSun = false;
        SetCursorMode(false);
        return;
    }
    if (action == 2)
    {
        AddCustomLight(&light, LightSpawn::Duplicate);
        m_lightTab = static_cast<int32_t>(EditorLightTab::Custom);
        return;
    }
    if (action != 3)
    {
        return;
    }
    if (isProtected && !light.enabled)
    {
        if (light.emitterUniqueID == 0u)
        {
            light.enabled = true;
            return;
        }
        EditorEmitterLightOverride ov = EffectiveEmitterOverride(m_selectedLight);
        ov.enabled = true;
        ov.groupEdit = false;
        ApplyEntityEmitterEdit(m_selectedLight, ov);
        return;
    }
    RemoveSelectedLights();
}

void EditorApp::DrawSelectedMapEntityLightSection(EditorLight &light, const EditorLight *base)
{
    if (!light.entityName.empty())
    {
        ImGui::Text("Entity: %s%s", light.entityName.c_str(),
                    light.dynamicEntity ? "  [Dynamic / Bound]" : "");
        int32_t entPartIdx = 0;
        const int32_t entIdx =
            FindLevelEntityIndexForLight(m_scene.levelEntities, light.entityName, entPartIdx);
        if (entIdx >= 0)
        {
            if (ImGui::Button("Inspect Lamp / Entity Model",
                              ImVec2(EditorGuiFitButtonWidth("Inspect Lamp / Entity Model"), 0.0f)))
            {
                SelectLevelEntityPart(entIdx, entPartIdx);
                m_editorMode = EditorMode::Material;
                m_materialTab = static_cast<int32_t>(EditorMaterialTab::Models);
            }
        }
    }
    if (!light.className.empty())
    {
        EditorGuiCheckbox("light.group_edit", &m_mapLightGroupEdit, { false, true });
        if (m_mapLightGroupEdit)
        {
            const size_t peerCount = CountMapLightsInClass(m_scene.lights, light.className);
            ImGui::TextDisabled("editing all %zu '%s' lights (origin stays per-light)", peerCount,
                                light.className.c_str());
        }
    }
    const EditorLight before = light;
    DrawDirectLightInspectorFields(light, base, m_cameraYaw, m_cameraPitch, m_scene);
    if (m_mapLightGroupEdit && !light.className.empty() && !(light == before))
    {
        PropagateMapLightClassEdit(m_scene, m_scene.lights, size_t(m_selectedLight), before);
    }
}

bool EditorApp::DrawEntityLightFilterAndSelector()
{
    DrawLightFilterBar(m_lightStatusFilter, m_lightColorFilter, &m_lightKindFilter, m_lightSearch,
                       sizeof(m_lightSearch));
    const std::vector<int32_t> filteredEntity = CollectFilteredLightIndices(
        m_scene.lights, m_lightStatusFilter, m_lightColorFilter, m_lightKindFilter, m_lightSearch);
    if (m_lightStatusFilter != 0 || m_lightColorFilter != 0 || m_lightKindFilter != 0 ||
        m_lightSearch[0] != '\0')
    {
        ImGui::TextDisabled("Showing %zu of %zu lights", filteredEntity.size(),
                            m_scene.lights.size());
    }
    if (DrawFilteredLightCombo("light.selector", m_scene.lights, filteredEntity, false,
                               m_selectedLight))
    {
        SelectLight(m_selectedLight, false);
    }

    if (m_selectedLight >= 0 && size_t(m_selectedLight) < m_scene.lights.size())
    {
        return true;
    }
    ImGui::TextDisabled("%s", m_selectedCustomLight >= 0
                                  ? "a custom light is selected (edit it in the Custom tab)"
                                  : "nothing selected");
    return false;
}

void EditorApp::DrawLightEditorEntityTab()
{
    const bool hasEntityLights = !m_scene.lights.empty();
    if (!hasEntityLights)
    {
        m_selectedLight = -1;
        m_selectedLights.clear();
        m_hoverLight = -1;
    }

    if (HasMultiLightSelection())
    {
        DrawMultiSelectedLightsInspector();
        return;
    }

    const bool ownOverride = hasEntityLights && HasOwnEmitterInstanceOverride(m_selectedLight);
    DrawEntityLightSummary(m_scene.lights, m_selectedLight, hasEntityLights, ownOverride);

    if (!hasEntityLights)
    {
        DrawGenerateLightsFromMapButton(m_regenPrompt, m_loggedRegenLayout);
        if (m_selectedCustomLight >= 0)
        {
            ImGui::Spacing();
            ImGui::TextDisabled("a custom light is selected (edit it in the Custom tab)");
        }
        return;
    }

    if (DrawRemoveAllMapLightsButton(CountMapEntityLights(m_scene.lights) > 0u))
    {
        RemoveAllMapLights();
        return;
    }
    ImGui::Spacing();

    if (!DrawEntityLightFilterAndSelector())
    {
        return;
    }

    EditorLight &light = m_scene.lights[size_t(m_selectedLight)];
    const EditorLight *base =
        BaselineMapLightAt(m_selectedLight, m_scene.lights, m_baselineMapLights);

    const bool isProtected = IsProtectedModelLight(m_scene, light, ActiveLightModels());
    const char *actionLabel =
        isProtected ? (light.enabled ? "Disable" : "Enable") : "Remove";
    const char *kEntityBtns[4] = {
        "Teleport", "Clone in world", "Clone here", actionLabel,
    };
    const int32_t entityAction = EditorGuiButtonRow(kEntityBtns, nullptr, 4);
    if (entityAction >= 0)
    {
        HandleEntityLightActionButton(light, entityAction, isProtected);
        if (entityAction == 3)
        {
            return;
        }
    }
    ImGui::Spacing();

    ImGui::PushID(m_selectedLight);
    if (light.emitterUniqueID == 0)
    {
        DrawSelectedMapEntityLightSection(light, base);
    }
    else
    {
        DrawEmitterControlsForSelected();
    }
    ImGui::PopID();
}

void EditorApp::DrawLightEditorCustomTab()
{
    static constexpr const char *kCustomBtns[] = {
        "Add light", "Add in front", "Duplicate", "Remove",
    };
    const bool customEnabled[4] = {
        true,
        true,
        !(m_selectedCustomLight < 0 || HasMultiLightSelection()),
        !(m_selectedCustomLight < 0 && m_selectedCustomLights.empty()),
    };
    const int32_t customAction = EditorGuiButtonRow(kCustomBtns, customEnabled, 4);
    if (customAction == 0)
    {
        m_customPlacing = true;
        m_customCloning = -1;
        m_placingSun = false;
        SetCursorMode(false);
    }
    else if (customAction == 1)
    {
        AddCustomLight(nullptr, LightSpawn::Camera);
    }
    else if (customAction == 2)
    {
        DuplicateSelectedLight();
    }
    else if (customAction == 3)
    {
        RemoveSelectedCustomLight();
    }
    ImGui::Spacing();

    if (HasMultiLightSelection())
    {
        DrawMultiSelectedLightsInspector();
        return;
    }

    if (m_customLights.empty())
    {
        ImGui::TextDisabled("No custom lights authored. Click 'Add light' to place one.");
        return;
    }

    if (m_selectedCustomLight < 0 || size_t(m_selectedCustomLight) >= m_customLights.size())
    {
        m_selectedCustomLight = 0;
    }

    DrawLightFilterBar(m_lightStatusFilter, m_lightColorFilter, nullptr, m_lightSearch,
                       sizeof(m_lightSearch));
    const std::vector<int32_t> filteredCustom = CollectFilteredLightIndices(
        m_customLights, m_lightStatusFilter, m_lightColorFilter, 0, m_lightSearch);
    if (m_lightStatusFilter != 0 || m_lightColorFilter != 0 || m_lightSearch[0] != '\0')
    {
        ImGui::TextDisabled("Showing %zu of %zu custom lights", filteredCustom.size(),
                            m_customLights.size());
    }
    if (DrawFilteredLightCombo("light.custom_selector", m_customLights, filteredCustom, true,
                               m_selectedCustomLight))
    {
        SelectLight(m_selectedCustomLight, true);
    }

    EditorLight &light = m_customLights[size_t(m_selectedCustomLight)];
    const EditorLight *base =
        BaselineCustomLightAt(m_selectedCustomLight, m_customLights, m_baselineCustomLights);

    ImGui::PushID(m_selectedCustomLight);
    DrawDirectLightInspectorFields(light, base, m_cameraYaw, m_cameraPitch, m_scene);
    ImGui::PopID();
}

void EditorApp::DrawSkyScopeOverrideCheckbox()
{
    bool levelScope = !m_skyGlobal;
    if (EditorGuiCheckbox("editor.level_sky_overrides", &levelScope, { false, true }))
    {
        SetSkyScope(!levelScope);
    }
}

void EditorApp::DrawLightEditorGlobalTab()
{
    DrawGlobalLightingSection(m_settings, m_baselineSettings);
    DrawGlobalTonemapSection(m_settings, m_baselineSettings);

    ImGui::Spacing();
    ImGui::Separator();
    ImGui::Spacing();
    DrawGenerateLightsFromMapButton(m_regenPrompt, m_loggedRegenLayout);
    ImGui::Spacing();
    if (DrawRemoveAllMapLightsButton(CountMapEntityLights(m_scene.lights) > 0u))
    {
        RemoveAllMapLights();
    }
    ImGui::Spacing();
}

void EditorApp::DrawLightEditorSkySunTab()
{
    DrawSkyScopeOverrideCheckbox();
    DrawGlobalSkySection(m_settings, m_baselineSettings);

    bool placeSun = false;
    DrawGlobalSunSection(m_settings, m_baselineSettings, m_sun, m_baselineSun, placeSun);
    if (placeSun)
    {
        m_placingSunBackup = m_sun;
        m_sun.enabled = true;
        if (m_sun.radiance <= 0.0f)
        {
            m_sun.radiance = kEditorSkySunRadiance;
        }
        m_placingSun = true;
        m_customPlacing = false;
        m_customCloning = -1;
        SetCursorMode(false);
    }

    DrawGlobalTimeAndNightSection(m_settings, m_baselineSettings);
    DrawGlobalCosmicAndPlanetsSection(m_settings, m_baselineSettings);
}

void EditorApp::DrawLightEditorCloudsFogTab()
{
    DrawSkyScopeOverrideCheckbox();
    DrawVolumetricCloudsSection(m_settings, m_baselineSettings);
    DrawGodRaysAndShaftsSection(m_settings, m_baselineSettings);
    DrawLevelFogSection(m_settings, m_baselineSettings);
}

void EditorApp::ResetActiveLightEditorTab()
{
    const EditorLightTab tab = static_cast<EditorLightTab>(m_lightTab);
    if (IsEditorLightSelectionTab(m_lightTab) && HasMultiLightSelection())
    {
        ResetMultiSelectedLightsToBaseline();
        return;
    }

    switch (tab)
    {
    case EditorLightTab::Entity:
        if (m_selectedLight >= 0)
        {
            ResetEntityEmitterLight(m_selectedLight);
        }
        break;
    case EditorLightTab::Custom:
        if (const EditorLight *base =
                BaselineCustomLightAt(m_selectedCustomLight, m_customLights, m_baselineCustomLights))
        {
            m_customLights[size_t(m_selectedCustomLight)] = *base;
            ClearDirtyFlagIfClean();
        }
        break;
    case EditorLightTab::Global:
        ResetEditorGlobalLightingSettings(m_settings, m_baselineSettings);
        ClearDirtyFlagIfClean();
        break;
    case EditorLightTab::SkySun:
        ResetEditorSkySunSettings(m_settings, m_baselineSettings, m_sun, m_baselineSun);
        ClearDirtyFlagIfClean();
        break;
    case EditorLightTab::CloudsFog:
        ResetEditorCloudsFogSettings(m_settings, m_baselineSettings);
        ClearDirtyFlagIfClean();
        break;
    case EditorLightTab::LocalGi:
        m_localLightVolumes = m_baselineLocalVolumes;
        if (m_selectedLocalVolume >= int32_t(m_localLightVolumes.size()))
        {
            m_selectedLocalVolume = m_localLightVolumes.empty() ? -1 : 0;
        }
        ClearDirtyFlagIfClean();
        break;
    case EditorLightTab::System:
        ResetSystemTab();
        break;
    default:
        break;
    }
}

void EditorApp::DrawLightEditorPanel()
{
    if (!EditorGuiBeginPanel("LIGHT EDITOR", float(m_clientWidth), float(m_clientHeight)))
    {
        EditorGuiEndPanel();
        return;
    }
    m_panelVisible = true;
    m_panelLeft = ImGui::GetWindowPos().x;

    DrawPanelActionBar(true);
    bool resetClicked = false;
    EditorGuiTabs(kEditorLightTabLabels, static_cast<int32_t>(EditorLightTab::Count), &m_lightTab,
                  true, &resetClicked, "Reset current tab parameters to baseline");
    if (resetClicked)
    {
        ResetActiveLightEditorTab();
    }

    EditorGuiBeginScroll("##LightScroll");
    switch (static_cast<EditorLightTab>(m_lightTab))
    {
    case EditorLightTab::Entity:
        DrawLightEditorEntityTab();
        break;
    case EditorLightTab::Custom:
        DrawLightEditorCustomTab();
        break;
    case EditorLightTab::Global:
        DrawLightEditorGlobalTab();
        break;
    case EditorLightTab::SkySun:
        DrawLightEditorSkySunTab();
        break;
    case EditorLightTab::CloudsFog:
        DrawLightEditorCloudsFogTab();
        break;
    case EditorLightTab::LocalGi:
        DrawLightEditorLocalVolumesTab();
        break;
    case EditorLightTab::System:
        DrawSystemTab();
        break;
    default:
        DrawLightEditorEntityTab();
        break;
    }
    EditorGuiEndScroll();
    EditorGuiEndPanel();
}

namespace
{

constexpr float kLvGizmoArrowUnits = 56.0f;
constexpr float kLvGizmoGrabPixels = 10.0f;

void LvAxisDir(int32_t axis, float outDir[3])
{
    outDir[0] = (axis == 0) ? 1.0f : 0.0f;
    outDir[1] = (axis == 1) ? 1.0f : 0.0f;
    outDir[2] = (axis == 2) ? 1.0f : 0.0f;
}

float LvSegDistPx(float px, float py, float x0, float y0, float x1, float y1)
{
    const float dx = x1 - x0;
    const float dy = y1 - y0;
    const float lenSq = dx * dx + dy * dy;
    if (!(lenSq > 1e-6f))
    {
        return std::hypot(px - x0, py - y0);
    }
    const float t = std::clamp(((px - x0) * dx + (py - y0) * dy) / lenSq, 0.0f, 1.0f);
    return std::hypot(px - (x0 + t * dx), py - (y0 + t * dy));
}

void DrawWireLocalAabb(ImDrawList *draw, const EditorCameraBasis &cam,
                       const EditorLocalLightVolume &vol, ImU32 color, float thickness)
{
    const float bMin[3] = {
        vol.origin[0] - vol.halfExtents[0],
        vol.origin[1] - vol.halfExtents[1],
        vol.origin[2] - vol.halfExtents[2],
    };
    const float bMax[3] = {
        vol.origin[0] + vol.halfExtents[0],
        vol.origin[1] + vol.halfExtents[1],
        vol.origin[2] + vol.halfExtents[2],
    };
    EmitClippedAabbOutline(draw, cam, bMin, bMax, color, thickness);
}

void DrawLocalVolumeActionButtons(std::vector<EditorLocalLightVolume> &vols,
                                  const EditorScene &scene, const float camPos[3],
                                  int32_t &sel, bool &touched)
{
    const float s = EditorGuiScale();
    const float halfW = (ImGui::GetContentRegionAvail().x - 6.0f * s) * 0.5f;
    if (ImGui::Button("Auto-Gen Rooms", ImVec2(halfW, 26.0f * s)))
    {
        vols = GenerateEditorLocalLightVolumes(scene);
        sel = vols.empty() ? -1 : 0;
        touched = true;
    }
    ImGui::SameLine();
    if (ImGui::Button("Add at Camera", ImVec2(halfW, 26.0f * s)) &&
        vols.size() < QR_LIGHT_VOLUME_MAX_LOCAL)
    {
        EditorLocalLightVolume added;
        char buf[32] = {};
        std::snprintf(buf, sizeof(buf), "room_%02u", unsigned(vols.size()));
        added.name = buf;
        std::copy_n(camPos, 3, added.origin);
        vols.push_back(std::move(added));
        sel = int32_t(vols.size() - 1);
        touched = true;
    }

    const bool hasSel = sel >= 0 && size_t(sel) < vols.size();
    const float thirdW = (ImGui::GetContentRegionAvail().x - 12.0f * s) / 3.0f;
    ImGui::BeginDisabled(!hasSel || vols.size() >= QR_LIGHT_VOLUME_MAX_LOCAL);
    if (ImGui::Button("Duplicate", ImVec2(thirdW, 24.0f * s)) && hasSel)
    {
        EditorLocalLightVolume copy = vols[size_t(sel)];
        copy.origin[0] += 40.0f;
        vols.push_back(std::move(copy));
        sel = int32_t(vols.size() - 1);
        touched = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(!hasSel);
    if (ImGui::Button("Delete", ImVec2(thirdW, 24.0f * s)) && hasSel)
    {
        vols.erase(vols.begin() + std::ptrdiff_t(sel));
        sel = vols.empty() ? -1 : std::min(sel, int32_t(vols.size() - 1));
        touched = true;
    }
    ImGui::EndDisabled();
    ImGui::SameLine();
    ImGui::BeginDisabled(vols.empty());
    if (ImGui::Button("Clear All", ImVec2(thirdW, 24.0f * s)))
    {
        vols.clear();
        sel = -1;
        touched = true;
    }
    ImGui::EndDisabled();
}

} // namespace

bool EditorApp::ShouldWriteLocalVolumesBlock() const
{
    if (m_runtime.hasSavedLocalVolumes)
    {
        return true;
    }
    return m_localLightVolumes != GenerateEditorLocalLightVolumes(m_scene);
}

void EditorApp::DrawLightEditorLocalVolumesTab()
{
    const float s = EditorGuiScale();
    EditorGuiSectionHeader(
        "Local 10x10x10 Volumes",
        "Up to 100 AABB room boxes per level (nearest 32 streamed into GPU slots). Saved in qray.lights.yaml (local_volumes:).");
    ImGui::Text("Authored: %zu / %d  (Active GPU cap: %d)",
                m_localLightVolumes.size(), QR_LIGHT_VOLUME_MAX_LOCAL,
                QR_LIGHT_VOLUME_MAX_ACTIVE_LOCAL);

    bool actionTouched = false;
    DrawLocalVolumeActionButtons(m_localLightVolumes, m_scene, m_cameraPosition,
                                 m_selectedLocalVolume, actionTouched);
    if (actionTouched)
    {
        m_levelTouched = true;
    }

    if (m_localLightVolumes.empty())
    {
        ImGui::Spacing();
        ImGui::TextDisabled("No local light volumes on this level.");
        return;
    }

    const float listH = std::clamp(float(m_localLightVolumes.size()) * 22.0f * s, 66.0f * s, 190.0f * s);
    if (ImGui::BeginChild("##LocalVolList", ImVec2(0.0f, listH), true))
    {
        for (size_t i = 0; i < m_localLightVolumes.size(); i++)
        {
            const EditorLocalLightVolume &vol = m_localLightVolumes[i];
            char rowLabel[128] = {};
            std::snprintf(rowLabel, sizeof(rowLabel), "%02zu: %s (%.1fx%.1fx%.1fm)%s",
                          i, vol.name.empty() ? "unnamed" : vol.name.c_str(),
                          (vol.halfExtents[0] * 2.0f) / kEditorUnitsPerMeter,
                          (vol.halfExtents[1] * 2.0f) / kEditorUnitsPerMeter,
                          (vol.halfExtents[2] * 2.0f) / kEditorUnitsPerMeter,
                          vol.enabled ? "" : " [off]");
            if (ImGui::Selectable(rowLabel, m_selectedLocalVolume == int32_t(i)))
            {
                m_selectedLocalVolume = int32_t(i);
            }
        }
    }
    ImGui::EndChild();

    if (m_selectedLocalVolume < 0 || size_t(m_selectedLocalVolume) >= m_localLightVolumes.size())
    {
        return;
    }

    EditorLocalLightVolume &sel = m_localLightVolumes[size_t(m_selectedLocalVolume)];
    EditorGuiSectionHeader("Selected Volume AABB",
                           "Drag RGB center arrows to move, or square face handles to resize single room walls.");
    if (EditorGuiCheckbox("local_volume.enabled", &sel.enabled, { false, true }))
    {
        m_levelTouched = true;
    }
    ImGui::SetCursorPosX(ImGui::GetCursorPosX() +
                         std::round(kEditorGuiLabelWidth * EditorGuiScale()));
    if (ImGui::SmallButton("Teleport Camera"))
    {
        std::copy_n(sel.origin, 3, m_cameraPosition);
    }
    ImGui::Spacing();
    if (EditorGuiVec3Input("local_volume.origin", sel.origin, 1.0f, { false, true }))
    {
        m_levelTouched = true;
    }
    if (EditorGuiVec3Input("local_volume.half_extents", sel.halfExtents, 1.0f, { false, true }))
    {
        for (float &h : sel.halfExtents)
        {
            h = std::clamp(h, 20.0f, 1280.0f);
        }
        m_levelTouched = true;
    }
}

void EditorApp::DrawSelectedLocalVolumeGizmo(ImDrawList *draw, const EditorLocalLightVolume &sel)
{
    static constexpr ImU32 kAxisCols[3] = {
        IM_COL32(255, 72, 72, 255),
        IM_COL32(72, 255, 72, 255),
        IM_COL32(72, 140, 255, 255),
    };
    float ox = 0.0f;
    float oy = 0.0f;
    if (ProjectPoint(sel.origin, ox, oy))
    {
        for (int32_t axis = 0; axis < 3; axis++)
        {
            float dir[3] = {};
            LvAxisDir(axis, dir);
            const float tip[3] = {
                sel.origin[0] + kLvGizmoArrowUnits * dir[0],
                sel.origin[1] + kLvGizmoArrowUnits * dir[1],
                sel.origin[2] + kLvGizmoArrowUnits * dir[2],
            };
            float tx = 0.0f;
            float ty = 0.0f;
            if (ProjectPoint(tip, tx, ty))
            {
                const ImU32 c = (m_hoverLocalVolumeGizmoHandle == axis)
                    ? IM_COL32(255, 220, 64, 255)
                    : kAxisCols[axis];
                draw->AddLine(ImVec2(ox, oy), ImVec2(tx, ty), c, 4.5f);
            }
        }
    }

    const float r = 5.5f * EditorGuiScale();
    for (int32_t handle = 3; handle < 9; handle++)
    {
        const int32_t axis = (handle - 3) / 2;
        const float signVal = (((handle - 3) & 1) == 0) ? 1.0f : -1.0f;
        float faceCenter[3] = { sel.origin[0], sel.origin[1], sel.origin[2] };
        faceCenter[axis] += signVal * sel.halfExtents[axis];
        float fx = 0.0f;
        float fy = 0.0f;
        if (ProjectPoint(faceCenter, fx, fy))
        {
            const ImU32 c = (m_hoverLocalVolumeGizmoHandle == handle)
                ? IM_COL32(255, 220, 64, 255)
                : kAxisCols[axis];
            draw->AddRectFilled(ImVec2(fx - r, fy - r), ImVec2(fx + r, fy + r), c, 2.0f);
        }
    }
}

void EditorApp::DrawLocalVolumesViewportExtras()
{
    if (m_choosingMode || m_editorMode != EditorMode::Light || !IsEditorLightLocalGiTab(m_lightTab) ||
        m_clientWidth == 0 || m_clientHeight == 0)
    {
        return;
    }

    ImDrawList *draw = ImGui::GetBackgroundDrawList();
    if (draw == nullptr)
    {
        return;
    }

    const EditorCameraBasis cam = CameraBasis();
    for (size_t i = 0; i < m_localLightVolumes.size(); i++)
    {
        const EditorLocalLightVolume &vol = m_localLightVolumes[i];
        const bool isSel = (m_selectedLocalVolume == int32_t(i));
        const bool isHov = (m_hoverLocalVolume == int32_t(i));
        const ImU32 idleCol = vol.enabled ? IM_COL32(56, 208, 224, 175) : IM_COL32(120, 120, 120, 110);
        const ImU32 col = isHov ? IM_COL32(255, 214, 64, 255)
                                : (isSel ? IM_COL32(255, 255, 255, 255) : idleCol);
        DrawWireLocalAabb(draw, cam, vol, col, (isSel || isHov) ? 2.4f : 1.5f);
    }

    if (m_selectedLocalVolume >= 0 && size_t(m_selectedLocalVolume) < m_localLightVolumes.size())
    {
        DrawSelectedLocalVolumeGizmo(draw, m_localLightVolumes[size_t(m_selectedLocalVolume)]);
    }
}

bool EditorApp::TryHitLocalVolumeAxisArrow(const EditorLocalLightVolume &sel, int32_t axis,
                                           const float originScreen[2], const float cursor[2],
                                           float &ioBestDist, float outDir[2],
                                           float &outPixelsPerUnit) const
{
    float dir[3] = {};
    LvAxisDir(axis, dir);
    const float tip[3] = {
        sel.origin[0] + kLvGizmoArrowUnits * dir[0],
        sel.origin[1] + kLvGizmoArrowUnits * dir[1],
        sel.origin[2] + kLvGizmoArrowUnits * dir[2],
    };
    float tx = 0.0f;
    float ty = 0.0f;
    if (!ProjectPoint(tip, tx, ty))
    {
        return false;
    }
    const float grabPx = kLvGizmoGrabPixels * EditorGuiScale();
    const float pixLen = std::hypot(tx - originScreen[0], ty - originScreen[1]);
    const float d = LvSegDistPx(cursor[0], cursor[1], originScreen[0], originScreen[1], tx, ty);
    if (!(pixLen >= 4.0f && d <= grabPx && d < ioBestDist))
    {
        return false;
    }
    ioBestDist = d;
    outDir[0] = (tx - originScreen[0]) / pixLen;
    outDir[1] = (ty - originScreen[1]) / pixLen;
    outPixelsPerUnit = pixLen / kLvGizmoArrowUnits;
    return true;
}

bool EditorApp::TryHitLocalVolumeFaceHandle(const EditorLocalLightVolume &sel, int32_t axis,
                                            int32_t sgn, const float cursor[2], float &ioBestDist,
                                            float outDir[2], float &outPixelsPerUnit) const
{
    const float signVal = (sgn == 0) ? 1.0f : -1.0f;
    float fc[3] = { sel.origin[0], sel.origin[1], sel.origin[2] };
    fc[axis] += signVal * sel.halfExtents[axis];
    float stepPt[3] = { fc[0], fc[1], fc[2] };
    stepPt[axis] += 16.0f;
    float fx = 0.0f, fy = 0.0f, sx = 0.0f, sy = 0.0f;
    if (!ProjectPoint(fc, fx, fy) || !ProjectPoint(stepPt, sx, sy))
    {
        return false;
    }
    const float grabPx = kLvGizmoGrabPixels * EditorGuiScale() * 1.2f;
    const float d = std::hypot(cursor[0] - fx, cursor[1] - fy);
    const float stepPx = std::hypot(sx - fx, sy - fy);
    if (!(stepPx >= 1.0f && d <= grabPx && d < ioBestDist))
    {
        return false;
    }
    ioBestDist = d;
    outDir[0] = (sx - fx) / stepPx;
    outDir[1] = (sy - fy) / stepPx;
    outPixelsPerUnit = stepPx / 16.0f;
    return true;
}

int32_t EditorApp::HitTestLocalVolumeGizmoHandle(float cursorX, float cursorY, float outDir[2],
                                                 float &outPixelsPerUnit) const
{
    if (m_selectedLocalVolume < 0 || size_t(m_selectedLocalVolume) >= m_localLightVolumes.size())
    {
        return -1;
    }
    const EditorLocalLightVolume &sel = m_localLightVolumes[size_t(m_selectedLocalVolume)];
    int32_t bestHandle = -1;
    float bestDist = 1e30f;
    const float cursor[2] = { cursorX, cursorY };

    float originScreen[2] = {};
    const bool hasOriginProj = ProjectPoint(sel.origin, originScreen[0], originScreen[1]);
    for (int32_t axis = 0; axis < 3; axis++)
    {
        if (hasOriginProj && TryHitLocalVolumeAxisArrow(sel, axis, originScreen, cursor, bestDist,
                                                        outDir, outPixelsPerUnit))
        {
            bestHandle = axis;
        }
        for (int32_t sgn = 0; sgn < 2; sgn++)
        {
            if (TryHitLocalVolumeFaceHandle(sel, axis, sgn, cursor, bestDist, outDir, outPixelsPerUnit))
            {
                bestHandle = 3 + axis * 2 + sgn;
            }
        }
    }
    return bestHandle;
}

void EditorApp::UpdateLocalVolumesHover()
{
    m_hoverLocalVolume = -1;
    m_hoverLocalVolumeGizmoHandle = -1;
    if (m_showPanel && m_ui.WantsMouse())
    {
        return;
    }
    if (m_localVolumeGizmoDragging)
    {
        m_hoverLocalVolumeGizmoHandle = m_localVolumeGizmoHandle;
        return;
    }
    float dir2[2] = {};
    float ppu = 0.0f;
    m_hoverLocalVolumeGizmoHandle = HitTestLocalVolumeGizmoHandle(m_ui.MouseX(), m_ui.MouseY(), dir2, ppu);
    if (m_hoverLocalVolumeGizmoHandle >= 0)
    {
        return;
    }
    float rayDir[3] = {};
    if (CursorDirection(rayDir))
    {
        float dist = 0.0f;
        m_hoverLocalVolume = PickLocalLightVolume(m_localLightVolumes, m_cameraPosition, rayDir, dist);
    }
}

bool EditorApp::BeginLocalVolumeGizmoDrag(float cursorX, float cursorY)
{
    float dir2[2] = {};
    float ppu = 0.0f;
    const int32_t handle = HitTestLocalVolumeGizmoHandle(cursorX, cursorY, dir2, ppu);
    if (handle < 0 || m_selectedLocalVolume < 0 ||
        size_t(m_selectedLocalVolume) >= m_localLightVolumes.size())
    {
        return false;
    }
    const EditorLocalLightVolume &sel = m_localLightVolumes[size_t(m_selectedLocalVolume)];
    m_localVolumeGizmoDragging = true;
    m_localVolumeGizmoHandle = handle;
    m_localVolumeGizmoStart[0] = cursorX;
    m_localVolumeGizmoStart[1] = cursorY;
    m_localVolumeGizmoDirection[0] = dir2[0];
    m_localVolumeGizmoDirection[1] = dir2[1];
    m_localVolumeGizmoPixelsPerUnit = ppu;
    std::copy_n(sel.origin, 3, m_localVolumeGizmoBackupOrigin);
    std::copy_n(sel.halfExtents, 3, m_localVolumeGizmoBackupHalf);
    return true;
}

void EditorApp::UpdateLocalVolumeGizmoDrag(float cursorX, float cursorY)
{
    if (!m_localVolumeGizmoDragging || m_selectedLocalVolume < 0 ||
        size_t(m_selectedLocalVolume) >= m_localLightVolumes.size() ||
        !(m_localVolumeGizmoPixelsPerUnit > 0.0f))
    {
        return;
    }
    const float px = (cursorX - m_localVolumeGizmoStart[0]) * m_localVolumeGizmoDirection[0] +
                     (cursorY - m_localVolumeGizmoStart[1]) * m_localVolumeGizmoDirection[1];
    const float delta = std::round(px / m_localVolumeGizmoPixelsPerUnit);
    EditorLocalLightVolume &sel = m_localLightVolumes[size_t(m_selectedLocalVolume)];
    if (m_localVolumeGizmoHandle < 3)
    {
        std::copy_n(m_localVolumeGizmoBackupOrigin, 3, sel.origin);
        sel.origin[m_localVolumeGizmoHandle] += delta;
        return;
    }

    const int32_t axis = (m_localVolumeGizmoHandle - 3) / 2;
    const float signVal = (((m_localVolumeGizmoHandle - 3) & 1) == 0) ? 1.0f : -1.0f;
    const float fixedWall =
        m_localVolumeGizmoBackupOrigin[axis] - signVal * m_localVolumeGizmoBackupHalf[axis];
    const float rawMovingWall =
        m_localVolumeGizmoBackupOrigin[axis] + signVal * m_localVolumeGizmoBackupHalf[axis] + delta;
    const float span = std::clamp((rawMovingWall - fixedWall) * signVal, 40.0f, 2560.0f);
    const float clampedWall = fixedWall + signVal * span;
    sel.origin[axis] = 0.5f * (fixedWall + clampedWall);
    sel.halfExtents[axis] = 0.5f * span;
}

void EditorApp::FinishLocalVolumeGizmoDrag(bool kept)
{
    if (!m_localVolumeGizmoDragging)
    {
        return;
    }
    m_localVolumeGizmoDragging = false;
    if (!kept && m_selectedLocalVolume >= 0 &&
        size_t(m_selectedLocalVolume) < m_localLightVolumes.size())
    {
        EditorLocalLightVolume &sel = m_localLightVolumes[size_t(m_selectedLocalVolume)];
        std::copy_n(m_localVolumeGizmoBackupOrigin, 3, sel.origin);
        std::copy_n(m_localVolumeGizmoBackupHalf, 3, sel.halfExtents);
    }
    else if (kept)
    {
        m_levelTouched = true;
    }
}

bool EditorApp::TryPickLocalVolumeViewport(float cursorX, float cursorY)
{
    (void)cursorX;
    (void)cursorY;
    float rayDir[3] = {};
    if (!CursorDirection(rayDir))
    {
        return false;
    }
    float dist = 0.0f;
    const int32_t hit = PickLocalLightVolume(m_localLightVolumes, m_cameraPosition, rayDir, dist);
    m_selectedLocalVolume = hit;
    return hit >= 0;
}
