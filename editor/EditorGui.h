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
#include <functional>
#include <string>

// Layout constants ported from Quake/qr_gui.cpp for two-column QuakeRay inspector rows.
inline constexpr float kEditorGuiPanelWidth = 536.0f;
inline constexpr float kEditorGuiLabelWidth = 176.0f;
inline constexpr float kEditorGuiResetSize = 24.0f;
inline constexpr float kEditorGuiActionSize = 24.0f;
inline constexpr float kEditorGuiBrowseWidth = 26.0f;

// Per-row options shared by two-column inspector widgets to keep widget signatures concise.
struct EditorGuiRowOpts
{
    bool changed = false;
    bool enabled = true;
    const char *tooltip = nullptr;
    const char *format = nullptr;
    bool *resetClicked = nullptr;
    // Optional callback receiving screen-space rect ("x0,y0 x1,y1") for automated test hooks.
    std::function<void(const char *)> logRect;
    const char *rectName = nullptr;
    bool dimValue = false;
    bool mixed = false;
    uint8_t mixedAxisMask = 0;
    uint8_t *editedAxisMask = nullptr;
    bool logarithmic = false;
};

// Action flags returned by EditorGuiBlockActions / EditorGuiHeaderActions.
enum EditorGuiBlockAction : uint32_t
{
    kEditorGuiActionNone = 0,
    kEditorGuiActionCopy = 1 << 0,
    kEditorGuiActionPaste = 1 << 1,
    kEditorGuiActionRemove = 1 << 2,
};

// Callback interface for searchable filtered combos and lists (label lookup + optional fast filter text).
struct EditorGuiComboModel
{
    int32_t count = 0;
    std::function<const char *(int32_t)> labelAt;
    std::function<const char *(int32_t)> filterTextAt;
};

// Applies the dark translucent QuakeRay visual theme and scales metrics for HiDPI displays.
void EditorGuiApplyStyle(float displayWidth, float displayHeight);

// Returns the active UI scale factor computed by EditorGuiApplyStyle (1.0 at <=1080p, 1.5 at 4K).
float EditorGuiScale();

// Returns the DPI-scaled square size for icon action buttons matching widget frame height.
float EditorGuiIconButtonSize();

// Draws a DPI-scaled square icon button with a vector camera glyph (for viewport screenshots).
bool EditorGuiCameraButton(const char *id, const char *tooltip = nullptr, bool enabled = true);

// Computes a button width guaranteed to fit `label` with symmetric horizontal padding.
float EditorGuiFitButtonWidth(const char *label, float minUnscaledWidth = 0.0f);

// Computes a combo width wide enough for the longest entry in `items` plus the dropdown arrow.
float EditorGuiComboWidth(const char *const *items, int32_t itemCount, float minUnscaledWidth = 0.0f);

// Returns the exact horizontal width occupied by EditorGuiBlockActions(id, ..., canRemove).
float EditorGuiBlockActionsWidth(bool canRemove);

// Returns available content width on the current row, leaving clear breathing room before Y scrollbars.
float EditorGuiRowAvailWidth();

// Truncates `text` with "..." when its rendered width exceeds `maxWidth`.
std::string EditorGuiEllipsize(const char *text, float maxWidth);

// Lays out a row of buttons with guaranteed text fit; spans edge-to-edge or wraps gracefully.
int32_t EditorGuiButtonRow(const char *const *labels, const bool *enabled, int32_t count);

// Begins the right-docked inspector panel window with a styled header bar.
bool EditorGuiBeginPanel(const char *title, float displayWidth, float displayHeight);

// Ends the right-docked inspector panel window started by EditorGuiBeginPanel.
void EditorGuiEndPanel();

// Begins a scrollable region filling the remaining vertical space inside the panel.
void EditorGuiBeginScroll(const char *id);

// Ends the scrollable region started by EditorGuiBeginScroll.
void EditorGuiEndScroll();

// Notifies the widget layer whether the FontAwesome solid icon font was merged into the atlas.
void EditorGuiSetIconFontLoaded(bool loaded);

