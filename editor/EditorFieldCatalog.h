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

#include <cstddef>
#include <string_view>

// Localized metadata for one standalone-editor inspector control, keyed by a
// stable canonical ID (exact cvar name for global settings, or `<scope>.<key>`
// for panel/YAML fields).
struct EditorFieldSpec
{
    const char *id = nullptr;
    const char *name = nullptr;
    const char *description = nullptr;
};

// Translation table for a single locale code (for example "en" or "ru").
struct EditorFieldLocaleTable
{
    const char *localeCode = nullptr;
    const char *displayName = nullptr;
    const EditorFieldSpec *entries = nullptr;
    size_t count = 0;
};

// Looks up field metadata by stable ID in the active locale, falling back to
// the built-in English ("en") catalog when an entry is missing.
const EditorFieldSpec *EditorFindFieldSpec(std::string_view id);

// Returns the localized display name for `id`, or `id` itself if unregistered.
const char *EditorFieldDisplayName(const char *id);

// Returns `overrideTooltip` if non-empty, otherwise the localized description
// for `id`, or nullptr when neither exists.
const char *EditorFieldDescription(const char *id, const char *overrideTooltip = nullptr);

// Registers or updates a locale table at runtime. Returns false for invalid
// inputs or attempts to overwrite the built-in "en" table.
bool EditorRegisterFieldLocale(const EditorFieldLocaleTable &table);

// Switches the active field locale by code. Returns false if unregistered.
bool EditorSetActiveFieldLocale(std::string_view localeCode);

// Returns the currently active locale code (defaults to "en").
std::string_view EditorActiveFieldLocale();

// Exposes the built-in English catalog entries for validation and tooling.
const EditorFieldSpec *EditorDefaultFieldSpecs(size_t &outCount);
