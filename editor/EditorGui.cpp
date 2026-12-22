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

#include "EditorGui.h"

#include "EditorFieldCatalog.h"
#include "Scene.h"

#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstring>
#include <limits>
#include <numeric>
#include <unordered_map>
#include <vector>

namespace
{

float g_uiScale = 1.0f;
bool g_iconFontLoaded = false;

constexpr const char *kFaRotateLeft = "\xEF\x8B\xAA";
constexpr const char *kFaCopy = "\xEF\x83\x85";
constexpr const char *kFaPaste = "\xEF\x83\xAA";
constexpr const char *kFaTrash = "\xEF\x87\xB8";
constexpr const char *kFaEyedropper = "\xEF\x87\xBB";
constexpr const char *kFaDrawPolygon = "\xEF\x97\xAE";
constexpr const char *kFaPaintbrush = "\xEF\x87\xBC";
constexpr const char *kFaWandSparkles = "\xEF\x9C\xAB";
constexpr const char *kFaSmog = "\xEF\x9D\x9F";
constexpr const char *kFaWaveSquare = "\xEF\xA0\xBE";
constexpr const char *kFaLightbulb = "\xEF\x83\xAB";
constexpr const char *kFaArrowUp = "\xEF\x81\xA2";
constexpr const char *kFaArrowDown = "\xEF\x81\xA3";
constexpr const char *kFaFolderOpen = "\xEF\x81\xBC";
constexpr const char *kFaFloppyDisk = "\xEF\x83\x87";
constexpr const char *kFaBolt = "\xEF\x83\xA7";
constexpr const char *kFaPlug = "\xEF\x87\xA6";

float Scaled(float px)
{
    return std::round(px * g_uiScale);
}

ImVec4 ColorU8(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    return ImVec4(float(r) / 255.0f, float(g) / 255.0f, float(b) / 255.0f, float(a) / 255.0f);
}

ImU32 ColorImU32(uint8_t r, uint8_t g, uint8_t b, uint8_t a = 255)
{
    return IM_COL32(r, g, b, a);
}

void ShowTooltip(const char *tooltip, bool allowWhenDisabled = false)
{
    const ImGuiHoveredFlags flags =
        ImGuiHoveredFlags_DelayShort |
        (allowWhenDisabled ? ImGuiHoveredFlags_AllowWhenDisabled : ImGuiHoveredFlags_None);
    if (tooltip == nullptr || tooltip[0] == '\0' || !ImGui::IsItemHovered(flags))
    {
        return;
    }

    ImGui::BeginTooltip();
    ImGui::PushTextWrapPos(Scaled(340.0f));
    ImGui::TextUnformatted(tooltip);
    ImGui::PopTextWrapPos();
    ImGui::EndTooltip();
}

void ReportItemRect(const EditorGuiRowOpts &opts)
{
    if (opts.logRect && opts.rectName != nullptr && opts.rectName[0] != '\0')
    {
        opts.logRect(opts.rectName);
    }
}

std::string MakeIconButtonLabel(const char *faGlyph, const char *fallbackAscii, const char *idSuffix)
{
    std::string label = g_iconFontLoaded ? faGlyph : fallbackAscii;
    label += idSuffix;
    return label;
}

bool IconButton(const char *faGlyph, const char *fallbackAscii, const char *idSuffix, ImVec2 size,
                ImVec4 textColor, const char *tooltip, bool allowWhenDisabled = false)
{
    const std::string label = MakeIconButtonLabel(faGlyph, fallbackAscii, idSuffix);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding,
                        ImVec2(0.0f, ImGui::GetStyle().FramePadding.y));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Text, textColor);
    const bool clicked = ImGui::Button(label.c_str(), size);
    ImGui::PopStyleColor();
    ImGui::PopStyleVar(2);
    ShowTooltip(tooltip, allowWhenDisabled);
    return clicked;
}

struct TwoColumnRowLayout
{
    float startX = 0.0f;
    float controlWidth = 0.0f;
    float resetX = 0.0f;
    float resetSize = 0.0f;
};

EditorGuiRowOpts ResolveRowOpts(const char *id, const EditorGuiRowOpts &opts)
{
    EditorGuiRowOpts resolved = opts;
    resolved.tooltip = EditorFieldDescription(id, opts.tooltip);
    return resolved;
}

TwoColumnRowLayout BeginTwoColumnRow(const char *id, const EditorGuiRowOpts &opts,
                                     float rightReserve)
{
    const float startX = ImGui::GetCursorPosX();
    const float availW = EditorGuiRowAvailWidth();
    const float labelWidth = Scaled(kEditorGuiLabelWidth);
    const float resetSize = EditorGuiIconButtonSize();
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    const float controlWidth =
        std::max(Scaled(48.0f), availW - labelWidth - resetSize - rightReserve - spacingX);
    const float resetX = startX + availW - resetSize;

    ImGui::AlignTextToFramePadding();
    if (!opts.enabled)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(130, 140, 152));
    }
    else if (opts.changed)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(232, 200, 118));
    }

    const char *displayName = EditorFieldDisplayName(id);
    const char *description = EditorFieldDescription(id, opts.tooltip);
    const float maxLabelW = std::max(Scaled(24.0f), labelWidth - spacingX);
    const std::string shownLabel = EditorGuiEllipsize(displayName, maxLabelW);
    const bool labelTruncated = (displayName[0] != '\0' && shownLabel != displayName);
    ImGui::TextUnformatted(shownLabel.c_str());
    if (!opts.enabled || opts.changed)
    {
        ImGui::PopStyleColor();
    }
    if (labelTruncated)
    {
        std::string tip = displayName;
        if (description != nullptr && description[0] != '\0')
        {
            tip += "\n";
            tip += description;
        }
        ShowTooltip(tip.c_str(), true);
    }
    else
    {
        ShowTooltip(description, true);
    }

    ImGui::SameLine(startX + labelWidth);
    ImGui::SetNextItemWidth(controlWidth);
    return TwoColumnRowLayout{ startX, controlWidth, resetX, resetSize };
}

void EndTwoColumnRow(const char *id, const EditorGuiRowOpts &opts, const TwoColumnRowLayout &layout)
{
    ReportItemRect(opts);
    ShowTooltip(opts.tooltip, true);

    ImGui::SameLine(layout.resetX);
    if (opts.resetClicked != nullptr)
    {
        if (EditorGuiResetButton(id, opts.changed && opts.enabled))
        {
            *opts.resetClicked = true;
        }
    }
    else
    {
        ImGui::Dummy(ImVec2(layout.resetSize, layout.resetSize));
    }
}

void ApplyPalette(ImGuiStyle &style)
{
    style.Colors[ImGuiCol_Text] = ColorU8(234, 238, 244);
    style.Colors[ImGuiCol_TextDisabled] = ColorU8(132, 140, 152);
    style.Colors[ImGuiCol_WindowBg] = ColorU8(17, 21, 27, 236);
    style.Colors[ImGuiCol_ChildBg] = ColorU8(15, 19, 25, 0);
    style.Colors[ImGuiCol_PopupBg] = ColorU8(22, 27, 35, 246);
    style.Colors[ImGuiCol_Border] = ColorU8(64, 76, 94, 185);
    style.Colors[ImGuiCol_FrameBg] = ColorU8(32, 39, 49, 225);
    style.Colors[ImGuiCol_FrameBgHovered] = ColorU8(45, 56, 72, 240);
    style.Colors[ImGuiCol_FrameBgActive] = ColorU8(56, 74, 98, 255);
    style.Colors[ImGuiCol_TitleBg] = ColorU8(20, 26, 34, 255);
    style.Colors[ImGuiCol_TitleBgActive] = ColorU8(26, 35, 48, 255);
    style.Colors[ImGuiCol_MenuBarBg] = ColorU8(20, 26, 34, 248);
    style.Colors[ImGuiCol_CheckMark] = ColorU8(102, 178, 255);
    style.Colors[ImGuiCol_SliderGrab] = ColorU8(78, 146, 224);
    style.Colors[ImGuiCol_SliderGrabActive] = ColorU8(112, 178, 250);
    style.Colors[ImGuiCol_Button] = ColorU8(40, 50, 64, 235);
    style.Colors[ImGuiCol_ButtonHovered] = ColorU8(56, 76, 102, 245);
    style.Colors[ImGuiCol_ButtonActive] = ColorU8(68, 98, 134, 255);
    style.Colors[ImGuiCol_Header] = ColorU8(50, 74, 104, 210);
    style.Colors[ImGuiCol_HeaderHovered] = ColorU8(64, 96, 134, 235);
    style.Colors[ImGuiCol_HeaderActive] = ColorU8(78, 118, 166, 255);
    style.Colors[ImGuiCol_Separator] = ColorU8(66, 78, 96, 160);
    style.Colors[ImGuiCol_ScrollbarBg] = ColorU8(18, 22, 28, 160);
    style.Colors[ImGuiCol_ScrollbarGrab] = ColorU8(64, 78, 96, 210);
    style.Colors[ImGuiCol_ScrollbarGrabHovered] = ColorU8(86, 104, 128, 235);
    style.Colors[ImGuiCol_ScrollbarGrabActive] = ColorU8(104, 130, 164, 255);
}

bool ContainsCaseInsensitive(const char *haystack, const char *needle)
{
    if (needle == nullptr || needle[0] == '\0')
    {
        return true;
    }

    if (haystack == nullptr)
    {
        return false;
    }

    const size_t nLen = std::strlen(needle);
    for (const char *p = haystack; *p != '\0'; ++p)
    {
        size_t i = 0;
        while (i < nLen && p[i] != '\0' &&
               std::tolower(static_cast<unsigned char>(p[i])) ==
                   std::tolower(static_cast<unsigned char>(needle[i])))
        {
            ++i;
        }
        if (i == nLen)
        {
            return true;
        }
    }

    return false;
}

void ColorToHex(const float rgb[3], char outHex[8])
{
    const auto byteOf = [](float v) {
        return static_cast<int>(std::lround(std::clamp(v, 0.0f, 1.0f) * 255.0f)) & 0xff;
    };
    std::snprintf(outHex, 8, "%02X%02X%02X", byteOf(rgb[0]), byteOf(rgb[1]), byteOf(rgb[2]));
}

