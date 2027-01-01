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

/*
 * qray_profiler_overlay -- the shared six-tab performance overlay.
 *
 * Compiled into the host's own target against the host's Dear ImGui (CMake target
 * qray::profiler_overlay is an INTERFACE library carrying the source), so every host and
 * quakerayeditor draw the same rows, budgets and sparklines from qray::profiler data. Call
 * qrProfilerOverlayDraw between ImGui::NewFrame and ImGui::Render, after
 * qrProfilerOverlayUpdate.
 */

#ifndef QRAY_PROFILER_OVERLAY_H
#define QRAY_PROFILER_OVERLAY_H

#include <qray/profiler.h>

#ifdef __cplusplus
extern "C" {
#endif

typedef struct QrProfilerOverlayFonts
{
    void *const *fonts;     /* ImFont* per size (proportional); NULL entries skipped */
    void *const *monoFonts; /* ImFont* per size (monospace values); may be NULL */
    const float *sizes;     /* pixel size of each entry */
    uint32_t     count;
} QrProfilerOverlayFonts;

typedef struct QrProfilerOverlayDrawInfo
{
    QrProfilerTab          tab;
    float                  x;     /* logical position at 4K scale; <= 0 -> 8 */
    float                  y;
    float                  alpha; /* background alpha; <= 0 -> 0.68 */
    const char            *hint;  /* optional key-binding hint under the tab bar */
    QrProfilerOverlayFonts fonts; /* optional; the current ImGui font is used otherwise */
} QrProfilerOverlayDrawInfo;

void qrProfilerOverlayDraw(const QrProfilerOverlayDrawInfo *pInfo);

#ifdef __cplusplus
}
#endif

#endif /* QRAY_PROFILER_OVERLAY_H */