// Draws equal-width tabs (wrapping automatically into balanced rows if labels exceed one row)
// plus an optional trash reset button on the right edge of the first row.
// Returns true if the user clicked a different tab.
bool EditorGuiTabs(const char *const *labels, int32_t count, int32_t *activeIndex,
                   bool showResetTrash, bool *outResetClicked, const char *resetTooltip);

// Draws a tinted section header bar with separator line and optional hover tooltip.
void EditorGuiSectionHeader(const char *label, const char *tooltip = nullptr);

// Draws a FontAwesome circular reset-arrow button; interactive only when `changed` is true.
bool EditorGuiResetButton(const char *id, bool changed, const char *tooltip = nullptr);

// Draws Copy / Paste / Remove FontAwesome icon buttons right-aligned on the current line.
uint32_t EditorGuiBlockActions(const char *id, bool canCopy, bool canPaste, bool canRemove);

// Semantic icon kinds backed by FontAwesome Solid (with ASCII fallbacks for headless tests).
enum class EditorGuiIcon : uint8_t
{
    GpuParticles = 0,
    VolumetricSmoke,
    Distortion,
    LightFlash,
    MoveUp,
    MoveDown,
    Copy,
    Paste,
    Delete,
    Reload,
    Save,
    TriggerEvent,
    Clear,
    Plug,
};

// Returns true when the FontAwesome icon font is loaded in the active ImGui atlas.
bool EditorGuiHasIconFont();

// Returns the UTF-8 FontAwesome glyph for `icon` (or ASCII fallback when no icon font is loaded).
const char *EditorGuiIconGlyph(EditorGuiIcon icon);

// Draws a square FontAwesome icon button using EditorGuiIconButtonSize() and an ASCII fallback.
// Pass textColor = 0 to use the default active icon color.
bool EditorGuiIconButton(const char *id, EditorGuiIcon icon, uint32_t textColor = 0u,
                         const char *tooltip = nullptr, bool allowWhenDisabled = false);

// Draws a red danger action button with a FontAwesome trash icon and text label.
bool EditorGuiDangerTrashButton(const char *label, const char *id, const char *tooltip = nullptr,
                                bool enabled = true);

// Draws Add Color (eyedropper), Add Mask (polygon), and Add Brush (paintbrush) FontAwesome icon
// buttons on the current line. Returns 0 (Color), 1 (Polygon), 2 (Brush), or -1 if none clicked.
int32_t EditorGuiMaskAddButtons(const char *id, bool canAdd);

// Draws a two-column checkbox row keyed by field catalog ID, with optional reset icon on the right.
bool EditorGuiCheckbox(const char *id, bool *value, const EditorGuiRowOpts &opts = {});

// Draws a two-column float slider row keyed by field catalog ID, with optional reset icon on the right.
bool EditorGuiSliderFloat(const char *id, float *value, float minVal, float maxVal,
                          const EditorGuiRowOpts &opts = {});

// Draws the unified logarithmic Light Power slider (0..100, "%.2f") shared by all local
// light sources (map entity dlights, custom lights, emitter overrides, and area-light materials).
bool EditorGuiLightPowerSlider(const char *id, float *power, const EditorGuiRowOpts &opts = {});

// Draws a two-column integer slider row keyed by field catalog ID, with optional reset icon on the right.
bool EditorGuiSliderInt(const char *id, int32_t *value, int32_t minVal, int32_t maxVal,
                        const EditorGuiRowOpts &opts = {});

// Draws a two-column fixed combo box row keyed by field catalog ID, with optional reset icon on the right.
bool EditorGuiCombo(const char *id, int32_t *selected, const char *const *items,
                    int32_t itemCount, const EditorGuiRowOpts &opts = {});

// Draws a two-column searchable combo popup row keyed by field catalog ID, backed by `model`.
bool EditorGuiComboFiltered(const char *id, int32_t *selected, const EditorGuiComboModel &model,
                            const EditorGuiRowOpts &opts = {});

// Draws a searchable, virtually-scrolled clickable list box keyed by field catalog ID,
// sized vertically to fit at least `minVisibleItems` rows.
bool EditorGuiListFiltered(const char *id, int32_t *selected, const EditorGuiComboModel &model,
                           int32_t minVisibleItems = 10, const EditorGuiRowOpts &opts = {});