bool HexToColor(const char *text, float outRgb[3])
{
    const char *src = text[0] == '#' ? text + 1 : text;
    if (std::strlen(src) != 6)
    {
        return false;
    }

    unsigned int r = 0;
    unsigned int g = 0;
    unsigned int b = 0;
    if (std::sscanf(src, "%02x%02x%02x", &r, &g, &b) != 3)
    {
        return false;
    }

    outRgb[0] = float(r) / 255.0f;
    outRgb[1] = float(g) / 255.0f;
    outRgb[2] = float(b) / 255.0f;
    return true;
}

float KelvinColorDistSq(float kelvin, const float targetRgb[3])
{
    float curve[3] = {};
    EditorKelvinToRgb(kelvin, curve);
    const float dr = curve[0] - targetRgb[0];
    const float dg = curve[1] - targetRgb[1];
    const float db = curve[2] - targetRgb[2];
    return dr * dr + dg * dg + db * db;
}

EditorLightColorMode ResolveLightColorMode(ImGuiID modeKey, const float rgb[3], bool mixed,
                                           EditorLightColorMode *callerMode)
{
    if (callerMode != nullptr)
    {
        return *callerMode;
    }
    ImGuiStorage *storage = ImGui::GetStateStorage();
    const int stored = storage->GetInt(modeKey, -1);
    if (stored == int(EditorLightColorMode::Kelvin) || stored == int(EditorLightColorMode::Rgb))
    {
        return static_cast<EditorLightColorMode>(stored);
    }
    const EditorLightColorMode initial =
        (mixed || rgb == nullptr || EditorIsNearKelvinColor(rgb)) ? EditorLightColorMode::Kelvin
                                                                   : EditorLightColorMode::Rgb;
    storage->SetInt(modeKey, int(initial));
    return initial;
}

ImU32 KelvinStopColorU32(float kelvin, uint8_t alpha)
{
    float rgb[3] = {};
    EditorKelvinToRgb(kelvin, rgb);
    const auto toByte = [](float v) {
        return uint8_t(std::clamp(std::lround(v * 255.0f), 0l, 255l));
    };
    return IM_COL32(toByte(rgb[0]), toByte(rgb[1]), toByte(rgb[2]), alpha);
}

void DrawKelvinSpectrumBar(ImDrawList *drawList, ImVec2 rMin, ImVec2 rMax, bool enabled)
{
    if (drawList == nullptr || rMax.x <= rMin.x + 4.0f || rMax.y <= rMin.y + Scaled(3.0f))
    {
        return;
    }

    static constexpr float kStops[] = {
        1000.0f, 2000.0f, 3500.0f, 6500.0f, 9000.0f, 12000.0f,
    };
    const float xStart = rMin.x + 2.0f;
    const float xSpan = (rMax.x - 2.0f) - xStart;
    const float y0 = rMax.y - Scaled(3.0f);
    const float y1 = rMax.y - 1.0f;
    const float kSpan = kEditorLightKelvinMax - kEditorLightKelvinMin;
    const uint8_t alpha = enabled ? 210u : 110u;

    for (size_t i = 0; i + 1 < std::size(kStops); ++i)
    {
        const float f0 = (kStops[i] - kEditorLightKelvinMin) / kSpan;
        const float f1 = (kStops[i + 1] - kEditorLightKelvinMin) / kSpan;
        const float sx0 = xStart + f0 * xSpan;
        const float sx1 = xStart + f1 * xSpan;
        const ImU32 colL = KelvinStopColorU32(kStops[i], alpha);
        const ImU32 colR = KelvinStopColorU32(kStops[i + 1], alpha);
        drawList->AddRectFilledMultiColor(ImVec2(sx0, y0), ImVec2(sx1, y1), colL, colR, colR, colL);
    }
}

void DrawKelvinSwatchPreview(const float rgb[3], float swatchSize, bool mixed)
{
    const ImVec4 swatchCol =
        mixed ? ImVec4(0.24f, 0.26f, 0.30f, 1.0f) : ImVec4(rgb[0], rgb[1], rgb[2], 1.0f);
    ImGui::ColorButton("##kswatch", swatchCol,
                       ImGuiColorEditFlags_NoPicker | ImGuiColorEditFlags_NoDragDrop |
                           ImGuiColorEditFlags_Float,
                       ImVec2(swatchSize, swatchSize));
    if (mixed)
    {
        const ImVec2 rMin = ImGui::GetItemRectMin();
        const ImVec2 rMax = ImGui::GetItemRectMax();
        const ImVec2 qSz = ImGui::CalcTextSize("?");
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(std::round(0.5f * (rMin.x + rMax.x - qSz.x)),
                   std::round(0.5f * (rMin.y + rMax.y - qSz.y))),
            ColorImU32(170, 178, 190, 255), "?");
    }
    if (ImGui::IsItemHovered(ImGuiHoveredFlags_DelayShort | ImGuiHoveredFlags_AllowWhenDisabled))
    {
        if (mixed)
        {
            ImGui::SetTooltip("Mixed colors");
        }
        else
        {
            char hex[8] = {};
            ColorToHex(rgb, hex);
            ImGui::SetTooltip("%.0f K (#%s)", double(EditorRgbToKelvin(rgb)), hex);
        }
    }
}

bool DrawKelvinLightControls(float rgb[3], float controlWidth, const EditorGuiRowOpts &opts)
{
    const float swatchSize = ImGui::GetFrameHeight();
    DrawKelvinSwatchPreview(rgb, swatchSize, opts.mixed);

    ImGui::SameLine();
    const float sliderW =
        std::max(Scaled(48.0f), controlWidth - swatchSize - ImGui::GetStyle().ItemSpacing.x);
    ImGui::SetNextItemWidth(sliderW);

    float editVal = opts.mixed ? (kEditorLightKelvinMin - 110.0f) : EditorRgbToKelvin(rgb);
    if (opts.mixed)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(148, 156, 168));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ColorU8(96, 104, 116, 180));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ColorU8(120, 130, 145, 220));
    }
    const bool edited = ImGui::SliderFloat("##kelvin", &editVal, kEditorLightKelvinMin,
                                           kEditorLightKelvinMax, opts.mixed ? "?" : "%.0f K",
                                           ImGuiSliderFlags_AlwaysClamp);
    if (opts.mixed)
    {
        ImGui::PopStyleColor(3);
    }
    DrawKelvinSpectrumBar(ImGui::GetWindowDrawList(), ImGui::GetItemRectMin(),
                          ImGui::GetItemRectMax(), opts.enabled);
    if (edited)
    {
        EditorKelvinToRgb(editVal, rgb);
    }
    ReportItemRect(opts);
    ShowTooltip(opts.tooltip, true);
    return edited;
}

bool DrawLightColorModeButton(EditorLightColorMode mode, float toggleX, float toggleW)
{
    ImGui::SameLine(toggleX);
    const char *btnLabel = mode == EditorLightColorMode::Kelvin ? "K##clrmode" : "RGB##clrmode";
    const bool clicked = ImGui::Button(btnLabel, ImVec2(toggleW, 0.0f));
    const char *tip = mode == EditorLightColorMode::Kelvin
                          ? "Color mode: Kelvin temperature (click to switch to RGB)"
                          : "Color mode: RGB (click to switch to Kelvin)";
    ShowTooltip(tip, true);
    return clicked;
}

} // namespace

void EditorKelvinToRgb(float kelvin, float outRgb[3])
{
    if (outRgb == nullptr)
    {
        return;
    }

    const float clamped = std::clamp(kelvin, 1000.0f, 40000.0f);
    const double t = double(clamped) / 100.0;
    constexpr double kPivot = 65.0;
    const double gLoPivot = 99.4708025861 * std::log(kPivot) - 161.1195681661;
    const double bLoPivot = 138.5177312231 * std::log(kPivot - 10.0) - 305.0447927307;
    const double rHiPivot = 329.698727446 * std::pow(kPivot - 60.0, -0.1332047592);
    const double gHiPivot = 288.1221695283 * std::pow(kPivot - 60.0, -0.0755148492);

    double r = 1.0;
    double g = 1.0;
    double b = 1.0;
    if (t <= kPivot)
    {
        r = 1.0;
        g = (99.4708025861 * std::log(t) - 161.1195681661) / gLoPivot;
        b = (t <= 19.0) ? 0.0
                        : ((138.5177312231 * std::log(t - 10.0) - 305.0447927307) / bLoPivot);
    }
    else
    {
        r = (329.698727446 * std::pow(t - 60.0, -0.1332047592)) / rHiPivot;
        g = (288.1221695283 * std::pow(t - 60.0, -0.0755148492)) / gHiPivot;
        b = 1.0;
    }

    outRgb[0] = std::clamp(float(r), 0.0f, 1.0f);
    outRgb[1] = std::clamp(float(g), 0.0f, 1.0f);
    outRgb[2] = std::clamp(float(b), 0.0f, 1.0f);
}

float EditorRgbToKelvin(const float rgb[3])
{
    if (rgb == nullptr)
    {
        return kEditorLightKelvinDefault;
    }

    const float maxC = std::max({ rgb[0], rgb[1], rgb[2] });
    if (!(maxC > 1.0e-6f))
    {
        return kEditorLightKelvinDefault;
    }

    const float nr[3] = {
        std::clamp(rgb[0] / maxC, 0.0f, 1.0f),
        std::clamp(rgb[1] / maxC, 0.0f, 1.0f),
        std::clamp(rgb[2] / maxC, 0.0f, 1.0f),
    };

    float bestK = kEditorLightKelvinDefault;
    float bestD = (std::numeric_limits<float>::max)();
    for (int i = 0; i <= 44; ++i)
    {
        const float k = kEditorLightKelvinMin + float(i) * 250.0f;
        const float d = KelvinColorDistSq(k, nr);
        if (d < bestD)
        {
            bestD = d;
            bestK = k;
        }
    }

    float lo = std::max(kEditorLightKelvinMin, bestK - 250.0f);
    float hi = std::min(kEditorLightKelvinMax, bestK + 250.0f);
    constexpr float kPhi = 0.61803398875f;
    for (int iter = 0; iter < 28; ++iter)
    {
        const float span = hi - lo;
        const float x1 = hi - kPhi * span;
        const float x2 = lo + kPhi * span;
        if (KelvinColorDistSq(x1, nr) < KelvinColorDistSq(x2, nr))
        {
            hi = x2;
        }
        else
        {
            lo = x1;
        }
    }
    return 0.5f * (lo + hi);
}

bool EditorIsNearKelvinColor(const float rgb[3])
{
    if (rgb == nullptr)
    {
        return false;
    }
    const float k = EditorRgbToKelvin(rgb);
    float curve[3] = {};
    EditorKelvinToRgb(k, curve);
    const float dr = rgb[0] - curve[0];
    const float dg = rgb[1] - curve[1];
    const float db = rgb[2] - curve[2];
    return (dr * dr + dg * dg + db * db) <= (0.08f * 0.08f);
}

void EditorGuiApplyStyle(float displayWidth, float displayHeight)
{
    if (displayHeight >= 1800.0f || displayWidth >= 3200.0f)
    {
        g_uiScale = 1.45f;
    }
    else if (displayHeight >= 1300.0f || displayWidth >= 2300.0f)
    {
        g_uiScale = 1.20f;
    }
    else
    {
        g_uiScale = 1.0f;
    }

    ImGui::GetIO().FontGlobalScale = g_uiScale * (19.0f / 17.0f);

    ImGuiStyle &style = ImGui::GetStyle();
    style.WindowRounding = Scaled(5.0f);
    style.ChildRounding = Scaled(4.0f);
    style.FrameRounding = Scaled(3.0f);
    style.TabRounding = Scaled(3.0f);
    style.PopupRounding = Scaled(4.0f);
    style.ScrollbarRounding = Scaled(4.0f);
    style.GrabRounding = Scaled(2.0f);
    style.WindowBorderSize = 1.0f;
    style.FrameBorderSize = 1.0f;
    style.PopupBorderSize = 1.0f;
    style.WindowPadding = ImVec2(Scaled(12.0f), Scaled(10.0f));
    style.FramePadding = ImVec2(Scaled(8.0f), Scaled(4.0f));
    style.ItemSpacing = ImVec2(Scaled(8.0f), Scaled(6.0f));
    style.ItemInnerSpacing = ImVec2(Scaled(6.0f), Scaled(4.0f));
    style.ButtonTextAlign = ImVec2(0.5f, 0.5f);
    style.ScrollbarSize = Scaled(12.0f);
    style.GrabMinSize = Scaled(10.0f);
    ApplyPalette(style);
}

float EditorGuiScale()
{
    return g_uiScale;
}

float EditorGuiIconButtonSize()
{
    return std::max(Scaled(kEditorGuiResetSize), ImGui::GetFrameHeight());
}

void DrawCameraIcon(ImDrawList *drawList, ImVec2 bMin, ImVec2 bMax, ImU32 color)
{
    const float w = bMax.x - bMin.x;
    const float h = bMax.y - bMin.y;
    const float s = std::min(w, h);
    const float cx = 0.5f * (bMin.x + bMax.x);
    const float cy = 0.5f * (bMin.y + bMax.y);
    const float u = s * 0.042f;
    const float t = std::max(1.2f, 1.35f * g_uiScale);

    // Top viewfinder bump.
    drawList->AddQuad(ImVec2(cx - 2.4f * u, cy - 6.2f * u),
                      ImVec2(cx + 2.4f * u, cy - 6.2f * u),
                      ImVec2(cx + 3.6f * u, cy - 3.8f * u),
                      ImVec2(cx - 3.6f * u, cy - 3.8f * u), color, t);
    // Camera body outline.
    drawList->AddRect(ImVec2(cx - 7.2f * u, cy - 3.8f * u),
                      ImVec2(cx + 7.2f * u, cy + 5.8f * u), color, 2.0f * u, 0, t);
    // Center lens ring and top-right indicator dot.
    drawList->AddCircle(ImVec2(cx, cy + 1.0f * u), std::max(2.0f, 3.0f * u), color, 16, t);
    drawList->AddCircleFilled(ImVec2(cx + 4.7f * u, cy - 1.6f * u), std::max(1.0f, 0.9f * u), color, 8);
}

bool EditorGuiCameraButton(const char *id, const char *tooltip, bool enabled)
{
    const float sz = EditorGuiIconButtonSize();
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(40, 50, 64, 235));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(56, 76, 102, 245));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ColorU8(68, 98, 134, 255));
    const bool clicked = ImGui::Button(id != nullptr ? id : "##camera", ImVec2(sz, sz));
    const ImVec2 bMin = ImGui::GetItemRectMin();
    const ImVec2 bMax = ImGui::GetItemRectMax();
    DrawCameraIcon(ImGui::GetWindowDrawList(), bMin, bMax,
                   enabled ? ColorImU32(220, 230, 242) : ColorImU32(112, 120, 132));
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    ImGui::EndDisabled();
    ShowTooltip(tooltip, true);
    return clicked;
}

float EditorGuiFitButtonWidth(const char *label, float minUnscaledWidth)
{
    const float textW =
        (label != nullptr) ? ImGui::CalcTextSize(label, nullptr, true).x : 0.0f;
    const float needed =
        textW + ImGui::GetStyle().FramePadding.x * 2.0f + Scaled(8.0f);
    return std::max(Scaled(minUnscaledWidth), needed);
}

float EditorGuiComboWidth(const char *const *items, int32_t itemCount, float minUnscaledWidth)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    float maxTextW = 0.0f;
    if (items != nullptr)
    {
        for (int32_t i = 0; i < itemCount; ++i)
        {
            if (items[i] != nullptr)
            {
                maxTextW =
                    std::max(maxTextW, ImGui::CalcTextSize(items[i], nullptr, true).x);
            }
        }
    }
    const float needed =
        maxTextW + style.FramePadding.x * 2.0f + ImGui::GetFrameHeight() + Scaled(8.0f);
    return std::max(Scaled(minUnscaledWidth), needed);
}

float EditorGuiBlockActionsWidth(bool canRemove)
{
    const float btnSize = EditorGuiIconButtonSize();
    const int32_t count = canRemove ? 3 : 2;
    return float(count) * btnSize + float(count - 1) * ImGui::GetStyle().ItemSpacing.x;
}

float EditorGuiRowAvailWidth()
{
    ImGuiWindow *window = ImGui::GetCurrentWindow();
    const float reserve = (window != nullptr && window->ScrollbarY) ? Scaled(6.0f) : 0.0f;
    return std::max(Scaled(80.0f), ImGui::GetContentRegionAvail().x - reserve);
}

std::string EditorGuiEllipsize(const char *text, float maxWidth)
{
    if (text == nullptr || text[0] == '\0')
    {
        return {};
    }
    if (ImGui::CalcTextSize(text).x <= maxWidth)
    {
        return text;
    }
    std::string trimmed = text;
    const float ellipsisW = ImGui::CalcTextSize("...").x;
    if (maxWidth <= ellipsisW)
    {
        return "...";
    }
    while (!trimmed.empty() &&
           ImGui::CalcTextSize((trimmed + "...").c_str()).x > maxWidth)
    {
        while (!trimmed.empty() && (static_cast<unsigned char>(trimmed.back()) & 0xC0u) == 0x80u)
        {
            trimmed.pop_back();
        }
        if (!trimmed.empty())
        {
            trimmed.pop_back();
        }
    }
    trimmed += "...";
    return trimmed;
}

int32_t DrawFittedButtonRow(const char *const *labels, const bool *enabled, int32_t count,
                            const std::vector<float> &minWidths, float extraEach)
{
    int32_t clicked = -1;
    for (int32_t i = 0; i < count; ++i)
    {
        if (i > 0)
        {
            ImGui::SameLine();
        }
        const bool isEnabled = (enabled == nullptr) || enabled[i];
        ImGui::BeginDisabled(!isEnabled);
        if (ImGui::Button(labels[i] != nullptr ? labels[i] : "",
                          ImVec2(minWidths[size_t(i)] + extraEach, 0.0f)))
        {
            clicked = i;
        }
        ImGui::EndDisabled();
    }
    return clicked;
}

int32_t DrawWrappedButtonRow(const char *const *labels, const bool *enabled, int32_t count,
                             const std::vector<float> &minWidths, float availW, float spacingX)
{
    int32_t clicked = -1;
    float lineUsed = 0.0f;
    for (int32_t i = 0; i < count; ++i)
    {
        const float w = std::min(availW, minWidths[size_t(i)]);
        if (i > 0 && lineUsed + spacingX + w <= availW)
        {
            ImGui::SameLine();
            lineUsed += spacingX + w;
        }
        else
        {
            lineUsed = w;
        }
        const bool isEnabled = (enabled == nullptr) || enabled[i];
        ImGui::BeginDisabled(!isEnabled);
        if (ImGui::Button(labels[i] != nullptr ? labels[i] : "", ImVec2(w, 0.0f)))
        {
            clicked = i;
        }
        ImGui::EndDisabled();
    }
    return clicked;
}

int32_t EditorGuiButtonRow(const char *const *labels, const bool *enabled, int32_t count)
{
    if (labels == nullptr || count <= 0)
    {
        return -1;
    }

    const ImGuiStyle &style = ImGui::GetStyle();
    const float availW = EditorGuiRowAvailWidth();
    const float spacingX = style.ItemSpacing.x;
    std::vector<float> minWidths(static_cast<size_t>(count), 0.0f);
    float totalMinW = count > 1 ? spacingX * float(count - 1) : 0.0f;

    for (int32_t i = 0; i < count; ++i)
    {
        const float textW =
            (labels[i] != nullptr) ? ImGui::CalcTextSize(labels[i], nullptr, true).x : 0.0f;
        const float w = textW + style.FramePadding.x * 2.0f + Scaled(6.0f);
        minWidths[size_t(i)] = w;
        totalMinW += w;
    }

    if (totalMinW <= availW)
    {
        const float extraEach = (availW - totalMinW) / float(count);
        return DrawFittedButtonRow(labels, enabled, count, minWidths, extraEach);
    }

    return DrawWrappedButtonRow(labels, enabled, count, minWidths, availW, spacingX);
}