// Draws a two-column single-line text input row keyed by field catalog ID, with optional reset icon.
bool EditorGuiTextInput(const char *id, std::string &text, size_t maxLength = 256,
                        const EditorGuiRowOpts &opts = {});

// Draws a two-column texture path box keyed by field catalog ID, with `[...]` browse, optional
// `Generate with AI` action, and optional reset icon.
bool EditorGuiTexturePath(const char *id, std::string &path, bool *browseClicked,
                          const EditorGuiRowOpts &opts = {}, bool *generateAiClicked = nullptr);

// Display mode for light color controls (color temperature in Kelvin vs raw RGB hex).
enum class EditorLightColorMode : uint8_t
{
    Kelvin = 0,
    Rgb = 1,
};

inline constexpr float kEditorLightKelvinMin = 1000.0f;
inline constexpr float kEditorLightKelvinMax = 12000.0f;
inline constexpr float kEditorLightKelvinDefault = 6500.0f;

// Converts a correlated color temperature in Kelvin to normalized linear-style sRGB tint in [0, 1].
void EditorKelvinToRgb(float kelvin, float outRgb[3]);

// Estimates the closest correlated color temperature in Kelvin [1000, 12000] for an RGB tint.
float EditorRgbToKelvin(const float rgb[3]);

// Returns true when `rgb` lies close to the Kelvin blackbody tint curve (so Kelvin mode opens cleanly).
bool EditorIsNearKelvinColor(const float rgb[3]);

// Draws a two-column RGB swatch + `#RRGGBB` hex picker row keyed by field catalog ID.
bool EditorGuiColorHex(const char *id, float rgb[3], const EditorGuiRowOpts &opts = {});

// Draws a two-column light color control defaulting to Kelvin temperature with a K/RGB toggle.
bool EditorGuiLightColor(const char *id, float rgb[3], EditorLightColorMode *mode = nullptr,
                         const EditorGuiRowOpts &opts = {});

// Draws an inline compact RGB swatch + `#RRGGBB` hex editor (used by luma/gloss/SSS block rows).
bool EditorGuiColorRow(const char *id, float rgb[3], const EditorGuiRowOpts &opts = {});

// Draws a two-column X/Y/Z vector drag row keyed by field catalog ID, with colored axis tags.
bool EditorGuiVec3Input(const char *id, float vec[3], float step,
                        const EditorGuiRowOpts &opts = {});

// Draws a fullscreen dimmed modal backdrop behind centered dialogs.
void EditorGuiBackdrop(float displayWidth, float displayHeight, float alpha = 0.58f);

// Draws a centered modal dialog with horizontal action buttons; returns clicked index or -1.
int32_t EditorGuiDialogCentered(const char *id, const char *title, const char *message,
                                const char *const *buttons, int32_t buttonCount);

// Draws a centered modal chooser with vertical stacked action buttons and subtitles.
int32_t EditorGuiDialogVertical(const char *id, const char *title, const char *subtitle,
                                const char *const *buttons, const char *const *descriptions,
                                int32_t buttonCount);

// Rolling-window FPS and frame-time tracker for the always-visible editor menu bar counter.
struct EditorFpsCounter
{
    double accumSeconds = 0.0;
    uint32_t accumFrames = 0;
    float fps = 0.0f;
    float frameTimeMs = 0.0f;
    bool hasSample = false;

    void Reset();
    void Sample(double deltaSeconds);
    std::string FormatMenuBarText() const;
};

// Resolved horizontal coordinates of the right-aligned menu-bar status and fixed FPS slot.
struct EditorMenuBarStatusLayout
{
    float statusX = 0.0f;
    float statusWidth = 0.0f;
    float fpsX = 0.0f;
    float fpsWidth = 0.0f;
    bool drewStatus = false;
};

// Draws the right-aligned Mod/Level status and a fixed-width FPS slot inside an active ImGui
// main menu bar so changing FPS digits never shift the status text horizontally.
EditorMenuBarStatusLayout EditorGuiDrawMenuBarStatus(const char *statusText, bool dirty,
                                                     const EditorFpsCounter &fpsCounter);