bool EditorGuiBeginPanel(const char *title, float displayWidth, float displayHeight)
{
    const float margin = Scaled(10.0f);
    const float topOffset = ImGui::GetFrameHeight() + margin;
    const float panelW = std::min(Scaled(kEditorGuiPanelWidth), std::max(280.0f, displayWidth - 2.0f * margin));
    const float panelH = std::max(200.0f, displayHeight - topOffset - margin);

    ImGui::SetNextWindowPos(ImVec2(displayWidth - panelW - margin, topOffset), ImGuiCond_Always);
    ImGui::SetNextWindowSize(ImVec2(panelW, panelH), ImGuiCond_Always);

    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings | ImGuiWindowFlags_NoScrollbar |
                                   ImGuiWindowFlags_NoScrollWithMouse;
    if (!ImGui::Begin("##QuakeRayEditorPanel", nullptr, flags))
    {
        return false;
    }

    ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(130, 192, 255));
    ImGui::TextUnformatted(title);
    ImGui::PopStyleColor();
    ImGui::Separator();
    ImGui::Dummy(ImVec2(0.0f, Scaled(2.0f)));
    return true;
}

void EditorGuiEndPanel()
{
    ImGui::End();
}

void EditorGuiBeginScroll(const char *id)
{
    ImGui::Separator();
    ImGui::BeginChild(id, ImVec2(0.0f, 0.0f), ImGuiChildFlags_None, ImGuiWindowFlags_AlwaysVerticalScrollbar);
    ImGui::Dummy(ImVec2(0.0f, Scaled(2.0f)));
}

void EditorGuiEndScroll()
{
    ImGui::Dummy(ImVec2(0.0f, Scaled(6.0f)));
    ImGui::EndChild();
}

namespace
{

std::vector<float> ComputeTabMinWidths(const char *const *labels, int32_t count)
{
    const ImGuiStyle &style = ImGui::GetStyle();
    const float minW = Scaled(50.0f);
    std::vector<float> widths(static_cast<size_t>(count), minW);
    for (int32_t i = 0; i < count; ++i)
    {
        const float textW =
            (labels != nullptr && labels[i] != nullptr) ? ImGui::CalcTextSize(labels[i], nullptr, true).x : 0.0f;
        widths[static_cast<size_t>(i)] =
            std::max(minW, textW + style.FramePadding.x * 2.0f);
    }
    return widths;
}

int32_t TabRowColumnCount(int32_t totalTabs, int32_t rowCount, int32_t rowIndex)
{
    const int32_t base = totalTabs / rowCount;
    const int32_t extra = totalTabs % rowCount;
    return base + (rowIndex < extra ? 1 : 0);
}

bool TabsFitInRows(const std::vector<float> &minWidths, int32_t rowCount,
                   float row0Avail, float totalAvail, float spacing)
{
    const int32_t count = static_cast<int32_t>(minWidths.size());
    int32_t offset = 0;
    for (int32_t row = 0; row < rowCount; ++row)
    {
        const int32_t cols = TabRowColumnCount(count, rowCount, row);
        const float avail = (row == 0) ? row0Avail : totalAvail;
        const float tabW =
            (cols > 0) ? (avail - spacing * float(cols - 1)) / float(cols) : avail;
        if (tabW < Scaled(50.0f))
        {
            return false;
        }
        for (int32_t j = 0; j < cols; ++j)
        {
            const size_t idx = static_cast<size_t>(offset) + static_cast<size_t>(j);
            if (minWidths[idx] > tabW + 0.5f)
            {
                return false;
            }
        }
        offset += cols;
    }
    return true;
}

int32_t ComputeTabRowCount(const std::vector<float> &minWidths, float row0Avail,
                           float totalAvail, float spacing)
{
    const int32_t count = static_cast<int32_t>(minWidths.size());
    for (int32_t rows = 1; rows <= count; ++rows)
    {
        if (TabsFitInRows(minWidths, rows, row0Avail, totalAvail, spacing))
        {
            return rows;
        }
    }
    return std::max<int32_t>(1, count);
}

bool DrawTabButton(const char *label, int32_t index, float width, int32_t *activeIndex)
{
    const bool active = *activeIndex == index;
    if (active)
    {
        ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(60, 114, 178));
        ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(74, 132, 198));
    }
    const bool clicked = ImGui::Button(label != nullptr ? label : "", ImVec2(width, 0.0f));
    if (active)
    {
        ImGui::PopStyleColor(2);
    }
    if (clicked)
    {
        *activeIndex = index;
    }
    return clicked;
}

void DrawTabsResetTrashButton(float trashSize, const char *resetTooltip, bool *outResetClicked)
{
    if (IconButton(kFaTrash, "X", "##TabResetTrash", ImVec2(trashSize, trashSize),
                   ColorU8(236, 178, 118), resetTooltip) &&
        outResetClicked != nullptr)
    {
        *outResetClicked = true;
    }
}

bool DrawTabRow(const char *const *labels, int32_t offset, int32_t cols, float avail,
                float spacing, int32_t *activeIndex)
{
    const float tabW =
        cols > 0 ? std::max(Scaled(50.0f), (avail - spacing * float(cols - 1)) / float(cols))
                 : avail;
    bool changed = false;
    for (int32_t j = 0; j < cols; ++j)
    {
        if (j > 0)
        {
            ImGui::SameLine();
        }
        const int32_t idx = offset + j;
        const char *tabLabel = (labels != nullptr) ? labels[idx] : nullptr;
        changed |= DrawTabButton(tabLabel, idx, tabW, activeIndex);
    }
    return changed;
}

} // namespace

bool EditorGuiTabs(const char *const *labels, int32_t count, int32_t *activeIndex,
                   bool showResetTrash, bool *outResetClicked, const char *resetTooltip)
{
    if (outResetClicked != nullptr)
    {
        *outResetClicked = false;
    }

    const float spacing = ImGui::GetStyle().ItemSpacing.x;
    const float trashSize = showResetTrash ? EditorGuiIconButtonSize() : 0.0f;
    const float totalAvail = ImGui::GetContentRegionAvail().x;
    const float row0Avail = totalAvail - (showResetTrash ? (trashSize + spacing) : 0.0f);
    if (count <= 0)
    {
        if (showResetTrash)
        {
            DrawTabsResetTrashButton(trashSize, resetTooltip, outResetClicked);
        }
        return false;
    }

    const std::vector<float> minWidths = ComputeTabMinWidths(labels, count);
    const int32_t rowCount = ComputeTabRowCount(minWidths, row0Avail, totalAvail, spacing);
    bool changed = false;
    int32_t offset = 0;
    for (int32_t row = 0; row < rowCount; ++row)
    {
        const int32_t cols = TabRowColumnCount(count, rowCount, row);
        const float avail = (row == 0) ? row0Avail : totalAvail;
        changed |= DrawTabRow(labels, offset, cols, avail, spacing, activeIndex);
        if (row == 0 && showResetTrash)
        {
            ImGui::SameLine();
            DrawTabsResetTrashButton(trashSize, resetTooltip, outResetClicked);
        }
        offset += cols;
    }
    return changed;
}

void EditorGuiSetIconFontLoaded(bool loaded)
{
    g_iconFontLoaded = loaded;
}

void EditorGuiSectionHeader(const char *label, const char *tooltip)
{
    ImGui::Spacing();
    const ImVec2 pos = ImGui::GetCursorScreenPos();
    const float width = EditorGuiRowAvailWidth();
    const float padY = Scaled(4.0f);
    const float height = ImGui::GetTextLineHeight() + 2.0f * padY;
    ImDrawList *dl = ImGui::GetWindowDrawList();
    dl->AddRectFilled(
        pos, ImVec2(pos.x + width, pos.y + height), ColorImU32(34, 46, 62, 175), Scaled(2.0f));
    dl->AddText(
        ImVec2(pos.x + Scaled(8.0f), pos.y + padY), ColorImU32(162, 206, 250, 255), label);
    ImGui::Dummy(ImVec2(width, height));
    ShowTooltip(tooltip);
    ImGui::Spacing();
}

bool EditorGuiResetButton(const char *id, bool changed, const char *tooltip)
{
    const float size = EditorGuiIconButtonSize();
    if (!changed)
    {
        ImGui::Dummy(ImVec2(size, size));
        return false;
    }

    ImGui::PushID(id);
    ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(46, 40, 26, 210));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(76, 64, 34, 240));
    const bool clicked = IconButton(kFaRotateLeft, "R", "##rst", ImVec2(size, size),
                                    ColorU8(246, 198, 92),
                                    tooltip != nullptr ? tooltip : "Reset to loaded value");
    ImGui::PopStyleColor(2);
    ImGui::PopID();
    return clicked;
}

uint32_t EditorGuiBlockActions(const char *id, bool canCopy, bool canPaste, bool canRemove)
{
    uint32_t actions = kEditorGuiActionNone;
    const float s = EditorGuiIconButtonSize();
    const ImVec4 activeCol = ColorU8(215, 224, 236);
    const ImVec4 disabledCol = ColorU8(110, 118, 128);
    ImGui::PushID(id);

    ImGui::BeginDisabled(!canCopy);
    if (IconButton(kFaCopy, "C", "##cp", ImVec2(s, s), canCopy ? activeCol : disabledCol, "Copy"))
    {
        actions |= kEditorGuiActionCopy;
    }
    ImGui::EndDisabled();

    ImGui::SameLine();
    ImGui::BeginDisabled(!canPaste);
    if (IconButton(kFaPaste, "V", "##ps", ImVec2(s, s), canPaste ? activeCol : disabledCol,
                   "Paste"))
    {
        actions |= kEditorGuiActionPaste;
    }
    ImGui::EndDisabled();

    if (canRemove)
    {
        ImGui::SameLine();
        if (IconButton(kFaTrash, "X", "##rm", ImVec2(s, s), ColorU8(238, 118, 118), "Remove"))
        {
            actions |= kEditorGuiActionRemove;
        }
    }

    ImGui::PopID();
    return actions;
}

namespace
{

struct IconGlyphPair
{
    const char *glyph;
    const char *fallback;
};

IconGlyphPair ResolveIconGlyphPair(EditorGuiIcon icon)
{
    static constexpr IconGlyphPair kGlyphs[] = {
        { kFaWandSparkles, "G" }, // GpuParticles
        { kFaSmog, "S" },         // VolumetricSmoke
        { kFaWaveSquare, "D" },   // Distortion
        { kFaLightbulb, "L" },    // LightFlash
        { kFaArrowUp, "^" },      // MoveUp
        { kFaArrowDown, "v" },    // MoveDown
        { kFaCopy, "C" },         // Copy
        { kFaPaste, "V" },        // Paste
        { kFaTrash, "X" },        // Delete
        { kFaFolderOpen, "O" },   // Reload
        { kFaFloppyDisk, "W" },   // Save
        { kFaBolt, "!" },         // TriggerEvent
        { kFaRotateLeft, "R" },   // Clear
        { kFaPlug, "B" },         // Plug
    };
    const size_t idx = size_t(icon);
    return idx < (sizeof(kGlyphs) / sizeof(kGlyphs[0])) ? kGlyphs[idx]
                                                         : IconGlyphPair{ "?", "?" };
}

} // namespace

bool EditorGuiHasIconFont()
{
    return g_iconFontLoaded;
}

const char *EditorGuiIconGlyph(EditorGuiIcon icon)
{
    const IconGlyphPair pair = ResolveIconGlyphPair(icon);
    return g_iconFontLoaded ? pair.glyph : pair.fallback;
}

bool EditorGuiIconButton(const char *id, EditorGuiIcon icon, uint32_t textColor,
                         const char *tooltip, bool allowWhenDisabled)
{
    const IconGlyphPair pair = ResolveIconGlyphPair(icon);
    const float s = EditorGuiIconButtonSize();
    const ImVec4 col = textColor != 0u ? ImGui::ColorConvertU32ToFloat4(textColor)
                                       : ColorU8(215, 224, 236);
    const std::string suffix = std::string("##") + (id != nullptr ? id : "icon");
    return IconButton(pair.glyph, pair.fallback, suffix.c_str(), ImVec2(s, s), col, tooltip,
                      allowWhenDisabled);
}

bool EditorGuiDangerTrashButton(const char *label, const char *id, const char *tooltip,
                                bool enabled)
{
    const std::string icon = MakeIconButtonLabel(kFaTrash, "X", "");
    std::string display = icon;
    if (label != nullptr && label[0] != '\0')
    {
        display += " ";
        display += label;
    }
    std::string buttonLabel = display;
    if (id != nullptr && id[0] != '\0')
    {
        buttonLabel += "##";
        buttonLabel += id;
    }

    const float width = EditorGuiFitButtonWidth(display.c_str());
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(160, 40, 40, 238));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(200, 54, 54, 250));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ColorU8(128, 28, 28, 255));
    ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(255, 238, 238, 255));
    const bool clicked = ImGui::Button(buttonLabel.c_str(), ImVec2(width, 0.0f));
    ImGui::PopStyleColor(4);
    ImGui::EndDisabled();
    ShowTooltip(tooltip, true);
    return enabled && clicked;
}

int32_t EditorGuiMaskAddButtons(const char *id, bool canAdd)
{
    int32_t clicked = -1;
    const float s = EditorGuiIconButtonSize();
    const ImVec4 col = canAdd ? ColorU8(215, 224, 236) : ColorU8(110, 118, 128);

    ImGui::PushID(id);
    ImGui::BeginDisabled(!canAdd);

    struct AddBtnSpec
    {
        const char *glyph;
        const char *fallback;
        const char *btnId;
        const char *tooltip;
        const char *disabledTooltip;
        int32_t result;
    };
    const AddBtnSpec specs[3] = {
        { kFaEyedropper, "C", "##add_color", "Add color", "Add color (block limit reached)", 0 },
        { kFaDrawPolygon, "M", "##add_mask", "Add mask", "Add mask (block limit reached)", 1 },
        { kFaPaintbrush, "B", "##add_brush", "Add brush", "Add brush (block limit reached)", 2 },
    };

    for (int32_t i = 0; i < 3; ++i)
    {
        if (i > 0)
        {
            ImGui::SameLine();
        }
        if (IconButton(specs[i].glyph, specs[i].fallback, specs[i].btnId, ImVec2(s, s), col,
                       canAdd ? specs[i].tooltip : specs[i].disabledTooltip, true))
        {
            clicked = specs[i].result;
        }
    }

    ImGui::EndDisabled();
    ImGui::PopID();
    return clicked;
}

bool EditorGuiCheckbox(const char *id, bool *value, const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    ImGui::BeginDisabled(!resolved.enabled);
    bool editVal = resolved.mixed ? false : *value;
    const bool edited = ImGui::Checkbox("##chk", &editVal);
    if (resolved.mixed && !edited)
    {
        const ImVec2 rMin = ImGui::GetItemRectMin();
        const ImVec2 rMax = ImGui::GetItemRectMax();
        const ImVec2 qSz = ImGui::CalcTextSize("?");
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(std::round(0.5f * (rMin.x + rMax.x - qSz.x)),
                   std::round(0.5f * (rMin.y + rMax.y - qSz.y))),
            ColorImU32(148, 156, 168, 255), "?");
    }
    if (edited)
    {
        *value = editVal;
    }
    ImGui::EndDisabled();
    EndTwoColumnRow("##rst_chk", resolved, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiSliderFloat(const char *id, float *value, float minVal, float maxVal,
                          const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    ImGui::BeginDisabled(!resolved.enabled);
    const char *fmt = resolved.mixed ? "?" : (resolved.format != nullptr ? resolved.format : "%.3g");
    float editVal = *value;
    if (resolved.mixed)
    {
        const float span = std::max(1.0f, std::fabs(maxVal - minVal));
        editVal = minVal - span * 0.01f;
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(148, 156, 168));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ColorU8(96, 104, 116, 180));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ColorU8(120, 130, 145, 220));
    }
    const ImGuiSliderFlags flags =
        resolved.logarithmic ? ImGuiSliderFlags_Logarithmic : ImGuiSliderFlags_None;
    const bool edited = ImGui::SliderFloat("##slf", &editVal, minVal, maxVal, fmt, flags);
    if (resolved.mixed)
    {
        ImGui::PopStyleColor(3);
    }
    if (edited)
    {
        *value = editVal;
    }
    ImGui::EndDisabled();
    EndTwoColumnRow("##rst_slf", resolved, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiLightPowerSlider(const char *id, float *power, const EditorGuiRowOpts &opts)
{
    EditorGuiRowOpts powerOpts = opts;
    if (powerOpts.format == nullptr)
    {
        powerOpts.format = "%.2f";
    }
    powerOpts.logarithmic = true;
    float val = (power != nullptr && std::isfinite(*power)) ? std::max(*power, 0.0f) : 0.0f;
    const bool edited =
        EditorGuiSliderFloat(id, &val, kEditorLightPowerMin, kEditorLightPowerMax, powerOpts);
    if (edited && power != nullptr)
    {
        *power = std::isfinite(val) ? std::max(val, 0.0f) : 0.0f;
    }
    return edited;
}

bool EditorGuiSliderInt(const char *id, int32_t *value, int32_t minVal, int32_t maxVal,
                        const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    ImGui::BeginDisabled(!resolved.enabled);
    const char *fmt = resolved.mixed ? "?" : (resolved.format != nullptr ? resolved.format : "%d");
    const int32_t sentinel =
        (minVal > (std::numeric_limits<int32_t>::min)() / 2) ? (minVal - 1) : (maxVal + 1);
    int32_t editVal = resolved.mixed ? sentinel : *value;
    if (resolved.mixed)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(148, 156, 168));
        ImGui::PushStyleColor(ImGuiCol_SliderGrab, ColorU8(96, 104, 116, 180));
        ImGui::PushStyleColor(ImGuiCol_SliderGrabActive, ColorU8(120, 130, 145, 220));
    }
    const bool edited = ImGui::SliderInt("##sli", &editVal, minVal, maxVal, fmt);
    if (resolved.mixed)
    {
        ImGui::PopStyleColor(3);
    }
    if (edited)
    {
        *value = editVal;
    }
    ImGui::EndDisabled();
    EndTwoColumnRow("##rst_sli", resolved, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiCombo(const char *id, int32_t *selected, const char *const *items,
                    int32_t itemCount, const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    ImGui::BeginDisabled(!resolved.enabled);
    const int32_t cur = (*selected >= 0 && *selected < itemCount) ? *selected : 0;
    const char *preview = resolved.mixed ? "?" : (itemCount > 0 ? items[cur] : "");
    bool edited = false;

    if (resolved.mixed)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(148, 156, 168));
    }
    const bool opened = ImGui::BeginCombo("##cmb", preview);
    if (resolved.mixed)
    {
        ImGui::PopStyleColor();
    }

    if (opened)
    {
        for (int32_t i = 0; i < itemCount; ++i)
        {
            const bool isSelected = !resolved.mixed && (*selected == i);
            if (ImGui::Selectable(items[i], isSelected))
            {
                *selected = i;
                edited = true;
            }
            if (isSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
        }
        ImGui::EndCombo();
    }

    ImGui::EndDisabled();
    EndTwoColumnRow("##rst_cmb", resolved, layout);
    ImGui::PopID();
    return edited;
}

namespace
{

struct FilteredComboCache
{
    ImGuiID popupId = 0;
    int32_t sourceCount = -1;
    std::string filter;
    std::vector<int32_t> visibleIndices;
};

void BuildFilteredModelIndices(const EditorGuiComboModel &model, const char *filter,
                               std::vector<int32_t> &outIndices)
{
    outIndices.clear();
    if (model.count <= 0)
    {
        return;
    }

    if (filter == nullptr || filter[0] == '\0')
    {
        outIndices.resize(size_t(model.count));
        std::iota(outIndices.begin(), outIndices.end(), 0);
        return;
    }

    const auto &textFn = model.filterTextAt ? model.filterTextAt : model.labelAt;
    for (int32_t i = 0; i < model.count; ++i)
    {
        const char *text = textFn ? textFn(i) : "";
        if (ContainsCaseInsensitive(text, filter))
        {
            outIndices.push_back(i);
        }
    }
}

void RefreshComboCacheIfNeeded(const EditorGuiComboModel &model, const char *filter, bool appearing,
                               ImGuiID popupId, FilteredComboCache &cache)
{
    if (!appearing && cache.popupId == popupId && cache.sourceCount == model.count &&
        cache.filter == filter)
    {
        return;
    }

    cache.popupId = popupId;
    cache.sourceCount = model.count;
    cache.filter = filter;
    BuildFilteredModelIndices(model, filter, cache.visibleIndices);
}

float ComputeComboScrollTargetY(int32_t selected, const std::vector<int32_t> &visibleIndices)
{
    if (selected < 0 || visibleIndices.empty())
    {
        return -1.0f;
    }

    const auto it = std::lower_bound(visibleIndices.begin(), visibleIndices.end(), selected);
    if (it == visibleIndices.end() || *it != selected)
    {
        return -1.0f;
    }

    const ptrdiff_t row = std::distance(visibleIndices.begin(), it);
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    return std::max(0.0f, float(row - 4) * rowH);
}

bool DrawClippedSelectableList(const std::vector<int32_t> &visibleIndices,
                               const EditorGuiComboModel &model, int32_t *selected,
                               bool closeOnSelect)
{
    if (visibleIndices.empty())
    {
        ImGui::TextDisabled("No matching items.");
        return false;
    }

    bool edited = false;
    ImGuiListClipper clipper;
    clipper.Begin(int(visibleIndices.size()));
    while (clipper.Step())
    {
        for (int row = clipper.DisplayStart; row < clipper.DisplayEnd; ++row)
        {
            const int32_t itemIdx = visibleIndices[size_t(row)];
            const char *rawLabel = model.labelAt ? model.labelAt(itemIdx) : "";
            const char *entryLabel = (rawLabel != nullptr && rawLabel[0] != '\0') ? rawLabel : " ";
            const bool isSelected = (*selected == itemIdx);
            ImGui::PushID(itemIdx);
            if (ImGui::Selectable(entryLabel, isSelected))
            {
                *selected = itemIdx;
                edited = true;
                if (closeOnSelect)
                {
                    ImGui::CloseCurrentPopup();
                }
            }
            if (isSelected)
            {
                ImGui::SetItemDefaultFocus();
            }
            ImGui::PopID();
        }
    }
    return edited;
}

void DrawListFilterBar(float availW, std::string &filterStr)
{
    char buffer[128] = {};
    std::snprintf(buffer, sizeof(buffer), "%s", filterStr.c_str());

    const float clearSize = ImGui::GetFrameHeight();
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    const float inputW =
        filterStr.empty() ? availW : std::max(Scaled(48.0f), availW - clearSize - spacingX);

    ImGui::SetNextItemWidth(inputW);
    if (ImGui::InputTextWithHint("##filter", "Search...", buffer, sizeof(buffer)))
    {
        filterStr = buffer;
    }

    if (!filterStr.empty())
    {
        ImGui::SameLine();
        if (ImGui::Button("X##clr", ImVec2(clearSize, clearSize)))
        {
            filterStr.clear();
        }
    }
}

} // namespace

bool EditorGuiComboFiltered(const char *id, int32_t *selected, const EditorGuiComboModel &model,
                            const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    ImGui::BeginDisabled(!resolved.enabled);
    const char *preview = (*selected >= 0 && *selected < model.count && model.labelAt)
                              ? model.labelAt(*selected)
                              : "<none>";
    bool edited = false;

    static char s_filter[128] = {};
    static FilteredComboCache s_cache;
    if (ImGui::BeginCombo("##fcmb", preview, ImGuiComboFlags_HeightLarge))
    {
        const bool appearing = ImGui::IsWindowAppearing();
        if (appearing)
        {
            s_filter[0] = '\0';
            ImGui::SetKeyboardFocusHere();
        }
        ImGui::SetNextItemWidth(-FLT_MIN);
        ImGui::InputTextWithHint("##filter", "Filter...", s_filter, sizeof(s_filter));
        ImGui::Separator();

        const ImGuiID popupId = ImGui::GetCurrentWindow()->ID;
        RefreshComboCacheIfNeeded(model, s_filter, appearing, popupId, s_cache);
        if (appearing)
        {
            const float scrollY = ComputeComboScrollTargetY(*selected, s_cache.visibleIndices);
            if (scrollY >= 0.0f)
            {
                ImGui::SetNextWindowScroll(ImVec2(0.0f, scrollY));
            }
        }

        ImGui::BeginChild("##flist", ImVec2(0.0f, Scaled(240.0f)));
        if (DrawClippedSelectableList(s_cache.visibleIndices, model, selected, true))
        {
            edited = true;
        }
        ImGui::EndChild();
        ImGui::EndCombo();
    }

    ImGui::EndDisabled();
    EndTwoColumnRow("##rst_fcmb", resolved, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiListFiltered(const char *id, int32_t *selected, const EditorGuiComboModel &model,
                           int32_t minVisibleItems, const EditorGuiRowOpts &opts)
{
    static std::unordered_map<ImGuiID, std::string> s_listFilters;

    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const float availW = EditorGuiRowAvailWidth();
    std::string &filterStr = s_listFilters[ImGui::GetID("##list_state")];

    std::vector<int32_t> visibleIndices;
    BuildFilteredModelIndices(model, filterStr.c_str(), visibleIndices);

    ImGui::BeginDisabled(!resolved.enabled);
    const float startX = ImGui::GetCursorPosX();
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(EditorFieldDisplayName(id));
    ShowTooltip(resolved.tooltip, true);

    char countBuf[48] = {};
    if (filterStr.empty())
    {
        std::snprintf(countBuf, sizeof(countBuf), "%d", model.count);
    }
    else
    {
        std::snprintf(countBuf, sizeof(countBuf), "%zu / %d", visibleIndices.size(), model.count);
    }
    const float countW = ImGui::CalcTextSize(countBuf).x;
    if (availW > countW + Scaled(24.0f))
    {
        ImGui::SameLine(startX + availW - countW);
    }
    else
    {
        ImGui::SameLine();
    }
    ImGui::TextDisabled("%s", countBuf);

    DrawListFilterBar(availW, filterStr);

    const int32_t minRows = std::max<int32_t>(1, minVisibleItems);
    const float rowH = ImGui::GetTextLineHeightWithSpacing();
    const float boxH = float(minRows) * rowH + ImGui::GetStyle().WindowPadding.y * 2.0f;

    bool edited = false;
    ImGui::BeginChild("##box", ImVec2(availW, boxH), ImGuiChildFlags_Borders);
    edited = DrawClippedSelectableList(visibleIndices, model, selected, false);
    ImGui::EndChild();

    ReportItemRect(resolved);
    ImGui::EndDisabled();
    ImGui::PopID();
    return edited;
}

bool EditorGuiTextInput(const char *id, std::string &text, size_t maxLength,
                        const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);

    const size_t cap = std::clamp<size_t>(maxLength, 16u, 1024u);
    std::vector<char> buffer(cap, '\0');
    std::snprintf(buffer.data(), buffer.size(), "%s", text.c_str());

    ImGui::BeginDisabled(!resolved.enabled);
    const bool hasHint = resolved.format != nullptr && resolved.format[0] != '\0';
    const bool edited = hasHint
                            ? ImGui::InputTextWithHint("##txt", resolved.format, buffer.data(),
                                                       buffer.size())
                            : ImGui::InputText("##txt", buffer.data(), buffer.size());
    if (edited)
    {
        text = buffer.data();
    }
    ImGui::EndDisabled();

    EndTwoColumnRow("##rst_txt", resolved, layout);
    ImGui::PopID();
    return edited;
}

namespace
{

void DrawRobotIcon(ImDrawList *drawList, ImVec2 bMin, ImVec2 bMax, ImU32 color)
{
    const float w = bMax.x - bMin.x;
    const float h = bMax.y - bMin.y;
    const float s = std::min(w, h);
    const float cx = 0.5f * (bMin.x + bMax.x);
    const float cy = 0.5f * (bMin.y + bMax.y);
    const float u = s * 0.042f;
    const float t = std::max(1.2f, 1.35f * g_uiScale);

    // Antenna stem and ball tip.
    drawList->AddLine(ImVec2(cx, cy - 4.2f * u), ImVec2(cx, cy - 8.2f * u), color, t);
    drawList->AddCircleFilled(ImVec2(cx, cy - 8.8f * u), std::max(1.4f, 1.4f * u), color, 10);

    // Side ear tabs.
    drawList->AddRectFilled(ImVec2(cx - 9.0f * u, cy - 1.5f * u),
                            ImVec2(cx - 6.8f * u, cy + 3.0f * u), color, 1.0f);
    drawList->AddRectFilled(ImVec2(cx + 6.8f * u, cy - 1.5f * u),
                            ImVec2(cx + 9.0f * u, cy + 3.0f * u), color, 1.0f);

    // Rounded head outline, eyes, and mouth.
    drawList->AddRect(ImVec2(cx - 6.8f * u, cy - 4.2f * u),
                      ImVec2(cx + 6.8f * u, cy + 6.8f * u), color, 2.5f * u, 0, t);
    const float eyeRadius = std::max(1.3f, 1.35f * u);
    drawList->AddCircleFilled(ImVec2(cx - 2.6f * u, cy + 0.2f * u), eyeRadius, color, 10);
    drawList->AddCircleFilled(ImVec2(cx + 2.6f * u, cy + 0.2f * u), eyeRadius, color, 10);
    drawList->AddLine(ImVec2(cx - 3.0f * u, cy + 3.8f * u),
                      ImVec2(cx + 3.0f * u, cy + 3.8f * u), color, t);
}

bool DrawOptionalAiGenerateButton(bool enabled, float aiW, bool *generateAiClicked)
{
    if (generateAiClicked == nullptr)
    {
        return false;
    }
    ImGui::SameLine();
    ImGui::BeginDisabled(!enabled);
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
    ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(42, 74, 108, 240));
    ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(58, 98, 140, 250));
    ImGui::PushStyleColor(ImGuiCol_ButtonActive, ColorU8(70, 118, 168, 255));
    const bool clicked = ImGui::Button("##ai_gen", ImVec2(aiW, aiW));
    const ImVec2 bMin = ImGui::GetItemRectMin();
    const ImVec2 bMax = ImGui::GetItemRectMax();
    DrawRobotIcon(ImGui::GetWindowDrawList(), bMin, bMax,
                  enabled ? ColorImU32(182, 226, 255) : ColorImU32(112, 120, 132));
    ImGui::PopStyleColor(3);
    ImGui::PopStyleVar(2);
    ImGui::EndDisabled();
    ShowTooltip("Generate with AI", true);
    return clicked;
}

} // namespace

bool EditorGuiTexturePath(const char *id, std::string &path, bool *browseClicked,
                          const EditorGuiRowOpts &opts, bool *generateAiClicked)
{
    if (browseClicked != nullptr)
    {
        *browseClicked = false;
    }
    if (generateAiClicked != nullptr)
    {
        *generateAiClicked = false;
    }

    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    const float browseW = EditorGuiIconButtonSize();
    const float aiW = generateAiClicked != nullptr ? browseW : 0.0f;
    const float extraReserve = (generateAiClicked != nullptr) ? (aiW + spacingX) : 0.0f;
    const TwoColumnRowLayout layout =
        BeginTwoColumnRow(id, resolved, browseW + spacingX + extraReserve);

    char buffer[260] = {};
    std::snprintf(buffer, sizeof(buffer), "%s", path.c_str());

    const char *hint =
        (resolved.format != nullptr && resolved.format[0] != '\0') ? resolved.format : "NONE";

    ImGui::BeginDisabled(!resolved.enabled);
    if (resolved.dimValue)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ImGui::GetStyleColorVec4(ImGuiCol_TextDisabled));
    }
    const bool edited = ImGui::InputTextWithHint("##texpath", hint, buffer, sizeof(buffer));
    if (resolved.dimValue)
    {
        ImGui::PopStyleColor();
    }
    ShowTooltip(!path.empty() ? path.c_str() : resolved.tooltip, true);
    if (edited)
    {
        path = buffer;
    }

    ImGui::SameLine();
    ImGui::PushStyleVar(ImGuiStyleVar_FramePadding, ImVec2(0.0f, 0.0f));
    ImGui::PushStyleVar(ImGuiStyleVar_ButtonTextAlign, ImVec2(0.5f, 0.5f));
    if (ImGui::Button("...", ImVec2(browseW, browseW)) && browseClicked != nullptr)
    {
        *browseClicked = true;
    }
    ImGui::PopStyleVar(2);
    ShowTooltip("Browse texture assets");
    ImGui::EndDisabled();

    if (DrawOptionalAiGenerateButton(resolved.enabled, aiW, generateAiClicked))
    {
        *generateAiClicked = true;
    }

    EditorGuiRowOpts endOpts = resolved;
    endOpts.tooltip = nullptr;
    EndTwoColumnRow("##rst_tex", endOpts, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiColorHex(const char *id, float rgb[3], const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    const bool edited = EditorGuiColorRow("##clrrow", rgb, resolved);
    EditorGuiRowOpts endOpts = resolved;
    endOpts.tooltip = nullptr;
    EndTwoColumnRow("##rst_clr", endOpts, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiLightColor(const char *id, float rgb[3], EditorLightColorMode *mode,
                         const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const float spacingX = ImGui::GetStyle().ItemSpacing.x;
    const float toggleW = EditorGuiFitButtonWidth("RGB", 40.0f);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, toggleW + spacingX);
    const ImGuiID modeKey = ImGui::GetID("##clrmode_state");
    const EditorLightColorMode activeMode =
        ResolveLightColorMode(modeKey, rgb, resolved.mixed, mode);

    ImGui::BeginDisabled(!resolved.enabled);
    bool edited = false;
    if (activeMode == EditorLightColorMode::Kelvin)
    {
        edited = DrawKelvinLightControls(rgb, layout.controlWidth, resolved);
    }
    else
    {
        edited = EditorGuiColorRow("##clrrow", rgb, resolved);
        ReportItemRect(resolved);
    }

    if (DrawLightColorModeButton(activeMode, layout.resetX - spacingX - toggleW, toggleW))
    {
        const EditorLightColorMode nextMode = (activeMode == EditorLightColorMode::Kelvin)
                                                  ? EditorLightColorMode::Rgb
                                                  : EditorLightColorMode::Kelvin;
        if (mode != nullptr)
        {
            *mode = nextMode;
        }
        else
        {
            ImGui::GetStateStorage()->SetInt(modeKey, int(nextMode));
        }
    }
    ImGui::EndDisabled();

    EditorGuiRowOpts endOpts = resolved;
    endOpts.tooltip = nullptr;
    endOpts.logRect = nullptr;
    EndTwoColumnRow("##rst_lclr", endOpts, layout);
    ImGui::PopID();
    return edited;
}

bool EditorGuiColorRow(const char *id, float rgb[3], const EditorGuiRowOpts &opts)
{
    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    ImGui::BeginDisabled(!resolved.enabled);
    float swatchRgb[3] = { rgb[0], rgb[1], rgb[2] };
    if (resolved.mixed)
    {
        swatchRgb[0] = 0.24f;
        swatchRgb[1] = 0.26f;
        swatchRgb[2] = 0.30f;
    }
    bool edited = ImGui::ColorEdit3("##swatch", swatchRgb,
                                    ImGuiColorEditFlags_NoInputs | ImGuiColorEditFlags_Float);
    if (resolved.mixed && !edited)
    {
        const ImVec2 rMin = ImGui::GetItemRectMin();
        const ImVec2 rMax = ImGui::GetItemRectMax();
        const ImVec2 qSz = ImGui::CalcTextSize("?");
        ImGui::GetWindowDrawList()->AddText(
            ImVec2(std::round(0.5f * (rMin.x + rMax.x - qSz.x)),
                   std::round(0.5f * (rMin.y + rMax.y - qSz.y))),
            ColorImU32(170, 178, 190, 255), "?");
    }
    ShowTooltip(resolved.tooltip, true);
    if (edited)
    {
        rgb[0] = swatchRgb[0];
        rgb[1] = swatchRgb[1];
        rgb[2] = swatchRgb[2];
    }

    char hex[8] = {};
    if (!resolved.mixed)
    {
        ColorToHex(rgb, hex);
    }
    const float hexW = std::max(
        Scaled(96.0f),
        ImGui::CalcTextSize("888888").x + ImGui::GetStyle().FramePadding.x * 2.0f + Scaled(8.0f));
    ImGui::SameLine();
    ImGui::SetNextItemWidth(hexW);
    bool hexEdited = false;
    if (resolved.mixed)
    {
        ImGui::PushStyleColor(ImGuiCol_TextDisabled, ColorU8(148, 156, 168));
        hexEdited = ImGui::InputTextWithHint(
            "##hex", "?", hex, sizeof(hex),
            ImGuiInputTextFlags_CharsHexadecimal | ImGuiInputTextFlags_CharsUppercase |
                ImGuiInputTextFlags_EnterReturnsTrue);
        ImGui::PopStyleColor();
    }
    else
    {
        hexEdited = ImGui::InputText("##hex", hex, sizeof(hex),
                                     ImGuiInputTextFlags_CharsHexadecimal |
                                         ImGuiInputTextFlags_CharsUppercase |
                                         ImGuiInputTextFlags_EnterReturnsTrue);
    }
    ShowTooltip(resolved.tooltip, true);
    if (hexEdited)
    {
        float parsed[3] = {};
        if (HexToColor(hex, parsed))
        {
            rgb[0] = parsed[0];
            rgb[1] = parsed[1];
            rgb[2] = parsed[2];
            edited = true;
        }
    }
    ImGui::EndDisabled();
    ImGui::PopID();
    return edited;
}

namespace
{

void UpdateMixedAxisTempCommit(ImGuiID dragId, bool axisMixed, ImGuiID &tempDragId,
                               bool &axisEdited)
{
    const bool wasMixedTemp = (tempDragId == dragId);
    const bool isTempNow = ImGui::TempInputIsActive(dragId);
    if (axisMixed && isTempNow)
    {
        tempDragId = dragId;
        return;
    }
    if (wasMixedTemp && !isTempNow)
    {
        tempDragId = 0;
        const bool enterPressed = ImGui::IsKeyPressed(ImGuiKey_Enter, false) ||
                                  ImGui::IsKeyPressed(ImGuiKey_KeypadEnter, false);
        if (axisMixed && !axisEdited && ImGui::IsItemDeactivated() && enterPressed)
        {
            axisEdited = true;
        }
    }
}

bool DrawVec3AxisInput(int axis, float &value, float step, float itemW,
                       const EditorGuiRowOpts &opts)
{
    static constexpr const char *kAxisNames[3] = { "X", "Y", "Z" };
    static constexpr ImU32 kAxisColors[3] = {
        IM_COL32(226, 94, 94, 255),
        IM_COL32(104, 212, 114, 255),
        IM_COL32(98, 162, 240, 255),
    };

    const bool axisMixed = opts.mixedAxisMask != 0
                               ? ((opts.mixedAxisMask & uint8_t(1u << axis)) != 0)
                               : opts.mixed;
    ImGui::PushID(axis);
    ImGui::PushStyleColor(ImGuiCol_Text, kAxisColors[axis]);
    ImGui::AlignTextToFramePadding();
    ImGui::TextUnformatted(kAxisNames[axis]);
    ImGui::PopStyleColor();
    ImGui::SameLine(0.0f, Scaled(3.0f));
    ImGui::SetNextItemWidth(itemW);

    const ImGuiID dragId = ImGui::GetID("##v");
    static ImGuiID s_mixedTempDragId = 0;
    float editVal = value;
    if (axisMixed)
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(148, 156, 168));
    }
    bool axisEdited =
        ImGui::DragFloat("##v", &editVal, step, 0.0f, 0.0f, axisMixed ? "?" : "%.2f");
    if (axisMixed)
    {
        ImGui::PopStyleColor();
    }
    UpdateMixedAxisTempCommit(dragId, axisMixed, s_mixedTempDragId, axisEdited);
    ShowTooltip(opts.tooltip, true);
    if (axisEdited)
    {
        value = editVal;
        if (opts.editedAxisMask != nullptr)
        {
            *opts.editedAxisMask |= uint8_t(1u << axis);
        }
    }
    ImGui::PopID();
    return axisEdited;
}

} // namespace

bool EditorGuiVec3Input(const char *id, float vec[3], float step, const EditorGuiRowOpts &opts)
{
    if (opts.editedAxisMask != nullptr)
    {
        *opts.editedAxisMask = 0;
    }

    ImGui::PushID(id);
    const EditorGuiRowOpts resolved = ResolveRowOpts(id, opts);
    const TwoColumnRowLayout layout = BeginTwoColumnRow(id, resolved, 0.0f);
    const float axisW =
        ImGui::CalcTextSize("X").x + ImGui::CalcTextSize("Y").x + ImGui::CalcTextSize("Z").x;
    const float overhead =
        axisW + 3.0f * Scaled(3.0f) + 2.0f * ImGui::GetStyle().ItemSpacing.x;
    const float itemW = std::max(Scaled(32.0f), (layout.controlWidth - overhead) / 3.0f);
    bool edited = false;

    ImGui::BeginDisabled(!resolved.enabled);
    for (int axis = 0; axis < 3; ++axis)
    {
        if (axis > 0)
        {
            ImGui::SameLine();
        }
        edited |= DrawVec3AxisInput(axis, vec[axis], step, itemW, resolved);
    }
    ImGui::EndDisabled();

    EditorGuiRowOpts endOpts = resolved;
    endOpts.tooltip = nullptr;
    EndTwoColumnRow("##rst_v3", endOpts, layout);
    ImGui::PopID();
    return edited;
}

void EditorGuiBackdrop(float displayWidth, float displayHeight, float alpha)
{
    ImGui::GetBackgroundDrawList()->AddRectFilled(
        ImVec2(0.0f, 0.0f), ImVec2(displayWidth, displayHeight),
        ImGui::ColorConvertFloat4ToU32(ImVec4(0.02f, 0.03f, 0.05f, alpha)));
}

int32_t EditorGuiDialogCentered(const char *id, const char *title, const char *message,
                                const char *const *buttons, int32_t buttonCount)
{
    const ImGuiIO &io = ImGui::GetIO();
    const ImGuiStyle &style = ImGui::GetStyle();
    const float spacing = style.ItemSpacing.x;
    float minBtnsW = buttonCount > 1 ? spacing * float(buttonCount - 1) : 0.0f;
    for (int32_t i = 0; i < buttonCount; ++i)
    {
        minBtnsW += EditorGuiFitButtonWidth(buttons[i], 80.0f);
    }
    const float width = std::min(
        io.DisplaySize.x - Scaled(32.0f),
        std::max(Scaled(420.0f), minBtnsW + style.WindowPadding.x * 2.0f));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);

    int32_t clicked = -1;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoResize | ImGuiWindowFlags_NoMove |
                                   ImGuiWindowFlags_NoCollapse | ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin(id, nullptr, flags))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(136, 196, 255));
        ImGui::TextUnformatted(title);
        ImGui::PopStyleColor();
        ImGui::Separator();
        ImGui::Spacing();
        ImGui::TextWrapped("%s", message);
        ImGui::Spacing();
        ImGui::Separator();
        ImGui::Spacing();

        const float btnH = std::max(Scaled(30.0f), ImGui::GetFrameHeight() + Scaled(4.0f));
        const float btnW = buttonCount > 0 ? (ImGui::GetContentRegionAvail().x - spacing * float(buttonCount - 1)) /
                                                 float(buttonCount)
                                           : Scaled(100.0f);
        for (int32_t i = 0; i < buttonCount; ++i)
        {
            if (i > 0)
            {
                ImGui::SameLine();
            }
            if (ImGui::Button(buttons[i], ImVec2(btnW, btnH)))
            {
                clicked = i;
            }
        }
    }
    ImGui::End();
    return clicked;
}

int32_t EditorGuiDialogVertical(const char *id, const char *title, const char *subtitle,
                                const char *const *buttons, const char *const *descriptions,
                                int32_t buttonCount)
{
    const ImGuiIO &io = ImGui::GetIO();
    const float width = std::min(io.DisplaySize.x - Scaled(32.0f), Scaled(460.0f));
    ImGui::SetNextWindowPos(ImVec2(io.DisplaySize.x * 0.5f, io.DisplaySize.y * 0.5f),
                            ImGuiCond_Always, ImVec2(0.5f, 0.5f));
    ImGui::SetNextWindowSize(ImVec2(width, 0.0f), ImGuiCond_Always);

    int32_t clicked = -1;
    const ImGuiWindowFlags flags = ImGuiWindowFlags_NoTitleBar | ImGuiWindowFlags_NoResize |
                                   ImGuiWindowFlags_NoMove | ImGuiWindowFlags_NoCollapse |
                                   ImGuiWindowFlags_NoSavedSettings;
    if (ImGui::Begin(id, nullptr, flags))
    {
        ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(136, 196, 255));
        ImGui::TextUnformatted(title);
        ImGui::PopStyleColor();
        if (subtitle != nullptr && subtitle[0] != '\0')
        {
            ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(178, 188, 200));
            ImGui::TextWrapped("%s", subtitle);
            ImGui::PopStyleColor();
        }
        ImGui::Separator();
        ImGui::Spacing();

        const float btnW = ImGui::GetContentRegionAvail().x;
        const float btnH = std::max(Scaled(38.0f), ImGui::GetFrameHeight() + Scaled(10.0f));
        for (int32_t i = 0; i < buttonCount; ++i)
        {
            if (i == 0)
            {
                ImGui::PushStyleColor(ImGuiCol_Button, ColorU8(48, 86, 134));
                ImGui::PushStyleColor(ImGuiCol_ButtonHovered, ColorU8(64, 112, 170));
            }
            if (ImGui::Button(buttons[i], ImVec2(btnW, btnH)))
            {
                clicked = i;
            }
            if (i == 0)
            {
                ImGui::PopStyleColor(2);
            }
            if (descriptions != nullptr && descriptions[i] != nullptr && descriptions[i][0] != '\0')
            {
                ImGui::PushStyleColor(ImGuiCol_Text, ColorU8(152, 162, 176));
                ImGui::TextWrapped("%s", descriptions[i]);
                ImGui::PopStyleColor();
            }
            if (i + 1 < buttonCount)
            {
                ImGui::Spacing();
            }
        }
    }
    ImGui::End();
    return clicked;
}

void EditorFpsCounter::Reset()
{
    accumSeconds = 0.0;
    accumFrames = 0;
    fps = 0.0f;
    frameTimeMs = 0.0f;
    hasSample = false;
}

void EditorFpsCounter::Sample(double deltaSeconds)
{
    static constexpr double kUpdateWindowSeconds = 0.25;
    static constexpr double kMaxSampleSeconds = 1.5;

    if (!std::isfinite(deltaSeconds) || deltaSeconds <= 0.0 || deltaSeconds > kMaxSampleSeconds)
    {
        return;
    }

    accumSeconds += deltaSeconds;
    ++accumFrames;

    if (!hasSample)
    {
        fps = float(1.0 / deltaSeconds);
        frameTimeMs = float(deltaSeconds * 1000.0);
        hasSample = true;
    }

    if (accumSeconds >= kUpdateWindowSeconds)
    {
        fps = float(double(accumFrames) / accumSeconds);
        frameTimeMs = float((accumSeconds / double(accumFrames)) * 1000.0);
        hasSample = true;
        accumSeconds = 0.0;
        accumFrames = 0;
    }
}

std::string EditorFpsCounter::FormatMenuBarText() const
{
    if (!hasSample || !(fps > 0.0f) || !std::isfinite(fps))
    {
        return "FPS: -- (--.- ms)";
    }

    const int roundedFps = std::clamp(int(std::lround(fps)), 0, 99999);
    const float clampedMs = std::clamp(frameTimeMs, 0.0f, 9999.9f);
    char buf[48] = {};
    std::snprintf(buf, sizeof(buf), "FPS: %d (%.1f ms)", roundedFps, clampedMs);
    return std::string(buf);
}

namespace
{
ImVec4 MenuBarFpsColor(const EditorFpsCounter &fpsCounter)
{
    if (!fpsCounter.hasSample || !(fpsCounter.fps > 0.0f))
    {
        return ImVec4(0.66f, 0.72f, 0.80f, 1.0f);
    }
    if (fpsCounter.fps >= 55.0f)
    {
        return ImVec4(0.55f, 0.88f, 0.62f, 1.0f);
    }
    if (fpsCounter.fps >= 30.0f)
    {
        return ImVec4(0.95f, 0.78f, 0.38f, 1.0f);
    }
    return ImVec4(0.94f, 0.45f, 0.42f, 1.0f);
}
} // namespace

EditorMenuBarStatusLayout EditorGuiDrawMenuBarStatus(const char *statusText, bool dirty,
                                                     const EditorFpsCounter &fpsCounter)
{
    const float pad = 12.0f * EditorGuiScale();
    const float minX = ImGui::GetCursorPosX() + pad;
    const float rightEdge = ImGui::GetWindowWidth() - pad;
    const std::string fpsText = fpsCounter.FormatMenuBarText();
    const float fpsSlotW =
        std::max(ImGui::CalcTextSize("FPS: 999 (99.9 ms)").x, ImGui::CalcTextSize(fpsText.c_str()).x);
    const float fpsX = std::max(minX, rightEdge - fpsSlotW);
    const float sepW = ImGui::CalcTextSize("  |  ").x;

    EditorMenuBarStatusLayout layout;
    layout.fpsX = fpsX;
    layout.fpsWidth = fpsSlotW;

    const float maxStatusW = fpsX - sepW - minX;
    if (statusText != nullptr && statusText[0] != '\0' && maxStatusW > 24.0f * EditorGuiScale())
    {
        const std::string fitted = EditorGuiEllipsize(statusText, maxStatusW);
        const float statusW = ImGui::CalcTextSize(fitted.c_str()).x;
        const float statusX = std::max(minX, fpsX - sepW - statusW);
        layout.statusX = statusX;
        layout.statusWidth = statusW;
        layout.drewStatus = true;

        ImGui::SetCursorPosX(statusX);
        ImGui::PushStyleColor(ImGuiCol_Text,
                              dirty ? ImVec4(0.95f, 0.78f, 0.38f, 1.0f)
                                    : ImVec4(0.66f, 0.72f, 0.80f, 1.0f));
        ImGui::TextUnformatted(fitted.c_str());
        ImGui::PopStyleColor();

        ImGui::SetCursorPosX(statusX + statusW);
        ImGui::PushStyleColor(ImGuiCol_Text, ImVec4(0.48f, 0.54f, 0.62f, 1.0f));
        ImGui::TextUnformatted("  |  ");
        ImGui::PopStyleColor();
    }

    ImGui::SetCursorPosX(fpsX);
    ImGui::PushStyleColor(ImGuiCol_Text, MenuBarFpsColor(fpsCounter));
    ImGui::TextUnformatted(fpsText.c_str());
    ImGui::PopStyleColor();
    ShowTooltip("Editor viewport frame rate (averaged over 0.25 s)");
    return layout;
}
